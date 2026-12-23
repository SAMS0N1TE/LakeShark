/* DOPPLER RADAR: two boards, one room.

   The board with the SX1262 sends a plain carrier, low power, in the ISM band
   (ls_lora_cw_begin). The board with the LR2021 listens 1.5 kHz below it and
   hears that carrier straight across the room and again off everything in
   it: a hand, a fan, someone walking, a door. Whatever moves shifts its echo
   by f = 2 v / lambda, 6.1 Hz for each m/s at 915 MHz, so the readout is a
   waterfall of the few hundred hertz either side of the carrier (radar_dsp),
   newest row on top: right of the bar is coming closer, left is going away.

   Which board does what follows from its radio: start it on both. Both must
   use the same FREQ. The tone stops by itself after ten minutes. TX LIMIT
   SCALED charges it to the transmitter protection at its power (about 1/300
   of full power, so it runs); NONE is the plain ten minutes.

   FREQ OFFSET is the same pair with the receiver's numbers averaged: where
   the tone lands against where it should is the LR2021's reference error
   against the SX1262's TCXO, in ppm. A crystal-only LR2021 module is
   calibrated in seconds; APPLY saves it as 'lora lrfcorr'. */
#include "../ls_experiments.h"
#include "radar_dsp.h"
#include "exp_views.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "ls_lora.h"
#include "../ls_options.h"
#ifdef ESP_PLATFORM
#include "lr_wf_session.h"
#include "settings.h"
#endif

extern const ls_experiment_t exp_radar, exp_offset;

#define TUNE_BELOW_HZ 1500          /* the LR sits this far under the tone   */
#define TONE_MAX_US   (600LL * 1000000)
#define ROWS          12
#define COLS          49            /* odd: the middle column is the carrier */
#define SPAN_HZ       240.0f
#define NEAR_HZ       48.0f     /* the page's closer look: walking, running, a bicycle */
#define RING_PAIRS    16384         /* 131 ms at 125 kHz                     */
#define CAL_SETTLE    4             /* rows after a lock before they count   */
#define CAL_ROWS      20            /* 5 s of them before APPLY              */

static const char *const FREQS[] = { "915.000 MHz", "903.000 MHz", "433.920 MHz" };
static const uint32_t FREQ_HZ[] = { 915000000u, 903000000u, 433920000u };
static const char *const POWERS[] = { "-9 dBm", "-6 dBm", "-3 dBm" };
static const int POWER_DBM[] = { -9, -6, -3 };
static const char *const BGS[] = { "ONLY WHAT CHANGES", "EVERYTHING" };
static const char *const LIMITS[] = { "SCALED BY POWER", "NONE" };
static volatile unsigned s_freq, s_power, s_bg, s_limit;
static volatile uint32_t s_ref_hz;    /* FREQ OFFSET's own reference, 0: FREQ */
static bool s_cal;                    /* the one running is FREQ OFFSET */

typedef enum { ROLE_NONE, ROLE_TONE, ROLE_RECEIVER } role_t;

/* What the readout needs of a row: a few numbers, not its 4 KB of bins. */
typedef struct {
    float carrier_dbfs, offset_hz, motion_db, peak_hz, peak_db;
    bool learning;
} summary_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    role_t role;
    uint32_t hz;
    int dbm;
    int64_t since_us;
    bool tone_on, timed_out, refused;
    bool locked;
    summary_t last;
    uint32_t rows, lost_pairs, resets;
    char wf[ROWS][COLS + 1];
    int wf_n;
    float peak_hold_mps;
    uint32_t cal_seen, cal_n;         /* rows since the lock, rows averaged */
    float cal_ref, cal_sum, cal_sq;   /* ppm: the first, and the rest's
                                         differences from it (float holds those) */
} s_view;

/* More of the same for the page, under the lock: the newest row first, and
   the speeds and readings in rings. */
