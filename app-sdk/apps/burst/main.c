/* BURST SCOPE: who repeats here, how often, and when each one is due next.
 *
 * The radio picked under RADIO (the LR2021 in the LoRa socket, or an SDR)
 * listens at one frequency; its I/Q, through a channel filter of FILTER's
 * width, is read as a level about every 50 us, timed by the radio's own sample
 * count. Readings over the floor by the threshold are bursts. Bursts close
 * together are one transmission with a frequency of its own (air.c), and
 * lap_due finds the ones that come again. Energy and timing only: nothing is
 * decoded and nothing is sent. Levels are dB relative to the radio's full scale.
 *
 * DUE     a board of the senders, the next one on top, each with a lane: what
 *         came left of NOW, what is expected right of it, misses as crosses.
 * SENDER  the shape of its last transmissions, and how well it keeps time.
 * SCOPE   the level against the threshold, and every burst.
 *
 * Keys: v or tab the next page, arrows or , . the next sender, s start/stop,
 * o options, n note, r radio, t span, c goes on when closed, w save. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "trial_page.h"
#include "lap_last.h"
#include "scope.h"
#include "air.h"
#include "take.h"
#include <math.h>
/* A strip of bursts over a floor line, with the timing bracket under. */
LAP_ICON_PX("....................",
            "....................",
            "...b......b......b..",
            "..bbb....bbb....bbb.",
            "..bbb....bbb....bbb.",
            "..bbb....bbb....bbb.",
            "4444444444444444444.",
            "....................",
            "..e......e..........",
            "..eeeeeeee..........",
            "..e......e..........",
            "....................",
            "....................",
            "....................",
            "....................",
            "....................",
            "....................",
            "....................");

#define READ_PAIRS 2048
#define STRIP_SPAN_US     2000000
#define STRIP_SPAN_MIN_US 2000000
#define STRIP_SPAN_MAX_US 10000000
#define VIEW_MS    250u
/* The level strip: the loudest reading of each 20 ms, the last HIST_N. */
#define HIST_N         512
#define HIST_BUCKET_US 20000
#define PEAK_BUCKET_US 500000
#define SOON_US           2000000       /* a shorter period than this has no countdown */

#define DIM LAP_UI_DIM
#define TXT LAP_UI_TEXT
#define YEL TRIAL_A(LAP_YELLOW | LAP_BRIGHT)
#define GRN TRIAL_A(LAP_GREEN | LAP_BRIGHT)
#define CYN TRIAL_A(LAP_CYAN | LAP_BRIGHT)
#define RED TRIAL_A(LAP_RED | LAP_BRIGHT)
#define MAG TRIAL_A(LAP_MAGENTA | LAP_BRIGHT)

enum { PAGE_DUE, PAGE_SENDER, PAGE_SCOPE, PAGES, PREFS = 1 };
typedef struct { uint32_t hz, filter_hz; int32_t thresh_db, join_ms, span; uint32_t goes_on; } prefs_t;

/* Who came again here the last time, for a band that is still quiet now. */
typedef struct { int32_t off_hz; uint32_t every_us, len_us, count; } last_t;
enum { LASTS = 12 };
static struct {
    trial_t t;
    prefs_t p, saved;
    lap_last_t old;
    uint32_t here, kept;        /* the setting that runs, and the count its table was kept at */
    uint32_t kept_ms;
    float close;                /* how near the loudest came to the trigger, in dB, while nothing set it off */
    int64_t close_us;
    scope_t sc;
    air_t air;
    int16_t iq[2 * READ_PAIRS];
    int blocks;                 /* what the last turn in the background read, and what a block took there */
    uint32_t block_us;
    uint32_t away_ms, frame_ms, was_ms;     /* since when nobody looked; the last frame; when was[] was written */
    bool closed;                /* away: the app was closed, else the panel was dark */
    int slow, quick;            /* frames in a row */
    uint64_t away_got, away_lost;
    char was[56];
    uint32_t view_ms;
    float hist[HIST_N];
    int hist_n;
    int64_t hist_end, strip;    /* when the bar being gathered is over, 0 before the first; strip: how much time TIMELINE shows */
    float hist_max;
    float peak[HIST_N];
    int peak_n;
    int64_t peak_end;
    burst_rhythm_t rh;
    uint32_t len[BURST_LEN_BUCKETS], gap[BURST_GAP_BUCKETS];
    bool ready;
    lap_service_t svc;
    int src;                    /* the radio in use, to see a new pick */
    uint32_t taken;             /* transmissions looked at by take() */
    bool save_next;
    char said[72], file[24];
    uint32_t said_ms;
    lap_decoded_t event;
    /* the page */
    int page, pick;             /* pick: the id of a sender, 0 the first in the list */
    int norder, top, room, order[LAP_DUE_SENDERS];
    int8_t leader[LAP_DUE_SENDERS], parts[LAP_DUE_SENDERS];    /* a sender with several messages in one beat is one line */
    bool wide, small;
    int cols, tab_y, tab_h, ky, kh, nkeys;
    lap_btn_t keys[6];
    char kt[6][16];
    int ly, lh, lrow, lx, lw;
    int64_t dev_place[LAP_DUE_KEPT];
    double dev[LAP_DUE_KEPT];
} s;

static void hist_feed(int got);
static float on_db(void);
static void sort(void);

static void tell(int64_t t_us, float db, const float *turn, bool before, const burst_det_t *d, const burst_t *b)
{
    air_reading(&s.air, t_us, db, turn, before, d, b);
}

static uint32_t setting(void)
{
    const uint32_t k[4] = { s.p.hz, s.p.filter_hz, (uint32_t)s.p.thresh_db, (uint32_t)s.p.join_ms };
    return lap_last_key(k, sizeof(k));
}
static void keep_last(void);
static void start(void)
{
    s.here = setting();
    s.kept = s.air.count; s.kept_ms = lap_millis();     /* what is still in there is from the setting before */
    s.close = -1000;
    /* An SDR samples no faster than the filter needs; the LR2021 has one rate. */
    const uint32_t want = s.p.filter_hz * 5 / 4 > 250000u ? s.p.filter_hz * 5 / 4 : 250000u;
    s.src = s.t.src;
    s.t.on = trial_open(&s.t, s.p.hz, want);
    if (!s.t.on) return;
    s.kept = 0;
    scope_start(&s.sc, s.p.hz, s.t.cfg.rate_hz, s.p.filter_hz, s.p.thresh_db);
    s.sc.tell = tell;
    air_start(&s.air, &s.sc.lvl, (uint32_t)s.p.join_ms * 1000u);
    take_start(s.t.cfg.rate_hz, s.p.hz);
    s.hist_n = s.peak_n = 0;
    s.hist_end = s.peak_end = 0;
    s.view_ms = 0;
    s.taken = 0;
    s.pick = 0;
}
static void stop(void)
{
    keep_last();
    trial_close(&s.t);
    s.t.on = false;
}
/* Each change restarts a running scope with it. */
static void restart(void) { if (s.t.on || s.t.want || s.t.why[0]) { stop(); start(); } }

static const lap_due_sender_t *sender(int place) { return place >= 0 && s.air.due.s[place].id ? &s.air.due.s[place] : NULL; }
static bool gone(int place) { return s.air.s[place].gone && s.air.s[place].id == s.air.due.s[place].id; }
/* The same frequency and the same clock, to what is known of it: one sender that
   sends a series, every message of it a chain of its own. */
static bool same_clock(const lap_due_sender_t *a, const lap_due_sender_t *b)
{
    if (!a->period_us || !b->period_us || fabsf(a->hz - b->hz) > 3000) return false;
    const uint32_t off = a->period_us > b->period_us ? a->period_us - b->period_us : b->period_us - a->period_us, n = a->count < b->count ? a->count : b->count;
    return off <= a->period_us / 50000 + 3 * (a->wander_us + b->wander_us) / (n ? n : 1) + 2;
}
static void group(void)
{
    for (int i = 0; i < LAP_DUE_SENDERS; i++) {
        s.leader[i] = (int8_t)i;
        s.parts[i] = 1;
        const lap_due_sender_t *x = sender(i);
        for (int k = 0; x && k < i; k++) {
            const lap_due_sender_t *y = sender(k);
            if (!y || s.leader[k] != k || !same_clock(x, y)) continue;
            s.leader[i] = (int8_t)k;
            s.parts[k]++;
            break;
        }
    }
}
/* Of its messages, the one that comes next: for a line in the list. */
static int next_part(int lead)
{
    int best = lead;
    int64_t least = INT64_MAX;
    for (int i = 0; s.parts[lead] > 1 && i < LAP_DUE_SENDERS; i++) {
        if (s.leader[i] != lead || !sender(i) || gone(i)) continue;
        const int64_t t = lap_due_next(sender(i), s.air.t, NULL);
        if (t < least) { least = t; best = i; }
    }
    return best;
}
static uint32_t in_all(int lead, bool missed)
{
    uint32_t n = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) if (s.leader[i] == lead && sender(i)) n += missed ? sender(i)->missed : sender(i)->count;
    return n;
}
static int64_t last_of(int lead)
{
    int64_t t = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) if (s.leader[i] == lead && sender(i) && sender(i)->last_us > t) t = sender(i)->last_us;
    return t;
}
static int picked(void)
{
    for (int i = 0; i < s.norder; i++) if (s.air.due.s[s.order[i]].id == s.pick) return i;
    return 0;
}

/* The transmission that just ended, kept as I/Q when it is the picked sender's. */
static void take(void)
{
    if (s.air.count == s.taken) return;
    s.taken = s.air.count;
    const lap_due_sender_t *x = sender(s.air.last);
    if (!x) return;
    const int want = s.pick ? s.pick : s.norder ? s.air.due.s[s.order[0]].id : x->id;
    if (x->id != want) return;
    const int64_t rate = s.t.cfg.rate_hz, first = (s.air.last_us - 20000) * rate / 1000000;
    if (!take_grab(first, (uint32_t)((s.air.last_len_us + 40000) * rate / 1000000), x->id) || !s.save_next) return;
    s.save_next = false;
    take_save(s.file);
}

static void pump(int most)
{
    if (!trial_live(&s.t)) return;
    const uint32_t from = lap_millis();
    for (int k = 0; k < most; k++) {
        if (most < 64 && lap_millis() - from > 3) break;    /* closed: the board gives 4 ms a turn */
        int room = READ_PAIRS;
        int16_t *iq = take_room(&room);     /* straight into the last second of I/Q: no copy */
        const int got = lap_rx_read(s.t.h, iq ? iq : s.iq, room, &s.t.meta);
        if (got <= 0) break;
        const uint64_t before = s.sc.reads;
        if (iq) take_put(got, s.t.meta.first_sample); else iq = s.iq;
        scope_feed(&s.sc, iq, got, s.t.meta.first_sample, (s.t.meta.flags & LAP_IQ_GAP) != 0);
        hist_feed((int)(s.sc.reads - before));
        take();
        s.blocks++;
    }
}

/* ---- words for times ---- */
/* 33.3 ms, 7.000 s, 31.00 s, 2 min 05 s, 1 h 12 min. All of it is counted by the
   receiver's own clock, which is off by tens of parts in a million (an RTL-SDR
   by up to a hundred), so no digit here is worth less than that. */
static void every(uint32_t us, char *out, size_t n)
{
    const unsigned long sec = (us + 500000u) / 1000000u;
    if (us < 1000000u) snprintf(out, n, "%.1f ms", (double)us / 1e3);
    else if (us < 10000000u) snprintf(out, n, "%.3f s", (double)us / 1e6);
    else if (us < 100000000u) snprintf(out, n, "%.2f s", (double)us / 1e6);
    else if (sec < 3600) snprintf(out, n, "%lu min %02lu s", sec / 60, sec % 60);
    else snprintf(out, n, "%lu h %02lu min", sec / 3600, sec / 60 % 60);
}
/* How far a time is from its beat, "50us". The receiver's clock error is the same
   from one beat to the next and drops out of it, but a start is only known to one
   reading: a smaller figure would be the reading's own rounding. */
