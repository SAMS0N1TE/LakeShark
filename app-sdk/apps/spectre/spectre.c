/* SPECTRE: what a piece of spectrum does while nobody looks at it.
 *
 * CLOUD draws every level heard at every frequency, coloured by how often it
 * was there (lap_cloud): a carrier is a white line, the noise a green band, and
 * a signal that came once stays as a magenta ghost. Under it, how much of the
 * time each frequency was used, 0.1 to 100 %. SITTING is everything since the
 * start on one page however long it gets (lap_film). SIGNALS counts each one:
 * how many times it came, how long it stayed, how wide it is.
 *
 * SDK 2.4 typed radio controls and configurable spectrum: the board does the
 * FFT, the app never handles I/Q. Only time spent listening to a frequency
 * counts for it: tuning on starts what is new at nothing and keeps the rest.
 *
 * Taps: a page's name; a place on a picture, which picks the strongest thing
 * under the finger; a signal in the list.
 * Keys: p next page, , . step (or LEFT/RIGHT), t tune, m marker, c centre it,
 * k peak, v order of the list, x start over, s save, l log, r radio, o options,
 * UP/DOWN gain. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_tabs.h"
#include "lap_cloud.h"
#include "lap_film.h"
#include "lap_look.h"
#include "lap_plot.h"
#include "lap_rxwhy.h"
#include "sp_core.h"
#include <math.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define FFT_MAX 2048
#define SAVE_SCHEMA 3u
#define LEVELS 120                   /* the cloud: 1 dB each, from under the floor up */
#define FILM_BINS 256
#define FILM_SLOTS 240
#define KEYS_MOST 10
#define PEAKS_CAP 8192
#define LOG_CAP 12288
#define WF_BINS 512          /* a whole number of the FFT's in each; boards before API 2.25 take 256 */
#define WF_EVERY_MS 95u              /* ten lines a second, however many looks there are */

enum { PAGE_LIVE, PAGE_CLOUD, PAGE_SITTING, PAGE_SIGNALS, PAGES };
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
    bool hold;                       /* LIVE keeps the highest of every frequency */
    bool now_line;                   /* CLOUD draws the line of now over what was */
    int step;                        /* STEP choice */
    int range_db;                    /* the picture's height in dB, 0: by itself */
    int span_i, memory, looks;       /* SPAN, REMEMBER, looks a second */
    uint32_t seq;
    lap_radio_info2_t info;
    lap_spectrum_config_t fft_cfg;
    lap_spectrum_meta_t fft_meta;
    float fft_line[FFT_MAX];
    bool fft_ready;
    int command, ppm;

    char why[64];
    lap_rx_config_t cfg;
    uint32_t let_go_ms;         /* when our own last session was closed */
    bool settling;              /* it still holds the radio */
    lap_rx_status_t st;
    lap_cloud_t cloud;
    lap_film_t film;
    void *mem;
    int mem_bins;
    uint32_t mem_span;
    bool no_mem;
    int64_t grid;                    /* the span's first bin, counted from 0 Hz */
    float top_db;
    float often[FFT_MAX];            /* share of the time over the floor by the set dB */
    int64_t since;                   /* clock at the start of what is kept, 0 unset */
    bool spot_on;
    lap_film_spot_t spot;
    uint32_t spot_ms;
    char key_text[KEYS_MOST][16];
    lap_btn_t keys[KEYS_MOST];
    bool wide, small, pick_radio;
    int cols;
    int nkeys;
    /* the last layout, for taps */
    int tab_y, tab_h, ky, kh;
    int px, py, pw, ph, py2;         /* the picture, and the last row that belongs to it */
    int lx, ly, lw, lh, lrow;        /* the list: rows a signal */
    int read_y;                      /* LIVE: the row between the trace and the waterfall */
    lap_wf_line_t wf;
    float wf_db[WF_BINS];            /* the highest since the last line went to the waterfall */
    int wf_n;
    float wf_floor;                  /* the noise of the lines that go there */
    uint32_t wf_ms;

    float fft_hold[FFT_MAX];
    int fft_n;
    int page, mk, mk_move;
    uint64_t mk_hz, ref_hz;
    int pk_show, pk_min_over, pk_merge_khz, pk_sort;
    uint32_t sel_id;
    int sel_row, top_row, norder;
    bool sel_mine;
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
    uint8_t span_i, memory, looks, page;                 /* since schema 2 */
    uint8_t now_line;                                    /* since schema 3; hold was the line of now in 2 */
} saved_t;
#define SAVED_V1 (offsetof(saved_t, radio) + 16)
#define SAVED_V2 offsetof(saved_t, now_line)

static saved_t saved, cur;
static uint32_t saved_schema;
static sp_track_t trk;
static char peaks_buf[PEAKS_CAP], log_buf[LOG_CAP], row_buf[SP_CSV_ROW];
static float lane_buf[256];
static lap_plot_t plot;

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
    if (s.h > 0) { lap_rx_close(s.h); s.let_go_ms = lap_millis() | 1u; }
    s.h = 0; s.settling = false;
    s.seq = 0; s.fft_ready = false; s.command = 0;
}
static bool usable(const lap_radio_info_t *r) { return r->present && !r->busy && (r->features & LAP_RXF_SPECTRUM); }
static void clear_peaks(void)
{
    for (int i = 0; i < FFT_MAX; i++) s.fft_hold[i] = SP_NO_DB;
}
/* Everything seen so far, gone: at another gain or span the levels mean something else. */
static void start_over(void)
{
    sp_track_reset(&trk);
    clear_peaks();
    s.mem_bins = 0;
    s.top_db = SP_NO_DB;
    s.since = 0;
    s.spot_on = false;
    s.sel_id = 0;
    s.sel_mine = false;
    s.sel_row = s.top_row = s.norder = 0;
}

static const uint32_t SPANS[] = { 1024000u, 256000u, 2400000u, 8000000u, 20000000u };
static const char *const SPAN_NAMES[] = { "1 MHz", "256 kHz", "2.4 MHz", "8 MHz", "20 MHz" };
static uint32_t want_span(const lap_radio_info_t *r)
{
    uint32_t want = SPANS[s.span_i];
    lap_radio_info2_t in;
    bool ok = want >= r->min_rate && want <= r->max_rate;
    if (ok && !lap_radio_info2(s.radio, &in, sizeof(in)) && in.rate_count) {
        ok = false;
        for (int i = 0; i < in.rate_count; i++) ok |= want >= in.rates[i].min_hz && want <= in.rates[i].max_hz;
    }
    if (ok) return want;
    want = SPANS[0];
    return want > r->max_rate ? r->max_rate : want < r->min_rate ? r->min_rate : want;
}

static void open_rx(void)
{
    close_rx();
    if (s.radio < 0 || s.radio >= s.nradios) return;
    const lap_radio_info_t *r = &s.radios[s.radio];
    if (!usable(r)) {
        if (r->busy) lap_rx_why(s.why, sizeof(s.why), LAP_RX_EBUSY, s.radio);
        else snprintf(s.why, sizeof(s.why), "%s: %s", r->name, r->why[0] ? r->why : "no spectrum");
        return;
    }
    if (s.center < r->min_hz || s.center > r->max_hz)
        s.center = 433920000u >= r->min_hz && 433920000u <= r->max_hz ? 433920000u : (r->min_hz + r->max_hz) / 2;
    s.cfg = (lap_rx_config_t){ s.center, want_span(r), s.gain, LAP_RX_SPECTRUM_ONLY };
    s.h = lap_rx_open(s.radio, &s.cfg);
    /* the board answers busy until our own last session has let go: nobody else */
    s.settling = s.h == LAP_RX_EBUSY && s.let_go_ms && (int32_t)(lap_millis() - s.let_go_ms) < 4000;
    if (s.h < 0 && !s.settling) lap_rx_why(s.why, sizeof(s.why), s.h, s.radio);
    else s.why[0] = 0;
    start_over();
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
        else lap_rx_why(s.why,sizeof(s.why),ticket,s.radio);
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
    int row = s.sel_mine ? -1 : 0;                        /* the list starts at its first until the owner picks */
    for (int k = 0; k < s.norder && s.sel_mine; k++)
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
    s.sel_mine = true;
    s.sel_row = clampi(s.sel_row + d, 0, s.norder - 1);
    s.sel_id = trk.p[s.order[s.sel_row]].id;
}

