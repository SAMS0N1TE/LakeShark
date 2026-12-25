/* CARRIER LEVEL: how strong one frequency is, now, over the last minute, and
 * which way.
 *
 * The radio picked under RADIO (the LR2021 in the LoRa socket, or an SDR)
 * is tuned there, and the power of a 12.5 kHz channel at the tuning is read
 * from its I/Q every 2 ms: now, over the last whole second and since START,
 * in dB relative to the radio's full scale, with a bar.
 *
 * LIVE is the level itself with the last minute under it. TURN draws the level
 * round you while you turn: the pattern of the antenna in your hand, with a
 * second one kept behind it to compare. STATS is every minute of the run.
 *
 * Keys: s start/stop, r radio, v view, l log, n note, o options; on TURN
 * k keeps the turn, c clears it. */
#define LAP_TARGET_API_214
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "../burst/trial_page.h"
#include "meter.h"
#include "lap_polar.h"
#include <math.h>

/* A level bar rising out of a floor, with the peak tick over it. */
LAP_ICON_PX("....................",
            "....................",
            "..............e.....",
            "....................",
            "...........aa.......",
            "........aaaaa.......",
            ".....aaaaaaaa.......",
            "..aaaaaaaaaaa.......",
            "..aaaaaaaaaaa.......",
            "..aaaaaaaaaaa.......",
            "4444444444444444444.",
            "....................",
            "..b..b..b..b..b..b..",
            "....................",
            "....................",
            "....................",
            "....................",
            "....................");

#define READ_PAIRS 2048
#define VIEW_MS    250u
#define HIST_N     300          /* the history: 200 ms a value, a minute */
enum { LIVE, TURN, STATS, PAGES };
#define LV_ROOT    "/sdcard/lakeshark"
#define LV_DIR     LV_ROOT "/level"
#define CFG_SCHEMA 1u
#define NKEYS      6

static const char *const AVG_NAMES[] = { "2 ms", "20 ms", "100 ms", "200 ms", "1 s" };
static const uint16_t AVG_READS[] = { 1, 10, 50, 100, 500 };
static const char *const SIDE_NAMES[] = { "ABOVE", "BELOW" };
static const char *const HOLD_NAMES[] = { "5 s", "30 s", "1 min", "5 min" };
static const uint32_t HOLD_MS[] = { 5000u, 30000u, 60000u, 300000u };
static const char *const TELL_NAMES[] = { "NOTICE", "ALERT" };
static const char *const EVERY_NAMES[] = { "1 s", "5 s", "10 s", "30 s", "1 min", "5 min" };
static const uint32_t EVERY_MS[] = { 1000u, 5000u, 10000u, 30000u, 60000u, 300000u };
static const char *const GAIN_NAMES[] = { "AUTO", "FIXED" };

typedef struct {
    uint32_t hz;
    float al_db;
    char radio[16];
    uint8_t avg_i, al_on, al_below, hold_i, tell_i, every_i, gain_fixed, gain_db;
} cfg_t;

typedef struct {
    bool on, tail;
    int job, job_lines, gen, job_gen;
    uint32_t bytes, lines, dropped;
    int len, buf_lines;
    char path[72], last[72], err[48];
    char buf[2048];
} lvlog_t;

typedef struct {
    bool want;
    int job, len;
    char path[72];
    char buf[5632];
} lvexp_t;

static struct {
    trial_t t;
    uint32_t hz;
    meter_t m;
    bool ran;
    int16_t iq[2 * READ_PAIRS];
    uint32_t view_ms;
    int n, room;
    float hist[HIST_N];
    int hist_n;
    int64_t hist_bucket;
    double acc;
    int acc_n;
    cfg_t cfg;
    bool cfg_dirty;
    int cfg_job;
    uint32_t cfg_at, cfg_wait;
    char want_radio[16];
    int last_src;
    int page;
    lap_btn_t keys[NKEYS];
    int nkeys;
    char key_log[16];
    meter_minutes_t mins;
    int32_t min_tod;
    uint32_t alarm_seen;
    char alarm_when[12];
    int cut_x, cut_y, cut_w, cut_h, cut_cols, cut_rows;
    int dirs, dirs_job;
    lvlog_t log;
    lvexp_t exp;
    lap_polar_t turn, kept;     /* the level round you: this turn, and the one put aside */
    lap_polar_fig_t fig, kfig;
    lap_motion_state_t head;
    bool small;
    bool compass, sensor;       /* directions count from north, or from where the turn began */
    float ahead, gyro_deg, gyro_zero;
    struct { uint32_t since; float sum, lo, hi, before; int n; } rest;   /* a second of the gyro, to find its zero */
    uint32_t gyro_ms, turn_ms;
    double tacc;
    int tn;
    lap_plot_t plot;
    meter_minute_t chart[METER_MINUTES + 1];
} s;

static void hist_add(uint64_t first_sample, uint32_t rate);

static int32_t tod_of(const lap_time_t *t) { return t->hour * 3600 + t->minute * 60 + t->second; }

static int32_t tod_now(void)
{
    lap_time_t t;
    lap_time(&t);
    return tod_of(&t);
}

static void say(const char *text) { snprintf(s.t.feedback, sizeof(s.t.feedback), "%s", text); }

static void cfg_save(void) { s.cfg_dirty = true; }

static void cfg_pump(void)
{
    if (s.cfg_job >= 0) {
        const int r = lap_sd_poll(s.cfg_job);
        if (r == LAP_SD_PENDING) return;
        s.cfg_job = -1;
        if (r < 0) { s.cfg_dirty = true; s.cfg_wait = 5000u; }
        else s.cfg_wait = 300u;
    }
    if (!s.cfg_dirty || lap_millis() - s.cfg_at < s.cfg_wait) return;
    s.cfg_at = lap_millis();
    const int j = lap_save_write("cfg", &s.cfg, sizeof(s.cfg), CFG_SCHEMA);
    if (j >= 0) { s.cfg_dirty = false; s.cfg_job = j; }
}

static void cfg_load(void)
{
    s.cfg = (cfg_t){ .hz = 915000000u, .al_db = -60.0f, .hold_i = 1, .every_i = 2, .gain_db = 30 };
    static uint8_t raw[128];
    uint32_t schema = 0;
    const int n = lap_save_read("cfg", raw, sizeof(raw), &schema);
    if (n != (int)sizeof(cfg_t) || schema != CFG_SCHEMA) return;
    cfg_t c;
    memcpy(&c, raw, sizeof(c));
    if (c.hz < 1000000u || c.avg_i >= 5 || c.hold_i >= 4 || c.tell_i >= 2 || c.every_i >= 6 || c.al_below > 1 ||
        !(c.al_db >= -100.0f && c.al_db <= 0.0f))
        return;
    c.radio[sizeof(c.radio) - 1] = 0;
    c.al_on = c.al_on ? 1 : 0;
    c.gain_fixed = c.gain_fixed ? 1 : 0;
    s.cfg = c;
    snprintf(s.want_radio, sizeof(s.want_radio), "%s", c.radio);
}

static void radio_resolve(void)
{
    if (!s.want_radio[0] || !s.t.nradios || s.t.on) return;
    for (int i = 0; i < s.t.nradios; i++)
        if (!strcmp(s.t.radios[i].name, s.want_radio)) {
            s.t.src = s.last_src = i;
            s.want_radio[0] = 0;
            return;
        }
}

static void radio_track(void)
{
    if (s.t.src == s.last_src) return;
    s.last_src = s.t.src;
    s.want_radio[0] = 0;
    snprintf(s.cfg.radio, sizeof(s.cfg.radio), "%s",
             s.t.src >= 0 && s.t.src < s.t.nradios ? s.t.radios[s.t.src].name : "");
    cfg_save();
}

static void gain_apply(bool tell)
{
    if (s.t.settling) s.t.cfg.gain_tenths_db = s.cfg.gain_fixed ? s.cfg.gain_db * 10 : LAP_GAIN_AUTO;
    if (s.t.h <= 0) return;
    const int r = lap_rx_gain(s.t.h, s.cfg.gain_fixed ? s.cfg.gain_db * 10 : LAP_GAIN_AUTO);
    if (r >= 0 || !tell) return;
    if (r == LAP_RX_EUNSUPPORTED) say("This radio sets its own gain: GAIN stays AUTO");
    else if (r == LAP_RX_ERANGE) say("That gain is out of this radio's range");
    else lap_rx_why(s.t.feedback, sizeof(s.t.feedback), r, s.t.radio);
}

static void apply_alarm(void)
{
    meter_alarm_set(&s.m.alarm, s.cfg.al_on, !s.cfg.al_below, s.cfg.al_db, HOLD_MS[s.cfg.hold_i]);
}

static void start(void)
{
    s.t.on = trial_open(&s.t, s.hz, 250000u);
    if (!s.t.on) return;
    meter_start(&s.m, s.hz, s.t.cfg.rate_hz);
    meter_set_avg(&s.m, AVG_READS[s.cfg.avg_i]);
    apply_alarm();
    meter_roll_init(&s.m.log, EVERY_MS[s.cfg.every_i]);
    meter_minutes_clear(&s.mins);
    s.min_tod = tod_now();
    s.alarm_seen = 0;
    s.alarm_when[0] = 0;
    s.hist_n = 0;
    s.hist_bucket = 0;
    s.acc = 0;
    s.acc_n = 0;
    s.ran = true;
    s.view_ms = 0;
    if (s.cfg.gain_fixed) gain_apply(true);
}

static void stop(void)
{
    trial_close(&s.t);
    s.t.on = false;
}

static void pump(void)
{
    if (!trial_live(&s.t)) return;
    for (int k = 0; k < 64; k++) {
        const int got = lap_rx_read(s.t.h, s.iq, READ_PAIRS, &s.t.meta);
        if (got <= 0) break;
        const uint32_t before = s.m.reads;
        meter_feed(&s.m, s.iq, got, s.t.meta.first_sample, (s.t.meta.flags & LAP_IQ_GAP) != 0);
        if (s.m.reads != before) {
            hist_add(s.t.meta.first_sample, s.t.cfg.rate_hz);
            s.tacc += s.m.now;
            s.tn++;
        }
    }
}

/* ---- which way ------------------------------------------------------------ */

/* The board judges its compass. Without one that can be believed the turn is
   counted by the gyro from where it began, and the page says so. */
/* A gyro at rest reads a degree or two a second. No hand turns as evenly as
   that: two seconds running at the same slow rate are the sensor's own zero.
   The first of the two is taken, the second may hold the start of a turn. */
