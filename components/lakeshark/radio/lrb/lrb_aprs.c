/* APRS from a LoRa chip (`lrb aprs`): AX.25 UI frames as Bell 202 AFSK on
   radio B's analog FM (lrb_fmtx.c), so any APRS radio, digipeater or iGate
   hears them as ordinary 1200 baud packets.

   The LR2021 has no AFSK and no analog FM; lrb_fmtx rewrites its synthesizer
   word at 25 kHz while it sends a carrier. Here the audio is the two Bell 202
   tones (mark 1200 Hz, space 2200 Hz), phase continuous, NRZI (a 0 changes
   tone), HDLC bit stuffing, 300 ms of flags ahead of the frame for the
   receiver's squelch and clock. Audio is pre-emphasized the way a radio's
   microphone path would (space 5 dB over mark, the 6 dB/octave slope between
   1200 and 2200 Hz), so a receiver's de-emphasis leaves the tones level;
   `flat` sends them equal.

   With two LR2021s the box checks itself: `lrb aprs test` has radio A
   receive B's packets through its narrow route, demodulate the FM, undo the
   pre-emphasis, resample to 16 kHz and run LakeShark's own APRS decoder
   (apps/fm/aprs.c) on it, counting what comes back CRC-valid.

   `lrb aprs gate` makes the box a LoRa APRS to VHF APRS gateway: radio A
   receives LoRa APRS packets natively, radio B re-sends each one as AFSK
   (see the gateway section below).

   Commands:
     lrb aprs send <MHz> <CALL[-n]> <info...>      [dbm N] [path P] [flat] [every s] [count n]
     lrb aprs pos  <MHz> <CALL[-n]> <lat> <lon> [comment...]  (same options, sym XY)
     lrb aprs test [MHz] [n]                       [dbm N] [pa N] [flat]
     lrb aprs gate <LoRa MHz> <AFSK MHz> <GATECALL> [secs N] [dbm N] [sf N] [bw kHz]
     lrb aprs gatetest [LoRa MHz] [AFSK MHz] [n]   [dbm N] [pa N] [sf N] [bw kHz]
   The destination (tocall) is APZLSK, the experimental block. */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lr_wf_session.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "../../apps/fm/aprs.h"

bool ls_mesh_radio_hold_bg(bool hold);
int lrb_fmtx_open(uint32_t hz, int dbm, uint32_t dev_hz, uint32_t ctcss_tenths);
size_t lrb_fmtx_write(const int16_t *pcm, size_t n);
unsigned lrb_fmtx_queued(void);
unsigned lrb_fmtx_underruns(void);
void lrb_fmtx_close(void);
void *lrb_fmdemod_new(int off_hz);
size_t lrb_fmdemod_feed(void *d, const int16_t *iq, size_t pairs, float *hz, float *pwr);
void lrb_fmtx_set_slices(int slices);

#define FS          25000u
#define BAUD        1200u
#define DEV_HZ      3000u          /* full scale of the audio = the space tone's deviation */
#define TXDELAY_FLAGS 45           /* 300 ms at 1200 baud */
#define TAIL_FLAGS  3
#define FRAME_MAX   330
#define TOCALL      "APZLSK"
#define TEST_OFF_HZ 10000          /* A's demod expects the channel 10 kHz over its LO */

/* ---- AX.25 frame ---------------------------------------------------------- */

/* CALL or CALL-n into the 7-byte shifted form. */
static bool ax25_addr(uint8_t *p, const char *call, size_t len, bool last, bool command)
{
    const char *dash = memchr(call, '-', len);
    const size_t n = dash ? (size_t)(dash - call) : len;
    if (n < 1 || n > 6) return false;
    int ssid = 0;
    if (dash) {
        for (const char *q = dash + 1; q < call + len; q++) {
            if (!isdigit((unsigned char)*q)) return false;
            ssid = ssid * 10 + (*q - '0');
        }
        if (ssid > 15) return false;
    }
    for (size_t i = 0; i < 6; i++) {
        const char c = i < n ? (char)toupper((unsigned char)call[i]) : ' ';
        if (!(isalnum((unsigned char)c) || c == ' ')) return false;
        p[i] = (uint8_t)(c << 1);
    }
    p[6] = (uint8_t)(0x60 | (ssid << 1) | (last ? 1 : 0) | (command ? 0x80 : 0));
    return true;
}

/* UI frame with its FCS. path is a TNC2 digipeater list ("WIDE1-1,WIDE2-1",
   "" for none); a '*' marks the last used digipeater, and it and every one
   before it get the has-been-repeated bit. */
static size_t ax25_frame(uint8_t *f, const char *dst, size_t dl, const char *src, size_t sl,
                         const char *path, size_t pl, const uint8_t *info, size_t il)
{
    size_t n = 0;
    const bool no_path = !path || !pl;
    if (!ax25_addr(f + n, dst, dl, false, true)) return 0;
    n += 7;
    if (!ax25_addr(f + n, src, sl, no_path, false)) return 0;
    n += 7;
    const char *star = NULL;
    for (size_t i = 0; !no_path && i < pl; i++) if (path[i] == '*') star = path + i;
    for (const char *p = path, *end = path + pl; !no_path && p < end;) {
        const char *e = memchr(p, ',', (size_t)(end - p));
        size_t len = e ? (size_t)(e - p) : (size_t)(end - p);
        const bool used = star && p <= star;
        if (len && p[len - 1] == '*') len--;
        if (n + 7 > 14 + 8 * 7) return 0;
        if (!ax25_addr(f + n, p, len, !e, used)) return 0;
        n += 7;
        p = e ? e + 1 : end;
    }
    f[n++] = 0x03;                       /* UI */
    f[n++] = 0xF0;                       /* no layer 3 */
    if (!il || n + il + 2 > FRAME_MAX) return 0;
    memcpy(f + n, info, il);
    n += il;
    const uint16_t fcs = aprs_crc(f, n) ^ 0xFFFFu;
    f[n++] = (uint8_t)fcs;
    f[n++] = (uint8_t)(fcs >> 8);
    return aprs_crc(f, n) == 0xF0B8u ? n : 0;
}

static size_t ax25_ui(uint8_t *f, const char *src, const char *path, const char *info)
{
    return ax25_frame(f, TOCALL, strlen(TOCALL), src, strlen(src), path, path ? strlen(path) : 0,
                      (const uint8_t *)info, strlen(info));
}

/* ---- HDLC bits and the AFSK modulator ------------------------------------ */

typedef struct { uint8_t *b; size_t n, cap; int ones; } bits_t;