_Static_assert(EXP_RAD_COLS == COLS, "the page's columns");
static EXT_RAM_BSS_ATTR struct {
    char wf[2][EXP_RAD_ROWS][COLS];   /* for a walker, and for cars */
    int n_wf, at_wf;
    int16_t speed[EXP_RAD_HIST];
    float ppm[EXP_RAD_HIST];
    uint32_t n_hist, n_ppm;
} s_page;

/* the receiver's state: big, so in PSRAM */
static EXT_RAM_BSS_ATTR radar_dsp_t s_dsp;
static EXT_RAM_BSS_ATTR radar_row_t s_rows[4];
static EXT_RAM_BSS_ATTR uint8_t s_ring[RING_PAIRS * 4];
static atomic_uint s_w, s_r;          /* pairs, free-running */
static atomic_bool s_gap;
static bool s_streaming;

#ifdef ESP_PLATFORM
/* On the LR session's owner task: copy and return. */
static void consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx; (void)spare;
    if (!data || !bytes) { atomic_store(&s_gap, true); return; }
    unsigned w = atomic_load_explicit(&s_w, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&s_r, memory_order_acquire);
    const size_t pairs = bytes / 4;
    if (w - r + pairs > RING_PAIRS) { atomic_store(&s_gap, true); return; }   /* fell behind */
    for (size_t k = 0; k < pairs; k++, w++)
        memcpy(&s_ring[(w % RING_PAIRS) * 4], data + 4 * k, 4);
    atomic_store_explicit(&s_w, w, memory_order_release);
}
#endif

/* The radio, on the board. The host bench links the experiments without a
   radio: there it is an SX1262 that never transmits. */
#ifdef ESP_PLATFORM
static ls_lora_chip_t radio_chip(void) { return ls_lora_present() ? ls_lora_chip() : ls_lora_fitted(); }
static esp_err_t tone_on(uint32_t hz, int dbm) { return ls_lora_cw_begin(hz, dbm, s_limit == 0); }
static esp_err_t tone_keep(void) { return ls_lora_cw_keep(); }
static void tone_off(void) { (void)ls_lora_cw_end(); }
#else
#ifdef LSSIM_AIR
/* The simulator's other board and the room in front of it. */
#include "../../../../bench/tools/lssim_exp_air.h"
static ls_lora_chip_t radio_chip(void) { return air_on() ? LS_LORA_CHIP_LR20XX : LS_LORA_CHIP_SX126X; }
#else
static ls_lora_chip_t radio_chip(void) { return LS_LORA_CHIP_SX126X; }
#endif
static esp_err_t tone_on(uint32_t hz, int dbm) { (void)hz; (void)dbm; return ESP_ERR_NOT_SUPPORTED; }
static esp_err_t tone_keep(void) { return ESP_OK; }
static void tone_off(void) {}
static bool settings_get_lr_tcxo(void) { return true; }
static int32_t settings_get_lr_fcorr_ppb(void) { return 0; }
static bool settings_set_lr_fcorr_ppb(int32_t ppb) { (void)ppb; return false; }
#define LS_LR_FCORR_MAX_PPB 100000
#endif

static role_t role_now(void)
{
    const ls_lora_chip_t chip = radio_chip();
    if (chip == LS_LORA_CHIP_LR20XX) return ROLE_RECEIVER;
    if (chip == LS_LORA_CHIP_SX126X) return ROLE_TONE;
    return ROLE_NONE;
}

static uint32_t ref_hz(bool cal)
{
    return cal && s_ref_hz ? s_ref_hz : FREQ_HZ[s_freq < 3 ? s_freq : 0];
}

