/* `lrb ssr [secs] [MHz]`: a pulse census on radio A at 1030 MHz (secondary
   radar interrogations) or 1090 MHz (replies), the first step towards
   pairing interrogations on one LR with replies on the other.

   Radio A runs LakeShark's OOK session the way the aviation experiment does:
   2 Mbit/s decisions (0.5 us), the detector armed on one quiet chip then a
   pulse, 12 bytes (48 us) handed over per trigger, fixed gain 13. Each frame
   is classified by pulse spacing:
     1030: P1 then P3 at 8 us (Mode A) or 21 us (Mode C); P1, P2 at 2 us and
           a long P6 from 3.5 us (Mode S, or Mode A/C/S all-call).
     1090: F1 then F2 at 20.3 us (an ATCRBS reply frame); Mode S preamble
           pulses at 0, 1, 3.5 and 4.5 us.
   Counts per second, the busiest second, and a frame level histogram.

   Measured at the bench (915 MHz whip, indoors): the detector fires 6000-9000
   times a second on noise at every fixed gain from 7 to 13, and random chips
   pass the spacing tests. 1050 and 1010 MHz, where nothing transmits, gave the
   same ~1000 "mode A" and ~900 "mode C" a second as 1030. Any other frequency
   is therefore accepted as a noise control (`reply` for the 1090 classes). A
   count means something only when it stands above its control. */
#include "lrb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"

bool ls_mesh_radio_hold_bg(bool hold);

enum { C_NONE, C_A, C_C, C_S, C_REPLY, C_MODES, C_N };
static const char *const NAMES[C_N] = { "other", "mode A", "mode C", "mode S", "A/C reply", "S preamble" };

static int bit(const uint8_t *b, int n, int i) { return i >= 0 && i < n ? (b[i / 8] >> (7 - i % 8)) & 1 : 0; }
/* A pulse starting within a chip of `at`, `lo`..`hi` chips long. */
static int pulse(const uint8_t *b, int n, int at, int lo, int hi)
{
    for (int i = at - 1; i <= at + 1; i++) {
        if (i < 0 || i >= n || !bit(b, n, i) || bit(b, n, i - 1)) continue;
        int j = i;
        while (j < n && bit(b, n, j)) j++;
        if (j - i >= lo && j - i <= hi) return 1;
    }
    return 0;
}
static int classify(const uint8_t *b, int n, int band)
{
    if (!pulse(b, n, 0, 1, 3)) return C_NONE;
    if (band == 1030) {
        if (pulse(b, n, 4, 1, 3) && pulse(b, n, 7, 30, 70)) return C_S;
        if (pulse(b, n, 16, 1, 3)) return C_A;
        if (pulse(b, n, 42, 1, 3)) return C_C;
    } else {
        if (pulse(b, n, 2, 1, 2) && pulse(b, n, 7, 1, 2) && pulse(b, n, 9, 1, 2)) return C_MODES;
        if (pulse(b, n, 41, 1, 2)) return C_REPLY;
    }
    return C_NONE;
}