static void put_bit(bits_t *s, unsigned v) { if (s->n < s->cap) s->b[s->n++] = (uint8_t)v; }
static void put_flag(bits_t *s)
{
    for (int i = 0; i < 8; i++) put_bit(s, (0x7E >> i) & 1);
    s->ones = 0;
}
static void put_byte(bits_t *s, uint8_t v)
{
    for (int i = 0; i < 8; i++) {
        const unsigned bit = (v >> i) & 1;
        put_bit(s, bit);
        if (bit) { if (++s->ones == 5) { put_bit(s, 0); s->ones = 0; } }
        else s->ones = 0;
    }
}

typedef struct {
    const uint8_t *bits;
    size_t n, i;
    unsigned tone;          /* 0 mark, 1 space */
    uint32_t ph, acc;
    uint32_t step[2];
    float amp[2];
} afsk_t;

static void afsk_init(afsk_t *a, const bits_t *b, bool flat)
{
    memset(a, 0, sizeof(*a));
    a->bits = b->b; a->n = b->n;
    a->step[0] = (uint32_t)(1200.0 * 4294967296.0 / FS);
    a->step[1] = (uint32_t)(2200.0 * 4294967296.0 / FS);
    /* Pre-emphasis: 2200/1200 = 1.83 (+5.3 dB), the 6 dB/octave slope. */
    a->amp[1] = 0.95f * 32767.0f;
    a->amp[0] = flat ? a->amp[1] : a->amp[1] / 1.833f;
    if (a->n && !a->bits[0]) a->tone = 1;  /* NRZI: the first bit is a change or not */
}

static size_t afsk_gen(afsk_t *a, int16_t *out, size_t max)
{
    size_t k = 0;
    while (k < max && a->i < a->n) {
        out[k++] = (int16_t)lrintf(a->amp[a->tone] * sinf((float)a->ph * (6.2831853f / 4294967296.0f)));
        a->ph += a->step[a->tone];
        a->acc += BAUD;
        if (a->acc >= FS) {
            a->acc -= FS;
            if (++a->i < a->n && !a->bits[a->i]) a->tone ^= 1;
        }
    }
    return k;
}

static bool key_pressed(void)
{
    uint8_t b;
    return uart_read_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, &b, 1, 0) > 0;
}

/* One packet on the air: carrier up, flags, frame, flags, carrier down.
   Returns the airtime in ms, or a negative error. */
static int send_frame(uint32_t hz, int dbm, const uint8_t *frame, size_t len, bool flat)
{
    bits_t b = { .cap = (TXDELAY_FLAGS + TAIL_FLAGS) * 8 + len * 10 + 16 };
    b.b = heap_caps_malloc(b.cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b.b) return -1;
    for (int i = 0; i < TXDELAY_FLAGS; i++) put_flag(&b);
    for (size_t i = 0; i < len; i++) put_byte(&b, frame[i]);
    for (int i = 0; i < TAIL_FLAGS; i++) put_flag(&b);
    afsk_t a;
    afsk_init(&a, &b, flat);
    const int e = lrb_fmtx_open(hz, dbm, DEV_HZ, 0);
    if (e) { heap_caps_free(b.b); return e < 0 ? e : -e; }
    const int64_t t0 = esp_timer_get_time();
    int16_t pcm[500];
    bool started = false;
    unsigned gaps = 0;
    while (a.i < a.n) {
        if (lrb_fmtx_queued() > 10000) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        const size_t m = afsk_gen(&a, pcm, 500);
        /* Underruns before the first sample are the bare carrier; after it they are holes. */
        if (!started) { started = true; (void)lrb_fmtx_write(pcm, m); continue; }
        if (!lrb_fmtx_queued()) gaps++;
        (void)lrb_fmtx_write(pcm, m);
    }
    const int64_t end = esp_timer_get_time() + 2000000;
    while (lrb_fmtx_queued() && esp_timer_get_time() < end) vTaskDelay(pdMS_TO_TICKS(5));
    vTaskDelay(pdMS_TO_TICKS(20));
    lrb_fmtx_close();
    heap_caps_free(b.b);
    if (gaps) printf("lrb aprs: %u audio gaps inside the packet\n", gaps);
    return (int)((esp_timer_get_time() - t0) / 1000);
}

/* ---- position report ----------------------------------------------------- */

static bool pos_info(char *out, size_t cap, double lat, double lon, char table, char sym, const char *comment)
{
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
    const char ns = lat < 0 ? 'S' : 'N', ew = lon < 0 ? 'W' : 'E';
    lat = fabs(lat); lon = fabs(lon);
    int ld = (int)lat, od = (int)lon;
    double lm = (lat - ld) * 60.0, om = (lon - od) * 60.0;
    if (lm >= 59.995) { ld++; lm = 0; }
    if (om >= 59.995) { od++; om = 0; }
    snprintf(out, cap, "!%02d%05.2f%c%c%03d%05.2f%c%c%s", ld, lm, ns, table, od, om, ew, sym, comment ? comment : "");
    return true;
}

/* ---- loopback: A decodes B --------------------------------------------- */

typedef struct {
    void *dm;
    aprs_ctx_t *aprs;
    float fr[80];
    float de;               /* de-emphasis state */
    float de_a;             /* 0: flat */
    float rs_t, rs_prev;    /* 25k -> 16k */
    atomic_uint decoded, blocks, resets;
    uint32_t seen;          /* bit k: packet k came back */
    char last[64];
    struct mbox_s *mbox;    /* raw frames for the gateway, NULL in the loopback test */
} loop_t;

static void loop_packet(const aprs_packet_t *p, void *user)
{
    loop_t *l = user;
    atomic_fetch_add(&l->decoded, 1);
    const char *h = strchr(p->text, '#');
    if (h) { const int k = atoi(h + 1); if (k >= 0 && k < 32) l->seen |= 1u << k; }
    snprintf(l->last, sizeof l->last, "%s>%s", p->call, p->text);
}

static void loop_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    loop_t *l = ctx;
    if (!data) { atomic_fetch_add(&l->resets, 1); aprs_reset(l->aprs); return; }
    atomic_fetch_add(&l->blocks, 1);
    const int16_t *iq = (const int16_t *)data;
    size_t pairs = bytes / 4;
    int16_t out[64];
    while (pairs) {
        const size_t take = pairs > 375 ? 375 : pairs;     /* 75 demod samples */
        const size_t m = lrb_fmdemod_feed(l->dm, iq, take, l->fr, NULL);
        iq += 2 * take; pairs -= take;
        size_t k = 0;
        for (size_t i = 0; i < m; i++) {
            float x = l->fr[i];
            if (l->de_a > 0) { l->de += l->de_a * (x - l->de); x = l->de * 5.0f; }
            /* linear interpolation onto the 16 kHz grid */
            while (l->rs_t <= 1.0f) {
                const float y = l->rs_prev + (x - l->rs_prev) * l->rs_t;
                float v = y * 8.0f;
                if (v > 32767.0f) v = 32767.0f;
                if (v < -32768.0f) v = -32768.0f;
                out[k++] = (int16_t)v;
                l->rs_t += (float)FS / (float)APRS_SAMPLE_RATE;
                if (k == 64) { aprs_process(l->aprs, out, (int)k); k = 0; }
            }
            l->rs_t -= 1.0f;
            l->rs_prev = x;
        }
        if (k) aprs_process(l->aprs, out, (int)k);
    }
}

