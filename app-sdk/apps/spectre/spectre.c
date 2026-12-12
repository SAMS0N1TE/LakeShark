/* SPECTRE: a small spectrum analyser on any radio the board has.
 *
 * SDK 2.4 typed radio controls and configurable spectrum:
 * lap_radio_list and lap_rx_open with LAP_RX_SPECTRUM_ONLY (the board does
 * the FFT; the app never handles I/Q), lap_rx_spectrum_read for the averaged
 * lines. Its own face is the braille trace with peak hold; everything else
 * is the board's: the waterfall under it (lap_wf_*, with the board's
 * palettes and DISPLAY settings), the annunciator rail, the ASCII meter,
 * the tap keys along the bottom, the RADIO list, the TUNE keypad and one
 * layered OPTIONS list. The trace moves only when a new line arrives, so a
 * stopped radio is a still screen.
 *
 * Taps: the trace or the waterfall centres that frequency (with the marker
 * on, a tap on the trace moves the marker there); a PEAKS row picks it; the
 * keys pick the radio, step the tuning or the marker, type a frequency, hold
 * peaks, mark, save and open OPTIONS.
 * Keys: r radio, , . step (or LEFT/RIGHT), t tune, h hold, m marker, k peak,
 * p peaks page, s save, l log, x clear, o options, UP/DOWN gain. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "sp_core.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define BINS_MAX 256
#define FFT_MAX 2048
#define SAVE_SCHEMA 1u
#define PEAKS_CAP 8192
#define LOG_CAP 12288
#define KEYS_SPECTRUM 10
#define KEYS_PEAKS 7

enum { PAGE_SPECTRUM, PAGE_PEAKS };
enum { MK_OFF, MK_ON, MK_DELTA };
enum { MOVE_BIN, MOVE_CELL, MOVE_STEP };
enum { OP_TRACE, OP_PEAKS, OP_LOG, OP_N };

LAP_ICON_PX("....................",
            "....................",
            "..e.................",
            "..e.......b.........",
            "..e......bbb........",
            "..e......b.b........",
            "..e.....bb.bb...b...",
            "..e....b.....b.bb...",
            "..e.bbb.......bb.b..",
            "..ebb.............bb",
            "..eeeeeeeeeeeeeeeeee",
            "....................",
            "..1199e9e1199e911999",
            "..19e9eee9e1999e1191",
            "..9eeeeeeeee9e9e9e1e",
            "..1999e999e1191e9119",
            "....................",
            "....................");

static struct {
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    int nradios, radio, h;
    uint64_t center;
    int gain;                        /* tenths of a dB, or LAP_GAIN_AUTO */
    bool hold;
    int step;                        /* STEP choice */
    int range_db;                    /* the trace's height in dB */
    uint32_t seq;
    lap_radio_info2_t info;
    lap_spectrum_config_t fft_cfg;
    lap_spectrum_meta_t fft_meta;
    float fft_line[FFT_MAX];
    bool fft_ready;
    int command, ppm;

    float floor_db;
    char why[48];
    lap_rx_config_t cfg;
    lap_rx_status_t st;
    float *line, *peak;              /* BINS_MAX each */
    lap_wf_line_t wf;
    int bins;
    float peak_db;
    uint64_t peak_hz;
    char key_text[8][16];
    lap_btn_t keys[KEYS_SPECTRUM];
    int nkeys;
    /* the last layout, for taps */
    int sx, sy, sw, sh, wy, wh, ky, kh, ry;
    int tx, tw, tby, trows;

    float fft_hold[FFT_MAX];
    int fft_n;
    int page, mk, mk_move;
    uint64_t mk_hz, ref_hz;
    int pk_show, pk_min_over, pk_merge_khz, pk_sort;
    uint32_t sel_id;
    int sel_row, top_row, norder;
    int order[SP_TRACK_MAX];
    bool log_on, sd_hw;
    int log_every;
    uint32_t log_last_ms, log_sweeps_at, log_rows, log_drops;
    char msg[96];
    uint8_t msg_attr;
    uint32_t msg_until;
    int cfg_job;
    char want_radio[16];
    int cut_x, cut_y, cut_w, cut_h;
} s;

static struct {
    char *trace;
    int len[OP_N];
    char path[OP_N][64];
    bool want[OP_N], log_started;
    int job, op, dir, save_mask, done_mask, save_rows, save_bins, log_rows_pending;
} io;

typedef struct {
    uint64_t center;
    int32_t gain;
    uint16_t fft_size, range_db, pk_merge_khz, log_every;
    uint8_t hold, step, window, averages, mk_move, pk_show, pk_min_over, pk_sort;
    char radio[16];
} saved_t;

static saved_t saved, cur;
static uint32_t saved_schema;
static sp_track_t trk;
static char peaks_buf[PEAKS_CAP], log_buf[LOG_CAP], row_buf[SP_CSV_ROW];
static float hist_buf[SP_HIST];

static void fmt_hz(char *out, size_t cap, uint64_t hz)
{
    sp_fmt_hz(out, cap, hz);
}
static uint32_t rate(void) { return s.st.rate_hz ? s.st.rate_hz : s.cfg.rate_hz; }
static uint32_t span(void) { return s.seq && s.fft_meta.span_hz ? s.fft_meta.span_hz : rate(); }
static int line_n(void) { return s.seq && s.fft_n > 0 ? s.fft_n : 0; }
static int rnd(float v) { return (int)floorf(v + 0.5f); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float floor_now(void) { return trk.have_floor ? trk.floor_db : sp_floor(s.fft_line, line_n()); }

static void say(uint8_t attr, uint32_t ms, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s.msg, sizeof(s.msg), fmt, ap);
    va_end(ap);
    s.msg_attr = attr;
    s.msg_until = lap_millis() + ms;
}
static bool saying(void) { return s.msg[0] && (int32_t)(s.msg_until - lap_millis()) > 0; }
static int put(int x, int y, const char *t, uint8_t a)
{
    lap_put_str(x, y, t, a);
    return x + (int)strlen(t);
}
static void rput(int x, int y, int w, const char *t, uint8_t a)
{
    const int n = (int)strlen(t);
    lap_put_str(n < w ? x + w - n : x, y, t, a);
}
static void sdb(char *out, size_t cap, float v)
{
    char t[16];
    sp_fmt_db1(t, sizeof(t), v);
    snprintf(out, cap, "%s%s", t[0] == '-' ? "" : "+", t);
}
static const char *base(const char *path)
{
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}
static int64_t now_secs(void)
{
    lap_time_t t;
    lap_time(&t);
    if (t.year < 1971) return (int64_t)(lap_millis() / 1000u);
    return sp_local_secs(t.year, t.month, t.day, t.hour, t.minute, t.second);
}

/* ---- the radio ------------------------------------------------------- */

static void close_rx(void)
{
    if (s.h > 0) lap_rx_close(s.h);
    s.h = 0;
    s.seq = 0; s.fft_ready = false; s.command = 0;
}
static bool usable(const lap_radio_info_t *r) { return r->present && !r->busy && (r->features & LAP_RXF_SPECTRUM); }
static void clear_peaks(void)
{
    for (int i = 0; s.peak && i < BINS_MAX; i++) s.peak[i] = -200.0f;
    for (int i = 0; i < FFT_MAX; i++) s.fft_hold[i] = SP_NO_DB;
}

static void open_rx(void)
{
    close_rx();
    if (s.radio < 0 || s.radio >= s.nradios) return;
    const lap_radio_info_t *r = &s.radios[s.radio];
    if (!usable(r)) {
        snprintf(s.why, sizeof(s.why), "%s: %s", r->name, r->why[0] ? r->why : "no spectrum");
        return;
    }
    if (s.center < r->min_hz || s.center > r->max_hz)
        s.center = 433920000u >= r->min_hz && 433920000u <= r->max_hz ? 433920000u : (r->min_hz + r->max_hz) / 2;
    uint32_t want = 1024000;
    if (want > r->max_rate) want = r->max_rate;
    if (want < r->min_rate) want = r->min_rate;
    s.cfg = (lap_rx_config_t){ s.center, want, s.gain, LAP_RX_SPECTRUM_ONLY };
    s.h = lap_rx_open(s.radio, &s.cfg);
    if (s.h < 0) snprintf(s.why, sizeof(s.why), "%s would not open (%d)", r->name, s.h);
    else s.why[0] = 0;
    clear_peaks();
}

static void tune_to(uint64_t hz)
{
    if (s.h <= 0) { s.center = hz; return; }
    const lap_radio_info_t *r = &s.radios[s.radio];
    if (hz < r->min_hz) hz = r->min_hz;
    if (hz > r->max_hz) hz = r->max_hz;
    if (!s.command) {
        int ticket = lap_rx_control(s.h,LAP_RX_CTL_TUNE,(int64_t)hz);
        if (ticket > 0) s.command = ticket;
        else snprintf(s.why,sizeof(s.why),"tune refused (%d)",ticket);
    }
}
static void tune(int64_t delta) { tune_to((uint64_t)((int64_t)s.center + delta)); }
static int64_t step_hz(void)
{
    static const int64_t STEP[] = { 0, 100000, 25000, 12500 };
    return s.step ? STEP[s.step & 3] : (int64_t)span() / 4;
}

static void set_gain(int g)
{
    if (s.h <= 0 || !(s.radios[s.radio].features & LAP_RXF_GAIN)) return;
    const lap_radio_info_t *r = &s.radios[s.radio];
    if (g != LAP_GAIN_AUTO) {
        if (g < r->gain_min) g = r->gain_min;
        if (g > r->gain_max) g = r->gain_max;
    }
    if (s.command) return;
    if (g != LAP_GAIN_AUTO && s.info.gain_count) {
        int best=0;
        for (int i=1;i<s.info.gain_count;i++)
            if (abs(s.info.gains[i]-g)<abs(s.info.gains[best]-g)) best=i;
        g=s.info.gains[best];
    }
    int ticket=lap_rx_control(s.h,LAP_RX_CTL_GAIN,g);
    if (ticket>0) s.command=ticket;
}

/* ---- the RADIO list and the TUNE keypad: the board's own -------------- */