static void gyro_rest(float rate, uint32_t now)
{
    if (!s.rest.n) { s.rest.since = now; s.rest.sum = 0; s.rest.lo = s.rest.hi = rate; }
    s.rest.sum += rate; s.rest.n++;
    s.rest.lo = fminf(s.rest.lo, rate); s.rest.hi = fmaxf(s.rest.hi, rate);
    if (now - s.rest.since < 1000) return;
    const float mean = s.rest.sum / (float)s.rest.n;
    const bool calm = s.rest.hi - s.rest.lo < 0.8f && fabsf(mean) < 5;
    if (calm && fabsf(mean - s.rest.before) < 0.15f) s.gyro_zero = s.rest.before;
    s.rest.before = calm ? mean : 99;
    s.rest.n = 0;
}
static void head_read(void)
{
    s.head = (lap_motion_state_t){ .size = sizeof(s.head), .version = 1 };
    s.sensor = lap_motion_state(&s.head) == 0;
    const bool good = s.sensor && s.head.heading >= 0 && s.head.head_state >= LAP_HEAD_ROUGH;
    if (good != s.compass) {                                    /* the two do not mix */
        s.compass = good;
        lap_polar_clear(&s.turn);
        s.gyro_deg = 0;
    }
    const uint32_t now = lap_millis();
    lap_motion_t m;
    if (s.sensor && lap_motion(&m)) {
        const float g = sqrtf(m.ax * m.ax + m.ay * m.ay + m.az * m.az), rate = g > 0.3f ? -(m.gx * m.ax + m.gy * m.ay + m.gz * m.az) / g : 0;
        gyro_rest(rate, now);
        const float turn = rate - s.gyro_zero;
        if (s.gyro_ms && now - s.gyro_ms < 500 && fabsf(turn) > 0.7f) s.gyro_deg += turn * (float)(now - s.gyro_ms) / 1000;
    }
    s.gyro_ms = now;
    s.ahead = good ? s.head.heading : s.gyro_deg;
}
static void turn_read(void)
{
    if (s.tn && s.sensor && lap_millis() - s.turn_ms >= 40) {
        lap_polar_put(&s.turn, s.ahead, (float)(s.tacc / s.tn));
        s.turn_ms = lap_millis();
        s.tacc = 0; s.tn = 0;
        lap_polar_read(&s.turn, &s.fig);
    }
}

static bool dirs_ready(void)
{
    if (s.dirs_job >= 0) {
        if (lap_sd_poll(s.dirs_job) == LAP_SD_PENDING) return false;
        s.dirs_job = -1;
        s.dirs++;
    }
    if (s.dirs >= 2) return true;
    const int j = lap_sd_mkdir(s.dirs ? LV_DIR : LV_ROOT);
    if (j == LAP_SD_EBUSY) return false;
    if (j < 0) s.dirs++;
    else s.dirs_job = j;
    return false;
}

static const char *file_name(const char *path)
{
    const char *p = strrchr(path, '/');
    return p ? p + 1 : path;
}

static void log_fail(int r)
{
    lvlog_t *L = &s.log;
    L->on = false;
    L->tail = false;
    L->len = 0;
    s.dirs = 0;
    snprintf(L->err, sizeof(L->err), r == LAP_SD_ENOENT || r == LAP_SD_EIO ? "no SD card? (%d): LOG l retries"
                                                                          : "SD write failed (%d): LOG l retries", r);
    snprintf(s.t.feedback, sizeof(s.t.feedback), "LOG stopped: %s", L->err);
}

static void log_start(void)
{
    lvlog_t *L = &s.log;
    lap_time_t t;
    lap_time(&t);
    snprintf(L->path, sizeof(L->path), LV_DIR "/level-%04d%02d%02d-%02d%02d.csv", t.year, t.month, t.day, t.hour, t.minute);
    if (!strcmp(L->path, L->last))
        snprintf(L->path, sizeof(L->path), LV_DIR "/level-%04d%02d%02d-%02d%02d-%02d.csv", t.year, t.month, t.day,
                 t.hour, t.minute, t.second);
    snprintf(L->last, sizeof(L->last), "%s", L->path);
    L->on = true;
    L->tail = false;
    L->gen++;
    L->err[0] = 0;
    L->bytes = L->lines = L->dropped = 0;
    L->len = snprintf(L->buf, sizeof(L->buf), "%s", METER_CSV_HEADER);
    L->buf_lines = 0;
    meter_roll_init(&s.m.log, EVERY_MS[s.cfg.every_i]);
    snprintf(s.t.feedback, sizeof(s.t.feedback), "LOG ON: %s", L->path + 8);
}

static void log_stop(void)
{
    lvlog_t *L = &s.log;
    L->on = false;
    L->tail = L->len > 0;
    snprintf(s.t.feedback, sizeof(s.t.feedback), "LOG OFF: %lu lines in %s", (unsigned long)L->lines, file_name(L->path));
}

static void log_toggle(void)
{
    if (s.log.on) log_stop();
    else log_start();
}

static void log_add(const meter_ivl_t *iv)
{
    lvlog_t *L = &s.log;
    if (!L->on) return;
    lap_time_t t;
    lap_time(&t);
    const meter_clock_t c = { t.year, t.month, t.day, t.hour, t.minute, t.second };
    char line[128];
    const int n = meter_csv_line(line, sizeof(line), &c, s.hz, EVERY_MS[s.cfg.every_i], iv, s.t.st.gain_tenths_db,
                                 &s.m.alarm);
    if (L->len + n >= (int)sizeof(L->buf)) { L->dropped++; return; }
    memcpy(L->buf + L->len, line, (size_t)n);
    L->len += n;
    L->buf_lines++;
}

static void log_step(void)
{
    lvlog_t *L = &s.log;
    if (L->job >= 0) {
        const int r = lap_sd_poll(L->job);
        if (r == LAP_SD_PENDING) return;
        L->job = -1;
        if (L->job_gen == L->gen) {
            if (r < 0) { log_fail(r); return; }
            L->lines += (uint32_t)L->job_lines;
        }
    }
    if ((!L->on && !L->tail) || !L->len) { L->tail = false; return; }
    if (!dirs_ready()) return;
    const int j = lap_sd_write(L->path, L->bytes ? LAP_SD_APPEND : 0, L->buf, (uint32_t)L->len);
    if (j == LAP_SD_EBUSY) return;
    if (j < 0) { log_fail(j); return; }
    L->job = j;
    L->job_gen = L->gen;
    L->job_lines = L->buf_lines;
    L->bytes += (uint32_t)L->len;
    L->len = 0;
    L->buf_lines = 0;
    L->tail = false;
}

static void exp_request(void)
{
    if (s.exp.want || s.exp.job >= 0) { say("STATS: the last export is still being written"); return; }
    if (!s.ran) { say("STATS: nothing yet; START a session first"); return; }
    lap_time_t t;
    lap_time(&t);
    const meter_clock_t c = { t.year, t.month, t.day, t.hour, t.minute, t.second };
    meter_ivl_t part;
    meter_roll_partial(&s.m.minute, &part);
    s.exp.len = meter_stats_csv(s.exp.buf, sizeof(s.exp.buf), &c, s.hz, &s.m.total, &s.m.alarm, &s.mins, &part, s.min_tod);
    snprintf(s.exp.path, sizeof(s.exp.path), LV_DIR "/stats-%04d%02d%02d-%02d%02d%02d.csv", t.year, t.month, t.day,
             t.hour, t.minute, t.second);
    s.exp.want = true;
    say("STATS: writing to the card...");
}

static void exp_step(void)
{
    if (s.exp.job >= 0) {
        const int r = lap_sd_poll(s.exp.job);
        if (r == LAP_SD_PENDING) return;
        s.exp.job = -1;
        if (r >= 0) snprintf(s.t.feedback, sizeof(s.t.feedback), "SAVED %s", s.exp.path + 8);
        else {
            snprintf(s.t.feedback, sizeof(s.t.feedback), "STATS not saved (%d): is the SD card in?", r);
            s.dirs = 0;
        }
    }
    if (!s.exp.want || !dirs_ready()) return;
    const int j = lap_sd_write(s.exp.path, 0, s.exp.buf, (uint32_t)s.exp.len);
    if (j == LAP_SD_EBUSY) return;
    s.exp.want = false;
    if (j >= 0) s.exp.job = j;
    else snprintf(s.t.feedback, sizeof(s.t.feedback), "STATS not saved (%d): is the SD card in?", j);
}

static void alarm_post(void)
{
    const meter_alarm_t *a = &s.m.alarm;
    if (a->fired == s.alarm_seen) return;
    s.alarm_seen = a->fired;
    lap_time_t t;
    lap_time(&t);
    snprintf(s.alarm_when, sizeof(s.alarm_when), "%02d:%02d:%02d", t.hour, t.minute, t.second);
    static char title[32], body[64];
    snprintf(title, sizeof(title), "LEVEL %s %.1f dBFS", a->above ? "ABOVE" : "BELOW", (double)a->level);
    snprintf(body, sizeof(body), "%.4f MHz read %.1f dBFS at %s", s.hz / 1e6, (double)a->at, s.alarm_when);
    const bool ok = s.cfg.tell_i ? lap_alert(title, body, LAP_ALERT_ALARM) : lap_notify(title, body);
    if (!ok) snprintf(s.t.feedback, sizeof(s.t.feedback), "ALARM %s: the board held the notice back", s.alarm_when);
}

static void drain(void)
{
    meter_ivl_t iv;
    while (meter_roll_take(&s.m.log, &iv)) log_add(&iv);
    while (meter_roll_take(&s.m.minute, &iv)) {
        meter_minutes_push(&s.mins, &iv, s.min_tod);
        s.min_tod = tod_now();
    }
    alarm_post();
}

enum { O_MENU = -1, O_FREQ, O_AVG, O_AL_ON, O_AL_SIDE, O_AL_LEVEL, O_AL_HOLD, O_AL_TELL, O_LOG_ON, O_LOG_EVERY,
       O_LOG_NEW, O_LOG_EXPORT, O_RADIO, O_GAIN, O_GAIN_DB, O_RUN, O_NOTE };

