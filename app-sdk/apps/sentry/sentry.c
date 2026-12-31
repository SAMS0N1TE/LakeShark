/* SENTRY: a carrier watcher that keeps watching after you leave it.
 *
 * The SDK 2.1 service example. It holds one spectrum session on a radio
 * (lap_rx_open with LAP_RX_SPECTRUM_ONLY) and, from a background tick
 * (lap_service_start, LAP_CAP_SERVICE), measures the channel it watches
 * against the noise floor every 200 ms. When a carrier comes up it posts a
 * notice (or an alert) and puts a decode on the board's timeline with
 * lap_emit, tagged "sentry", which any app or the radio head can read; when
 * it has been quiet for a second and a half it says so on the timeline too.
 *
 * The tick is cheap and bounded: one spectrum line of 128 bins, a max over
 * a few of them, a mean, a shift of the history. It never draws. RADIOS
 * lists it with STOP; WATCH here does the same.
 *
 * It learns the channel: 28 days of 24 hours, kept on the card for each
 * channel (lap_week). From five days on a carrier at an hour that never had
 * one is NEW: red on the page, in the notice and on the timeline.
 *
 * The radio is tuned WATCH_OFFSET below the channel so the channel never
 * sits on the receiver's own centre spur (the usual offset-tuning trick). */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "sentry_log.h"
#include "lap_week.h"
#include "lap_day.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define BINS 128
#define HIST 128
#define WATCH_OFFSET 20000
#define QUIET_MS 1500
#define LOG 16
#define CARD_TOP "/sdcard/lakeshark"
#define CARD_DIR "/sdcard/lakeshark/sentry"
#define CARD_Q 2048
#define PREFS_SCHEMA 1u
#define WEEK_SCHEMA 1u
#define WEEK_EVERY 600000u      /* ms between two saves of what was learned */
#define NWIDTHS 4

LAP_ICON_PX("....................",
            "........bbbb........",
            ".......b3bb3b.......",
            "........bbbb........",
            ".........99.........",
            ".........99.........",
            "........9..9........",
            "........9..9........",
            ".......9....9.......",
            ".......9....9.......",
            "......99999999......",
            "......9......9......",
            ".....9........9.....",
            ".....9........9.....",
            "....999999999999....",
            "....................",
            "..6.6.6.6.6.6.6.6...",
            "....................");

typedef struct {
    uint64_t watch_hz;
    uint8_t threshold, width, hold_ds, min_ds;
    uint8_t notify, alert, after_s, quiet_on;
    uint8_t quiet_from, quiet_until, log_on, new_only;
    char radio[16];
} prefs_t;

typedef struct { int gw, floor, mhz, width, radio; } cols_t;

enum { PAGE_WATCH, PAGE_EVENTS };
enum { JOB_NONE, JOB_DIR, JOB_SIZE, JOB_HEADER, JOB_LOG, JOB_EXPORT, JOB_PREFS, JOB_WEEK };

static struct {
    lap_rx_config_t cfg;
    bool ready;                       /* allocated and set up: survives the screen closing */
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    int nradios, radio, h;
    prefs_t p, ptmp;
    uint32_t schema;
    uint32_t rate;
    uint32_t seq, retry_ms;
    float db[BINS];
    float floor_db, level;            /* level: the channel over the floor, dB */
    float hist[HIST];                 /* level, oldest first */
    uint8_t tape[HIST];               /* carrier up at that line */
    sentry_det_t det;
    sentry_ring_t ring;
    sentry_day_t day;
    lap_time_t t_now, t_start;
    lap_week_t week, week_out;        /* what this channel does, and the copy on its way to the card */
    char week_slot[16], out_slot[16];
    bool week_dirty, week_send;
    uint32_t week_at, learn_ms, heard_ms, open_ms;
    int pick;                         /* a cell of the week, -1: now */
    int wx, wy, wcw, dx, dy, dcw, drows;
    bool told;
    char why[48];
    lap_service_t svc;
    char key_text[4][16];
    lap_btn_t keys[4];
    lap_opt_t rows[5];
    lap_opt_list_t options;
    char radio_label[32], detail[40], title[32];
    bool want_radio;
    int ky, kh, page, top, list_y, list_rows, cbox_y0, cbox_y1, cbox_w;
    uint32_t sel_seq, seen;
    /* Everything the board reads lives here, never on the stack: the
       board takes app globals and malloc memory only. */
    lap_decoded_t out;
    lap_event_t in;
    char notice[64];
    lap_chip_t left[4], right[1];
    struct entry { char text[80], source[16]; uint32_t at_ms; } log[LOG];
    int log_head, logged;
    float gpts[2 * SENTRY_ENV];
    lap_caps_t caps;
    int job, job_kind, job_gen, log_gen, dir_stage, log_stage, card_err;
    bool log_failed, prefs_dirty, msg_on;
    uint32_t prefs_at, msg_ms, written, dropped;
    char path[80], last_path[80], exp_path[80], line[SENTRY_CSV_LINE], msg[80];
    uint8_t msg_attr;
    char q[CARD_Q];
    int qlen, q_rows, inflight;
    char *exp_buf;
    int exp_len, exp_rows;
} s;

static const char *const WIDTHS[NWIDTHS] = { "5 kHz", "12.5 kHz", "25 kHz", "100 kHz" };
static const uint32_t WIDTH_HZ[NWIDTHS] = { 5000, 12500, 25000, 100000 };

static void fmt_mhz(char *out, size_t cap, uint64_t hz)
{
    snprintf(out, cap, "%lu.%03lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz / 1000u % 1000u));
}

static void say(uint8_t attr, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s.msg, sizeof(s.msg), fmt, ap);
    va_end(ap);
    s.msg_attr = attr;
    s.msg_ms = lap_millis();
    s.msg_on = true;
}

static const lap_radio_info_t *cur_radio(void)
{
    return s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
}

static void prefs_default(void)
{
    memset(&s.p, 0, sizeof(s.p));
    s.p.watch_hz = 433920000u;
    s.p.threshold = 15;
    s.p.width = 2;
    s.p.hold_ds = QUIET_MS / 100;
    s.p.notify = 1;
    s.p.quiet_from = 22;
    s.p.quiet_until = 7;
}

static void prefs_load(void)
{
    prefs_default();
    memset(&s.ptmp, 0, sizeof(s.ptmp));
    s.schema = 0;
    if (lap_save_read("prefs", &s.ptmp, sizeof(s.ptmp), &s.schema) != (int)sizeof(s.ptmp) || s.schema != PREFS_SCHEMA) return;
    const prefs_t *q = &s.ptmp;
    if (q->watch_hz >= 1000000u && q->watch_hz <= 7000000000ull) s.p.watch_hz = q->watch_hz;
    if (q->threshold >= 6 && q->threshold <= 40) s.p.threshold = q->threshold;
    if (q->width < NWIDTHS) s.p.width = q->width;
    if (q->hold_ds >= 5 && q->hold_ds <= 100) s.p.hold_ds = q->hold_ds;
    if (q->min_ds <= 100) s.p.min_ds = q->min_ds;
    if (q->after_s <= 60) s.p.after_s = q->after_s;
    if (q->quiet_from < 24) s.p.quiet_from = q->quiet_from;
    if (q->quiet_until < 24) s.p.quiet_until = q->quiet_until;
    s.p.notify = q->notify != 0;
    s.p.alert = q->alert != 0;
    s.p.quiet_on = q->quiet_on != 0;
    s.p.log_on = q->log_on != 0;
    s.p.new_only = q->new_only != 0;
    memcpy(s.p.radio, q->radio, sizeof(s.p.radio));
    s.p.radio[sizeof(s.p.radio) - 1] = 0;
}

static void prefs_changed(void)
{
    s.prefs_dirty = true;
    s.prefs_at = lap_millis();
}

/* ---- what the channel usually does ------------------------------------------- */

