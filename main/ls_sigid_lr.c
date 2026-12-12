#include "ls_sigid_lr.h"
#include "ls_sigid_live.h"
#include "sigid_channel.h"
#include "lr_wf_session.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "ls_mesh.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#define RATE 125000
#define PS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static esp_err_t hold(const atomic_bool *cancel)
{
    if (ls_lora_chip() != LS_LORA_CHIP_LR20XX) return ESP_ERR_NOT_SUPPORTED;
    int64_t end = esp_timer_get_time()+1000000;
    do {
        if (cancel && atomic_load(cancel)) break;
        if (ls_mesh_radio_hold(true)) return ESP_OK;
        vTaskDelay(1);
    } while (esp_timer_get_time() < end);
    ls_mesh_radio_hold(false);
    return ESP_ERR_INVALID_STATE;
}

typedef struct {
    uint8_t *iq;
    unsigned goal;
    atomic_uint used;
    atomic_bool gap;
} capture_t;

static void collect(void *ctx, const uint8_t *p, size_t n, bool spare)
{
    (void)spare;
    capture_t *c = ctx;
    unsigned at = atomic_load(&c->used);
    if (at >= c->goal) return;
    if (!p || n%4) {
        if (at) atomic_store(&c->gap, true);
        return;
    }
    if (n > c->goal-at) n = c->goal-at;
    memcpy(c->iq+at, p, n);
    atomic_store(&c->used, at+n);
}

static esp_err_t acquire(capture_t *c, uint32_t hz, unsigned ms, const atomic_bool *cancel)
{
    esp_err_t err = hold(cancel);
    if (err) return err;
    err = lr_wf_start_consumer(hz, collect, c);
    if (!err) {
        int64_t end = esp_timer_get_time() + (ms+2000)*1000;
        lr_wf_stats stats = {0};
        while (atomic_load(&c->used) < c->goal && !atomic_load(&c->gap) && esp_timer_get_time() < end) {
            if (cancel && atomic_load(cancel)) { err = ESP_ERR_INVALID_STATE; break; }
            lr_wf_get_stats(&stats);
            if (stats.done || stats.gaps) break;
            vTaskDelay(1);
        }
        if (!lr_wf_stop_if_stats(collect, c, &stats)) err = ESP_ERR_INVALID_STATE;
        else if (stats.error) err = stats.error;
        else if (stats.gaps || atomic_load(&c->gap)) err = ESP_ERR_INVALID_RESPONSE;
        else if (atomic_load(&c->used) != c->goal) err = ESP_ERR_TIMEOUT;
    }
    ls_mesh_radio_hold(false);
    return err;
}

/* sigid --save: the capture as classified, raw int16 I/Q pairs at RATE, so
   real signals can be replayed into the host tests and the classifier tuned
   on what the LR2021 actually delivers. */
static char s_saved[64];
static void save_capture(const void *iq, size_t bytes, uint32_t hz)
{
    s_saved[0] = 0;
    mkdir("/sdcard/sigid", 0775);
    char path[64];
    snprintf(path, sizeof(path), "/sdcard/sigid/cap_%lu_%lld.iq16", (unsigned long)(hz / 1000),
             (long long)(esp_timer_get_time() / 1000000));
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const bool ok = fwrite(iq, 1, bytes, f) == bytes;
    if (fclose(f) == 0 && ok) snprintf(s_saved, sizeof(s_saved), "%s", path);
}

static esp_err_t capture(uint32_t hz, unsigned ms, sigid_result_t *out, const atomic_bool *cancel, bool save)
{
    if (ls_lora_chip() != LS_LORA_CHIP_LR20XX) return ESP_ERR_NOT_SUPPORTED;
    if (!out || ms < 5 || ms > 2000 || !ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz))
        return ESP_ERR_INVALID_ARG;
    capture_t c = {.goal = ms*(RATE/1000)*4};
    c.iq = heap_caps_malloc(c.goal, PS);
    esp_err_t err = c.iq ? acquire(&c, hz, ms, cancel) : ESP_ERR_NO_MEM;
    if (!err && save) save_capture(c.iq, c.goal, hz);
    if (!err && !(cancel && atomic_load(cancel)))
        err = sigid_classify_buffer((const int16_t *)c.iq, c.goal/4, RATE, hz, out);
    free(c.iq);
    return err;
}