static void radio_picked(int index)
{
    s.radio = index;
    if (index >= 0 && index < s.nradios) snprintf(s.want_radio, sizeof(s.want_radio), "%s", s.radios[index].name);
    open_rx();
}
static void choose_radio(void)
{
    s.nradios = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if (s.nradios <= 0 || !lap_picker_open("RADIO", radio_picked)) return;
    for (int i = 0; i < s.nradios; i++) {
        const lap_radio_info_t *r = &s.radios[i];
        static char detail[40];               /* app memory: the list copies it */
        if (usable(r))
            snprintf(detail, sizeof(detail), "%lu-%lu MHz", (unsigned long)(r->min_hz / 1000000u),
                     (unsigned long)(r->max_hz / 1000000u));
        else
            snprintf(detail, sizeof(detail), "%s", r->why[0] ? r->why : "no spectrum");
        lap_picker_add(r->name, detail);
    }
    if (s.radio >= 0) lap_picker_select(s.radio);
}
static void typed(double mhz) { tune_to((uint64_t)(mhz * 1000000.0 + 0.5)); }
static void type_frequency(void) { lap_numpad_open("TUNE", "MHz", (double)(s.center / 1000u) / 1000.0, typed); }

static sp_track_cfg_t track_cfg(void)
{
    return (sp_track_cfg_t){ (float)s.pk_min_over, (uint32_t)s.pk_merge_khz * 1000u };
}

static void rank_now(void)
{
    s.norder = sp_track_rank(&trk, s.pk_sort, true, s.order, s.pk_show);
    if (!s.norder) {
        s.sel_row = 0;
        return;
    }
    int row = -1;
    for (int k = 0; k < s.norder; k++)
        if (trk.p[s.order[k]].id == s.sel_id) row = k;
    if (row < 0) row = s.sel_row < s.norder ? s.sel_row : s.norder - 1;
    s.sel_row = row;
    s.sel_id = trk.p[s.order[row]].id;
}
static const sp_peak_t *sel_peak(void) { return s.norder ? &trk.p[s.order[s.sel_row]] : NULL; }
static void sel_move(int d)
{
    rank_now();
    if (!s.norder) return;
    s.sel_row = clampi(s.sel_row + d, 0, s.norder - 1);
    s.sel_id = trk.p[s.order[s.sel_row]].id;
}

static void mk_to_peak(bool next)
{
    const int n = line_n();
    if (!n) {
        say(A(LAP_UI_WARN), 5000, "no spectrum yet: r RADIO picks a radio");
        return;
    }
    const uint32_t sp = span();
    const int mb = sp_merge_bins(sp, n, (uint32_t)s.pk_merge_khz * 1000u);
    int pk[SP_FIND_MAX];
    const int np = sp_find_peaks(s.fft_line, n, floor_now() + (float)s.pk_min_over, mb, pk, SP_FIND_MAX);
    int b;
    if (!np) b = sp_max_bin(s.fft_line, n);
    else if (next && s.mk && sp_in_span(s.center, sp, s.mk_hz))
        b = sp_next_peak(pk, np, s.fft_line, n, sp_hz_bin(s.center, sp, n, s.mk_hz), mb);
    else b = pk[0];
    s.mk_hz = sp_bin_hz(s.center, sp, n, b);
    if (!s.mk) s.mk = MK_ON;
}
static void mk_on(void)
{
    if (!line_n()) {
        if (!sp_in_span(s.center, span(), s.mk_hz)) s.mk_hz = s.center;
        s.mk = MK_ON;
        return;
    }
    if (!sp_in_span(s.center, span(), s.mk_hz)) mk_to_peak(false);
    s.mk = MK_ON;
}
static void mk_set(int m)
{
    if (m == MK_OFF) { s.mk = MK_OFF; return; }
    if (s.mk == MK_OFF) mk_on();
    if (m == MK_DELTA && s.mk != MK_DELTA) s.ref_hz = s.mk_hz;
    s.mk = m;
}
static void mk_cycle(void) { mk_set(s.mk == MK_OFF ? MK_ON : s.mk == MK_ON ? MK_DELTA : MK_OFF); }
static void mk_move(int dir)
{
    const int n = line_n();
    if (!n) return;
    const uint32_t sp = span();
    if (s.mk_move == MOVE_STEP) {
        const int64_t lo = (int64_t)(s.center - sp / 2u);
        int64_t hz = (int64_t)s.mk_hz + dir * step_hz();
        if (hz < lo) hz = lo;
        if (hz > lo + (int64_t)sp - 1) hz = lo + (int64_t)sp - 1;
        s.mk_hz = (uint64_t)hz;
        return;
    }
    const int d = s.mk_move == MOVE_BIN || s.sw <= 0 ? 1 : (n + s.sw / 2) / s.sw;
    const int b = clampi(sp_hz_bin(s.center, sp, n, s.mk_hz) + dir * (d < 1 ? 1 : d), 0, n - 1);
    s.mk_hz = sp_bin_hz(s.center, sp, n, b);
}
static void mk_centre(void)
{
    if (!s.mk) { say(A(LAP_UI_WARN), 5000, "no marker to centre: m MARK puts one on"); return; }
    tune_to(s.mk_hz);
}

static void peak_centre(void)
{
    const sp_peak_t *p = sel_peak();
    if (!p) return;
    char t[24];
    fmt_hz(t, sizeof(t), p->hz);
    tune_to(p->hz);
    say(LAP_UI_TEXT, 4000, "centring %s MHz", t);
}
static void peak_mark(void)
{
    const sp_peak_t *p = sel_peak();
    if (!p) return;
    if (s.mk == MK_OFF) s.mk = MK_ON;
    s.mk_hz = p->hz;
    s.page = PAGE_SPECTRUM;
}
static void clear_all(void)
{
    sp_track_reset(&trk);
    clear_peaks();
    s.sel_id = 0;
    s.sel_row = s.top_row = s.norder = 0;
    say(LAP_UI_TEXT, 4000, "cleared the peak table and the held trace");
}

static const char *const WINDOWS[]={"RECT","HANN","BLACKMAN"};

static const char *sd_why(int r)
{
    if (!s.sd_hw) return "no SD card";
    switch (r) {
    case LAP_SD_ENOENT: return "no card or no folder";
    case LAP_SD_EIO: return "card error";
    case LAP_SD_EACCES: return "card is read-only";
    case LAP_SD_EINVAL: return "write refused";
    default: return "write failed";
    }
}

static int add_rows(char *buf, int cap, int *len, int64_t now, uint32_t ms, int *skipped)
{
    int order[SP_TRACK_MAX];
    const int m = sp_track_rank(&trk, s.pk_sort, true, order, s.pk_show);
    int rows = 0;
    for (int k = 0; k < m; k++) {
        const int n = sp_csv_peak_row(row_buf, sizeof(row_buf), now, ms, k + 1, &trk.p[order[k]], trk.floor_db);
        if (*len + n >= cap) continue;
        memcpy(buf + *len, row_buf, (size_t)n);
        *len += n;
        rows++;
    }
    if (*len < cap) buf[*len] = 0;
    if (skipped) *skipped = m - rows;
    return rows;
}

static void save_now(bool trace, bool peaks)
{
    if (!s.sd_hw) { say(A(LAP_UI_WARN), 10000, "NO SD CARD: insert one, then s SAVE"); return; }
    if (io.save_mask) { say(A(LAP_UI_WARN), 4000, "still saving the last one"); return; }
    const int n = line_n();
    if (!n) { say(A(LAP_UI_WARN), 8000, "NOTHING TO SAVE yet: r RADIO picks a radio"); return; }
    const int64_t now = now_secs();
    const uint32_t ms = lap_millis();
    if (trace) {
        const size_t cap = 1024 + (size_t)n * 32;
        io.trace = malloc(cap);
        if (!io.trace) { say(A(LAP_UI_ALARM), 10000, "SAVE FAILED: no memory for the trace"); return; }
        const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
        char g[16];
        const int ga = abs(s.gain);
        if (s.gain == LAP_GAIN_AUTO) snprintf(g, sizeof(g), "AGC");
        else snprintf(g, sizeof(g), "%s%d.%d dB", s.gain < 0 ? "-" : "", ga / 10, ga % 10);
        const int win = s.fft_meta.window < 3 ? s.fft_meta.window : s.fft_cfg.window % 3;
        const sp_trace_info_t info = { r ? r->name : "", WINDOWS[win], g, s.center, span(), n,
                                       s.fft_cfg.averages, floor_now(), now };
        int len = sp_csv_trace_head(io.trace, cap, &info);
        for (int k = 0; k < n; k++)
            len += sp_csv_trace_row(io.trace + len, cap - (size_t)len, sp_bin_hz(s.center, span(), n, k), s.fft_line[k],
                                    s.fft_hold[k]);
        io.len[OP_TRACE] = len;
        sp_file_name(io.path[OP_TRACE], sizeof(io.path[OP_TRACE]), "trace", now);
        io.want[OP_TRACE] = true;
        io.save_mask |= 1 << OP_TRACE;
        io.save_bins = n;
    }
    if (peaks) {
        io.len[OP_PEAKS] = sp_csv_peaks_head(peaks_buf, PEAKS_CAP);
        io.save_rows = add_rows(peaks_buf, PEAKS_CAP, &io.len[OP_PEAKS], now, ms, NULL);
        sp_file_name(io.path[OP_PEAKS], sizeof(io.path[OP_PEAKS]), "peaks", now);
        io.want[OP_PEAKS] = true;
        io.save_mask |= 1 << OP_PEAKS;
    }
    io.done_mask = 0;
    say(LAP_UI_TEXT, 4000, "saving to %s ...", SP_DIR + 8);
}

static void log_toggle(void)
{
    if (s.log_on) {
        s.log_on = false;
        if (io.len[OP_LOG]) io.want[OP_LOG] = true;
        say(LAP_UI_TEXT, 6000, "LOG off: %s, %lu rows", base(io.path[OP_LOG]),
            (unsigned long)(s.log_rows + (uint32_t)io.log_rows_pending));
        return;
    }
    if (!s.sd_hw) { say(A(LAP_UI_WARN), 10000, "NO SD CARD: insert one, then l LOG"); return; }
    if (io.want[OP_LOG] || (io.job >= 0 && io.op == OP_LOG)) {
        say(A(LAP_UI_WARN), 4000, "the last log is still being written");
        return;
    }
    s.log_on = true;
    s.log_rows = s.log_drops = 0;
    io.log_started = false;
    io.len[OP_LOG] = 0;
    io.log_rows_pending = 0;
    sp_file_name(io.path[OP_LOG], sizeof(io.path[OP_LOG]), "peaklog", now_secs());
    s.log_last_ms = lap_millis() - (uint32_t)s.log_every * 1000u;
    s.log_sweeps_at = trk.sweeps - 1u;
    say(A(LAP_UI_LIVE), 6000, "LOG on: %s every %d s", base(io.path[OP_LOG]), s.log_every);
}