static bool start(char *why, size_t n)
{
    const unsigned p = s_power < 3 ? s_power : 0;
    const uint32_t hz = ref_hz(s_cal);
    const role_t role = role_now();
    portENTER_CRITICAL(&s_lock);
    memset(&s_view, 0, sizeof(s_view));
    memset(&s_page, 0, sizeof(s_page));
    s_view.role = role; s_view.hz = hz; s_view.dbm = POWER_DBM[p];
    s_view.since_us = esp_timer_get_time();
    portEXIT_CRITICAL(&s_lock);
    if (role == ROLE_TONE) {
        const esp_err_t e = tone_on(hz, POWER_DBM[p]);
        if (e != ESP_OK) { snprintf(why, n, "SX1262 tone: %s", esp_err_to_name(e)); return false; }
        portENTER_CRITICAL(&s_lock); s_view.tone_on = true; portEXIT_CRITICAL(&s_lock);
        return true;
    }
    if (role != ROLE_RECEIVER) { snprintf(why, n, "No LoRa radio answering"); return false; }
#ifdef ESP_PLATFORM
    radar_dsp_init(&s_dsp);
    radar_dsp_set_background(&s_dsp, s_bg == 0);
    atomic_store(&s_w, 0); atomic_store(&s_r, 0); atomic_store(&s_gap, false);
    const esp_err_t e = lr_wf_start_consumer(hz - TUNE_BELOW_HZ, consume, NULL);
    if (e != ESP_OK) { snprintf(why, n, "LR2021 I/Q: %s", esp_err_to_name(e)); return false; }
    s_streaming = true;
    return true;
#elif defined(LSSIM_AIR)
    radar_dsp_init(&s_dsp);
    radar_dsp_set_background(&s_dsp, s_bg == 0);
    s_streaming = true;
    return true;
#else
    snprintf(why, n, "LR2021 I/Q needs the board"); return false;
#endif
}

static bool start_radar(char *why, size_t n) { s_cal = false; return start(why, n); }
static bool start_cal(char *why, size_t n) { s_cal = true; return start(why, n); }

static void stop(void)
{
    if (s_view.role == ROLE_TONE) tone_off();
#ifdef ESP_PLATFORM
    if (s_streaming) { lr_wf_stats st; lr_wf_stop_stats(&st); s_streaming = false; }
#endif
    portENTER_CRITICAL(&s_lock); s_view.tone_on = false; portEXIT_CRITICAL(&s_lock);
}

static float s_prev_peak_hz;
static void take_row(const radar_row_t *r)
{
    char text[COLS + 1], close[COLS + 1];
    radar_row_text(r, SPAN_HZ, COLS, text);
    radar_row_text(r, NEAR_HZ, COLS, close);
    const float mps = radar_speed_mps(r->peak_hz, s_view.hz);
    const summary_t sum = { r->carrier_dbfs, r->offset_hz, r->motion_db, r->peak_hz, r->peak_db, r->learning };
    /* where the tone sits against where it should, in ppm of the carrier */
    const float ppm = (r->offset_hz - TUNE_BELOW_HZ) * 1e6f / (float)s_view.hz;
    portENTER_CRITICAL(&s_lock);
    if (!s_view.locked) { s_view.cal_seen = s_view.cal_n = 0; s_view.cal_sum = s_view.cal_sq = 0; }
    if (++s_view.cal_seen > CAL_SETTLE) {
        if (!s_view.cal_n) s_view.cal_ref = ppm;
        const float d = ppm - s_view.cal_ref;
        s_view.cal_n++; s_view.cal_sum += d; s_view.cal_sq += d * d;
    }
    memmove(s_view.wf[1], s_view.wf[0], (ROWS - 1) * sizeof(s_view.wf[0]));
    memcpy(s_view.wf[0], text, sizeof(text));
    if (s_view.wf_n < ROWS) s_view.wf_n++;
    s_page.at_wf = (s_page.at_wf + EXP_RAD_ROWS - 1) % EXP_RAD_ROWS;
    memcpy(s_page.wf[0][s_page.at_wf], close, COLS);
    memcpy(s_page.wf[1][s_page.at_wf], text, COLS);
    if (s_page.n_wf < EXP_RAD_ROWS) s_page.n_wf++;
    const bool twice = r->peak_hz != 0 && s_prev_peak_hz != 0 && fabsf(r->peak_hz - s_prev_peak_hz) <= 20.0f;
    s_page.speed[s_page.n_hist++ % EXP_RAD_HIST] = r->learning || !twice ? 0 : (int16_t)lroundf(fmaxf(-300.0f, fminf(300.0f, mps)) * 100);
    s_page.ppm[s_page.n_ppm++ % EXP_RAD_HIST] = ppm;
    s_view.last = sum; s_view.rows++; s_view.locked = true;
    /* the fastest thing seen, decaying over ~10 s so a passer-by stays up;
       only an echo two rows running, within 20 Hz, so a burst from some
       other 915 MHz transmitter (one row, everywhere at once) is not one */
    s_view.peak_hold_mps *= 0.975f;
    if (twice && fabsf(mps) > fabsf(s_view.peak_hold_mps)) s_view.peak_hold_mps = mps;
    s_prev_peak_hz = r->peak_hz;
    portEXIT_CRITICAL(&s_lock);
}