static bool hold_a(void)
{
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) ls_mesh_radio_hold_bg(false);
    return held;
}

static int cmd_test(uint32_t hz_a, unsigned n, int dbm, bool flat)
{
    if (n < 1) n = 1;
    if (n > 32) n = 32;
    loop_t *l = heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!l) return 1;
    l->dm = lrb_fmdemod_new(TEST_OFF_HZ);
    l->aprs = aprs_create(loop_packet, l);
    /* De-emphasis matching the TX pre-emphasis: one pole at 212 Hz (750 us). */
    l->de_a = flat ? 0.0f : 1.0f - expf(-1.0f / (FS * 750e-6f));
    if (!l->dm || !l->aprs) { printf("lrb aprs test: no memory\n"); goto done; }
    if (!hold_a()) { printf("lrb aprs test: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);           /* narrow route: chip wide clips strong near signals */
    int rc = 1;
    if (lr_wf_start_consumer(hz_a, loop_consume, l) != ESP_OK) { printf("lrb aprs test: radio A capture did not start\n"); goto out; }
    vTaskDelay(pdMS_TO_TICKS(400));
    printf("lrb aprs test: B sends %u packets at %.4f MHz (%d dBm, %s), A decodes at %.4f MHz\n", n,
           (hz_a + TEST_OFF_HZ) / 1e6, dbm, flat ? "flat" : "pre-emphasized", hz_a / 1e6);
    uint8_t frame[FRAME_MAX];
    for (unsigned k = 0; k < n; k++) {
        char info[80];
        snprintf(info, sizeof info, ">LakeShark LR2021 AFSK loopback #%u", k);
        const size_t len = ax25_ui(frame, "N0CALL-7", "WIDE1-1", info);
        if (!len) { printf("lrb aprs test: frame build failed\n"); goto stop; }
        const unsigned before = atomic_load(&l->decoded);
        const int ms = send_frame(hz_a + TEST_OFF_HZ, dbm, frame, len, flat);
        if (ms < 0) { printf("lrb aprs test: send failed %d\n", ms); goto stop; }
        vTaskDelay(pdMS_TO_TICKS(150));
        printf("  #%u: %u bytes, %d ms on air -> %s\n", k, (unsigned)len, ms,
               atomic_load(&l->decoded) > before ? "decoded" : "MISSED");
        if (key_pressed()) break;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    rc = 0;
stop:;
    lr_wf_stats st;
    lr_wf_stop_if_stats(loop_consume, l, &st);
    unsigned got = 0;
    for (unsigned k = 0; k < n; k++) got += (l->seen >> k) & 1;
    printf("lrb aprs test: %u of %u packets decoded by radio A (%u callbacks), last \"%s\"; A blocks %u restarts %u lost pairs %lu\n",
           got, n, atomic_load(&l->decoded), l->last, atomic_load(&l->blocks), atomic_load(&l->resets),
           (unsigned long)st.lost_pairs);
out:
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (l->aprs) aprs_destroy(l->aprs);
    heap_caps_free(l->dm);
    heap_caps_free(l);
    return rc;
}

/* ---- LoRa APRS -> AFSK APRS gateway --------------------------------------- */

/* LoRa APRS (the OE5BPA/lora-aprs convention): SF12, BW 125 kHz, CR 4/5,
   sync 0x12, preamble 8, CRC on, and a payload of "<" 0xFF 0x01 followed by
   the packet as TNC2 text, "SRC>DST,PATH:info". Radio A sits on it with
   LakeShark's packet receiver; every packet becomes an AX.25 UI frame with
   the gate's call put in the path as a used digipeater (in place of a
   first unused WIDE1-1, as a fill-in digi does) and goes out on radio B as
   1200 baud AFSK, so LoRa trackers reach the VHF APRS network and every
   plain APRS radio, with no VHF transceiver in the box. */
#define LORA_APRS_HDR "<\xff\x01"

/* TNC2 text -> AX.25 frame through `gate` (NULL: as received). 0 = not a packet,
   or already through this gate. */
static size_t tnc2_to_ax25(uint8_t *f, const char *t, size_t n, const char *gate)
{
    const char *gt = memchr(t, '>', n), *colon = memchr(t, ':', n);
    if (!gt || !colon || gt > colon) return 0;
    const char *dst = gt + 1, *comma = memchr(dst, ',', (size_t)(colon - dst));
    const char *dend = comma ? comma : colon;
    const char *path = comma ? comma + 1 : colon;
    const size_t pl = (size_t)(colon - path);
    char np[96];
    size_t npl = 0;
    if (gate) {
        const size_t gl = strlen(gate);
        /* Already through here: drop it (a loop). */
        for (const char *p = path; p + gl <= colon; p++)
            if (!strncasecmp(p, gate, gl) && (p == path || p[-1] == ',') && (p + gl == colon || p[gl] == ',' || p[gl] == '*'))
                return 0;
        const char *star = NULL;
        for (const char *p = path; p < colon; p++) if (*p == '*') star = p;
        /* used part (through the last '*'), then the gate, then the rest */
        const char *rest = path;
        if (star) {
            const char *after = star + 1;
            if (after < colon && *after == ',') after++;
            const size_t ul = (size_t)(star + 1 - path);
            if (ul + 1 > sizeof np) return 0;
            memcpy(np, path, ul); npl = ul;
            rest = after;
        }
        int w = snprintf(np + npl, sizeof np - npl, "%s%s*", npl ? "," : "", gate);
        if (w < 0 || (size_t)w >= sizeof np - npl) return 0;
        npl += (size_t)w;
        if (rest < colon) {
            const char *e = memchr(rest, ',', (size_t)(colon - rest));
            const char *first_end = e ? e : colon;
            /* a fill-in digi uses up WIDE1-1 */
            if ((size_t)(first_end - rest) == 7 && !strncasecmp(rest, "WIDE1-1", 7)) rest = e ? e + 1 : colon;
            if (rest < colon) {
                if (npl + 1 + (size_t)(colon - rest) >= sizeof np) return 0;
                np[npl++] = ',';
                memcpy(np + npl, rest, (size_t)(colon - rest));
                npl += (size_t)(colon - rest);
            }
        }
    } else {
        if (pl >= sizeof np) return 0;
        memcpy(np, path, pl); npl = pl;
    }
    const char *info = colon + 1;
    const size_t il = (size_t)(t + n - info);
    return ax25_frame(f, dst, (size_t)(dend - dst), t, (size_t)(gt - t), np, npl, (const uint8_t *)info, il);
}

/* Radio B sends one LoRa packet (for the in-box test: B plays a LoRa
   tracker). Raw commands as lrb_flrc's FLRC sender; back to B's receive
   setup afterwards. */
static int b_lora_send(uint32_t hz, int dbm, uint8_t sf, uint8_t bw_code, uint32_t bw_hz, const uint8_t *p, size_t n)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, TX0[3] = { 0, 0, 0 };
    if (!lrb_ready() || n < 1 || n > 255) return -1;
    const lr2021_iq_rx saved = lrb_dev()->rx;
    const bool ldro = ((uint64_t)1 << sf) * 1000000ull >= 16000ull * bw_hz;
    const uint8_t type = 0, mod[2] = { (uint8_t)((sf << 4) | bw_code), (uint8_t)((1 << 4) | (ldro ? 1 : 0)) };
    const uint8_t pkt[4] = { 0, 8, (uint8_t)n, 0x02 }, sync = 0x12, sel = 0;
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(dbm);
    const uint8_t pacfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    const uint8_t f[4] = { (uint8_t)(hz >> 24), (uint8_t)(hz >> 16), (uint8_t)(hz >> 8), (uint8_t)hz };
    lrb_lock();
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_raw_cmd(0x0207, &type, 1);
    if (!e) e = lrb_raw_cmd(0x0200, f, 4);
    if (!e) e = lrb_raw_cmd(0x0220, mod, 2);
    if (!e) e = lrb_raw_cmd(0x0221, pkt, 4);
    if (!e) e = lrb_raw_cmd(0x0223, &sync, 1);
    if (!e) e = lrb_raw_cmd(0x020F, &sel, 1);
    if (!e) e = lrb_raw_cmd(0x0202, pacfg, 3);
    if (!e) e = lrb_raw_cmd(0x0203, txp, 2);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_cmd(0x011F, NULL, 0);
    if (!e) e = lrb_raw_fifo_write(p, n);
    if (!e) e = lrb_raw_cmd(0x020D, TX0, 3);
    lrb_unlock();
    /* SF12/125k: about 1 s for the header and 33 ms a symbol */
    const int64_t end = esp_timer_get_time() + 6000000;
    uint32_t q = 0;
    while (!e) {
        vTaskDelay(pdMS_TO_TICKS(20));
        lrb_lock();
        e = lrb_raw_irq(&q);
        lrb_unlock();
        if (e || (q & LRB_IRQ_TX_DONE) || esp_timer_get_time() > end) break;
    }
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);
    return e ? e : (q & LRB_IRQ_TX_DONE) ? 0 : -2;
}