static void mk_to_peak(bool next)
{
    const int n = line_n();
    if (!n) {
        say(A(LAP_UI_WARN), 5000, "no spectrum yet");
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
    const int d = s.mk_move == MOVE_BIN || s.pw <= 0 ? 1 : (n + s.pw / 2) / s.pw;
    const int b = clampi(sp_hz_bin(s.center, sp, n, s.mk_hz) + dir * (d < 1 ? 1 : d), 0, n - 1);
    s.mk_hz = sp_bin_hz(s.center, sp, n, b);
}
static void mk_centre(void)
{
    if (!s.mk) { say(A(LAP_UI_WARN), 5000, "no marker to centre"); return; }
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
    s.page = PAGE_LIVE;
}
static void clear_all(void)
{
    start_over();
    say(LAP_UI_TEXT, 3000, "started over");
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
    if (!s.sd_hw) { say(A(LAP_UI_WARN), 10000, "NO SD CARD to save on"); return; }
    if (io.save_mask) { say(A(LAP_UI_WARN), 4000, "still saving the last one"); return; }
    const int n = line_n();
    if (!n) { say(A(LAP_UI_WARN), 8000, "nothing to save yet"); return; }
    const int64_t now = now_secs();
    const uint32_t ms = lap_millis();
    if (trace) {
        const size_t cap = 1024 + (size_t)n * 56;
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
                                    s.fft_hold[k], s.mem_bins == n ? lap_cloud_usual(&s.cloud, k) : NAN, s.mem_bins == n ? s.often[k] : -1);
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
    if (!s.sd_hw) { say(A(LAP_UI_WARN), 10000, "NO SD CARD to log on"); return; }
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
            say(A(LAP_UI_ALARM), 12000, "LOG STOPPED: %s (%d)", sd_why(r), r);
        } else {
            io.want[OP_TRACE] = io.want[OP_PEAKS] = false;
            free(io.trace);
            io.trace = NULL;
            io.save_mask = io.done_mask = 0;
            say(A(LAP_UI_ALARM), 12000, "SAVE FAILED: %s (%d)", sd_why(r), r);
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
    c->span_i = (uint8_t)s.span_i;
    c->memory = (uint8_t)s.memory;
    c->looks = (uint8_t)s.looks;
    c->now_line = s.now_line;
    snprintf(c->radio, sizeof(c->radio), "%s", s.radio >= 0 && s.radio < s.nradios ? s.radios[s.radio].name : s.want_radio);
}
static void apply_saved(const saved_t *c)
{
    if (c->center) s.center = c->center;
    s.gain = c->gain;
    s.fft_cfg.fft_size = c->fft_size == 256 || c->fft_size == 1024 ? c->fft_size : 512;
    s.fft_cfg.window = c->window < 3 ? c->window : LAP_SPEC_HANN;
    s.fft_cfg.averages = (uint16_t)clampi(c->averages, 1, 16);
    s.range_db = c->range_db ? clampi(c->range_db, 40, 100) : 0;
    s.hold = c->hold != 0;
    s.step = c->step & 3;
    s.mk_move = c->mk_move < 3 ? c->mk_move : MOVE_CELL;
    s.pk_show = clampi(c->pk_show, 3, 16);
    s.pk_min_over = clampi(c->pk_min_over, 3, 40);
    s.pk_merge_khz = clampi(c->pk_merge_khz, 1, 200);
    s.pk_sort = c->pk_sort < SP_SORT_COUNT ? c->pk_sort : SP_SORT_HOLD;
    s.log_every = clampi(c->log_every, 5, 600);
    s.span_i = c->span_i < 5 ? c->span_i : 0;
    s.memory = c->memory < 4 ? c->memory : 0;
    s.looks = c->looks == 10 || c->looks == 50 ? c->looks : 25;
    s.now_line = c->now_line != 0;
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
       OPT_MK, OPT_MK_MOVE, OPT_MK_PEAK, OPT_MK_NEXT, OPT_MK_CENTRE,
       OPT_PK_SHOW, OPT_PK_MIN, OPT_PK_MERGE, OPT_PK_SORT, OPT_PK_CLEAR,
       OPT_LOG, OPT_LOG_EVERY, OPT_SAVE_TRACE, OPT_SAVE_PEAKS, OPT_PICK, OPT_SPAN, OPT_MEMORY, OPT_LOOKS,
       OPT_LINE, OPT_CLEAR_HOLD };
static const char *const STEPS[] = { "1/4 SPAN", "100 kHz", "25 kHz", "12.5 kHz" };
static const char *const MEMORY_NAMES[] = { "ALL OF IT", "10 s", "1 MIN", "10 MIN" };
static const char *const LOOK_NAMES[] = { "10/s", "25/s", "50/s" };
static const char *const RANGE_NAMES[] = { "AUTO", "40 dB", "50 dB", "60 dB", "70 dB", "80 dB", "90 dB", "100 dB" };
static void set_memory(void)
{
    static const int SECS[] = { 0, 10, 60, 600 };
    lap_cloud_memory(&s.cloud, (float)(SECS[s.memory] * s.looks));
}
static double opt_get(int id)
{
    switch (id) {
    case OPT_AUTO: return s.gain == LAP_GAIN_AUTO;
    case OPT_GAIN: return s.gain == LAP_GAIN_AUTO ? 0 : s.gain / 10.0;
    case OPT_STEP: return s.step;
    case OPT_FREQ: return (double)(s.center / 1000u) / 1000.0;
    case OPT_HOLD: return s.hold;
    case OPT_LINE: return s.now_line;
    case OPT_FFT: return s.fft_cfg.fft_size==256 ? 0 : s.fft_cfg.fft_size==512 ? 1 : 2;
    case OPT_WINDOW: return s.fft_cfg.window;
    case OPT_AVG: return s.fft_cfg.averages;
    case OPT_PPM: return s.ppm;
    case OPT_RANGE: return s.range_db ? s.range_db / 10 - 3 : 0;
    case OPT_SPAN: return s.span_i;
    case OPT_MEMORY: return s.memory;
    case OPT_LOOKS: return s.looks == 10 ? 0 : s.looks == 50 ? 2 : 1;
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
    case OPT_CLEAR_HOLD: clear_peaks(); break;
    case OPT_LINE: s.now_line = v > 0.5; break;
    case OPT_FFT: s.fft_cfg.fft_size=256u<<(int)v; s.fft_ready=false; start_over(); break;
    case OPT_WINDOW: s.fft_cfg.window=(uint16_t)v; s.fft_ready=false; start_over(); break;
    case OPT_AVG: s.fft_cfg.averages=(uint16_t)v; s.fft_ready=false; start_over(); break;
    case OPT_LOOKS: s.looks = iv == 0 ? 10 : iv == 2 ? 50 : 25; s.fft_ready = false; set_memory(); break;
    case OPT_MEMORY: s.memory = clampi(iv, 0, 3); set_memory(); break;
    case OPT_SPAN:
        s.span_i = clampi(iv, 0, 4);
        if (s.h > 0 || s.settling) open_rx();
        if ((s.h > 0 || s.settling) && s.cfg.rate_hz != SPANS[s.span_i]) say(A(LAP_UI_WARN), 5000, "this radio has no span of %s", SPAN_NAMES[s.span_i]);
        break;
    case OPT_PPM:
        if (!s.command && s.h>0) { int ticket=lap_rx_control(s.h,LAP_RX_CTL_PPM,(int)v); if (ticket>0) s.command=ticket; }
        break;
    case OPT_RANGE: s.range_db = iv > 0 ? clampi(iv, 1, 7) * 10 + 30 : 0; break;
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
    case OPT_PICK: s.pick_radio = true; break;
    default: break;
    }
}
static const char *const FFT_NAMES[]={"256","512","1024"};
static const char *const MK_NAMES[] = { "OFF", "ON", "DELTA" };
static const char *const MOVE_NAMES[] = { "1 BIN", "1 CELL", "STEP" };
static const char *const SORT_NAMES[] = { "HIGHEST", "NOW", "FREQ", "MOST", "RAREST" };
static const lap_opt_t SPECTRUM_ROWS[] = {
    { .label = "REMEMBER", .kind = LAP_OPT_CYCLE, .id = OPT_MEMORY, .names = MEMORY_NAMES, .n = 4 },
    { .label = "SPAN", .kind = LAP_OPT_CYCLE, .id = OPT_SPAN, .names = SPAN_NAMES, .n = 5 },
    { .label = "LOOKS", .kind = LAP_OPT_CYCLE, .id = OPT_LOOKS, .names = LOOK_NAMES, .n = 3 },
    { .label = "FFT SIZE", .kind = LAP_OPT_CYCLE, .id = OPT_FFT, .names = FFT_NAMES, .n = 3 },
    { .label = "WINDOW", .kind = LAP_OPT_CYCLE, .id = OPT_WINDOW, .names = WINDOWS, .n = 3 },
    { .label = "AVERAGES", .kind = LAP_OPT_LEVEL, .id = OPT_AVG, .lo = 1, .hi = 16, .step = 1 },
    { .label = "HEIGHT", .kind = LAP_OPT_CYCLE, .id = OPT_RANGE, .names = RANGE_NAMES, .n = 8 },
    { .label = "PEAK HOLD", .kind = LAP_OPT_TOGGLE, .id = OPT_HOLD },
    { .label = "CLEAR HOLD", .kind = LAP_OPT_ACTION, .id = OPT_CLEAR_HOLD, .step = LAP_OPT_ERASES },
    { .label = "LIVE LINE", .kind = LAP_OPT_TOGGLE, .id = OPT_LINE },
};
static const lap_opt_list_t SPECTRUM_LIST = { "PICTURE", SPECTRUM_ROWS, 10, NULL, NULL };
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
    { .label = "OVER FLOOR", .kind = LAP_OPT_LEVEL, .id = OPT_PK_MIN, .lo = 3, .hi = 40, .step = 1, .unit = "dB" },
    { .label = "MERGE WITHIN", .kind = LAP_OPT_LEVEL, .id = OPT_PK_MERGE, .lo = 1, .hi = 200, .step = 5, .unit = "kHz" },
    { .label = "SORT BY", .kind = LAP_OPT_CYCLE, .id = OPT_PK_SORT, .names = SORT_NAMES, .n = 5 },
    { .label = "START OVER", .kind = LAP_OPT_ACTION, .id = OPT_PK_CLEAR, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t PEAK_LIST = { "SIGNALS", PEAK_ROWS, 5, NULL, NULL };
static const lap_opt_t LOG_ROWS[] = {
    { .label = "LOG PEAKS", .kind = LAP_OPT_TOGGLE, .id = OPT_LOG },
    { .label = "EVERY", .kind = LAP_OPT_LEVEL, .id = OPT_LOG_EVERY, .lo = 5, .hi = 600, .step = 5, .unit = "s" },
    { .label = "SAVE TRACE NOW", .kind = LAP_OPT_ACTION, .id = OPT_SAVE_TRACE },
    { .label = "SAVE PEAKS NOW", .kind = LAP_OPT_ACTION, .id = OPT_SAVE_PEAKS },
};
static const lap_opt_list_t LOG_LIST = { "LOG", LOG_ROWS, 4, NULL, NULL };
static lap_opt_t radio_rows[6];
static lap_opt_list_t radio_list;
static lap_opt_t rows[6];
static lap_opt_list_t options;
static void open_options(void)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    int n = 0;
    radio_rows[n++] = (lap_opt_t){ .label = "ANOTHER RADIO", .kind = LAP_OPT_ACTION, .id = OPT_PICK, .step = LAP_OPT_OPENS };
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
    rows[0] = (lap_opt_t){ .label = "PICTURE", .kind = LAP_OPT_MENU, .sub = &SPECTRUM_LIST };
    rows[1] = (lap_opt_t){ .label = "RADIO", .kind = LAP_OPT_MENU, .sub = &radio_list };
    rows[2] = (lap_opt_t){ .label = "MARKERS", .kind = LAP_OPT_MENU, .sub = &MARKER_LIST };
    rows[3] = (lap_opt_t){ .label = "SIGNALS", .kind = LAP_OPT_MENU, .sub = &PEAK_LIST };
    rows[4] = (lap_opt_t){ .label = "LOG", .kind = LAP_OPT_MENU, .sub = &LOG_LIST };
    rows[5] = (lap_opt_t){ .label = "DISPLAY", .kind = LAP_OPT_DISPLAY };
    options = (lap_opt_list_t){ "SPECTRE", rows, 6, opt_get, opt_set };
    lap_options_open(&options);
}

/* ---- a new line ------------------------------------------------------- */

/* The span's first bin on a ruler of whole bins, so tuning moves the pictures by whole bins and never drifts. */
static int64_t grid_of(uint64_t center, uint32_t sp, int n)
{
    return (int64_t)((((center - sp / 2u) / 1000u) * (uint64_t)n + sp / 2000u) / (sp / 1000u ? sp / 1000u : 1u));
}
static bool memory_for(int n, float floor_db)
{
    const uint32_t sp = span();
    const int64_t grid = grid_of(s.center, sp, n);
    if (s.mem_bins == n && s.mem_span == sp) {
        const int64_t d = grid - s.grid;
        if (d) {
            const int by = d > n ? n : d < -n ? -n : (int)d;
            const int64_t f = grid * FILM_BINS / n - s.grid * FILM_BINS / n;
            lap_cloud_shift(&s.cloud, by);
            lap_film_shift(&s.film, f > FILM_BINS ? FILM_BINS : f < -FILM_BINS ? -FILM_BINS : (int)f);
            s.grid = grid;
            s.spot_on = false;
            clear_peaks();
        }
        return true;
    }
    free(s.mem);
    s.mem_bins = 0;
    const size_t a = lap_cloud_bytes(n, LEVELS), b = lap_film_bytes(FILM_BINS, FILM_SLOTS);
    s.mem = malloc(a + b);
    s.no_mem = !s.mem;
    if (!s.mem) return false;
    const float bottom = floorf(floor_db - 14.0f);
    lap_cloud_init(&s.cloud, s.mem, n, LEVELS, bottom, 1.0f);
    lap_film_init(&s.film, (char *)s.mem + a, FILM_BINS, FILM_SLOTS, 200, bottom);
    set_memory();
    s.mem_bins = n;
    s.mem_span = sp;
    s.grid = grid;
    s.since = now_secs();
    s.top_db = SP_NO_DB;
    return true;
}

/* The highest of the bins that share column i of cols. */
static float col_max(const float *v, int n, int i, int cols)
{
    const int a = i * n / cols, b = (i + 1) * n / cols;
    float m = v[a];
    for (int k = a + 1; k < b; k++) if (v[k] > m) m = v[k];
    return m;
}

/* The board's own waterfall, with the colours and the speed chosen in DISPLAY. Between two of its lines the
   highest is kept, so a burst of one look is on it. The dark end follows the line itself, as in 2.2: the
   highest of several looks lies some dB over the floor of a single one, and the noise would be bright. */
static void feed_waterfall(int n, uint32_t ms)
{
    static int most = WF_BINS;
    const int bins = n < most ? n : most;
    const bool same = s.wf_n == bins && s.wf.center_hz == s.center && s.wf.span_hz == span();
    for (int i = 0; i < bins; i++) {
        const float v = col_max(s.fft_line, n, i, bins);
        if (!same || v > s.wf_db[i]) s.wf_db[i] = v;
    }
    if (!same) s.wf_ms = ms - WF_EVERY_MS;
    s.wf.center_hz = s.center;
    s.wf.span_hz = span();
    s.wf_n = bins;
    if (ms - s.wf_ms < WF_EVERY_MS) return;
    float mean = 0;
    for (int i = 0; i < bins; i++) mean += s.wf_db[i];
    mean /= (float)bins;
    s.wf_floor = same && s.wf_floor > SP_NO_DB ? s.wf_floor * 0.9f + mean * 0.1f : mean;
    s.wf = (lap_wf_line_t){ s.center, span(), s.wf_floor - 1.0f, s.wf_floor + (float)(s.range_db ? s.range_db : 70) * 0.6f, false };
    s.wf_ms = ms;
    if (!lap_wf_push(s.wf_db, bins, &s.wf) && bins > 256) {
        for (int i = 0; i < 256; i++) s.wf_db[i] = col_max(s.wf_db, bins, i, 256);
        if (lap_wf_push(s.wf_db, 256, &s.wf)) most = 256;      /* a board that takes no more */
    }
    for (int i = 0; i < bins; i++) s.wf_db[i] = SP_NO_DB;
}

static void take_line(void)
{
    const int n = s.fft_n;
    const sp_track_cfg_t c = track_cfg();
    const uint32_t ms = lap_millis();
    const bool kept = n >= FILM_BINS && memory_for(n, sp_floor(s.fft_line, n));
    for (int k = 0; k < n; k++)
        if (s.fft_line[k] > s.fft_hold[k]) s.fft_hold[k] = s.fft_line[k];
    const float top = s.fft_line[sp_max_bin(s.fft_line, n)];
    if (top > s.top_db) s.top_db = top;
    sp_track_feed(&trk, s.fft_line, n, s.center, span(), &c, ms);
    feed_waterfall(n, ms);
    if (!kept) return;
    lap_cloud_add(&s.cloud, s.fft_line);
    lap_film_add(&s.film, s.fft_line, n, ms);
    const float over = floor_now() + (float)s.pk_min_over;
    for (int k = 0; k < n; k++) s.often[k] = lap_cloud_share(&s.cloud, k, over);
}

/* ---- the screen ------------------------------------------------------- */

#define FRAME A(LAP_UI_FRAME)
#define MAG A(LAP_MAGENTA | LAP_BRIGHT)
#define YEL A(LAP_YELLOW | LAP_BRIGHT)
#define GRN A(LAP_GREEN | LAP_BRIGHT)
#define CYN A(LAP_CYAN | LAP_BRIGHT)

/* "=== TITLE ======= right ==" */
static void rule(int x, int y, int w, const char *title, const char *right, uint8_t rattr)
{
    lap_hline(x, y, w, '=', FRAME);
    char t[64];
    snprintf(t, sizeof(t), " %s ", title);
    lap_put_str(x + 2, y, t, LAP_UI_TEXT);
    if (!right || !right[0]) return;
    const int at = x + w - 2 - (int)strlen(right);
    if (at < x + 5 + (int)strlen(title)) return;
    snprintf(t, sizeof(t), " %s ", right);
    lap_put_str(at - 1, y, t, rattr);
}

static uint8_t share_ink(float f) { return f >= 0 && f < lap_cloud_from(1) ? LAP_CLOUD_RARE : lap_cloud_ink(f); }

static float lo_db(void) { return floor_now() - 8.0f; }
static float hi_db(void)
{
    if (s.range_db) return lo_db() + (float)s.range_db;
    float up = s.top_db - lo_db() + 6.0f;
    up = up < 40.0f ? 40.0f : up > (float)LEVELS - 8.0f ? (float)LEVELS - 8.0f : ceilf(up / 5.0f) * 5.0f;
    return lo_db() + up;
}
static uint32_t heard_ms(void) { return s.mem_bins ? (uint32_t)s.film.ms : 0; }

static int col_of(uint64_t hz)
{
    const uint32_t sp = span();
    if (!sp || s.pw <= 0) return -1;
    const uint64_t lo = s.center - sp / 2u;
    if (hz < lo) return -1;
    if (hz >= lo + sp) return s.pw;
    return (int)((hz - lo) * (uint64_t)s.pw / sp);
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

/* Sideways with the keyboard fitted the keys leave the glass. The call is new in 3.7.0 and would keep the app
   off 3.6.0, so it waits: take the slashes off this one line once 3.7.0 is out. */
//#define KEYS_LEAVE_THE_GLASS
static bool real_keys(void)
{
#ifdef KEYS_LEAVE_THE_GLASS
    return s.wide && lap_ui_real_keys();
#else
    return false;
#endif
}

static void put_key(const char *label, const char *value, char k, bool on, bool dim)
{
    if (s.nkeys < KEYS_MOST) s.keys[s.nkeys++] = (lap_btn_t){ label, value, k, on, dim, false };
}
static void pick_keys(void)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    const bool off = s.h <= 0;
    char *v = s.key_text[0], *w = s.key_text[1], *q = s.key_text[2];
    s.nkeys = 0;
    snprintf(q, 16, "%s", io.save_mask ? "BUSY" : "CSV");
    if (s.page == PAGE_SIGNALS) {
        const sp_peak_t *p = sel_peak();
        if (p) sp_fmt_mhz3(v, 16, p->hz); else snprintf(v, 16, "-");
        put_key("CENTRE", v, 'c', false, !p || off);
        if (!s.small) put_key("MARK", s.mk ? "ON" : "OFF", 'm', s.mk != MK_OFF, !p);
        put_key("ORDER", SORT_NAMES[s.pk_sort], 'v', false, false);
        if (!s.small) put_key("SAVE", q, 's', false, false);
        if (!s.small) {
            if (s.log_on) snprintf(w, 16, "%d s", s.log_every); else snprintf(w, 16, "OFF");
            put_key("LOG", w, 'l', s.log_on, false);
        }
    } else if (s.page == PAGE_LIVE) {
        if (off || !s.small) put_key("RADIO", r ? r->name : "none", 'r', false, false);
        if (!s.small && !real_keys()) {
            put_key("<<", s.mk ? "MARKER" : "TUNE", ',', false, off);
            put_key(">>", s.mk ? "MARKER" : "TUNE", '.', false, off);
        }
        sp_fmt_mhz3(v, 16, s.center);
        put_key("TUNE", v, 't', false, false);
        if (!s.small) put_key("HOLD", s.hold ? "ON" : "OFF", 'h', s.hold, false);
        snprintf(w, 16, "%s", s.mk == MK_DELTA ? "DELTA" : s.mk ? "ON" : "OFF");
        put_key("MARK", w, 'm', s.mk != MK_OFF, false);
        if (!off || !s.small) put_key("PEAK", s.mk ? "NEXT" : "HIGHEST", 'k', false, !line_n());
        if (!s.small) put_key("SAVE", q, 's', false, false);
        put_key("OPTIONS", NULL, 'o', false, false);
        return;
    } else {
        if (off) put_key("RADIO", r ? r->name : "none", 'r', false, false);
        else if (!s.small && !real_keys()) {
            put_key("<<", s.mk ? "MARKER" : "TUNE", ',', false, false);
            put_key(">>", s.mk ? "MARKER" : "TUNE", '.', false, false);
        }
        sp_fmt_mhz3(v, 16, s.mk ? s.mk_hz : s.center);
        if (s.mk) put_key("CENTRE", v, 'c', false, off);
        else put_key("TUNE", v, 't', false, false);
        snprintf(w, 16, "%s", s.mk == MK_DELTA ? "DELTA" : s.mk ? "ON" : "OFF");
        put_key("MARK", w, 'm', s.mk != MK_OFF, false);
    }
    sp_fmt_span(s.key_text[3], 16, heard_ms());
    if (!s.small || s.nkeys < 3) put_key(s.small ? "RESTART" : "START OVER", s.key_text[3], 'x', false, !s.mem_bins);
    put_key("OPTIONS", NULL, 'o', false, false);
}

static void layout(void)
{
    const int W = lap_cols(), H = lap_rows();
    s.cols = W;                          /* a tap comes outside of draw, where the size is not known */
    s.wide = W >= 90;
    s.small = W < 60 && H < 34;
    pick_keys();
    s.kh = s.small ? 4 : lap_ui_keys_rows(s.nkeys);
    s.ky = H - s.kh;
    s.tab_y = s.wide ? 2 : 3;
    s.tab_h = lap_ui_keys_rows(PAGES) ? 4 : 3;
    if (s.cut_w && s.cut_y < s.tab_y + s.tab_h && s.cut_y + s.cut_h > s.tab_y) s.tab_y = s.cut_y + s.cut_h;
}

static void draw_header(void)
{
    const int W = lap_cols();
    char t[96], a[24], b[24];
    int x = put(1, 0, "SPECTRE", MAG);
    fmt_hz(a, sizeof(a), s.center);
    x = put(x + 2, 0, a, LAP_UI_TEXT);
    x = put(x + 1, 0, "MHz", LAP_UI_DIM);
    const bool live = s.h > 0 && s.st.state == LAP_RX_RUNNING && s.seq;
    static char gain[12], wide[12];          /* app memory, not the stack: the board reads them */
    if (s.gain == LAP_GAIN_AUTO) snprintf(gain, sizeof(gain), "AGC");
    else snprintf(gain, sizeof(gain), "G%d", s.gain / 10);
    snprintf(wide, sizeof(wide), span() < 1000000u ? "%luk" : "%lu.%luM", (unsigned long)(span() < 1000000u ? span() / 1000u : span() / 1000000u),
             (unsigned long)(span() / 100000u % 10u));
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    static lap_chip_t left[5], right[2];
    left[0] = (lap_chip_t){ live ? "LIVE" : s.h > 0 ? "OPEN" : "IDLE", live, live ? LAP_UI_LIVE : LAP_UI_WARN };
    left[1] = (lap_chip_t){ gain, s.h > 0, LAP_CYAN };
    left[2] = (lap_chip_t){ "HOLD", s.hold, LAP_UI_VALUE };
    left[3] = (lap_chip_t){ s.mk == MK_DELTA ? "DELTA" : "MKR", s.mk != MK_OFF, LAP_WHITE | LAP_BRIGHT };
    left[4] = (lap_chip_t){ "LOG", s.log_on, LAP_UI_LIVE };
    right[0] = (lap_chip_t){ wide, s.h > 0, LAP_MAGENTA };
    right[1] = (lap_chip_t){ r ? r->name : "NO RADIO", r != NULL, LAP_MAGENTA };
    if (s.wide) lap_ui_rail(x + 3, 0, W - x - 3, left, 5, right, 2);
    else lap_ui_rail(0, 1, W, left, 5, right, 2);

    const int y = s.wide ? 1 : 2;
    if (saying()) { put(1, y, s.msg, s.msg_attr); return; }
    if (s.why[0]) { put(1, y, s.why, A(LAP_UI_ALARM)); return; }
    if (s.no_mem) { put(1, y, "not enough memory: a smaller FFT SIZE", A(LAP_UI_ALARM)); return; }
    if (s.settling) { put(1, y, "opening the radio", A(LAP_CYAN)); return; }
    if (s.h <= 0) { put(1, y, s.nradios ? "no radio picked" : "no radio with a spectrum", A(LAP_UI_WARN)); return; }
    if (!s.mem_bins) { put(1, y, "opening the radio", A(LAP_CYAN)); return; }
    /* the one that shows itself least */
    int order[SP_TRACK_MAX];
    const int m = sp_track_rank(&trk, SP_SORT_RARE, true, order, SP_TRACK_MAX);
    if (!m) {
        sp_fmt_span(a, sizeof(a), heard_ms());
        snprintf(t, sizeof(t), "NOTHING %d dB over the noise in %s", s.pk_min_over, a);
        put(1, y, t, LAP_UI_DIM);
        return;
    }
    const sp_peak_t *p = &trk.p[order[0]];
    const float f = sp_track_share(p);
    if (f > 0.5f || heard_ms() < 3000u) {
        snprintf(t, sizeof(t), "%d SIGNAL%s, %s", m, m > 1 ? "S" : "", heard_ms() < 3000u ? "just started" : "all there most of the time");
        put(1, y, t, GRN);
        return;
    }
    sp_fmt_mhz3(a, sizeof(a), p->hz);
    sp_fmt_share(b, sizeof(b), f);
    x = put(1, y, "RAREST", MAG);
    x = put(x + 1, y, a, LAP_UI_TEXT);
    if (p->times == 1) snprintf(t, sizeof(t), "came once");
    else snprintf(t, sizeof(t), "came %lu times", (unsigned long)p->times);
    x = put(x + 1, y, t, MAG);
    char d[24];
    sp_fmt_span(d, sizeof(d), p->on_ms);
    snprintf(t, sizeof(t), W < 60 ? "%s" : "%s of the time, %s in all", b, d);
    put(x + 2, y, t, LAP_UI_DIM);
}

static void draw_tabs(void)
{
    static const char *const NAME[PAGES] = { "LIVE", "CLOUD", "SITTING", "SIGNALS" };
    char label[PAGES][16];
    lap_btn_t tab[PAGES] = {0};
    for (int i = 0; i < PAGES; i++) {
        char *t = label[i];
        if (i == PAGE_SIGNALS && s.norder) snprintf(t, sizeof(label[i]), "%s %d", NAME[i], s.norder);
        else snprintf(t, sizeof(label[i]), "%s", NAME[i]);
        tab[i].label = t;
    }
    lap_ui_tabs(s.tab_y, s.tab_h, tab, PAGES, s.page, LAP_MAGENTA);
}

static void draw_axis(int y)
{
    const uint32_t sp = span();
    char t[24];
    lap_hline(s.px, y, s.pw, '-', A(LAP_BLUE));
    for (int q = 0; q <= 4; q++) lap_put_cell(s.px + (s.pw - 1) * q / 4, y, '+', A(LAP_BLUE | LAP_BRIGHT));
    sp_fmt_mhz3(t, sizeof(t), s.center - sp / 2u);
    lap_put_str(s.px, y, t, A(LAP_CYAN));
    sp_fmt_mhz3(t, sizeof(t), s.center);
    lap_put_str(s.px + (s.pw - (int)strlen(t)) / 2, y, t, LAP_UI_DIM);
    sp_fmt_mhz3(t, sizeof(t), s.center + sp / 2u);
    lap_put_str(s.px + s.pw - (int)strlen(t), y, t, A(LAP_CYAN));
    if (!s.mk) return;
    /* the letters stand at the top of the picture, where the scale's digits stay readable */
    const int c = col_of(s.mk_hz), r = s.mk == MK_DELTA ? col_of(s.ref_hz) : c;
    if (s.mk == MK_DELTA) lap_put_cell(s.px + clampi(r, 0, s.pw - 1), s.py + (r == c), r < 0 ? '<' : r >= s.pw ? '>' : 'R', MAG);
    lap_put_cell(s.px + clampi(c, 0, s.pw - 1), s.py, c < 0 ? '<' : c >= s.pw ? '>' : 'M', A(LAP_WHITE | LAP_BRIGHT));
}

/* A thin line down the picture where the marker is; what was heard is drawn over it. */
static void draw_plumb(uint64_t hz, int y, int h, uint8_t attr)
{
    const int c = col_of(hz);
    if (c < 0 || c >= s.pw) return;
    for (int r = 0; r < h; r++) lap_put_cell(s.px + c, y + r, ':', attr);
}

/* What each colour of the cloud means, from which share of the time on. */
static void draw_legend(int x, int y, int w)
{
    static const char *const T[] = { "RARE", "<1%", "1", "5", "15", "35", "70%" };
    static const char *const NARROW[] = { "RARE", "1", "5", "15", "35", "70%" };
    const int n = w >= 38 ? 7 : 6;
    int c = x;
    for (int i = 0; i < n; i++) {
        const char *t = n == 7 ? T[i] : NARROW[i];
        const uint8_t a = i ? lap_cloud_ink(lap_cloud_from(n == 7 ? i - 1 : i)) : LAP_CLOUD_RARE;
        if (c + 3 + (int)strlen(t) > x + w) return;
        lap_put_cell(c, y, LAP_BRAILLE(0xFF), a);
        lap_put_cell(c + 1, y, LAP_BRAILLE(0xFF), a);
        c = put(c + 2, y, t, a) + 1;
    }
}

static void draw_cloud(int y, int h)
{
    const float lo = lo_db(), hi = hi_db();
    char t[12];
    s.py = y; s.ph = h;
    lap_vline(s.px - 1, y, h, '|', A(LAP_BLUE));
    const int steps = h >= 20 ? 5 : h >= 10 ? 4 : 2;
    for (int q = 0; q <= steps; q++) {
        const int r = (h - 1) * q / steps;
        snprintf(t, sizeof(t), "%4d", rnd(hi - (hi - lo) * ((float)r + 0.5f) / (float)h));
        lap_put_str(s.px - 5, y + r, t, LAP_UI_DIM);
        lap_put_cell(s.px - 1, y + r, '+', A(LAP_BLUE | LAP_BRIGHT));
    }
    if (s.mk) draw_plumb(s.mk_hz, y, h, LAP_UI_DIM);
    if (s.mk == MK_DELTA) draw_plumb(s.ref_hz, y, h, A(LAP_MAGENTA));
    if (!s.mem_bins) return;
    lap_cloud_draw(&s.cloud, s.px, y, s.pw, h, lo, hi, floor_now() + (float)s.pk_min_over, s.now_line ? s.fft_line : NULL);
}

static void draw_often(int y, int h)
{
    static const char *const T[] = { "100%", " 10%", "  1%", ".1%" };
    if (h >= 3) for (int r = 0; r < h; r++) {
        const int k = h >= 4 ? r * 3 / (h - 1) : r;
        if (h < 4 || !(r * 3 % (h - 1))) lap_put_str(s.px - 5, y + r, T[k > 3 ? 3 : k], LAP_UI_DIM);
    } else lap_put_str(s.px - 5, y, "USED", LAP_UI_DIM);
    lap_vline(s.px - 1, y, h, '|', A(LAP_BLUE));
    if (s.mem_bins) lap_cloud_often(s.often, s.mem_bins, s.px, y, s.pw, h);
}

/* The marker's frequency, or without one the strongest now: what it is, usually is and once was. */
static void draw_reading(int x, int y, int w, int h)
{
    const int n = line_n();
    if (h < 1 || !n || s.mem_bins != n) return;
    const uint32_t sp = span();
    char a[32], b[24];
    const uint64_t hz = s.mk ? s.mk_hz : sp_bin_hz(s.center, sp, n, sp_max_bin(s.fft_line, n));
    fmt_hz(a, sizeof(a), hz);
    int c = put(x, y, s.mk ? "MARKER" : "STRONGEST", s.mk ? A(LAP_WHITE | LAP_BRIGHT) : YEL);
    c = put(c + 1, y, a, LAP_UI_TEXT);
    if (!sp_in_span(s.center, sp, hz)) { put(c + 2, y, "outside the span", A(LAP_UI_WARN)); return; }
    const int bin = sp_hz_bin(s.center, sp, n, hz);
    const float over = s.fft_line[bin] - floor_now();
    snprintf(b, sizeof(b), "%d dB", rnd(s.fft_line[bin]));
    c = put(c + 2, y, b, GRN);
    if (w - (c - x) >= 11) {
        snprintf(b, sizeof(b), "%s%d over", over < 0 ? "" : "+", rnd(over));
        c = put(c + 2, y, b, LAP_UI_DIM);
    }
    if (s.mk == MK_DELTA) {
        const bool in = sp_in_span(s.center, sp, s.ref_hz);
        const int yy = h > 2 ? y + 2 : h > 1 ? y + 1 : y;
        if (yy > y) {
            c = put(x, yy, "FROM R", MAG);
            sp_fmt_dhz(a, sizeof(a), (int64_t)s.mk_hz - (int64_t)s.ref_hz);
            c = put(c + 1, yy, a, LAP_UI_TEXT);
            if (in) {
                sdb(b, sizeof(b), s.fft_line[bin] - s.fft_line[sp_hz_bin(s.center, sp, n, s.ref_hz)]);
                c = put(c + 2, yy, b, GRN);
                put(c + 1, yy, "dB", LAP_UI_DIM);
            }
            if (h <= 2) return;
        }
    }
    if (h < 2) return;
    const float usual = lap_cloud_usual(&s.cloud, bin), top = lap_cloud_top(&s.cloud, bin);
    c = x;
    if (usual == usual) {
        snprintf(b, sizeof(b), "%d", rnd(usual));
        c = put(put(c, y + 1, "usually ", LAP_UI_DIM), y + 1, b, LAP_UI_TEXT);
        snprintf(b, sizeof(b), "%d", rnd(top));
        c = put(put(c, y + 1, "  highest ", LAP_UI_DIM), y + 1, b, YEL);
    }
    sp_fmt_share(b, sizeof(b), s.often[bin]);
    c = put(put(c, y + 1, "  up ", LAP_UI_DIM), y + 1, b, share_ink(s.often[bin]));
    if (w - (c - x) >= 12) put(c + 1, y + 1, "of the time", LAP_UI_DIM);
}

/* One signal through the whole sitting, in line dots. */
static void draw_lane(const sp_peak_t *p, int x, int y, int w, int h)
{
    const uint32_t sp = span();
    if (w < 6 || !s.mem_bins || !sp) return;
    int n = w * 2;
    if (n > (int)(sizeof(lane_buf) / sizeof(lane_buf[0]))) n = (int)(sizeof(lane_buf) / sizeof(lane_buf[0]));
    const int b = sp_hz_bin(s.center, sp, FILM_BINS, p->hz), wide = (int)((uint64_t)p->width_hz * FILM_BINS / sp / 2u);
    lap_film_lane(&s.film, b - wide, b + wide + 1, lane_buf, n);
    const float thr = floor_now() + (float)s.pk_min_over, top = p->hold_db > thr + 6.0f ? p->hold_db : thr + 6.0f;
    if (!lap_plot_begin(&plot, x, y, w, h, 0, (float)n, 0, 1)) return;
    for (int i = 0; i < n; i++) {
        if (!(lane_buf[i] == lane_buf[i])) continue;                       /* not listened: empty */
        const float over = (lane_buf[i] - thr) / (top - thr);
        lap_plot_px(&plot, i, h * 4 - 1, over >= 0 ? GRN : A(LAP_BLUE));
        if (over >= 0) for (int d = 1; d <= (int)(over * (float)(h * 4 - 1) + 0.5f); d++) lap_plot_px(&plot, i, h * 4 - 1 - d, over > 0.75f ? YEL : GRN);
    }
    lap_plot_flush(&plot);
}

/* The signals: number, frequency, level, how many times, how much of the time, when last, and its line. */
static void draw_list(int x, int y, int w, int h, int rows_each)
{
    char t[24];
    s.lx = x; s.ly = y + 1; s.lw = w; s.lh = h - 1; s.lrow = rows_each;
    if (h < 2) { s.lh = 0; return; }
    const bool all = s.page == PAGE_SIGNALS && w >= 42;        /* its own page has room for every number */
    const int by = !all ? 0 : w >= 45 ? 10 : 9, c_times = 16 + by, c_share = 22 + by, c_last = 28 + by, c_lane = 35;
    const bool lane = rows_each == 1 && w >= c_lane + 10 && !all;
    rput(x + 2, y, 8, "MHz", LAP_UI_DIM);
    const int c_now = by == 9 ? 10 : 11;
    rput(x + c_now, y, 4, all ? "NOW" : "dB", LAP_UI_DIM);
    if (all) { rput(x + c_now + 5, y, 4, "HOLD", LAP_UI_DIM); rput(x + c_now + 10, y, 4, "OVER", LAP_UI_DIM); }
    rput(x + c_times, y, 5, "TIMES", LAP_UI_DIM);
    rput(x + c_share, y, 5, "UP", LAP_UI_DIM);
    rput(x + c_last, y, 5, "LAST", LAP_UI_DIM);
    if (lane) put(x + c_lane, y, w - c_lane >= 15 ? "SINCE THE START" : "SINCE START", LAP_UI_DIM);
    if (!s.norder) return;
    const int fit = s.lh / rows_each;
    if (s.sel_row < s.top_row) s.top_row = s.sel_row;
    if (s.sel_row >= s.top_row + fit) s.top_row = s.sel_row - fit + 1;
    s.top_row = clampi(s.top_row, 0, s.norder > fit ? s.norder - fit : 0);
    const uint32_t ms = lap_millis();
    for (int r = 0; r < fit && s.top_row + r < s.norder; r++) {
        const int k = s.top_row + r, yy = s.ly + r * rows_each;
        const sp_peak_t *p = &trk.p[s.order[k]];
        const bool sel = k == s.sel_row;
        const float f = sp_track_share(p);
        const uint8_t heat = share_ink(f);
        if (sel) lap_put_cell(x, yy, '>', YEL);
        sp_fmt_mhz3(t, sizeof(t), p->hz);
        rput(x + 1, yy, 9, t, sel ? LAP_UI_TEXT : p->up ? CYN : LAP_UI_DIM);
        snprintf(t, sizeof(t), "%d", rnd(p->up || all ? p->now_db : p->hold_db));
        rput(x + c_now, yy, 4, t, p->up ? GRN : LAP_UI_DIM);
        if (all) {
            snprintf(t, sizeof(t), "%d", rnd(p->hold_db));
            rput(x + c_now + 5, yy, 4, t, YEL);
            snprintf(t, sizeof(t), "%s%d", p->over_db >= -0.5f ? "+" : "", rnd(p->over_db));
            rput(x + c_now + 10, yy, 4, t, p->up ? GRN : LAP_UI_DIM);
        }
        snprintf(t, sizeof(t), "%lu", (unsigned long)p->times);
        rput(x + c_times, yy, 5, t, LAP_UI_TEXT);
        sp_fmt_share(t, sizeof(t), f);
        rput(x + c_share, yy, 5, t, heat);
        if (p->up) snprintf(t, sizeof(t), "now");
        else sp_fmt_age(t, sizeof(t), ms - p->last_ms);
        rput(x + c_last, yy, 5, t, p->up ? GRN : LAP_UI_DIM);
        if (lane) draw_lane(p, x + c_lane, yy, w - c_lane, 1);
        else if (rows_each > 1) draw_lane(p, x + 2, yy + 1, w - 3, rows_each > 3 ? rows_each - 2 : rows_each - 1);
    }
    if (s.top_row > 0) lap_put_cell(x + w - 1, s.ly, '^', CYN);
    if (s.top_row + fit < s.norder) lap_put_cell(x + w - 1, s.ly + s.lh - 1, 'v', CYN);
}

static void since_text(char *out, size_t cap)
{
    lap_time_t now;
    char a[32], b[24];
    lap_time(&now);
    sp_fmt_span(b, sizeof(b), heard_ms());
    if (s.memory) { snprintf(out, cap, "LAST %s", MEMORY_NAMES[s.memory]); return; }
    if (!now.synced || !s.since) { snprintf(out, cap, "%s", b); return; }
    sp_fmt_stamp(a, sizeof(a), s.since);
    a[16] = 0;
    snprintf(out, cap, "since %s, %s", a + 11, b);
}

static void draw_signal(int x, int y, int w, int h);
/* Beside a picture: the list, and the picked one under it. */
static void draw_side(int x, int y, int w, int h)
{
    const int one = h >= 20 ? 11 : 0;
    rule(x, y, w, "SIGNALS", SORT_NAMES[s.pk_sort], LAP_UI_DIM);
    draw_list(x + 1, y + 1, w - 1, h - 1 - one, 1);
    if (one) draw_signal(x, y + h - one, w, one);
}

/* ---- LIVE ------------------------------------------------------------- */

static int level_dot(float db, int dots)
{
    const float lo = lo_db(), hi = hi_db();
    float f = (db - lo) / (hi - lo);
    f = !(f > 0) ? 0 : f > 1 ? 1 : f;
    return dots - 1 - (int)(f * (float)(dots - 1) + 0.5f);   /* 0 is the top dot row */
}

/* The running trace joined column to column, a dotted ground under it and the held peaks above it in amber. */
static void draw_trace(int y, int h)
{
    static const uint8_t BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    const int dots_h = h * 4, n = line_n();
    const float lo = lo_db(), hi = hi_db();
    char t[12];
    lap_vline(s.px - 1, y, h, '|', A(LAP_BLUE));
    const int steps = h >= 9 ? 4 : 2;
    for (int q = 0; q <= steps && n; q++) {
        const int r = (h - 1) * q / steps;
        snprintf(t, sizeof(t), "%4d", rnd(hi - (hi - lo) * (float)q / (float)steps));
        lap_put_str(s.px - 5, y + r, t, LAP_UI_DIM);
        lap_put_cell(s.px - 1, y + r, '+', A(LAP_BLUE | LAP_BRIGHT));
    }
    if (!n) return;
    int prev = -1;
    for (int cx = 0; cx < s.pw; cx++) {
        int top[2], held[2], from[2];
        for (int k = 0; k < 2; k++) {
            top[k] = level_dot(col_max(s.fft_line, n, cx * 2 + k, s.pw * 2), dots_h);
            held[k] = s.hold ? level_dot(col_max(s.fft_hold, n, cx * 2 + k, s.pw * 2), dots_h) : dots_h;
            from[k] = prev < 0 ? top[k] : prev;
            prev = top[k];
        }
        for (int cy = 0; cy < h; cy++) {
            uint8_t trace = 0, fill = 0, peak = 0;
            for (int k = 0; k < 2; k++)
                for (int r = 0; r < 4; r++) {
                    const int d = cy * 4 + r;
                    const int a = from[k] < top[k] ? from[k] : top[k], b = from[k] > top[k] ? from[k] : top[k];
                    if (d >= a && d <= b + 1) trace |= BIT[k][r];
                    else if (d > b + 1 && !(d & 3) && ((d / 4 + cx + k) & 1)) fill |= BIT[k][r];
                    if (d == held[k] && d < a) peak |= BIT[k][r];
                }
            const uint8_t dots = trace | fill | peak;
            if (dots) lap_put_cell(s.px + cx, y + cy, LAP_BRAILLE(dots), trace ? CYN : peak ? YEL : A(LAP_BLUE));
        }
    }
}

/* A marker stands on the trace: a line of dots down to a 'v' over it. */
static void draw_mark(uint64_t hz, int y, int h, uint8_t attr)
{
    const int c = col_of(hz), n = line_n(), dots_h = h * 4;
    if (!n) return;
    if (c < 0 || c >= s.pw) { lap_put_cell(c < 0 ? s.px : s.px + s.pw - 1, y, c < 0 ? '<' : '>', attr); return; }
    const int row = level_dot(col_max(s.fft_line, n, c, s.pw), dots_h) / 4;
    const int held = s.hold ? level_dot(col_max(s.fft_hold, n, c, s.pw), dots_h) / 4 : row;
    const int stop = held < row - 1 ? held : row - 1;
    for (int r = 0; r < stop; r++) lap_put_cell(s.px + c, y + r, ':', LAP_UI_DIM);
    if (row > 0) lap_put_cell(s.px + c, y + row - 1, 'v', attr);
}

/* Without a marker the three strongest signals, with one its level, its peak and its distance from the other. */
static void draw_top(int y)
{
    const int W = lap_cols(), n = line_n();
    const uint32_t sp = span();
    char a[24], b[24];
    if (!n) return;
    if (s.mk == MK_OFF) {
        int order[9];
        const int m = sp_track_rank(&trk, SP_SORT_NOW, true, order, 9);
        int x = put(1, y, "TOP", LAP_UI_DIM);
        if (!m) {
            snprintf(a, sizeof(a), "+%d dB", s.pk_min_over);
            put(put(x + 2, y, "nothing over the floor by", LAP_UI_DIM) + 1, y, a, A(LAP_UI_VALUE));
            return;
        }
        for (int k = 0; k < m; k++) {
            const sp_peak_t *p = &trk.p[order[k]];
            char r[4];
            sp_fmt_mhz3(a, sizeof(a), p->hz);
            snprintf(b, sizeof(b), "%d", rnd(p->now_db));
            snprintf(r, sizeof(r), "%d", k + 1);
            if (x + 5 + (int)strlen(a) + (int)strlen(b) >= W) break;
            x = put(x + 2, y, r, MAG);
            x = put(x + 1, y, a, LAP_UI_TEXT);
            x = put(x + 1, y, b, p->up ? GRN : A(LAP_WHITE));
        }
        return;
    }
    int x = put(1, y, "M", A(LAP_WHITE | LAP_BRIGHT));
    const bool brief = s.mk == MK_DELTA && W < 60;             /* two frequencies and two levels on a narrow line */
    if (brief) sp_fmt_mhz3(a, sizeof(a), s.mk_hz); else fmt_hz(a, sizeof(a), s.mk_hz);
    x = put(x + 1, y, a, LAP_UI_TEXT);
    const bool in = sp_in_span(s.center, sp, s.mk_hz);
    const int bin = in ? sp_hz_bin(s.center, sp, n, s.mk_hz) : 0;
    if (!in) x = put(x + 2, y, "outside the span", A(LAP_UI_WARN));
    else {
        if (brief) snprintf(b, sizeof(b), "%d", rnd(s.fft_line[bin])); else sp_fmt_db1(b, sizeof(b), s.fft_line[bin]);
        x = put(put(x + 2, y, b, GRN) + 1, y, "dB", LAP_UI_DIM);
        if (s.mk == MK_ON || W >= 90) {
            if (s.hold && W - x >= 13) {
                sp_fmt_db1(b, sizeof(b), s.fft_hold[bin]);
                x = put(put(x + 2, y, "held", LAP_UI_DIM) + 1, y, b, YEL);
            }
            if (W - x >= 13) {
                sdb(b, sizeof(b), s.fft_line[bin] - floor_now());
                x = put(put(x + 2, y, b, GRN) + 1, y, "over", LAP_UI_DIM);
            }
        }
    }
    if (s.mk != MK_DELTA) return;
    x = put(x + 2, y, "R", MAG);
    sp_fmt_dhz(a, sizeof(a), (int64_t)s.mk_hz - (int64_t)s.ref_hz);
    x = put(x + 1, y, a, LAP_UI_TEXT);
    if (in && sp_in_span(s.center, sp, s.ref_hz)) {
        sdb(b, sizeof(b), s.fft_line[bin] - s.fft_line[sp_hz_bin(s.center, sp, n, s.ref_hz)]);
        put(put(x + 2, y, b, GRN) + 1, y, "dB", LAP_UI_DIM);
    }
}

static void page_live(int y0, int y1)
{
    const int W = lap_cols(), n = line_n();
    char t[48], hz[24];
    s.px = 6; s.pw = W - 7;
    if (s.cut_w && s.cut_x > W/2 && s.cut_y < y1 && s.cut_y+s.cut_h > y0)
        s.pw = s.cut_x - s.px - 1;
    t[0] = 0;
    if (n) snprintf(t, sizeof(t), "floor %d dB", rnd(floor_now()));
    rule(0, y0, W - 1, s.hold ? "NOW AND THE HELD PEAKS" : "NOW", t, LAP_UI_DIM);
    const int body = y1 - y0 - 4;                    /* the title, the axis, the reading and the strongest */
    const int th = body / 2 < 4 ? 4 : body / 2, wh = body - th < 3 ? 3 : body - th, y = y0 + 1;
    s.py = y; s.ph = th;
    draw_trace(y, th);
    if (s.mk == MK_DELTA) draw_mark(s.ref_hz, y, th, MAG);
    if (s.mk) draw_mark(s.mk_hz, y, th, A(LAP_WHITE | LAP_BRIGHT));
    draw_axis(y + th);
    s.read_y = y + th + 1;
    draw_top(s.read_y);
    const int wy = s.read_y + 1;
    lap_wf_draw(s.px, wy, s.pw, wh, LAP_WF_MINI);
    lap_vline(s.px - 1, wy, wh, ':', A(LAP_BLUE));
    s.py2 = wy + wh - 1;
    if (!n) return;
    const int at = sp_max_bin(s.fft_line, n);
    fmt_hz(hz, sizeof(hz), sp_bin_hz(s.center, span(), n, at));
    int x = put(put(1, y1 - 1, "PEAK", LAP_UI_DIM) + 1, y1 - 1, hz, YEL);
    snprintf(t, sizeof(t), "%d dB", rnd(s.fft_line[at]));
    x = put(x + 2, y1 - 1, t, YEL) + 2;
    if (W - x >= 8) lap_ui_meter(x, y1 - 1, W - x - 1, (s.fft_line[at] - floor_now()) / 60.0f, LAP_GREEN | LAP_BRIGHT);
}

/* ---- CLOUD ------------------------------------------------------------ */
static void page_cloud(int y0, int y1)
{
    const int W = lap_cols();
    char t[40];
    const int side = s.wide ? 51 : 0, w = W - 1 - side;
    s.px = 6; s.pw = w - 6 - (s.wide ? 1 : 0);
    since_text(t, sizeof(t));
    rule(0, y0, w, w < 50 ? "HOW OFTEN" : "HOW OFTEN EACH LEVEL WAS THERE", t, LAP_UI_DIM);
    const int d = y1 - y0 - 1;                       /* rows under the title */
    const int read = s.small ? 2 : 3, often = s.small ? 2 : s.wide ? 3 : 4, legend = s.small ? 0 : 1;
    int list = 0;
    if (!s.wide && d > 34) { list = 2 + clampi(s.norder, 3, 8); if (list > d / 3) list = d / 3; }
    int ch = d - 1 - often - read - legend - list;
    if (ch < 4) ch = 4;
    int y = y0 + 1;
    if (legend) draw_legend(s.px, y++, s.pw);
    draw_cloud(y, ch);
    y += ch;
    draw_axis(y++);
    draw_often(y, often);
    y += often;
    s.py2 = y - 1;
    draw_reading(1, y, w - 2, read);
    y += read;
    if (s.wide) {
        draw_side(w, y0, side, y1 - y0);
    } else if (list) {
        rule(0, y, w, "SIGNALS", SORT_NAMES[s.pk_sort], LAP_UI_DIM);
        draw_list(1, y + 1, w - 1, y1 - y - 1, 1);
    }
}

/* ---- SITTING ---------------------------------------------------------- */
static void draw_spot(int x, int y, int w, int h)
{
    char a[32], b[32];
    if (!s.spot_on || !s.mem_bins) { draw_reading(x, y, w, h); return; }
    const uint32_t sp = span(), ago = (uint32_t)s.spot.ago_ms + (lap_millis() - s.spot_ms);
    const uint64_t hz = sp_bin_hz(s.center, sp, FILM_BINS, s.spot.bin);
    sp_fmt_mhz3(a, sizeof(a), hz);
    int c = put(x, y, "HERE", A(LAP_WHITE | LAP_BRIGHT));
    c = put(c + 1, y, a, LAP_UI_TEXT);
    snprintf(b, sizeof(b), "%d dB", rnd(s.spot.db));
    c = put(c + 2, y, b, GRN);
    snprintf(b, sizeof(b), "+%d over", rnd(s.spot.db - floor_now()));
    if (w - (c - x) >= 10) put(c + 2, y, b, LAP_UI_DIM);
    if (h < 2) return;
    sp_fmt_span(a, sizeof(a), ago);
    c = put(x, y + 1, a, YEL);
    c = put(c + 1, y + 1, "ago", LAP_UI_DIM);
    lap_time_t now;
    lap_time(&now);
    if (now.synced) {
        sp_fmt_stamp(b, sizeof(b), now_secs() - (int64_t)(ago / 1000u));
        c = put(c + 2, y + 1, "at", LAP_UI_DIM);
        c = put(c + 1, y + 1, b + 11, LAP_UI_TEXT);
    }
    sp_fmt_span(a, sizeof(a), s.spot.span_ms);
    snprintf(b, sizeof(b), "within %.20s", a);
    if (w - (c - x) >= (int)strlen(b) + 2) put(c + 2, y + 1, b, LAP_UI_DIM);
}
static void page_sitting(int y0, int y1)
{
    const int W = lap_cols();
    char t[40];
    const int side = s.wide ? 51 : 0, w = W - 1 - side;
    s.px = 7; s.pw = w - 7 - (s.wide ? 1 : 0);
    const int read = s.small ? 2 : 3, d = y1 - y0 - 1;
    int list = 0;
    if (!s.wide && d > 34) { list = 2 + clampi(s.norder, 3, 8); if (list > d / 3) list = d / 3; }
    const int fh = d - 1 - read - list;
    since_text(t, sizeof(t));
    if (s.memory || s.small) sp_fmt_span(t, sizeof(t), heard_ms());
    rule(0, y0, w, s.wide ? "EVERYTHING SINCE THE START, NEWEST ON TOP" : s.small ? "SINCE THE START" : "SINCE THE START, NEWEST ON TOP", t, LAP_UI_DIM);
    const int y = y0 + 1;
    s.py = y; s.ph = fh; s.py2 = y + fh;
    lap_vline(s.px - 1, y, fh, '|', A(LAP_BLUE));
    if (s.mk) draw_plumb(s.mk_hz, y, fh, LAP_UI_DIM);
    if (s.mem_bins) {
        const int each = fh >= 30 ? 6 : 4;
        for (int r = 0; r < fh; r += each) {
            const uint64_t ms = lap_film_row_ms(&s.film, fh, r);
            if (r && ms > s.film.ms) break;
            sp_fmt_span(t, sizeof(t), (uint32_t)ms);
            rput(0, y + r, s.px - 1, r ? t : "now", LAP_UI_DIM);
            lap_put_cell(s.px - 1, y + r, '+', A(LAP_BLUE | LAP_BRIGHT));
        }
        const float lit = floor_now() + (float)s.pk_min_over;
        lap_film_draw(&s.film, s.px, y, s.pw, fh, lit, hi_db() > lit + 20.0f ? hi_db() : lit + 20.0f);
    }
    draw_axis(y + fh);
    draw_spot(1, y + fh + 1, w - 2, read);
    if (s.wide) {
        draw_side(w, y0, side, y1 - y0);
    } else if (list) {
        const int ly = y + fh + 1 + read;
        rule(0, ly, w, "SIGNALS", SORT_NAMES[s.pk_sort], LAP_UI_DIM);
        draw_list(1, ly + 1, w - 1, y1 - ly - 1, 1);
    }
}

/* ---- SIGNALS ---------------------------------------------------------- */
static void draw_signal(int x, int y, int w, int h)
{
    const sp_peak_t *p = sel_peak();
    char a[40], b[24];
    rule(x, y, w, "THIS ONE", p ? (fmt_hz(a, sizeof(a), p->hz), a) : NULL, LAP_UI_TEXT);
    if (!p || h < 3) return;
    const uint32_t ms = lap_millis(), sp = span();
    const uint32_t bin = sp && line_n() ? sp / (uint32_t)line_n() : 0;
    const int text = h >= 12 ? 5 : h >= 9 ? 4 : h - 1 < 4 ? h - 1 : 4;
    int yy = y + 1, c = put(x + 1, yy, "came ", LAP_UI_DIM);
    if (p->times == 1) snprintf(a, sizeof(a), "once"); else snprintf(a, sizeof(a), "%lu times", (unsigned long)p->times);
    c = put(c, yy, a, MAG);
    if (p->times) {
        sp_fmt_span(b, sizeof(b), p->on_ms / p->times);
        c = put(put(c, yy, ", stays ", LAP_UI_DIM), yy, p->on_ms ? b : "one look", LAP_UI_TEXT);
        sp_fmt_span(b, sizeof(b), p->longest_ms);
        if (w - (c - x) >= 16 && p->times > 1) put(put(c, yy, ", longest ", LAP_UI_DIM), yy, b, LAP_UI_TEXT);
    }
    const bool own = s.page == PAGE_SIGNALS;
    if (++yy >= y + h || text < 2) return;
    sp_fmt_share(b, sizeof(b), sp_track_share(p));
    c = put(put(x + 1, yy, "up ", LAP_UI_DIM), yy, b, share_ink(sp_track_share(p)));
    sp_fmt_span(b, sizeof(b), p->span_ms);
    c = put(put(c, yy, " of ", LAP_UI_DIM), yy, b, LAP_UI_TEXT);
    if (own) {
        snprintf(a, sizeof(a), "%lu", (unsigned long)p->sweeps_up);
        snprintf(b, sizeof(b), " of %lu looks", (unsigned long)(trk.sweeps - p->first_sweep + 1u));
        if (w - (c - x) >= (int)(strlen(a) + strlen(b)) + 6) put(put(put(c, yy, ", in ", LAP_UI_DIM), yy, a, LAP_UI_TEXT), yy, b, LAP_UI_DIM);
    }
    if (++yy >= y + h || text < 3) return;
    const bool fine = p->width_hz > 3u * bin;
    const uint32_t wd = fine ? p->width_hz : 3u * bin;
    if (wd >= 10000u) snprintf(b, sizeof(b), "%lu kHz", (unsigned long)((wd + 500u) / 1000u));
    else snprintf(b, sizeof(b), "%lu.%lu kHz", (unsigned long)(wd / 1000u), (unsigned long)(wd / 100u % 10u));
    c = put(put(x + 1, yy, fine ? "width " : "width under ", LAP_UI_DIM), yy, b, LAP_UI_TEXT);
    snprintf(b, sizeof(b), "%d dB", rnd(p->hold_db));
    c = put(put(c, yy, "  highest ", LAP_UI_DIM), yy, b, YEL);
    if (own && w - (c - x) >= 21) {
        snprintf(b, sizeof(b), "%d", rnd(p->now_db));
        c = put(put(c, yy, "  now ", LAP_UI_DIM), yy, b, p->up ? GRN : LAP_UI_TEXT);
        snprintf(b, sizeof(b), "%s%d", p->over_db >= -0.5f ? "+" : "", rnd(p->over_db));
        put(put(c + 2, yy, b, p->up ? GRN : LAP_UI_TEXT) + 1, yy, "over", LAP_UI_DIM);
    }
    if (++yy >= y + h || text < 4) return;
    lap_time_t now;
    lap_time(&now);
    c = put(x + 1, yy, "first ", LAP_UI_DIM);
    if (now.synced) { sp_fmt_stamp(a, sizeof(a), now_secs() - (int64_t)((ms - p->first_ms) / 1000u)); c = put(c, yy, a + 11, LAP_UI_TEXT); }
    else { sp_fmt_age(b, sizeof(b), ms - p->first_ms); c = put(put(c, yy, b, LAP_UI_TEXT), yy, " ago", LAP_UI_DIM); }
    c = put(c, yy, "  last ", LAP_UI_DIM);
    if (p->up) c = put(c, yy, "now", GRN);
    else { sp_fmt_age(b, sizeof(b), ms - p->last_ms); c = put(put(c, yy, b, LAP_UI_TEXT), yy, " ago", LAP_UI_DIM); }
    if (own) {
        sp_fmt_dhz(a, sizeof(a), (int64_t)p->hz - (int64_t)s.center);
        const int n = (int)strlen(a) + 11;
        if (w - (c - x) >= n + 1) put(put(x + w - n, yy, a, A(LAP_CYAN)) + 1, yy, "off centre", LAP_UI_DIM);
    }
    yy++;
    if (yy + 5 > y + h) return;
    /* what it looked like at its strongest, against the noise of now */
    const int ph = y + h - yy - 1;
    const float lo = floor_now() - 6.0f, hi = p->hold_db + 4.0f > lo + 20.0f ? p->hold_db + 4.0f : lo + 20.0f;
    const float half = (float)bin * (SP_SHAPE / 2) / 1000.0f;
    if (own && w >= 46) {                            /* beside it the level of every second, on the same scale */
        const int hw = w / 2 - 2, hx = x + w - hw - 1;
        const int nh = sp_track_history(p, lane_buf, hw * 2 < SP_HIST ? hw * 2 : SP_HIST);
        if (nh > 0) lap_ui_history(hx, yy, hw, ph, lane_buf, nh, lo, hi, LAP_CYAN | LAP_BRIGHT);
        lap_hline(hx, yy + ph, hw, '-', A(LAP_BLUE));
        snprintf(b, sizeof(b), "LAST %d s", hw * 2 < SP_HIST ? hw * 2 : SP_HIST);
        lap_put_str(hx, yy + ph, b, A(LAP_CYAN));
        lap_put_str(hx + hw - 3, yy + ph, "now", A(LAP_CYAN));
        w -= hw + 1;
    }
    if (!lap_plot_begin(&plot, x + 5, yy, w - 6, ph, -half, half, lo, hi)) return;
    lap_plot_line(&plot, -half, floor_now(), half, floor_now(), 4, A(LAP_BLUE));
    for (int k = 0; k + 1 < SP_SHAPE; k++) {
        if (p->shape[k] <= SP_NO_DB || p->shape[k + 1] <= SP_NO_DB) continue;
        const float x0 = -half + 2 * half * (float)k / (SP_SHAPE - 1), x1 = -half + 2 * half * (float)(k + 1) / (SP_SHAPE - 1);
        const bool in = p->shape[k] >= p->hold_db - 10.0f || p->shape[k + 1] >= p->hold_db - 10.0f;
        lap_plot_line(&plot, x0, p->shape[k], x1, p->shape[k + 1], 1, in ? YEL : CYN);
    }
    lap_plot_flush(&plot);
    snprintf(b, sizeof(b), "%4d", rnd(hi));
    lap_put_str(x, yy, b, LAP_UI_DIM);
    snprintf(b, sizeof(b), "%4d", rnd(lo));
    lap_put_str(x, yy + ph - 1, b, LAP_UI_DIM);
    lap_hline(x + 5, yy + ph, w - 6, '-', A(LAP_BLUE));
    snprintf(b, sizeof(b), "-%d kHz", rnd(half));
    lap_put_str(x + 5, yy + ph, b, A(LAP_CYAN));
    snprintf(b, sizeof(b), "+%d kHz", rnd(half));
    lap_put_str(x + w - 1 - (int)strlen(b), yy + ph, b, A(LAP_CYAN));
}
/* Few signals: taller lines. */
static int row_for(int h) { return clampi(s.norder ? h / s.norder : 2, 2, 6); }
/* What the list is made of, or how the log goes. */
static void draw_state(int y)
{
    char t[40];
    if (!line_n()) return;
    snprintf(t, sizeof(t), "%d dB", rnd(floor_now()));
    int x = put(put(1, y, "floor", LAP_UI_DIM) + 1, y, t, GRN);
    if (s.log_on) {
        x = put(put(x + 2, y, "LOG", GRN) + 1, y, base(io.path[OP_LOG]), LAP_UI_TEXT);
        snprintf(t, sizeof(t), "%lu rows", (unsigned long)(s.log_rows + (uint32_t)io.log_rows_pending));
        x = put(x + 1, y, t, LAP_UI_DIM);
        if (!s.log_drops) return;
        snprintf(t, sizeof(t), "%lu dropped", (unsigned long)s.log_drops);
        put(x + 1, y, t, A(LAP_UI_WARN));
        return;
    }
    snprintf(t, sizeof(t), "%lu", (unsigned long)trk.sweeps);
    x = put(put(x + 2, y, t, GRN) + 1, y, "looks", LAP_UI_DIM);
    snprintf(t, sizeof(t), "+%d dB", s.pk_min_over);
    x = put(put(x + 2, y, "from", LAP_UI_DIM) + 1, y, t, A(LAP_UI_VALUE));
    snprintf(t, sizeof(t), "%d kHz", s.pk_merge_khz);
    if (lap_cols() - x >= 24) put(put(x + 1, y, "merged within", LAP_UI_DIM) + 1, y, t, A(LAP_UI_VALUE));
}
/* Where on the span each signal of the list stands, by its place in the list: 1 to 9, then a to z. */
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
            const char ch = k < 9 ? (char)('1' + k) : k < 35 ? (char)('a' + k - 9) : '*';
            lap_put_cell(x + c, y, ch, k == s.sel_row ? A(LAP_WHITE | LAP_BRIGHT) : A(p->up ? LAP_MAGENTA | LAP_BRIGHT : LAP_MAGENTA));
        }
    snprintf(t, sizeof(t), "-%luk", (unsigned long)(sp / 2000u));
    lap_put_str(x, y + 1, t, A(LAP_CYAN));
    sp_fmt_mhz3(t, sizeof(t), s.center);
    lap_put_str(x + (w - (int)strlen(t)) / 2, y + 1, t, LAP_UI_TEXT);
    snprintf(t, sizeof(t), "+%luk", (unsigned long)(sp / 2000u));
    lap_put_str(x + w - (int)strlen(t), y + 1, t, A(LAP_CYAN));
}