static void poll(void)
{
    if (s_view.role == ROLE_TONE) {
        if (s_view.tone_on && esp_timer_get_time() - s_view.since_us > TONE_MAX_US) {
            tone_off();
            portENTER_CRITICAL(&s_lock); s_view.tone_on = false; s_view.timed_out = true; portEXIT_CRITICAL(&s_lock);
        } else if (s_view.tone_on && tone_keep() != ESP_OK) {
            /* the protection refused the next second; the tone is already off */
            portENTER_CRITICAL(&s_lock); s_view.tone_on = false; s_view.refused = true; portEXIT_CRITICAL(&s_lock);
        }
        return;
    }
    if (!s_streaming) return;
#if !defined(ESP_PLATFORM) && defined(LSSIM_AIR)
    const size_t got = air_radar(s_view.hz - TUNE_BELOW_HZ, s_ring, RING_PAIRS);
    const int rows = radar_dsp_feed(&s_dsp, s_ring, got, s_rows, 4);
    for (int j = 0; j < rows; j++) take_row(&s_rows[j]);
#endif
    if (atomic_exchange(&s_gap, false)) {
        radar_dsp_reset(&s_dsp);
        portENTER_CRITICAL(&s_lock); s_view.resets++; s_view.locked = false; portEXIT_CRITICAL(&s_lock);
    }
    /* up to ~33 ms of samples a pass: poll runs every 2 ms */
    unsigned r = atomic_load_explicit(&s_r, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&s_w, memory_order_acquire);
    unsigned todo = w - r;
    if (todo > 4096) todo = 4096;
    while (todo) {
        const unsigned at = r % RING_PAIRS;
        unsigned run = RING_PAIRS - at < todo ? RING_PAIRS - at : todo;
        const int k = radar_dsp_feed(&s_dsp, &s_ring[at * 4], run, s_rows, 4);
        for (int j = 0; j < k; j++) take_row(&s_rows[j]);
        r += run; todo -= run;
        atomic_store_explicit(&s_r, r, memory_order_release);
    }
    if (!s_dsp.locked && s_view.locked) {
        portENTER_CRITICAL(&s_lock); s_view.locked = false; portEXIT_CRITICAL(&s_lock);
    }
}

static void fmt_clock(int64_t us, char *out, size_t n)
{
    const unsigned s = (unsigned)(us / 1000000);
    snprintf(out, n, "%u:%02u", s / 60, s % 60);
}