static esp_err_t a_lora_aprs_rx(uint32_t hz, uint8_t sf, uint32_t bw_hz)
{
    ls_lora_cfg_t cfg;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) cfg = *cur; else ls_lora_cfg_default(&cfg);
    cfg.freq_hz = hz; cfg.sf = sf; cfg.bw_hz = bw_hz; cfg.cr = 5; cfg.preamble = 8;
    cfg.sync_word = 0x12; cfg.crc_on = true; cfg.invert_iq = false; cfg.implicit_rx_bytes = 0;
    esp_err_t e = ls_lora_configure(&cfg);
    if (e == ESP_OK) e = ls_lora_receive();
    return e;
}

typedef struct { uint32_t hash; int64_t at; } seen_t;

static bool dup_check(seen_t *s, size_t ns, const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    const int64_t now = esp_timer_get_time();
    size_t old = 0;
    for (size_t i = 0; i < ns; i++) {
        if (s[i].hash == h && now - s[i].at < 30000000) return true;
        if (s[i].at < s[old].at) old = i;
    }
    s[old].hash = h; s[old].at = now;
    return false;
}

/* Prints a TNC2 line from a LoRa payload, unprintables as '.'. */
static void print_tnc2(const uint8_t *t, size_t n)
{
    for (size_t i = 0; i < n && i < 200; i++) putchar(t[i] >= 32 && t[i] < 127 ? t[i] : '.');
}

static int cmd_gate(uint32_t lora_hz, uint32_t afsk_hz, const char *gate, unsigned secs, int dbm, uint8_t sf, uint32_t bw_hz)
{
    if (!hold_a()) { printf("lrb aprs gate: mesh holds radio A\n"); return 1; }
    ls_lora_cfg_t saved;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) saved = *cur; else ls_lora_cfg_default(&saved);
    int rc = 1;
    if (a_lora_aprs_rx(lora_hz, sf, bw_hz) != ESP_OK) { printf("lrb aprs gate: radio A LoRa setup failed\n"); goto out; }
    printf("lrb aprs gate: A hears LoRa APRS %.4f MHz SF%u BW%lu -> B sends AFSK %.4f MHz %d dBm as %s*, %u s (any key ends)\n",
           lora_hz / 1e6, sf, (unsigned long)bw_hz, afsk_hz / 1e6, dbm, gate, secs);
    static seen_t seen[16];
    memset(seen, 0, sizeof seen);
    uint8_t buf[256], frame[FRAME_MAX];
    unsigned heard = 0, gated = 0, bad = 0;
    const int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        float rssi = 0, snr = 0;
        const int n = ls_lora_poll(buf, sizeof buf - 1, &rssi, &snr);
        if (n < 0) { bad++; continue; }
        if (!n) { vTaskDelay(pdMS_TO_TICKS(20)); if (key_pressed()) break; continue; }
        heard++;
        printf("  LoRa %.0f dBm SNR %.1f: ", (double)rssi, (double)snr);
        print_tnc2(buf, (size_t)n);
        if (n < 4 || memcmp(buf, LORA_APRS_HDR, 3)) { printf("  (not LoRa APRS)\n"); continue; }
        const size_t len = tnc2_to_ax25(frame, (const char *)buf + 3, (size_t)n - 3, gate);
        if (!len) { printf("  (not gated: bad or looped)\n"); continue; }
        if (dup_check(seen, 16, frame + 14, len - 14)) { printf("  (duplicate)\n"); continue; }
        const int ms = send_frame(afsk_hz, dbm, frame, len, false);
        printf("  -> AFSK %d ms\n", ms);
        if (ms > 0) gated++;
    }
    printf("lrb aprs gate: %u LoRa packets heard, %u gated to AFSK, %u CRC/header errors\n", heard, gated, bad);
    rc = 0;