static uint32_t today(void) { return s.t_now.synced ? lap_week_day(s.t_now.year, s.t_now.month, s.t_now.day) : 0; }
static void week_load(void)
{
    uint32_t schema = 0;
    snprintf(s.week_slot, sizeof(s.week_slot), "w%lu", (unsigned long)(s.p.watch_hz / 1000u));
    if (lap_save_read(s.week_slot, &s.week, sizeof(s.week), &schema) != (int)sizeof(s.week) || schema != WEEK_SCHEMA)
        memset(&s.week, 0, sizeof(s.week));
    s.week_dirty = false;
    s.week_at = lap_millis();
    s.pick = -1;
}
static void week_keep(void)                             /* a copy goes to the card when it has time */
{
    if (!s.week_dirty) return;
    s.week_out = s.week;
    snprintf(s.out_slot, sizeof(s.out_slot), "%s", s.week_slot);
    s.week_send = true;
    s.week_dirty = false;
    s.week_at = lap_millis();
}
static void learn(uint32_t now)
{
    uint32_t dt = now - s.learn_ms;
    s.learn_ms = now;
    if (dt > 2000) dt = 0;                              /* the radio was away */
    lap_time(&s.t_now);
    const uint32_t day = today();
    if (!day) return;
    lap_week_look(&s.week, day, s.t_now.hour, dt);
    if (s.det.up && s.det.counted && !s.det.npend) lap_week_hit(&s.week, day, s.t_now.hour, 0, dt);
    s.week_dirty = true;
    if (now - s.week_at >= WEEK_EVERY) week_keep();
}
static bool is_new(const sentry_ev_t *e) { return e->is >= LAP_WEEK_NEW; }
static const char *const DAYS[7] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
static void usual_text(char *o, size_t cap, int is, int seen, int of, int hour, int weekday)
{
    switch (is) {
    case LAP_WEEK_NEW: snprintf(o, cap, "NEVER AT %02d:00 in %d days", hour, of); break;
    case LAP_WEEK_NEW_DAY: snprintf(o, cap, "NEVER ON A %s at %02d:00, %d heard", DAYS[weekday], hour, of); break;
    case LAP_WEEK_RARE: snprintf(o, cap, "rare at %02d:00, %d of %d days", hour, seen, of); break;
    case LAP_WEEK_USUAL: snprintf(o, cap, "usual at %02d:00, %d of %d days", hour, seen, of); break;
    default: snprintf(o, cap, "%02d:00 learned on %d of %d days", hour, of, LAP_WEEK_ENOUGH);
    }
}

/* ---- the radio ------------------------------------------------------------- */

static void close_rx(void)
{
    if (s.h > 0) lap_rx_close(s.h);
    s.h = 0;
    s.seq = 0;
}
static bool usable(const lap_radio_info_t *r) { return r->present && !r->busy && (r->features & LAP_RXF_SPECTRUM); }
static void open_rx(void)
{
    close_rx();
    s.nradios = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if ((s.radio < 0 || s.radio >= s.nradios) && s.p.radio[0])
        for (int i = 0; i < s.nradios; i++)
            if (!strcmp(s.radios[i].name, s.p.radio)) { s.radio = i; break; }
    const int want = s.radio;
    if (s.radio < 0 || s.radio >= s.nradios || !usable(&s.radios[s.radio]))
        for (s.radio = 0; s.radio < s.nradios && !usable(&s.radios[s.radio]); s.radio++) {}
    if (s.radio >= s.nradios) {
        s.radio = -1;
        if (want >= 0 && want < s.nradios)
            snprintf(s.why, sizeof(s.why), "%s: %s", s.radios[want].name, s.radios[want].why[0] ? s.radios[want].why : "busy");
        else
            snprintf(s.why, sizeof(s.why), "no radio with a spectrum");
        return;
    }
    const lap_radio_info_t *r = &s.radios[s.radio];
    s.rate = 250000;
    if (s.rate > r->max_rate) s.rate = r->max_rate;
    if (s.rate < r->min_rate) s.rate = r->min_rate;
    if (s.p.watch_hz < r->min_hz + WATCH_OFFSET || s.p.watch_hz > r->max_hz) { week_keep(); s.p.watch_hz = (r->min_hz + r->max_hz) / 2; week_load(); }
    s.cfg = (lap_rx_config_t){ s.p.watch_hz - WATCH_OFFSET, s.rate, LAP_GAIN_AUTO, LAP_RX_SPECTRUM_ONLY };
    s.h = lap_rx_open(s.radio, &s.cfg);
    if (s.h < 0) snprintf(s.why, sizeof(s.why), "%s would not open (%d)", r->name, s.h);
    else s.why[0] = 0;
}

static bool card_fitted(void)
{
    memset(&s.caps, 0, sizeof(s.caps));
    if (lap_caps(&s.caps, sizeof(s.caps)) != 0) return true;
    return (s.caps.hardware & LAP_HW_SD) != 0;
}

static void card_fail(int r)
{
    s.log_failed = true;
    s.card_err = r;
    s.log_stage = 0;
    s.dir_stage = 0;
    s.log_gen++;
}

static void card_start(int job, int kind)
{
    s.job = job;
    s.job_kind = kind;
    s.job_gen = s.log_gen;
}

static void card_done(int kind, int gen, int r)
{
    const bool cur = gen == s.log_gen;
    switch (kind) {
    case JOB_SIZE:
        if (cur) s.log_stage = r > 0 ? 3 : 2;
        break;
    case JOB_HEADER:
        if (!cur) break;
        if (r < 0) card_fail(r);
        else s.log_stage = 3;
        break;
    case JOB_LOG:
        if (cur) {
            if (r < 0) {
                s.dropped += (uint32_t)s.inflight;
                card_fail(r);
            } else
                s.written += (uint32_t)s.inflight;
        }
        s.inflight = 0;
        break;
    case JOB_EXPORT:
        if (r < 0) say(A(LAP_UI_ALARM), "export failed (%d): is a card in?", r);
        else say(A(LAP_UI_LIVE), "saved %d: %s", s.exp_rows, s.exp_path + sizeof(CARD_DIR));
        break;
    default:
        break;
    }
}

static void card_name(void)
{
    lap_time(&s.t_now);
    const lap_time_t *t = &s.t_now;
    sentry_csv_name(s.path, sizeof(s.path), CARD_DIR, "sentry", t->year, t->month, t->day, t->hour, t->minute, -1);
    if (!strcmp(s.path, s.last_path))
        sentry_csv_name(s.path, sizeof(s.path), CARD_DIR, "sentry", t->year, t->month, t->day, t->hour, t->minute, t->second);
    snprintf(s.last_path, sizeof(s.last_path), "%s", s.path);
}

static void card_step(void)
{
    if (s.job >= 0) {
        const int r = lap_sd_poll(s.job);
        if (r == LAP_SD_PENDING) return;
        s.job = -1;
        card_done(s.job_kind, s.job_gen, r);
        s.job_kind = JOB_NONE;
        return;
    }
    const uint32_t now = lap_millis();
    const bool logging = s.p.log_on && !s.log_failed;
    int j;
    if (s.prefs_dirty && now - s.prefs_at >= 1000u) {
        j = lap_save_write("prefs", &s.p, sizeof(s.p), PREFS_SCHEMA);
        if (j == LAP_SD_EBUSY) { s.prefs_at = now; return; }
        s.prefs_dirty = false;
        if (j >= 0) card_start(j, JOB_PREFS);
        return;
    }
    if ((logging || s.exp_buf) && s.dir_stage < 2) {
        j = lap_sd_mkdir(s.dir_stage ? CARD_DIR : CARD_TOP);
        if (j == LAP_SD_EBUSY) return;
        s.dir_stage++;
        if (j >= 0) card_start(j, JOB_DIR);
        return;
    }
    if (s.week_send) {
        j = lap_save_write(s.out_slot, &s.week_out, sizeof(s.week_out), WEEK_SCHEMA);
        if (j == LAP_SD_EBUSY) return;
        s.week_send = false;
        if (j >= 0) card_start(j, JOB_WEEK);
        return;
    }
    if (logging && s.log_stage == 0) {
        if (!s.path[0]) card_name();
        j = lap_sd_size(s.path);
        if (j == LAP_SD_EBUSY) return;
        s.log_stage = 1;
        if (j >= 0) card_start(j, JOB_SIZE);
        else s.log_stage = 2;
        return;
    }
    if (logging && s.log_stage == 2) {
        j = lap_sd_write(s.path, 0, SENTRY_CSV_HEADER, sizeof(SENTRY_CSV_HEADER) - 1);
        if (j == LAP_SD_EBUSY) return;
        if (j < 0) { card_fail(j); return; }
        s.log_stage = 1;
        card_start(j, JOB_HEADER);
        return;
    }
    if (logging && s.log_stage == 3 && s.qlen > 0) {
        j = lap_sd_write(s.path, LAP_SD_APPEND, s.q, (uint32_t)s.qlen);
        if (j == LAP_SD_EBUSY) return;
        if (j < 0) { card_fail(j); return; }
        s.inflight = s.q_rows;
        s.qlen = s.q_rows = 0;
        card_start(j, JOB_LOG);
        return;
    }
    if (s.exp_buf && s.dir_stage >= 2) {
        j = lap_sd_write(s.exp_path, 0, s.exp_buf, (uint32_t)s.exp_len);
        if (j == LAP_SD_EBUSY) return;
        free(s.exp_buf);
        s.exp_buf = NULL;
        if (j < 0) { say(A(LAP_UI_ALARM), "export refused (%d): is a card in?", j); return; }
        card_start(j, JOB_EXPORT);
    }
}

