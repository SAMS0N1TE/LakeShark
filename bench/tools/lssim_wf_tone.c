/* The real spectra of FM and P25, under other names: lssim_state.c has the
   made-up ones. */
#define fm_spectrum_zoom        air_fm_zoom
#define fm_spectrum_zoom_factor air_fm_zoom_factor
#define fm_spectrum_enable      air_fm_enable
#define fm_spectrum_invalidate  air_fm_invalidate
#define fm_spectrum_feed        air_fm_feed
#define fm_spectrum_read        air_fm_read
#include "../../components/lakeshark/apps/fm/fm_spectrum.c"
#undef fm_spectrum_zoom
#undef fm_spectrum_zoom_factor
#undef fm_spectrum_enable
#undef fm_spectrum_invalidate
#undef fm_spectrum_feed
#undef fm_spectrum_read
#define s_enabled   p25_s_enabled
#define s_epoch     p25_s_epoch
#define s_zoom      p25_s_zoom
#define s_view_hz   p25_s_view_hz
#define p25_spectrum_zoom        air_p25_zoom
#define p25_spectrum_zoom_factor air_p25_zoom_factor
#define p25_spectrum_init       air_p25_init
#define p25_spectrum_enable     air_p25_enable
#define p25_spectrum_enabled    air_p25_enabled
#define p25_spectrum_invalidate air_p25_invalidate
#define p25_spectrum_feed_iq    air_p25_feed
#define p25_spectrum_read       air_p25_read
#define p25_spectrum_tap_hz     air_p25_tap
#include "../../components/lakeshark/apps/p25/p25_spectrum.c"
#undef p25_spectrum_init
#undef s_zoom
#undef s_view_hz
#undef p25_spectrum_zoom
#undef p25_spectrum_zoom_factor
#undef p25_spectrum_enable
#undef p25_spectrum_enabled
#undef p25_spectrum_invalidate
#undef p25_spectrum_feed_iq
#undef p25_spectrum_read
#undef p25_spectrum_tap_hz

#include "lssim_wf_tone.h"
#include "fm_state.h"
#include "fm_sweep.h"
#include "p25_state.h"
#include "lr_iq_spectrum.h"
#include "ls_waterfall.h"
#include "ls_wf_source.h"
#include "lakeshark_backend.h"
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>

int lssim_tones(double hz[8])
{
    const char *at = getenv("LSSIM_WF_TONE");
    int n = 0;
    for (char *end; at && *at && n < 8; at = *end ? end + 1 : end) {
        hz[n] = strtod(at, &end);
        if (end == at) break;
        n++;
    }
    return n;
}
bool lssim_tone_on(void) { double hz[8]; return lssim_tones(hz) > 0; }

/* `pairs` at `rate` round `centre`: each carrier `amp` of full scale, noise 50 dB down.
   A stream (`from`, its pairs so far) goes on in phase: a look closer is taken
   over many blocks, and a jump at each one drew skirts no carrier has. */
static uint64_t s_from;
static void air(int16_t *iq, int pairs, double centre, double rate, double amp)
{
    static uint32_t seed = 3;
    static double t;
    double hz[8], a[8], w[8];
    const int n = lssim_tones(hz);
    for (int k = 0; k < n; k++) { w[k] = 2 * M_PI * (hz[k] - centre) / rate; a[k] = s_from ? fmod(w[k] * (double)s_from, 2 * M_PI) : fmod(t * 1.7 + k, 6.28); }
    t += 1;
    for (int i = 0; i < pairs; i++) {
        double re = 0, im = 0;
        for (int k = 0; k < 4; k++) { seed = seed * 1664525u + 1013904223u; ((k & 1) ? (im += (int)(seed >> 16 & 255) - 127.5) : (re += (int)(seed >> 16 & 255) - 127.5)); }
        re *= 1.2; im *= 1.2;
        for (int k = 0; k < n; k++) if (fabs(hz[k] - centre) < rate * 0.49) { re += amp * 32767 * cos(a[k] + w[k] * i); im += amp * 32767 * sin(a[k] + w[k] * i); }
        iq[2 * i] = (int16_t)lrint(re); iq[2 * i + 1] = (int16_t)lrint(im);
    }
}