out:
    (void)ls_lora_configure(&saved);
    ls_mesh_radio_hold_bg(false);
    return rc;
}

/* In-box: B plays a LoRa APRS tracker, A gates it, B sends the AFSK, and A
   (moved to its FM route for the moment) decodes that with LakeShark's
   APRS decoder. Every link of the gateway runs, once per packet. */
static int cmd_gatetest(uint32_t lora_hz, uint32_t afsk_hz, unsigned n, int dbm, uint8_t sf, uint32_t bw_hz, uint8_t bw_code)
{
    if (n < 1) n = 1;
    if (n > 16) n = 16;
    loop_t *l = heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!l) return 1;
    l->dm = lrb_fmdemod_new(TEST_OFF_HZ);
    l->aprs = aprs_create(loop_packet, l);
    l->de_a = 1.0f - expf(-1.0f / (FS * 750e-6f));
    int rc = 1;
    if (!l->dm || !l->aprs) { printf("lrb aprs gatetest: no memory\n"); goto done; }
    if (!hold_a()) { printf("lrb aprs gatetest: mesh holds radio A\n"); goto done; }
    ls_lora_cfg_t saved;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) saved = *cur; else ls_lora_cfg_default(&saved);
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    unsigned rx_ok = 0, end_ok = 0;
    printf("lrb aprs gatetest: B -> LoRa APRS %.4f MHz SF%u -> A gates -> B AFSK %.4f MHz -> A decodes; %u packets, %d dBm\n",
           lora_hz / 1e6, sf, afsk_hz / 1e6, n, dbm);
    for (unsigned k = 0; k < n; k++) {
        char pkt[128];
        const int pl = snprintf(pkt, sizeof pkt, LORA_APRS_HDR "N0CALL-9>APLRT1,WIDE1-1:!2622.50N/08149.70W[LoRa tracker #%u", k);
        if (a_lora_aprs_rx(lora_hz, sf, bw_hz) != ESP_OK) { printf("  #%u: A LoRa setup failed\n", k); break; }
        const int64_t t_tx = esp_timer_get_time();
        const int be = b_lora_send(lora_hz, dbm, sf, bw_code, bw_hz, (const uint8_t *)pkt, (size_t)pl);
        if (be) { printf("  #%u: B LoRa send failed %d\n", k, be); break; }
        const int64_t air_ms = (esp_timer_get_time() - t_tx) / 1000;
        uint8_t buf[256], frame[FRAME_MAX];
        int got = 0;
        float rssi = 0, snr = 0;
        const int64_t end = esp_timer_get_time() + 1500000;
        while (esp_timer_get_time() < end && got <= 0) {
            got = ls_lora_poll(buf, sizeof buf - 1, &rssi, &snr);
            if (got <= 0) vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (got <= 0) { printf("  #%u: LoRa %lld ms on air, A heard nothing (%d)\n", k, (long long)air_ms, got); continue; }
        rx_ok++;
        const size_t len = got > 3 && !memcmp(buf, LORA_APRS_HDR, 3) ?
            tnc2_to_ax25(frame, (const char *)buf + 3, (size_t)got - 3, "N0CALL-10") : 0;
        if (!len) { printf("  #%u: A heard %d bytes but did not gate them\n", k, got); continue; }
        /* A to its FM route on the AFSK channel, then B sends */
        const unsigned before = atomic_load(&l->decoded);
        l->seen = 0;
        if (lr_wf_start_consumer(afsk_hz - TEST_OFF_HZ, loop_consume, l) != ESP_OK) { printf("  #%u: A FM capture did not start\n", k); break; }
        vTaskDelay(pdMS_TO_TICKS(300));
        const int ms = send_frame(afsk_hz, dbm, frame, len, false);
        vTaskDelay(pdMS_TO_TICKS(200));
        lr_wf_stats st;
        lr_wf_stop_if_stats(loop_consume, l, &st);
        const bool ok = atomic_load(&l->decoded) > before && (l->seen >> k & 1);
        end_ok += ok;
        printf("  #%u: LoRa %lld ms, A %.0f dBm SNR %.1f -> AFSK %u bytes %d ms -> A decoded: %s\n", k, (long long)air_ms,
               (double)rssi, (double)snr, (unsigned)len, ms, ok ? l->last : "NOTHING");
        if (key_pressed()) break;
    }
    printf("lrb aprs gatetest: LoRa received %u of %u, through the gateway and decoded as AFSK %u of %u\n", rx_ok, n, end_ok, n);
    rc = 0;
    lr_wf_set_wide_chip(chip_was);
    (void)ls_lora_configure(&saved);
    ls_mesh_radio_hold_bg(false);
done:
    if (l->aprs) aprs_destroy(l->aprs);
    heap_caps_free(l->dm);
    heap_caps_free(l);
    return rc;
}

/* ---- AFSK APRS -> LoRa APRS (the other direction) --------------------------- */

static size_t addr_str(const uint8_t *a, char *out)
{
    size_t k = 0;
    for (int i = 0; i < 6; i++) { const char c = (char)(a[i] >> 1); if (c != ' ') out[k++] = c; }
    const unsigned ssid = (a[6] >> 1) & 15;
    if (ssid) k += (size_t)sprintf(out + k, "-%u", ssid);
    out[k] = 0;
    return k;
}

/* AX.25 frame (FCS included) -> TNC2 text with `gate` as a used digipeater
   (WIDE1-1 consumed). 0: not a UI frame, or already through this gate. */
static size_t ax25_to_tnc2(char *out, size_t cap, const uint8_t *f, size_t n, const char *gate)
{
    if (n < 18) return 0;
    n -= 2;
    char dst[12], src[12], digi[8][12];
    bool h[8] = { 0 };
    addr_str(f, dst);
    addr_str(f + 7, src);
    size_t off = 14;
    int nd = 0, last_h = -1;
    while (!(f[off - 1] & 1)) {
        if (nd == 8 || off + 7 > n) return 0;
        addr_str(f + off, digi[nd]);
        h[nd] = f[off + 6] & 0x80;
        if (h[nd]) last_h = nd;
        if (gate && !strcasecmp(digi[nd], gate)) return 0;
        off += 7; nd++;
    }
    if (off + 2 > n || (f[off] & 0xEF) != 0x03 || f[off + 1] != 0xF0) return 0;
    int w = snprintf(out, cap, "%s>%s", src, dst);
    for (int i = 0; i <= last_h; i++) w += snprintf(out + w, cap - (size_t)w, ",%s%s", digi[i], i == last_h ? "*" : "");
    if (gate) w += snprintf(out + w, cap - (size_t)w, ",%s*", gate);
    int first = last_h + 1;
    if (gate && first < nd && !strcasecmp(digi[first], "WIDE1-1")) first++;
    for (int i = first; i < nd; i++) w += snprintf(out + w, cap - (size_t)w, ",%s", digi[i]);
    if ((size_t)w + 1 + (n - off - 2) >= cap) return 0;
    out[w++] = ':';
    memcpy(out + w, f + off + 2, n - off - 2);
    w += (int)(n - off - 2);
    out[w] = 0;
    return (size_t)w;
}