static void keeps(const lap_due_sender_t *x, char *out, size_t n)
{
    burst_fmt_us(x->wander_us > s.air.reading_us ? x->wander_us : s.air.reading_us, out, n);
}
/* 8 s, 1:23, 2h05; whole seconds that are full, as the countdown has them */
static void left(int64_t us, char *out, size_t n)
{
    const unsigned long sec = us > 0 ? (unsigned long)(us / 1000000) : 0;
    if (sec < 100) snprintf(out, n, "%lu s", sec);
    else if (sec < 3600) snprintf(out, n, "%lu:%02lu", sec / 60, sec % 60);
    else snprintf(out, n, "%luh%02lu", sec / 3600, sec / 60 % 60);
}
/* The frequency on the dial, to 10 kHz: a receiver without a calibration is off by
   some of them at 433 MHz. The offset from the centre has the finer digits, they
   hold from one sender to the other. */
static double mhz(const lap_due_sender_t *x) { return ((double)s.p.hz + (double)x->hz) / 1e6; }
static void khz(const lap_due_sender_t *x, char *out, size_t n) { snprintf(out, n, "%+.1f kHz", (double)x->hz / 1e3); }
static uint8_t ink(const lap_due_sender_t *x)
{
    static const uint8_t C[] = { LAP_CYAN, LAP_YELLOW, LAP_GREEN, LAP_MAGENTA, LAP_WHITE, LAP_BLUE };
    return TRIAL_A(C[(x->id - 1) % 6] | LAP_BRIGHT);
}
#define DULL(a) ((uint8_t)((a) & ~LAP_BRIGHT))

/* ---- a sender that stops coming, once ---- */
static void news(void)
{
    air_watch(&s.air);
    group();
    for (int i = 0; i < s.air.nnews; i++) {
        const air_news_t *w = &s.air.news[i];
        const int lead = s.leader[w->sender];
        const lap_due_sender_t *x = sender(lead);
        if (!x) continue;
        int others = 0;                 /* a series has stopped with its last message, and is back with its first */
        for (int k = 0; k < LAP_DUE_SENDERS; k++) others += k != w->sender && s.leader[k] == lead && sender(k) && !gone(k);
        if (others) continue;
        char e[20];
        every(x->period_us, e, sizeof(e));
        memset(&s.event, 0, sizeof(s.event));
        s.event.kind = LAP_EV_TEXT;
        snprintf(s.event.from, sizeof(s.event.from), "BURST %d", x->id);
        if (w->kind == AIR_GONE)
            snprintf(s.event.text, sizeof(s.event.text), "sender %d stopped: %d missed in a row, every %s at %.2f MHz", x->id, w->missed, e, mhz(x));
        else
            snprintf(s.event.text, sizeof(s.event.text), "sender %d is back, every %s at %.2f MHz", x->id, e, mhz(x));
        lap_emit(&s.event);
        if (!lap_screen_open()) lap_notify(w->kind == AIR_GONE ? "BURST: a sender stopped" : "BURST: a sender is back", s.event.text);
        if (w->kind == AIR_GONE) snprintf(s.said, sizeof(s.said), "sender %d stopped, %d missed in a row", x->id, w->missed);
        else snprintf(s.said, sizeof(s.said), "sender %d is back", x->id);
        s.said_ms = lap_millis();
    }
    s.air.nnews = 0;
}
static void files(void)
{
    const int r = take_work();
    if (r == 2) snprintf(s.said, sizeof(s.said), "saved burst/%s for DISSECT > IMPORT", s.file);
    else if (r < 0) snprintf(s.said, sizeof(s.said), r == LAP_SD_ENOENT || r == LAP_SD_EIO ? "not saved: no SD card" : "not saved: the card said %d", r);
    if (r == 2 || r < 0) s.said_ms = lap_millis();
}
/* While the screen is closed. The board gives LAP_SERVICE_BUDGET_US a turn and says
   what the last one took: as many blocks as fit in four fifths of it. What does not
   fit in the time is counted as lost. */
static void tick(void)
{
    if (lap_screen_open()) return;
    lap_service_stats_t st;
    if (s.blocks && lap_service_stats(&st) == 0) {
        const uint32_t us = st.last_us / (uint32_t)s.blocks + 1;
        s.block_us = us > s.block_us ? us : s.block_us - (s.block_us - us) / 8;
    }
    const uint32_t fit = s.block_us ? LAP_SERVICE_BUDGET_US * 4 / 5 / s.block_us : 4;
    s.blocks = 0;
    pump(fit < 1 ? 1 : fit > 32 ? 32 : (int)fit);
    news();
}
/* Nobody looks: the app is closed, or the panel dark, when the board draws only four
   times a second. Coming back, the page says how much of that time was really heard. */
static void away(bool closed)
{
    s.away_ms = lap_millis() | 1u;
    s.closed = closed;
    s.away_got = s.t.st.delivered;
    s.away_lost = s.t.st.dropped;
}
static void back(void)
{
    const uint32_t ms = lap_millis() - s.away_ms;
    char a[24], b[24];
    s.away_ms = 0;
    if (ms < 10000 || s.t.h <= 0 || s.t.st.delivered < s.away_got || s.t.st.dropped < s.away_lost) return;
    lap_rx_status_t st = s.t.st;
    st.delivered -= s.away_got;
    st.dropped -= s.away_lost;
    if (!st.delivered && !st.dropped) return;
    left((int64_t)ms * 1000, a, sizeof(a));
    snprintf(s.was, sizeof(s.was), "%s for %s: %s", s.closed ? "closed" : "dark", a, lap_rx_lost(b, sizeof(b), &st)[0] ? b : "all of it heard");
    s.was_ms = lap_millis();
}
static void watched(void)
{
    const uint32_t now = lap_millis(), gap = now - s.frame_ms;
    const bool first = !s.frame_ms;
    s.frame_ms = now | 1u;
    if (s.away_ms && s.closed) { back(); s.slow = s.quick = 0; return; }
    if (first) return;
    if (gap < 200) { s.slow = 0; if (s.away_ms && ++s.quick >= 2) back(); return; }
    s.quick = 0;
    if (!s.away_ms && s.t.h > 0 && ++s.slow >= 4) away(false);
}
static void svc_stopped(void) { stop(); }
static void go_on(bool on)
{
    s.p.goes_on = on;
    if (!on) { if (lap_service_running()) lap_service_stop(); return; }
    s.svc = (lap_service_t){ tick, svc_stopped, 50 };
    if (lap_service_start(&s.svc) != LAP_SVC_OK) { s.p.goes_on = 0; snprintf(s.said, sizeof(s.said), "the board does not let it go on"); s.said_ms = lap_millis(); }
}

/* ---- OPTIONS ----------------------------------------------------------- */

/* Places worth timing: fobs and tyre sensors, and the five E-ZPass reader
   channels. The last name is whatever was typed. */
static const double PRESET_MHZ[] = { 315.0, 433.92, 911.5, 914.0, 915.75, 916.5, 919.0 };
static const char *const PRESET_NAME[] = {
    "315 fob/TPMS", "433.92 fob/TPMS", "911.50 toll", "914.00 toll", "915.75 toll",
    "916.50 toll", "919.00 toll", "typed",
};
#define PRESET_N ((int)(sizeof(PRESET_MHZ) / sizeof(PRESET_MHZ[0])))

enum { O_PLACE, O_FREQ, O_FILTER, O_THRESH, O_JOIN, O_CLOSED, O_RADIO };
static double opt_get(int id)
{
    switch (id) {
    case O_PLACE:
        for (int i = 0; i < PRESET_N; i++)
            if ((uint32_t)(PRESET_MHZ[i] * 1e6 + 0.5) == s.p.hz) return i;
        return PRESET_N;
    case O_FREQ: return s.p.hz / 1e6;
    case O_FILTER: return s.p.filter_hz / 1e3;
    case O_JOIN: return s.p.join_ms;
    case O_CLOSED: return s.p.goes_on;
    case O_RADIO: return 0;
    default: return s.p.thresh_db;
    }
}
static void opt_set(int id, double v)
{
    switch (id) {
    case O_PLACE: {
        int i = (int)(v + 0.5);
        if (i < 0 || i >= PRESET_N) i = 0;
        s.p.hz = (uint32_t)(PRESET_MHZ[i] * 1e6 + 0.5);
        break;
    }
    case O_FREQ: s.p.hz = (uint32_t)(v * 1e6 + 0.5); break;
    case O_FILTER: s.p.filter_hz = (uint32_t)(v * 1e3 + 0.5); break;
    case O_JOIN: s.p.join_ms = (int32_t)(v + 0.5); break;
    case O_CLOSED: go_on(v > 0.5); return;
    case O_RADIO: trial_pick_radio(&s.t); return;
    default: s.p.thresh_db = (int32_t)(v + 0.5); break;
    }
    restart();
}
static const char *const CLOSED_NAME[] = { "STOPS", "GOES ON" };
static const lap_opt_t OPT_ROWS[] = {
    { .label = "PLACE", .kind = LAP_OPT_CYCLE, .id = O_PLACE, .names = PRESET_NAME, .n = PRESET_N + 1 },
    { .label = "FREQUENCY", .kind = LAP_OPT_NUMBER, .id = O_FREQ, .lo = 1, .hi = 6000,
      .unit = "MHz, in the radio's reach" },
    { .label = "FILTER", .kind = LAP_OPT_NUMBER, .id = O_FILTER, .lo = 3.5, .hi = 3077,
      .unit = "kHz, up to the radio's rate" },
    { .label = "THRESHOLD", .kind = LAP_OPT_NUMBER, .id = O_THRESH, .lo = 3, .hi = 40,
      .unit = "dB over the floor" },
    { .label = "ONE MESSAGE", .kind = LAP_OPT_NUMBER, .id = O_JOIN, .lo = 1, .hi = 2000,
      .unit = "ms of quiet end it" },
    { .label = "WHEN CLOSED", .kind = LAP_OPT_CYCLE, .id = O_CLOSED, .names = CLOSED_NAME, .n = 2 },
    { .label = "RADIO", .kind = LAP_OPT_ACTION, .id = O_RADIO, .step = LAP_OPT_OPENS },
};
static const lap_opt_list_t OPTIONS = { "BURST", OPT_ROWS, 7, opt_get, opt_set };

/* ---- SCOPE -------------------------------------------------------------- */

/* The level as it came in: the loudest reading in each 20 ms of radio time,
   newest last, so the strip moves only as readings arrive. */
static void hist_feed(int got)
{
    if (got > 0 && s.sc.tt[got - 1] < s.hist_end && s.sc.tt[got - 1] < s.peak_end) {        /* all of it in the bar that is open */
        float most = s.sc.db[0];
        for (int k = 1; k < got; k++) most = s.sc.db[k] > most ? s.sc.db[k] : most;
        if (most > s.hist_max) s.hist_max = most;
        if (most > s.peak[s.peak_n - 1]) s.peak[s.peak_n - 1] = most;
        return;
    }
    for (int k = 0; k < got; k++) {
        const int64_t t = s.sc.tt[k];
        const float db = s.sc.db[k];
        if (t < s.hist_end) {               /* nearly always, and no division */
            if (db > s.hist_max) s.hist_max = db;
            if (t < s.peak_end) { if (db > s.peak[s.peak_n - 1]) s.peak[s.peak_n - 1] = db; continue; }
        }
        if (t >= s.peak_end) {
            if (s.peak_n == HIST_N) memmove(s.peak, s.peak + 1, sizeof(s.peak[0]) * (HIST_N - 1)); else s.peak_n++;
            s.peak[s.peak_n - 1] = db;
            s.peak_end = (t / PEAK_BUCKET_US + 1) * PEAK_BUCKET_US;
        } else if (db > s.peak[s.peak_n - 1]) s.peak[s.peak_n - 1] = db;
        if (t < s.hist_end) continue;
        const int64_t end = (t / HIST_BUCKET_US + 1) * HIST_BUCKET_US;
        if (!s.hist_end) { s.hist_end = end; s.hist_max = db; continue; }
        /* The bucket just closed, then a hole for each one nothing came in. */
        int64_t skip = (end - s.hist_end) / HIST_BUCKET_US - 1;
        if (skip > HIST_N) skip = HIST_N;
        if (skip < 0) skip = 0;
        for (int64_t i = -1; i < skip; i++) {
            if (s.hist_n == HIST_N) memmove(s.hist, s.hist + 1, sizeof(s.hist[0]) * (HIST_N - 1));
            else s.hist_n++;
            s.hist[s.hist_n - 1] = i < 0 ? s.hist_max : -200.0f;
            /* after two seconds, when the floor is known */
            if (i < 0 && !s.air.count && t - s.sc.t_start > 2000000 && s.hist_max - on_db() > s.close) { s.close = s.hist_max - on_db(); s.close_us = t; }
        }
        s.hist_end = end;
        s.hist_max = db;
    }
}