static void page_signals(int y0, int y1)
{
    draw_state(--y1);
    if (!s.small) { y1 -= 2; draw_span_strip(1, y1, lap_cols() - 2); }
    const int W = lap_cols() - 1, h = y1 - y0;
    char t[40];
    snprintf(t, sizeof(t), "%s first", SORT_NAMES[s.pk_sort]);
    if (s.wide) {
        const int w = W * 58 / 100;
        rule(0, y0, w - 1, "SIGNALS", t, LAP_UI_DIM);
        draw_list(1, y0 + 1, w - 3, h - 1, row_for(h - 2));
        draw_signal(w, y0, W - w, h);
        return;
    }
    const int detail = s.small ? 5 : clampi(h / 3, 5, 18);
    rule(0, y0, W, "SIGNALS", t, LAP_UI_DIM);
    draw_list(1, y0 + 1, W - 1, h - 1 - detail, row_for(h - 2 - detail));
    draw_signal(0, y1 - detail, W, detail);
}

static void draw_empty(int y0, int y1)
{
    static const lap_stroke_t MAST[] = {
        LAP_LINE(12, 8, 6, 23), LAP_LINE(12, 8, 18, 23), LAP_LINE(8, 18, 16, 18), LAP_LINE(10, 13, 14, 13),
        LAP_ARC(12, 7, 4, 300, 60), LAP_ARC(12, 7, 4, 120, 240), LAP_ARC(12, 7, 8, 310, 50), LAP_ARC(12, 7, 8, 130, 230) };
    const int W = lap_cols(), h = clampi((y1 - y0) / 2, 5, 12), y = y0 + 1;
    lap_look_strokes((W - h * 2) / 2, y, h * 2, h, MAST, 8, A(LAP_BLUE | LAP_BRIGHT));
    const char *m = "NO RADIO WITH A SPECTRUM";
    lap_put_str((W - (int)strlen(m)) / 2, y + h + 1, m, LAP_UI_TEXT);
    m = "RTL-SDR, HackRF or LR2021";
    for (int i = 0; i < s.nradios; i++)
        if (s.radios[i].kind == LAP_RADIO_KIND_SX1262) m = "RTL-SDR, HackRF or SX1262";
    lap_put_str((W - (int)strlen(m)) / 2, y + h + 2, m, A(LAP_CYAN));
}