/* Frames from A's decoder, handed from its capture task to the gate loop. */
typedef struct mbox_s {
    uint8_t f[4][FRAME_MAX];
    size_t n[4];
    atomic_uint wr, rd;
    atomic_uint lost;
} mbox_t;

static void mbox_hook(const uint8_t *frame, size_t n, void *user)
{
    mbox_t *m = ((loop_t *)user)->mbox;
    if (!m || n > FRAME_MAX) return;
    const unsigned w = atomic_load(&m->wr);
    if (w - atomic_load(&m->rd) >= 4) { atomic_fetch_add(&m->lost, 1); return; }
    memcpy(m->f[w % 4], frame, n);
    m->n[w % 4] = n;
    atomic_store(&m->wr, w + 1);
}

static int lora_aprs_send(uint32_t hz, int dbm, uint8_t sf, uint32_t bw_hz, uint8_t bw_code, const char *tnc2, size_t tl)
{
    uint8_t pkt[256];
    if (tl + 3 > sizeof pkt) return -1;
    memcpy(pkt, LORA_APRS_HDR, 3);
    memcpy(pkt + 3, tnc2, tl);
    return b_lora_send(hz, dbm, sf, bw_code, bw_hz, pkt, tl + 3);
}

static int cmd_rgate(uint32_t afsk_hz, uint32_t lora_hz, const char *gate, unsigned secs, int dbm, uint8_t sf,
                     uint32_t bw_hz, uint8_t bw_code)
{
    loop_t *l = heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mbox_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int rc = 1;
    if (!l || !m) goto done;
    l->mbox = m;
    l->dm = lrb_fmdemod_new(TEST_OFF_HZ);
    l->aprs = aprs_create(loop_packet, l);
    l->de_a = 1.0f - expf(-1.0f / (FS * 750e-6f));
    if (!l->dm || !l->aprs) goto done;
    aprs_set_frame_hook(l->aprs, mbox_hook, l);
    if (!hold_a()) { printf("lrb aprs rgate: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(afsk_hz - TEST_OFF_HZ, loop_consume, l) != ESP_OK) printf("lrb aprs rgate: radio A capture did not start\n");
    else {
        printf("lrb aprs rgate: A hears AFSK APRS %.4f MHz -> B sends LoRa APRS %.4f MHz SF%u %d dBm as %s*, %u s (any key ends)\n",
               afsk_hz / 1e6, lora_hz / 1e6, sf, dbm, gate, secs);
        static seen_t seen[16];
        memset(seen, 0, sizeof seen);
        unsigned heard = 0, gated = 0;
        const int64_t t0 = esp_timer_get_time();
        while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
            if (atomic_load(&m->rd) == atomic_load(&m->wr)) { vTaskDelay(pdMS_TO_TICKS(20)); if (key_pressed()) break; continue; }
            const unsigned r = atomic_load(&m->rd);
            char t[300];
            const size_t tl = ax25_to_tnc2(t, sizeof t, m->f[r % 4], m->n[r % 4], gate);
            atomic_store(&m->rd, r + 1);
            heard++;
            if (!tl) { printf("  AFSK frame not gated (not UI, or looped)\n"); continue; }
            if (dup_check(seen, 16, (const uint8_t *)t, tl)) continue;
            const int e = lora_aprs_send(lora_hz, dbm, sf, bw_hz, bw_code, t, tl);
            printf("  AFSK %s -> LoRa %s\n", t, e ? "FAILED" : "sent");
            if (!e) gated++;
        }
        lr_wf_stats st;
        lr_wf_stop_if_stats(loop_consume, l, &st);
        printf("lrb aprs rgate: %u AFSK packets heard, %u gated to LoRa, %u lost in the hand-off\n", heard, gated, atomic_load(&m->lost));
        rc = 0;
    }
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (l && l->aprs) aprs_destroy(l->aprs);
    if (l) heap_caps_free(l->dm);
    heap_caps_free(l);
    heap_caps_free(m);
    return rc;
}

/* In-box, the other way round: B sends AFSK, A decodes it (frame hook), the
   gateway turns it into LoRa APRS, B sends that, and A (moved to LoRa)
   receives it and compares the text. */
static int cmd_rgatetest(uint32_t afsk_hz, uint32_t lora_hz, unsigned n, int dbm, uint8_t sf, uint32_t bw_hz, uint8_t bw_code)
{
    if (n < 1) n = 1;
    if (n > 16) n = 16;
    loop_t *l = heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mbox_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int rc = 1;
    if (!l || !m) goto done;
    l->mbox = m;
    l->dm = lrb_fmdemod_new(TEST_OFF_HZ);
    l->aprs = aprs_create(loop_packet, l);
    l->de_a = 1.0f - expf(-1.0f / (FS * 750e-6f));
    if (!l->dm || !l->aprs) goto done;
    aprs_set_frame_hook(l->aprs, mbox_hook, l);
    if (!hold_a()) { printf("lrb aprs rgatetest: mesh holds radio A\n"); goto done; }
    ls_lora_cfg_t saved;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) saved = *cur; else ls_lora_cfg_default(&saved);
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    unsigned dec = 0, ok = 0;
    printf("lrb aprs rgatetest: B AFSK %.4f MHz -> A decodes -> B LoRa APRS %.4f MHz SF%u -> A receives; %u packets\n",
           afsk_hz / 1e6, lora_hz / 1e6, sf, n);
    uint8_t frame[FRAME_MAX];
    for (unsigned k = 0; k < n; k++) {
        char info[64];
        snprintf(info, sizeof info, "!2622.50N/08149.70W>VHF tracker #%u", k);
        const size_t len = ax25_ui(frame, "N0CALL-5", "WIDE1-1,WIDE2-1", info);
        atomic_store(&m->rd, atomic_load(&m->wr));
        if (lr_wf_start_consumer(afsk_hz - TEST_OFF_HZ, loop_consume, l) != ESP_OK) { printf("  #%u: A FM capture did not start\n", k); break; }
        vTaskDelay(pdMS_TO_TICKS(300));
        (void)send_frame(afsk_hz, dbm, frame, len, false);
        vTaskDelay(pdMS_TO_TICKS(200));
        lr_wf_stats st;
        lr_wf_stop_if_stats(loop_consume, l, &st);
        if (atomic_load(&m->rd) == atomic_load(&m->wr)) { printf("  #%u: A did not decode the AFSK\n", k); continue; }
        dec++;
        const unsigned r = atomic_load(&m->rd);
        char t[300];
        const size_t tl = ax25_to_tnc2(t, sizeof t, m->f[r % 4], m->n[r % 4], "N0CALL-10");
        atomic_store(&m->rd, r + 1);
        if (!tl) { printf("  #%u: decoded but not gated\n", k); continue; }
        if (a_lora_aprs_rx(lora_hz, sf, bw_hz) != ESP_OK) { printf("  #%u: A LoRa setup failed\n", k); break; }
        const int e = lora_aprs_send(lora_hz, dbm, sf, bw_hz, bw_code, t, tl);
        uint8_t buf[256];
        int got = 0;
        float rssi = 0, snr = 0;
        const int64_t end = esp_timer_get_time() + 1500000;
        while (!e && esp_timer_get_time() < end && got <= 0) {
            got = ls_lora_poll(buf, sizeof buf - 1, &rssi, &snr);
            if (got <= 0) vTaskDelay(pdMS_TO_TICKS(10));
        }
        const bool same = got == (int)tl + 3 && !memcmp(buf, LORA_APRS_HDR, 3) && !memcmp(buf + 3, t, tl);
        ok += same;
        printf("  #%u: AFSK decoded -> LoRa \"%s\" -> A %s (%.0f dBm SNR %.1f)\n", k, t,
               e ? "B SEND FAILED" : same ? "received, identical" : got > 0 ? "received, DIFFERENT" : "heard NOTHING",
               (double)rssi, (double)snr);
        if (key_pressed()) break;
    }
    printf("lrb aprs rgatetest: AFSK decoded %u of %u, through the gateway and received as LoRa APRS %u of %u\n", dec, n, ok, n);
    rc = 0;
    lr_wf_set_wide_chip(chip_was);
    (void)ls_lora_configure(&saved);
    ls_mesh_radio_hold_bg(false);
done:
    if (l && l->aprs) aprs_destroy(l->aprs);
    if (l) heap_caps_free(l->dm);
    heap_caps_free(l);
    heap_caps_free(m);
    return rc;
}