/* What the dongle hands over: eight bits round 127.5. */
static const uint8_t *dongle(int pairs, double centre, double rate, bool one_bit)
{
    static int16_t wide[2 * 8192];
    static uint8_t iq[2 * 8192];
    air(wide, pairs, centre, rate, 0.3);
    for (int i = 0; i < 2 * pairs; i++) iq[i] = one_bit ? (wide[i] >= 0 ? 191 : 64) : (uint8_t)(127.5 + wide[i] / 257.0 + 0.5);
    return iq;
}

bool lssim_tone_fm_read(float *out, int n, uint32_t now, fm_spectrum_snapshot_t *snap, uint32_t centre, unsigned zoom, uint32_t view)
{
    static uint32_t was_view, last;
    static bool begun;
    if (!begun) { spectrum_init(); air_fm_enable(true); begun = true; }
    if (air_fm_zoom_factor() != zoom || was_view != view) { air_fm_zoom(zoom, view); was_view = view; }
    const uint32_t rate = FM.lr_sx ? 31250 : FM_RTL_RATE;
    if (now - last >= 32 || !last) { last = now; air_fm_feed(dongle(8192, centre, rate, FM.lr_sx), 2 * 8192, centre, rate, now); }
    return air_fm_read(out, n, now, snap);
}

bool lssim_tone_p25_read(float *out, int n, uint32_t now, uint32_t age, p25_spectrum_snapshot_t *snap, uint32_t centre, unsigned zoom, uint32_t view)
{
    static uint32_t was_view, last;
    static bool begun;
    if (!begun) { air_p25_init(); air_p25_enable(true); begun = true; }
    if (air_p25_zoom_factor() != zoom || was_view != view) { air_p25_zoom(zoom, view); was_view = view; }
    if (now - last >= 34 || !last) { last = now; air_p25_feed(P25_SPECTRUM_OWNER_RX, dongle(8192, centre, 240000, false), 2 * 8192, centre, 240000, 12500, false, now); }
    return air_p25_read(out, n, now, age, snap);
}

/* A whole sweep in a few frames: the board takes 192 ms a tune. */
static void sweep(void)
{
    static uint32_t lo, hi;
    static float db[SPEC_FFT_N];
    if (lo != FM.scan_start_hz || hi != FM.scan_stop_hz) { lo = FM.scan_start_hz; hi = FM.scan_stop_hz; FM.scan_idx = 0; }
    FM.scan_tunes = fm_sweep_tunes(lo, hi);
    FM.scan_bins = fm_sweep_points(lo, hi, FM_RTL_RATE, SPEC_FFT_N, FM_SCAN_BINS_MAX);
    FM.scan_sweep_ms = (uint32_t)FM.scan_tunes * 192;
    for (int k = 0; k <= FM.scan_tunes / 4; k++) {
        const uint32_t at = fm_sweep_tune_hz(lo, FM.scan_idx);
        spectrum_init(); spectrum_reset();
        for (int a = 0; a < 4; a++) spectrum_accum(dongle(SPEC_FFT_N, at, FM_RTL_RATE, false), 2 * SPEC_FFT_N);
        if (spectrum_read_db(db, SPEC_FFT_N))
            fm_sweep_paint(FM.scan_db, FM.scan_bins, lo, hi, FM.scan_idx, db, SPEC_FFT_N, FM_RTL_RATE,
                           FM_SCAN_FLOOR_DB, FM_SCAN_TOP_DB, &FM.scan_peak_db, &FM.scan_peak_hz);
        if (++FM.scan_idx >= FM.scan_tunes) { FM.scan_idx = 0; FM.scan_sweeps++; FM.scan_peak_db = 0; break; }
    }
}