static void log_tick(void)
{
    if (!s.log_on) return;
    const uint32_t now = lap_millis();
    if (now - s.log_last_ms < (uint32_t)s.log_every * 1000u) return;
    s.log_last_ms = now;
    if (trk.sweeps == s.log_sweeps_at) return;
    s.log_sweeps_at = trk.sweeps;
    if (!io.log_started && !io.len[OP_LOG]) io.len[OP_LOG] = sp_csv_peaks_head(log_buf, LOG_CAP);
    int skipped = 0;
    io.log_rows_pending += add_rows(log_buf, LOG_CAP, &io.len[OP_LOG], now_secs(), now, &skipped);
    s.log_drops += (uint32_t)skipped;
    io.want[OP_LOG] = true;
}

static void io_done(int op, int r)
{
    char m[96];
    if (r < 0) {
        io.dir = 0;
        if (op == OP_LOG) {
            s.log_on = false;
            io.want[OP_LOG] = false;
            io.len[OP_LOG] = 0;
            say(A(LAP_UI_ALARM), 12000, "LOG STOPPED: %s (%d). l LOG again", sd_why(r), r);
        } else {
            io.want[OP_TRACE] = io.want[OP_PEAKS] = false;
            free(io.trace);
            io.trace = NULL;
            io.save_mask = io.done_mask = 0;
            say(A(LAP_UI_ALARM), 12000, "SAVE FAILED: %s (%d). s SAVE again", sd_why(r), r);
        }
        return;
    }
    if (op == OP_LOG) return;
    io.done_mask |= 1 << op;
    if (io.done_mask != io.save_mask) return;
    const char *tr = base(io.path[OP_TRACE]), *pk = base(io.path[OP_PEAKS]);
    if (io.save_mask == 3) snprintf(m, sizeof(m), "SAVED %s + peaks (%d bins, %d rows)", tr, io.save_bins, io.save_rows);
    else if (io.save_mask == 1) snprintf(m, sizeof(m), "SAVED %s (%d bins)", tr, io.save_bins);
    else snprintf(m, sizeof(m), "SAVED %s (%d rows)", pk, io.save_rows);
    if ((int)strlen(m) > lap_cols() - 2) snprintf(m, sizeof(m), "SAVED %s%s", io.save_mask & 1 ? tr : pk, io.save_mask == 3 ? " + peaks" : "");
    say(A(LAP_UI_LIVE), 8000, "%s", m);
    io.save_mask = io.done_mask = 0;
}

static const char *op_buf(int op) { return op == OP_TRACE ? io.trace : op == OP_PEAKS ? peaks_buf : log_buf; }

static void io_step(void)
{
    if (io.job >= 0) {
        const int r = lap_sd_poll(io.job);
        if (r == LAP_SD_PENDING) return;
        const int op = io.op;
        io.job = -1;
        if (op < 0) io.dir++;
        else io_done(op, r);
    }
    int op = -1;
    for (int k = 0; k < OP_N && op < 0; k++)
        if (io.want[k]) op = k;
    if (op < 0) return;
    if (io.dir < 2) {
        const int j = lap_sd_mkdir(io.dir ? SP_DIR : SP_ROOT);
        if (j == LAP_SD_EBUSY) return;
        if (j < 0) io.dir++;
        else { io.job = j; io.op = -1; }
        return;
    }
    if (op == OP_TRACE && !io.trace) { io.want[op] = false; return; }
    const bool append = op == OP_LOG && io.log_started;
    const int j = lap_sd_write(io.path[op], append ? LAP_SD_APPEND : 0, op_buf(op), (uint32_t)io.len[op]);
    if (j == LAP_SD_EBUSY) return;
    io.want[op] = false;
    if (op == OP_TRACE) { free(io.trace); io.trace = NULL; }
    if (op == OP_LOG) {
        io.log_started = true;
        s.log_rows += (uint32_t)io.log_rows_pending;
        io.log_rows_pending = 0;
        io.len[OP_LOG] = 0;
    }
    if (j < 0) { io_done(op, j); return; }
    io.job = j;
    io.op = op;
}

static void fill_saved(saved_t *c)
{
    memset(c, 0, sizeof(*c));
    c->center = s.center;
    c->gain = s.gain;
    c->fft_size = s.fft_cfg.fft_size;
    c->range_db = (uint16_t)s.range_db;
    c->pk_merge_khz = (uint16_t)s.pk_merge_khz;
    c->log_every = (uint16_t)s.log_every;
    c->hold = s.hold;
    c->step = (uint8_t)s.step;
    c->window = (uint8_t)s.fft_cfg.window;
    c->averages = (uint8_t)s.fft_cfg.averages;
    c->mk_move = (uint8_t)s.mk_move;
    c->pk_show = (uint8_t)s.pk_show;
    c->pk_min_over = (uint8_t)s.pk_min_over;
    c->pk_sort = (uint8_t)s.pk_sort;
    snprintf(c->radio, sizeof(c->radio), "%s", s.radio >= 0 && s.radio < s.nradios ? s.radios[s.radio].name : s.want_radio);
}
static void apply_saved(const saved_t *c)
{
    if (c->center) s.center = c->center;
    s.gain = c->gain;
    s.fft_cfg.fft_size = c->fft_size == 256 || c->fft_size == 1024 ? c->fft_size : 512;
    s.fft_cfg.window = c->window < 3 ? c->window : LAP_SPEC_HANN;
    s.fft_cfg.averages = (uint16_t)clampi(c->averages, 1, 16);
    s.range_db = clampi(c->range_db, 40, 100);
    s.hold = c->hold != 0;
    s.step = c->step & 3;
    s.mk_move = c->mk_move < 3 ? c->mk_move : MOVE_CELL;
    s.pk_show = clampi(c->pk_show, 3, 16);
    s.pk_min_over = clampi(c->pk_min_over, 3, 40);
    s.pk_merge_khz = clampi(c->pk_merge_khz, 1, 200);
    s.pk_sort = c->pk_sort < SP_SORT_COUNT ? c->pk_sort : SP_SORT_HOLD;
    s.log_every = clampi(c->log_every, 5, 600);
    memcpy(s.want_radio, c->radio, sizeof(s.want_radio));
    s.want_radio[sizeof(s.want_radio) - 1] = 0;
}
static void cfg_step(void)
{
    if (s.cfg_job >= 0) {
        if (lap_sd_poll(s.cfg_job) == LAP_SD_PENDING) return;
        s.cfg_job = -1;
    }
    if (lap_frame() % 75) return;
    fill_saved(&cur);
    if (!memcmp(&cur, &saved, sizeof(cur))) return;
    const int j = lap_save_write("settings", &cur, sizeof(cur), SAVE_SCHEMA);
    if (j == LAP_SD_EBUSY) return;
    saved = cur;
    if (j >= 0) s.cfg_job = j;
}

/* ---- OPTIONS: one tree, a level below for each part ------------------- */

enum { OPT_AUTO, OPT_GAIN, OPT_STEP, OPT_FREQ, OPT_HOLD, OPT_RANGE, OPT_FFT, OPT_WINDOW, OPT_AVG, OPT_PPM,
       OPT_CLEAR_HOLD, OPT_MK, OPT_MK_MOVE, OPT_MK_PEAK, OPT_MK_NEXT, OPT_MK_CENTRE,
       OPT_PK_SHOW, OPT_PK_MIN, OPT_PK_MERGE, OPT_PK_SORT, OPT_PK_CLEAR,
       OPT_LOG, OPT_LOG_EVERY, OPT_SAVE_TRACE, OPT_SAVE_PEAKS };