/* ---- console ------------------------------------------------------------ */

static void usage(void)
{
    printf("usage: lrb aprs send <MHz> <CALL[-n]> <info...> [dbm N] [path P|none] [flat] [every s] [count n]\n"
           "       lrb aprs pos  <MHz> <CALL[-n]> <lat> <lon> [comment...] [sym XY] (same options)\n"
           "       lrb aprs test [MHz] [n] [dbm N] [pa N] [flat]\n"
           "       lrb aprs gate <LoRa MHz> <AFSK MHz> <GATECALL> [secs N] [dbm N] [sf N] [bw kHz]\n"
           "       lrb aprs gatetest [LoRa MHz] [AFSK MHz] [n] [dbm N] [pa N] [sf N] [bw kHz]\n"
           "       lrb aprs rgate <AFSK MHz> <LoRa MHz> <GATECALL> [secs N] [dbm N] [sf N] [bw kHz]\n"
           "       lrb aprs rgatetest [AFSK MHz] [LoRa MHz] [n] [dbm N] [pa N] [sf N] [bw kHz]\n");
}

int lrb_aprs_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    int dbm = -9, slices = 0;
    bool flat = false;
    unsigned every = 0, count = 1;
    const char *path = "WIDE1-1,WIDE2-1";
    char table = '/', sym = '[';
    uint8_t sf = 12;
    float bw_khz = 125;
    unsigned secs = 600;
    const char *pos[12];
    int np = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "dbm") && i + 1 < argc) { dbm = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "pa") && i + 1 < argc) { slices = atoi(argv[++i]) & 7; continue; }
        if (!strcmp(argv[i], "path") && i + 1 < argc) { path = argv[++i]; if (!strcmp(path, "none")) path = ""; continue; }
        if (!strcmp(argv[i], "every") && i + 1 < argc) { every = (unsigned)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "count") && i + 1 < argc) { count = (unsigned)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "sym") && i + 1 < argc && strlen(argv[i + 1]) == 2) { table = argv[i + 1][0]; sym = argv[i + 1][1]; i++; continue; }
        if (!strcmp(argv[i], "flat")) { flat = true; continue; }
        if (!strcmp(argv[i], "sf") && i + 1 < argc) { sf = (uint8_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "bw") && i + 1 < argc) { bw_khz = (float)atof(argv[++i]); continue; }
        if (!strcmp(argv[i], "secs") && i + 1 < argc) { secs = (unsigned)atoi(argv[++i]); continue; }
        if (np < 12) pos[np++] = argv[i];
    }
    if (dbm < -9 || dbm > 22) { printf("lrb aprs: dbm -9..22\n"); return 1; }
    lrb_fmtx_set_slices(slices);
    if (!strcmp(sub, "test")) {
        const uint32_t hz = np > 0 ? (uint32_t)lrint(atof(pos[0]) * 1e6) : 915000000u;
        const unsigned n = np > 1 ? (unsigned)atoi(pos[1]) : 5;
        const int rc = cmd_test(hz, n, dbm, flat);
        lrb_fmtx_set_slices(0);
        return rc;
    }
    if (!strcmp(sub, "gate") || !strcmp(sub, "gatetest") || !strcmp(sub, "rgate") || !strcmp(sub, "rgatetest")) {
        const lr20xx_lora_bw_t bw = lr20xx_lora_bw_nearest((uint32_t)lrintf(bw_khz * 1000.0f));
        if (sf < 5 || sf > 12) { printf("lrb aprs: sf 5..12\n"); lrb_fmtx_set_slices(0); return 1; }
        int rc;
        if (!strcmp(sub, "rgate")) {
            if (np < 3) { usage(); lrb_fmtx_set_slices(0); return 1; }
            rc = cmd_rgate((uint32_t)lrint(atof(pos[0]) * 1e6), (uint32_t)lrint(atof(pos[1]) * 1e6), pos[2], secs, dbm, sf,
                           bw.hz, bw.code);
        } else if (!strcmp(sub, "rgatetest")) {
            rc = cmd_rgatetest(np > 0 ? (uint32_t)lrint(atof(pos[0]) * 1e6) : 915010000u,
                               np > 1 ? (uint32_t)lrint(atof(pos[1]) * 1e6) : 914500000u,
                               np > 2 ? (unsigned)atoi(pos[2]) : 3, dbm, sf, bw.hz, bw.code);
        } else if (!strcmp(sub, "gate")) {
            if (np < 3) { usage(); lrb_fmtx_set_slices(0); return 1; }
            rc = cmd_gate((uint32_t)lrint(atof(pos[0]) * 1e6), (uint32_t)lrint(atof(pos[1]) * 1e6), pos[2], secs, dbm, sf, bw.hz);
        } else {
            rc = cmd_gatetest(np > 0 ? (uint32_t)lrint(atof(pos[0]) * 1e6) : 914500000u,
                              np > 1 ? (uint32_t)lrint(atof(pos[1]) * 1e6) : 915010000u,
                              np > 2 ? (unsigned)atoi(pos[2]) : 3, dbm, sf, bw.hz, bw.code);
        }
        lrb_fmtx_set_slices(0);
        return rc;
    }
    const bool is_pos = !strcmp(sub, "pos");
    if ((strcmp(sub, "send") && !is_pos) || np < (is_pos ? 4 : 3)) { usage(); lrb_fmtx_set_slices(0); return 1; }
    const uint32_t hz = (uint32_t)lrint(atof(pos[0]) * 1e6);
    char info[256] = "";
    if (is_pos) {
        char comment[128] = "";
        for (int i = 4; i < np; i++) {
            if (i > 4) strlcat(comment, " ", sizeof comment);
            strlcat(comment, pos[i], sizeof comment);
        }
        if (!pos_info(info, sizeof info, atof(pos[2]), atof(pos[3]), table, sym, comment)) {
            printf("lrb aprs: bad position\n"); lrb_fmtx_set_slices(0); return 1;
        }
    } else {
        for (int i = 2; i < np; i++) {
            if (i > 2) strlcat(info, " ", sizeof info);
            strlcat(info, pos[i], sizeof info);
        }
    }
    uint8_t frame[FRAME_MAX];
    const size_t len = ax25_ui(frame, pos[1], path, info);
    if (!len) { printf("lrb aprs: bad call, path or info\n"); lrb_fmtx_set_slices(0); return 1; }
    if (count < 1) count = 1;
    int rc = 0;
    for (unsigned k = 0; k < count; k++) {
        const int ms = send_frame(hz, dbm, frame, len, flat);
        if (ms < 0) { printf("lrb aprs: send failed %d\n", ms); rc = 1; break; }
        printf("lrb aprs: %s>%s%s%s:%s  %.4f MHz %d dBm, %u bytes, %d ms on air (%u/%u)\n", pos[1], TOCALL,
               *path ? "," : "", path, info, hz / 1e6, dbm, (unsigned)len, ms, k + 1, count);
        if (k + 1 < count) {
            const int64_t until = esp_timer_get_time() + (int64_t)(every ? every : 10) * 1000000;
            bool stop = false;
            while (esp_timer_get_time() < until) { vTaskDelay(pdMS_TO_TICKS(50)); if (key_pressed()) { stop = true; break; } }
            if (stop) break;
        }
    }
    lrb_fmtx_set_slices(0);
    return rc;
}