static void step_radio(void)
{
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
    if (s.settling) open_rx();
    if (s.h <= 0) return;
    lap_rx_status(s.h, &s.st);
    if (s.st.state < 0) lap_rx_why(s.why, sizeof(s.why), s.st.state, s.radio);
    if (s.st.state != LAP_RX_RUNNING) return;
    if (!s.fft_ready) {
        lap_radio_info2(s.radio,&s.info,sizeof(s.info));
        s.fft_cfg.lines_per_second = (uint16_t)s.looks;
        s.fft_ready=lap_rx_spectrum_config(s.h,&s.fft_cfg)==0;
        int64_t ppm=0;
        if ((s.info.controls&(1u<<LAP_RX_CTL_PPM)) && !lap_rx_control_get(s.h,LAP_RX_CTL_PPM,&ppm)) s.ppm=(int)ppm;
    }
    if (s.command) {
        lap_rx_command_t result;
        if (!lap_rx_command_poll(s.command,&result,sizeof(result))) {
            if (!result.result) {
                if (result.control==LAP_RX_CTL_TUNE) s.center=(uint64_t)result.applied;
                if (result.control==LAP_RX_CTL_GAIN) { s.gain=(int)result.applied; start_over(); say(LAP_UI_TEXT, 3000, "another gain: started over"); }
                if (result.control==LAP_RX_CTL_PPM) { s.ppm=(int)result.applied; start_over(); }
                s.why[0]=0;
            } else lap_rx_why(s.why,sizeof(s.why),result.result,s.radio);
            s.command=0;
        }
    }
    for (int k = 0; k < 4; k++) {            /* more looks a second than frames: take what has come */
        const int n=lap_rx_spectrum_read(s.h,s.fft_line,FFT_MAX,&s.fft_meta,sizeof(s.fft_meta));
        if (n<=0 || s.fft_meta.sequence==s.seq) break;
        s.seq=s.fft_meta.sequence; s.center=s.fft_meta.center_hz;
        if (n != s.fft_n) { s.fft_n = n; clear_peaks(); }
        take_line();
    }
}