static const char *const STEPS[] = { "1/4 SPAN", "100 kHz", "25 kHz", "12.5 kHz" };
static double opt_get(int id)
{
    switch (id) {
    case OPT_AUTO: return s.gain == LAP_GAIN_AUTO;
    case OPT_GAIN: return s.gain == LAP_GAIN_AUTO ? 0 : s.gain / 10.0;
    case OPT_STEP: return s.step;
    case OPT_FREQ: return (double)(s.center / 1000u) / 1000.0;
    case OPT_HOLD: return s.hold;
    case OPT_FFT: return s.fft_cfg.fft_size==256 ? 0 : s.fft_cfg.fft_size==512 ? 1 : 2;
    case OPT_WINDOW: return s.fft_cfg.window;
    case OPT_AVG: return s.fft_cfg.averages;
    case OPT_PPM: return s.ppm;
    case OPT_RANGE: return s.range_db;
    case OPT_MK: return s.mk;
    case OPT_MK_MOVE: return s.mk_move;
    case OPT_PK_SHOW: return s.pk_show;
    case OPT_PK_MIN: return s.pk_min_over;
    case OPT_PK_MERGE: return s.pk_merge_khz;
    case OPT_PK_SORT: return s.pk_sort;
    case OPT_LOG: return s.log_on;
    case OPT_LOG_EVERY: return s.log_every;
    default: return 0;
    }
}
static void opt_set(int id, double v)
{
    const lap_radio_info_t *r = s.radio >= 0 ? &s.radios[s.radio] : NULL;
    const int iv = (int)(v + (v < 0 ? -0.5 : 0.5));
    switch (id) {
    case OPT_AUTO: set_gain(v > 0.5 ? LAP_GAIN_AUTO : r ? (r->gain_min + r->gain_max) / 2 : 0); break;
    case OPT_GAIN: set_gain((int)(v * 10.0 + (v < 0 ? -0.5 : 0.5))); break;
    case OPT_STEP: s.step = (int)v & 3; break;
    case OPT_FREQ: typed(v); break;
    case OPT_HOLD: s.hold = v > 0.5; if (!s.hold) clear_peaks(); break;
    case OPT_FFT: s.fft_cfg.fft_size=256u<<(int)v; s.fft_ready=false; clear_peaks(); break;
    case OPT_WINDOW: s.fft_cfg.window=(uint16_t)v; s.fft_ready=false; clear_peaks(); break;
    case OPT_AVG: s.fft_cfg.averages=(uint16_t)v; s.fft_ready=false; break;
    case OPT_PPM:
        if (!s.command && s.h>0) { int ticket=lap_rx_control(s.h,LAP_RX_CTL_PPM,(int)v); if (ticket>0) s.command=ticket; }
        break;
    case OPT_RANGE: s.range_db = clampi(iv, 40, 100); break;
    case OPT_CLEAR_HOLD: clear_peaks(); break;
    case OPT_MK: mk_set(clampi(iv, 0, 2)); break;
    case OPT_MK_MOVE: s.mk_move = clampi(iv, 0, 2); break;
    case OPT_MK_PEAK: mk_to_peak(false); break;
    case OPT_MK_NEXT: mk_to_peak(true); break;
    case OPT_MK_CENTRE: mk_centre(); break;
    case OPT_PK_SHOW: s.pk_show = clampi(iv, 3, 16); break;
    case OPT_PK_MIN: s.pk_min_over = clampi(iv, 3, 40); break;
    case OPT_PK_MERGE: s.pk_merge_khz = clampi(iv, 1, 200); break;
    case OPT_PK_SORT: s.pk_sort = clampi(iv, 0, SP_SORT_COUNT - 1); break;
    case OPT_PK_CLEAR: clear_all(); break;
    case OPT_LOG: if ((v > 0.5) != s.log_on) log_toggle(); break;
    case OPT_LOG_EVERY: s.log_every = clampi(iv, 5, 600); break;
    case OPT_SAVE_TRACE: save_now(true, false); break;
    case OPT_SAVE_PEAKS: save_now(false, true); break;
    default: break;
    }
}
static const char *const FFT_NAMES[]={"256","512","1024"};
static const char *const MK_NAMES[] = { "OFF", "ON", "DELTA" };
static const char *const MOVE_NAMES[] = { "1 BIN", "1 CELL", "STEP" };
static const char *const SORT_NAMES[] = { "HOLD", "NOW", "FREQ", "SWEEPS" };
static const lap_opt_t SPECTRUM_ROWS[] = {
    { .label = "FFT SIZE", .kind = LAP_OPT_CYCLE, .id = OPT_FFT, .names = FFT_NAMES, .n = 3 },
    { .label = "WINDOW", .kind = LAP_OPT_CYCLE, .id = OPT_WINDOW, .names = WINDOWS, .n = 3 },
    { .label = "AVERAGES", .kind = LAP_OPT_LEVEL, .id = OPT_AVG, .lo = 1, .hi = 16, .step = 1 },
    { .label = "PEAK HOLD", .kind = LAP_OPT_TOGGLE, .id = OPT_HOLD },
    { .label = "CLEAR HOLD", .kind = LAP_OPT_ACTION, .id = OPT_CLEAR_HOLD },
    { .label = "RANGE", .kind = LAP_OPT_LEVEL, .id = OPT_RANGE, .lo = 40, .hi = 100, .step = 10, .unit = "dB" },
};
static const lap_opt_list_t SPECTRUM_LIST = { "SPECTRUM", SPECTRUM_ROWS, 6, NULL, NULL };
static const lap_opt_t MARKER_ROWS[] = {
    { .label = "MARKER", .kind = LAP_OPT_CYCLE, .id = OPT_MK, .names = MK_NAMES, .n = 3 },
    { .label = "MOVE BY", .kind = LAP_OPT_CYCLE, .id = OPT_MK_MOVE, .names = MOVE_NAMES, .n = 3 },
    { .label = "TO THE PEAK", .kind = LAP_OPT_ACTION, .id = OPT_MK_PEAK },
    { .label = "NEXT PEAK", .kind = LAP_OPT_ACTION, .id = OPT_MK_NEXT },
    { .label = "CENTRE ON IT", .kind = LAP_OPT_ACTION, .id = OPT_MK_CENTRE },
};
static const lap_opt_list_t MARKER_LIST = { "MARKERS", MARKER_ROWS, 5, NULL, NULL };
static const lap_opt_t PEAK_ROWS[] = {
    { .label = "ROWS", .kind = LAP_OPT_LEVEL, .id = OPT_PK_SHOW, .lo = 3, .hi = 16, .step = 1 },
    { .label = "OVER THE FLOOR", .kind = LAP_OPT_LEVEL, .id = OPT_PK_MIN, .lo = 3, .hi = 40, .step = 1, .unit = "dB" },
    { .label = "MERGE WITHIN", .kind = LAP_OPT_LEVEL, .id = OPT_PK_MERGE, .lo = 1, .hi = 200, .step = 5, .unit = "kHz" },
    { .label = "SORT BY", .kind = LAP_OPT_CYCLE, .id = OPT_PK_SORT, .names = SORT_NAMES, .n = 4 },
    { .label = "CLEAR TABLE", .kind = LAP_OPT_ACTION, .id = OPT_PK_CLEAR },
};
static const lap_opt_list_t PEAK_LIST = { "PEAKS", PEAK_ROWS, 5, NULL, NULL };
static const lap_opt_t LOG_ROWS[] = {
    { .label = "LOG PEAKS", .kind = LAP_OPT_TOGGLE, .id = OPT_LOG },
    { .label = "EVERY", .kind = LAP_OPT_LEVEL, .id = OPT_LOG_EVERY, .lo = 5, .hi = 600, .step = 5, .unit = "s" },
    { .label = "SAVE TRACE NOW", .kind = LAP_OPT_ACTION, .id = OPT_SAVE_TRACE },
    { .label = "SAVE PEAKS NOW", .kind = LAP_OPT_ACTION, .id = OPT_SAVE_PEAKS },
};
static const lap_opt_list_t LOG_LIST = { "LOG", LOG_ROWS, 4, NULL, NULL };
static lap_opt_t radio_rows[5];
static lap_opt_list_t radio_list;
static lap_opt_t rows[6];
static lap_opt_list_t options;
static void open_options(void)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    int n = 0;
    if (r && (r->features & LAP_RXF_GAIN)) {
        radio_rows[n++] = (lap_opt_t){ .label = "AUTO GAIN", .kind = LAP_OPT_TOGGLE, .id = OPT_AUTO };
        radio_rows[n++] = (lap_opt_t){ .label = "GAIN", .kind = LAP_OPT_LEVEL, .id = OPT_GAIN, .lo = r->gain_min / 10.0,
                                       .hi = r->gain_max / 10.0, .step = 3, .unit = "dB" };
    }
    if (r && s.h>0 && lap_radio_info2(s.radio,&s.info,sizeof(s.info))==0 && (s.info.controls&(1u<<LAP_RX_CTL_PPM)))
        radio_rows[n++] = (lap_opt_t){ .label = "PPM", .kind = LAP_OPT_NUMBER, .id = OPT_PPM, .lo = -100, .hi = 100, .step = 1 };
    radio_rows[n++] = (lap_opt_t){ .label = "STEP", .kind = LAP_OPT_CYCLE, .id = OPT_STEP, .names = STEPS, .n = 4 };
    radio_rows[n++] = (lap_opt_t){ .label = "FREQUENCY", .kind = LAP_OPT_NUMBER, .id = OPT_FREQ,
                                   .lo = r ? r->min_hz / 1e6 : 1, .hi = r ? r->max_hz / 1e6 : 6000, .unit = "MHz" };
    radio_list = (lap_opt_list_t){ "RADIO", radio_rows, n, NULL, NULL };
    rows[0] = (lap_opt_t){ .label = "SPECTRUM", .kind = LAP_OPT_MENU, .sub = &SPECTRUM_LIST };
    rows[1] = (lap_opt_t){ .label = "RADIO", .kind = LAP_OPT_MENU, .sub = &radio_list };
    rows[2] = (lap_opt_t){ .label = "MARKERS", .kind = LAP_OPT_MENU, .sub = &MARKER_LIST };
    rows[3] = (lap_opt_t){ .label = "PEAKS", .kind = LAP_OPT_MENU, .sub = &PEAK_LIST };
    rows[4] = (lap_opt_t){ .label = "LOG", .kind = LAP_OPT_MENU, .sub = &LOG_LIST };
    rows[5] = (lap_opt_t){ .label = "DISPLAY", .kind = LAP_OPT_DISPLAY };
    options = (lap_opt_list_t){ "SPECTRE", rows, 6, opt_get, opt_set };
    lap_options_open(&options);
}

/* ---- a new line ------------------------------------------------------- */

static void take_line(void)
{
    float sum = 0, mx = -200.0f;
    int at = 0;
    for (int i = 0; i < s.bins; i++) {
        const float v = s.line[i];
        sum += v;
        if (v > mx) { mx = v; at = i; }
        if (v > s.peak[i]) s.peak[i] = v;
    }
    /* The mean in dB sits on the noise: a few carriers barely move it. */
    const float mean = sum / (float)s.bins;
    s.floor_db = s.seq <= 1 ? mean : s.floor_db * 0.9f + mean * 0.1f;
    s.peak_db = mx;
    s.peak_hz = s.center - span() / 2 + (uint64_t)span() * (uint64_t)(2 * at + 1) / (uint64_t)(2 * s.bins);
    /* The board's waterfall takes the same line, scaled the way the trace is. */
    s.wf = (lap_wf_line_t){ s.center, span(), s.floor_db - 4.0f, s.floor_db + (float)s.range_db * 0.6f, false };
    lap_wf_push(s.line, s.bins, &s.wf);
    const sp_track_cfg_t c = track_cfg();
    sp_track_feed(&trk, s.fft_line, s.fft_n, s.center, span(), &c, lap_millis());
}

/* ---- the screen ------------------------------------------------------- */

static void layout(void)
{
    const int W = lap_cols(), H = lap_rows();
    s.kh = lap_ui_keys_rows(s.page == PAGE_PEAKS ? KEYS_PEAKS : KEYS_SPECTRUM);
    s.ky = H - s.kh;
    s.sx = 5; s.sw = W - s.sx - 1; s.sy = 4;
    const int body = s.ky - 1 - s.sy - 2;        /* the axis row, the readout row, the status row */
    s.sh = body / 2 < 4 ? 4 : body / 2;
    s.ry = s.sy + s.sh + 1;
    s.wy = s.ry + 1;
    s.wh = body - s.sh;
    if (s.wh < 3) s.wh = 3;
}

static void read_cutout(void)
{
    char t[32];
    s.cut_w = 0;
    if (!lap_value_text("ui.cutout", t, sizeof(t))) return;
    char *p = t;
    const int x = (int)strtol(p, &p, 10); if (*p == ',') p++;
    const int y = (int)strtol(p, &p, 10); if (*p == ',') p++;
    const int w = (int)strtol(p, &p, 10); if (*p == ',') p++;
    const int h = (int)strtol(p, &p, 10);
    if (w > 0 && h > 0) { s.cut_x = x; s.cut_y = y; s.cut_w = w; s.cut_h = h; }
}