static int lines(char (*out)[LS_EXP_LINE], int max)
{
    portENTER_CRITICAL(&s_lock);
    const role_t role = s_view.role;
    const uint32_t hz = s_view.hz;
    const int dbm = s_view.dbm;
    const int64_t since = s_view.since_us;
    const bool tone_on = s_view.tone_on, timed_out = s_view.timed_out, locked = s_view.locked;
    const bool refused = s_view.refused;
    const summary_t last = s_view.last;
    const int wf_n = s_view.wf_n;
    const float hold = s_view.peak_hold_mps;
    char wf[ROWS][COLS + 1];            /* UI and console read at once: not static */
    memcpy(wf, s_view.wf, sizeof(wf));
    portEXIT_CRITICAL(&s_lock);
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(out[n++], LS_EXP_LINE, __VA_ARGS__); } while (0)
    const role_t shown = role != ROLE_NONE ? role : role_now();
    if (shown == ROLE_TONE) {
        char on[12]; fmt_clock(esp_timer_get_time() - since, on, sizeof(on));
        LINE("TONE  %.3f MHz  %+d dBm", (hz ? hz : FREQ_HZ[s_freq % 3]) / 1e6, role ? dbm : POWER_DBM[s_power % 3]);
        if (tone_on) LINE("ON %s - stops by itself at 10:00", on);
        else if (timed_out) LINE("OFF: ten minutes are up. START again for more");
        else if (refused) LINE("OFF: the transmitter protection stopped it");
        else LINE("OFF. START sends the carrier");
        LINE("This board lights the room. Start DOPPLER");
        LINE("RADAR on the LR2021 board, same FREQ, to see");
        LINE("what moves. Plain carrier, ISM band, low power.");
        LINE("TX LIMIT %s", s_limit ? "none" : "scaled by power");
        return n;
    }
    if (shown != ROLE_RECEIVER) { LINE("Needs an SX1262 or an LR2021 radio"); return n; }
    LINE("RECEIVER %.3f MHz  watching +-%.0f Hz", (hz ? hz : FREQ_HZ[s_freq % 3]) / 1e6, (double)SPAN_HZ);
    if (!role) { LINE("START here and on the SX1262 board"); return n; }
    if (!locked) {
        LINE("SEARCHING for the other board's tone...");
        LINE("Is DOPPLER RADAR running there, on %.3f MHz?", hz / 1e6);
        return n;
    }
    /* where the tone landed against where it should: the two crystals */
    const float differ = last.offset_hz - TUNE_BELOW_HZ;
    LINE("TONE %.0f dBFS  boards differ %+.0f Hz (%+.2f ppm)", (double)last.carrier_dbfs,
         (double)differ, (double)(differ * 1e6f / (float)hz));
    /* how much is moving: -80 dBc (still) .. -20 dBc (a lot), in 30 steps */
    char bar[31];
    int fill = (int)lroundf((last.motion_db + 80.0f) / 2.0f);
    if (fill < 0) fill = 0;
    if (fill > 30) fill = 30;
    for (int i = 0; i < 30; i++) bar[i] = i < fill ? (i < 10 ? '-' : i < 20 ? '=' : '#') : '.';
    bar[30] = 0;
    if (last.learning) LINE("MOTION  learning the still room, keep still...");
    else if (last.motion_db <= -100.0f) LINE("MOTION [%s] none", bar);
    else LINE("MOTION [%s] %.0f dBc", bar, (double)last.motion_db);
    if (last.peak_hz != 0) {
        const float mps = radar_speed_mps(last.peak_hz, hz);
        LINE("ECHO %+6.1f Hz  %4.1f m/s %s  %.0f dB up", (double)last.peak_hz, (double)fabsf(mps),
             mps > 0 ? "closer" : "away  ", (double)last.peak_db);
    } else LINE(s_bg ? "ECHO none over the floor" : "ECHO none - nothing changed");
    LINE("FASTEST lately %.1f m/s %s", (double)fabsf(hold), hold > 0 ? "closer" : hold < 0 ? "away" : "");
    /* the bar sits under column COLS / 2 of the rows, after their marker */
    LINE(" away%*s|%*s closer", COLS / 2 - 4, "", COLS / 2 - 7, "");
    for (int i = 0; i < wf_n && i < ROWS; i++) LINE("%c%.49s", i ? ' ' : '>', wf[i]);
    LINE(" -%.0f%*s0%*s+%.0f", (double)SPAN_HZ, COLS / 2 - 4, "", COLS / 2 - 4, "", (double)SPAN_HZ);
    LINE(" Hz; one column %.0f Hz = %.1f m/s", (double)(SPAN_HZ / (COLS / 2)),
         (double)radar_speed_mps(SPAN_HZ / (COLS / 2), hz));
#undef LINE
    return n;
}