static void card_last(void)
{
    week_keep();
    if (s.week_send) lap_save_write(s.out_slot, &s.week_out, sizeof(s.week_out), WEEK_SCHEMA);
    s.week_send = false;
    if (s.prefs_dirty) {
        lap_save_write("prefs", &s.p, sizeof(s.p), PREFS_SCHEMA);
        s.prefs_dirty = false;
    }
    if (s.p.log_on && !s.log_failed && s.log_stage == 3 && s.qlen > 0) {
        lap_sd_write(s.path, LAP_SD_APPEND, s.q, (uint32_t)s.qlen);
        s.qlen = s.q_rows = 0;
    }
    if (s.exp_buf) {
        if (s.dir_stage < 2) {
            lap_sd_mkdir(CARD_TOP);
            lap_sd_mkdir(CARD_DIR);
        }
        lap_sd_write(s.exp_path, 0, s.exp_buf, (uint32_t)s.exp_len);
        free(s.exp_buf);
        s.exp_buf = NULL;
    }
}

static void queue_line(const sentry_ev_t *e)
{
    const int n = sentry_csv_line(e, s.line, sizeof(s.line));
    if (n <= 0 || s.qlen + n > CARD_Q) { s.dropped++; return; }
    memcpy(s.q + s.qlen, s.line, (size_t)n);
    s.qlen += n;
    s.q_rows++;
}

static void log_reset(void)
{
    s.log_gen++;
    s.log_failed = false;
    s.log_stage = 0;
    s.dir_stage = 0;
    s.path[0] = 0;
    s.written = s.dropped = 0;
}

static void set_log(bool on)
{
    if (on && !card_fitted()) {
        say(A(LAP_UI_WARN), "no card in the slot: put one in, LOG l");
        return;
    }
    s.p.log_on = on;
    log_reset();
    s.qlen = s.q_rows = 0;
    if (on) say(A(LAP_UI_LIVE), "saving each carrier to the card");
    else say(LAP_UI_DIM, "LOG off: nothing more goes to the card");
    prefs_changed();
}

static void log_key(void)
{
    if (s.p.log_on && s.log_failed) {
        log_reset();
        say(LAP_UI_DIM, "trying the card again");
        return;
    }
    set_log(!s.p.log_on);
}

static void new_file(void)
{
    if (!s.p.log_on) { say(A(LAP_UI_WARN), "LOG is off: SAVE TO CARD turns it on"); return; }
    log_reset();
    say(LAP_UI_DIM, "a new file starts now");
}

static void export_now(void)
{
    if (s.exp_buf || s.job_kind == JOB_EXPORT) { say(LAP_UI_DIM, "an export is already on its way"); return; }
    if (!s.ring.n) { say(A(LAP_UI_WARN), "nothing to export yet"); return; }
    if (!card_fitted()) { say(A(LAP_UI_WARN), "no card in the slot: put one in, EXPORT x"); return; }
    const size_t cap = sizeof(SENTRY_CSV_HEADER) + (size_t)s.ring.n * SENTRY_CSV_LINE;
    s.exp_buf = malloc(cap);
    if (!s.exp_buf) { say(A(LAP_UI_ALARM), "no memory for the export"); return; }
    s.exp_len = sentry_csv_ring(&s.ring, s.exp_buf, cap);
    if (s.exp_len <= 0) {
        free(s.exp_buf);
        s.exp_buf = NULL;
        say(A(LAP_UI_ALARM), "the export did not fit");
        return;
    }
    s.exp_rows = s.ring.n;
    lap_time(&s.t_now);
    const lap_time_t *t = &s.t_now;
    sentry_csv_name(s.exp_path, sizeof(s.exp_path), CARD_DIR, "sentry-export", t->year, t->month, t->day, t->hour,
                    t->minute, t->second);
    say(LAP_UI_DIM, "exporting %d carriers", s.exp_rows);
}

static void clear_list(void)
{
    sentry_ring_clear(&s.ring);
    sentry_day_clear(&s.day);
    s.det.blips = 0;
    s.sel_seq = s.seen = 0;
    s.top = 0;
    say(LAP_UI_DIM, "list and counts cleared");
}

/* ---- what happened -------------------------------------------------------------- */

static bool quiet_now(void)
{
    return s.p.quiet_on && sentry_quiet_hour(s.t_now.hour, s.p.quiet_from, s.p.quiet_until);
}

static void tell(bool up)
{
    const sentry_ev_t *e = &s.det.ev;
    char mhz[16];
    fmt_mhz(mhz, sizeof(mhz), e->freq_hz);
    lap_decoded_t *d = &s.out;
    memset(d, 0, sizeof(*d));
    d->kind = LAP_EV_TEXT;
    d->address = (uint32_t)(e->freq_hz / 1000u);      /* the channel, in kHz */
    snprintf(d->from, sizeof(d->from), "SENTRY");
    if (up)
        snprintf(d->text, sizeof(d->text), "carrier up %s MHz +%d dB%s", mhz, (int)e->peak_db, is_new(e) ? ", never at this hour" : "");
    else
        snprintf(d->text, sizeof(d->text), "carrier down %s MHz after %lu.%lu s, peak +%d dB", mhz,
                 (unsigned long)(e->len_ms / 1000u), (unsigned long)(e->len_ms / 100u % 10u), (int)e->peak_db);
    lap_emit(d);                                    /* on the board's timeline, tagged "sentry" */
}

static void ping(void)
{
    const sentry_ev_t *e = &s.det.ev;
    char mhz[16];
    if (s.p.new_only && !is_new(e)) return;
    fmt_mhz(mhz, sizeof(mhz), e->freq_hz);
    if (s.p.after_s)
        snprintf(s.notice, sizeof(s.notice), "%s MHz +%d dB, up %lu s", mhz, (int)e->peak_db,
                 (unsigned long)(sentry_det_len(&s.det) / 1000u));
    else
        snprintf(s.notice, sizeof(s.notice), "%s MHz +%d dB", mhz, (int)e->peak_db);
    if (s.p.alert) lap_alert(is_new(e) ? "NEVER AT THIS HOUR" : "CARRIER UP", s.notice, LAP_ALERT_WARN);
    else if (s.p.notify) lap_notify(is_new(e) ? "NEVER AT THIS HOUR" : "CARRIER UP", s.notice);
}

static void stamp(void)
{
    sentry_ev_t *e = &s.det.ev;
    lap_time(&s.t_start);
    e->year = (uint16_t)s.t_start.year;
    e->month = (uint8_t)s.t_start.month;
    e->day = (uint8_t)s.t_start.day;
    e->hour = (uint8_t)s.t_start.hour;
    e->minute = (uint8_t)s.t_start.minute;
    e->second = (uint8_t)s.t_start.second;
    e->clock_set = s.t_start.synced;
    e->freq_hz = s.p.watch_hz;
    e->width_hz = WIDTH_HZ[s.p.width];
    e->floor_db = s.floor_db;
    const lap_radio_info_t *r = cur_radio();
    snprintf(e->radio, sizeof(e->radio), "%s", r ? r->name : "");
}

static void finish(void)
{
    const sentry_ev_t *e = sentry_ring_push(&s.ring, &s.det.ev);
    sentry_day_add(&s.day, e);
    tell(false);
    if (s.p.log_on) queue_line(e);
}

/* One spectrum line, if a new one is waiting: the service tick, or the
   screen when the service is off. A few hundred operations, no waiting. */
static void watch(void)
{
    const uint32_t now = lap_millis();
    if (s.h <= 0 || lap_rx_state(s.h) < 0) {
        if (now - s.retry_ms > 2000) { s.retry_ms = now; open_rx(); }
        return;
    }
    uint32_t seq = 0;
    if (lap_rx_spectrum(s.h, s.db, BINS, &seq) != BINS || seq == s.seq) return;
    s.seq = seq;
    float sum = 0;
    for (int i = 0; i < BINS; i++) sum += s.db[i];
    const float mean = sum / BINS;
    s.floor_db = s.floor_db == 0 ? mean : s.floor_db * 0.95f + mean * 0.05f;
    /* The channel sits WATCH_OFFSET above the centre: its bins, +- half the width. */
    const int at = (int)(((int64_t)WATCH_OFFSET + s.rate / 2) * BINS / s.rate);
    int half = (int)((uint64_t)WIDTH_HZ[s.p.width] * BINS / s.rate / 2);
    if (half < 1) half = 1;
    float mx = -200;
    for (int i = at - half; i <= at + half; i++)
        if (i >= 0 && i < BINS && s.db[i] > mx) mx = s.db[i];
    s.level = mx - s.floor_db;
    memmove(s.hist, s.hist + 1, sizeof(s.hist) - sizeof(s.hist[0]));
    memmove(s.tape, s.tape + 1, sizeof(s.tape) - 1);
    s.hist[HIST - 1] = s.level < 0 ? 0 : s.level;
    s.det.threshold = (float)s.p.threshold;
    s.det.hold_ms = s.p.hold_ds * 100u;
    s.det.min_ms = s.p.min_ds * 100u;
    const int ev = sentry_det_feed(&s.det, now, s.level);
    if (ev & SENTRY_START) stamp();
    learn(now);
    if (ev & SENTRY_COUNTED) {
        sentry_ev_t *e = &s.det.ev;
        int seen = 0, of = 0;
        const uint32_t day = e->clock_set ? lap_week_day(e->year, e->month, e->day) : 0;
        e->is = day ? (uint8_t)lap_week_is(&s.week, day, e->hour, &seen, &of) : LAP_WEEK_LEARNING;
        e->is_seen = (uint8_t)seen; e->is_of = (uint8_t)of;
        if (day) lap_week_hit(&s.week, day, e->hour, 1, 0);
        s.told = false;
        tell(true);
    }
    if (s.det.counted && !s.told && sentry_det_len(&s.det) >= s.p.after_s * 1000u) {
        s.told = true;
        lap_time(&s.t_now);
        if (!quiet_now()) ping();
    }
    if (ev & SENTRY_DOWN) finish();
    if (s.det.up) s.heard_ms = now;
    s.tape[HIST - 1] = s.det.up;
}