static int pick(double v, int n)
{
    const int i = (int)(v + 0.5);
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static double opt_get(int id)
{
    switch (id) {
    case O_FREQ: return s.hz / 1e6;
    case O_AVG: return s.cfg.avg_i;
    case O_AL_ON: return s.cfg.al_on;
    case O_AL_SIDE: return s.cfg.al_below;
    case O_AL_LEVEL: return s.cfg.al_db;
    case O_AL_HOLD: return s.cfg.hold_i;
    case O_AL_TELL: return s.cfg.tell_i;
    case O_LOG_ON: return s.log.on;
    case O_RUN: return s.t.on;
    case O_LOG_EVERY: return s.cfg.every_i;
    case O_RADIO: return s.t.src + 1;
    case O_GAIN: return s.cfg.gain_fixed;
    case O_GAIN_DB: return s.cfg.gain_db;
    default: return 0;
    }
}

static void opt_set(int id, double v)
{
    switch (id) {
    case O_FREQ:
        s.hz = s.cfg.hz = (uint32_t)(v * 1e6 + 0.5);
        if (s.t.on || s.t.want || s.t.why[0]) { stop(); start(); }
        break;
    case O_AVG:
        s.cfg.avg_i = (uint8_t)pick(v, 5);
        meter_set_avg(&s.m, AVG_READS[s.cfg.avg_i]);
        break;
    case O_AL_ON: s.cfg.al_on = v > 0.5; apply_alarm(); break;
    case O_AL_SIDE: s.cfg.al_below = (uint8_t)pick(v, 2); apply_alarm(); break;
    case O_AL_LEVEL: s.cfg.al_db = (float)(v < -100 ? -100 : v > 0 ? 0 : v); apply_alarm(); break;
    case O_AL_HOLD: s.cfg.hold_i = (uint8_t)pick(v, 4); apply_alarm(); break;
    case O_AL_TELL: s.cfg.tell_i = (uint8_t)pick(v, 2); break;
    case O_LOG_ON:
        if ((v > 0.5) != s.log.on) log_toggle();
        return;
    case O_LOG_EVERY:
        s.cfg.every_i = (uint8_t)pick(v, 6);
        meter_roll_init(&s.m.log, EVERY_MS[s.cfg.every_i]);
        break;
    case O_LOG_NEW: log_start(); return;
    case O_RUN: s.t.feedback[0] = 0; if (s.t.on) stop(); else start(); return;
    case O_NOTE: trial_key(&s.t, 'n', s.n < s.room ? s.n : s.room); return;
    case O_LOG_EXPORT: exp_request(); return;
    case O_RADIO:
        if (s.t.on) { say("Stop it to change the radio"); return; }
        s.t.src = pick(v, s.t.nradios + 1) - 1;
        return;
    case O_GAIN: s.cfg.gain_fixed = v > 0.5; gain_apply(true); break;
    case O_GAIN_DB:
        s.cfg.gain_db = (uint8_t)pick(v, 256);
        if (s.cfg.gain_fixed) gain_apply(true);
        break;
    default: return;
    }
    cfg_save();
}

static const char *RADIO_NAMES[LAP_RADIOS_MAX + 1];

static const lap_opt_t ROWS_MEASURE[] = {
    { .label = "FREQUENCY", .kind = LAP_OPT_NUMBER, .id = O_FREQ, .lo = 1, .hi = 4294,
      .unit = "MHz, in the radio's reach" },
    { .label = "AVERAGING", .kind = LAP_OPT_CYCLE, .id = O_AVG, .names = AVG_NAMES, .n = 5 },
};
static const lap_opt_t ROWS_ALARM[] = {
    { .label = "ALARM", .kind = LAP_OPT_TOGGLE, .id = O_AL_ON },
    { .label = "WHEN THE LEVEL IS", .kind = LAP_OPT_CYCLE, .id = O_AL_SIDE, .names = SIDE_NAMES, .n = 2 },
    { .label = "LEVEL", .kind = LAP_OPT_LEVEL, .id = O_AL_LEVEL, .lo = -100, .hi = 0, .step = 1, .unit = "dBFS" },
    { .label = "HOLD-OFF", .kind = LAP_OPT_CYCLE, .id = O_AL_HOLD, .names = HOLD_NAMES, .n = 4 },
    { .label = "TELL BY", .kind = LAP_OPT_CYCLE, .id = O_AL_TELL, .names = TELL_NAMES, .n = 2 },
};
static const lap_opt_t ROWS_LOG[] = {
    { .label = "LOG", .kind = LAP_OPT_TOGGLE, .id = O_LOG_ON },
    { .label = "EVERY", .kind = LAP_OPT_CYCLE, .id = O_LOG_EVERY, .names = EVERY_NAMES, .n = 6 },
    { .label = "NEW FILE", .kind = LAP_OPT_ACTION, .id = O_LOG_NEW },
    { .label = "EXPORT STATS NOW", .kind = LAP_OPT_ACTION, .id = O_LOG_EXPORT },
};
static lap_opt_t ROWS_RADIO[] = {
    { .label = "RADIO", .kind = LAP_OPT_CYCLE, .id = O_RADIO, .names = RADIO_NAMES, .n = 1 },
    { .label = "GAIN", .kind = LAP_OPT_TOGGLE, .id = O_GAIN, .names = GAIN_NAMES },
    { .label = "FIXED GAIN", .kind = LAP_OPT_LEVEL, .id = O_GAIN_DB, .lo = 0, .hi = 50, .step = 1,
      .unit = "dB, used when GAIN is FIXED" },
};
static const lap_opt_list_t L_MEASURE = { "MEASURE", ROWS_MEASURE, 2, NULL, NULL };
static const lap_opt_list_t L_ALARM = { "ALARM", ROWS_ALARM, 5, NULL, NULL };
static const lap_opt_list_t L_LOG = { "LOG", ROWS_LOG, 4, NULL, NULL };
static const lap_opt_list_t L_RADIO = { "RADIO", ROWS_RADIO, 3, NULL, NULL };
static const lap_opt_t ROWS_ROOT[] = {
    { .label = "LISTENING", .kind = LAP_OPT_TOGGLE, .id = O_RUN },
    { .label = "MEASURE", .kind = LAP_OPT_MENU, .id = O_MENU, .sub = &L_MEASURE },
    { .label = "ALARM", .kind = LAP_OPT_MENU, .id = O_MENU, .sub = &L_ALARM },
    { .label = "LOG", .kind = LAP_OPT_MENU, .id = O_MENU, .sub = &L_LOG },
    { .label = "RADIO", .kind = LAP_OPT_MENU, .id = O_MENU, .sub = &L_RADIO },
    { .label = "SAVE TO NOTES", .kind = LAP_OPT_ACTION, .id = O_NOTE },
};
static const lap_opt_list_t OPTIONS = { "CARRIER LEVEL", ROWS_ROOT, 6, opt_get, opt_set };

static void options_open(void)
{
    const int n = lap_radio_list(s.t.radios, LAP_RADIOS_MAX);
    if (n >= 0) s.t.nradios = n;
    RADIO_NAMES[0] = "ANY";
    int k = 0;
    for (; k < s.t.nradios && k < LAP_RADIOS_MAX; k++) RADIO_NAMES[k + 1] = s.t.radios[k].name;
    ROWS_RADIO[0].n = k + 1;
    const lap_radio_info_t *r = s.t.src >= 0 && s.t.src < s.t.nradios ? &s.t.radios[s.t.src] : NULL;
    const bool range = r && (r->features & LAP_RXF_GAIN) && r->gain_max > r->gain_min;
    ROWS_RADIO[2].lo = range ? r->gain_min / 10 : 0;
    ROWS_RADIO[2].hi = range ? r->gain_max / 10 : 50;
    lap_options_open(&OPTIONS);
}

/* ---- the screen -------------------------------------------------------- */

/* The level history: the mean of each 200 ms of radio time, in dB. */
static void hist_add(uint64_t first_sample, uint32_t rate)
{
    const int64_t b = (int64_t)(first_sample * 5u / (rate ? rate : 1));
    if (!s.hist_bucket) s.hist_bucket = b;
    if (b != s.hist_bucket && s.acc_n) {
        int64_t skip = b - s.hist_bucket - 1;
        if (skip > HIST_N) skip = HIST_N;
        if (skip < 0) skip = 0;
        for (int64_t i = -1; i < skip; i++) {
            if (s.hist_n == HIST_N) memmove(s.hist, s.hist + 1, sizeof(s.hist[0]) * (HIST_N - 1));
            else s.hist_n++;
            s.hist[s.hist_n - 1] = i < 0 ? (float)(s.acc / s.acc_n) : -200.0f;
        }
        s.acc = 0;
        s.acc_n = 0;
    }
    s.hist_bucket = b;
    s.acc += s.m.now;
    s.acc_n++;
}

static void cut_read(void)
{
    const int W = lap_cols(), H = lap_rows();
    if (s.cut_cols == W && s.cut_rows == H && lap_frame() % 25) return;
    s.cut_cols = W;
    s.cut_rows = H;
    s.cut_w = 0;
    char t[32];
    if (!lap_value_text("ui.cutout", t, sizeof(t))) return;
    char *p = t;
    const int x = (int)strtol(p, &p, 10); if (*p == ',') p++;
    const int y = (int)strtol(p, &p, 10); if (*p == ',') p++;
    const int w = (int)strtol(p, &p, 10); if (*p == ',') p++;
    const int h = (int)strtol(p, &p, 10);
    if (w > 0 && h > 0) { s.cut_x = x; s.cut_y = y; s.cut_w = w; s.cut_h = h; }
}

static void route(int *x, int y, int *w, int h)
{
    if (s.cut_w <= 0 || s.cut_y >= y + h || s.cut_y + s.cut_h <= y) return;
    if (s.cut_x >= *x + *w || s.cut_x + s.cut_w <= *x) return;
    const int left = s.cut_x - 1 - *x, nx = s.cut_x + s.cut_w + 1, right = *x + *w - nx;
    if (left >= right) *w = left;
    else {
        *x = nx;
        *w = right;
    }
    if (*w < 0) *w = 0;
}

static bool take(trial_flow_t *f, int h, int *x, int *y, int *w)
{
    if (!trial_flow_take(f, h, x, y, w)) return false;
    route(x, *y, w, h);
    return true;
}

static bool rest(trial_flow_t *f, int min_h, int *x, int *y, int *w, int *h)
{
    if (!trial_flow_rest(f, min_h, x, y, w, h)) return false;
    route(x, *y, w, *h);
    return true;
}

/* A level's place on the -100..0 dBFS scale, 0..1. */
static float frac_of(float db)
{
    const float f = (db - METER_BAR_LO) / (METER_BAR_HI - METER_BAR_LO);
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* Colour for how strong: faint cyan, clear green, strong yellow, near full
   scale red. */
static uint8_t level_ink(float db)
{
    return TRIAL_A(db < -80 ? LAP_CYAN | LAP_BRIGHT : db < -50 ? LAP_GREEN | LAP_BRIGHT
                   : db < -15 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT);
}

/* The frequency two rows high, for the small square, where five rows would cost the graph. */
static int mid_freq(int x, int y)
{
    static const uint16_t FONT[10] = { 075557, 026227, 071747, 071717, 055711, 074717, 074757, 071122, 075757, 075717 };
    char f[16];
    snprintf(f, sizeof(f), "%lu.%04lu", (unsigned long)(s.hz / 1000000u), (unsigned long)(s.hz % 1000000u / 100u));
    for (const char *c = f; *c; c++) {
        const uint16_t g = *c == '.' ? 2 : FONT[*c - '0'];
        for (int r = 0; r < 2; r++)
            for (int k = 0; k < 2; k++) {
                int bits = 0;
                for (int d = 0; d < 6; d++) {
                    const int col = k * 2 + d % 2, row = r * 3 + d / 2;
                    if (col < 3 && row < 5 && g >> (14 - row * 3 - col) & 1) bits |= 1 << d;
                }
                if (bits) lap_put_cell(x + k, y + r, LAP_SEXT(bits), TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
            }
        x += 2;
    }
    lap_put_str(x + 1, y + 1, "MHz", TRIAL_A(LAP_CYAN | LAP_BRIGHT));
    return y + 2;
}

static void glass(int x, int y, int w, int h, bool live)
{
    const int below = h < 6 ? mid_freq(x, y) : trial_freq(x, y, w, h, s.hz);
    static char rd[12];
    snprintf(rd, sizeof(rd), "%u ms", METER_READING_US / 1000u);
    const lap_chip_t left[] = { { "CHANNEL", true, LAP_CYAN }, { "12.5k", true, LAP_CYAN }, { "READ", false, LAP_WHITE },
                                { rd, true, LAP_YELLOW } };
    const lap_chip_t armed[] = { left[0], left[1], { "ALARM", s.cfg.al_on != 0, LAP_YELLOW } };     /* the small square has no ALARM block */
    const lap_chip_t right[] = { { live ? "LIVE" : s.ran ? "HELD" : "IDLE", live, live ? LAP_GREEN : LAP_WHITE } };
    /* A narrow column (landscape) leaves out READ 2 ms, which SINCE START
       says too, so LIVE / HELD / IDLE keeps its place on the right. */
    lap_ui_rail(x, below < y + h ? below : y + h - 1, w, h < 6 ? armed : left, h < 6 ? 3 : w < 40 ? 2 : 4, right, 1);
}

/* NOW in big figures, the last second beside it. Six rows. */
static void now_view(int x, int y, int w)
{
    char unit[24];
    if (s.cfg.avg_i) snprintf(unit, sizeof(unit), "dBFS, %s mean", AVG_NAMES[s.cfg.avg_i]);
    else snprintf(unit, sizeof(unit), "dBFS");
    trial_rule(x, y, w, "LEVEL", unit, LAP_WHITE | LAP_BRIGHT);
    char v[16];
    if (s.m.have_level) snprintf(v, sizeof(v), "%.1f", (double)s.m.level);
    else snprintf(v, sizeof(v), "--");
    const int bw = trial_big(x, y + 1, v, s.m.have_level ? level_ink(s.m.level) : LAP_UI_DIM);
    lap_put_str(x + bw, y + 5, "dBFS", LAP_UI_DIM);
    const int tx = x + bw + 5;
    if (tx + 11 > x + w) return;
    const meter_span_t *p = &s.m.second;
    lap_put_str(tx, y + 1, "LAST SECOND", LAP_UI_DIM);
    char l[24];
    if (p->n) {
        snprintf(l, sizeof(l), "max %6.1f", (double)p->hi);
        lap_put_str(tx, y + 2, l, TRIAL_A(LAP_RED | LAP_BRIGHT));
        snprintf(l, sizeof(l), "avg %6.1f", p->sum / p->n);
        lap_put_str(tx, y + 3, l, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
        snprintf(l, sizeof(l), "min %6.1f", (double)p->lo);
        lap_put_str(tx, y + 4, l, TRIAL_A(LAP_CYAN | LAP_BRIGHT));
        snprintf(l, sizeof(l), "swing %.0f dB", (double)(p->hi - p->lo));
        lap_put_str(tx, y + 5, l, LAP_UI_DIM);
    } else lap_put_str(tx, y + 3, "--", LAP_UI_DIM);
}

/* A span's low, mean and high on the scale: "....<===|===>....". */
static void span_row(int x, int y, int w, const char *label, const meter_span_t *p)
{
    lap_put_str(x, y, label, LAP_UI_DIM);
    const int bx = x + 6, bw = w - 6;
    for (int c = 0; c < bw; c++) lap_put_cell(bx + c, y, '.', LAP_UI_FAINT);
    if (!p->n) return;
    const int a = (int)(frac_of(p->lo) * (bw - 1) + 0.5f), b = (int)(frac_of(p->hi) * (bw - 1) + 0.5f);
    const int m = (int)(frac_of((float)(p->sum / p->n)) * (bw - 1) + 0.5f);
    for (int c = a; c <= b; c++) lap_put_cell(bx + c, y, '=', TRIAL_A(LAP_GREEN | LAP_BRIGHT));
    lap_put_cell(bx + a, y, '<', TRIAL_A(LAP_CYAN | LAP_BRIGHT));
    lap_put_cell(bx + b, y, '>', TRIAL_A(LAP_RED | LAP_BRIGHT));
    lap_put_cell(bx + m, y, '|', TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
}

/* The board's VFD bargraph on the -100..0 scale, the last second's peak
   held on it, the scale, and the second and the run as spans. Seven rows. */
static void bar_view(int x, int y, int w)
{
    trial_rule(x, y, w, "SCALE", "-100 .. 0 dBFS", LAP_WHITE | LAP_BRIGHT);
    const int bx = x + 6, bw = w - 6;
    lap_put_str(x, y + 1, "NOW", LAP_UI_TEXT);
    lap_ui_bargraph(bx, y + 1, bw, 2, s.m.have_now ? frac_of(s.m.now) : 0,
                    s.m.second.n ? frac_of(s.m.second.hi) : -1);
    /* Ticks every 20 dB, and their figures. */
    for (int c = 0; c < bw; c++) lap_put_cell(bx + c, y + 3, '-', LAP_UI_FAINT);
    for (int d = 0; d <= 5; d++) {
        const int c = d * (bw - 1) / 5;
        lap_put_cell(bx + c, y + 3, '+', TRIAL_A(LAP_CYAN));
        char t[8];
        snprintf(t, sizeof(t), "%d", -100 + d * 20);
        int tx = bx + c - (int)strlen(t) / 2;
        if (tx + (int)strlen(t) > bx + bw) tx = bx + bw - (int)strlen(t);
        lap_put_str(tx, y + 4, t, LAP_UI_DIM);
    }
    if (s.cfg.al_on) {
        const uint8_t ink = s.ran && s.m.alarm.in ? TRIAL_A(LAP_UI_ALARM) : TRIAL_A(LAP_UI_VALUE);
        lap_put_str(x, y + 3, s.cfg.al_below ? "ALM<" : "ALM>", ink);
        lap_put_cell(bx + (int)(frac_of(s.cfg.al_db) * (bw - 1) + 0.5f), y + 3, '^', ink);
    }
    span_row(x, y + 5, w, "1 SEC", &s.m.second);
    span_row(x, y + 6, w, "START", &s.m.total);
}

/* The last minute, newest at the right: in every column of dots the lowest to
   the highest of its readings, so a short drop does not get lost. */
static void hist_view(int x, int y, int w, int h)
{
    const int gw = w - 5, gh = h - 2;
    trial_rule(x, y, w, "LAST MINUTE", s.cfg.al_on ? "- alarm" : NULL, LAP_WHITE | LAP_BRIGHT);
    if (gh < 1 || gw < 8) return;
    float lo = 0, hi = 0;
    bool any = false;
    for (int i = 0; i < s.hist_n; i++) {
        if (s.hist[i] < -199) continue;
        if (!any || s.hist[i] < lo) lo = s.hist[i];
        if (!any || s.hist[i] > hi) hi = s.hist[i];
        any = true;
    }
    if (any) {
        lo = floorf(lo / 5) * 5 - 5;
        hi = ceilf(hi / 5) * 5 + 5;
        if (hi - lo < 20) { const float mid = floorf((hi + lo) / 2); lo = mid - 10; hi = mid + 10; }
        if (lap_plot_begin(&s.plot, x, y + 1, gw, gh, -60, 0, lo, hi)) {
            lap_plot_grid(&s.plot, 10, 10, LAP_UI_FAINT);
            const float hot = s.cfg.al_on && !s.cfg.al_below ? s.cfg.al_db : -15;
            const int cols = gw * 2;
            float before = NAN;
            for (int c = 0; c < cols; c++) {
                const int a = c * HIST_N / cols - (HIST_N - s.hist_n), b = (c + 1) * HIST_N / cols - (HIST_N - s.hist_n);
                float u = 1e9f, v = -1e9f, last = NAN;
                for (int i = a < 0 ? 0 : a; i < b; i++) if (s.hist[i] > -199) { u = fminf(u, s.hist[i]); v = fmaxf(v, s.hist[i]); last = s.hist[i]; }
                if (b <= 0 || isnan(last)) { before = NAN; continue; }
                if (!isnan(before)) { u = fminf(u, before); v = fmaxf(v, before); }
                lap_plot_column(&s.plot, ((float)c + 0.5f) * 60 / (float)cols - 60, u, v, TRIAL_A(v >= hot ? LAP_RED | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT));
                before = last;
            }
            if (s.cfg.al_on) lap_plot_line(&s.plot, -60, s.cfg.al_db, 0, s.cfg.al_db, 3, TRIAL_A(LAP_RED));
            lap_plot_flush(&s.plot);
        }
        char v[12];
        snprintf(v, sizeof(v), "%.0f", (double)hi);
        lap_put_str(x + gw + 1, y + 1, v, LAP_UI_DIM);
        snprintf(v, sizeof(v), "%.0f", (double)lo);
        if (gh > 1) lap_put_str(x + gw + 1, y + gh, v, LAP_UI_DIM);
    }
    lap_hline(x, y + h - 1, gw, '-', LAP_UI_FAINT);
    lap_put_str(x, y + h - 1, "-60s", LAP_UI_DIM);
    lap_put_str(x + gw / 2 - 2, y + h - 1, "-30s", LAP_UI_DIM);
    lap_put_str(x + gw - 3, y + h - 1, "now", LAP_UI_DIM);
}

/* ---- TURN ------------------------------------------------------------------ */

static const char *wind(float deg)
{
    static const char *const W[16] = { "N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW" };
    return W[(int)(deg / 22.5f + 0.5f) & 15];
}
static const char *way_text(char *b, size_t cap, float deg)
{
    const int d = ((int)(deg + 0.5f) % 360 + 360) % 360;
    if (s.compass) snprintf(b, cap, "%d %s", d, wind((float)d));
    else if (!d) snprintf(b, cap, "start");
    else snprintf(b, cap, d > 180 ? "%d left" : "%d right", d > 180 ? 360 - d : d);
    return b;
}
/* What stands in the way of a direction, or NULL. */
static const char *turn_trouble(void)
{
    if (!s.sensor) return "This board has no motion sensor";
    if (s.compass) return s.head.head_state == LAP_HEAD_ROUGH ? "COMPASS ROUGH: directions +-20 deg" : NULL;
    if (s.head.head_state == LAP_HEAD_BENT) return "IRON NEAR THE COMPASS: counted from start";
    return "COMPASS NOT SET UP: counted from start";
}
static void rose(int x, int y, int w, int h)
{
    const float top = s.kfig.heard && s.kfig.top_db > s.fig.top_db ? s.kfig.top_db : s.fig.top_db, hi = ceilf(top / 5) * 5, lo = hi - 30;
    if (!lap_polar_begin(&s.plot, x + 2, y + 1, w - 4, h - 2)) return;
    lap_polar_rings(&s.plot, 3, TRIAL_A(LAP_BLUE));
    lap_polar_ray(&s.plot, 0, 0, 1, 4, LAP_UI_FAINT);
    lap_polar_ray(&s.plot, 90, 0, 1, 4, LAP_UI_FAINT);
    lap_polar_ray(&s.plot, 180, 0, 1, 4, LAP_UI_FAINT);
    lap_polar_ray(&s.plot, 270, 0, 1, 4, LAP_UI_FAINT);
    if (s.kfig.heard) lap_polar_shape(&s.plot, &s.kept, 0, lo, hi, 2, LAP_UI_DIM);
    if (s.fig.heard) lap_polar_shape(&s.plot, &s.turn, 0, lo, hi, 1, TRIAL_A(LAP_GREEN | LAP_BRIGHT));
    if (s.fig.clear) lap_polar_ray(&s.plot, s.fig.top_deg, 0, 1, 1, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
    if (s.sensor) lap_polar_ray(&s.plot, s.ahead, 0.55f, 1, 1, TRIAL_A(LAP_WHITE | LAP_BRIGHT));
    lap_plot_flush(&s.plot);
    static const char *const NORTH[4] = { "N", "E", "S", "W" }, *const START[4] = { "0", "90", "180", "90" };
    for (int i = 0; i < 4; i++) {
        const char *t = (s.compass ? NORTH : START)[i];
        int c, r;
        lap_polar_cell(&s.plot, (float)i * 90, 1, &c, &r);
        if (i == 0) r = y;
        if (i == 2) r = y + h - 1;
        if (i == 1) c += 2;
        if (i == 3) c -= 1 + (int)strlen(t);
        if (!(i & 1)) c -= (int)strlen(t) / 2;
        if (c >= x && c + (int)strlen(t) <= x + w) lap_put_str(c, r, t, i ? LAP_UI_TEXT : TRIAL_A(LAP_RED | LAP_BRIGHT));
    }
    char t[8];
    int c, r;
    for (int k = 1; k <= 2 && s.fig.heard; k++) {               /* the rings, 10 dB each */
        lap_polar_cell(&s.plot, 45, (float)k / 3, &c, &r);
        snprintf(t, sizeof(t), "%.0f", (double)(lo + 10 * (float)k));
        lap_put_str(c, r, t, LAP_UI_DIM);
    }
}
static int put_clip(int x, int y, int room, const char *text, uint8_t attr);
/* The turn in a sentence, or what stands in its way. */
static void turn_says(int x, int y, int w)
{
    uint8_t ink = LAP_UI_TEXT;
    const char *bad = turn_trouble();
    char l[64], b[16];
    if (!s.sensor || (s.small && bad)) { snprintf(l, sizeof(l), "%s", bad); ink = TRIAL_A(LAP_UI_WARN); }
    else if (!s.fig.clear) {
        if (s.fig.heard * 2 < LAP_POLAR_WAYS) snprintf(l, sizeof(l), "TURN ROUND SLOWLY: %d%% done", s.fig.heard * 100 / LAP_POLAR_WAYS);
        else snprintf(l, sizeof(l), "NO CLEAR WAY: %.0f dB between them", (double)(s.fig.top_db - s.fig.low_db));
        ink = TRIAL_A(LAP_CYAN | LAP_BRIGHT);
    } else if (s.kfig.clear) snprintf(l, sizeof(l), "%.1f dB %s than the kept turn", (double)fabsf(s.fig.top_db - s.kfig.top_db), s.fig.top_db >= s.kfig.top_db ? "stronger" : "weaker");
    else snprintf(l, sizeof(l), "weakest %.0f dB below, at %s", (double)(s.fig.top_db - s.fig.low_db), way_text(b, sizeof(b), s.fig.low_deg));
    put_clip(x, y, w, l, ink);
}
/* What the turn says, and beside it what the kept one said. Eight rows. */
static void turn_figures(int x, int y, int w)
{
    static const char *const NAME[5] = { "STRONGEST", "LEVEL", "WIDTH", "OVER BACK", "TURNED" };
    char t[2][20], b[16];
    const bool two = s.kfig.heard && w >= 32;
    trial_rule(x, y, w, two ? "THIS TURN" : "TURN", two ? "KEPT" : NULL, LAP_WHITE | LAP_BRIGHT);
    for (int i = 0; i < 5; i++) {
        for (int k = 0; k < 2; k++) {
            const lap_polar_fig_t *f = k ? &s.kfig : &s.fig;
            snprintf(t[k], sizeof(t[k]), "--");
            if (!f->heard) continue;
            if (i == 0 && f->clear) snprintf(t[k], sizeof(t[k]), "%s", way_text(b, sizeof(b), f->top_deg));
            if (i == 1) snprintf(t[k], sizeof(t[k]), "%.1f dBFS", (double)f->top_db);
            if (i == 2 && f->clear && f->width_deg > 0) snprintf(t[k], sizeof(t[k]), "%.0f deg", (double)f->width_deg);
            if (i == 3 && f->clear && f->back_db != 0) snprintf(t[k], sizeof(t[k]), "%.0f dB", (double)f->back_db);
            if (i == 4) snprintf(t[k], sizeof(t[k]), "%d%%", f->heard * 100 / LAP_POLAR_WAYS);
        }
        lap_put_str(x, y + 1 + i, NAME[i], LAP_UI_DIM);
        put_clip(x + 10, y + 1 + i, w - 10, t[0], i == 0 ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : TRIAL_A(LAP_GREEN | LAP_BRIGHT));
        if (two) put_clip(x + w - 11, y + 1 + i, 11, t[1], LAP_UI_DIM);
    }
    turn_says(x, y + 6, w);
    const char *bad = turn_trouble();
    if (s.sensor && bad) put_clip(x, y + 7, w, bad, TRIAL_A(LAP_UI_WARN));
}
/* The same in a narrow column, name over figure. */
static void turn_column(int x, int y, int w)
{
    char t[20], b[16];
    const lap_polar_fig_t *f = &s.fig;
    static const char *const NAME[4] = { "STRONGEST", "OVER BACK", "WIDTH", "TURNED" };
    for (int i = 0; i < 4; i++) {
        snprintf(t, sizeof(t), "--");
        if (i == 0 && f->clear) snprintf(t, sizeof(t), "%s", way_text(b, sizeof(b), f->top_deg));
        if (i == 1 && f->clear && f->back_db != 0) snprintf(t, sizeof(t), "%.0f dB", (double)f->back_db);
        if (i == 2 && f->clear && f->width_deg > 0) snprintf(t, sizeof(t), "%.0f deg", (double)f->width_deg);
        if (i == 3) snprintf(t, sizeof(t), "%d%%", f->heard * 100 / LAP_POLAR_WAYS);
        put_clip(x, y + i * 3, w, NAME[i], LAP_UI_DIM);
        put_clip(x, y + i * 3 + 1, w, t, i ? TRIAL_A(LAP_GREEN | LAP_BRIGHT) : TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
    }
}
/* The level now and where you point, one row. */
static void turn_now(int x, int y, int w)
{
    char l[64], b[16];
    snprintf(l, sizeof(l), "%.1f dBFS", s.m.have_now ? (double)s.m.level : -99.9);
    const int at = x + put_clip(x, y, w, s.m.have_level ? l : "--", s.m.have_level ? level_ink(s.m.level) : LAP_UI_DIM);
    if (s.sensor) { snprintf(l, sizeof(l), "  at %s", way_text(b, sizeof(b), s.ahead)); put_clip(at, y, x + w - at, l, LAP_UI_TEXT); }
}

/* Since START: the run's own low, mean and high, how many readings and
   any holes in them. Four rows. */
static void run_view(int x, int y, int w)
{
    char right[24], l[48];
    const uint32_t secs = s.t.run_ms && s.t.on ? (lap_millis() - s.t.run_ms) / 1000 : s.m.reads / 500u;
    char clock[12];
    burst_fmt_clock(secs, clock, sizeof(clock));
    snprintf(right, sizeof(right), "%s", clock);
    trial_rule(x, y, w, "SINCE START", right, LAP_WHITE | LAP_BRIGHT);
    const meter_span_t *p = &s.m.total;
    if (p->n) {
        const int third = w / 3;
        snprintf(l, sizeof(l), "max %.1f", (double)p->hi);
        lap_put_str(x, y + 1, l, TRIAL_A(LAP_RED | LAP_BRIGHT));
        snprintf(l, sizeof(l), "avg %.1f", p->sum / p->n);
        lap_put_str(x + third, y + 1, l, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
        snprintf(l, sizeof(l), "min %.1f", (double)p->lo);
        lap_put_str(x + 2 * third, y + 1, l, TRIAL_A(LAP_CYAN | LAP_BRIGHT));
    }
    snprintf(l, sizeof(l), "READS %lu, one every 2 ms", (unsigned long)s.m.reads);
    lap_put_str(x, y + 2, l, LAP_UI_DIM);
    if (s.m.gaps) snprintf(l, sizeof(l), "GAPS %lu: readings were lost there", (unsigned long)s.m.gaps);
    else snprintf(l, sizeof(l), "no gaps");
    lap_put_str(x, y + 3, l, s.m.gaps ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_DIM);
}

static int put_clip(int x, int y, int room, const char *text, uint8_t attr)
{
    char t[64];
    if (room <= 0) return 0;
    snprintf(t, sizeof(t), "%s", text);
    if ((int)strlen(t) > room) t[room] = 0;
    lap_put_str(x, y, t, attr);
    return (int)strlen(t);
}

static void watch_view(int x, int y, int w)
{
    char r[40], l[64];
    const meter_alarm_t *a = &s.m.alarm;
    if (!s.cfg.al_on) snprintf(r, sizeof(r), "off");
    else if (w >= 44)
        snprintf(r, sizeof(r), "%s %.1f, hold %s, %s", SIDE_NAMES[s.cfg.al_below], (double)s.cfg.al_db,
                 HOLD_NAMES[s.cfg.hold_i], TELL_NAMES[s.cfg.tell_i]);
    else snprintf(r, sizeof(r), "%s %.1f", SIDE_NAMES[s.cfg.al_below], (double)s.cfg.al_db);
    trial_rule(x, y, w, "ALARM", r, LAP_WHITE | LAP_BRIGHT);
    char past[12];
    burst_fmt_clock(meter_alarm_secs(a), past, sizeof(past));
    if (!s.cfg.al_on) {
        snprintf(l, sizeof(l), "off, set to %s %.1f dBFS", SIDE_NAMES[s.cfg.al_below], (double)s.cfg.al_db);
        put_clip(x, y + 1, w, l, LAP_UI_DIM);
    } else if (s.ran && a->in) {
        snprintf(l, sizeof(l), "TRIPPED %.1f  %lu trip%s  %s past", (double)s.m.level, (unsigned long)a->trips, a->trips == 1 ? "" : "s", past);
        put_clip(x, y + 1, w, l, TRIAL_A(LAP_UI_ALARM));
    } else {
        lap_put_str(x, y + 1, "ARMED", TRIAL_A(LAP_UI_VALUE));
        snprintf(l, sizeof(l), "%lu trip%s  %s past", (unsigned long)a->trips, a->trips == 1 ? "" : "s", past);
        put_clip(x + 7, y + 1, w - 7, l, LAP_UI_TEXT);
        const int lx = x + 7 + (int)strlen(l) + 2;
        if (s.alarm_when[0] && lx + 13 <= x + w) {
            snprintf(l, sizeof(l), "last %s", s.alarm_when);
            lap_put_str(lx, y + 1, l, LAP_UI_DIM);
        }
    }
    const lvlog_t *L = &s.log;
    const bool live = s.t.on && s.t.run_ms;
    if (L->on && !live) snprintf(r, sizeof(r), "waits for START");
    else snprintf(r, sizeof(r), "every %s", EVERY_NAMES[s.cfg.every_i]);
    trial_rule(x, y + 2, w, "LOG", r, LAP_WHITE | LAP_BRIGHT);
    if (L->on) {
        int lx = x + put_clip(x, y + 3, w, file_name(L->path), live ? TRIAL_A(LAP_UI_LIVE) : LAP_UI_TEXT) + 2;
        snprintf(l, sizeof(l), "%lu lines", (unsigned long)L->lines);
        lx += put_clip(lx, y + 3, x + w - lx, l, LAP_UI_TEXT) + 2;
        if (L->dropped) {
            snprintf(l, sizeof(l), "%lu lost", (unsigned long)L->dropped);
            put_clip(lx, y + 3, x + w - lx, l, TRIAL_A(LAP_UI_WARN));
        }
    } else if (L->err[0]) put_clip(x, y + 3, w, L->err, TRIAL_A(LAP_UI_ALARM));
    else if (L->lines) {
        snprintf(l, sizeof(l), "off: %lu lines in %s", (unsigned long)L->lines, file_name(L->path));
        put_clip(x, y + 3, w, l, LAP_UI_DIM);
    } else put_clip(x, y + 3, w, "off, nothing written yet", LAP_UI_DIM);
}

static void session_view(int x, int y, int w)
{
    char right[16], l[64];
    const uint32_t secs = s.t.run_ms && s.t.on ? (lap_millis() - s.t.run_ms) / 1000 : s.m.reads / 500u;
    burst_fmt_clock(secs, right, sizeof(right));
    trial_rule(x, y, w, "SESSION", s.ran ? right : NULL, LAP_WHITE | LAP_BRIGHT);
    const meter_span_t *p = &s.m.total;
    if (!s.ran || !p->n) {
        lap_put_str(x, y + 1, "no session yet: START begins one", LAP_UI_DIM);
        return;
    }
    const int third = w / 3;
    snprintf(l, sizeof(l), "max %.1f", (double)p->hi);
    lap_put_str(x, y + 1, l, TRIAL_A(LAP_RED | LAP_BRIGHT));
    snprintf(l, sizeof(l), "avg %.1f", p->sum / p->n);
    lap_put_str(x + third, y + 1, l, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
    snprintf(l, sizeof(l), "min %.1f", (double)p->lo);
    lap_put_str(x + 2 * third, y + 1, l, TRIAL_A(LAP_CYAN | LAP_BRIGHT));
    const meter_alarm_t *a = &s.m.alarm;
    char past[12];
    burst_fmt_clock(meter_alarm_secs(a), past, sizeof(past));
    snprintf(l, sizeof(l), "%s %.1f:", SIDE_NAMES[s.cfg.al_below], (double)s.cfg.al_db);
    lap_put_str(x, y + 2, l, TRIAL_A(LAP_UI_VALUE));
    const int lx = x + (int)strlen(l) + 1;
    snprintf(l, sizeof(l), "%s, %.0f%%, %lu trip%s", past, a->over_reads * 100.0 / p->n, (unsigned long)a->trips, a->trips == 1 ? "" : "s");
    put_clip(lx, y + 2, x + w - lx, l, s.cfg.al_on ? LAP_UI_TEXT : LAP_UI_DIM);
    snprintf(l, sizeof(l), "READS %lu  GAPS %lu  %d min kept", (unsigned long)p->n, (unsigned long)s.m.gaps, s.mins.n);
    put_clip(x, y + 3, w, l, s.m.gaps ? TRIAL_A(LAP_UI_WARN) : LAP_UI_DIM);
}

static int chart_fill(int slots)
{
    meter_ivl_t part;
    meter_roll_partial(&s.m.minute, &part);
    const bool have_part = s.ran && part.span.n > 0;
    if (slots > METER_MINUTES + 1) slots = METER_MINUTES + 1;
    const int total = s.mins.n + (have_part ? 1 : 0);
    int skip = total > slots ? total - slots : 0, k = 0;
    for (int i = 0; i < s.mins.n; i++) {
        if (skip) { skip--; continue; }
        s.chart[k++] = s.mins.v[i];
    }
    if (have_part) {
        const meter_span_t *p = &part.span;
        s.chart[k++] = (meter_minute_t){ p->lo, p->hi, (float)(p->sum / p->n), p->n, s.min_tod };
    }
    return k;
}

static int dot_of(float v, float lo, float hi, int dots)
{
    float f = (v - lo) / (hi - lo);
    if (!(f > 0)) f = 0;
    if (f > 1) f = 1;
    return (int)(f * (float)(dots - 1) + 0.5f);
}

static void minutes_band(int x, int y, int w, int h, int n, float lo, float hi)
{
    static const uint8_t COL[2][4] = { { 0x40, 0x04, 0x02, 0x01 }, { 0x80, 0x20, 0x10, 0x08 } };
    const int dots = h * 4;
    for (int c = 0; c < w; c++) {
        int a[2] = { -1, -1 }, b[2] = { -2, -2 }, m[2] = { -9, -9 };
        for (int sl = 0; sl < 2; sl++) {
            const int i = n - (w - c) * 2 + sl;
            if (i < 0 || !s.chart[i].n) continue;
            a[sl] = dot_of(s.chart[i].lo, lo, hi, dots);
            b[sl] = dot_of(s.chart[i].hi, lo, hi, dots);
            m[sl] = dot_of(s.chart[i].avg, lo, hi, dots);
        }
        for (int row = 0; row < h; row++) {
            const int base = (h - 1 - row) * 4;
            uint8_t bits = 0;
            bool mean = false;
            for (int sl = 0; sl < 2; sl++)
                for (int d = 0; d < 4; d++) {
                    if (base + d >= a[sl] && base + d <= b[sl]) bits |= COL[sl][d];
                    if (base + d == m[sl]) mean = true;
                }
            if (bits)
                lap_put_cell(x + c, y + row, LAP_BRAILLE(bits),
                             mean ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : TRIAL_A(LAP_GREEN));
        }
    }
}

static void minutes_chart(int x, int y, int w, int h)
{
    trial_rule(x, y, w, "PER MINUTE", "low..high, mean", LAP_WHITE | LAP_BRIGHT);
    const int gw = w - 6, gh = h - 2;
    if (gw < 8 || gh < 2) return;
    const int n = chart_fill(gw * 2);
    float lo = 0, hi = 0;
    bool any = false;
    for (int i = 0; i < n; i++) {
        if (!s.chart[i].n) continue;
        if (!any || s.chart[i].lo < lo) lo = s.chart[i].lo;
        if (!any || s.chart[i].hi > hi) hi = s.chart[i].hi;
        any = true;
    }
    if (!any) {
        trial_wrap(x + 1, y + 2, w - 2, 2, "each minute's low, mean and high lands here, two minutes a column",
                   LAP_UI_DIM);
        return;
    }
    lo = floorf(lo / 5) * 5 - 5;
    hi = ceilf(hi / 5) * 5 + 5;
    if (hi - lo < 20) { const float mid = (hi + lo) / 2; lo = mid - 10; hi = mid + 10; }
    for (float d = ceilf(lo / 10) * 10; d < hi; d += 10) {
        const int r = y + 1 + (int)((hi - d) / (hi - lo) * gh);
        if (r > y && r < y + 1 + gh) lap_hline(x, r, gw, '.', LAP_UI_FAINT);
    }
    int ar = -1;
    if (s.cfg.al_on && s.cfg.al_db > lo && s.cfg.al_db < hi) {
        ar = y + 1 + (int)((hi - s.cfg.al_db) / (hi - lo) * gh);
        if (ar > y && ar < y + 1 + gh) lap_hline(x, ar, gw, '-', TRIAL_A(LAP_RED));
        else ar = -1;
    }
    minutes_band(x, y + 1, gw, gh, n, lo, hi);
    char v[12];
    snprintf(v, sizeof(v), "%.0f", (double)hi);
    lap_put_str(x + gw + 1, y + 1, v, LAP_UI_DIM);
    snprintf(v, sizeof(v), "%.0f", (double)lo);
    lap_put_str(x + gw + 1, y + gh, v, LAP_UI_DIM);
    if (ar > y + 1 && ar < y + gh) lap_put_str(x + gw + 1, ar, "ALM", TRIAL_A(LAP_UI_ALARM));
    const int ay = y + 1 + gh;
    lap_hline(x, ay, gw, '-', LAP_UI_FAINT);
    static const int AGO[] = { 30, 60, 90 };
    static const char *const AGO_TEXT[] = { "-30m", "-1h", "-90m" };
    for (int i = 0; i < 3; i++) {
        const int c = gw - 1 - AGO[i] / 2;
        if (c < 2) break;
        lap_put_str(x + c - (int)strlen(AGO_TEXT[i]) / 2, ay, AGO_TEXT[i], LAP_UI_DIM);
    }
    lap_put_str(x + gw - 3, ay, "now", LAP_UI_DIM);
}

static void minute_row(int x, int y, bool reads, const char *when, uint8_t when_ink, const meter_minute_t *v)
{
    char l[16];
    lap_put_str(x, y, when, when_ink);
    if (!v->n) {
        lap_put_str(x + 10, y, "no readings (a gap)", LAP_UI_DIM);
        return;
    }
    snprintf(l, sizeof(l), "%7.1f", (double)v->lo);
    lap_put_str(x + 8, y, l, TRIAL_A(LAP_CYAN | LAP_BRIGHT));
    snprintf(l, sizeof(l), "%7.1f", (double)v->avg);
    lap_put_str(x + 15, y, l, TRIAL_A(LAP_YELLOW | LAP_BRIGHT));
    snprintf(l, sizeof(l), "%7.1f", (double)v->hi);
    lap_put_str(x + 22, y, l, TRIAL_A(LAP_RED | LAP_BRIGHT));
    if (reads) {
        snprintf(l, sizeof(l), "%7lu", (unsigned long)v->n);
        lap_put_str(x + 29, y, l, LAP_UI_DIM);
    }
}

static void minutes_table(int x, int y, int w, int h)
{
    char right[16];
    snprintf(right, sizeof(right), "%d kept", s.mins.n);
    trial_rule(x, y, w, "LAST MINUTES", right, LAP_WHITE | LAP_BRIGHT);
    const bool reads = w >= 36;
    lap_put_str(x, y + 1, reads ? "FROM        MIN    AVG    MAX  READS" : "FROM        MIN    AVG    MAX", LAP_UI_DIM);
    int yy = y + 2;
    const int end = y + h;
    meter_ivl_t part;
    meter_roll_partial(&s.m.minute, &part);
    if (s.ran && part.span.n && yy < end) {
        const meter_span_t *p = &part.span;
        const meter_minute_t v = { p->lo, p->hi, (float)(p->sum / p->n), p->n, s.min_tod };
        const bool live = s.t.on && s.t.run_ms;
        minute_row(x, yy++, reads, live ? "now" : "end", live ? TRIAL_A(LAP_UI_LIVE) : LAP_UI_TEXT, &v);
    }
    for (int ago = 0; ago < s.mins.n && yy < end; ago++) {
        const meter_minute_t *v = meter_minutes_ago(&s.mins, ago);
        char when[12];
        meter_tod_text(v->tod, when, sizeof(when));
        minute_row(x, yy++, reads, when, LAP_UI_TEXT, v);
    }
    if (yy == y + 2) lap_put_str(x, yy, "each whole minute lands here", LAP_UI_DIM);
}

static void radios_view(int x, int y, int w, int h)
{
    trial_rule(x, y, w, "RADIOS", "START needs a free one", LAP_WHITE | LAP_BRIGHT);
    int yy = y + 1;
    if (!s.t.nradios) {
        trial_wrap(x, yy, w, 2, "none found: fit the LR2021 or plug in an SDR", TRIAL_A(LAP_UI_WARN));
        return;
    }
    char l[48];
    for (int i = 0; i < s.t.nradios && yy < y + h - 1; i++, yy++) {
        const lap_radio_info_t *r = &s.t.radios[i];
        lap_put_str(x, yy, i == s.t.src ? ">" : " ", TRIAL_A(LAP_UI_VALUE));
        lap_put_str(x + 2, yy, r->name, LAP_UI_TEXT);
        if (trial_usable(r)) {
            snprintf(l, sizeof(l), "free, %lu-%lu MHz", (unsigned long)(r->min_hz / 1000000u),
                     (unsigned long)(r->max_hz / 1000000u));
            put_clip(x + 11, yy, w - 11, l, TRIAL_A(LAP_UI_LIVE));
        } else {
            snprintf(l, sizeof(l), "%s", r->why[0] ? r->why : !(r->features & LAP_RXF_IQ) ? "no I/Q" : "busy");
            put_clip(x + 11, yy, w - 11, l, TRIAL_A(LAP_UI_WARN));
        }
    }
    if (yy < y + h) put_clip(x, yy, w, "RADIOS on the top bar frees a busy one", LAP_UI_DIM);
}

/* Before the first run: a mast and its carrier, and what it does. */
static void idle_art(int x, int y, int w)
{
    static const char *const ART[] = {
        "      \\  |  /                    ",
        "    -- ( o ) --    ~~~~~~~~~~~~  ",
        "      /  |  \\    ~~~~~~~~~~~~~~~~",
        "        /|\\        ~~~~~~~~~~~~  ",
        "       / | \\                     ",
        "      /  |  \\       12.5 kHz     ",
        "  ___/___|___\\___   one channel  ",
    };
    static const uint8_t INK[] = { TRIAL_A(LAP_YELLOW | LAP_BRIGHT), TRIAL_A(LAP_YELLOW | LAP_BRIGHT),
                                   TRIAL_A(LAP_YELLOW), TRIAL_A(LAP_CYAN | LAP_BRIGHT), TRIAL_A(LAP_CYAN | LAP_BRIGHT),
                                   TRIAL_A(LAP_CYAN | LAP_BRIGHT), TRIAL_A(LAP_GREEN) };
    trial_rule(x, y, w, "ONE CARRIER", NULL, LAP_WHITE | LAP_BRIGHT);
    const int aw = (int)strlen(ART[0]);
    trial_art(x + (w > aw ? (w - aw) / 2 : 0), y + 2, w, ART, 7, INK);
}

static void idle_text(int x, int y, int w, int h)
{
    int yy = y;
    yy += trial_wrap(x, yy, w, 2, s.t.sub, LAP_UI_TEXT);
    yy++;
    if (yy < y + h) yy += trial_wrap(x, yy, w, y + h - yy,
        "START reads the power of the channel every 2 ms: now, the last second and since START, on a -100 to 0 dBFS scale.",
        LAP_UI_DIM);
    if (yy + 1 < y + h) yy += 1 + trial_wrap(x, yy + 1, w, y + h - yy - 1,
        "VIEW v: each minute's low, mean and high. LOG l: a CSV on the card. An ALARM tells you when the level crosses yours.",
        LAP_UI_DIM);
    if (yy + 1 < y + h) trial_wrap(x, yy + 1, w, y + h - yy - 1,
        "OPTIONS: MEASURE, ALARM, LOG and RADIO, kept for next time.", LAP_UI_DIM);
}

static trial_rect_t frame(void)
{
    trial_t *t = &s.t;
    trial_note_progress(t);
    const lap_radio_info_t *r = t->src >= 0 && t->src < t->nradios ? &t->radios[t->src] : NULL;
    snprintf(t->key_text[0], sizeof(t->key_text[0]), "%s", t->on && t->run_ms ? "RUNNING" : t->on ? "WAIT" : "STOPPED");
    snprintf(t->key_text[1], sizeof(t->key_text[1]), "%s", r ? r->name : "ANY");
    if (s.log.on) snprintf(s.key_log, sizeof(s.key_log), "%lu LINES", (unsigned long)s.log.lines);
    else snprintf(s.key_log, sizeof(s.key_log), "%s", s.log.err[0] ? "FAILED" : "OFF");
    int n = 0;
    static const char *const PAGE[PAGES] = { "LIVE", "TURN", "STATS" };
    /* A small square has one row of keys: RADIO and START wait in OPTIONS,
       START comes out when nothing runs. */
    const bool tight = lap_cols() < 50 && lap_rows() < 40, turn = s.page == TURN;
    if (!tight || !t->on) s.keys[n++] = (lap_btn_t){ t->on ? "STOP" : "START", t->key_text[0], 's', t->on, false, false };
    if (!tight && !turn) s.keys[n++] = (lap_btn_t){ "RADIO", t->key_text[1], 'r', false, t->on, false };
    s.keys[n++] = (lap_btn_t){ "VIEW", PAGE[s.page], 'v', false, false, false };
    if (turn) {
        s.keys[n++] = (lap_btn_t){ "KEEP", s.kfig.heard ? "KEPT" : "TURN", 'k', s.kfig.heard > 0, false, false };
        if (!tight || t->on) s.keys[n++] = (lap_btn_t){ "CLEAR", "TURN", 'c', false, false, false };
    } else s.keys[n++] = (lap_btn_t){ "LOG", s.key_log, 'l', s.log.on, false, s.log.err[0] != 0 };
    if (!tight || (!turn && t->on)) s.keys[n++] = (lap_btn_t){ "NOTE", "SAVE", 'n', false, false, false };
    s.keys[n++] = (lap_btn_t)LAP_BTN_OPTIONS;
    s.nkeys = n;
    const int W = lap_cols(), H = lap_rows();
    const int kh = lap_ui_keys_rows(n);
    lap_ui_keys(0, H - kh, W, kh, s.keys, n, -1);

    const int bh = H - kh - 1;
    static char title[32];
    snprintf(title, sizeof(title), s.page == STATS ? " %s: STATS " : s.page == TURN ? " %s: TURN " : " %s ", t->name);
    lap_ui_bezel(0, 0, W, bh, title);
    char badge[12];
    snprintf(badge, sizeof(badge), " %s ", t->maturity);
    lap_put_str(W - 2 - (int)strlen(badge), 0, badge, TRIAL_A(LAP_GREEN | LAP_BRIGHT));
    const int x = 2, w = W - 4, top = 1, last = bh - 2;
    trial_rect_t in = { x, top, w, last - top - 1 };
    if (w < 4 || in.h < 2) in.h = 0;

    char state[64], status[80];
    trial_state(t, state, sizeof(state));
    const bool running = t->on && t->run_ms;
    const bool failed = !t->on && t->why[0];
    snprintf(status, sizeof(status), "%c %s", running ? '*' : failed ? '!' : '-', state);
    int sx = x, sw = w;
    route(&sx, last, &sw, 1);
    if ((int)strlen(status) > sw && sw > 0) {               /* whole words: the RADIOS panel and START say the rest */
        status[sw] = 0;
        char *half = strrchr(status, ':');
        if (half) *half = 0;
    }
    lap_put_str(sx, last, status, running ? TRIAL_A(LAP_GREEN | LAP_BRIGHT)
                                  : failed ? TRIAL_A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_DIM);
    if (t->feedback[0]) lap_put_str(1, bh, t->feedback, LAP_UI_DIM);
    return in;
}

static void build_lines(void)
{
    char (*L)[TRIAL_LINE] = s.t.lines;
    int n = meter_lines(s.ran ? &s.m : NULL, s.hz, L, TRIAL_LINES);
    if (s.ran && s.m.have_level && n < TRIAL_LINES)
        snprintf(L[n++], TRIAL_LINE, "MEAN    %6.1f dBFS over %s", (double)s.m.level, AVG_NAMES[s.cfg.avg_i]);
    if (n < TRIAL_LINES) {
        char past[12];
        burst_fmt_clock(meter_alarm_secs(&s.m.alarm), past, sizeof(past));
        snprintf(L[n++], TRIAL_LINE, "ALARM   %s, %s %.1f: %lu trip%s, %s past", s.cfg.al_on ? "on" : "off",
                 SIDE_NAMES[s.cfg.al_below], (double)s.cfg.al_db, (unsigned long)s.m.alarm.trips, s.m.alarm.trips == 1 ? "" : "s", past);
    }
    if (s.fig.clear && n < TRIAL_LINES) {
        char b[16];
        snprintf(L[n++], TRIAL_LINE, "TURN    strongest %s %s", way_text(b, sizeof(b), s.fig.top_deg), s.compass ? "" : "of the start");
        if (n < TRIAL_LINES) snprintf(L[n++], TRIAL_LINE, "        %.1f dBFS, %.0f deg wide, %.0f dB over back", (double)s.fig.top_db, (double)s.fig.width_deg, (double)s.fig.back_db);
    }
    if ((s.log.on || s.log.lines) && n < TRIAL_LINES)
        snprintf(L[n++], TRIAL_LINE, "LOG     %s, %lu lines", file_name(s.log.path), (unsigned long)s.log.lines);
    for (int ago = 0; ago < 8 && ago < s.mins.n && n < TRIAL_LINES; ago++) {
        const meter_minute_t *v = meter_minutes_ago(&s.mins, ago);
        char when[12];
        meter_tod_text(v->tod, when, sizeof(when));
        if (v->n)
            snprintf(L[n++], TRIAL_LINE, "%s min %6.1f avg %6.1f max %6.1f", when, (double)v->lo, (double)v->avg,
                     (double)v->hi);
        else snprintf(L[n++], TRIAL_LINE, "%s no readings", when);
    }
    s.n = n;
}

static void page_idle(trial_flow_t *f)
{
    int x, y, w, h;
    const bool blocked = s.t.why[0] != 0;
    if (f->cols > 1) {
        if (rest(f, 4, &x, &y, &w, &h)) idle_text(x, y, w, h);
        if (take(f, 9, &x, &y, &w)) { if (blocked) radios_view(x, y, w, 9); else idle_art(x, y, w); }
        if (take(f, 4, &x, &y, &w)) watch_view(x, y, w);
    } else {
        if (take(f, 9, &x, &y, &w)) { if (blocked) radios_view(x, y, w, 9); else idle_art(x, y, w); }
        if (take(f, 4, &x, &y, &w)) watch_view(x, y, w);
        if (rest(f, 4, &x, &y, &w, &h)) idle_text(x, y, w, h);
    }
}

static void page_live(trial_flow_t *f)
{
    int x, y, w, h;
    if (take(f, 6, &x, &y, &w)) now_view(x, y, w);
    if (f->cols > 1) {
        /* Landscape: the last minute over all the other columns, the run below it. */
        if (take(f, 7, &x, &y, &w)) bar_view(x, y, w);
        x = f->r.x + f->cw + 2; w = f->r.w - f->cw - 2; y = f->r.y;
        hist_view(x, y, w, f->r.h - 5);
        y += f->r.h - 4;
        run_view(x, y, w / 2 - 1);
        watch_view(x + w / 2 + 1, y, w - w / 2 - 1);
        return;
    }
    if (take(f, 7, &x, &y, &w)) bar_view(x, y, w);
    if (take(f, 4, &x, &y, &w)) watch_view(x, y, w);
    if (rest(f, 10, &x, &y, &w, &h)) {
        const int hh = h - 5;
        hist_view(x, y, w, hh);
        run_view(x, y + hh + 1, w);
    }
}

static void page_turn(trial_flow_t *f, bool small)
{
    const trial_rect_t r = f->r;
    if (f->cols > 1) {
        const int rw = r.h * 17 / 10 + 6 < r.w * 45 / 100 ? r.h * 17 / 10 + 6 : r.w * 45 / 100, x = r.x + rw + 2, w = r.w - rw - 2;
        rose(r.x, r.y, rw, r.h);
        turn_now(x, r.y, w);
        turn_figures(x, r.y + 2, w);
        if (r.h > 16) hist_view(x, r.y + 11, w, r.h - 11);
    } else if (small) {
        const int rw = r.w - 13;
        turn_now(r.x, r.y, r.w);
        rose(r.x, r.y + 1, rw, r.h - 2);
        turn_column(r.x + rw + 1, r.y + 2, 12);
        turn_says(r.x, r.y + r.h, r.w);
    } else {
        const int rh = r.w * 10 / 17 + 2 < r.h - 18 ? r.w * 10 / 17 + 2 : r.h - 18;
        turn_now(r.x, r.y, r.w);
        rose(r.x, r.y + 1, r.w, rh);
        turn_figures(r.x, r.y + 2 + rh, r.w);
        if (r.h - rh - 11 > 5) hist_view(r.x, r.y + rh + 11, r.w, r.h - rh - 11);
    }
}

static void page_stats(trial_flow_t *f)
{
    int x, y, w, h;
    if (take(f, 4, &x, &y, &w)) session_view(x, y, w);
    if (f->cols > 1) {
        if (take(f, 4, &x, &y, &w)) watch_view(x, y, w);
        f->y = f->r.y + f->r.h;
        if (rest(f, 8, &x, &y, &w, &h)) minutes_chart(x, y, w, h);
        f->y = f->r.y + f->r.h;
        if (rest(f, 4, &x, &y, &w, &h)) minutes_table(x, y, w, h);
        return;
    }
    if (take(f, 12, &x, &y, &w)) minutes_chart(x, y, w, 12);
    if (rest(f, 4, &x, &y, &w, &h)) minutes_table(x, y, w, h);
}

static void draw(void)
{
    lap_clear(LAP_UI_DIM);
    trial_refresh(&s.t);
    radio_track();
    radio_resolve();
    head_read();
    if (trial_due(&s.t)) start();
    pump();
    turn_read();
    drain();
    log_step();
    exp_step();
    cfg_pump();
    cut_read();
    if (!s.view_ms || lap_millis() - s.view_ms >= VIEW_MS) {
        build_lines();
        s.view_ms = lap_millis() ? lap_millis() : 1;
    }
    const trial_rect_t in = frame();
    s.room = TRIAL_LINES;           /* NOTE saves the whole readout */
    if (!in.h) return;
    const bool live = s.t.on && s.t.run_ms;
    trial_flow_t f;
    trial_flow_init(&f, in, 37);
    int x, y, w;
    const bool small = f.cols == 1 && in.h < 24;
    s.small = small;
    if (s.page == TURN && s.ran) { page_turn(&f, small); return; }
    const int gh = small ? 3 : f.cols > 1 ? 6 : 7;      /* the frequency in big figures */
    if (take(&f, gh, &x, &y, &w)) glass(x, y, w, gh, live);
    if (small && s.ran && !s.page) {
        int h;
        if (take(&f, 6, &x, &y, &w)) now_view(x, y, w);
        if (rest(&f, 4, &x, &y, &w, &h)) hist_view(x, y, w, h);
        return;
    }
    if (s.page == STATS) page_stats(&f);
    else if (!s.ran) page_idle(&f);
    else page_live(&f);
}

static bool key(lap_key_t k, char ch)
{
    if (k != LAP_KEY_CHAR) return false;
    switch (ch | 0x20) {
    case 's':
        s.t.feedback[0] = 0;
        if (s.t.on) stop(); else start();
        s.view_ms = 0;
        return true;
    case 'o': options_open(); return true;
    case 'v': s.page = (s.page + 1) % PAGES; return true;
    case 'k':
        if (s.page != TURN) return false;
        if (!s.fig.heard) { say("Nothing to keep yet: turn round first"); return true; }
        s.kept = s.turn; s.kfig = s.fig;
        lap_save_write("turn", &s.kept, sizeof(s.kept), s.compass ? 2 : 1);
        lap_polar_clear(&s.turn); lap_polar_read(&s.turn, &s.fig); s.gyro_deg = 0;
        say("Kept: the next turn is drawn over it");
        return true;
    case 'c':
        if (s.page != TURN) return false;
        if (!s.fig.heard && s.kfig.heard) { lap_polar_clear(&s.kept); lap_polar_read(&s.kept, &s.kfig); lap_save_write("turn", &s.kept, sizeof(s.kept), 0); say("The kept turn is gone too"); return true; }
        lap_polar_clear(&s.turn); lap_polar_read(&s.turn, &s.fig); s.gyro_deg = 0;
        return true;
    case 'l': log_toggle(); return true;
    default: return trial_key(&s.t, ch, s.n < s.room ? s.n : s.room);
    }
}

static bool touch(int col, int row)
{
    const int i = lap_ui_key_hit(col, row);
    return i >= 0 && i < s.nkeys && key(LAP_KEY_CHAR, s.keys[i].key);
}

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    trial_init(&s.t, "level", "CARRIER LEVEL", "Level of one frequency, a 12.5 kHz channel", NULL, "WORKS");
    s.cfg_job = s.dirs_job = s.log.job = s.exp.job = -1;
    s.cfg_wait = 300u;
    s.last_src = -1;
    cfg_load();
    s.hz = s.cfg.hz;
    uint32_t kind = 0;
    if (lap_save_read("turn", &s.kept, sizeof(s.kept), &kind) != (int)sizeof(s.kept) || !kind) lap_polar_clear(&s.kept);
    lap_polar_read(&s.kept, &s.kfig);
    trial_refresh(&s.t);
    start();                        /* it listens as soon as it is open */
}

static void leave(void)
{
    stop();                         /* the board would do it anyway */
    if (s.log.len && s.dirs >= 2 && s.log.job < 0)
        lap_sd_write(s.log.path, s.log.bytes ? LAP_SD_APPEND : 0, s.log.buf, (uint32_t)s.log.len);
    if (s.cfg_dirty && s.cfg_job < 0) lap_save_write("cfg", &s.cfg, sizeof(s.cfg), CFG_SCHEMA);
}

LAP_APP(.id = "level", .name = "CARRIER LEVEL", .sub = "one signal, and which way", .version = "2.0.6",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_GREEN, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "      .   ", "     ##   ", "   ####   ", " ######   ", "__________", " CARRIER  " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