/* LSSIM_WF_RETUNE=FRAME:HZ: the radio goes there while the picture runs. */
static void retune(unsigned frame)
{
    const char *at = getenv("LSSIM_WF_RETUNE");
    unsigned when; double hz;
    if (!at || sscanf(at, "%u:%lf", &when, &hz) != 2 || when != frame) return;
    const ls_wf_src_t src = ls_wf_source_get();
    uint32_t lo, hi;
    ls_wf_source_get_view(src, NULL, &lo, &hi);
    if (src == LS_WF_SRC_FM || FM.lr_iq_active) (void)lakeshark_fm_set_freq((uint32_t)hz);
    else if (src == LS_WF_SRC_P25) lakeshark_p25_set_freq((uint32_t)hz);
    else (void)ls_wf_source_set_view(src, LS_WF_VIEW_LIVE, (uint32_t)hz - (hi - lo) / 2, (uint32_t)hz + (hi - lo) / 2, NULL);
}

void lssim_tone_tick(void)
{
    static unsigned frame;
    ++frame;
    /* LSSIM_WF_PROBE=N: what the glass shows after every N frames too. */
    const int every = getenv("LSSIM_WF_PROBE") ? atoi(getenv("LSSIM_WF_PROBE")) : 0;
    if (every > 1 && frame % every == 0) { char t[16]; snprintf(t, sizeof(t), "@%u", frame); lssim_wf_probe_print(t); }
    retune(frame);
    lssim_tone_feed();
}

/* One step of the band without a frame: history before the first. */
void lssim_tone_feed(void)
{
    if (!lssim_tone_on()) return;
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (FM.mode == FM_MODE_SCAN) sweep();
    const uint32_t dial = FM.lr_iq_active && !FM.lr_sx ? FM.freq_hz : P25.lr_iq_active ? s_tune_freq_hz : 0;
    if (!dial) return;
    if (lr_spec_center() != dial) lr_spec_begin(dial);
    static uint64_t pair = 640;
    static int16_t iq[2 * 640];
    static uint8_t raw[4 * 640];
    s_from = pair;
    air(iq, 640, dial, 125000, 0.3);
    s_from = 0;
    for (int i = 0; i < 1280; i++) { raw[2 * i] = (uint8_t)iq[i]; raw[2 * i + 1] = (uint8_t)((uint16_t)iq[i] >> 8); }
    lr_spec_feed(raw, sizeof(raw), pair, 1, now, true);
    pair += 640;
    if (lr_span_enabled()) { air(iq, 512, dial - 144000.0, 576000, 0.3); lr_span_feed(iq, 512, dial - 144000, dial, 576000, now, true); }
}

/* The LR chip's band (lssim_mesh.c) and the C6's looks (ls_c6_source.c). */
bool lssim_tone_c6(int16_t *iq, int pairs, double centre, double rate)
{
    if (!lssim_tone_on()) return false;
    air(iq, pairs, centre, rate, 0.1);
    return true;
}

void lssim_wf_probe_print(const char *what)
{
    ls_wf_probe_t p;
    if (!ls_wf_probe_band(&p) && !ls_wf_probe(&p)) { printf("probe %s none\n", what); return; }
    double hz[8];
    const int n = lssim_tones(hz);
    printf("probe %s box %d %d %d %d px %d band %.0f %.0f bins %d trace %d fall %d dial %d dialhz %u mark %d %u noise %d %d gaps %d lines %d stray %d peak %.1f dB want",
           what, p.box[0], p.box[1], p.box[2], p.box[3], p.px, p.left, p.width, p.bins, p.trace, p.fall, p.dial, (unsigned)p.dial_hz, p.mark, (unsigned)p.mark_hz,
           p.noise, p.level, p.gaps, p.lines, p.stray, p.peak_db);
    for (int i = 0; i < n; i++) printf(" %.1f", (hz[i] - p.left) / p.width * p.px);
    printf("\n");
}