static void cut(void)
{
    if (sentry_det_stop(&s.det) & SENTRY_DOWN) finish();
}

static void tick(void)
{
    watch();
    card_step();
}
static void stopped(void)
{
    cut();
    card_last();
    close_rx();       /* the board would close it too */
}
static void start_service(void)
{
    s.svc = (lap_service_t){ tick, stopped, 200 };
    if (lap_service_start(&s.svc) != LAP_SVC_OK) snprintf(s.why, sizeof(s.why), "background not allowed");
}

/* ---- OPTIONS and the keypad --------------------------------------------------------- */

enum {
    OPT_THRESHOLD, OPT_WIDTH, OPT_HOLD, OPT_MINLEN, OPT_NOTIFY, OPT_ALERT, OPT_AFTER, OPT_QUIET, OPT_QFROM,
    OPT_QUNTIL, OPT_LOG, OPT_NEWFILE, OPT_EXPORT, OPT_CLEAR, OPT_FREQ, OPT_RADIO, OPT_NEW, OPT_FORGET
};
static double opt_get(int id)
{
    switch (id) {
    case OPT_THRESHOLD: return s.p.threshold;
    case OPT_WIDTH: return s.p.width;
    case OPT_HOLD: return s.p.hold_ds / 10.0;
    case OPT_MINLEN: return s.p.min_ds / 10.0;
    case OPT_NOTIFY: return s.p.notify;
    case OPT_ALERT: return s.p.alert;
    case OPT_AFTER: return s.p.after_s;
    case OPT_QUIET: return s.p.quiet_on;
    case OPT_QFROM: return s.p.quiet_from;
    case OPT_QUNTIL: return s.p.quiet_until;
    case OPT_LOG: return s.p.log_on;
    case OPT_NEW: return s.p.new_only;
    case OPT_FREQ: return (double)(s.p.watch_hz / 1000u) / 1000.0;
    default: return 0;
    }
}
static void retune(uint64_t hz)
{
    cut();
    week_keep();
    s.p.watch_hz = hz;
    week_load();
    if (s.h > 0 && lap_rx_tune(s.h, hz - WATCH_OFFSET) != 0) open_rx();
}
static uint8_t clamp_u8(double v, int lo, int hi)
{
    int n = (int)(v + 0.5);
    if (v < 0) n = 0;
    return (uint8_t)(n < lo ? lo : n > hi ? hi : n);
}
static void opt_set(int id, double v)
{
    switch (id) {
    case OPT_THRESHOLD: s.p.threshold = clamp_u8(v, 6, 40); break;
    case OPT_WIDTH: s.p.width = clamp_u8(v, 0, NWIDTHS - 1); break;
    case OPT_HOLD: s.p.hold_ds = clamp_u8(v * 10.0, 5, 100); break;
    case OPT_MINLEN: s.p.min_ds = clamp_u8(v * 10.0, 0, 100); break;
    case OPT_NOTIFY: s.p.notify = v > 0.5; break;
    case OPT_ALERT: s.p.alert = v > 0.5; break;
    case OPT_AFTER: s.p.after_s = clamp_u8(v, 0, 60); break;
    case OPT_QUIET: s.p.quiet_on = v > 0.5; break;
    case OPT_QFROM: s.p.quiet_from = clamp_u8(v, 0, 23); break;
    case OPT_QUNTIL: s.p.quiet_until = clamp_u8(v, 0, 23); break;
    case OPT_NEW: s.p.new_only = v > 0.5; break;
    case OPT_FORGET:
        memset(&s.week, 0, sizeof(s.week));
        s.week_dirty = true;
        week_keep();
        say(LAP_UI_DIM, "this channel is learned afresh");
        return;
    case OPT_LOG: set_log(v > 0.5); return;
    case OPT_NEWFILE: new_file(); return;
    case OPT_EXPORT: export_now(); return;
    case OPT_CLEAR: clear_list(); return;
    case OPT_RADIO: s.want_radio = true; lap_options_close(); return;
    case OPT_FREQ: retune((uint64_t)(v * 1e6 + 0.5)); break;
    default: return;
    }
    prefs_changed();
}
static const lap_opt_t DETECT_ROWS[] = {
    { .label = "THRESHOLD", .kind = LAP_OPT_LEVEL, .id = OPT_THRESHOLD, .lo = 6, .hi = 40, .step = 3, .unit = "dB" },
    { .label = "CHANNEL WIDTH", .kind = LAP_OPT_CYCLE, .id = OPT_WIDTH, .names = WIDTHS, .n = NWIDTHS },
    { .label = "HOLD TIME", .kind = LAP_OPT_LEVEL, .id = OPT_HOLD, .lo = 0.5, .hi = 10, .step = 0.5, .unit = "s" },
    { .label = "SHORTEST", .kind = LAP_OPT_LEVEL, .id = OPT_MINLEN, .lo = 0, .hi = 10, .step = 0.5, .unit = "s" },
};
static const lap_opt_t TELL_ROWS[] = {
    { .label = "NOTICE", .kind = LAP_OPT_TOGGLE, .id = OPT_NOTIFY },
    { .label = "ODD HOURS", .kind = LAP_OPT_TOGGLE, .id = OPT_NEW },
    { .label = "AS ALERT", .kind = LAP_OPT_TOGGLE, .id = OPT_ALERT },
    { .label = "UP AT LEAST", .kind = LAP_OPT_LEVEL, .id = OPT_AFTER, .lo = 0, .hi = 60, .step = 1, .unit = "s" },
    { .label = "QUIET HOURS", .kind = LAP_OPT_TOGGLE, .id = OPT_QUIET },
    { .label = "QUIET FROM", .kind = LAP_OPT_LEVEL, .id = OPT_QFROM, .lo = 0, .hi = 23, .step = 1, .unit = "o'clock" },
    { .label = "QUIET UNTIL", .kind = LAP_OPT_LEVEL, .id = OPT_QUNTIL, .lo = 0, .hi = 23, .step = 1, .unit = "o'clock" },
};
static const lap_opt_t LOG_ROWS[] = {
    { .label = "SAVE TO CARD", .kind = LAP_OPT_TOGGLE, .id = OPT_LOG },
    { .label = "NEW FILE", .kind = LAP_OPT_ACTION, .id = OPT_NEWFILE },
    { .label = "EXPORT LIST NOW", .kind = LAP_OPT_ACTION, .id = OPT_EXPORT },
    { .label = "CLEAR LIST", .kind = LAP_OPT_ACTION, .id = OPT_CLEAR, .step = LAP_OPT_ERASES },
    { .label = "FORGET DAYS", .kind = LAP_OPT_ACTION, .id = OPT_FORGET, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t DETECT_LIST = { "DETECT", DETECT_ROWS, 4, NULL, NULL };
static const lap_opt_list_t TELL_LIST = { "TELL ME", TELL_ROWS, 7, NULL, NULL };
static const lap_opt_list_t LOG_LIST = { "LOG", LOG_ROWS, 5, NULL, NULL };
static void open_options(void)
{
    const lap_radio_info_t *r = cur_radio();
    snprintf(s.radio_label, sizeof(s.radio_label), "RADIO: %s", r ? r->name : "NONE");
    s.rows[0] = (lap_opt_t){ .label = "DETECT", .kind = LAP_OPT_MENU, .sub = &DETECT_LIST };
    s.rows[1] = (lap_opt_t){ .label = "TELL ME", .kind = LAP_OPT_MENU, .sub = &TELL_LIST };
    s.rows[2] = (lap_opt_t){ .label = "LOG", .kind = LAP_OPT_MENU, .sub = &LOG_LIST };
    s.rows[3] = (lap_opt_t){ .label = "CHANNEL", .kind = LAP_OPT_NUMBER, .id = OPT_FREQ, .lo = r ? r->min_hz / 1e6 : 1,
                             .hi = r ? r->max_hz / 1e6 : 6000, .unit = "MHz" };
    s.rows[4] = (lap_opt_t){ .label = s.radio_label, .kind = LAP_OPT_ACTION, .id = OPT_RADIO, .step = LAP_OPT_OPENS };
    s.options = (lap_opt_list_t){ "SENTRY", s.rows, 5, opt_get, opt_set };
    lap_options_open(&s.options);
}
static void typed(double mhz)
{
    retune((uint64_t)(mhz * 1e6 + 0.5));
    prefs_changed();
}

static void radio_picked(int index)
{
    if (index < 0 || index >= s.nradios) return;
    s.radio = index;
    snprintf(s.p.radio, sizeof(s.p.radio), "%s", s.radios[index].name);
    prefs_changed();
    cut();
    open_rx();
}
static void choose_radio(void)
{
    s.nradios = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if (s.nradios <= 0) { say(A(LAP_UI_WARN), "no radios on this board"); return; }
    if (!lap_picker_open("RADIO", radio_picked)) return;
    for (int i = 0; i < s.nradios; i++) {
        const lap_radio_info_t *r = &s.radios[i];
        if (usable(r))
            snprintf(s.detail, sizeof(s.detail), "%lu-%lu MHz", (unsigned long)(r->min_hz / 1000000u),
                     (unsigned long)(r->max_hz / 1000000u));
        else
            snprintf(s.detail, sizeof(s.detail), "%s", r->why[0] ? r->why : "no spectrum");
        lap_picker_add(r->name, s.detail);
    }
    if (s.radio >= 0) lap_picker_select(s.radio);
}

/* ---- the screen ------------------------------------------------------------------------ */

static int put(int x, int y, const char *txt, uint8_t attr)
{
    lap_put_str(x, y, txt, attr);
    return x + (int)strlen(txt);
}

static bool fit(int *x, int y, int end, const char *txt, uint8_t attr)
{
    const int n = (int)strlen(txt);
    if (*x + n > end) return false;
    lap_put_str(*x, y, txt, attr);
    *x += n;
    return true;
}

static bool live_up(void) { return s.det.up && s.det.counted; }

static uint32_t on_air_today(void)
{
    return s.day.on_ms + (live_up() ? sentry_det_len(&s.det) : 0);
}

/* The one that is up counts from the moment it does, not when it has ended. */
static unsigned long carriers_today(void) { return (unsigned long)s.day.count + live_up(); }

static const char *width_name(uint32_t hz)
{
    for (int i = 0; i < NWIDTHS; i++)
        if (WIDTH_HZ[i] == hz) return WIDTHS[i];
    return "?";
}

static void draw_status(int x, int y, int w)
{
    char t[48];
    const int end = x + w;
    if (s.msg_on && lap_millis() - s.msg_ms < 6000u) {
        lap_put_str(x, y, s.msg, s.msg_attr);
        return;
    }
    if (s.log_failed) {
        snprintf(t, sizeof(t), "card failed (%d): is one in?", s.card_err);
        lap_put_str(x, y, t, A(LAP_UI_ALARM));
        return;
    }
    if (!s.p.log_on) return;
    int cx = x;
    if (!fit(&cx, y, end, "LOG on ", A(LAP_UI_LIVE))) return;
    if (s.log_stage != 3) {
        fit(&cx, y, end, "opening the card", LAP_UI_DIM);
        return;
    }
    if (strlen(s.path) > sizeof(CARD_DIR)) fit(&cx, y, end, s.path + sizeof(CARD_DIR), A(LAP_UI_VALUE));
    snprintf(t, sizeof(t), " %lu written", (unsigned long)s.written);
    if (!fit(&cx, y, end, t, LAP_UI_TEXT)) return;
    if (s.dropped) {
        snprintf(t, sizeof(t), " %lu lost", (unsigned long)s.dropped);
        fit(&cx, y, end, t, A(LAP_UI_WARN));
    }
}

static cols_t row_cols(int x, int w)
{
    cols_t c = { w >= 60 ? 8 : 6, -1, -1, -1, -1 };
    const int end = x + w;
    int cx = x + 26 + c.gw;
    if (cx + 9 <= end) { c.floor = cx; cx += 10; }
    if (cx + 8 <= end) { c.mhz = cx; cx += 9; }
    if (cx + 8 <= end) { c.width = cx; cx += 10; }
    if (cx + 7 <= end) c.radio = cx;
    return c;
}

static void draw_row_head(int x, int y, cols_t c)
{
    lap_put_str(x + 2, y, "TIME", LAP_UI_DIM);
    lap_put_str(x + 11, y, "LENGTH", LAP_UI_DIM);
    lap_put_str(x + 18, y, "PEAK", LAP_UI_DIM);
    lap_put_str(x + 25, y, "LEVEL", LAP_UI_DIM);
    if (c.floor >= 0) lap_put_str(c.floor, y, "FLOOR", LAP_UI_DIM);
    if (c.mhz >= 0) lap_put_str(c.mhz, y, "MHz", LAP_UI_DIM);
    if (c.width >= 0) lap_put_str(c.width, y, "WIDTH", LAP_UI_DIM);
    if (c.radio >= 0) lap_put_str(c.radio, y, "RADIO", LAP_UI_DIM);
}

static void draw_event_row(int x, int y, const sentry_ev_t *e, bool live, bool sel, cols_t c)
{
    char t[24];
    const uint8_t ta = live || sel ? LAP_UI_TEXT : LAP_UI_DIM;
    lap_put_cell(x, y, live ? '^' : sel ? '>' : ' ', live ? A(LAP_YELLOW | LAP_BRIGHT) : A(LAP_UI_VALUE));
    if (is_new(e)) lap_put_cell(x + 1, y, '!', A(LAP_RED | LAP_BRIGHT));
    snprintf(t, sizeof(t), "%02u:%02u:%02u", e->hour, e->minute, e->second);
    lap_put_str(x + 2, y, t, is_new(e) ? A(LAP_RED | LAP_BRIGHT) : ta);
    sentry_fmt_len(t, sizeof(t), e->len_ms);
    lap_put_str(x + 17 - (int)strlen(t), y, t, live ? A(LAP_UI_LIVE) : LAP_UI_TEXT);
    snprintf(t, sizeof(t), "+%d dB", (int)(e->peak_db + 0.5f));
    lap_put_str(x + 18, y, t, A(e->peak_db >= 30.0f ? LAP_YELLOW | LAP_BRIGHT : LAP_YELLOW));
    const int n = sentry_env_points(e, s.gpts, c.gw * 2);
    if (n) lap_ui_history(x + 25, y, c.gw, 1, s.gpts, n, 0, e->peak_db + 1.0f, live ? LAP_YELLOW | LAP_BRIGHT : LAP_CYAN | LAP_BRIGHT);
    if (c.floor >= 0) {
        snprintf(t, sizeof(t), "%d dBFS", (int)e->floor_db);
        lap_put_str(c.floor, y, t, LAP_UI_DIM);
    }
    if (c.mhz >= 0) {
        fmt_mhz(t, sizeof(t), e->freq_hz);
        lap_put_str(c.mhz, y, t, LAP_UI_DIM);
    }
    if (c.width >= 0) lap_put_str(c.width, y, width_name(e->width_hz), LAP_UI_DIM);
    if (c.radio >= 0) lap_put_str(c.radio, y, e->radio, A(LAP_MAGENTA));
}

static void draw_detail(int x, int y, int w, const sentry_ev_t *e, bool live)
{
    char t[48];
    const int end = x + w;
    int cx = x + 1;
    if (live) snprintf(t, sizeof(t), "ON AIR  ");
    else snprintf(t, sizeof(t), "#%lu  ", (unsigned long)e->seq);
    fit(&cx, y, end, t, live ? A(LAP_YELLOW | LAP_BRIGHT) : A(LAP_UI_VALUE));
    if (w >= 70) snprintf(t, sizeof(t), "%04u-%02u-%02u %02u:%02u:%02u  ", e->year, e->month, e->day, e->hour, e->minute, e->second);
    else snprintf(t, sizeof(t), "%02u-%02u %02u:%02u:%02u  ", e->month, e->day, e->hour, e->minute, e->second);
    if (fit(&cx, y, end, t, e->clock_set ? LAP_UI_TEXT : A(LAP_UI_WARN))) {
        snprintf(t, sizeof(t), "%lu.%06lu MHz  ", (unsigned long)(e->freq_hz / 1000000u),
                 (unsigned long)(e->freq_hz % 1000000u));
        if (fit(&cx, y, end, t, A(LAP_UI_VALUE))) {
            snprintf(t, sizeof(t), "%s wide", width_name(e->width_hz));
            if (!fit(&cx, y, end, t, LAP_UI_DIM)) fit(&cx, y, end, width_name(e->width_hz), LAP_UI_DIM);
        }
    }
    cx = x + 1;
    y++;
    if (!fit(&cx, y, end, "on air ", LAP_UI_DIM)) return;
    sentry_fmt_len(t, sizeof(t), e->len_ms);
    if (!fit(&cx, y, end, t, live ? A(LAP_UI_LIVE) : LAP_UI_TEXT)) return;
    if (!fit(&cx, y, end, "  peak ", LAP_UI_DIM)) return;
    snprintf(t, sizeof(t), "+%.1f dB", (double)e->peak_db);
    if (!fit(&cx, y, end, t, A(LAP_YELLOW | LAP_BRIGHT))) return;
    if (!fit(&cx, y, end, " over ", LAP_UI_DIM)) return;
    snprintf(t, sizeof(t), "%.1f dBFS", (double)e->floor_db);
    if (!fit(&cx, y, end, t, LAP_UI_TEXT)) return;
    if (e->radio[0]) {
        snprintf(t, sizeof(t), "  %s", e->radio);
        fit(&cx, y, end, t, A(LAP_MAGENTA | LAP_BRIGHT));
    }
}

static int sel_index(void)
{
    if (!s.ring.n) return -1;
    if (!s.sel_seq) return 0;
    const int i = (int)(s.ring.total - s.sel_seq);
    return i >= 0 && i < s.ring.n ? i : 0;
}
static void move_sel(int d)
{
    if (!s.ring.n) return;
    int i = sel_index() + d;
    if (i < 0) i = 0;
    if (i >= s.ring.n) i = s.ring.n - 1;
    s.sel_seq = i ? s.ring.total - (uint32_t)i : 0;
}

static void read_timeline(uint32_t now)
{
    /* The board's timeline as any reader sees it: what was decoded, and by
       whom (SENTRY's own carry "sentry"). Read every frame, kept in a ring. */
    while (lap_event_next(&s.in) == 1) {
        s.log_head = (s.log_head + 1) % LOG;
        snprintf(s.log[s.log_head].text, sizeof(s.log[0].text), "%.79s", s.in.text);
        lap_event_source(s.log[s.log_head].source, sizeof(s.log[0].source));
        s.log[s.log_head].at_ms = now;
        if (s.logged < LOG) s.logged++;
    }
}

static void rule(int x, int y, int w, const char *name, const char *right)
{
    const int n = (int)strlen(name), r = (int)strlen(right);
    lap_hline(x, y, w, '=', A(LAP_UI_FRAME));
    lap_put_cell(x + 2, y, ' ', LAP_UI_TEXT);
    lap_put_str(x + 3, y, name, LAP_UI_TEXT);
    lap_put_cell(x + 3 + n, y, ' ', LAP_UI_TEXT);
    if (!r || r + n + 9 > w) return;
    lap_put_cell(x + w - r - 3, y, ' ', LAP_UI_DIM);
    lap_put_str(x + w - r - 2, y, right, LAP_UI_DIM);
    lap_put_cell(x + w - 2, y, ' ', LAP_UI_DIM);
}
static void ago_text(char *o, size_t cap, uint32_t ms)
{
    const uint32_t sec = ms / 1000u;
    if (sec < 100) snprintf(o, cap, "%lu s", (unsigned long)sec);
    else if (sec < 6000) snprintf(o, cap, "%lu min", (unsigned long)(sec / 60u));
    else snprintf(o, cap, "%lu h", (unsigned long)(sec / 3600u));
}
static void rail(int W)
{
    const lap_radio_info_t *r = cur_radio();
    const bool quiet = quiet_now(), svc = lap_service_running();
    s.left[0] = (lap_chip_t){ svc ? "WATCHING" : "ON SCREEN", true, svc ? LAP_UI_LIVE : LAP_UI_WARN };
    s.left[1] = (lap_chip_t){ quiet ? "QUIET HRS" : s.p.new_only ? "TELLS NEW" : s.p.alert ? "ALERT" : "NOTICE", (s.p.alert || s.p.notify) && !quiet, LAP_CYAN };
    s.left[2] = (lap_chip_t){ s.log_failed ? "LOG FAIL" : "LOG", s.p.log_on, s.log_failed ? LAP_UI_ALARM : LAP_UI_LIVE };
    s.right[0] = (lap_chip_t){ r ? r->name : "NO RADIO", r != NULL, LAP_MAGENTA };
    lap_ui_rail(0, 0, W, s.left, 3, s.right, 1);
}

/* On the air or not, and whether that is usual now. Rows used. */
static int draw_answer(int x, int y, int w, bool big)
{
    char t[64], u[48];
    const uint32_t now = lap_millis(), day = today();
    const bool up = live_up(), radio = s.h > 0 && s.seq;
    const sentry_ev_t *e = &s.det.ev;
    int seen = 0, of = 0;
    const int is = up ? e->is : day ? lap_week_is(&s.week, day, s.t_now.hour, &seen, &of) : LAP_WEEK_LEARNING;
    if (up) { seen = e->is_seen; of = e->is_of; }
    const uint8_t hue = !radio ? LAP_UI_WARN : up ? is >= LAP_WEEK_NEW ? LAP_RED | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT;
    const char *word = !radio ? "NO RADIO" : up ? is >= LAP_WEEK_NEW ? "NEW" : "ON AIR" : "QUIET";
    fmt_mhz(u, sizeof(u), s.p.watch_hz);
    int at = y;
    if (big) {
        int cx = x + 1;
        for (const char *c = word; *c; c++) { if (*c != ' ') lap_big_char(cx, y, *c, A(hue)); cx += *c == ' ' ? 2 : 4; }
        cx += 2;
        const int cw = x + w - cx;
        snprintf(t, sizeof(t), "%.*s MHz", cw - 4, u);
        lap_put_str(cx, y, t, A(LAP_UI_VALUE));
        snprintf(t, sizeof(t), "%s wide", width_name(WIDTH_HZ[s.p.width]));
        lap_put_str(cx, y + 1, t, LAP_UI_DIM);
        if (radio) {
            snprintf(t, sizeof(t), up ? "%+d dB peak" : "%+d dB", (int)(up ? e->peak_db : s.level));
            lap_put_str(cx, y + 2, t, up ? A(hue) : LAP_UI_TEXT);
            snprintf(t, sizeof(t), "trips at +%d", s.p.threshold);
            if (!up && cw > 24) lap_put_str(cx + 9, y + 2, t, LAP_UI_DIM);
            ago_text(u, sizeof(u), up ? sentry_det_len(&s.det) : now - (s.heard_ms ? s.heard_ms : s.open_ms));
            snprintf(t, sizeof(t), up ? "for %s" : s.heard_ms ? "last one %s ago" : "nothing for %s", u);
            lap_put_str(cx, y + 3, t, LAP_UI_TEXT);
        } else {
            snprintf(t, sizeof(t), "%.*s", cw, s.why[0] ? s.why : "opening");
            lap_put_str(cx, y + 2, t, A(LAP_UI_WARN));
        }
        at = y + 6;
    } else {
        int cx = put(x + 1, y, word, A(hue));
        if (radio) { snprintf(t, sizeof(t), "  %+d dB", (int)(up ? e->peak_db : s.level)); cx = put(cx, y, t, LAP_UI_TEXT); }
        if (up) { ago_text(t, sizeof(t), sentry_det_len(&s.det)); fit(&cx, y, x + w, "  ", 0); fit(&cx, y, x + w, t, LAP_UI_TEXT); }
        snprintf(t, sizeof(t), "%s MHz", u);
        lap_put_str(x + w - 1 - (int)strlen(t), y, t, A(LAP_UI_VALUE));
        at = y + 1;
    }
    if (!day) { lap_put_str(x + 1, at, "CLOCK NOT SET: the days are not learned", A(LAP_UI_WARN)); return at + 1 - y; }
    usual_text(t, sizeof(t), is, seen, of, up ? e->hour : s.t_now.hour, lap_week_weekday(day));
    if (!up && is == LAP_WEEK_NEW) snprintf(t, sizeof(t), "quiet at %02d:00 on all %d days before", s.t_now.hour, of);
    if (!up && is == LAP_WEEK_NEW_DAY) snprintf(t, sizeof(t), "quiet at %02d:00 on all %d %ss before", s.t_now.hour, of, DAYS[lap_week_weekday(day)]);
    lap_put_str(x + 1, at, t, up ? is == LAP_WEEK_LEARNING ? LAP_UI_DIM : A(hue) : LAP_UI_TEXT);
    at++;
    const int next = lap_week_next(&s.week, day, s.t_now.hour, &seen, &of);
    if (next >= 0) {
        snprintf(t, sizeof(t), "next usual at %02d:00, %d of %d days", next, seen, of);
        lap_put_str(x + 1, at, t, A(LAP_CYAN | LAP_BRIGHT));
    } else {
        const int n = lap_week_learned(&s.week, day);
        snprintf(t, sizeof(t), n < LAP_WEEK_ENOUGH ? "%d of %d days learned, nothing is called new" : "%d days learned, no hour is regular", n, LAP_WEEK_ENOUGH);
        lap_put_str(x + 1, at, t, LAP_UI_DIM);
    }
    return at + 1 - y;
}

static void draw_level(int x, int y, int w, int h)
{
    lap_ui_history(x, y, w, h - 1, s.hist, HIST, 0, 60, s.det.up ? LAP_YELLOW | LAP_BRIGHT : LAP_CYAN | LAP_BRIGHT);
    for (int c = 0; c < w; c++) {
        const int i = HIST - (w - c) * 2;               /* two lines a cell, newest right, as the history */
        const bool on = (i >= 0 && s.tape[i]) || (i + 1 >= 0 && i + 1 < HIST && s.tape[i + 1]);
        lap_put_cell(x + c, y + h - 1, on ? '=' : '-', on ? A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_FAINT);
    }
}

/* What the picked cell of the week holds, or this hour: 4 short lines, or one. */
static void draw_cell(int x, int y, int w, bool lines)
{
    const uint32_t day = today();
    if (!day) return;
    const int row = s.pick >= 0 ? s.pick / 24 : lap_week_weekday(day), h = s.pick >= 0 ? s.pick % 24 : s.t_now.hour;
    const uint32_t last = lap_week_row_day(day, row);
    int n = 0, yes = 0, times = 0;
    uint32_t air = 0;
    for (int back = 0; back < LAP_WEEK_DAYS; back += 7) {
        const lap_week_day_t *d = lap_week_at(&s.week, last - (uint32_t)back);
        if (!d || (!d->look_min[h] && !d->count[h])) continue;
        n++; yes += d->count[h] || d->air_s[h]; times += d->count[h]; air += d->air_s[h];
    }
    char a[24], b[24], c[24], e[24];
    snprintf(a, sizeof(a), "%.3s %02d:00", DAYS[row], h);
    snprintf(b, sizeof(b), n ? "on %d of %d" : "not listened", yes, n);
    snprintf(c, sizeof(c), "%d carrier%s", times, times == 1 ? "" : "s");
    sentry_fmt_len(e, sizeof(e), air * 1000u);
    if (!lines) {
        int cx = put(x, y, a, s.pick >= 0 ? A(LAP_UI_VALUE) : LAP_UI_TEXT);
        const int end = x + w;
        fit(&cx, y, end, "  ", 0); fit(&cx, y, end, b, LAP_UI_TEXT);
        if (times) { fit(&cx, y, end, "  ", 0); fit(&cx, y, end, c, LAP_UI_TEXT); fit(&cx, y, end, "  ", 0); fit(&cx, y, end, e, A(LAP_UI_LIVE)); }
        return;
    }
    lap_put_str(x, y, a, s.pick >= 0 ? A(LAP_UI_VALUE) : LAP_UI_TEXT);
    lap_put_str(x, y + 1, b, LAP_UI_TEXT);
    if (times) { lap_put_str(x, y + 2, c, LAP_UI_TEXT); lap_put_str(x, y + 3, e, A(LAP_UI_LIVE)); }
}
static int draw_week(int x, int y, int w)               /* 9 rows, 10 with the words under it */
{
    char t[32];
    const uint32_t day = today();
    snprintf(t, sizeof(t), "%d days learned", day ? lap_week_learned(&s.week, day) : 0);
    rule(x, y, w, "THE WEEK", t);
    const int cw = w >= 52 ? 2 : 1;
    const bool beside = w - 5 - cw * 24 >= 14;
    s.wx = beside ? x + 1 : x; s.wy = y + 1; s.wcw = cw;
    lap_week_draw(&s.week, s.wx, s.wy, cw, day ? day : 4, s.pick);
    lap_week_axis(s.wx, y + 8, cw, s.t_now.hour, LAP_UI_DIM);
    draw_cell(beside ? s.wx + 5 + cw * 24 : x + 1, beside ? y + 1 : y + 9, beside ? 14 : w - 2, beside);
    return beside ? 9 : 10;
}
static void draw_days(int x, int y, int w, int rows)
{
    const uint32_t day = today();
    rule(x, y, w, "THE DAYS", "");
    if (!day) return;
    const int cw = w >= 52 ? 2 : 1;
    lap_week_dates(&s.week, x, y + 1, rows - 2, cw, day, -1);
    lap_week_axis(x, y + rows - 1, cw, s.t_now.hour, LAP_UI_DIM);
}

/* The newest carriers, as many as fit; a tap opens the list. */
static void draw_carriers(int x, int y, int w, int h)
{
    char t[48], a[16];
    sentry_fmt_len(a, sizeof(a), on_air_today());
    snprintf(t, sizeof(t), "%lu today, %s", carriers_today(), a);
    rule(x, y, w, "CARRIERS", t);
    int ry = y + 1, left = h - 1;
    if (s.log_failed || (s.msg_on && lap_millis() - s.msg_ms < 6000u) || (s.p.log_on && h > 6)) { draw_status(x + 1, ry++, w - 2); left--; }
    const cols_t c = row_cols(x, w);
    if (left > 3) { draw_row_head(x, ry++, c); left--; }
    if (live_up() && left > 0) { draw_event_row(x, ry++, &s.det.ev, true, false, c); left--; }
    for (int i = 0; i < left && i < s.ring.n; i++) draw_event_row(x, ry + i, sentry_ring_at(&s.ring, i), false, false, c);
    s.cbox_y0 = y; s.cbox_y1 = y + h - 1; s.cbox_w = x + w;
}

static int carrier_rows(int all)                        /* a short list leaves room for the days */
{
    int n = 3 + live_up() + s.ring.n + s.p.log_on;
    if (n < 6) n = 6;
    return n > all * 3 / 5 ? all * 3 / 5 : n;
}

static int day_rows(int most)                           /* as far back as something was listened to */
{
    const uint32_t day = today();
    int n = 5;
    for (int i = 5; day && i < LAP_WEEK_DAYS; i++) if (lap_week_at(&s.week, day - (uint32_t)i)) n = i + 1;
    return n + 2 < most ? n + 2 : most;
}

static void draw_watch(int W)
{
    const int H = s.ky;
    rail(W);
    if (W >= 90) {                                      /* sideways: now at the left, what is usual at the right */
        const int lw = 46, rx = lw + 2;
        const int y = 2 + draw_answer(0, 2, lw, true);
        rule(0, y + 1, lw, "LEVEL", "");
        draw_level(1, y + 2, lw - 2, H - y - 2);
        const int n = 1 + draw_week(rx, 1, W - rx);
        const int left = H - n - 1, want = carrier_rows(left);
        draw_carriers(rx, n + 1, W - rx, want);
        if (left - want >= 6) draw_days(rx, n + 2 + want, W - rx, left - want - 1);
        return;
    }
    const bool low = H < 40;
    int y = low ? 1 : 2;
    y += draw_answer(0, y, W, !low);
    if (!low) rule(0, ++y, W, "LEVEL", ""), y++;
    int lh = 3;
    if (!low) { const int rest = H - y - 12; lh = 7 + rest - carrier_rows(rest) - day_rows(30) - 9; lh = lh < 7 ? 7 : lh > 18 ? 18 : lh; }
    draw_level(1, y, W - 2, lh);
    y += lh + !low;
    y += draw_week(0, y, W) + !low;
    if (!low && H - y > 16) { const int r = day_rows(H - y - 1 - carrier_rows(H - y)); draw_days(0, y, W, r); y += r + 1; }
    if (H - y >= 2) draw_carriers(0, y, W, H - y);
}

static void draw_events(int W)
{
    char t[64];
    rail(W);
    const bool side = W >= 90, low = s.ky < 40;
    const int w = side ? W - 54 : W;
    int x = 1, y = 1;
    if (s.day.count) {
        x = put(x, y, "longest ", LAP_UI_DIM);
        sentry_fmt_len(t, sizeof(t), s.day.longest_ms);
        x = put(x, y, t, LAP_UI_TEXT);
        snprintf(t, sizeof(t), " at %02u:%02u", s.day.longest_hour, s.day.longest_minute);
        x = put(x, y, t, LAP_UI_DIM);
        x = put(x, y, "  strongest ", LAP_UI_DIM);
        snprintf(t, sizeof(t), "+%d dB", (int)(s.day.strongest_db + 0.5f));
        put(x, y, t, A(LAP_YELLOW | LAP_BRIGHT));
        y++;
    }
    if (s.det.blips && w > 50) {
        snprintf(t, sizeof(t), "%lu too short to count", (unsigned long)s.det.blips);
        put(1, y++, t, LAP_UI_DIM);
    }
    if (side) draw_days(W - 52, 1, 52, s.ky - 1 < 30 ? s.ky - 1 : 30);
    else { const int all = s.ky - y - 5, rows = day_rows(low ? 7 : all - carrier_rows(all)); draw_days(0, y, W, rows); y += rows; }

    char a[16];
    sentry_fmt_len(a, sizeof(a), on_air_today());
    snprintf(s.title, sizeof(s.title), "%lu today, %s", carriers_today(), a);
    rule(0, y, w, "CARRIERS", s.title);
    y++;
    draw_status(1, y, w - 2);
    if (s.log_failed || s.p.log_on || (s.msg_on && lap_millis() - s.msg_ms < 6000u)) y++;
    const int dh = s.ky - y >= 12 ? 4 : 0;
    const cols_t c = row_cols(0, w);
    draw_row_head(0, y, c);
    int ly = y + 1, rows = s.ky - dh - ly;
    const bool live = live_up();
    if (live && rows > 0) { draw_event_row(0, ly++, &s.det.ev, true, false, c); rows--; }
    if (rows < 0) rows = 0;
    s.list_y = ly;
    s.list_rows = rows;
    const int sel = sel_index();
    if (sel >= 0 && sel < s.top) s.top = sel;
    if (sel >= 0 && rows > 0 && sel >= s.top + rows) s.top = sel - rows + 1;
    if (s.top > s.ring.n - rows) s.top = s.ring.n - rows;
    if (s.top < 0) s.top = 0;
    for (int i = 0; i < rows && s.top + i < s.ring.n; i++)
        draw_event_row(0, ly + i, sentry_ring_at(&s.ring, s.top + i), false, s.top + i == sel, c);
    if (rows > 0 && s.top > 0) lap_put_cell(w - 1, ly, '^', A(LAP_UI_VALUE));
    if (rows > 0 && s.top + rows < s.ring.n) lap_put_cell(w - 1, ly + rows - 1, 'v', A(LAP_UI_VALUE));
    const sentry_ev_t *e = sel >= 0 ? sentry_ring_at(&s.ring, sel) : live ? &s.det.ev : NULL;
    if (!dh || !e) return;
    lap_hline(0, s.ky - 4, w, '-', A(LAP_UI_FRAME));
    draw_detail(0, s.ky - 3, w, e, e == &s.det.ev);
    if (!e->clock_set) return;
    usual_text(t, sizeof(t), e->is, e->is_seen, e->is_of, e->hour, lap_week_weekday(lap_week_day(e->year, e->month, e->day)));
    lap_put_str(1, s.ky - 1, t, is_new(e) ? A(LAP_RED | LAP_BRIGHT) : LAP_UI_DIM);
}

static void draw(void)
{
    if (!lap_service_running()) watch();            /* without the service, only while open */
    card_step();
    const int W = lap_cols(), H = lap_rows();
    lap_clear(LAP_UI_DIM);
    lap_week_begin(lap_day_metric() ? 0 : 6);       /* a board on miles has weeks that begin on Sunday */
    s.kh = lap_ui_keys_rows(4);
    s.ky = H - s.kh;
    lap_time(&s.t_now);
    sentry_day_roll(&s.day, s.t_now.year, s.t_now.month, s.t_now.day);
    read_timeline(lap_millis());
    const int sw = lap_swipe();
    if (s.want_radio && !lap_options_showing()) {
        s.want_radio = false;
        choose_radio();
    }
    const bool svc = lap_service_running();
    s.wy = s.dy = -1;
    s.cbox_y0 = s.cbox_y1 = -1;
    if (s.page == PAGE_EVENTS) {
        const int step = s.list_rows > 2 ? s.list_rows - 1 : 1;
        if (sw == LAP_SWIPE_UP) move_sel(step);
        else if (sw == LAP_SWIPE_DOWN) move_sel(-step);
        s.seen = s.ring.total;
        draw_events(W);
    } else
        draw_watch(W);

    snprintf(s.key_text[0], sizeof(s.key_text[0]), "%s", svc ? "on" : "off");
    snprintf(s.key_text[1], sizeof(s.key_text[1]), "%lu today", carriers_today());
    s.keys[0] = (lap_btn_t){ "WATCH", s.key_text[0], 'w', svc, false, false };
    s.keys[1] = (lap_btn_t){ "EVENTS", s.key_text[1], 'e', s.page == PAGE_EVENTS, false, s.ring.total != s.seen };
    if (s.page == PAGE_EVENTS) {
        snprintf(s.key_text[2], sizeof(s.key_text[2]), "%s", s.log_failed ? "retry" : s.p.log_on ? "on" : "off");
        snprintf(s.key_text[3], sizeof(s.key_text[3]), "%d kept", s.ring.n);
        s.keys[2] = (lap_btn_t){ "LOG", s.key_text[2], 'l', s.p.log_on && !s.log_failed, false, false };
        s.keys[3] = (lap_btn_t){ "EXPORT", s.key_text[3], 'x', false, s.ring.n == 0, false };
    } else {
        fmt_mhz(s.key_text[2], sizeof(s.key_text[2]), s.p.watch_hz);
        s.keys[2] = (lap_btn_t){ "TUNE", s.key_text[2], 't', false, false, false };
        s.keys[3] = (lap_btn_t)LAP_BTN_OPTIONS;
    }
    lap_ui_keys(0, s.ky, W, s.kh, s.keys, 4, -1);
}

static bool events_key(lap_key_t k)
{
    const int page = s.list_rows > 2 ? s.list_rows - 1 : 1;
    switch (k) {
    case LAP_KEY_UP: case LAP_KEY_WHEEL_UP: move_sel(-1); return true;
    case LAP_KEY_DOWN: case LAP_KEY_WHEEL_DOWN: move_sel(1); return true;
    case LAP_KEY_PGUP: move_sel(-page); return true;
    case LAP_KEY_PGDN: move_sel(page); return true;
    case LAP_KEY_HOME: s.sel_seq = 0; return true;
    case LAP_KEY_END: move_sel(SENTRY_RING); return true;
    case LAP_KEY_BACK: s.page = PAGE_WATCH; return true;
    default: return false;
    }
}
static bool key(lap_key_t k, char ch)
{
    if (s.page == PAGE_EVENTS && events_key(k)) return true;
    if (s.page == PAGE_WATCH && s.wy >= 0) {            /* a cell of the week */
        const int at = s.pick >= 0 ? s.pick : (lap_week_weekday(today() ? today() : 4) * 24 + s.t_now.hour);
        int r = at / 24, h = at % 24;
        if (k == LAP_KEY_UP) r = (r + 6) % 7;
        else if (k == LAP_KEY_DOWN) r = (r + 1) % 7;
        else if (k == LAP_KEY_LEFT) h = (h + 23) % 24;
        else if (k == LAP_KEY_RIGHT) h = (h + 1) % 24;
        else r = -1;
        if (r >= 0) { s.pick = r * 24 + h; return true; }
        if (k == LAP_KEY_BACK && s.pick >= 0) { s.pick = -1; return true; }
    }
    if (k != LAP_KEY_CHAR) return false;
    switch (ch) {
    case 'w': if (lap_service_running()) lap_service_stop(); else start_service(); return true;
    case 'e':
        s.page = s.page == PAGE_EVENTS ? PAGE_WATCH : PAGE_EVENTS;
        s.sel_seq = 0;
        s.top = 0;
        return true;
    case 't': lap_numpad_open("CHANNEL", "MHz", (double)(s.p.watch_hz / 1000u) / 1000.0, typed); return true;
    case 'r': choose_radio(); return true;
    case 'l': log_key(); return true;
    case 'x': export_now(); return true;
    case 'o': open_options(); return true;
    default: return false;
    }
}
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return key(LAP_KEY_CHAR, s.keys[k].key);
    if (s.page == PAGE_EVENTS && row >= s.list_y && row < s.list_y + s.list_rows) {
        const int i = s.top + row - s.list_y;
        if (i < s.ring.n) s.sel_seq = i ? s.ring.total - (uint32_t)i : 0;
        return true;
    }
    if (s.page == PAGE_WATCH && s.wy >= 0) {
        const int at = lap_week_touch(s.wx, s.wy, 7, s.wcw, col, row);
        if (at >= 0) { s.pick = at == s.pick ? -1 : at; return true; }
    }
    if (s.page == PAGE_WATCH && s.cbox_y0 >= 0 && row >= s.cbox_y0 && row <= s.cbox_y1 && col < s.cbox_w) {
        s.page = PAGE_EVENTS;
        s.sel_seq = 0;
        s.top = 0;
        return true;
    }
    return row >= s.ky;
}

static void enter(void)
{
    if (s.ready) return;                      /* back from the background: all of it is still here */
    memset(&s, 0, sizeof(s));
    s.ready = true;
    s.radio = -1;
    s.job = -1;
    s.list_rows = 10;
    prefs_load();
    lap_time(&s.t_now);
    week_load();
    s.open_ms = lap_millis();
    sentry_det_init(&s.det, s.p.threshold, s.p.hold_ds * 100u, s.p.min_ds * 100u);
    lap_event_subscribe(LAP_EV_TEXT);         /* so the board keeps its timeline for readers */
    open_rx();
    start_service();
}
static void leave(void)
{
    if (lap_service_running()) return;        /* it goes on watching: keep the session */
    cut();
    card_last();
    close_rx();
    s.ready = false;
}

LAP_APP(.id = "sentry", .name = "SENTRY", .sub = "what is new at this hour", .version = "2.0.1",
        .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_GREEN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_SERVICE,
        .icon_art = { "   .-.    ", "  ( @ )   ", "   |=|    ", "   | |    ", "  /| |\\   ", " SENTRY   " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