int lrb_ssr_command(int argc, char **argv)
{
    unsigned secs = 30, mhz = 1030, gain = 13;
    bool reply = false, verbose = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "gain") && i + 1 < argc) { gain = (unsigned)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "reply")) { reply = true; continue; }
        if (!strcmp(argv[i], "v")) { verbose = true; continue; }
        if (!strcmp(argv[i], "min") && i + 1 < argc) { i++; continue; }
        const unsigned v = (unsigned)atoi(argv[i]);
        if (v >= 900) mhz = v;
        else if (v > 0) secs = v;
    }
    if (secs > 600) secs = 600;
    if (mhz < 950 || mhz > 1150) { printf("usage: lrb ssr [secs] [MHz 950..1150]; 1090 uses the reply classes, others the 1030 ones\n"); return 1; }
    if (gain < 1 || gain > 13) gain = 13;
    /* Other frequencies are noise controls: 1030 classes, or the reply ones with `reply`. */
    const int band = mhz == 1090 || reply ? 1090 : 1030;
    if (!(ls_lora_caps() & LS_LORA_CAP_MODES_RX)) { printf("lrb ssr: radio A has no OOK/Mode S receive\n"); return 1; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb ssr: mesh holds radio A\n"); return 1; }
    /* Bit 0 first: a quiet chip, then the pulse (0 1 1 0). The part takes a
       pattern only when its length is even and its first two chips differ. */
    const ls_ook_cfg_t cfg = { .freq_hz = mhz * 1000000u, .bitrate = 2000000, .bandwidth_hz = 3076923,
                               .pattern = 0x0006u, .pattern_bits = 4, .frame_bytes = 12, .gain_step = (uint8_t)gain, .boost = 7 };
    esp_err_t e = ls_lora_ook_begin(&cfg);
    if (e != ESP_OK) { ls_lora_ook_end(); ls_mesh_radio_hold_bg(false); printf("lrb ssr: OOK %s\n", esp_err_to_name(e)); return 1; }
    printf("lrb ssr: radio A pulse census at %u MHz for %u s (OOK 2 Mbit/s, gain %u, %s classes)\n", mhz, secs, gain, band == 1090 ? "reply" : "interrogation");
    unsigned total[C_N] = { 0 }, sec[C_N] = { 0 }, best[C_N] = { 0 }, errors = 0;
    float peak = -200;
    /* Frame level histogram, 2 dB bins from -130 dBm; and the class counts of
       frames at or above `min` dBm. */
    unsigned hist[40] = { 0 }, nan_lv = 0, strong[C_N] = { 0 };
    int min_dbm = -60;
    for (int i = 2; i < argc; i++) if (!strcmp(argv[i], "min") && i + 1 < argc) min_dbm = atoi(argv[i + 1]);
    uint8_t raw[16], chips[16];
    const int prefix = 3;
    const int64_t t0 = esp_timer_get_time();
    int64_t next = t0 + 1000000;
    unsigned spin = 0;
    while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        float rssi = NAN;
        const int n = ls_lora_ook_poll(raw, sizeof(raw), &rssi);
        if (n < 0) { errors++; if (errors > 20) break; vTaskDelay(1); continue; }
        if (n > 0) {
            /* The detector consumed "0 1 1 0": chips 0..2 of the frame are the
               triggering pulse (1 1) and the quiet chip after it (0). */
            memset(chips, 0, sizeof(chips));
            chips[0] = 0xC0;
            for (int i = 0; i < n * 8 && i + prefix < (int)sizeof(chips) * 8; i++)
                if ((raw[i / 8] >> (7 - i % 8)) & 1) chips[(i + prefix) / 8] |= (uint8_t)(1u << (7 - (i + prefix) % 8));
            const int c = classify(chips, n * 8 + prefix, band);
            sec[c]++; total[c]++;
            if (isfinite(rssi) && rssi > peak) peak = rssi;
            if (!isfinite(rssi)) nan_lv++;
            else {
                int bin = (int)((rssi + 130.0f) / 2.0f);
                if (bin < 0) bin = 0;
                if (bin > 39) bin = 39;
                hist[bin]++;
                if (rssi >= (float)min_dbm) strong[c]++;
            }
            spin = 0;
        } else if (++spin >= 32) { spin = 0; vTaskDelay(1); }
        const int64_t now = esp_timer_get_time();
        if (now >= next) {
            next += 1000000;
            if (verbose) printf("  t=%3llds", (long long)((now - t0) / 1000000));
            for (int k = 0; k < C_N; k++) {
                if (verbose) printf("  %s %u", NAMES[k], sec[k]);
                if (sec[k] > best[k]) best[k] = sec[k];
                sec[k] = 0;
            }
            if (verbose) printf("\n");
        }
    }
    ls_lora_ook_end();
    ls_mesh_radio_hold_bg(false);
    printf("lrb ssr: done at %u MHz gain %u, peak %.1f dBm, errors %u\n", mhz, gain, (double)peak, errors);
    for (int k = 0; k < C_N; k++) printf("  %-10s total %6u  busiest second %u  at >= %d dBm %u\n", NAMES[k], total[k], best[k], min_dbm, strong[k]);
    printf("  frame level (dBm: count):");
    for (int b = 0; b < 40; b++) if (hist[b]) printf(" %d:%u", -130 + 2 * b, hist[b]);
    printf("  no level %u\n", nan_lv);
    return 0;
}