static bool key(lap_key_t k, char ch);
static void draw(void)
{
    lap_clear(LAP_UI_DIM);
    read_cutout();
    step_radio();
    if (s.pick_radio && !lap_options_showing()) { s.pick_radio = false; choose_radio(); }
    io_step();
    log_tick();
    cfg_step();
    rank_now();
    layout();
    if (s.small) {
        const int way = lap_swipe();
        if (way == LAP_SWIPE_LEFT) key(LAP_KEY_CHAR, '.');
        else if (way == LAP_SWIPE_RIGHT) key(LAP_KEY_CHAR, ',');
    }
    draw_header();
    draw_tabs();
    s.ph = s.lh = 0;
    const int y0 = s.tab_y + s.tab_h, y1 = s.ky;
    if (!s.nradios) draw_empty(y0, y1);
    else if (s.page == PAGE_SIGNALS) page_signals(y0, y1);
    else if (s.page == PAGE_SITTING) page_sitting(y0, y1);
    else if (s.page == PAGE_CLOUD) page_cloud(y0, y1);
    else page_live(y0, y1);
    lap_ui_keys(0, s.ky, lap_cols(), s.kh, s.keys, s.nkeys, -1);
}

static bool key(lap_key_t k, char ch)
{
    const bool c = k == LAP_KEY_CHAR;
    if (s.page == PAGE_SIGNALS) {
        if (k == LAP_KEY_UP) { sel_move(-1); return true; }
        if (k == LAP_KEY_DOWN) { sel_move(1); return true; }
        if (k == LAP_KEY_ENTER || (c && ch == 'c')) { peak_centre(); return true; }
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
    if (k == LAP_KEY_TAB) { s.page = (s.page + 1) % PAGES; return true; }
    if (!c) return false;
    switch (ch) {
    case 'r': choose_radio(); return true;
    case 't': type_frequency(); return true;
    case 'o': open_options(); return true;
    case 'h': opt_set(OPT_HOLD, !s.hold); return true;
    case 'p': s.page = (s.page + 1) % PAGES; return true;
    case 'v': s.pk_sort = s.pk_sort == SP_SORT_RARE ? SP_SORT_HOLD : s.pk_sort == SP_SORT_HOLD ? SP_SORT_FREQ : SP_SORT_RARE; return true;
    case 's': save_now(true, true); return true;
    case 'l': log_toggle(); return true;
    case 'x': clear_all(); return true;
    default: return false;
    }
}

/* The strongest thing kept within a finger of a column of the cloud. */
static void mark_near(int col)
{
    const int n = s.mem_bins;
    int a = (col - 1) * n / s.pw, b = (col + 2) * n / s.pw, best = -1;
    float top = -1e9f;
    for (int k = a < 0 ? 0 : a; k < b && k < n; k++) {
        const float v = lap_cloud_top(&s.cloud, k);
        if (v > top) { top = v; best = k; }
    }
    if (best < 0) return;
    if (top < floor_now() + (float)s.pk_min_over) best = clampi((2 * col + 1) * n / (2 * s.pw), 0, n - 1);   /* only noise: where the finger was */
    s.mk_hz = sp_bin_hz(s.center, span(), n, best);
    if (!s.mk) s.mk = MK_ON;
}

static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return key(LAP_KEY_CHAR, s.keys[k].key);
    if (row >= s.ky) return true;                   /* a dim key: nothing to do now */
    if (row >= s.tab_y && row < s.tab_y + s.tab_h) {
        const int i = lap_ui_tab_hit(col, s.cols, PAGES);
        if (i >= 0) s.page = i;
        return true;
    }
    if (s.lh && col >= s.lx && col < s.lx + s.lw && row >= s.ly && row < s.ly + s.lh) {
        const int r = s.top_row + (row - s.ly) / s.lrow;
        if (r < s.norder) {
            s.sel_row = r;
            s.sel_mine = true;
            s.sel_id = trk.p[s.order[r]].id;
            if (s.page != PAGE_SIGNALS) { s.mk_hz = trk.p[s.order[r]].hz; if (!s.mk) s.mk = MK_ON; s.spot_on = false; }
        }
        return true;
    }
    if (s.page == PAGE_LIVE) {
        const uint32_t sp = span();
        const int n = line_n(), c = col - s.px;
        if (!s.ph || !n || s.h <= 0 || c < 0 || c >= s.pw || row < s.py || row > s.py2 || row == s.read_y) return false;
        const uint64_t hz = s.center - sp / 2u + (uint64_t)sp * (uint64_t)(2 * c + 1) / (uint64_t)(2 * s.pw);
        if (s.mk && row < s.py + s.ph) s.mk_hz = sp_bin_hz(s.center, sp, n, sp_hz_bin(s.center, sp, n, hz));
        else tune_to(hz);                            /* what was tapped goes to the middle */
        return true;
    }
    if (s.ph && s.mem_bins && s.h > 0 && col >= s.px && col < s.px + s.pw && row >= s.py && row <= s.py2) {
        if (s.page == PAGE_SITTING && row < s.py + s.ph) {
            lap_film_spot_t p;
            if (!lap_film_pick(&s.film, s.pw, s.ph, col - s.px, row - s.py, &p)) return true;
            if (p.db < floor_now() + (float)s.pk_min_over) { s.spot_on = false; s.mk = MK_OFF; return true; }
            s.spot = p;
            s.spot_ms = lap_millis();
            s.spot_on = true;
            s.mk_hz = sp_bin_hz(s.center, span(), FILM_BINS, p.bin);
            if (!s.mk) s.mk = MK_ON;
        } else mark_near(col - s.px);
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
    s.fft_cfg=(lap_spectrum_config_t){sizeof(lap_spectrum_config_t),1,512,LAP_SPEC_HANN,4,25};
    lap_caps_t caps;
    memset(&caps, 0, sizeof(caps));
    s.sd_hw = !lap_caps(&caps,sizeof(caps)) && (caps.hardware & LAP_HW_SD);
    s.radio = -1;
    s.gain = LAP_GAIN_AUTO;
    s.center = 433920000u;
    s.hold = s.now_line = true;
    s.looks = 25;
    s.mk_move = MOVE_CELL;
    s.pk_show = 12;
    s.pk_min_over = 10;
    s.pk_merge_khz = 10;
    s.pk_sort = SP_SORT_RARE;
    s.log_every = 30;
    memset(&saved, 0, sizeof(saved));
    const int got = lap_save_read("settings", &saved, sizeof(saved), &saved_schema);
    if (got == (int)sizeof(saved) && saved_schema == SAVE_SCHEMA) apply_saved(&saved);
    else if (got >= (int)SAVED_V2 && saved_schema == 2u) {         /* its hold was the line of now */
        saved.now_line = saved.hold;
        saved.hold = 1;
        apply_saved(&saved);
    } else if (got >= (int)SAVED_V1 && saved_schema == 1u) {          /* from SPECTRE 2: its settings, the new ones at rest */
        saved.span_i = saved.memory = saved.page = 0;
        saved.now_line = 1;
        saved.looks = 25;
        saved.range_db = 0;
        saved.pk_sort = SP_SORT_RARE;
        apply_saved(&saved);
    }
    fill_saved(&saved);
    start_over();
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
    free(s.mem); free(io.trace);
    memset(&s, 0, sizeof(s));
    memset(&io, 0, sizeof(io));
}

LAP_APP(.id = "spectre", .name = "SPECTRE", .sub = "a band, live and over time", .version = "3.1.1",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_MAGENTA, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "  /\\      ", " /  \\  /\\ ", "/    \\/  \\", "----------", " SPECTRE  ", "          " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