/* The averaged reading: false until CAL_ROWS rows count. */
static bool cal_mean(float *ppm, float *sd, uint32_t *rows)
{
    portENTER_CRITICAL(&s_lock);
    const uint32_t k = s_view.cal_n;
    const float ref = s_view.cal_ref, sum = s_view.cal_sum, sq = s_view.cal_sq;
    portEXIT_CRITICAL(&s_lock);
    if (rows) *rows = k;
    if (!k) return false;
    *ppm = ref + sum / k;
    if (sd) *sd = k > 1 ? sqrtf(fmaxf(0.0f, (sq - sum * sum / k) / (k - 1))) : 0.0f;
    return k >= CAL_ROWS;
}

/* The correction that zeroes what is measured: the saved one, less the
   error still seen with it on (the frame is set by lr20xx_fcorr_hz). */
static const char *cal_why_not(const ls_opt_t *o)
{
    (void)o;
    float ppm = 0;
    if (role_now() != ROLE_RECEIVER) return "Run this on the LR2021 board";
    if (settings_get_lr_tcxo()) return "TCXO: nothing to correct";
    if (!cal_mean(&ppm, NULL, NULL)) return "Measure first: 5 s locked";
    return NULL;
}

static bool cal_apply(char *why, size_t n)
{
    float ppm = 0;
    const char *no = cal_why_not(NULL);
    (void)cal_mean(&ppm, NULL, NULL);
    const float ppb = (float)settings_get_lr_fcorr_ppb() - ppm * 1000.0f;
    if (!no && (fabsf(ppb) > LS_LR_FCORR_MAX_PPB || !settings_set_lr_fcorr_ppb((int32_t)lroundf(ppb))))
        no = "lrfcorr out of range";
    if (no) snprintf(why, n, "%s", no);
    return !no;
}

static int lines_cal(char (*out)[LS_EXP_LINE], int max)
{
    portENTER_CRITICAL(&s_lock);
    const role_t role = s_view.role;
    const bool locked = s_view.locked, tone_on = s_view.tone_on;
    const float tone_hz = s_view.last.offset_hz - TUNE_BELOW_HZ, dbfs = s_view.last.carrier_dbfs;
    portEXIT_CRITICAL(&s_lock);
    const uint32_t hz = role ? s_view.hz : ref_hz(true);
    const role_t shown = role != ROLE_NONE ? role : role_now();
    const bool tcxo = settings_get_lr_tcxo();
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(out[n++], LS_EXP_LINE, __VA_ARGS__); } while (0)
    LINE("REFERENCE %lu.%06lu MHz%s", (unsigned long)(hz / 1000000), (unsigned long)(hz % 1000000),
         shown != ROLE_RECEIVER ? "" : tcxo ? ", LR clock TCXO" : ", LR clock crystal");
    if (shown == ROLE_TONE) {
        LINE(tone_on ? "SENDING the reference tone (TCXO)" : "OFF. START sends the reference tone");
        LINE("Run FREQ OFFSET on the LR2021 board, same FREQ");
        return n;
    }
    if (shown != ROLE_RECEIVER) { LINE("Needs an SX1262 or an LR2021 radio"); return n; }
    if (!role) { LINE("START here and on the SX1262 board"); return n; }
    if (!locked) { LINE("SEARCHING +-62 kHz for the reference tone..."); return n; }
    LINE("NOW  %+8.3f ppm (%+.0f Hz)  tone %.0f dBFS", (double)(tone_hz * 1e6f / (float)hz), (double)tone_hz,
         (double)dbfs);
    float ppm = 0, sd = 0; uint32_t k = 0;
    const bool ready = cal_mean(&ppm, &sd, &k);
    if (k) LINE("MEAN %+8.3f ppm +-%.3f over %lus", (double)ppm, (double)sd, (unsigned long)(k / 4));
    if (!ready) return n;
    /* the module's own error: what it would read with no correction */
    const float saved = settings_get_lr_fcorr_ppb() / 1000.0f, err = saved - ppm;
    LINE("MODULE %+.3f ppm vs the SX1262 TCXO (+-2)", (double)err);
    if (tcxo) LINE("lrfcorr %+.3f; a TCXO should read near 0", (double)saved);
    else LINE("lrfcorr %+.3f; APPLY saves %+.3f", (double)saved, (double)err);