static int level_dot(float db, int dots)
{
    float t = (db - (s.floor_db - 5.0f)) / (float)s.range_db;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return dots - 1 - (int)(t * (float)(dots - 1) + 0.5f);   /* 0 is the top dot row */
}

/* SPECTRE's face: the trace as a braille line joined column to column, a
   dotted floor under it and the held peaks above it in amber. */
static void draw_trace(void)
{
    const int dots_h = s.sh * 4;
    static const uint8_t BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    int prev = -1;
    for (int cx = 0; cx < s.sw; cx++) {
        int top[2], hold[2], from[2];
        for (int k = 0; k < 2; k++) {
            const int i = (cx * 2 + k) * s.bins / (s.sw * 2);
            top[k] = s.seq ? level_dot(s.line[i], dots_h) : dots_h;
            hold[k] = s.hold && s.seq ? level_dot(s.peak[i], dots_h) : dots_h;
            from[k] = prev < 0 ? top[k] : prev;
            prev = top[k];
        }
        for (int cy = 0; cy < s.sh; cy++) {
            uint8_t trace = 0, fill = 0, held = 0;
            for (int k = 0; k < 2; k++)
                for (int r = 0; r < 4; r++) {
                    const int d = cy * 4 + r;
                    const int lo = from[k] < top[k] ? from[k] : top[k], hi = from[k] > top[k] ? from[k] : top[k];
                    if (d >= lo && d <= hi + 1) trace |= BIT[k][r];
                    else if (d > hi + 1 && !(d & 3) && ((d / 4 + cx + k) & 1)) fill |= BIT[k][r];
                    if (d == hold[k] && d < lo) held |= BIT[k][r];
                }
            const uint8_t dots = trace | fill | held;
            const uint8_t col = trace ? LAP_CYAN | LAP_BRIGHT : held ? LAP_YELLOW | LAP_BRIGHT : LAP_BLUE;
            lap_put_cell(s.sx + cx, s.sy + cy, dots ? LAP_BRAILLE(dots) : ' ', A(col));
        }
    }
    for (int q = 0; q <= 4; q++) {           /* the dB scale, ticks every quarter */
        const int row = s.sy + (s.sh - 1) * q / 4;
        char t[8];
        snprintf(t, sizeof(t), "%4d", (int)(s.floor_db - 5.0f + (float)s.range_db * (float)(4 - q) / 4.0f));
        lap_put_str(0, row, t, LAP_UI_FAINT);
    }
    lap_vline(4, s.sy, s.sh, '|', A(LAP_BLUE));
    for (int q = 0; q <= 4; q++) lap_put_cell(4, s.sy + (s.sh - 1) * q / 4, '+', A(LAP_BLUE | LAP_BRIGHT));
    const int y = s.sy + s.sh;               /* the span along the bottom */
    lap_hline(s.sx, y, s.sw, '-', A(LAP_BLUE));
    for (int q = 0; q <= 4; q++) lap_put_cell(s.sx + (s.sw - 1) * q / 4, y, '+', A(LAP_BLUE | LAP_BRIGHT));
    char t[24];
    snprintf(t, sizeof(t), "-%luk", (unsigned long)(span() / 2000u));
    lap_put_str(s.sx, y, t, A(LAP_CYAN));
    snprintf(t, sizeof(t), "+%luk", (unsigned long)(span() / 2000u));
    lap_put_str(s.sx + s.sw - (int)strlen(t), y, t, A(LAP_CYAN));
    lap_put_cell(s.sx + s.sw / 2, y, '^', A(LAP_YELLOW | LAP_BRIGHT));
}

static int col_of(uint64_t hz)
{
    const uint32_t sp = span();
    if (!sp || s.sw <= 0) return -1;
    const uint64_t lo = s.center - sp / 2u;
    if (hz < lo) return -1;
    if (hz >= lo + sp) return s.sw;
    return (int)((hz - lo) * (uint64_t)s.sw / sp);
}

static void draw_mark(uint64_t hz, char tag, uint8_t attr)
{
    const int c = col_of(hz), axis = s.sy + s.sh;
    if (c < 0 || c >= s.sw) {
        const int x = c < 0 ? s.sx : s.sx + s.sw - 1;
        lap_put_cell(x, s.sy, c < 0 ? '<' : '>', attr);
        lap_put_cell(x, axis, tag, attr);
        return;
    }
    const int dots_h = s.sh * 4;
    int top = dots_h, held = dots_h;
    for (int k = 0; k < 2; k++) {
        const int i = (c * 2 + k) * s.bins / (s.sw * 2);
        if (!s.seq || i >= s.bins) continue;
        const int t = level_dot(s.line[i], dots_h), h = level_dot(s.peak[i], dots_h);
        if (t < top) top = t;
        if (s.hold && h < held) held = h;
    }
    const int row = top / 4, clear = (held < top ? held : top) / 4;
    const int stop = clear < row - 1 ? clear : row - 1;
    for (int r = 0; r < stop; r++) lap_put_cell(s.sx + c, s.sy + r, ':', LAP_UI_FAINT);
    if (row > 0) lap_put_cell(s.sx + c, s.sy + row - 1, 'v', attr);
    lap_put_cell(s.sx + c, axis, tag, attr);
}

static void draw_markers(void)
{
    if (s.mk == MK_OFF) return;
    if (s.mk == MK_DELTA) draw_mark(s.ref_hz, 'R', A(LAP_MAGENTA | LAP_BRIGHT));
    draw_mark(s.mk_hz, 'M', A(LAP_WHITE | LAP_BRIGHT));
}

static void draw_readout(void)
{
    const int y = s.ry, W = lap_cols(), n = line_n();
    const uint32_t sp = span();
    char a[24], b[24];
    if (s.mk == MK_OFF) {
        int x = put(1, y, "TOP", LAP_UI_DIM);
        if (!n) return;
        if (!s.norder) {
            snprintf(a, sizeof(a), "+%d dB", s.pk_min_over);
            x = put(x + 2, y, "nothing over the floor by", LAP_UI_DIM);
            put(x + 1, y, a, A(LAP_UI_VALUE));
            return;
        }
        for (int k = 0; k < s.norder && k < 9; k++) {
            const sp_peak_t *p = &trk.p[s.order[k]];
            char r[4];
            sp_fmt_mhz3(a, sizeof(a), p->hz);
            snprintf(b, sizeof(b), "%d", rnd(p->now_db));
            snprintf(r, sizeof(r), "%d", k + 1);
            if (x + 4 + (int)strlen(a) + (int)strlen(b) >= W) break;
            x = put(x + 2, y, r, A(LAP_MAGENTA | LAP_BRIGHT));
            x = put(x + 1, y, a, LAP_UI_TEXT);
            x = put(x + 1, y, b, A(p->up ? LAP_UI_LIVE : LAP_WHITE));
        }
        return;
    }
    int x = put(1, y, "M", A(LAP_WHITE | LAP_BRIGHT));
    fmt_hz(a, sizeof(a), s.mk_hz);
    x = put(x + 1, y, a, LAP_UI_TEXT);
    const bool in = n && sp_in_span(s.center, sp, s.mk_hz);
    const int bin = in ? sp_hz_bin(s.center, sp, n, s.mk_hz) : 0;
    if (!in) x = put(x + 1, y, n ? "off the span: k PEAK, ENTER centres" : "--", n ? A(LAP_UI_WARN) : LAP_UI_DIM);
    else {
        sp_fmt_db1(b, sizeof(b), s.fft_line[bin]);
        x = put(x + 1, y, b, A(LAP_UI_LIVE));
        x = put(x + 1, y, "dB", LAP_UI_DIM);
        if (s.mk == MK_ON || W >= 100) {
            if (W - x >= 24) {
                sp_fmt_db1(b, sizeof(b), s.fft_hold[bin]);
                x = put(x + 2, y, "hold", LAP_UI_DIM);
                x = put(x + 1, y, b, A(LAP_YELLOW | LAP_BRIGHT));
            }
            if (W - x >= 16) {
                sdb(b, sizeof(b), s.fft_line[bin] - floor_now());
                x = put(x + 2, y, b, A(LAP_UI_LIVE));
                x = put(x + 1, y, "over", LAP_UI_DIM);
            }
        }
    }
    if (s.mk != MK_DELTA) return;
    x = put(x + 2, y, "dM", A(LAP_MAGENTA | LAP_BRIGHT));
    sp_fmt_dhz(a, sizeof(a), (int64_t)s.mk_hz - (int64_t)s.ref_hz);
    x = put(x + 1, y, a, LAP_UI_TEXT);
    if (in && sp_in_span(s.center, sp, s.ref_hz)) {
        sdb(b, sizeof(b), s.fft_line[bin] - s.fft_line[sp_hz_bin(s.center, sp, n, s.ref_hz)]);
        x = put(x + 1, y, b, A(LAP_UI_LIVE));
        put(x + 1, y, "dB", LAP_UI_DIM);
    }
}

static void draw_tabs(void)
{
    const int W = lap_cols(), w = 17, x = W - w - 1;
    if (x < 24) return;
    for (int y = 0; y < 2; y++) {
        if (s.cut_w && s.cut_y <= y && s.cut_y + s.cut_h > y && s.cut_x < x + w && s.cut_x + s.cut_w > x) continue;
        const bool pk = s.page == PAGE_PEAKS;
        int cx = put(x, y, pk ? " " : "[", A(LAP_UI_FRAME));
        cx = put(cx, y, "SPECTRUM", pk ? LAP_UI_DIM : LAP_UI_TEXT);
        cx = put(cx, y, pk ? " [" : "] ", A(LAP_UI_FRAME));
        cx = put(cx, y, "PEAKS", pk ? LAP_UI_TEXT : LAP_UI_DIM);
        put(cx, y, pk ? "]" : " ", A(LAP_UI_FRAME));
        return;
    }
}