esp_err_t ls_sigid_capture(uint32_t hz, unsigned ms, sigid_result_t *out)
{
    return capture(hz, ms, out, NULL, false);
}

esp_err_t ls_sigid_capture_cancelable(uint32_t hz, unsigned ms, sigid_result_t *out, const atomic_bool *cancel)
{
    return capture(hz, ms, out, cancel, false);
}

typedef struct { bool tried, hit; } cad_result_t;

static bool cad_hit(void *ctx, unsigned tried, int hit, int64_t us)
{
    (void)us;
    cad_result_t *r = ctx;
    r->tried |= tried != 0;
    r->hit = hit == 0;
    return hit < 0;
}

esp_err_t ls_sigid_confirm(sigid_result_t *out, unsigned ms)
{
    if (!out || ms < 100 || ms > 2000) return ESP_ERR_INVALID_ARG;
    bool lora = out->modulation == SIGID_LORA && out->features.sf >= 5 && out->features.sf <= 12 &&
                out->features.lora_bw_hz;
    if (out->context.frequency_hz > UINT32_MAX) return ESP_ERR_NOT_SUPPORTED;
    uint32_t hz = out->context.frequency_hz;
    unsigned channel = 0;
    if (out->modulation == SIGID_WIDE && hz >= 2404995000u && hz <= 2480005000u) {
        unsigned idx = (hz-2400000000u+2500000u)/5000000u;
        int delta = (int)(hz-2400000000u)-(int)(idx*5000000u);
        if (abs(delta) <= 5000) channel = 10+idx;
    }
    if (!lora && !channel) return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err = hold(NULL);
    if (err) return err;
    bool hit = false;
    int64_t end = esp_timer_get_time() + ms*1000;
    if (lora) {
        cad_result_t cad = {0};
        lr20xx_chip_chan_t ch = {.hz = hz, .sf = out->features.sf, .bw_hz = out->features.lora_bw_hz};
        lr20xx_chip_scan_cfg_t cfg = {.chans = &ch, .n = 1, .cad_symbols = 1, .cad_flags = 0x10,
                                      .cad_deadline_us = end};
        err = lr20xx_chip_cad_scan(&cfg, cad_hit, &cad, NULL);
        if (!err && !cad.tried) err = ESP_ERR_TIMEOUT;
        hit = cad.hit;
    } else {
        err = lr20xx_zb_listen(channel);
        if (!err) {
            lr20xx_zb_frame_t frame;
            while (!hit && esp_timer_get_time() < end) {
                if (lr20xx_zb_read(&frame)) hit = frame.channel == channel && frame.fcs_ok;
                else vTaskDelay(1);
            }
            err = lr20xx_zb_stop();
        }
    }
    ls_mesh_radio_hold(false);
    if (err) return err;
    if (!hit) return ESP_ERR_NOT_FOUND;
    sigid_confirm_phy(out, lora ? SIGID_LORA : SIGID_154);
    return ESP_OK;
}