#undef LINE
    return n;
}

static bool s_wide;
void exp_rad_wide(bool on) { s_wide = on; }
void exp_rad_view(exp_rad_view_t *o, bool cal)
{
    memset(o, 0, sizeof(*o));
    portENTER_CRITICAL(&s_lock);
    o->started = s_view.role != ROLE_NONE && s_cal == cal;
    if (o->started) {
        o->role = s_view.role;
        o->tone_on = s_view.tone_on; o->timed_out = s_view.timed_out; o->refused = s_view.refused; o->locked = s_view.locked;
        o->learning = s_view.last.learning;
        o->hz = s_view.hz; o->dbm = s_view.dbm; o->since_us = s_view.since_us; o->rows = s_view.rows;
        o->carrier_dbfs = s_view.last.carrier_dbfs;
        o->offset_hz = s_view.last.offset_hz - TUNE_BELOW_HZ;
        o->motion_db = s_view.last.motion_db; o->echo_db = s_view.last.peak_db;
        o->mps = s_page.n_hist ? s_page.speed[(s_page.n_hist - 1) % EXP_RAD_HIST] / 100.0f : 0;
        o->hold_mps = s_view.peak_hold_mps;
        o->n_wf = s_page.n_wf;
        for (int i = 0; i < s_page.n_wf; i++) memcpy(o->wf[i], s_page.wf[s_wide][(s_page.at_wf + i) % EXP_RAD_ROWS], COLS);
        o->n_hist = s_page.n_hist < EXP_RAD_HIST ? (int)s_page.n_hist : EXP_RAD_HIST;
        for (int i = 0; i < o->n_hist; i++) o->speed[i] = s_page.speed[(s_page.n_hist - (uint32_t)o->n_hist + (uint32_t)i) % EXP_RAD_HIST];
        o->n_ppm = s_page.n_ppm < EXP_RAD_HIST ? (int)s_page.n_ppm : EXP_RAD_HIST;
        for (int i = 0; i < o->n_ppm; i++) o->ppm[i] = s_page.ppm[(s_page.n_ppm - (uint32_t)o->n_ppm + (uint32_t)i) % EXP_RAD_HIST];
    }
    portEXIT_CRITICAL(&s_lock);
    const ls_experiment_t *run = ls_exp_running();
    o->running = run == (cal ? &exp_offset : &exp_radar);
    o->everything = s_bg != 0;
    if (!o->started) { o->role = role_now(); o->hz = ref_hz(cal); o->dbm = POWER_DBM[s_power < 3 ? s_power : 0]; }
    o->wide = s_wide;
    o->span_mps = radar_speed_mps(s_wide ? SPAN_HZ : NEAR_HZ, o->hz);
    if (cal) {
        o->mean_ready = cal_mean(&o->mean, &o->sd, &o->mean_n);
        o->tcxo = settings_get_lr_tcxo();
        o->saved = settings_get_lr_fcorr_ppb() / 1000.0f;
    }
}
const char *exp_rad_why_not(void) { return cal_why_not(NULL); }
bool exp_rad_apply(char *said, size_t n)
{
    if (!cal_apply(said, n)) return false;
    snprintf(said, n, "Saved %+.3f ppm; measuring again with it on", settings_get_lr_fcorr_ppb() / 1000.0);
    ls_exp_start(&exp_offset);
    return true;
}