static void draw_header(void)
{
    const int W = lap_cols();
    lap_put_str(0, 0, " /\\  ", A(LAP_CYAN | LAP_BRIGHT));
    lap_put_str(0, 1, "/  \\/", A(LAP_CYAN));
    lap_put_str(6, 0, "SPECTRE", A(LAP_MAGENTA | LAP_BRIGHT));
    char hz[24];
    fmt_hz(hz, sizeof(hz), s.center);
    lap_put_str(6, 1, hz, LAP_UI_TEXT);
    lap_put_str(6 + (int)strlen(hz) + 1, 1, "MHz", LAP_UI_DIM);
    draw_tabs();
    /* The annunciators: the board's chips, lit by what is true now. */
    const bool live = s.h > 0 && s.st.state == LAP_RX_RUNNING && s.seq;
    static char gain[12], span_text[12];     /* app memory, not the stack: the board reads them */
    if (s.gain == LAP_GAIN_AUTO) snprintf(gain, sizeof(gain), "AGC");
    else snprintf(gain, sizeof(gain), "G%d", s.gain / 10);
    snprintf(span_text, sizeof(span_text), "%lu.%luM", (unsigned long)(span() / 1000000u), (unsigned long)(span() / 100000u % 10u));
    static lap_chip_t left[5], right[2];
    const lap_chip_t l[] = {
        { live ? "LIVE" : s.h > 0 ? "OPEN" : "IDLE", live, live ? LAP_UI_LIVE : LAP_UI_WARN },
        { gain, s.h > 0, LAP_CYAN },
        { "HOLD", s.hold, LAP_UI_VALUE },
        { s.mk == MK_DELTA ? "DELTA" : "MKR", s.mk != MK_OFF, LAP_WHITE | LAP_BRIGHT },
        { "LOG", s.log_on, LAP_UI_LIVE },
    };
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    const lap_chip_t rr[] = { { span_text, s.h > 0, LAP_MAGENTA }, { r ? r->name : "NO RADIO", r != NULL, LAP_MAGENTA } };
    memcpy(left, l, sizeof(left));
    memcpy(right, rr, sizeof(right));
    lap_ui_rail(0, 2, W, left, 5, right, 2);
}

static void draw_span_strip(int x, int y, int w)
{
    const uint32_t sp = span();
    if (w < 12 || !sp) return;
    const uint64_t lo = s.center - sp / 2u;
    char t[24];
    lap_hline(x, y, w, '-', A(LAP_BLUE));
    for (int q = 0; q <= 4; q++) lap_put_cell(x + (w - 1) * q / 4, y, '+', A(LAP_BLUE | LAP_BRIGHT));
    lap_put_cell(x + w / 2, y, '^', A(LAP_YELLOW | LAP_BRIGHT));
    for (int pass = 0; pass < 2; pass++)
        for (int k = s.norder - 1; k >= 0; k--) {
            if ((k == s.sel_row) != (pass == 1)) continue;
            const sp_peak_t *p = &trk.p[s.order[k]];
            if (!sp_in_span(s.center, sp, p->hz)) continue;
            const int c = (int)((p->hz - lo) * (uint64_t)w / sp);
            const char ch = k < 9 ? (char)('1' + k) : (char)('a' + k - 9);
            lap_put_cell(x + c, y, ch, k == s.sel_row ? A(LAP_WHITE | LAP_BRIGHT) : A(p->up ? LAP_MAGENTA | LAP_BRIGHT : LAP_MAGENTA));
        }
    snprintf(t, sizeof(t), "-%luk", (unsigned long)(sp / 2000u));
    lap_put_str(x, y + 1, t, A(LAP_CYAN));
    sp_fmt_mhz3(t, sizeof(t), s.center);
    lap_put_str(x + (w - (int)strlen(t)) / 2, y + 1, t, LAP_UI_TEXT);
    snprintf(t, sizeof(t), "+%luk", (unsigned long)(sp / 2000u));
    lap_put_str(x + w - (int)strlen(t), y + 1, t, A(LAP_CYAN));
}

static void draw_table(int x, int y, int w, int h)
{
    char title[24], t[24];
    snprintf(title, sizeof(title), "PEAKS %d", s.norder);
    lap_box(x, y, w, h, title, A(LAP_UI_FRAME));
    s.tx = x; s.tw = w; s.tby = y + 2; s.trows = h > 3 ? h - 3 : 0;
    const int ix = x + 1, iw = w - 2;
    if (h < 4 || iw < 31) return;
    const bool f_first = iw >= 50, f_up = iw >= 44, f_last = iw >= 37;
    const int c_first = 32, c_last = f_first ? 38 : 32, c_up = c_last + 6, c_meter = c_up + 7;
    const bool f_meter = f_up && iw - c_meter >= 10;
    const int hy = y + 1;
    rput(ix + 1, hy, 2, "#", LAP_UI_DIM);
    rput(ix + 4, hy, 12, "FREQ MHz", LAP_UI_DIM);
    rput(ix + 16, hy, 5, "NOW", LAP_UI_DIM);
    rput(ix + 21, hy, 5, "HOLD", LAP_UI_DIM);
    rput(ix + 26, hy, 5, "OVER", LAP_UI_DIM);
    if (f_first) rput(ix + c_first, hy, 5, "FIRST", LAP_UI_DIM);
    if (f_last) rput(ix + c_last, hy, 5, "LAST", LAP_UI_DIM);
    if (f_up) rput(ix + c_up, hy, 6, "SWEEPS", LAP_UI_DIM);
    if (f_meter) put(ix + c_meter, hy, "OVER THE FLOOR", LAP_UI_DIM);
    if (!s.norder) {
        const int my = s.tby + (s.trows > 2 ? s.trows / 2 - 1 : 0);
        if (my >= y + h - 1) return;
        if (line_n()) {
            snprintf(t, sizeof(t), "+%d dB", s.pk_min_over);
            put(put(ix + 2, my, "nothing over the floor by", LAP_UI_DIM) + 1, my, t, A(LAP_UI_VALUE));
            if (my + 1 < y + h - 1) put(ix + 2, my + 1, "OPTIONS > PEAKS sets the level", LAP_UI_DIM);
        } else {
            put(put(ix + 2, my, "no spectrum yet:", LAP_UI_DIM) + 1, my, "p SPECTRUM, then r RADIO", A(LAP_UI_WARN));
        }
        return;
    }
    if (s.sel_row < s.top_row) s.top_row = s.sel_row;
    if (s.sel_row >= s.top_row + s.trows) s.top_row = s.sel_row - s.trows + 1;
    if (s.top_row > s.norder - s.trows) s.top_row = s.norder - s.trows;
    if (s.top_row < 0) s.top_row = 0;
    const uint32_t ms = lap_millis();
    for (int r = 0; r < s.trows; r++) {
        const int k = s.top_row + r;
        if (k >= s.norder) break;
        const sp_peak_t *p = &trk.p[s.order[k]];
        const int ry = s.tby + r;
        const bool sel = k == s.sel_row;
        const uint8_t live = A(p->up ? LAP_UI_LIVE : LAP_WHITE);
        if (sel) lap_put_cell(ix, ry, '>', A(LAP_WHITE | LAP_BRIGHT));
        snprintf(t, sizeof(t), "%d", k + 1);
        rput(ix + 1, ry, 2, t, A(LAP_MAGENTA | LAP_BRIGHT));
        fmt_hz(t, sizeof(t), p->hz);
        rput(ix + 4, ry, 12, t, sel ? LAP_UI_TEXT : LAP_UI_DIM);
        if (p->in_span) snprintf(t, sizeof(t), "%d", rnd(p->now_db));
        else snprintf(t, sizeof(t), "--");
        rput(ix + 16, ry, 5, t, live);
        snprintf(t, sizeof(t), "%d", rnd(p->hold_db));
        rput(ix + 21, ry, 5, t, A(LAP_YELLOW | LAP_BRIGHT));
        const int ov = rnd(p->over_db);
        snprintf(t, sizeof(t), "%s%d", ov >= 0 ? "+" : "", ov);
        rput(ix + 26, ry, 5, t, live);
        if (f_first) {
            sp_fmt_age(t, sizeof(t), ms - p->first_ms);
            rput(ix + c_first, ry, 5, t, LAP_UI_DIM);
        }
        if (f_last) {
            if (p->up) snprintf(t, sizeof(t), "now");
            else sp_fmt_age(t, sizeof(t), ms - p->last_ms);
            rput(ix + c_last, ry, 5, t, p->up ? A(LAP_UI_LIVE) : LAP_UI_DIM);
        }
        if (f_up) {
            snprintf(t, sizeof(t), "%lu", (unsigned long)p->sweeps_up);
            rput(ix + c_up, ry, 6, t, LAP_UI_TEXT);
        }
        if (f_meter) {
            float f = p->over_db / 50.0f;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            lap_ui_meter(ix + c_meter, ry, iw - c_meter, f, p->up ? LAP_GREEN | LAP_BRIGHT : LAP_WHITE);
        }
    }
    if (s.top_row > 0) lap_put_cell(x + w - 1, s.tby, '^', A(LAP_CYAN | LAP_BRIGHT));
    if (s.top_row + s.trows < s.norder) lap_put_cell(x + w - 1, s.tby + s.trows - 1, 'v', A(LAP_CYAN | LAP_BRIGHT));
}