void ls_sigid_print(const sigid_result_t *r, unsigned ms)
{
    const sigid_features_t *f = &r->features;
    printf("%.6f MHz %u ms %s, %s pack (%u rows, %u skipped)%s%s\n", r->center_hz/1e6, ms, sigid_class_name(r->modulation),
           r->custom_pack ? "card" : "built-in", r->pack_rows, r->pack_skipped, r->context.cc[0] ? ", country " : "",
           r->context.cc);
    printf("BW -10/-20 dB %.0f/%.0f Hz (%.0f Hz bins%s), AM depth %.2f, on/off %.1f dB, duty %.2f, %s\n",
           f->bw10_hz, f->bw20_hz, f->resolution_hz, f->band_limited ? ", slice limited" : "",
           f->am_depth, f->contrast_db, f->duty, f->continuous ? "continuous" : "bursty");
    printf("%lu runs, longest on/off %.2f/%.2f ms, %u tones", (unsigned long)f->bursts, f->burst_ms, f->gap_ms, f->tones);
    for (unsigned j = 0; j < f->tones; j++) printf(" %.0f", f->tone_hz[j]);
    printf(" Hz, spacing %.0f Hz, deviation %.0f Hz, rate %.1f Bd\n", f->spacing_hz, f->deviation_hz, f->symbol_hz);
    printf("sweep %.0f Hz/s SF%u BW %lu Hz, audio %.2f Bell %.2f, phase flips %lu\n",
           f->sweep_hz_s, f->sf, (unsigned long)f->lora_bw_hz, f->audio_fraction, f->bell_fraction, (unsigned long)f->phase_flips);
    static const char *const tags[] = {"envelope","tones","sweep","audio","phase","frequency","width","clock","pattern","energy","native",
                                       "timing","region","licensed","learned","shift"};
    for (unsigned j = 0; j < r->count; j++) {
        printf("%u. %s %u/100", j+1, r->top[j].label, r->top[j].confidence);
        for (unsigned k = 0; k < sizeof(tags)/sizeof(*tags); k++)
            if (r->top[j].evidence & (1u << k)) printf(" %s", tags[k]);
        putchar('\n');
        if (r->top[j].why[0]) printf("   why: %s\n", r->top[j].why);
        if (r->top[j].who[0]) printf("   who: %s\n", r->top[j].who);
    }
}

int ls_sigid_command(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "now")) {
        if (argc > 4) goto usage;
        char *end;
        double mhz = 0;
        long ms = 300;
        if (argc >= 3) {
            mhz = strtod(argv[2], &end);
            if (end == argv[2] || *end || !isfinite(mhz) || mhz < 0 || mhz > 6000) goto usage;
        }
        if (argc == 4) {
            ms = strtol(argv[3], &end, 10);
            if (end == argv[3] || *end || ms < 5 || ms > 2000) goto usage;
        }
        esp_err_t err = ls_sigid_console_start((uint64_t)llround(mhz*1e6), ms);
        if (err) printf("sigid: %s\n", ls_sigid_reason(err));
        return err != ESP_OK;
    }
    bool save = argc > 2 && !strcmp(argv[argc-1], "--save");
    if (save) argc--;
    bool confirm = argc > 2 && !strcmp(argv[argc-1], "--confirm");
    if (confirm) argc--;
    if (argc < 2 || argc > 3) goto usage;
    char *end;
    double mhz = strtod(argv[1], &end);
    if (end == argv[1] || *end || !isfinite(mhz) || mhz < 104 || mhz > 2740) goto usage;
    long ms = 300;
    if (argc == 3) {
        ms = strtol(argv[2], &end, 10);
        if (end == argv[2] || *end || ms < 5 || ms > 2000) goto usage;
    }
    sigid_result_t r;
    uint32_t hz = (uint32_t)(mhz*1e6+0.5);
    esp_err_t err = save ? capture(hz, ms, &r, NULL, true) : ls_sigid_capture(hz, ms, &r);
    if (err) {
        printf("sigid: %s\n", err == ESP_ERR_NOT_SUPPORTED ? "LR2021 required" : esp_err_to_name(err));
        return 1;
    }
    if (confirm) {
        err = ls_sigid_confirm(&r, 600);
        if (err == ESP_ERR_NOT_FOUND) puts("native listen: no match in this window");
        else if (err == ESP_ERR_NOT_SUPPORTED) puts("native listen: no applicable engine");
        else if (err) printf("native listen: %s\n", esp_err_to_name(err));
    }
    if (save) printf("saved %s\n", s_saved[0] ? s_saved : "nothing (card?)");
    ls_sigid_print(&r, ms);
    return 0;
usage:
    puts("usage: sigid now [MHz] [ms] or sigid <MHz> [ms: 5..2000, default 300] [--confirm] [--save]");
    return 1;
}
