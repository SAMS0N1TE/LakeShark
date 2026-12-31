/* Vaisala RS41 reception with no transmit path: the LR2021's GFSK stream, or
   the SX1262's I/Q through dsp/fsk_bits.h, which hears both polarities at once. */
#include "../ls_experiments.h"
#include "rs41_stream.h"
#include "rs41_store.h"
#include "exp_views.h"
#include "exp_own.h"
#include "ls_lora.h"
#include "ls_sx_slope.h"
#include "fsk_bits.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "ls_textpack.h"
extern const ls_experiment_t exp_rs41;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_hz = 403000000;
static uint32_t s_run_hz;
static bool s_inverted, s_listening, s_pol_locked;
static int64_t s_tune_us, s_good_us, s_progress_us;
static EXT_RAM_BSS_ATTR rs41_decoder_t s_decoder;
static EXT_RAM_BSS_ATTR rs41_stream_t s_stream;
static EXT_RAM_BSS_ATTR uint8_t s_rx[256] __attribute__((aligned(4)));
typedef struct { unsigned good, fixed, bad, encrypted; exp_rate_t rate; } stats_t;
static EXT_RAM_BSS_ATTR stats_t s_stats;
static EXT_RAM_BSS_ATTR fsk_bits_t s_bits;
static bool s_sx;
static uint32_t frequency(void)
{
    portENTER_CRITICAL(&s_lock); uint32_t hz = s_hz; portEXIT_CRITICAL(&s_lock); return hz;
}
static void frame(const rs41_report_t *r, void *arg);
static void sx_byte(void *ctx, uint8_t byte, bool restarted, bool inverted)
{
    (void)ctx;
    if (restarted) { rs41_stream_reset(&s_stream,true); s_inverted = inverted; }
    rs41_stream_feed(&s_stream,&s_decoder,&byte,1,inverted,frame,NULL);
    if (s_stream.collecting) s_progress_us = esp_timer_get_time();
}
static void unlisten(void)
{
    if (s_listening) { if (s_sx) ls_sx_voice_close(); else ls_lora_fsk_end(); }
    s_listening = false;
}
static esp_err_t listen(bool inverted)
{
    unlisten();
    s_progress_us = 0; s_tune_us = esp_timer_get_time(); rs41_stream_reset(&s_stream,false);
    if (s_sx) {
        (void)fsk_bits_init(&s_bits,LS_SX_VOICE_RATE,4800,2400,0x4469481fu,sx_byte,NULL);
        const esp_err_t err = ls_sx_voice_open(s_run_hz);
        s_listening = err == ESP_OK;
        return err;
    }
    const ls_fsk_cfg_t c = {
        .freq_hz = s_run_hz, .bitrate = 4800, .deviation_hz = 2400,
        .bandwidth_hz = ls_lora_fsk_bw_snap(24000), .pulse_shape = 0x05,
        .sync_word = inverted ? ~0x4469481fu : 0x4469481fu,
        .sync_bits = 32, .stream = true,
    };
    esp_err_t err = ls_lora_fsk_begin(&c);
    s_listening = err == ESP_OK; s_inverted = inverted;
    return err;
}
static bool start(char *why, size_t n)
{
    s_sx = LS_BOARD_DEVIATION && ls_lora_fitted() == LS_LORA_CHIP_SX126X;
    if (!s_sx && !(ls_lora_caps() & LS_LORA_CAP_FSK_STREAM)) { LS_SNPUTS(t_exp_rs41_needs_lr2021_fsk_streaming, why, n, "This LoRa chip gives no stream here"); return false; }
    rs41_init(&s_decoder); s_run_hz = frequency(); s_good_us = 0; s_pol_locked = false;
    portENTER_CRITICAL(&s_lock); memset(&s_stats,0,sizeof(s_stats)); portEXIT_CRITICAL(&s_lock);
    esp_err_t err = listen(false);
    if (err != ESP_OK) { snprintf(why,n,"RS41 RX: %s",esp_err_to_name(err)); return false; }
    return true;
}
static void stop(void) { unlisten(); }
static void frame(const rs41_report_t *r, void *arg)
{
    (void)arg; s_good_us = esp_timer_get_time(); s_pol_locked = true;
    rs41_report_t filed = *r;
    filed.hz = s_run_hz;
    rs41_store_put(&filed,s_good_us);
    portENTER_CRITICAL(&s_lock);
    ++s_stats.good; s_stats.fixed += r->corrected; s_stats.bad += r->bad_blocks;
    if (r->encrypted) ++s_stats.encrypted;
    exp_rate_add(&s_stats.rate,s_good_us,1000000,1);
    portEXIT_CRITICAL(&s_lock);
}
static void poll(void)
{
    int64_t now = esp_timer_get_time();
    /* 518 bytes at 4800 bps take 864 ms; allow FIFO/poll margin before expiring stalled collection. */
    if (s_stream.collecting && now-s_progress_us >= 1500000) {
        rs41_stream_reset(&s_stream,false); s_progress_us = 0;
    }
    if (s_sx) {
        /* The ring holds 131 ms; a session the driver gave up on is opened again. */
        bool gap;
        int n = 0;
        for (int k = 0; k < 64 && (n = ls_sx_voice_read((int16_t *)s_rx,sizeof(s_rx)/4,&gap)) > 0; ++k) {
            if (gap) { fsk_bits_reset(&s_bits); rs41_stream_reset(&s_stream,false); }
            fsk_bits_feed(&s_bits,(const int16_t *)s_rx,n);
        }
        if (n < 0 && now-s_tune_us > 1000000) (void)listen(false);
        return;
    }
    bool restarted = false;
    int got = ls_lora_fsk_stream_read(s_rx,sizeof(s_rx),&restarted);
    if (got < 0) rs41_stream_reset(&s_stream,false);
    else if (restarted) { rs41_stream_reset(&s_stream,true); s_progress_us = now; }
    if (got > 0) {
        rs41_stream_feed(&s_stream,&s_decoder,s_rx,(size_t)got,s_inverted,frame,NULL);
        if (s_stream.collecting) s_progress_us = now;
    }
    /* The receiver's polarity is fixed, so it is searched for only until the first good
       frame; after that a quiet spell never restarts the listener (and never hands the
       3 s that follow to the wrong polarity). Never mid-frame either. */
    if (!s_pol_locked && !s_stream.collecting && now-s_tune_us > 3000000) (void)listen(!s_inverted);
}
void exp_rs41_view(exp_rs41_view_t *out)
{
    stats_t v; portENTER_CRITICAL(&s_lock); v = s_stats; portEXIT_CRITICAL(&s_lock);
    *out = (exp_rs41_view_t){ .hz = frequency(), .locked = s_pol_locked, .inverted = s_inverted, .good = v.good,
                              .fixed = v.fixed, .bad = v.bad, .encrypted = v.encrypted, .rate = v.rate };
}
static int lines(char (*out)[LS_EXP_LINE], int max)
{
    stats_t v; portENTER_CRITICAL(&s_lock); v = s_stats; portEXIT_CRITICAL(&s_lock);
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(out[n++],LS_EXP_LINE,__VA_ARGS__); } while (0)
    LINE("RX %.3f MHz ONLY / 4800 GFSK, no scan",frequency()/1e6);
    LINE("SYNC %s",s_pol_locked ? (s_inverted ? "locked, inverted" : "locked") : s_sx ? "listening, both polarities" : "searching polarity");
    LINE("FRAMES %u / ECC %u symbols / CRC %u bad",v.good,v.fixed,v.bad);
    if (v.encrypted) LINE("RS41-SGM ENCRYPTED / %u frames",v.encrypted);
    LINE("SONDES: list, profile and recovery");
    LINE("TRACKS %d hours / MAP %s",rs41_keep_hours(),rs41_show_map() ? "on" : "off");