static bool configure_any(int argc, char **argv, char *why, size_t n, bool cal)
{
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "915")) s_freq = 0;
        else if (!strcmp(argv[i], "903")) s_freq = 1;
        else if (!strcmp(argv[i], "433")) s_freq = 2;
        else if (!strcmp(argv[i], "-9")) s_power = 0;
        else if (!strcmp(argv[i], "-6")) s_power = 1;
        else if (!strcmp(argv[i], "-3")) s_power = 2;
        else if (!strcmp(argv[i], "all")) s_bg = 1;
        else if (!strcmp(argv[i], "changes")) s_bg = 0;
        else if (!strcmp(argv[i], "limit")) s_limit = 0;
        else if (!strcmp(argv[i], "nolimit")) s_limit = 1;
        else if (cal && !strcmp(argv[i], "apply")) { if (!cal_apply(why, n)) return false; }
        else if (cal && strchr(argv[i], '.')) {
            /* a reference of the user's own, in MHz: whatever the LR hears */
            const double mhz = strtod(argv[i], NULL);
            if (!(mhz > 0 && mhz < 4000) ||
                !ls_lora_rx_range_ok(ls_lora_caps(), (uint32_t)(mhz * 1e6), (uint32_t)(mhz * 1e6))) {
                snprintf(why, n, "reference %s MHz: out of range", argv[i]);
                return false;
            }
            s_ref_hz = (uint32_t)lround(mhz * 1e6);
        }
        else {
            snprintf(why, n, cal ? "args: 915|903|433|<MHz with a dot>, -9|-6|-3, apply"
                                 : "args: 915|903|433, -9|-6|-3 (dBm), changes|all, limit|nolimit");
            return false;
        }
    }
    return true;
}
static bool configure(int argc, char **argv, char *why, size_t n) { return configure_any(argc, argv, why, n, false); }
static bool configure_cal(int argc, char **argv, char *why, size_t n) { return configure_any(argc, argv, why, n, true); }

static int get(const ls_opt_t *o)
{
    return o->names == FREQS ? (int)s_freq : o->names == POWERS ? (int)s_power
         : o->names == LIMITS ? (int)s_limit : (int)s_bg;
}
static void set(const ls_opt_t *o, int v)
{
    if (v < 0 || v >= o->n) return;
    if (o->names == FREQS) s_freq = (unsigned)v;
    else if (o->names == POWERS) s_power = (unsigned)v;
    else if (o->names == LIMITS) s_limit = (unsigned)v;
    else s_bg = (unsigned)v;
    if (o->names == FREQS) s_ref_hz = 0;
    const ls_experiment_t *e = ls_exp_running();
    if (e == &exp_radar || e == &exp_offset) ls_exp_start(e);
}
static void cal_act(const ls_opt_t *o)
{
    char why[48];
    (void)o;
    if (cal_apply(why, sizeof(why))) ls_exp_start(&exp_offset);   /* measure again, with it on */
}
static const ls_opt_t OPTS[] = {
    {.label="FREQ", .kind=LS_OPT_CYCLE, .names=FREQS, .n=3, .get=get, .set=set},
    {.label="TONE POWER", .kind=LS_OPT_CYCLE, .names=POWERS, .n=3, .get=get, .set=set},
    {.label="SHOW", .kind=LS_OPT_CYCLE, .names=BGS, .n=2, .get=get, .set=set},
    {.label="TX LIMIT", .kind=LS_OPT_CYCLE, .names=LIMITS, .n=2, .get=get, .set=set},
};
static const ls_opt_t OPTS_CAL[] = {
    {.label="FREQ", .kind=LS_OPT_CYCLE, .names=FREQS, .n=3, .get=get, .set=set},
    {.label="APPLY AS LRFCORR", .kind=LS_OPT_ACTION, .act=cal_act, .why_not=cal_why_not},
};
const ls_experiment_t exp_radar = {
    .id="radar", .name="DOPPLER RADAR", .sub="SX1262 board sends a tone, LR2021 board sees what moves",
    .maturity=LS_EXP_TRYING, .needs="both boards, this on each, same FREQ",
    .start=start_radar, .stop=stop, .poll=poll, .lines=lines, .configure=configure,
    .opts=OPTS, .n_opts=4,
};
const ls_experiment_t exp_offset = {
    .id="offset", .name="FREQ OFFSET", .sub="LR2021 reference error in ppm, against the SX1262 tone",
    .maturity=LS_EXP_TRYING, .needs="both boards, this on each, same FREQ",
    .start=start_cal, .stop=stop, .poll=poll, .lines=lines_cal, .configure=configure_cal,
    .opts=OPTS_CAL, .n_opts=2,
};