static void draw_detail(int x, int y, int w, int h, bool strip)
{
    const sp_peak_t *p = sel_peak();
    char title[16], a[32], b[32];
    if (p) snprintf(title, sizeof(title), "SIGNAL %d", s.sel_row + 1);
    else snprintf(title, sizeof(title), "SIGNAL");
    lap_box(x, y, w, h, title, A(LAP_UI_FRAME));
    const int ix = x + 2, iw = w - 4, limit = strip ? y + h - 3 : y + h - 1;
    if (strip && h >= 6) draw_span_strip(x + 1, y + h - 3, w - 2);
    int yy = y + 1;
    if (yy >= limit) return;
    if (!p) {
        put(ix, yy, s.norder ? "UP/DOWN or a tap picks a row" : "nothing tracked yet", LAP_UI_DIM);
        return;
    }
    fmt_hz(a, sizeof(a), p->hz);
    int cx = put(ix, yy, a, LAP_UI_TEXT);
    cx = put(cx + 1, yy, "MHz", LAP_UI_DIM);
    if (p->in_span && cx + 26 <= ix + iw) {
        sp_fmt_dhz(b, sizeof(b), (int64_t)p->hz - (int64_t)s.center);
        cx = put(cx + 3, yy, b, A(LAP_CYAN));
        put(cx + 1, yy, "off centre", LAP_UI_DIM);
    }
    if (++yy >= limit) return;
    cx = put(ix, yy, "now", LAP_UI_DIM);
    if (p->in_span) {
        sp_fmt_db1(a, sizeof(a), p->now_db);
        cx = put(cx + 1, yy, a, A(p->up ? LAP_UI_LIVE : LAP_WHITE));
    } else cx = put(cx + 1, yy, "off span", A(LAP_UI_WARN));
    sp_fmt_db1(a, sizeof(a), p->hold_db);
    cx = put(cx + 2, yy, "hold", LAP_UI_DIM);
    cx = put(cx + 1, yy, a, A(LAP_YELLOW | LAP_BRIGHT));
    if (p->in_span) {
        sdb(a, sizeof(a), p->over_db);
        cx = put(cx + 2, yy, a, A(p->up ? LAP_UI_LIVE : LAP_WHITE));
        put(cx + 1, yy, "over the floor", LAP_UI_DIM);
    }
    if (++yy >= limit) return;
    float f = p->in_span ? p->over_db / 50.0f : 0.0f;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    lap_ui_meter(ix, yy, iw, f, p->up ? LAP_GREEN | LAP_BRIGHT : LAP_WHITE);
    if (++yy >= limit) return;
    const uint32_t ms = lap_millis();
    lap_time_t now;
    lap_time(&now);
    cx = put(ix, yy, "first", LAP_UI_DIM);
    if (now.synced) {
        sp_fmt_stamp(a, sizeof(a), now_secs() - (int64_t)((ms - p->first_ms) / 1000u));
        cx = put(cx + 1, yy, a + 11, LAP_UI_TEXT);
    }
    sp_fmt_age(b, sizeof(b), ms - p->first_ms);
    snprintf(a, sizeof(a), "%s ago", b);
    cx = put(cx + 1, yy, a, LAP_UI_DIM);
    cx = put(cx + 2, yy, "last", LAP_UI_DIM);
    if (p->up) put(cx + 1, yy, "now", A(LAP_UI_LIVE));
    else {
        sp_fmt_age(b, sizeof(b), ms - p->last_ms);
        snprintf(a, sizeof(a), "%s ago", b);
        put(cx + 1, yy, a, LAP_UI_TEXT);
    }
    if (++yy >= limit) return;
    cx = put(ix, yy, "up", LAP_UI_DIM);
    snprintf(a, sizeof(a), "%lu", (unsigned long)p->sweeps_up);
    cx = put(cx + 1, yy, a, LAP_UI_TEXT);
    snprintf(a, sizeof(a), "of %lu sweeps", (unsigned long)(trk.sweeps - p->first_sweep + 1u));
    cx = put(cx + 1, yy, a, LAP_UI_DIM);
    snprintf(a, sizeof(a), "%d%%", sp_track_up_pct(&trk, p));
    put(cx + 2, yy, a, A(LAP_UI_LIVE));
    if (++yy >= limit) return;
    const float lo = floor_now() - 5.0f, hi = lo + (float)s.range_db;
    snprintf(a, sizeof(a), "level each second, %d to %d dB", rnd(lo), rnd(hi));
    put(ix, yy, a, LAP_UI_DIM);
    if (++yy >= limit) return;
    const int nh = sp_track_history(p, hist_buf, iw * 2 < SP_HIST ? iw * 2 : SP_HIST);
    if (nh > 0) lap_ui_history(ix, yy, iw, limit - yy, hist_buf, nh, lo, hi, LAP_CYAN | LAP_BRIGHT);
}

static void draw_peaks_page(void)
{
    const int W = lap_cols(), top = s.sy, bottom = s.ky - 1, R = bottom - top;
    s.trows = 0;
    if (R < 6) return;
    if (W >= 96) {
        const int tw = W * 58 / 100;
        draw_table(0, top, tw, R);
        draw_detail(tw, top, W - tw, R, true);
        return;
    }
    int th = s.pk_show + 3;
    if (th > R - 10) th = R - 10;
    if (th < 6) th = R < 6 ? R : 6;
    draw_table(0, top, W, th);
    int y = top + th, left = R - th;
    if (left < 6) return;
    const int dh = left < 16 ? left : 16;
    draw_detail(0, y, W, dh, false);
    y += dh;
    left -= dh;
    if (left >= 2) draw_span_strip(s.sx, y, s.sw);
    if (left >= 5) {
        lap_wf_draw(s.sx, y + 2, s.sw, left - 2, LAP_WF_MINI);
        lap_vline(4, y + 2, left - 2, ':', A(LAP_BLUE));
    }
}

static void draw_empty(void)
{
    static const char *const ART[] = {
        "    \\ | /    ",
        "  -- (o) --  ",
        "    / | \\    ",
        "      |      ",
        "     /_\\     ",
    };
    const int x = (lap_cols() - 13) / 2, y = s.sy + 1;
    for (int i = 0; i < 5; i++) lap_put_str(x, y + i, ART[i], A(i == 1 ? LAP_YELLOW | LAP_BRIGHT : LAP_BLUE | LAP_BRIGHT));
    const char *m = "NO RADIO WITH A SPECTRUM";
    lap_put_str((lap_cols() - (int)strlen(m)) / 2, y + 6, m, LAP_UI_TEXT);
    const char *n = "Plug in an RTL-SDR or HackRF, or use the LR2021.";
    lap_put_str((lap_cols() - (int)strlen(n)) / 2 > 0 ? (lap_cols() - (int)strlen(n)) / 2 : 0, y + 8, n, A(LAP_CYAN));
}

static void draw_status(void)
{
    const int y = s.ky - 1;
    char t[96], hz[24];
    if (saying()) {
        lap_put_str(1, y, s.msg, s.msg_attr);
        return;
    }
    if (s.h <= 0 || s.st.state < 0) {
        snprintf(t, sizeof(t), " %s", s.why[0] ? s.why : "tap RADIO to choose a radio");
        lap_put_str(0, y, t, A(LAP_RED | LAP_BRIGHT));
        return;
    }
    if (s.st.state == LAP_RX_OPENING || !s.seq) {
        lap_put_str(1, y, "opening the radio...", A(LAP_CYAN));
        return;
    }
    if (s.command) { lap_put_str(0,y,"control queued...",A(LAP_YELLOW)); return; }
    if (s.why[0]) { lap_put_str(0,y,s.why,A(LAP_RED)); return; }
    if (s.page == PAGE_PEAKS) {
        int x = put(1, y, "floor", LAP_UI_DIM);
        snprintf(t, sizeof(t), "%d dB", rnd(floor_now()));
        x = put(x + 1, y, t, A(LAP_UI_LIVE));
        if (s.log_on) {
            x = put(x + 2, y, "LOG", A(LAP_UI_LIVE));
            x = put(x + 1, y, base(io.path[OP_LOG]), LAP_UI_TEXT);
            snprintf(t, sizeof(t), "%lu rows", (unsigned long)(s.log_rows + (uint32_t)io.log_rows_pending));
            x = put(x + 1, y, t, LAP_UI_DIM);
            if (s.log_drops) {
                snprintf(t, sizeof(t), "%lu dropped", (unsigned long)s.log_drops);
                put(x + 1, y, t, A(LAP_UI_WARN));
            }
        } else {
            snprintf(t, sizeof(t), "%lu", (unsigned long)trk.sweeps);
            x = put(x + 2, y, t, A(LAP_UI_LIVE));
            x = put(x + 1, y, "sweeps", LAP_UI_DIM);
            snprintf(t, sizeof(t), "+%d dB, %d kHz", s.pk_min_over, s.pk_merge_khz);
            x = put(x + 2, y, "over/merge", LAP_UI_DIM);
            put(x + 1, y, t, A(LAP_UI_VALUE));
        }
        return;
    }
    fmt_hz(hz, sizeof(hz), s.peak_hz);
    snprintf(t, sizeof(t), " PEAK %s %4d dB ", hz, (int)s.peak_db);
    lap_put_str(0, y, t, A(LAP_YELLOW | LAP_BRIGHT));
    /* How far the peak stands over the floor, on the board's ASCII meter. */
    const int x = (int)strlen(t);
    if (lap_cols() - x >= 8) lap_ui_meter(x, y, lap_cols() - x - 1, (s.peak_db - s.floor_db) / 60.0f, LAP_GREEN | LAP_BRIGHT);
}

static void draw_keys(void)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    if (s.page == PAGE_PEAKS) {
        const sp_peak_t *p = sel_peak();
        if (p) sp_fmt_mhz3(s.key_text[0], sizeof(s.key_text[0]), p->hz);
        else snprintf(s.key_text[0], sizeof(s.key_text[0]), "none");
        snprintf(s.key_text[1], sizeof(s.key_text[1]), "%d", trk.n);
        snprintf(s.key_text[2], sizeof(s.key_text[2]), "%s", io.save_mask ? "busy" : "csv");
        if (s.log_on) snprintf(s.key_text[3], sizeof(s.key_text[3]), "%ds", s.log_every);
        else snprintf(s.key_text[3], sizeof(s.key_text[3]), "off");
        s.keys[0] = (lap_btn_t){ "SPECTRUM", NULL, 'p', false, false, false };
        s.keys[1] = (lap_btn_t){ "CENTRE", s.key_text[0], 'c', false, !p || s.h <= 0, false };
        s.keys[2] = (lap_btn_t){ "MARK", NULL, 'm', false, !p, false };
        s.keys[3] = (lap_btn_t){ "CLEAR", s.key_text[1], 'x', false, false, false };
        s.keys[4] = (lap_btn_t){ "SAVE", s.key_text[2], 's', false, false, false };
        s.keys[5] = (lap_btn_t){ "LOG", s.key_text[3], 'l', s.log_on, false, false };
        s.keys[6] = (lap_btn_t)LAP_BTN_OPTIONS;
        s.nkeys = KEYS_PEAKS;
    } else {
        snprintf(s.key_text[0], sizeof(s.key_text[0]), "%s", r ? r->name : "none");
        snprintf(s.key_text[1], sizeof(s.key_text[1]), "%s", s.mk ? "marker" : "tune");
        snprintf(s.key_text[2], sizeof(s.key_text[2]), "%lu.%03lu", (unsigned long)(s.center / 1000000u),
                 (unsigned long)(s.center / 1000u % 1000u));
        snprintf(s.key_text[3], sizeof(s.key_text[3]), "%s", s.hold ? "on" : "off");
        snprintf(s.key_text[4], sizeof(s.key_text[4]), "%s", s.mk == MK_DELTA ? "delta" : s.mk ? "on" : "off");
        snprintf(s.key_text[5], sizeof(s.key_text[5]), "%s", s.mk ? "next" : "max");
        snprintf(s.key_text[6], sizeof(s.key_text[6]), "%d", s.norder);
        snprintf(s.key_text[7], sizeof(s.key_text[7]), "%s", io.save_mask ? "busy" : "csv");
        s.keys[0] = (lap_btn_t){ "RADIO", s.key_text[0], 'r', false, false, false };
        s.keys[1] = (lap_btn_t){ "<<", s.key_text[1], ',', false, s.h <= 0, false };
        s.keys[2] = (lap_btn_t){ ">>", s.key_text[1], '.', false, s.h <= 0, false };
        s.keys[3] = (lap_btn_t){ "TUNE", s.key_text[2], 't', false, false, false };
        s.keys[4] = (lap_btn_t){ "HOLD", s.key_text[3], 'h', s.hold, false, false };
        s.keys[5] = (lap_btn_t){ "MARK", s.key_text[4], 'm', s.mk != MK_OFF, false, false };
        s.keys[6] = (lap_btn_t){ "PEAK", s.key_text[5], 'k', false, !line_n(), false };
        s.keys[7] = (lap_btn_t){ "PEAKS", s.key_text[6], 'p', false, false, false };
        s.keys[8] = (lap_btn_t){ "SAVE", s.key_text[7], 's', false, false, false };
        s.keys[9] = (lap_btn_t)LAP_BTN_OPTIONS;
        s.nkeys = KEYS_SPECTRUM;
    }
    lap_ui_keys(0, s.ky, lap_cols(), s.kh, s.keys, s.nkeys, -1);
}