#undef LINE
    return n;
}
void exp_rs41_tune(double mhz)
{
    if (!isfinite(mhz)) return;
    uint32_t hz = (uint32_t)((exp_own_band(mhz) ? mhz : fmax(400,fmin(406,mhz)))*100+0.5)*10000;
    portENTER_CRITICAL(&s_lock); s_hz = hz; portEXIT_CRITICAL(&s_lock);
    if (ls_exp_running() == &exp_rs41) ls_exp_start(&exp_rs41);
}
static bool configure(int argc, char **argv, char *why, size_t n)
{
    char *end = NULL; double v = argc == 1 ? strtod(argv[0],&end) : 0;
    if (argc != 1 || end == argv[0] || *end || !isfinite(v) || ((v < 400 || v > 406) && !exp_own_band(v))) {
        LS_SNPUTS(t_exp_rs41_frequency_400_000_406, why, n, "frequency 400.000-406.000 MHz"); return false;
    }
    exp_rs41_tune(v); return true;
}
static double o_freq(const ls_opt_t *o) { (void)o; return frequency()/1e6; }
static void o_set_freq(const ls_opt_t *o, double v) { (void)o; exp_rs41_tune(v); }
static void o_show_freq(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out,n,"%.3f",frequency()/1e6); }
/* Editable starting points; local launch frequencies vary by station. */
static const char *const PRESET_NAMES[] = { "400.500", "401.000", "402.000", "403.000", "403.500", "404.000", "405.000" };
static const uint32_t PRESETS[] = {400500000,401000000,402000000,403000000,403500000,404000000,405000000};
static int o_preset(const ls_opt_t *o)
{
    (void)o; uint32_t hz = frequency();
    for (int i = 0; i < 7; ++i) if (PRESETS[i] == hz) return i;
    return -1;
}
static void o_show_preset(const ls_opt_t *o, char *out, size_t n)
{
    int v = o_preset(o);
    snprintf(out,n,"%s",v >= 0 ? PRESET_NAMES[v] : "CUSTOM");
}
static void o_set_preset(const ls_opt_t *o, int v) { (void)o; if (v >= 0 && v < 7) exp_rs41_tune(PRESETS[v]/1e6); }
static void o_show_keep(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out,n,"%d h",rs41_keep_hours()); }
static double o_keep(const ls_opt_t *o) { (void)o; return rs41_keep_hours(); }
static void o_set_keep(const ls_opt_t *o, double v) { (void)o; if (isfinite(v)) rs41_set_keep_hours((int)lround(v)); }
static int o_map(const ls_opt_t *o) { (void)o; return rs41_show_map(); }
static void o_set_map(const ls_opt_t *o, int v) { (void)o; rs41_set_show_map(v != 0); }
static const ls_opt_t RADIO[] = {
    { .label="FREQ MHz", .kind=LS_OPT_LEVEL, .num=o_freq, .set_num=o_set_freq,
      .lo=400, .hi=406, .step=.01, .unit="MHz / 10 kHz steps", .show=o_show_freq },
    { .label="PRESET MHz", .kind=LS_OPT_CYCLE, .names=PRESET_NAMES, .n=7, .get=o_preset, .set=o_set_preset, .show=o_show_preset },
};
static const ls_opt_t TRACKS[] = {
    { .label="KEEP HOURS", .kind=LS_OPT_LEVEL, .num=o_keep, .set_num=o_set_keep, .lo=1, .hi=24, .step=1, .unit="hours", .show=o_show_keep },
    { .label="ON MAP", .kind=LS_OPT_TOGGLE, .get=o_map, .set=o_set_map },
};
static const ls_opt_ctx_t RADIO_CTX = { .name="RECEIVER", .radio=LS_RSEL_LORA, .job=-1, LS_OPT_ROWS(RADIO) };
static const ls_opt_ctx_t TRACK_CTX = { .name="TRACKS", .radio=LS_RSEL_LORA, .job=-1, LS_OPT_ROWS(TRACKS) };
static const ls_opt_t OPTS[] = {
    { .label="RECEIVER", .kind=LS_OPT_MENU, .sub=&RADIO_CTX },
    { .label="TRACKS", .kind=LS_OPT_MENU, .sub=&TRACK_CTX },
};
const ls_experiment_t exp_rs41 = {
    .id="rs41", .name="RS41 SONDES", .sub="Vaisala balloons, 400-406 MHz, RX only",
    .maturity=LS_EXP_TRYING,
    .start=start, .stop=stop, .poll=poll, .lines=lines, .configure=configure,
    .opts=OPTS, .n_opts=2,
};