/* What the views share, worked out every VIEW_MS rather than every frame. */
static void derive(void)
{
    burst_rhythm(&s.sc.log, &s.rh);
    burst_hist(&s.sc.log, s.len, s.gap);
    s.strip = STRIP_SPAN_US;                /* eight periods once there is a rhythm */
    if (s.rh.mode_us) {
        s.strip = (int64_t)s.rh.mode_us * 8;
        if (s.strip < STRIP_SPAN_MIN_US) s.strip = STRIP_SPAN_MIN_US;
        if (s.strip > STRIP_SPAN_MAX_US) s.strip = STRIP_SPAN_MAX_US;
    }
}

static float on_db(void)
{
    const burst_det_t *d = &s.sc.det;
    const float margin = d->thresh_db > BURST_SPREADS * d->spread_db ? d->thresh_db : BURST_SPREADS * d->spread_db;
    return d->floor_db + margin;
}

/* The part of the air that never reached the app: the radio gave more than the board could take in. */
static float lost(void)
{
    const double all = (double)s.t.st.delivered + (double)s.t.st.dropped;
    return all > 0 ? (float)((double)s.t.st.dropped / all) : 0;
}
static void lost_text(char *out, size_t n)
{
    lap_rx_lost(out, n, &s.t.st);
}
/* The frequency in large figures and what it is heard with. */
static void glass(int x, int y, int w, int h, bool live)
{
    const int below = trial_freq(x, y, w, h, s.p.hz);
    static char f[12], th[12], rate[12];
    snprintf(f, sizeof(f), "%.1fk", (s.t.on || s.sc.reads ? s.sc.filter_hz : s.p.filter_hz) / 1e3);
    snprintf(th, sizeof(th), "+%d dB", (int)s.p.thresh_db);
    snprintf(rate, sizeof(rate), "%luus", (unsigned long)(s.sc.reads ? burst_level_us(&s.sc.lvl) : SCOPE_READING_US));
    const lap_chip_t left[] = { { "FILTER", true, LAP_CYAN }, { f, true, LAP_CYAN }, { th, true, LAP_YELLOW },
                                { rate, false, LAP_WHITE } };
    const lap_chip_t right[] = { { live ? "LIVE" : s.sc.reads ? "HELD" : "IDLE", live, live ? LAP_GREEN : LAP_WHITE } };
    lap_ui_rail(x, below < y + h ? below : y + h - 1, w, left, w < 44 ? 3 : 4, right, 1);
}