/* ---- for the chip's own receiver (lrb_chip.c) ------------------------------ */

/* Radio A's APRS receiver (FM demodulator, de-emphasis, LakeShark's decoder
   on the P4) as a frame source: each new frame, FCS included, goes to hook
   from A's capture task. */
static loop_t *s_arx;
static bool s_arx_chip_was;

bool lrb_aprs_a_start(uint32_t hz, void (*hook)(const uint8_t *, size_t, void *), void *user)
{
    if (s_arx) return false;
    loop_t *l = heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!l) return false;
    l->dm = lrb_fmdemod_new(TEST_OFF_HZ);
    l->aprs = aprs_create(loop_packet, l);
    l->de_a = 1.0f - expf(-1.0f / (FS * 750e-6f));
    if (!l->dm || !l->aprs || !hold_a()) goto fail;
    aprs_set_frame_hook(l->aprs, hook, user);
    s_arx_chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(hz - TEST_OFF_HZ, loop_consume, l) != ESP_OK) {
        lr_wf_set_wide_chip(s_arx_chip_was);
        ls_mesh_radio_hold_bg(false);
        goto fail;
    }
    s_arx = l;
    return true;
fail:
    if (l->aprs) aprs_destroy(l->aprs);
    heap_caps_free(l->dm);
    heap_caps_free(l);
    return false;
}

void lrb_aprs_a_stop(unsigned *blocks, unsigned *resets)
{
    loop_t *l = s_arx;
    if (!l) return;
    lr_wf_stats st;
    lr_wf_stop_if_stats(loop_consume, l, &st);
    lr_wf_set_wide_chip(s_arx_chip_was);
    ls_mesh_radio_hold_bg(false);
    if (blocks) *blocks = atomic_load(&l->blocks);
    if (resets) *resets = atomic_load(&l->resets);
    aprs_destroy(l->aprs);
    heap_caps_free(l->dm);
    heap_caps_free(l);
    s_arx = NULL;
}

size_t lrb_aprs_ui(uint8_t *f, const char *src, const char *path, const char *info) { return ax25_ui(f, src, path, info); }

/* AX.25 frame (FCS included) as TNC2 text, as received. */
size_t lrb_aprs_tnc2(char *out, size_t cap, const uint8_t *f, size_t n) { return ax25_to_tnc2(out, cap, f, n, NULL); }

/* The packet as 25 kHz AFSK audio: `pre` flags, the frame (FCS included), the
   tail flags. PSRAM; the caller frees it. */
int16_t *lrb_aprs_audio(const uint8_t *frame, size_t len, unsigned pre, bool flat, size_t *n)
{
    bits_t b = { .cap = (pre + TAIL_FLAGS) * 8 + len * 10 + 16 };
    b.b = heap_caps_malloc(b.cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b.b) return NULL;
    for (unsigned i = 0; i < pre; i++) put_flag(&b);
    for (size_t i = 0; i < len; i++) put_byte(&b, frame[i]);
    for (int i = 0; i < TAIL_FLAGS; i++) put_flag(&b);
    afsk_t a;
    afsk_init(&a, &b, flat);
    const size_t cap = b.n * FS / BAUD + 64;
    int16_t *pcm = ls_mem_plain(heap_caps_malloc(cap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (pcm) *n = afsk_gen(&a, pcm, cap);
    heap_caps_free(b.b);
    return pcm;
}