static void draw(void)
{
    lap_clear(LAP_UI_DIM);
    layout();
    if (!s.line || !s.peak) return;
    if (!(lap_frame() % 25)) read_cutout();
    if (!s.nradios || !(lap_frame() % 25)) {
        const int n = lap_radio_list(s.radios, LAP_RADIOS_MAX);
        if (n >= 0) s.nradios = n;
        if (s.nradios && s.radio < 0) {
            for (int i = 0; i < s.nradios && s.radio < 0; i++)
                if (s.want_radio[0] && usable(&s.radios[i]) && !strcmp(s.radios[i].name, s.want_radio)) s.radio = i;
            for (int i = 0; i < s.nradios && s.radio < 0; i++) if (usable(&s.radios[i])) s.radio = i;
            if (s.radio >= 0) open_rx();
        }
    }
    if (s.h > 0) {
        lap_rx_status(s.h, &s.st);
        if (s.st.state < 0) snprintf(s.why, sizeof(s.why), "the radio stopped (%d): tap RADIO", s.st.state);
        s.bins = s.sw * 2 > BINS_MAX ? BINS_MAX : s.sw * 2;
        if (s.st.state == LAP_RX_RUNNING) {
            if (!s.fft_ready) {
                lap_radio_info2(s.radio,&s.info,sizeof(s.info));
                s.fft_ready=lap_rx_spectrum_config(s.h,&s.fft_cfg)==0;
                int64_t ppm=0;
                if ((s.info.controls&(1u<<LAP_RX_CTL_PPM)) && !lap_rx_control_get(s.h,LAP_RX_CTL_PPM,&ppm)) s.ppm=(int)ppm;
            }
            if (s.command) {
                lap_rx_command_t result;
                if (!lap_rx_command_poll(s.command,&result,sizeof(result))) {
                    if (!result.result) {
                        if (result.control==LAP_RX_CTL_TUNE) s.center=(uint64_t)result.applied;
                        if (result.control==LAP_RX_CTL_GAIN) s.gain=(int)result.applied;
                        if (result.control==LAP_RX_CTL_PPM) s.ppm=(int)result.applied;
                        clear_peaks(); s.why[0]=0;
                    } else snprintf(s.why,sizeof(s.why),"control failed (%d)",result.result);
                    s.command=0;
                }
            }
            int n=lap_rx_spectrum_read(s.h,s.fft_line,FFT_MAX,&s.fft_meta,sizeof(s.fft_meta));
            if (n>0 && s.fft_meta.sequence!=s.seq) {
                s.seq=s.fft_meta.sequence; s.center=s.fft_meta.center_hz;
                if (n != s.fft_n) {
                    s.fft_n = n;
                    for (int k = 0; k < FFT_MAX; k++) s.fft_hold[k] = SP_NO_DB;
                }
                for (int k = 0; k < n; k++)
                    if (s.fft_line[k] > s.fft_hold[k]) s.fft_hold[k] = s.fft_line[k];
                for (int i=0;i<s.bins;i++) {
                    float peak=-200;
                    for (int k=i*n/s.bins;k<(i+1)*n/s.bins;k++) if (s.fft_line[k]>peak) peak=s.fft_line[k];
                    s.line[i]=peak;
                }
                take_line();
            }
        }
    }
    io_step();
    log_tick();
    cfg_step();
    rank_now();
    draw_header();
    if (s.page == PAGE_PEAKS) draw_peaks_page();
    else if (!s.nradios) draw_empty();
    else {
        draw_trace();
        draw_markers();
        lap_wf_draw(s.sx, s.wy, s.sw, s.wh, LAP_WF_MINI);
        lap_vline(4, s.wy, s.wh, ':', A(LAP_BLUE));
        draw_readout();
    }
    draw_status();
    draw_keys();
}

static bool key(lap_key_t k, char ch)
{
    const bool c = k == LAP_KEY_CHAR;
    if (s.page == PAGE_PEAKS) {
        if (k == LAP_KEY_UP) { sel_move(-1); return true; }
        if (k == LAP_KEY_DOWN) { sel_move(1); return true; }
        if (k == LAP_KEY_ENTER || (c && ch == 'c')) { peak_centre(); return true; }
        if (k == LAP_KEY_BACK) { s.page = PAGE_SPECTRUM; return true; }
        if (c && ch == 'm') { peak_mark(); return true; }
    } else {
        if (k == LAP_KEY_ENTER || (c && ch == 'c')) { mk_centre(); return true; }
        if (k == LAP_KEY_LEFT || (c && ch == ',')) { if (s.mk) mk_move(-1); else tune(-step_hz()); return true; }
        if (k == LAP_KEY_RIGHT || (c && ch == '.')) { if (s.mk) mk_move(1); else tune(step_hz()); return true; }
        if (k == LAP_KEY_UP) { set_gain(s.gain == LAP_GAIN_AUTO ? 0 : s.gain + 30); return true; }
        if (k == LAP_KEY_DOWN) { set_gain(s.gain == LAP_GAIN_AUTO ? 0 : s.gain - 30); return true; }
        if (c && ch == 'm') { mk_cycle(); return true; }
        if (c && ch == 'k') { mk_to_peak(s.mk != MK_OFF); return true; }
    }
    if (!c) return false;
    switch (ch) {
    case 'r': choose_radio(); return true;
    case 't': type_frequency(); return true;
    case 'h': opt_set(OPT_HOLD, !s.hold); return true;
    case 'o': open_options(); return true;
    case 'p': s.page = s.page == PAGE_PEAKS ? PAGE_SPECTRUM : PAGE_PEAKS; return true;
    case 's': save_now(true, true); return true;
    case 'l': log_toggle(); return true;
    case 'x': clear_all(); return true;
    default: return false;
    }
}

static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return key(LAP_KEY_CHAR, s.keys[k].key);
    if (row >= s.ky) return true;                   /* a dim key: nothing to do now */
    if (s.page == PAGE_PEAKS) {
        if (col >= s.tx && col < s.tx + s.tw && row >= s.tby && row < s.tby + s.trows) {
            const int r = s.top_row + row - s.tby;
            if (r < s.norder) {
                s.sel_row = r;
                s.sel_id = trk.p[s.order[r]].id;
            }
            return true;
        }
        return false;
    }
    if (s.mk && s.h > 0 && line_n() && col >= s.sx && col < s.sx + s.sw && row >= s.sy && row < s.sy + s.sh) {
        const uint32_t sp = span();
        const int n = line_n();
        const uint64_t hz = s.center - sp / 2u + (uint64_t)sp * (uint64_t)(2 * (col - s.sx) + 1) / (uint64_t)(2 * s.sw);
        s.mk_hz = sp_bin_hz(s.center, sp, n, sp_hz_bin(s.center, sp, n, hz));
        return true;
    }
    /* On the trace or the waterfall: centre what was tapped. */
    if (col >= s.sx && col < s.sx + s.sw && row >= s.sy && row < s.wy + s.wh && row != s.ry && s.h > 0) {
        tune(((int64_t)(col - s.sx) * 2 + 1) * (int64_t)span() / (2 * s.sw) - (int64_t)span() / 2);
        return true;
    }
    return false;
}

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    memset(&io, 0, sizeof(io));
    sp_track_reset(&trk);
    io.job = -1;
    s.cfg_job = -1;
    s.fft_cfg=(lap_spectrum_config_t){sizeof(lap_spectrum_config_t),1,512,LAP_SPEC_HANN,3,10};
    lap_caps_t caps;
    memset(&caps, 0, sizeof(caps));
    s.sd_hw = !lap_caps(&caps,sizeof(caps)) && (caps.hardware & LAP_HW_SD);
    s.radio = -1;
    s.gain = LAP_GAIN_AUTO;
    s.center = 433920000u;
    s.hold = true;
    s.range_db = 70;
    s.mk_move = MOVE_CELL;
    s.pk_show = 10;
    s.pk_min_over = 10;
    s.pk_merge_khz = 10;
    s.pk_sort = SP_SORT_HOLD;
    s.log_every = 30;
    if (lap_save_read("settings", &saved, sizeof(saved), &saved_schema) == (int)sizeof(saved) && saved_schema == SAVE_SCHEMA)
        apply_saved(&saved);
    else fill_saved(&saved);
    s.line = calloc(BINS_MAX, sizeof(float));
    s.peak = calloc(BINS_MAX, sizeof(float));
    clear_peaks();
}

static void leave(void)
{
    if (io.len[OP_LOG] && io.job < 0 && io.dir >= 2)
        lap_sd_write(io.path[OP_LOG], io.log_started ? LAP_SD_APPEND : 0, log_buf, (uint32_t)io.len[OP_LOG]);
    if (s.cfg_job < 0 || lap_sd_poll(s.cfg_job) != LAP_SD_PENDING) {
        fill_saved(&cur);
        if (memcmp(&cur, &saved, sizeof(cur))) lap_save_write("settings", &cur, sizeof(cur), SAVE_SCHEMA);
    }
    close_rx();                      /* the board would do it anyway */
    free(s.line); free(s.peak); free(io.trace);
    memset(&s, 0, sizeof(s));
    memset(&io, 0, sizeof(io));
}

LAP_APP(.id = "spectre", .name = "SPECTRE", .sub = "spectrum on any radio", .version = "2.1",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_MAGENTA, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "  /\\      ", " /  \\  /\\ ", "/    \\/  \\", "----------", " SPECTRE  ", "          " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