static void level_view(int x, int y, int w, int h)
{
    char right[24];
    snprintf(right, sizeof(right), "floor %.0f dBFS", (double)s.sc.det.floor_db);
    trial_rule(x, y, w, "LEVEL", s.sc.reads ? right : "dBFS", LAP_WHITE | LAP_BRIGHT);
    const int gh = h - 2, gw = w - 6;
    if (gh < 2 || gw < 8) return;
    const float on = on_db();
    float top = on + 8;
    for (int i = s.hist_n - gw * 2; i < s.hist_n; i++) if (i >= 0 && s.hist[i] > top) top = s.hist[i];
    const float lo = floorf(s.sc.det.floor_db - 4), hi = ceilf((top + 2) / 5) * 5;
    /* The threshold as a faint rule the trace rises through. */
    const int thr_row = y + 1 + (int)((hi - on) / (hi - lo) * gh);
    if (thr_row > y && thr_row < y + 1 + gh) lap_hline(x, thr_row, gw, '-', LAP_UI_FAINT);
    trial_braille(x, y + 1, gw, gh, s.hist, s.hist_n, lo, hi, on, TRIAL_A(LAP_CYAN | LAP_BRIGHT),
                  TRIAL_A(LAP_YELLOW | LAP_BRIGHT), true);
    char v[12];
    snprintf(v, sizeof(v), "%.0f", (double)hi);
    lap_put_str(x + gw + 1, y + 1, v, LAP_UI_DIM);
    snprintf(v, sizeof(v), "%.0f", (double)lo);
    lap_put_str(x + gw + 1, y + gh, v, LAP_UI_DIM);
    if (thr_row > y + 1 && thr_row < y + gh) {
        snprintf(v, sizeof(v), "<%+d", (int)s.p.thresh_db);
        lap_put_str(x + gw + 1, thr_row, v, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
    }
    /* NOW, against the same scale. */
    const int ny = y + h - 1;
    if (s.sc.have_now) {
        snprintf(v, sizeof(v), "NOW %4.0f", (double)s.sc.now_db);
        const bool over = s.sc.now_db >= on;
        lap_put_str(x, ny, v, over ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_TEXT);
        float f = (s.sc.now_db - lo) / (hi - lo);
        lap_ui_meter(x + 9, ny, gw - 9, f < 0 ? 0 : f > 1 ? 1 : f, over ? LAP_YELLOW | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT);
        lap_put_str(x + gw + 1, ny, "dBFS", LAP_UI_DIM);
    } else lap_put_str(x, ny, "NOW  no reading yet", LAP_UI_DIM);
}

/* The last span of radio time, a cell a slice: a burst stands one row high,
   two when it is strong, coloured by how far it cleared the floor; older
   than half the strip it dims. */
static void timeline_view(int x, int y, int w)
{
    char span_s[12], right[24];
    burst_fmt_us((uint32_t)s.strip, span_s, sizeof(span_s));
    snprintf(right, sizeof(right), "last %s", span_s);
    trial_rule(x, y, w, "TIMELINE", right, LAP_WHITE | LAP_BRIGHT);
    const int64_t now = s.sc.t_now, t0 = now - s.strip;
    int64_t since = s.sc.t_start;
    if (s.sc.log.n == BURST_RING) {
        const int64_t oldest = burst_log_at(&s.sc.log, s.sc.log.n - 1)->start_us;
        if (oldest > since) since = oldest;
    }
    for (int c = 0; c < w; c++) {
        const int64_t z = t0 + s.strip * (c + 1) / w;
        lap_put_cell(x + c, y + 2, s.sc.reads && z > since ? '_' : ' ', TRIAL_A(LAP_CYAN));
    }
    for (int k = s.sc.log.n - 1; k >= 0; k--) {          /* oldest first, newest on top */
        const burst_t *b = burst_log_at(&s.sc.log, k);
        const int64_t a = b->start_us, e = b->start_us + b->len_us;
        if (e <= t0 || a >= now) continue;
        int c0 = (int)((a - t0) * w / s.strip), c1 = (int)((e - 1 - t0) * w / s.strip);
        if (c0 < 0) c0 = 0;
        if (c1 >= w) c1 = w - 1;
        const float over = b->peak_db - b->floor_db;
        uint8_t ink = trial_ramp(over);
        if (now - a > s.strip / 2) ink &= (uint8_t)~LAP_BRIGHT;
        for (int c = c0; c <= c1; c++) {
            lap_put_cell(x + c, y + 2, '|', ink);
            lap_put_cell(x + c, y + 1, over >= 16 ? '|' : '.', ink);
        }
    }
    /* The ruler: quarters of the span back from now. */
    for (int q = 0; q <= 4; q++) {
        const int c = q == 4 ? w - 1 : q * (w - 1) / 4;
        lap_put_cell(x + c, y + 3, '\'', LAP_UI_FAINT);
    }
    char l[16];
    burst_fmt_us((uint32_t)s.strip, span_s, sizeof(span_s));
    snprintf(l, sizeof(l), "-%s", span_s);
    lap_put_str(x + 1, y + 3, l, LAP_UI_DIM);
    burst_fmt_us((uint32_t)(s.strip / 2), span_s, sizeof(span_s));
    snprintf(l, sizeof(l), "-%s", span_s);
    lap_put_str(x + (w - 1) / 2 - (int)strlen(l) / 2, y + 3, l, LAP_UI_DIM);
    lap_put_str(x + w - 4, y + 3, "now", LAP_UI_DIM);
}

/* The loudest reading of each half second, the last minutes at a glance. */
static void minutes_view(int x, int y, int w, int h)
{
    char t[24], a[16];
    const int gw = w - 6;
    left((int64_t)gw * 2 * PEAK_BUCKET_US, a, sizeof(a));
    snprintf(t, sizeof(t), "last %s", a);
    trial_rule(x, y, w, "PEAKS", t, LAP_WHITE | LAP_BRIGHT);
    const float on = on_db();
    float hi = on + 8;
    for (int i = 0; i < s.peak_n; i++) if (s.peak[i] > hi) hi = s.peak[i];
    const float lo = s.sc.det.floor_db - 2;
    trial_braille(x, y + 1, gw, h - 1, s.peak, s.peak_n, lo, hi + 1, on, TRIAL_A(LAP_CYAN), YEL, false);
    snprintf(t, sizeof(t), "%.0f", (double)hi);
    lap_put_str(x + gw + 1, y + 1, t, DIM);
    if (h > 2) { snprintf(t, sizeof(t), "%.0f", (double)lo); lap_put_str(x + gw + 1, y + h - 1, t, DIM); }
}

/* One histogram: a row a bucket, ticks to its count, the commonest in
   VALUE ink. */
static void hist_view(int x, int y, int w, const char *title, const uint32_t *n, int buckets,
                      const char *(*label)(int))
{
    uint32_t most = 0;
    for (int i = 0; i < buckets; i++) if (n[i] > most) most = n[i];
    trial_rule(x, y, w, title, NULL, LAP_WHITE | LAP_BRIGHT);
    const int bar = w - 10;
    for (int i = 0; i < buckets; i++) {
        /* The readout's short labels in full units: "3m" is 3 ms, and the
           last row, ">", is over the one before it (">.1s", ">3s"). */
        char lb[8];
        const char *l = label(i);
        const size_t ln = strlen(l);
        if (ln == 1 && l[0] == '>' && i) snprintf(lb, sizeof(lb), ">%s", label(i - 1));
        else snprintf(lb, sizeof(lb), "%s%s", l, ln && l[ln - 1] == 'm' ? "s" : "");
        lap_put_str(x + 5 - (int)strlen(lb), y + 1 + i, lb, LAP_UI_DIM);
        int fill = most ? (int)((n[i] * (uint32_t)bar + most - 1) / most) : 0;
        if (n[i] && fill < 1) fill = 1;
        const uint8_t ink = n[i] == most && most ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : TRIAL_A(LAP_GREEN | LAP_BRIGHT);
        trial_ticks(x + 6, y + 1 + i, bar, fill, ink, '|');
        char c[8];
        snprintf(c, sizeof(c), "%3lu", (unsigned long)(n[i] > 999 ? 999 : n[i]));
        lap_put_str(x + w - 3, y + 1 + i, n[i] ? c : "  .", n[i] ? LAP_UI_TEXT : LAP_UI_FAINT);
    }
}

static void hists_view(int x, int y, int w)
{
    const int half = (w - 2) / 2;
    hist_view(x, y, half, "LENGTH", s.len, BURST_LEN_BUCKETS, burst_len_label);
    hist_view(x + half + 2, y, w - half - 2, "GAP", s.gap, BURST_GAP_BUCKETS, burst_gap_label);
}

/* The rhythm in big figures, and one period of it drawn to scale. */
static void rhythm_view(int x, int y, int w)
{
    trial_rule(x, y, w, "RHYTHM", s.rh.mode_us ? "every" : NULL, LAP_WHITE | LAP_BRIGHT);
    if (!s.rh.mode_us) {
        lap_put_str(x, y + 2, "EVERY  --", TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
        lap_put_str(x, y + 3, s.sc.log.count ? "too few bursts in a row yet" : "no burst yet", LAP_UI_DIM);
        lap_put_str(x, y + 4, "a steady sender shows its period here", LAP_UI_FAINT);
        return;
    }
    const uint32_t us = s.rh.mode_us;
    char big[12], unit[4];
    if (us < 1000) { snprintf(big, sizeof(big), "%lu", (unsigned long)us); strcpy(unit, "us"); }
    else if (us < 1000000) { snprintf(big, sizeof(big), us < 100000 ? "%.1f" : "%.0f", us / 1000.0); strcpy(unit, "ms"); }
    else { snprintf(big, sizeof(big), "%.2f", us / 1e6); strcpy(unit, "s"); }
    const int bw = trial_big(x, y + 1, big, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
    lap_put_str(x + bw, y + 5, unit, TRIAL_A(LAP_YELLOW));
    const int tx = x + bw + 4;
    char l[40], len_s[12];
    burst_fmt_us(s.rh.median_len_us, len_s, sizeof(len_s));
    const int duty = (int)(100.0 * s.rh.median_len_us / us + 0.5);
    if (tx + 12 < x + w) {
        snprintf(l, sizeof(l), "%d of %d fit", s.rh.period_hits, s.rh.intervals);
        lap_put_str(tx, y + 1, l, s.rh.period_hits * 4 >= s.rh.intervals * 3 ? TRIAL_A(LAP_GREEN | LAP_BRIGHT) : LAP_UI_TEXT);
        snprintf(l, sizeof(l), "LEN  ~%s", len_s);
        lap_put_str(tx, y + 2, l, LAP_UI_TEXT);
        snprintf(l, sizeof(l), "DUTY %d%%", duty > 100 ? 100 : duty);
        lap_put_str(tx, y + 3, l, LAP_UI_TEXT);
        snprintf(l, sizeof(l), "ALL  %lu", (unsigned long)s.sc.log.count);
        lap_put_str(tx, y + 4, l, LAP_UI_DIM);
    }
    /* Three periods: on for the length, off for the rest. */
    const int wy = y + 7, pc = w / 3;
    int on = pc > 2 ? (int)((int64_t)pc * s.rh.median_len_us / us + 0.5) : 1;
    if (on < 1) on = 1;
    if (on > pc - 2) on = pc - 2;
    for (int p = 0; p < 3; p++) {
        const int a = x + p * pc + 1;
        for (int c = 0; c < pc; c++) {
            const bool high = c >= 1 && c <= on;
            const bool edge = c == 0 || c == on + 1;
            lap_put_cell(a + c - 1, wy - 1, high ? '-' : edge ? '.' : ' ', TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
            lap_put_cell(a + c - 1, wy, edge ? '|' : high ? ' ' : '_', edge ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : TRIAL_A(LAP_CYAN));
        }
    }
}

/* The newest bursts, newest on top: how long ago, how long, how strong and
   how far over the floor. */
static void newest_view(int x, int y, int w, int h)
{
    trial_rule(x, y, w, "NEWEST", "len  peak  over", LAP_WHITE | LAP_BRIGHT);
    if (!s.sc.log.n) {
        lap_put_str(x + 1, y + 2, "nothing over the floor yet", LAP_UI_DIM);
        return;
    }
    for (int k = 0; k < h - 1 && k < s.sc.log.n; k++) {
        const burst_t *b = burst_log_at(&s.sc.log, k);
        char ago[12], len_s[12], l[48];
        burst_fmt_us((uint32_t)(s.sc.t_now - b->start_us > 0 ? s.sc.t_now - b->start_us : 0), ago, sizeof(ago));
        burst_fmt_us(b->len_us, len_s, sizeof(len_s));
        const float over = b->peak_db - b->floor_db;
        snprintf(l, sizeof(l), "-%-7s %7s %4.0f %+3.0f", ago, len_s, (double)b->peak_db, (double)over);
        const uint8_t ink = k == 0 ? LAP_UI_TEXT : k < 4 ? LAP_UI_DIM : LAP_UI_FAINT;
        lap_put_str(x, y + 1 + k, l, ink);
        if (b->cut) lap_put_cell(x + 8, y + 1 + k, '~', TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
        const int bx = x + (int)strlen(l) + 1, bw = x + w - bx;
        if (bw >= 4) {
            int fill = (int)(over / 40.0f * bw + 0.5f);
            if (fill > bw) fill = bw;
            if (fill < 1) fill = 1;
            uint8_t bi = trial_ramp(over);
            if (k >= 4) bi &= (uint8_t)~LAP_BRIGHT;
            trial_ticks(bx, y + 1 + k, bw, fill, bi, '=');
        }
    }
}

/* Before the first run: the three kinds of sender it was made for, each in
   its own ink, and a pulse train under them. Eleven rows. */
static void idle_art(int x, int y, int w)
{
    static const char *const FOB[] = { ".------.", "| o  o |", "|  ==  |", "'--.---'", "KEY FOB ", "315/433 " };
    static const char *const TYRE[] = { "  .---.  ", " / .-. \\ ", "| ( o ) |", " \\ '-' / ", "   TYRE  ", " 315/433 " };
    static const char *const GATE[] = { " ___|___ ", "[_TOLL_] ", "  |   |  ", "  |   |  ", " READER  ", " 911-919 " };
    static const uint8_t INK[3] = { TRIAL_A(LAP_CYAN | LAP_BRIGHT), TRIAL_A(LAP_WHITE | LAP_BRIGHT), TRIAL_A(LAP_GREEN | LAP_BRIGHT) };
    trial_rule(x, y, w, "WHAT IT TIMES", NULL, LAP_WHITE | LAP_BRIGHT);
    const char *const *art[3] = { FOB, TYRE, GATE };
    const int aw = 30, ax = x + (w > aw ? (w - aw) / 2 : 0);
    for (int o = 0; o < 3; o++)
        for (int r = 0; r < 6; r++)
            lap_put_str(ax + o * 11 - (o ? 1 : 0), y + 2 + r, art[o][r],
                        r < 4 ? INK[o] : r == 4 ? LAP_UI_TEXT : TRIAL_A(LAP_YELLOW));
    /* What a sender looks like here: drawn, not heard. */
    for (int c = 0; c < w; c++) {
        const int p = c % 12;
        lap_put_cell(x + c, y + 9, p == 2 || p == 5 ? '.' : p > 2 && p < 5 ? '-' : ' ', TRIAL_A(LAP_YELLOW));
        lap_put_cell(x + c, y + 10, p == 2 || p == 5 ? '|' : p > 2 && p < 5 ? ' ' : '_', TRIAL_A(LAP_CYAN));
    }
}

/* Nothing to listen with: every radio the board knows, and what is wrong with it. */
static void radios_view(int x, int y, int w, int h)
{
    trial_rule(x, y, w, "RADIOS", NULL, LAP_WHITE | LAP_BRIGHT);
    int yy = y + 2;
    for (int i = 0; i < s.t.nradios && yy < y + h; i++) {
        const lap_radio_info_t *r = &s.t.radios[i];
        lap_put_str(x + 1, yy, r->name, trial_usable(r) ? GRN : TXT);
        lap_put_str(x + 14, yy, trial_usable(r) ? "free" : r->why[0] ? r->why : !r->present ? "not there" : r->busy ? "in use by something else" : "gives no I/Q", trial_usable(r) ? GRN : YEL);
        yy += 2;
    }
    if (!s.t.nradios) trial_wrap(x + 1, yy, w - 2, y + h - yy, "none found: an LR2021 goes into the LoRa socket, an RTL-SDR or HackRF into USB", YEL);
}
static void page_scope(trial_rect_t in)
{
    int x, y, w, h;
    trial_flow_t f;
    if (!s.sc.reads) {
        if (s.t.on) return;
        const int rh = in.h >= 26 && !s.wide ? 4 + 2 * (s.t.nradios ? s.t.nradios : 1) : in.h, aw = in.w / 2;
        radios_view(in.x, in.y, s.wide ? aw - 1 : in.w, rh);
        if (s.wide) idle_art(in.x + aw + 1, in.y, in.w - aw - 1);
        else if (in.h - rh >= 12) idle_art(in.x, in.y + rh, in.w);
        return;
    }
    const bool live = s.t.on && s.t.run_ms;
    trial_flow_init(&f, in, 37);
    if (f.cols > 1) {
        if (trial_flow_take(&f, 6, &x, &y, &w)) glass(x, y, w, 6, live);
        if (trial_flow_rest(&f, 7, &x, &y, &w, &h)) level_view(x, y, w, h);
    } else {
        /* the frequency, the level, the last seconds, the lengths and the rhythm always; then the newest, and the
           peaks of the last minutes where there is room for them too */
        const int must = 5 + 2 + BURST_GAP_BUCKETS + 9 + 6;
        if (in.h - must >= 8 + 8 && trial_flow_take(&f, 7, &x, &y, &w)) glass(x, y, w, 7, live);
        const int lh = in.h < 30 ? 7 : in.h - f.y + in.y - must > 16 ? 14 : 9;
        if (trial_flow_take(&f, lh, &x, &y, &w)) level_view(x, y, w, lh);
    }
    if (trial_flow_take(&f, 4, &x, &y, &w)) timeline_view(x, y, w);
    if (trial_flow_take(&f, 1 + BURST_GAP_BUCKETS, &x, &y, &w)) hists_view(x, y, w);
    if (trial_flow_take(&f, 8, &x, &y, &w)) rhythm_view(x, y, w);
    if ((f.cols > 1 || in.y + in.h - f.y > 12) && trial_flow_take(&f, 5, &x, &y, &w)) minutes_view(x, y, w, 5);
    if (trial_flow_rest(&f, 3, &x, &y, &w, &h)) newest_view(x, y, w, h);
}

/* ---- DUE ---------------------------------------------------------------- */

/* The next one on top, then the ones without a period, the last heard first,
   then those that stopped. */
static int64_t place_in_list(int i)
{
    const lap_due_sender_t *x = &s.air.due.s[i];
    const int64_t hour = 3600000000LL, ago = s.air.t - x->last_us;
    if (gone(next_part(i))) return 2000 * hour + ago;
    if (!x->period_us) return 1000 * hour + ago - (x->count > 1 ? 500 * hour : 0);
    return lap_due_next(sender(next_part(i)), s.air.t, NULL) - s.air.t + (x->period_us < SOON_US ? 100 * hour : 0);
}
static void sort(void)
{
    group();
    s.norder = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) {
        if (!sender(i) || s.leader[i] != i) continue;
        int k = s.norder++;
        for (; k > 0 && place_in_list(s.order[k-1]) > place_in_list(i); k--) s.order[k] = s.order[k-1];
        s.order[k] = i;
    }
}
/* The table goes with the frequency, filter and trigger it was found with. */
static void keep_last(void)
{
    last_t r[LASTS];
    int n = 0;
    s.kept_ms = lap_millis();
    if (s.air.t0 < 0 || s.air.count == s.kept) return;
    sort();
    for (int i = 0; i < s.norder && n < LASTS; i++) {
        const lap_due_sender_t *x = sender(s.order[i]);
        r[n++] = (last_t){ (int32_t)x->hz, x->period_us, (uint32_t)x->len_us, in_all(s.order[i], false) };
    }
    s.kept = s.air.count;
    lap_last_keep(&s.old, "last", s.here, r, sizeof(r[0]), n);
}
/* Nothing has come yet: how near it was, and who was here the last time. */
static int quiet_view(int x, int y, int w, int h)
{
    char t[72], a[24], f[16];
    int n;
    const int end = y + h;
    if (s.close > -200 && y < end) {
        left(s.air.t - s.close_us, a, sizeof(a));
        snprintf(t, sizeof(t), w < 56 ? "loudest %.1f dB below, %s ago" : "the loudest came to %.1f dB below the trigger, %s ago", (double)(s.close < 0 ? -s.close : 0), a);
        lap_put_str(x, y++, t, TXT);
        /* the way to the trigger: full is where a burst begins */
        const int bw = w - 9;
        const float from = -s.p.thresh_db;
        const int lit = (int)((s.close - from) / -from * bw);
        for (int i = 0; i < bw && y < end; i++) lap_put_cell(x + i, y, i < lit ? '=' : '.', i < lit ? GRN : LAP_UI_FAINT);
        if (y < end) lap_put_str(x + bw, y, "| TRIGGER", YEL);
        y += 2;
    }
    const last_t *r = lap_last_rows(&s.old, s.here, sizeof(last_t), &n);
    if (end - y < 2) return y;
    trial_rule(x, y, w, r ? lap_last_title(&s.old, s.here, t, sizeof(t)) : "LAST TIME HERE", NULL, LAP_WHITE);
    y++;
    if (!r) { lap_put_str(x, y, "nothing kept from this setting yet", DIM); return y + 1; }
    const bool two = w < 52 && end - y >= 3 * n;             /* room for the length on a line of its own */
    for (int i = 0; i < n && y < end; i++, y++) {
        snprintf(f, sizeof(f), "%+.1f kHz", (double)r[i].off_hz / 1e3);
        lap_put_str(x, y, f, DIM);
        if (r[i].every_us) { every(r[i].every_us, a, sizeof(a)); snprintf(t, sizeof(t), "every %s", a); } else snprintf(t, sizeof(t), "now and then");
        lap_put_str(x + 13, y, t, DIM);
        snprintf(t, sizeof(t), "%lux", (unsigned long)r[i].count);
        lap_put_str(x + w - (int)strlen(t), y, t, DIM);
        if (w >= 52) { burst_fmt_us(r[i].len_us, a, sizeof(a)); snprintf(t, sizeof(t), "%s long", a); lap_put_str(x + 32, y, t, DIM); }
        if (two) { burst_fmt_us(r[i].len_us, a, sizeof(a)); snprintf(t, sizeof(t), "%s long", a); lap_put_str(x + 13, y + 1, t, DIM); y += 2; }
    }
    return y;
}
/* How much time the lanes show, and where NOW stands in it: 0.62 of the way. */
#define NOW_AT 0.62f
static const int64_t SPANS[] = { 0, 60, 300, 1800, 10800 };
static int64_t lanes_span(void)
{
    if (s.p.span) return SPANS[s.p.span] * 1000000;
    int64_t most = 0;
    for (int i = 0; i < s.norder; i++) {
        const lap_due_sender_t *x = sender(s.order[i]);
        int64_t p = x->period_us ? x->period_us : x->hi_us;
        if (!p && (x->n == 2 || x->n == 3)) p = lap_due_at(x, 0) - lap_due_at(x, 1);
        if (!gone(next_part(s.order[i])) && p > most) most = p;
    }
    int64_t v = most ? most * 7 / 2 : (s.air.t - s.air.t0) * 100 / 62;
    if (v < 20000000) v = most && most < SOON_US ? 6000000 : 20000000;
    return v > 10800000000LL ? 10800000000LL : v;
}
static int col_of(int64_t dt, int64_t span, int w)      /* half columns, dt beside now */
{
    const float f = NOW_AT + (float)(int32_t)(dt / 1000) / (float)(int32_t)(span / 1000);
    return (int)floorf(f * (float)(2 * w));
}
/* One message's marks: the columns it came in and is expected in, its misses. */
static void lane_of(int place, uint8_t *was, uint8_t *will, int cx, int y, int w, int h, int64_t span)
{
    const lap_due_sender_t *x = sender(place);
    const int64_t now = s.air.t;
    const int nc = col_of(0, span, w) / 2;
    const uint8_t a = ink(x);
    const bool lost = gone(place);
    for (unsigned b = 0; b < LAP_DUE_KEPT; b++) {
        const int64_t t = lap_due_at(x, b);
        if (t < 0) break;
        const int c = col_of(t - now, span, w);
        if (c >= 0 && c < 2 * nc) was[c/2] = 0xFF;
        if (!x->period_us || !b) continue;
        const int64_t gap = lap_due_at(x, b - 1) - t;           /* the places in it that stayed empty */
        const int m = (int)((gap + x->period_us / 2) / x->period_us);
        for (int k = 1; k < m && k < 60; k++) {
            const int e = col_of(t + k * (int64_t)x->period_us - now, span, w) / 2;
            if (e >= 0 && e < nc && !was[e]) lap_put_cell(cx + e, y + h - 1, 'x', RED);
        }
    }
    if (x->period_us) {
        int missed;
        int64_t t = lap_due_next(x, now, &missed);
        for (int k = missed > 200 ? missed - 200 : 1; k <= missed; k++) {
            const int e = col_of(x->last_us + k * (int64_t)x->period_us - now, span, w) / 2;
            if (e >= 0 && e < nc && !was[e]) lap_put_cell(cx + e, y + h - 1, 'x', RED);
        }
        for (int k = 0; !lost && k < 256; k++, t += x->period_us) {
            int c = col_of(t - now, span, w);
            if (c >= 2 * w) break;
            if (c < 2 * nc + 2) c = 2 * nc + 2;                  /* due any moment: it waits beside NOW */
            will[c/2] |= c & 1 ? 0x28 : 0x05;
        }
    } else if (x->hi_us) {
        int a0 = col_of(x->last_us + x->lo_us - now, span, w) / 2, a1 = col_of(x->last_us + x->hi_us - now, span, w) / 2;
        for (int c = a0 <= nc ? nc + 1 : a0; c <= a1 && c < w; c++) lap_put_cell(cx + c, y + h - 1, '=', DULL(a));
    } else if (x->n == 2 || x->n == 3) {
        const int c = col_of(2 * x->last_us - lap_due_at(x, 1) - now, span, w) / 2;
        if (c > nc && c < w) lap_put_cell(cx + c, y + h - 1, '?', a);
    }
}
static void lane(int lead, int cx, int y, int w, int h, int64_t span)
{
    static uint8_t was[256], will[256];
    if (w > 256) w = 256;
    memset(was, 0, sizeof(was));
    memset(will, 0, sizeof(will));
    /* dots where it was listened, nothing before that */
    const int c0 = col_of(s.air.t0 - s.air.t, span, w) / 2, nc = col_of(0, span, w) / 2;
    for (int c = c0 < 0 ? 0 : c0; c < nc && c < w; c++) lap_put_cell(cx + c, y + h - 1, LAP_BRAILLE(0xC0), DULL(DIM));
    for (int i = 0; i < LAP_DUE_SENDERS; i++) if (sender(i) && s.leader[i] == lead) lane_of(i, was, will, cx, y, w, h, span);
    const uint8_t a = ink(sender(lead));
    const bool lost = gone(next_part(lead));
    for (int r = 0; r < h; r++) {
        for (int c = 0; c < w; c++) {
            if (was[c]) lap_put_cell(cx + c, y + r, LAP_BRAILLE(was[c]), lost ? DULL(a) : a);
            else if (will[c]) lap_put_cell(cx + c, y + r, LAP_BRAILLE(will[c]), DULL(a));
        }
        if (nc >= 0 && nc < w) lap_put_cell(cx + nc, y + r, '|', TRIAL_A(LAP_WHITE | LAP_BRIGHT));
    }
}
static void axis(int x, int y, int w, int64_t span)
{
    static const int STEP[] = { 1, 2, 5, 10, 20, 30, 60, 120, 300, 600, 1200, 1800, 3600, 7200 };
    int step = 7200;
    for (int i = 0; i < 14; i++) if (STEP[i] * 1000000LL * w >= 9 * span) { step = STEP[i]; break; }
    const int nc = col_of(0, span, w) / 2;
    lap_hline(x, y, w, '-', LAP_UI_FAINT);
    for (int k = -60; k <= 60; k++) {
        const int c = col_of(k * (int64_t)step * 1000000, span, w) / 2;
        char t[12];
        if (!k) snprintf(t, sizeof(t), "NOW");
        else if (step < 60) snprintf(t, sizeof(t), "%+ds", k * step);
        else if (step < 3600) snprintf(t, sizeof(t), "%+dm", k * step / 60);
        else snprintf(t, sizeof(t), "%+dh", k * step / 3600);
        const int n = (int)strlen(t), at = c - n / 2;
        if (at < 0 || at + n > w || (k && abs(c - nc) < 5)) continue;
        lap_put_str(x + at, y, t, k ? DIM : TRIAL_A(LAP_WHITE | LAP_BRIGHT));
    }
}
/* What is known about when it comes, in a few words. */
static uint8_t when(const lap_due_sender_t *x, int place, char *out, size_t n)
{
    char a[20], b[20];
    const int64_t now = s.air.t, ago = now - x->last_us;
    if (gone(place)) { left(ago, a, sizeof(a)); snprintf(out, n, "silent for %s", a); return RED; }
    if (x->period_us) {
        if (x->period_us < SOON_US) { snprintf(out, n, "all the time"); return ink(x); }
        int missed;
        const int64_t in = lap_due_next(x, now, &missed) - now;
        if (in < 1000000) { snprintf(out, n, "now"); return TRIAL_A(LAP_WHITE | LAP_BRIGHT); }
        left(in, a, sizeof(a));
        if (missed) snprintf(out, n, "missed %d, in %s", missed, a); else snprintf(out, n, "in %s", a);
        return missed ? RED : ink(x);
    }
    if (x->hi_us) {
        left(x->last_us + x->lo_us - now, a, sizeof(a));
        left(x->last_us + x->hi_us - now, b, sizeof(b));
        if (now > x->last_us + x->hi_us) snprintf(out, n, "later than usual"); else snprintf(out, n, "in %s to %s", a, b);
        return DULL(ink(x));
    }
    left(ago, a, sizeof(a));
    snprintf(out, n, "%s ago", a);
    return DIM;
}
static void row(int i, int x, int y, int w, int h, int64_t span)
{
    const int place = s.order[i];
    const lap_due_sender_t *d = sender(place);
    char t[80], f[16], e[24];
    const int parts = s.parts[place];
    const uint8_t a = ink(d);
    khz(d, f, sizeof(f));
    if (parts > 1) snprintf(e, sizeof(e), "%d parts", parts); else burst_fmt_us((uint32_t)d->len_us, e, sizeof(e));
    snprintf(t, sizeof(t), "%d", d->id);
    lap_put_cell(x, y, i == picked() ? '>' : ' ', TRIAL_A(LAP_WHITE | LAP_BRIGHT));
    lap_put_str(x + 1, y, t, a);
    int at = x + 4;
    lap_put_str(at, y, f, TXT);
    at += (int)strlen(f) + 1;
    lap_put_str(at, y, e, DIM);
    at += (int)strlen(e) + 1;
    if (d->period_us) { char p[20]; every(d->period_us, p, sizeof(p)); snprintf(t, sizeof(t), "every %s", p); }
    else if (d->hi_us) { snprintf(t, sizeof(t), "every %.0f to %.0f s", (double)d->lo_us / 1e6, (double)d->hi_us / 1e6); }
    else snprintf(t, sizeof(t), d->count == 1 ? "came once" : "came %lu times", (unsigned long)d->count);
    char u[40];
    const uint8_t ua = when(sender(next_part(place)), next_part(place), u, sizeof(u));
    const int ux = x + w - (int)strlen(u);
    if (at + (int)strlen(t) + 1 < ux) lap_put_str(at + 1, y, t, d->period_us ? a : DIM);
    lap_put_str(ux, y, u, ua);
    lane(place, x, y + 1, w, h - 1, span);
}
/* The next one, or how far it has come with finding out who comes again. */
static void next_view(int x, int y, int w, int h)
{
    const int lead = s.norder ? s.order[0] : 0, part = next_part(lead);
    const lap_due_sender_t *d = s.norder ? sender(lead) : NULL;
    char t[80], a[24], f[16];
    const int64_t now = s.air.t;
    const bool big = h >= 9;
    int yy = y + 1;
    if (d && d->period_us >= SOON_US && !gone(part)) {
        trial_rule(x, y, w, "NEXT", s.t.on ? NULL : "held", LAP_WHITE | LAP_BRIGHT);
        int64_t in = lap_due_next(sender(part), now, NULL) - now;
        if (in < 0) in = 0;
        const unsigned long sec = (unsigned long)(in / 1000000);
        int bx = x + 1;
        if (big) {
            if (sec >= 60) { snprintf(t, sizeof(t), "%lu", sec / 60); bx += trial_big(bx, yy, t, ink(d)); lap_put_str(bx, yy + 4, "min", DIM); bx += 4; }
            if (sec < 10) snprintf(t, sizeof(t), "%.1f", (double)in / 1e6); else snprintf(t, sizeof(t), sec >= 60 ? "%02lu" : "%lu", sec % 60);
            bx += trial_big(bx, yy, t, ink(d));
            lap_put_str(bx, yy + 4, "s", DIM);
            bx += 4;
        } else { left(in, t, sizeof(t)); lap_put_str(bx, yy, t, ink(d)); bx += (int)strlen(t) + 2; }
        /* beside the figures when there is the room, under them in a narrow column */
        int tx = bx, ty = yy, tw = x + w - bx;
        if (big && tw < 27) { tx = x + 1; ty = yy + 6; tw = w - 1; }
        khz(d, f, sizeof(f));
        snprintf(t, sizeof(t), "sender %d, %.2f MHz", d->id, mhz(d));
        lap_put_str(tx, ty++, t, TXT);
        every(d->period_us, a, sizeof(a));
        if (s.parts[lead] > 1) snprintf(t, sizeof(t), "%d parts every %s", s.parts[lead], a); else snprintf(t, sizeof(t), "every %s", a);
        if (ty < y + h) lap_put_str(tx, ty++, t, ink(d));
        snprintf(t, sizeof(t), "%lu heard, %lu missed", (unsigned long)in_all(lead, false), (unsigned long)in_all(lead, true));
        if (ty < y + h) lap_put_str(tx, ty++, t, in_all(lead, true) ? YEL : GRN);
        keeps(d, a, sizeof(a));
        snprintf(t, sizeof(t), "keeps time within %s", a);
        if (ty < y + h) lap_put_str(tx, ty++, t, DIM);
        left(now - last_of(lead), a, sizeof(a));
        snprintf(t, sizeof(t), "last one %s ago", a);
        if (ty < y + h) lap_put_str(tx, ty++, t, DIM);
        return;
    }
    trial_rule(x, y, w, "WHO COMES AGAIN", s.t.on ? NULL : "held", LAP_WHITE | LAP_BRIGHT);
    left(now - s.air.t0, a, sizeof(a));
    if (!d) {
        if (big) {
            const unsigned long sec = (unsigned long)((now - s.air.t0) / 1000000);
            snprintf(t, sizeof(t), "%lu", sec);
            const int bw = trial_big(x + 1, yy, t, GRN);
            lap_put_str(x + 1 + bw, yy + 4, "s of quiet", DIM);
            yy += 6;
        }
        snprintf(t, sizeof(t), "nothing over the threshold in %s", a);
        lap_put_str(x + 1, yy++, t, TXT);
        yy += trial_wrap(x + 1, yy, w - 2, y + h - yy, "a sender that comes more often than that would be here", DIM);
        return;
    }
    if (d->period_us) {                 /* only fast ones, or only silent ones */
        every(d->period_us, a, sizeof(a));
        if (gone(part)) snprintf(t, sizeof(t), "all %d that kept time have stopped", s.norder);
        else snprintf(t, sizeof(t), "sender %d never pauses, every %s", d->id, a);
        lap_put_str(x + 1, yy++, t, gone(part) ? RED : ink(d));
        snprintf(t, sizeof(t), "%lu heard, %lu missed", (unsigned long)d->count, (unsigned long)d->missed);
        lap_put_str(x + 1, yy, t, DIM);
        return;
    }
    khz(d, f, sizeof(f));
    if (big) {
        /* four times make a period: those it has, and the ones it still needs */
        for (int i = 0; i < 4; i++) {
            const bool has = (int)d->count > i;
            lap_box(x + 1 + i * 6, yy, 5, 3, NULL, has ? ink(d) : LAP_UI_FAINT);
            if (has) lap_fill(x + 2 + i * 6, yy + 1, 3, 1, LAP_BLOCK, ink(d));
        }
        if (d->count > 4) { snprintf(t, sizeof(t), "+%lu", (unsigned long)d->count - 4); lap_put_str(x + 26, yy + 1, t, ink(d)); }
        yy += 4;
    }
    const uint32_t last = d->n > 1 ? (uint32_t)(lap_due_at(d, 0) - lap_due_at(d, 1) > UINT32_MAX ? UINT32_MAX : lap_due_at(d, 0) - lap_due_at(d, 1)) : 0;
    every(last, a, sizeof(a));
    if (d->count == 1) {
        snprintf(t, sizeof(t), "sender %d at %s came once", d->id, f);
        lap_put_str(x + 1, yy++, t, ink(d));
        if (yy < y + h) trial_wrap(x + 1, yy, w - 2, y + h - yy, "four times are needed to know its period", DIM);
    } else if (d->count < 4) {
        snprintf(t, sizeof(t), "sender %d at %s: %s between", d->id, f, a);
        lap_put_str(x + 1, yy++, t, ink(d));
        const int64_t due = d->last_us + last, slack = last / 10 + 500000;
        if (now > due + slack) { left(now - due, a, sizeof(a)); snprintf(t, sizeof(t), "not that often: it is %s late", a); }
        else { left(d->last_us + (int64_t)(4 - d->count) * last - now, a, sizeof(a)); snprintf(t, sizeof(t), "if it keeps that, its period is known in %s", a); }
        if (yy < y + h) trial_wrap(x + 1, yy, w - 2, y + h - yy, t, DIM);
    } else {
        snprintf(t, sizeof(t), "sender %d at %s came %lu times", d->id, f, (unsigned long)d->count);
        lap_put_str(x + 1, yy++, t, ink(d));
        if (d->hi_us) snprintf(t, sizeof(t), "usually %.0f to %.0f s apart, no steady period", (double)d->lo_us / 1e6, (double)d->hi_us / 1e6);
        else snprintf(t, sizeof(t), "no period in its times so far");
        if (yy < y + h) trial_wrap(x + 1, yy, w - 2, y + h - yy, t, DIM);
    }
}
static void page_due(trial_rect_t in)
{
    if (s.air.t0 < 0) { if (!s.t.on) radios_view(in.x, in.y, in.w, in.h); return; }
    int x = in.x, y = in.y, w = in.w, h = in.h;
    if (s.wide) { next_view(x, y, 38, h > 13 ? 13 : h); if (h >= 19) level_view(x, y + 12, 38, h - 12); x += 40; w -= 40; }
    else {
        const bool idle = !s.norder && !s.small && h > 40;      /* nothing heard: the room goes to the level and the last minutes */
        const int nh = s.small ? 5 : idle ? 10 : h > 40 ? 9 : 7;
        next_view(x, y, w, nh);
        y += nh; h -= nh;
        if (idle) {
            int kept, below = 6;                               /* the way to the trigger, LAST TIME and its rows */
            if (lap_last_rows(&s.old, s.here, sizeof(last_t), &kept)) below += 3 * kept;
            const int pk = (h - below) / 3, n = h - below - pk - 2;
            level_view(x, y, w, n);
            minutes_view(x, y + n + 1, w, pk);
            y += n + pk + 2; h -= n + pk + 2;
        }
        const int lh = s.small || idle ? 0 : h - 5 * (s.norder < 2 ? 2 : s.norder) - 3;
        if (lh > 8) { const int n = lh > 12 ? 12 : lh; level_view(x, y, w, n); y += n + 1; h -= n + 1; }
    }
    const int64_t span = lanes_span();
    const int fit = s.norder ? (h - 2) / s.norder : 3, rh = s.small || fit < 4 ? 3 : fit > 6 ? 6 : fit, room = (h - 2) / rh, at = picked();
    if (s.top > at) s.top = at;
    if (at >= s.top + room) s.top = at - room + 1;
    if (s.top > s.norder - room) s.top = s.norder - room;
    if (s.top < 0) s.top = 0;
    s.room = room;
    char t[40];
    if (room < s.norder) snprintf(t, sizeof(t), "%d to %d of %d", s.top + 1, s.top + room, s.norder);
    else snprintf(t, sizeof(t), "%lu heard", (unsigned long)s.air.count);
    trial_rule(x, y, w, "SENDERS", t, LAP_WHITE | LAP_BRIGHT);
    s.ly = y + 1; s.lx = x; s.lw = w; s.lrow = rh; s.lh = 0;
    for (int i = 0; i < room && s.top + i < s.norder; i++) { row(s.top + i, x, y + 1 + i * rh, w, rh == 3 ? 3 : rh - 1, span); s.lh += rh; }
    if (!s.norder) {
        const int at_y = quiet_view(x, y + 1, w, h - 1) + 1;
        if (s.wide && y + h - at_y >= 5) minutes_view(x, at_y, w, y + h - at_y);
        return;
    }
    axis(x, y + 1 + s.lh, w, span);
}

/* ---- SENDER ------------------------------------------------------------- */

/* Its last transmission filled in, the ones before it as dots over it. */
static void shape_view(int place, int x, int y, int w, int h)
{
    static const uint8_t COL[2][4] = { { 0x40, 0x04, 0x02, 0x01 }, { 0x80, 0x20, 0x10, 0x08 } };
    const air_shape_t *l = air_shape(&s.air, place, 0);
    char t[48], a[16];
    if (!l) { trial_rule(x, y, w, "SHAPE", NULL, LAP_WHITE | LAP_BRIGHT); return; }
    left(s.air.t - l->t_us, a, sizeof(a));
    snprintf(t, sizeof(t), "%s ago", a);
    trial_rule(x, y, w, "LAST TRANSMISSION", t, LAP_WHITE | LAP_BRIGHT);
    const int gw = w - 5, gh = h - 2, dots = gh * 4;
    int top = 20, n = 0;
    uint32_t len = l->len_us;
    for (int b = 0; b < AIR_KEEP; b++) {
        const air_shape_t *p = air_shape(&s.air, place, b);
        if (!p) break;
        ++n;
        if (p->len_us > len && p->len_us < l->len_us * 3 / 2) len = p->len_us;
        for (int i = 0; i < AIR_WIDE; i++) if (p->v[i] / 2 > top) top = p->v[i] / 2;
    }
    top += 3;
    const int thr = (int)((on_db() - s.sc.det.floor_db) / (float)top * (float)dots);
    for (int c = 0; c < gw; c++) {
        static uint8_t fill[64], was[64];
        memset(fill, 0, sizeof(fill));
        memset(was, 0, sizeof(was));
        for (int half = 0; half < 2; half++) for (int b = n - 1; b >= 0; b--) {
            const air_shape_t *p = air_shape(&s.air, place, b);
            const int i = (int)((float)(2 * c + half) / (float)(2 * gw) * (float)len / (float)p->len_us * AIR_WIDE);
            if (i >= AIR_WIDE) continue;
            int d = p->v[i] * dots / (2 * top);
            if (d >= dots) d = dots - 1;
            if (b) was[(dots - 1 - d) / 4] |= COL[half][d & 3];
            else { for (int k = 0; k <= d; k++) fill[(dots - 1 - k) / 4] |= COL[half][k & 3]; }
        }
        for (int r = 0; r < gh && r < 64; r++) {
            if (fill[r]) lap_put_cell(x + c, y + 1 + r, LAP_BRAILLE(fill[r]), trial_ramp((float)top * ((float)(gh - r) - 0.5f) / (float)gh));
            else if (was[r]) lap_put_cell(x + c, y + 1 + r, LAP_BRAILLE(was[r]), TRIAL_A(LAP_MAGENTA));
            else if (r == (dots - 1 - thr) / 4) lap_put_cell(x + c, y + 1 + r, '-', LAP_UI_FAINT);
        }
    }
    snprintf(t, sizeof(t), "%+d", top);
    lap_put_str(x + gw + 1, y + 1, t, DIM);
    snprintf(t, sizeof(t), "%+.0f", (double)(on_db() - s.sc.det.floor_db));
    lap_put_str(x + gw + 1, y + 1 + (dots - 1 - thr) / 4, t, YEL);
    lap_put_str(x + gw + 1, y + gh, "dB", DIM);
    lap_put_str(x, y + 1 + gh, "0", DIM);
    burst_fmt_us(len / 2, a, sizeof(a));
    lap_put_str(x + gw / 2 - (int)strlen(a) / 2, y + 1 + gh, a, DIM);
    burst_fmt_us(len, a, sizeof(a));
    lap_put_str(x + gw - (int)strlen(a), y + 1 + gh, a, DIM);
}
/* How far each time was from an even beat, the newest at the right, misses as crosses. */
static void beat_view(const lap_due_sender_t *d, int x, int y, int w, int h)
{
    char t[48], a[16];
    const int n = d->n < LAP_DUE_KEPT ? (int)d->n : LAP_DUE_KEPT, gw = w - 9, gh = h - 1;
    if (!d->period_us) {
        /* the intervals as they came */
        trial_rule(x, y, w, "TIME BETWEEN", NULL, LAP_WHITE | LAP_BRIGHT);
        if (n < 2) { lap_put_str(x + 1, y + 2, "came once, nothing to compare yet", DIM); return; }
        int64_t most = 1;
        for (int b = 0; b + 1 < n; b++) { const int64_t g = lap_due_at(d, (unsigned)b) - lap_due_at(d, (unsigned)b + 1); if (g > most) most = g; }
        for (int b = 0; b + 1 < n && b < gw / 2; b++) {
            const int64_t g = lap_due_at(d, (unsigned)b) - lap_due_at(d, (unsigned)b + 1);
            const int full = (int)(g * (gh * 4) / most);
            for (int r = 0; r < gh; r++) {
                const int k = full - 4 * (gh - 1 - r);
                static const uint8_t UP[] = { 0, 0xC0, 0xE4, 0xF6, 0xFF };
                if (k > 0) lap_put_cell(x + gw - 2 - 2 * b, y + 1 + r, LAP_BRAILLE(UP[k > 4 ? 4 : k]), b ? DULL(ink(d)) : ink(d));
            }
        }
        every((uint32_t)(most > UINT32_MAX ? UINT32_MAX : most), a, sizeof(a));
        lap_put_str(x + gw, y + 1, a, DIM);
        return;
    }
    keeps(d, a, sizeof(a));
    snprintf(t, sizeof(t), "within %s", a);
    trial_rule(x, y, w, "KEEPS TIME", t, LAP_WHITE | LAP_BRIGHT);
    /* the straight line through its times */
    double sk = 0, st = 0, skk = 0, skt = 0;
    int64_t place = 0;
    const int64_t t0 = lap_due_at(d, 0);
    for (int b = 0; b < n; b++) {
        if (b) place -= (lap_due_at(d, (unsigned)b - 1) - lap_due_at(d, (unsigned)b) + d->period_us / 2) / d->period_us;
        s.dev_place[b] = place;
        const double k = (double)place, v = (double)(lap_due_at(d, (unsigned)b) - t0);
        sk += k; st += v; skk += k * k; skt += k * v;
    }
    const double den = n * skk - sk * sk, slope = den > 0 ? (n * skt - sk * st) / den : 0, base = (st - slope * sk) / n;
    double most = 0.9 * s.air.reading_us;
    for (int b = 0; b < n; b++) {
        s.dev[b] = (double)(lap_due_at(d, (unsigned)b) - t0) - base - slope * (double)s.dev_place[b];
        if (fabs(s.dev[b]) > most) most = fabs(s.dev[b]);
    }
    const int rows = gh * 4;
    lap_hline(x, y + 1 + gh / 2, gw, '-', LAP_UI_FAINT);
    int before = 1;
    for (int b = 0; b < n; b++) {
        const int c = gw - 2 + (int)(s.dev_place[b] - 0) * 2;
        for (int m = before - 1; m > (int)s.dev_place[b] && b; m--) { const int e = gw - 2 + m * 2; if (e >= 0) lap_put_cell(x + e, y + gh, 'x', RED); }
        before = (int)s.dev_place[b];
        if (c < 0) break;
        int r = (int)((0.5 - s.dev[b] / most * 0.45) * rows);
        if (r < 0) r = 0;
        if (r >= rows) r = rows - 1;
        static const uint8_t DOT[4] = { 0x09, 0x12, 0x24, 0xC0 };
        lap_put_cell(x + c, y + 1 + r / 4, LAP_BRAILLE(DOT[r & 3]), b ? ink(d) : TRIAL_A(LAP_WHITE | LAP_BRIGHT));
    }
    burst_fmt_us((uint32_t)(most / 0.9), a, sizeof(a));
    snprintf(t, sizeof(t), "+%s", a); lap_put_str(x + gw, y + 1, t, DIM);
    if (gh > 4) lap_put_str(x + gw, y + 1 + gh / 2, "on time", DIM);
    snprintf(t, sizeof(t), "-%s", a); lap_put_str(x + gw, y + gh, t, DIM);
}
static int fact(int x, int y, int w, const char *name, const char *text, uint8_t a)
{
    lap_put_str(x, y, name, DIM);
    return trial_wrap(x + 8, y, w - 8, 2, text, a);
}
static void facts(const lap_due_sender_t *d, int place, int x, int y, int w, int h)
{
    char t[96], a[24], b[24];
    const int y1 = y + h;
    if (d->period_us) every(d->period_us, a, sizeof(a));
    if (d->period_us) snprintf(t, sizeof(t), "%s", a);
    else if (d->hi_us) snprintf(t, sizeof(t), "%.0f to %.0f s, no steady period", (double)d->lo_us / 1e6, (double)d->hi_us / 1e6);
    else snprintf(t, sizeof(t), d->count < 4 ? "not known, four times are needed" : "no period in its times");
    if (y < y1) y += fact(x, y, w, "EVERY", t, d->period_us ? ink(d) : TXT);
    left(s.air.t - d->first_us, a, sizeof(a));
    if (d->period_us) snprintf(t, sizeof(t), "%lu times in %s, %lu missed", (unsigned long)d->count, a, (unsigned long)d->missed);
    else if (d->count == 1) snprintf(t, sizeof(t), "once, %s ago", a);
    else snprintf(t, sizeof(t), "%lu times in %s", (unsigned long)d->count, a);
    if (d->missed && lost() >= 0.005f)           /* a hole in the samples looks like one that did not come */
        snprintf(t + strlen(t), sizeof(t) - strlen(t), ", %.0f%% of the air lost", (double)lost() * 100);
    if (y < y1) y += fact(x, y, w, "HEARD", t, TXT);
    if (s.parts[place] > 1 && y < y1) { snprintf(t, sizeof(t), "%d more messages in the same beat", s.parts[place] - 1); y += fact(x, y, w, "WITH", t, MAG); }
    khz(d, a, sizeof(a));
    snprintf(t, sizeof(t), "%.2f MHz, %s", mhz(d), a);
    if (y < y1) y += fact(x, y, w, "AT", t, TXT);
    burst_fmt_us((uint32_t)d->len_us, a, sizeof(a));
    snprintf(t, sizeof(t), d->pulses < 1.5f ? "%s, one pulse" : "%s, %.0f pulses", a, (double)d->pulses);
    if (y < y1) y += fact(x, y, w, "LENGTH", t, TXT);
    snprintf(t, sizeof(t), "%.0f dBFS, %.0f dB over the floor", (double)d->db, (double)(d->db - s.sc.det.floor_db));
    if (y < y1) y += fact(x, y, w, "LEVEL", t, TXT);
    const air_shape_t *p = air_shape(&s.air, place, 0), *q = air_shape(&s.air, place, 1);
    if (p && q) {
        const int same = (int)(100 * air_alike(p, q));
        snprintf(t, sizeof(t), "%d %% like the one before", same);
        if (y < y1) y += fact(x, y, w, "SHAPE", t, same > 96 ? GRN : same > 85 ? YEL : MAG);
    }
    if (d->period_us) {
        const float one = d->chance > 1e-9f ? 1.0f / d->chance : 1e9f;
        /* two figures of it are known, at most */
        if (one >= 1e6f) snprintf(b, sizeof(b), "a million"); else snprintf(b, sizeof(b), "%lu", one >= 10000 ? (unsigned long)(one / 1000) * 1000 : one >= 1000 ? (unsigned long)(one / 100) * 100 : (unsigned long)one);
        snprintf(t, sizeof(t), "chance does this once in %s", b);
        if (y < y1) fact(x, y, w, "ODDS", t, DIM);
    }
}
/* The next number up or down of those in the list, -1 past the end. */
static int by_id(int id, int way)
{
    int best = -1;
    for (int i = 0; i < s.norder; i++) {
        const int v = s.air.due.s[s.order[i]].id;
        if ((v - id) * way > 0 && (best < 0 || (s.air.due.s[best].id - v) * way > 0)) best = s.order[i];
    }
    return best;
}
static void page_sender(trial_rect_t in)
{
    const int place = s.norder ? s.order[picked()] : -1;
    const lap_due_sender_t *d = sender(place);
    if (!d && s.air.t0 < 0) { if (!s.t.on) radios_view(in.x, in.y, in.w, in.h); return; }
    if (!d) { next_view(in.x, in.y, in.w, in.h > 13 ? 13 : in.h); return; }
    char t[64], u[40];
    const uint8_t a = when(d, place, u, sizeof(u));
    lap_put_str(in.x, in.y, "SENDER", TXT);
    lap_put_str(in.x + in.w - (int)strlen(u), in.y, u, a);
    /* all of them by number, which stays while the list by time turns over */
    int at = in.x + 8;
    for (int id = 0, i; (i = by_id(id, 1)) >= 0 && at + 4 < in.x + in.w - (int)strlen(u); id = s.air.due.s[i].id) {
        const lap_due_sender_t *o = sender(i);
        snprintf(t, sizeof(t), o == d ? "[%d]" : " %d ", o->id);
        lap_put_str(at, in.y, t, ink(o));
        at += (int)strlen(t);
    }
    const int y = in.y + 1, h = in.h - 1;
    if (s.wide) {
        const int l = in.w * 6 / 10;
        shape_view(place, in.x, y, l, h);
        beat_view(d, in.x + l + 2, y, in.w - l - 2, h - 8);
        facts(d, place, in.x + l + 2, y + h - 7, in.w - l - 2, 7);
        return;
    }
    const int fh = s.small ? h / 3 : 8, bh = s.small ? 0 : (h - fh) * 2 / 5, sh = h - fh - bh;
    shape_view(place, in.x, y, in.w, sh);
    if (bh) beat_view(d, in.x, y + sh, in.w, bh - 1);
    facts(d, place, in.x, y + sh + bh, in.w, fh);
}

/* ---- the frame ---------------------------------------------------------- */

/* Keep the on-screen keys enabled for firmware 3.6.0 compatibility. */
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
    char *t = s.kt[s.nkeys];
    snprintf(t, 16, "%s", value ? value : "");
    s.keys[s.nkeys++] = (lap_btn_t){ label, value ? t : NULL, k, on, dim, false };
}
static void layout(void)
{
    const int W = lap_cols(), H = lap_rows();
    s.cols = W;                                         /* a tap comes outside of draw, where the size is not known */
    s.wide = W >= 90;
    s.small = W < 60 && H < 34;
    s.nkeys = 0;
    char t[16];
    if (!s.small || s.page != PAGE_SENDER) put_key(s.t.on ? "STOP" : "START", s.t.on ? s.t.run_ms ? "RUNNING" : "WAIT" : "STOPPED", 's', s.t.on, false);
    if (s.air.t0 < 0 && !s.t.on && s.page != PAGE_SCOPE) {
        put_key("RADIO", s.t.src >= 0 && s.t.src < s.t.nradios ? s.t.radios[s.t.src].name : "ANY", 'r', false, false);
    } else if (s.page == PAGE_DUE) {
        static const char *const NAME[] = { "AUTO", "1 MIN", "5 MIN", "30 MIN", "3 HOURS" };
        put_key("SPAN", NAME[s.p.span], 't', false, !s.norder);
        put_key("CLOSED", CLOSED_NAME[s.p.goes_on != 0], 'c', s.p.goes_on, false);
    } else if (s.page == PAGE_SENDER) {
        if (!real_keys()) { put_key("<<", NULL, ',', false, s.norder < 2); put_key(">>", NULL, '.', false, s.norder < 2); }
        const lap_due_sender_t *d = s.norder ? sender(s.order[picked()]) : NULL;
        put_key("SAVE", s.save_next ? "WAITS" : d && take_id() == d->id ? "THIS ONE" : "NEXT ONE", 'w', s.save_next, !d);
    } else {
        const lap_radio_info_t *r = s.t.src >= 0 && s.t.src < s.t.nradios ? &s.t.radios[s.t.src] : NULL;
        snprintf(t, sizeof(t), "%s", r ? r->name : "ANY");
        put_key("RADIO", t, 'r', false, false);
    }
    if (!s.small && s.page != PAGE_SENDER) put_key("NOTE", "SAVE", 'n', false, false);
    put_key("OPTIONS", NULL, 'o', false, false);
    s.kh = s.small ? 4 : lap_ui_keys_rows(s.nkeys);
    s.ky = H - s.kh;
    s.tab_y = 2;
    s.tab_h = 3;
}
static void head(void)
{
    const int W = s.cols;
    char t[96], a[24];
    lap_put_str(1, 0, "BURST", MAG);
    snprintf(t, sizeof(t), "%.4f MHz", s.p.hz / 1e6);
    lap_put_str(8, 0, t, TRIAL_A(LAP_WHITE | LAP_BRIGHT));
    const int at = 9 + (int)strlen(t);
    snprintf(t, sizeof(t), s.small ? "%.0fk" : "%.0f kHz wide", (s.sc.reads ? s.sc.filter_hz : s.p.filter_hz) / 1e3);
    lap_put_str(at, 0, t, DIM);
    if (s.t.radio >= 0) { const char *n = s.t.radios[s.t.radio].name; lap_ui_chip(W - (int)strlen(n) - 4, 0, n, true, LAP_MAGENTA); }
    const bool live = s.t.on && s.t.run_ms;
    if (!s.t.on && s.t.why[0]) snprintf(t, sizeof(t), "! %s", s.t.why);
    else if (s.sc.reads) {
        left(s.air.t - s.air.t0, a, sizeof(a));
        snprintf(t, sizeof(t), s.small ? "%s %s, floor %.0f, from %+d dB" : "%s %s, floor %.0f dBFS, counts from %+d dB", live ? "LIVE" : "HELD after", a, (double)s.sc.det.floor_db,
                 (int)(on_db() - s.sc.det.floor_db + 0.5f));
        if (s.t.st.dropped) {
            lost_text(a, sizeof(a));
            const int at1 = W - (int)strlen(a) - 4;
            char *c;                    /* whole pieces, never half a word under the box */
            while ((int)strlen(t) >= at1 - 1 && (c = strrchr(t, ','))) *c = 0;
            lap_ui_chip(at1, 1, a, true, LAP_RED | LAP_BRIGHT);
        }
    } else snprintf(t, sizeof(t), s.t.on ? "starting" : "stopped");
    lap_put_str(1, 1, t, !s.t.on && s.t.why[0] ? YEL : live ? GRN : DIM);
}
static void tabs(void)
{
    static const char *const NAME[PAGES] = { "DUE", "SENDER", "SCOPE" };
    const int W = s.cols - 1;
    for (int i = 0; i < PAGES; i++) {
        const int x = i * W / PAGES, w = (i + 1) * W / PAGES - x;
        const bool on = i == s.page;
        const uint8_t face = on ? LAP_ATTR(LAP_BLACK, LAP_YELLOW) : LAP_ATTR(LAP_WHITE, LAP_BLACK);
        lap_box(x, s.tab_y, w, s.tab_h, NULL, on ? YEL : TRIAL_A(LAP_YELLOW));
        lap_fill(x + 1, s.tab_y + 1, w - 2, s.tab_h - 2, ' ', face);
        char t[16];
        const int n = i == PAGE_DUE && s.norder ? snprintf(t, sizeof(t), "%s %d", NAME[i], s.norder) : snprintf(t, sizeof(t), "%s", NAME[i]);
        lap_put_str(x + (w - n) / 2, s.tab_y + 1, t, face);
    }
}

/* What NOTE writes: the readout, then the senders. */
static int note_lines(void)
{
    char gone[12];
    int n = s.sc.reads ? scope_lines(&s.sc, s.t.lines, TRIAL_LINES) : scope_idle_lines(s.p.hz, s.p.filter_hz, s.p.thresh_db, s.t.lines, TRIAL_LINES);
    lost_text(gone, sizeof(gone));
    if (gone[0] && n < TRIAL_LINES) snprintf(s.t.lines[n++], TRIAL_LINE, "%s of samples, %lu holes", gone, (unsigned long)s.t.st.overflows);
    for (int i = 0; i < s.norder && n < TRIAL_LINES; i++) {
        const lap_due_sender_t *d = sender(s.order[i]);
        char e[20], f[16], l[12];
        khz(d, f, sizeof(f));
        burst_fmt_us((uint32_t)d->len_us, l, sizeof(l));
        if (d->period_us) every(d->period_us, e, sizeof(e)); else snprintf(e, sizeof(e), "no period");
        snprintf(s.t.lines[n++], TRIAL_LINE, "SENDER %d %s %s %s, %lu heard %lu missed", d->id, f, l, e, (unsigned long)d->count, (unsigned long)d->missed);
    }
    return n;
}

static bool key(lap_key_t k, char ch);
static void draw(void)
{
    lap_clear(DIM);
    trial_refresh(&s.t);
    if (s.t.src != s.src) { if (s.t.on) stop(); start(); }
    else if (trial_due(&s.t)) start();
    pump(64);
    watched();
    news();
    if (s.t.on && lap_millis() - s.kept_ms > 60000) keep_last();
    files();
    trial_note_progress(&s.t);
    if (!s.view_ms || lap_millis() - s.view_ms >= VIEW_MS) { derive(); s.view_ms = lap_millis() ? lap_millis() : 1; }
    sort();
    if (s.pick && s.norder && s.air.due.s[s.order[picked()]].id != s.pick) s.pick = 0;
    layout();
    if (s.small || (s.page == PAGE_DUE && s.room < s.norder)) {
        const int way = lap_swipe();
        if (way == LAP_SWIPE_LEFT) key(LAP_KEY_RIGHT, 0);
        else if (way == LAP_SWIPE_RIGHT) key(LAP_KEY_LEFT, 0);
        else if (s.page == PAGE_DUE && s.room && s.norder && (way == LAP_SWIPE_UP || way == LAP_SWIPE_DOWN)) {
            /* the list by what fits: the picked one goes along */
            int to = way == LAP_SWIPE_UP ? s.top + 2 * s.room - 1 : s.top - s.room;
            if (to >= s.norder) to = s.norder - 1;
            if (to < 0) to = 0;
            s.pick = s.air.due.s[s.order[to]].id;
        }
    }
    if (memcmp(&s.p, &s.saved, sizeof(s.p)) && lap_save_write("prefs", &s.p, sizeof(s.p), PREFS) >= 0) s.saved = s.p;
    head();
    tabs();
    s.lh = 0;
    const trial_rect_t in = { 1, s.tab_y + s.tab_h, s.cols - 2, s.ky - 1 - s.tab_y - s.tab_h };
    if (s.page == PAGE_DUE) page_due(in);
    else if (s.page == PAGE_SENDER) page_sender(in);
    else page_scope(in);
    if (s.said[0] && lap_millis() - s.said_ms < 15000) lap_put_str(1, s.ky - 1, s.said, YEL);
    else if (s.was[0] && lap_millis() - s.was_ms < 60000) lap_put_str(1, s.ky - 1, s.was, YEL);
    else if (s.t.feedback[0]) lap_put_str(1, s.ky - 1, s.t.feedback, DIM);
    lap_ui_keys(0, s.ky, s.cols, s.kh, s.keys, s.nkeys, -1);
}

static void save(void)
{
    const lap_due_sender_t *d = s.norder ? sender(s.order[picked()]) : NULL;
    if (!d) return;
    if (s.save_next) { s.save_next = false; return; }
    lap_time_t t;
    lap_time(&t);
    snprintf(s.file, sizeof(s.file), "s%d-%02d%02d%02d.lsr", d->id, t.hour % 24, t.minute % 60, t.second % 60);
    s.pick = d->id;
    if (take_id() != d->id || !take_save(s.file)) s.save_next = true;
}
static bool key(lap_key_t k, char ch)
{
    const bool c = k == LAP_KEY_CHAR;
    if (c && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 'a' - 'A');
    if (k == LAP_KEY_TAB || (c && ch == 'v')) { s.page = (s.page + 1) % PAGES; return true; }
    if (k == LAP_KEY_UP || k == LAP_KEY_DOWN || (c && (ch == ',' || ch == '.'))) {
        const int way = k == LAP_KEY_UP || ch == ',' ? -1 : 1, to = picked() + way;
        if (s.page == PAGE_SENDER && s.norder) {
            int i = by_id(s.air.due.s[s.order[picked()]].id, way);
            if (i < 0) i = by_id(way > 0 ? 0 : INT32_MAX / 2, way);
            s.pick = s.air.due.s[i].id;
        } else if (s.norder) s.pick = s.air.due.s[s.order[(to + s.norder) % s.norder]].id;
        return true;
    }
    if (k == LAP_KEY_LEFT || k == LAP_KEY_RIGHT) { s.page = (s.page + (k == LAP_KEY_LEFT ? PAGES - 1 : 1)) % PAGES; return true; }
    if (k == LAP_KEY_ENTER && s.page == PAGE_DUE) { s.page = PAGE_SENDER; return true; }
    if (k == LAP_KEY_BACK && s.page) { s.page = PAGE_DUE; return true; }
    if (!c) return false;
    switch (ch) {
    case 's': s.t.feedback[0] = 0; if (s.t.on) stop(); else start(); return true;
    case 'o': lap_options_open(&OPTIONS); return true;
    case 'r': trial_pick_radio(&s.t); return true;
    case 't': s.p.span = (s.p.span + 1) % 5; return true;
    case 'c': go_on(!s.p.goes_on); return true;
    case 'w': if (s.page == PAGE_SENDER) save(); return true;
    case 'n': trial_note(&s.t, note_lines()); return true;
    default: return false;
    }
}
static bool touch(int col, int row)
{
    const int b = lap_ui_key_hit(col, row);
    if (b >= 0) return key(LAP_KEY_CHAR, s.keys[b].key);
    if (row >= s.ky) return true;
    if (row >= s.tab_y && row < s.tab_y + s.tab_h) {
        const int i = col * PAGES / (s.cols > 1 ? s.cols - 1 : 1);
        s.page = i < 0 ? 0 : i >= PAGES ? PAGES - 1 : i;
        return true;
    }
    if (s.page == PAGE_DUE && s.lh && row >= s.ly && row < s.ly + s.lh && col >= s.lx && col < s.lx + s.lw) {
        const int i = s.top + (row - s.ly) / s.lrow;
        if (i < s.norder) { s.pick = s.air.due.s[s.order[i]].id; s.page = PAGE_SENDER; }
        return true;
    }
    return false;
}

static void enter(void)
{
    if (s.ready && lap_service_running()) return;       /* it went on: everything is still there */
    memset(&s, 0, sizeof(s));
    trial_init(&s.t, "burst", "BURST SCOPE", "Who repeats here, and when next",
               "something that sends now and then: a sensor, a key fob, a beacon", "TRYING");
    uint32_t schema = 0;
    if (lap_save_read("prefs", &s.p, sizeof(s.p), &schema) != (int)sizeof(s.p) || schema != PREFS || s.p.filter_hz < 3500 || s.p.join_ms < 1 || s.p.span < 0 || s.p.span > 4)
        s.p = (prefs_t){ .hz = 433920000u, .filter_hz = 250000u, .thresh_db = 10, .join_ms = 150 };
    s.saved = s.p;
    s.ready = true;
    s.air.t0 = s.air.last = -1;
    lap_last_load(&s.old, "last");
    trial_refresh(&s.t);
    start();                        /* it listens as soon as it is open */
    if (s.p.goes_on) go_on(true);
}
static void leave(void)
{
    if (lap_service_running() && s.t.on) { s.blocks = 0; away(true); return; }        /* it goes on listening */
    if (lap_service_running()) lap_service_stop();
    stop();                         /* the board would do it anyway */
    take_end();
    s.ready = false;
}

LAP_APP(.id = "burst", .name = "BURST SCOPE", .sub = "who repeats, and when next", .version = "2.1.3",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_YELLOW, .flags = LAP_CAP_RADIO_RX | LAP_CAP_SERVICE,
        .icon_art = { "  |  |  | ", " _|__|__|_", "          ", " |<-->|   ", "  BURST   ", "  SCOPE   " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
