/* MORSE: every Morse signal in the band at once, and how sure each letter is.
 *
 * The radio picked under RADIO listens to about 250 kHz. lap_cw finds the keyed
 * carriers in it and reads up to eight of them at the same time, from their first
 * letter on. Only receiving; nothing is sent.
 *
 * BAND     the spectrum with a number over each station, and a tape for each: its
 *          level as it came, with every letter under its own dots and dashes. All
 *          tapes run on one clock.
 * STATION  one of them large, what it said, and the hand that sends: how long its
 *          dots, dashes and gaps are against 1, 3 and 7.
 * HISTORY  what was said, by whom, when and where; EXPORT and LOG write it as CSV.
 *
 * A letter is white when it is sure, yellow when it could be another one, and dim
 * while it can still change. Nothing is filled in from a word list.
 *
 * Keys: v or tab the next page, up and down the next station, , . the band by half
 * its width, r radio, s sidetone, l log, e export, o options. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_tabs.h"
#include "../burst/trial_page.h"
#include "lap_letters.h"
#include "lap_cw.h"
#include "lap_film.h"
#include "morse_core.h"
#include <math.h>
#include <stdlib.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define DIM LAP_UI_DIM
#define TXT LAP_UI_TEXT
#define WHT A(LAP_WHITE | LAP_BRIGHT)
#define YEL A(LAP_YELLOW | LAP_BRIGHT)
#define GRN A(LAP_GREEN | LAP_BRIGHT)
#define CYN A(LAP_CYAN | LAP_BRIGHT)
#define RED A(LAP_RED | LAP_BRIGHT)
#define MAG A(LAP_MAGENTA | LAP_BRIGHT)
#define DULL(a) ((uint8_t)((a) & ~LAP_BRIGHT))
#define READ_PAIRS 2048
#define WANT_RATE 250000u
#define CARD_DIR "/sdcard/lakeshark"
#define LOG_DIR "/sdcard/lakeshark/morse"
#define LOG_CAP 4096
#define SAVE_SLOT "morse"
#define SAVE_SCHEMA 1u
#define FILM_BINS 256
#define FILM_SLOTS 240
#define LINES_MAX 32

LAP_ICON_PX("....................",
            "....................",
            "...........bb.......",
            "..........b..b......",
            "..........b..b......",
            "...........bb.......",
            "............e.......",
            "............e.......",
            "..8888888888888888..",
            "..8..............8..",
            "..8888888888888888..",
            "....................",
            "..aa.aaaa.aa.aa.aaaa",
            "....................",
            "..ee.ee.eeee.ee.ee..",
            "....................",
            "....................",
            "....................");

/* As 1.x saved it. offset, thr, snr, fixed, wpm and offset_chosen steered the old
   decoder; they stay so that a saved record is still read. */
typedef struct {
    uint64_t center;
    int32_t offset;
    int32_t gain;
    uint16_t pitch;
    uint8_t thr, snr, fixed, wpm, gap_s, tone_on, volume, log_on, offset_chosen, spare;
    char radio[16];
} morse_pref_t;

enum { PAGE_BAND, PAGE_STATION, PAGE_HIST, PAGES };
enum { JOB_NONE, JOB_DIR1, JOB_DIR2, JOB_LOG, JOB_EXPORT };

/* What the app keeps of each place in lap_cw: the message that is coming in, and
   the last one that was finished, so a station that pauses does not go blank. */
typedef struct { int id; uint32_t taken; morse_seg_t seg; morse_msg_t last; char call[12]; } said_t;

static struct {
    trial_t t;
    int src;                    /* the radio in use, to see a new pick */
    uint32_t retry_ms;
    uint64_t center;
    lap_cw_t *cw;
    int16_t *iq;
    int fed;
    uint64_t next;              /* the sample that should come */
    uint32_t pumped_ms;
    int32_t cut_ms, kept_ms;    /* the last time samples were lost, and the last time more stations were allowed */
    bool full;                  /* there was no memory */
    float *spec;
    uint32_t spec_seq;
    float quiet_db;
    lap_film_t film;
    void *film_mem;
    said_t said[LAP_CW_MAX];
    int pick;                   /* the slot of the picked station, -1 for the first */
    int order[LAP_CW_MAX], norder, top, room;
    int now;                    /* the slot whose letters stand large on BAND */
    uint32_t from;              /* CLEAR SCREEN: messages before this one are in HISTORY only */
    /* the sidetone */
    int16_t pcm[4096];
    int npcm, snd_slot;
    int32_t snd_ms;
    float tone_ph, snd_was;
    /* HISTORY */
    morse_ring_t ring;
    morse_msg_t *store, msg;
    int hsel, htop, hrows, hy;
    bool asked;                 /* whether there is a card */
    bool hopen, hist_new;
    /* layout */
    int page, cols, tab_y, tab_h, kh, ky, nkeys;
    bool wide, small;
    lap_btn_t keys[7];
    char kt[7][16];
    int sy, sh, sx, sw;         /* the strip */
    int ly, lh, lcols, lw, lx;  /* the lanes */
    uint16_t up[256], down[256];
    int start[48], count[48];
    char tape[1600];
    /* saved */
    morse_pref_t pref;
    bool dirty;
    uint32_t dirty_at;
    int save_job;
    bool sd_fitted, dirs;
    int dir_stage, job, job_kind, job_msgs, job_file;
    char log_path[96];
    char logbuf[LOG_CAP], line[MORSE_MSG_MAX * 2 + 128];
    int loglen, log_msgs, log_file, log_err;
    uint32_t log_written, log_dropped;
    char *exp_buf;
    int exp_len, exp_msgs;
    char exp_path[96];
    char note[96];
    uint32_t note_at;
    uint8_t note_attr;
} s;

static void note(uint8_t attr, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s.note, sizeof(s.note), fmt, ap);
    va_end(ap);
    s.note_attr = attr;
    s.note_at = lap_millis() | 1u;
}
static void changed(void) { s.dirty = true; s.dirty_at = lap_millis(); }
static const char *base(const char *p)
{
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}
static void fmt_mhz(char *out, size_t cap, uint64_t hz)
{
    /* four digits: a receiver is off by more than the fifth */
    const uint32_t d = (uint32_t)(hz % 1000000u);
    snprintf(out, cap, "%lu.%04lu", (unsigned long)(hz / 1000000u), (unsigned long)(d / 100u));
}

/* ---- LOG and EXPORT --------------------------------------------------- */

static void log_new_file(void)
{
    lap_time_t t;
    lap_time(&t);
    char p[96], h[64];
    morse_csv_path(p, sizeof(p), LOG_DIR, "morse", t.year, t.month, t.day, t.hour, t.minute, -1);
    if (!strcmp(p, s.log_path)) morse_csv_path(p, sizeof(p), LOG_DIR, "morse", t.year, t.month, t.day, t.hour, t.minute, t.second);
    snprintf(s.log_path, sizeof(s.log_path), "%s", p);
    s.log_file++;
    s.log_written = s.log_dropped = 0;
    const int hl = morse_csv_header(h, sizeof(h));
    if (hl > 0 && s.loglen + hl <= LOG_CAP) {
        memmove(s.logbuf + hl, s.logbuf, (size_t)s.loglen);
        memcpy(s.logbuf, h, (size_t)hl);
        s.loglen += hl;
    }
}

static void log_queue(const morse_msg_t *m)
{
    if (!s.pref.log_on || s.log_err) return;
    if (!s.log_path[0]) log_new_file();
    const int n = morse_csv_line(s.line, sizeof(s.line), m);
    if (n <= 0 || s.loglen + n > LOG_CAP) { s.log_dropped++; return; }
    memcpy(s.logbuf + s.loglen, s.line, (size_t)n);
    s.loglen += n;
    s.log_msgs++;
}

static void log_set(bool on)
{
    if (on && !s.sd_fitted) { note(A(LAP_UI_WARN), "no card in the slot: LOG stays off"); return; }
    s.pref.log_on = on;
    changed();
    if (!on) { note(LAP_UI_DIM, "LOG off, HISTORY keeps the last %d messages", MORSE_RING_MAX); return; }
    if (s.log_err || !s.log_path[0]) { s.log_err = 0; log_new_file(); }
    note(A(LAP_UI_LIVE), "LOG on: each message goes to %s", base(s.log_path));
}

static void log_key(void)
{
    if (s.pref.log_on && s.log_err) {
        s.log_err = 0;
        log_new_file();
        note(LAP_UI_DIM, "LOG: trying the card again in %s", base(s.log_path));
        return;
    }
    log_set(!s.pref.log_on);
}

static void card_failed(int kind, int r)
{
    s.dirs = false;
    s.dir_stage = 0;
    const bool dir = kind == JOB_DIR1 || kind == JOB_DIR2;
    if ((kind == JOB_EXPORT || dir) && s.exp_buf) {
        note(A(LAP_UI_ALARM), "EXPORT failed (%d): is the card in?", r);
        free(s.exp_buf);
        s.exp_buf = NULL;
    }
    if (kind == JOB_LOG || (dir && s.loglen)) {
        s.log_err = r;
        s.loglen = s.log_msgs = 0;
    }
}

static void card_step(void)
{
    if (s.job >= 0) {
        const int r = lap_sd_poll(s.job);
        if (r == LAP_SD_PENDING) return;
        const int kind = s.job_kind;
        s.job = -1;
        s.job_kind = JOB_NONE;
        if (r < 0) { card_failed(kind, r); return; }
        if (kind == JOB_DIR1) s.dir_stage = 1;
        else if (kind == JOB_DIR2) s.dirs = true;
        else if (kind == JOB_LOG && s.job_file == s.log_file) s.log_written += (uint32_t)s.job_msgs;
        else if (kind == JOB_EXPORT) {
            note(A(LAP_UI_LIVE), "EXPORT saved %d messages to %s", s.exp_msgs, base(s.exp_path));
            free(s.exp_buf);
            s.exp_buf = NULL;
        }
        return;
    }
    const bool want_exp = s.exp_buf != NULL, want_log = s.loglen > 0 && !s.log_err;
    if ((!want_exp && !want_log) || !s.sd_fitted) return;
    int j;
    if (!s.dirs) {
        j = lap_sd_mkdir(s.dir_stage ? LOG_DIR : CARD_DIR);
        if (j == LAP_SD_EBUSY) return;
        if (j < 0) { card_failed(JOB_DIR1, j); return; }
        s.job = j;
        s.job_kind = s.dir_stage ? JOB_DIR2 : JOB_DIR1;
        return;
    }
    if (want_exp) {
        j = lap_sd_write(s.exp_path, 0, s.exp_buf, (uint32_t)s.exp_len);
        if (j == LAP_SD_EBUSY) return;
        if (j < 0) { card_failed(JOB_EXPORT, j); return; }
        s.job = j;
        s.job_kind = JOB_EXPORT;
        return;
    }
    j = lap_sd_write(s.log_path, LAP_SD_APPEND, s.logbuf, (uint32_t)s.loglen);
    if (j == LAP_SD_EBUSY) return;
    if (j < 0) { card_failed(JOB_LOG, j); return; }
    s.job = j;
    s.job_kind = JOB_LOG;
    s.job_msgs = s.log_msgs;
    s.job_file = s.log_file;
    s.loglen = s.log_msgs = 0;
}

static void export_all(void)
{
    if (s.exp_buf) { note(LAP_UI_DIM, "EXPORT is still writing %s", base(s.exp_path)); return; }
    if (!s.ring.count) { note(A(LAP_UI_WARN), "EXPORT: nothing in HISTORY yet"); return; }
    if (!s.sd_fitted) { note(A(LAP_UI_WARN), "EXPORT: no card in the slot"); return; }
    const size_t cap = 96 + (size_t)s.ring.count * sizeof(s.line);
    s.exp_buf = malloc(cap);
    if (!s.exp_buf) { note(A(LAP_UI_ALARM), "EXPORT: not enough memory"); return; }
    int n = morse_csv_header(s.exp_buf, cap);
    for (int k = s.ring.count - 1; k >= 0 && n > 0; k--) {
        const int w = morse_csv_line(s.exp_buf + n, cap - (size_t)n, morse_ring_at(&s.ring, k));
        if (w > 0) n += w;
    }
    s.exp_len = n > 0 ? n : 0;
    s.exp_msgs = s.ring.count;
    lap_time_t t;
    lap_time(&t);
    morse_csv_path(s.exp_path, sizeof(s.exp_path), LOG_DIR, "morse-export", t.year, t.month, t.day, t.hour, t.minute, t.second);
    note(LAP_UI_DIM, "EXPORT writing %d messages to %s", s.exp_msgs, base(s.exp_path));
}

/* ---- what is kept between runs ----------------------------------------- */

static uint8_t clamp8(int v, int lo, int hi) { return (uint8_t)(v < lo ? lo : v > hi ? hi : v); }

static void load_prefs(void)
{
    s.pref = (morse_pref_t){ .center = 433900000u, .gain = LAP_GAIN_AUTO, .pitch = 700, .thr = 55, .snr = 10,
                             .wpm = 20, .gap_s = 4, .volume = 6 };
    morse_pref_t p;
    uint32_t schema = 0;
    if (lap_save_read(SAVE_SLOT, &p, sizeof(p), &schema) != (int)sizeof(p) || schema != SAVE_SCHEMA) return;
    p.radio[sizeof(p.radio) - 1] = 0;
    p.thr = clamp8(p.thr, 30, 80);
    p.snr = clamp8(p.snr, 3, 20);
    p.wpm = clamp8(p.wpm, 5, 50);
    p.gap_s = clamp8(p.gap_s, 1, 30);
    p.volume = clamp8(p.volume, 1, 10);
    if (p.pitch < 400 || p.pitch > 1000) p.pitch = 700;
    p.fixed = p.fixed != 0;
    p.tone_on = p.tone_on != 0;
    p.log_on = p.log_on != 0;
    p.offset_chosen = p.offset_chosen != 0;
    if (!p.center) p.center = 433900000u;
    s.pref = p;
}

static void save_now(void)
{
    s.pref.center = s.center;
    const int j = lap_save_write(SAVE_SLOT, &s.pref, sizeof(s.pref), SAVE_SCHEMA);
    if (j >= 0) { s.save_job = j; s.dirty = false; }
    else if (j == LAP_SD_EBUSY) s.dirty_at = lap_millis();
    else s.dirty = false;
}

static void save_step(void)
{
    if (s.save_job >= 0) {
        if (lap_sd_poll(s.save_job) == LAP_SD_PENDING) return;
        s.save_job = -1;
    }
    if (s.dirty && lap_millis() - s.dirty_at >= 1500 && !lap_options_showing()) save_now();
}

/* ---- the stations and what they say ------------------------------------ */

static const lap_cw_station_t *station(int i) { return s.cw && i >= 0 && i < LAP_CW_MAX && s.cw->st[i].state != LAP_CW_FREE ? &s.cw->st[i] : NULL; }
static bool reads(int i) { const lap_cw_station_t *x = station(i); return x && x->state == LAP_CW_READS; }
static uint8_t ink(int slot)
{
    static const uint8_t C[LAP_CW_MAX] = { LAP_CYAN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT,
                                           LAP_RED | LAP_BRIGHT, LAP_BLUE | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT, LAP_YELLOW };
    return A(C[slot & 7]);
}
static uint64_t at_hz(const lap_cw_station_t *x)
{
    const float hz = x->tone_hz > 0 ? x->carrier_hz : x->hz;
    return s.center + (int64_t)(int32_t)(hz < 0 ? hz - 0.5f : hz + 0.5f);
}

/* A keyed tone stands in the band several times until lap_cw sees that it is one sender. */
static bool twin_of(const morse_msg_t *a, const morse_msg_t *b)
{
    const int64_t off = (int64_t)(a->freq_hz - b->freq_hz);
    const int sec = (a->hour - b->hour) * 3600 + (a->minute - b->minute) * 60 + a->second - b->second;
    if (off < 200 && off > -200) return false;      /* that is the same one, saying it again */
    return off < 9000 && off > -9000 && sec < 4 && sec > -4 && b->len >= a->len && strstr(b->text, a->text);
}
static void finish_message(int i)
{
    said_t *q = &s.said[i];
    if (morse_seg_take(&q->seg, &s.msg) <= 0) return;
    for (int k = 0; k < LAP_CW_MAX; k++) if (k != i && !morse_seg_empty(&s.said[k].seg) && twin_of(&s.msg, &s.said[k].seg.m)) return;
    for (int k = 0; k < 8; k++) { const morse_msg_t *m = morse_ring_at(&s.ring, k); if (m && twin_of(&s.msg, m)) return; }
    if (s.msg.call[0]) snprintf(q->call, sizeof(q->call), "%s", s.msg.call);
    q->last = s.msg;
    morse_ring_push(&s.ring, &s.msg);
    log_queue(&s.msg);
    if (s.page == PAGE_HIST && (s.hsel > 0 || s.hopen)) s.hsel++;
    if (s.hsel >= s.ring.count) s.hsel = s.ring.count ? s.ring.count - 1 : 0;
    if (s.page != PAGE_HIST) s.hist_new = true;
}

static void begin_message(int i, const lap_cw_station_t *x, const lap_cw_letter_t *l)
{
    lap_time_t t;
    lap_time(&t);
    /* it began when its first letter did, some seconds ago */
    int sec = t.hour * 3600 + t.minute * 60 + t.second - (s.cw->now_ms - l->at_ms) / 1000;
    if (sec < 0) sec = 0;
    morse_msg_t *m = &s.said[i].seg.m;
    m->year = (int16_t)t.year;
    m->month = (uint8_t)t.month;
    m->day = (uint8_t)t.day;
    m->hour = (uint8_t)(sec / 3600);
    m->minute = (uint8_t)(sec / 60 % 60);
    m->second = (uint8_t)(sec % 60);
    m->synced = t.synced;
    m->freq_hz = at_hz(x);
    m->tone_hz = (int32_t)x->hz;
}

static void hear(int i, const lap_cw_station_t *x, const lap_cw_letter_t *l)
{
    morse_seg_t *g = &s.said[i].seg;
    const char *name = lap_cw_name(l->c);
    const char bit = l->sure < 80 ? (char)MORSE_DOUBT : 0;
    char put[8];
    int n = 0;
    if (name[1]) { put[n++] = '<'; put[n++] = name[0]; put[n++] = name[1]; put[n++] = '>'; }
    else put[n++] = name[0];
    if (g->m.len + n + 1 > MORSE_MSG_MAX) finish_message(i);
    if (morse_seg_empty(g)) begin_message(i, x, l);
    else if (l->space) morse_seg_add(g, ' ', 0, 0, 0);
    for (int k = 0; k < n; k++) morse_seg_add(g, (char)(put[k] | bit), (uint32_t)l->at_ms, (int)(x->wpm + 0.5f), (int)x->snr_db);
    /* who it is, as soon as the word is over */
    char c[12];
    if (l->space && morse_call(g->m.text, g->m.len, c, sizeof(c))) snprintf(s.said[i].call, sizeof(s.said[i].call), "%s", c);
}

/* The letters that were settled since the last frame, and messages that are over. */
static void gather(void)
{
    const int32_t gap = s.pref.gap_s * 1000;
    for (int i = 0; s.cw && i < LAP_CW_MAX; i++) {
        const lap_cw_station_t *x = &s.cw->st[i];
        said_t *q = &s.said[i];
        const int id = x->state == LAP_CW_FREE ? 0 : x->id;
        if (id != q->id) {
            finish_message(i);
            memset(q, 0, sizeof(*q));
            q->id = id;
            if (s.pick == i) s.pick = -1;
        }
        if (x->state != LAP_CW_READS) continue;
        if (q->taken > x->letters) q->taken = x->letters;       /* it took some back */
        while (q->taken < x->letters) {
            const lap_cw_letter_t *l = lap_cw_at(x, x->letters - 1 - q->taken);
            q->taken++;
            if (!l) continue;
            if (!morse_seg_empty(&q->seg) && l->at_ms - (int32_t)q->seg.last_ms > gap + 3000) finish_message(i);
            hear(i, x, l);
        }
        const bool more = x->nnext && x->next[x->nnext - 1].at_ms > (int32_t)q->seg.last_ms;
        if (!more && morse_seg_due(&q->seg, (uint32_t)s.cw->now_ms, (uint32_t)gap + 2000u, false)) finish_message(i);
    }
}
static void all_over(void) { for (int i = 0; i < LAP_CW_MAX; i++) finish_message(i); }

/* The ones that are read, lowest frequency first, as they stand in the strip. */
static void sort(void)
{
    s.norder = 0;
    for (int i = 0; i < LAP_CW_MAX; i++) {
        if (!reads(i)) continue;
        int k = s.norder++;
        while (k > 0 && s.cw->st[s.order[k - 1]].hz > s.cw->st[i].hz) { s.order[k] = s.order[k - 1]; k--; }
        s.order[k] = i;
    }
}
static int picked(void)
{
    for (int k = 0; k < s.norder; k++) if (s.order[k] == s.pick) return k;
    return 0;
}
static int chosen(void) { return s.norder ? s.order[picked()] : -1; }

/* ---- the radio ---------------------------------------------------------- */

static void film_begin(void)
{
    if (s.film_mem) lap_film_init(&s.film, s.film_mem, FILM_BINS, FILM_SLOTS, 100, -140);
}
static void begin_band(void)
{
    all_over();
    if (s.cw) lap_cw_forget(s.cw);
    s.pick = -1;
    s.next = 0;
    s.quiet_db = 0;
    film_begin();
}
static void close_rx(void)
{
    all_over();
    trial_close(&s.t);
    s.t.on = false;
    s.next = 0;
}
static void open_rx(void)
{
    close_rx();
    s.src = s.t.src;
    s.retry_ms = lap_millis();
    s.t.on = trial_open(&s.t, s.center, WANT_RATE);
    if (!s.t.on) return;
    if (s.t.h > 0 && s.pref.gain != LAP_GAIN_AUTO) lap_rx_gain(s.t.h, s.pref.gain);
    begin_band();
}
static uint32_t rate(void) { return s.t.st.rate_hz ? s.t.st.rate_hz : s.t.cfg.rate_hz ? s.t.cfg.rate_hz : WANT_RATE; }

/* A radio that was taken away or is held by something else is tried again when it is there. */
static void keep_radio(void)
{
    if (s.t.src != s.src) {
        snprintf(s.pref.radio, sizeof(s.pref.radio), "%s", s.t.src >= 0 && s.t.src < s.t.nradios ? s.t.radios[s.t.src].name : "");
        changed();
        open_rx();
        return;
    }
    if (s.t.h > 0 || s.t.settling || lap_millis() - s.retry_ms < 2000) return;
    const int i = trial_choose(&s.t);
    if (i >= 0 && trial_usable(&s.t.radios[i])) open_rx();
    else s.retry_ms = lap_millis();
}

static void tune_to(uint64_t hz)
{
    const lap_radio_info_t *r = s.t.radio >= 0 ? &s.t.radios[s.t.radio] : NULL;
    if (r && (hz < r->min_hz || hz > r->max_hz)) {
        note(A(LAP_UI_WARN), "%s tunes %lu to %lu MHz", r->name, (unsigned long)(r->min_hz / 1000000u), (unsigned long)(r->max_hz / 1000000u));
        return;
    }
    s.center = hz;
    changed();
    if (s.t.h > 0 && lap_rx_tune(s.t.h, hz) == 0) begin_band();
    else open_rx();
}
static void step(int way) { tune_to((uint64_t)((int64_t)s.center + way * (int64_t)(rate() / 2u))); }
static void set_gain(int g)
{
    s.pref.gain = g;
    if (s.t.h > 0) lap_rx_gain(s.t.h, g);
    else if (s.t.settling) s.t.cfg.gain_tenths_db = g;
    changed();
}

/* Samples were lost. The place in time is kept with silence, or letters around the
   hole would be read wrong; and when it goes on, the board is too slow for so many. */
static void hole(uint64_t from)
{
    const uint64_t miss = from - s.next;
    if (miss > s.cw->rate) { all_over(); lap_cw_forget(s.cw); return; }
    memset(s.iq, 0, READ_PAIRS * 4);
    for (uint64_t k = 0; k < miss; k += READ_PAIRS) lap_cw_feed(s.cw, s.iq, (int)(miss - k < READ_PAIRS ? miss - k : READ_PAIRS));
    int held = 0;
    for (int i = 0; i < LAP_CW_MAX; i++) held += s.cw->st[i].state != LAP_CW_FREE;
    if (s.cut_ms && s.cw->now_ms - s.cut_ms < 10000 && held > 1 && s.cw->now_ms - s.kept_ms > 3000) { s.cw->most = held - 1; s.kept_ms = s.cw->now_ms; }
    s.cut_ms = s.cw->now_ms;
}

/* Everything that waits, so that the queue is empty afterwards. */
static void drain(void)
{
    for (int k = 0; k < 64; k++) {
        const int n = lap_rx_read(s.t.h, s.iq, READ_PAIRS, &s.t.meta);
        if (n <= 0) break;
        if (s.next && s.t.meta.first_sample > s.next) {
            s.t.meta.first_sample += (uint64_t)n;       /* the block that was read is gone as well, it was the buffer for the silence */
            hole(s.t.meta.first_sample);
            s.next = s.t.meta.first_sample;
            continue;
        }
        s.next = s.t.meta.first_sample + (uint64_t)n;
        lap_cw_feed(s.cw, s.iq, n);
        s.fed += n;
        if (s.fed >= (int)(s.cw->rate / 30)) { s.fed = 0; lap_cw_work(s.cw); }
    }
}

static void sound(void);
static void pump(void)
{
    const uint32_t began = lap_millis();
    const uint32_t rest = lap_since(began, s.pumped_ms);
    /* Apply the saved gain after opening. A gain outside the new
       radio's range must not keep the receiver from starting. */
    const bool reopening = s.t.settling;
    const bool live = trial_live(&s.t);
    if (reopening && s.t.h > 0 && s.pref.gain != LAP_GAIN_AUTO) lap_rx_gain(s.t.h, s.pref.gain);
    if (!live) return;
    if (!s.cw || s.cw->rate != rate()) {
        if (s.full) return;
        lap_cw_close(s.cw);
        s.cw = lap_cw_open(rate());
        memset(s.said, 0, sizeof(s.said));
        if (!s.cw) { s.full = true; return; }
        s.cw->later = true;
    }
    drain();
    /* The speeds of new stations can wait, samples cannot: they are tried while the queue is
       empty, and it is emptied again in between. Behind a dark panel the pictures are far apart. */
    const uint32_t may = rest > 160 ? 160 : 28;
    for (uint32_t read = lap_millis(); lap_cw_guess(s.cw);) {
        const uint32_t now = lap_millis();
        if (lap_since(now, began) >= may) break;
        if (lap_since(now, read) > 24) { drain(); read = lap_millis(); }
    }
    drain();
    s.pumped_ms = lap_millis();
    if (s.cw->most && s.cw->now_ms - s.kept_ms > 60000) { s.cw->most = s.cw->most >= LAP_CW_MAX - 1 ? 0 : s.cw->most + 1; s.kept_ms = s.cw->now_ms; }
    uint32_t seq;
    if (s.film_mem && lap_rx_spectrum(s.t.h, s.spec, FILM_BINS, &seq) == FILM_BINS && seq != s.spec_seq) {
        s.spec_seq = seq;
        lap_film_add(&s.film, s.spec, FILM_BINS, lap_millis());
        /* the level most of the band is at */
        float lo = 0;
        for (int k = 0; k < FILM_BINS; k += 32) {
            float sum = 0;
            for (int j = 0; j < 32; j++) sum += s.spec[k + j];
            if (!k || sum / 32 < lo) lo = sum / 32;
        }
        s.quiet_db = s.quiet_db < 0 ? s.quiet_db + 0.1f * (lo - s.quiet_db) : lo;
    }
    gather();
    sound();
}

/* The picked station as a tone: loud where its own level is, so the hand is heard as it is. */
static void sound(void)
{
    const int i = chosen();
    if (!s.pref.tone_on || i < 0) { s.npcm = 0; return; }
    const int32_t now = s.cw->now_ms;
    if (i != s.snd_slot || s.snd_ms < now - 500 || s.snd_ms > now) { s.snd_slot = i; s.snd_ms = now - 150; }
    const float turn = 6.2831853f * (float)s.pref.pitch / 16000.0f, loud = 800.0f * (float)s.pref.volume;
    while (s.snd_ms < now - 4 && s.npcm + 16 <= (int)(sizeof(s.pcm) / sizeof(s.pcm[0]))) {
        float v = lap_cw_level(s.cw, i, s.snd_ms, 4);
        v = v < 0.35f ? 0 : v > 1 ? 1 : (v - 0.35f) / 0.65f;        /* the noise in the pauses stays out */
        for (int k = 0; k < 16; k++) {
            s.tone_ph += turn;
            if (s.tone_ph > 6.2831853f) s.tone_ph -= 6.2831853f;
            s.pcm[s.npcm++] = (int16_t)(loud * (s.snd_was + (v - s.snd_was) * (float)k / 16.0f) * sinf(s.tone_ph));
        }
        s.snd_was = v;
        s.snd_ms++;
    }
    const int took = lap_audio_write(s.pcm, s.npcm);
    if (took > 0 && took < s.npcm) memmove(s.pcm, s.pcm + took, (size_t)(s.npcm - took) * 2);
    s.npcm = took > 0 ? s.npcm - took : 0;
}

/* ---- OPTIONS ------------------------------------------------------------- */

/* Where Morse is sent: the low ends of the amateur bands. */
static const double PLACE_MHZ[] = { 7.03, 14.06, 21.06, 28.22, 50.09, 144.1, 432.1, 433.9 };
static const char *const PLACE_NAME[] = { "40 m", "20 m", "15 m", "10 m beacons", "6 m", "2 m", "70 cm", "433.9" };
#define PLACE_N ((int)(sizeof(PLACE_MHZ) / sizeof(PLACE_MHZ[0])))
enum { O_RADIO, O_FREQ, O_AUTOGAIN, O_GAIN, O_GAP, O_SIDE, O_PITCH, O_VOL, O_LOG, O_NEWFILE, O_EXPORT, O_CLEARHIST, O_CLEAR, O_PLACE };

static void clear_history(void)
{
    const int n = s.ring.count;
    morse_ring_clear(&s.ring);
    s.hsel = s.htop = 0;
    s.hopen = s.hist_new = false;
    note(DIM, "HISTORY cleared (%d messages), files on the card stay", n);
}
/* What is still coming in is finished and kept; the pages start empty. */
static void clear_screen(void)
{
    all_over();
    s.from = s.ring.total;
    for (int i = 0; i < LAP_CW_MAX; i++) memset(&s.said[i].last, 0, sizeof(s.said[i].last));
}
static double opt_get(int id)
{
    switch (id) {
    case O_FREQ: return (double)(uint32_t)(s.center / 100u) / 10000.0;
    case O_AUTOGAIN: return s.pref.gain == LAP_GAIN_AUTO;
    case O_GAIN: return s.pref.gain == LAP_GAIN_AUTO ? 0 : s.pref.gain / 10.0;
    case O_GAP: return s.pref.gap_s;
    case O_SIDE: return s.pref.tone_on;
    case O_PITCH: return s.pref.pitch;
    case O_VOL: return s.pref.volume;
    case O_LOG: return s.pref.log_on;
    default: return 0;
    }
}
static void opt_set(int id, double v)
{
    const int iv = (int)(v + (v < 0 ? -0.5 : 0.5));
    const lap_radio_info_t *r = s.t.radio >= 0 ? &s.t.radios[s.t.radio] : NULL;
    if (id >= O_PLACE && id < O_PLACE + PLACE_N) {
        tune_to((uint64_t)(PLACE_MHZ[id - O_PLACE] * 1e6 + 0.5));
        lap_options_close();
        return;
    }
    switch (id) {
    case O_RADIO: trial_pick_radio(&s.t); return;
    case O_FREQ: tune_to((uint64_t)(uint32_t)(v * 10000.0 + 0.5) * 100u); return;
    case O_AUTOGAIN: set_gain(iv ? LAP_GAIN_AUTO : r ? (r->gain_min + r->gain_max) / 2 : 0); return;
    case O_GAIN: set_gain((int)(v * 10.0 + (v < 0 ? -0.5 : 0.5))); return;
    case O_GAP: s.pref.gap_s = clamp8(iv, 1, 30); break;
    case O_SIDE: s.pref.tone_on = iv != 0; s.npcm = 0; break;
    case O_PITCH: s.pref.pitch = (uint16_t)(iv < 400 ? 400 : iv > 1000 ? 1000 : iv); break;
    case O_VOL: s.pref.volume = clamp8(iv, 1, 10); break;
    case O_LOG: log_set(iv != 0); return;
    case O_NEWFILE:
        if (s.pref.log_on && !s.log_err) { log_new_file(); note(A(LAP_UI_LIVE), "LOG: new file %s", base(s.log_path)); }
        else { s.log_path[0] = 0; note(DIM, "LOG is off, it will start in a new file"); }
        return;
    case O_EXPORT: export_all(); return;
    case O_CLEARHIST: clear_history(); return;
    case O_CLEAR: clear_screen(); lap_options_close(); return;
    default: return;
    }
    changed();
}
static const lap_opt_t SIDETONE_ROWS[] = {
    { .label = "SIDETONE", .kind = LAP_OPT_TOGGLE, .id = O_SIDE },
    { .label = "PITCH", .kind = LAP_OPT_LEVEL, .id = O_PITCH, .lo = 400, .hi = 1000, .step = 50, .unit = "Hz" },
    { .label = "VOLUME", .kind = LAP_OPT_LEVEL, .id = O_VOL, .lo = 1, .hi = 10, .step = 1 },
};
static const lap_opt_list_t SIDETONE = { "SIDETONE", SIDETONE_ROWS, 3, NULL, NULL };
static const lap_opt_t LOG_ROWS[] = {
    { .label = "SAVE TO CARD", .kind = LAP_OPT_TOGGLE, .id = O_LOG },
    { .label = "NEW FILE", .kind = LAP_OPT_ACTION, .id = O_NEWFILE },
    { .label = "EXPORT HISTORY", .kind = LAP_OPT_ACTION, .id = O_EXPORT },
    { .label = "CLEAR HISTORY", .kind = LAP_OPT_ACTION, .id = O_CLEARHIST, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t LOG_LIST = { "LOG", LOG_ROWS, 4, NULL, NULL };
/* A cycle takes at most eight choices. Keep all presets in the tray
   and leave direct frequency entry independent of the selected band. */
static lap_opt_t places[PLACE_N];
static const lap_opt_list_t place_list = { "PLACE", places, PLACE_N, NULL, NULL };
static lap_opt_t rows[9];
static lap_opt_list_t root;
static void open_options(void)
{
    const lap_radio_info_t *r = s.t.radio >= 0 ? &s.t.radios[s.t.radio] : NULL;
    int k = 0;
    for (int i = 0; i < PLACE_N; i++)
        places[i] = (lap_opt_t){ .label = PLACE_NAME[i], .kind = LAP_OPT_ACTION, .id = O_PLACE + i };
    rows[k++] = (lap_opt_t){ .label = "PLACE", .kind = LAP_OPT_MENU, .sub = &place_list };
    rows[k++] = (lap_opt_t){ .label = "FREQUENCY", .kind = LAP_OPT_NUMBER, .id = O_FREQ, .lo = r ? (double)(r->min_hz / 1000u) / 1e3 : 1,
                             .hi = r ? (double)(r->max_hz / 1000u) / 1e3 : 6000, .unit = "MHz" };
    rows[k++] = (lap_opt_t){ .label = "RADIO", .kind = LAP_OPT_ACTION, .id = O_RADIO, .step = LAP_OPT_OPENS };
    if (r && (r->features & LAP_RXF_GAIN)) {
        rows[k++] = (lap_opt_t){ .label = "AUTO GAIN", .kind = LAP_OPT_TOGGLE, .id = O_AUTOGAIN };
        rows[k++] = (lap_opt_t){ .label = "GAIN", .kind = LAP_OPT_LEVEL, .id = O_GAIN, .lo = r->gain_min / 10.0, .hi = r->gain_max / 10.0, .step = 3, .unit = "dB" };
    }
    rows[k++] = (lap_opt_t){ .label = "MESSAGE GAP", .kind = LAP_OPT_LEVEL, .id = O_GAP, .lo = 1, .hi = 30, .step = 1, .unit = "s" };
    rows[k++] = (lap_opt_t){ .label = "SIDETONE", .kind = LAP_OPT_MENU, .sub = &SIDETONE };
    rows[k++] = (lap_opt_t){ .label = "LOG", .kind = LAP_OPT_MENU, .sub = &LOG_LIST };
    rows[k++] = (lap_opt_t){ .label = "CLEAR SCREEN", .kind = LAP_OPT_ACTION, .id = O_CLEAR, .step = LAP_OPT_ERASES };
    root = (lap_opt_list_t){ "MORSE", rows, k, opt_get, opt_set };
    lap_options_open(&root);
}

/* ---- pieces of a page ----------------------------------------------------- */

static const uint8_t BIT[2][4] = { { 0x40, 0x04, 0x02, 0x01 }, { 0x80, 0x20, 0x10, 0x08 } };    /* from the bottom up */

static int put_seg(int x, int y, int end, const char *t, uint8_t attr)
{
    for (; *t && x < end; t++, x++) lap_put_cell(x, y, (unsigned char)*t, attr);
    return x;
}
/* Text with its doubtful letters in yellow. */
static void put_text(int x, int y, const char *t, int n, uint8_t attr)
{
    for (int i = 0; i < n; i++) lap_put_cell(x + i, y, (unsigned char)morse_plain(t[i]), morse_doubtful(t[i]) ? A(LAP_YELLOW) : attr);
}
static uint8_t letter_ink(const lap_cw_letter_t *l, bool settled)
{
    return l->c == '_' ? A(LAP_RED) : !settled ? A(LAP_CYAN) : l->sure >= 80 ? WHT : A(LAP_YELLOW);
}
/* The end of what a station said, over the rows there are; the newest at the bottom of them. */
static void draw_said(int slot, int x, int y, int w, int h)
{
    const said_t *q = &s.said[slot];
    const morse_msg_t *m = morse_seg_empty(&q->seg) ? &q->last : &q->seg.m;
    int n = morse_wrap(m->text, m->len, w, s.start, s.count, 48);
    const int from = n > h ? n - h : 0;
    for (int i = from; i < n; i++) put_text(x, y + i - from, m->text + s.start[i], s.count[i], morse_seg_empty(&q->seg) ? A(LAP_WHITE) : GRN);
}
/* All it said, as far back as there are rows: each message with its time, the newest last. */
static void draw_talk(int slot, int x, int y, int w, int h)
{
    const morse_seg_t *g = &s.said[slot].seg;
    const uint64_t hz = at_hz(&s.cw->st[slot]);
    int at = -1, row = y + h;               /* -1 is the one still coming in */
    int first[24], used = 0;                /* the messages that fit, newest first */
    for (int k = morse_seg_empty(g) ? 0 : -1; k < s.ring.count && row > y && used < 24; k++) {
        const morse_msg_t *m = k < 0 ? &g->m : morse_ring_at(&s.ring, k);
        if (k >= 0 && m->seq < s.from) break;
        const int64_t off = (int64_t)(m->freq_hz - hz);
        if (off > 100 || off < -100) continue;
        const int n = morse_wrap(m->text, m->len, w - 6, s.start, s.count, 48);
        row -= n;
        first[used++] = k;
    }
    if (row < y) at = y - row; else at = 0;
    row = y;
    for (int i = used - 1; i >= 0; i--) {
        const morse_msg_t *m = first[i] < 0 ? &g->m : morse_ring_at(&s.ring, first[i]);
        const int n = morse_wrap(m->text, m->len, w - 6, s.start, s.count, 48);
        for (int k = i == used - 1 ? at : 0; k < n && row < y + h; k++, row++) {
            char t[8];
            snprintf(t, sizeof(t), "%02d:%02d", m->hour, m->minute);
            if (!k) lap_put_str(x, row, t, DIM);
            put_text(x + 6, row, m->text + s.start[k], s.count[k], first[i] < 0 ? GRN : A(LAP_WHITE));
        }
    }
}

/* The level of a station as it came in, newest at the right, h rows high, and under it
   each letter where its first mark is. A half cell is `span` ms. */
static void draw_tape(int slot, int x, int y, int w, int h, int span)
{
    const lap_cw_station_t *st = &s.cw->st[slot];
    const int32_t end = s.cw->now_ms / span * span, t0 = end - 2 * w * span;
    const uint8_t on = ink(slot);
    for (int c = 0; c < w; c++) {
        float v[2];
        for (int k = 0; k < 2; k++) v[k] = lap_cw_level(s.cw, slot, t0 + (2 * c + k) * span, span);
        const bool mark = v[0] > 0.5f || v[1] > 0.5f;
        for (int r = 0; r < h; r++) {
            uint8_t b = 0;
            for (int k = 0; k < 2; k++) {
                const int d = v[k] < 0 ? 0 : (int)(v[k] * 0.85f * (float)(4 * h) + 0.5f) + 1;
                for (int j = 0; j < 4; j++) if (d > 4 * (h - 1 - r) + j) b |= BIT[k][j];
            }
            if (b) lap_put_cell(x + c, y + r, LAP_BRAILLE(b), mark ? on : A(LAP_BLUE));
        }
    }
    int free_at = x;
    const int kept = st->letters < LAP_CW_KEEP ? (int)st->letters : LAP_CW_KEEP;
    for (int k = kept - 1 + st->nnext; k >= 0; k--) {
        const bool settled = k >= st->nnext;
        const lap_cw_letter_t *l = settled ? lap_cw_at(st, (uint32_t)(k - st->nnext)) : &st->next[st->nnext - 1 - k];
        if (!l || l->at_ms < t0) continue;
        int c = x + (int)((l->at_ms - t0) / (2 * span));
        if (c < free_at) c = free_at;
        const char *name = lap_cw_name(l->c);
        if (c + (int)strlen(name) > x + w) break;
        lap_put_str(c, y + h, name, letter_ink(l, settled));
        free_at = c + (int)strlen(name);
    }
}

/* Whether the key is down now, and the dots and dashes of the letter that is being keyed. */
static bool key_down(int slot) { return lap_cw_level(s.cw, slot, s.cw->now_ms - 40, 40) > 0.5f; }
static void sign_now(int slot, char *out, int cap)
{
    const float wpm = s.cw->st[slot].wpm;
    const int step = wpm > 0 && wpm < 60 ? (int)(300.0f / wpm) : 15;      /* a quarter of a dot */
    char back[8];
    int n = 0, run = 0;
    bool on = false;
    for (int k = 1; k < 120 && n < (int)sizeof(back); k++) {
        const bool here = lap_cw_level(s.cw, slot, s.cw->now_ms - k * step, step) > 0.5f;
        if (here == on) { run++; if (!on && run >= 8) break; continue; }
        if (on && run >= 2) back[n++] = run >= 8 ? '-' : '.';
        on = here;
        run = 1;
    }
    int k = 0;
    while (n > 0 && k < cap - 1) out[k++] = back[--n];
    out[k] = 0;
}
static void meter_row(int x, int y, int w, const char *label, float frac, uint8_t hue, const char *val, uint8_t vattr)
{
    const int lw = (int)strlen(label), vw = (int)strlen(val), mw = w - lw - vw - 2;
    lap_put_str(x, y, label, DIM);
    if (mw >= 4) lap_ui_meter(x + lw + 1, y, mw, frac < 0 ? 0 : frac > 1 ? 1 : frac, hue);
    put_seg(x + w - vw, y, x + w, val, vattr);
}
/* The lamp, the letter being keyed and the speed; under it how strong, and how long until the message counts as over. */
static void draw_key(int slot, int x, int y, int w)
{
    const lap_cw_station_t *st = &s.cw->st[slot];
    const bool down = key_down(slot);
    char t[24];
    lap_put_str(x, y, down ? "(#) KEY DOWN" : "( ) key up", down ? GRN : DIM);
    sign_now(slot, t, sizeof(t));
    lap_put_str(x + 14, y, t, YEL);
    snprintf(t, sizeof(t), "%.0f WPM", (double)st->wpm);
    lap_put_str(x + w - (int)strlen(t), y, t, CYN);
    const int half = w / 2;
    snprintf(t, sizeof(t), "%2.0f dB", (double)st->snr_db);
    meter_row(x, y + 1, half - 1, "SNR", st->snr_db / 40.0f, st->snr_db > 6 ? LAP_UI_LIVE : LAP_UI_WARN, t, st->snr_db > 6 ? GRN : YEL);
    const int gap = s.pref.gap_s * 1000 + 2000, quiet = down ? 0 : s.cw->now_ms - st->last_ms;
    const bool open = !morse_seg_empty(&s.said[slot].seg);
    snprintf(t, sizeof(t), "%ds", !open ? gap / 1000 : quiet >= gap ? 0 : (gap - quiet + 999) / 1000);
    meter_row(x + half + 1, y + 1, w - half - 1, "MSG", open ? (float)quiet / (float)gap : 0, LAP_CYAN | LAP_BRIGHT, t, open ? GRN : DIM);
}
/* The newest letters large, as they settle: five rows. */
static void draw_large(int slot, int x, int y, int w)
{
    const said_t *q = &s.said[slot];
    const bool over = morse_seg_empty(&q->seg);
    const morse_msg_t *m = over ? &q->last : &q->seg.m;
    const int fit = w / LAP_LETTER_W, n = m->len < fit ? m->len : fit, first = m->len - n;
    for (int k = 0; k < n; k++) {
        const char c = m->text[first + k];
        if (c != ' ') lap_letter(x + LAP_LETTER_W * k, y, morse_plain(c), morse_doubtful(c) ? A(LAP_YELLOW) : over ? A(LAP_WHITE) : ink(slot));
    }
}

/* The band with each station's number over it. */
static void draw_strip(int x, int y, int w, int h)
{
    s.sx = x; s.sw = w; s.sy = y; s.sh = h + 2;
    const lap_cw_t *c = s.cw;
    if (!c || c->frames < 2) return;
    const float floor = c->floor[c->nfft / 64] > 0 ? c->floor[c->nfft / 64] : 1e-12f;
    float hi = 25;
    for (int i = 0; i < 2 * w && i < (int)(sizeof(s.up) / sizeof(s.up[0])); i++) {
        float top = 0;
        for (int k = i * c->nfft / (2 * w); k < (i + 1) * c->nfft / (2 * w); k++) if (c->avg[k] > top) top = c->avg[k];
        const float db = top > floor ? 10.0f * log10f(top / floor) : 0;
        s.up[i] = (uint16_t)(db * 10);
        if (db > hi) hi = db;
    }
    const int dots = 4 * h;
    for (int col = 0; col < w; col++) {
        const float best = (float)(s.up[2 * col] > s.up[2 * col + 1] ? s.up[2 * col] : s.up[2 * col + 1]) / 10;
        for (int r = 0; r < h; r++) {
            uint8_t b = 0;
            for (int k = 0; k < 2; k++) {
                const int d = 1 + (int)((float)s.up[2 * col + k] / 10 / hi * (float)(dots - 1));
                for (int j = 0; j < 4; j++) if (d > 4 * (h - 1 - r) + j) b |= BIT[k][j];
            }
            if (b) lap_put_cell(x + col, y + 1 + r, LAP_BRAILLE(b), best < 8 ? A(LAP_BLUE | LAP_BRIGHT) : trial_ramp(best));
        }
    }
    for (int i = 0; i < LAP_CW_MAX; i++) {
        const lap_cw_station_t *st = station(i);
        if (!st || st->state == LAP_CW_NEW) continue;
        const int col = x + (int)((st->hz / (float)c->rate + 0.5f) * (float)w);
        if (col < x || col >= x + w) continue;
        if (st->state == LAP_CW_READS) lap_put_cell(col, y, '1' + i, i == chosen() ? LAP_ATTR(LAP_BLACK, ink(i) & 7) : ink(i));
        else lap_put_cell(col, y, st->state == LAP_CW_CARRIER ? '|' : 'x', DIM);
    }
    /* the scale: the ends and the middle */
    char t[24];
    for (int k = 0; k < 3; k++) {
        fmt_mhz(t, sizeof(t), (uint64_t)((int64_t)s.center + (k - 1) * (int64_t)(c->rate / 2)));
        const int n = (int)strlen(t);
        lap_put_str(k == 0 ? x : k == 1 ? x + (w - n) / 2 : x + w - n, y + 1 + h, t, k == 1 ? A(LAP_CYAN) : DIM);
    }
}

static void radios_view(int x, int y, int w, int h)
{
    trial_rule(x, y, w, "RADIOS", NULL, LAP_WHITE | LAP_BRIGHT);
    int yy = y + 2;
    for (int i = 0; i < s.t.nradios && yy < y + h; i++) {
        const lap_radio_info_t *r = &s.t.radios[i];
        lap_put_str(x + 1, yy, r->name, trial_usable(r) ? GRN : TXT);
        put_seg(x + 14, yy, x + w, trial_usable(r) ? "free" : r->why[0] ? r->why : !r->present ? "not there" : r->busy ? "in use by something else" : "gives no I/Q", trial_usable(r) ? GRN : YEL);
        yy += 2;
    }
    if (!s.t.nradios) trial_wrap(x + 1, yy, w - 2, y + h - yy, "none found: an LR2021 goes into the LoRa socket, an RTL-SDR or HackRF into USB", YEL);
}
static void ago(int32_t ms, char *out, size_t n)
{
    const int sec = ms > 0 ? ms / 1000 : 0;
    if (sec < 100) snprintf(out, n, "%d s", sec);
    else snprintf(out, n, "%d:%02d", sec / 60, sec % 60);
}

/* ---- BAND ----------------------------------------------------------------- */

static void draw_lane(int i, int x, int y, int w, int h)
{
    const lap_cw_station_t *st = &s.cw->st[i];
    char t[48], a[24];
    const int end = x + w;
    snprintf(t, sizeof(t), " %d ", i + 1);
    int cx = put_seg(x, y, end, t, LAP_ATTR(LAP_BLACK, ink(i) & 7)) + 1;
    fmt_mhz(a, sizeof(a), at_hz(st));
    cx = put_seg(cx, y, end, a, i == chosen() ? WHT : TXT) + 1;
    snprintf(t, sizeof(t), "%.0f wpm", (double)st->wpm);
    cx = put_seg(cx, y, end, t, CYN) + 1;
    snprintf(t, sizeof(t), "%+.0f dB", (double)st->snr_db);
    cx = put_seg(cx, y, end, t, st->snr_db > 6 ? GRN : st->snr_db > 0 ? YEL : RED) + 1;
    const int32_t quiet = s.cw->now_ms - st->last_ms;
    if (quiet > 5000) { ago(quiet, a, sizeof(a)); snprintf(t, sizeof(t), "quiet %s", a); }
    else if (st->tone_hz > 0) snprintf(t, sizeof(t), "as %.0f Hz", (double)st->tone_hz);
    else t[0] = 0;
    const char *call = s.said[i].call;
    const int nc = (int)strlen(call), nt = (int)strlen(t);
    if (nc && end - nc > cx) { lap_put_str(end - nc, y, call, ink(i)); if (nt && end - nc - nt - 1 > cx) lap_put_str(end - nc - nt - 1, y, t, DIM); }
    else if (nt && end - nt >= cx) lap_put_str(end - nt, y, t, DIM);
    /* the tape as high as there is room, then the text */
    int text = h >= 5 ? (h - 1) / 4 : 0, high = h - 2 - text;
    if (high > 5) { text += high - 5; high = 5; }
    if (high < 1) return;
    draw_tape(i, x, y + 1, w, high, w <= 76 ? 50 : 3800 / w);       /* eight seconds are kept */
    if (text) draw_said(i, x, y + 2 + high, w, text);
}

/* What stands in the band and is not read, in one line: the word once, then the places. */
static void draw_others(int x, int y, int w)
{
    static const char *const WORD[] = { "steady", "no Morse", "trying", "at the edge" };
    struct { uint64_t hz; int word; } o[LAP_CW_MAX + 4];
    int n = 0, cx = x;
    if (!s.cw) return;
    for (int i = 0; i < LAP_CW_MAX; i++) {
        const lap_cw_station_t *st = station(i);
        /* what stands at the middle is the receiver's own */
        if (!st || (st->state != LAP_CW_CARRIER && st->state != LAP_CW_OTHER) || fabsf(st->hz) < 2 * s.cw->bin_hz) continue;
        o[n].word = st->state == LAP_CW_OTHER;
        o[n++].hz = at_hz(st);
    }
    /* its place is given up after a while, but the signal still stands there */
    lap_cw_place_t p[4];
    for (int k = 0, m = lap_cw_unread(s.cw, p, 4); k < m; k++) {
        o[n].word = p[k].why == LAP_CW_REFUSED ? 1 : p[k].why == LAP_CW_WAITS ? 2 : 3;
        o[n++].hz = (uint64_t)((int64_t)s.center + (int64_t)p[k].hz);
    }
    int left = n;
    for (int word = 0; word < 4; word++) {
        bool said = false;
        for (int k = 0; k < n; k++) {
            if (o[k].word != word) continue;
            char f[24], t[48];
            fmt_mhz(f, sizeof(f), o[k].hz);
            if (said) snprintf(t, sizeof(t), "%s", f);
            else snprintf(t, sizeof(t), "%s%s %s", cx > x ? " " : "", WORD[word], f);
            if (cx + (int)strlen(t) > x + w - (left > 1 ? 4 : 0)) {
                snprintf(t, sizeof(t), "+%d", left);
                lap_put_str(cx, y, t, DIM);
                return;
            }
            lap_put_str(cx, y, t, DIM);
            cx += (int)strlen(t) + 1;
            said = true;
            left--;
        }
    }
}

/* The station whose letters stand large: the picked one while it sends, or the one that does, until it pauses. */
static bool sends(int i) { return reads(i) && s.cw->now_ms - s.cw->st[i].last_ms < 5000; }
static int now_slot(void)
{
    if (s.pick >= 0 && sends(s.pick)) return s.now = s.pick;
    if (s.now >= 0 && sends(s.now)) return s.now;
    int best = -1;
    for (int k = 0; k < s.norder; k++) if (best < 0 || s.cw->st[s.order[k]].last_ms > s.cw->st[best].last_ms) best = s.order[k];
    if (best >= 0 && (sends(best) || s.now < 0 || !reads(s.now))) s.now = best;
    return s.now >= 0 && reads(s.now) ? s.now : -1;
}

static void page_band(trial_rect_t in)
{
    if (s.t.h <= 0) { radios_view(in.x, in.y, in.w, in.h); return; }
    if (s.full) { trial_wrap(in.x + 1, in.y + 1, in.w - 2, 4, "Not enough memory to read a band: 3.7 MB are needed. Closing other apps frees some.", RED); return; }
    const int sh = s.small ? 2 : in.h > 40 ? 7 : in.h > 24 ? 4 : 3;
    draw_strip(in.x, in.y, in.w, sh);
    const bool rest = !s.small || s.norder < 3;       /* the strip marks them as well */
    int y = in.y + sh + 2, h = in.y + in.h - y - rest;
    const int now = !s.wide && !s.small && h >= 9 + 5 * (s.norder > 3 ? s.norder : 3) ? now_slot() : -1;
    if (now >= 0) {
        char t[32], f[16];
        fmt_mhz(f, sizeof(f), at_hz(&s.cw->st[now]));
        snprintf(t, sizeof(t), "%d  %s%s%s", now + 1, f, s.said[now].call[0] ? "  " : "", s.said[now].call);
        trial_rule(in.x, y, in.w, sends(now) ? "ON THE KEY" : "LAST ON THE KEY", t, ink(now));
        draw_large(now, in.x, y + 1, in.w);
        draw_key(now, in.x, y + 6, in.w);
        y += 9; h -= 9;
    }
    if (rest) draw_others(in.x, y + h, in.w);
    s.lcols = s.wide && s.norder > 1 ? 2 : 1;
    const int cw = (in.w - 2 * (s.lcols - 1)) / s.lcols, least = s.small ? 4 : 5;
    int down = h / least;
    const int want = (s.norder + s.lcols - 1) / s.lcols;
    if (down > want) down = want;
    if (down < 1) down = 1;
    s.room = down * s.lcols;
    if (s.top > s.norder - s.room) s.top = s.norder - s.room;
    if (s.top < 0) s.top = 0;
    int lh = h / down;
    if (lh > 14) lh = 14;
    s.ly = y; s.lh = lh; s.lw = cw + 2; s.lx = in.x;
    for (int k = 0; k < s.room && s.top + k < s.norder; k++)
        draw_lane(s.order[s.top + k], in.x + k / down * (cw + 2), y + k % down * lh, cw, lh - (lh > 4 ? 1 : 0));
    /* The rest shows everything that keyed since the start, read or not. */
    const int used = s.norder ? down * lh : 0;
    if (s.film_mem && s.film.used && h - used >= 4) {
        lap_film_draw(&s.film, in.x, y + used, in.w, h - used - 1, s.quiet_db + 10, s.quiet_db + 45);
        char a[16];
        ago((int32_t)(s.film.ms > 86400000u ? 86400000u : s.film.ms), a, sizeof(a));
        const int fh = h - used - 1;
        int r = 1;
        while (r < fh && lap_film_row_ms(&s.film, fh, r) < s.film.ms) r++;
        lap_put_str(in.x, y + used + r, a, DIM);
        lap_put_str(in.x + (int)strlen(a), y + used + r, " ago", DIM);
    }
}

/* ---- STATION ---------------------------------------------------------------- */

/* The lengths of what came, in dots: marks above the line, gaps below it. */
static void draw_hand(const lap_cw_station_t *st, const lap_cw_fist_t *f, int x, int y, int w, int h, int slot)
{
    trial_rule(x, y, w, "THE HAND", NULL, LAP_WHITE | LAP_BRIGHT);
    y++; h--;
    const int bins = 2 * w > 256 ? 256 : 2 * w, half = (h - 1) / 2;
    if (half < 1 || f->dot_ms <= 0) return;
    memset(s.up, 0, sizeof(s.up));
    memset(s.down, 0, sizeof(s.down));
    const float per = (float)bins / 8.5f / f->dot_ms;
    int most_up = 1, most_down = 1;
    for (uint32_t k = 0; k < LAP_CW_KEEP; k++) {
        const lap_cw_letter_t *l = lap_cw_at(st, k), *b = lap_cw_at(st, k + 1);
        if (!l) break;
        if (l->sure < 80) continue;
        for (int i = 0; i < l->parts; i++) {
            const int p = (int)((float)l->len[i] * per);
            uint16_t *to = i & 1 ? s.down : s.up;
            if (p < bins && ++to[p] > (i & 1 ? most_down : most_up)) *(i & 1 ? &most_down : &most_up) = to[p];
        }
        if (!b || b->sure < 80) continue;
        int32_t end = b->at_ms;
        for (int i = 0; i < b->parts; i++) end += b->len[i];
        const int p = (int)((float)(l->at_ms - end) * per);
        if (p >= 0 && p < bins && ++s.down[p] > most_down) most_down = s.down[p];
    }
    for (int c = 0; c < bins / 2; c++)
        for (int r = 0; r < half; r++) {
            uint8_t u = 0, d = 0;
            for (int k = 0; k < 2; k++) {
                const int hu = (s.up[2 * c + k] * 4 * half + most_up - 1) / most_up, hd = (s.down[2 * c + k] * 4 * half + most_down - 1) / most_down;
                for (int j = 0; j < 4; j++) {
                    if (hu > 4 * (half - 1 - r) + j) u |= BIT[k][j];
                    if (hd > 4 * r + j) d |= BIT[k][3 - j];
                }
            }
            if (u) lap_put_cell(x + c, y + r, LAP_BRAILLE(u), ink(slot));
            if (d) lap_put_cell(x + c, y + half + 1 + r, LAP_BRAILLE(d), A(LAP_WHITE));
        }
    lap_hline(x, y + half, w, '-', LAP_UI_FAINT);
    for (int k = 1; k <= 7; k += k == 1 ? 2 : 4) lap_put_cell(x + (int)((float)k * f->dot_ms * per / 2), y + half, '0' + k, CYN);
    lap_put_str(x + w - 5, y + half - 1, "marks", DIM);
    lap_put_str(x + w - 4, y + half + 1, "gaps", DIM);
}

static int fact(int x, int y, int w, const char *name, const char *text, uint8_t a)
{
    lap_put_str(x, y, name, DIM);
    return trial_wrap(x + 7, y, w - 7, 2, text, a);
}
static void draw_facts(const lap_cw_station_t *st, const lap_cw_fist_t *f, int x, int y, int w, int h)
{
    char t[96], a[24];
    const int y1 = y + h;
    fmt_mhz(a, sizeof(a), at_hz(st));
    if (st->tone_hz > 0) snprintf(t, sizeof(t), "%.0f Hz on a carrier at %s MHz", (double)st->tone_hz, a);
    else snprintf(t, sizeof(t), fabsf(st->drift_hz) < 1.5f ? "%s MHz, %+.1f kHz, steady" : "%s MHz, %+.1f kHz, moved %+.0f Hz", a, (double)st->hz / 1000, (double)st->drift_hz);
    if (y < y1) y += fact(x, y, w, "TONE", t, TXT);
    snprintf(t, sizeof(t), "%.0f dBFS, %+.0f dB in 500 Hz", (double)st->level_db, (double)st->snr_db);
    if (y < y1) y += fact(x, y, w, "LEVEL", t, st->snr_db > 6 ? GRN : st->snr_db > 0 ? YEL : RED);
    if (f->dot_ms > 0) snprintf(t, sizeof(t), "%.1f wpm, a dot is %.0f ms", (double)st->wpm, (double)f->dot_ms);
    else snprintf(t, sizeof(t), "%.1f wpm", (double)st->wpm);
    if (y < y1) y += fact(x, y, w, "SPEED", t, CYN);
    int sure = 0, n = 0;
    for (uint32_t k = 0; k < LAP_CW_KEEP; k++) { const lap_cw_letter_t *l = lap_cw_at(st, k); if (!l) break; n++; sure += l->sure >= 80; }
    snprintf(t, sizeof(t), "%d of the last %d letters", sure, n);
    if (y < y1) y += fact(x, y, w, "SURE", t, sure * 10 >= n * 9 ? GRN : YEL);
    if (f->marks >= 20 && f->dash > 0) {
        snprintf(t, sizeof(t), f->word > 0 ? "dash %.1f, gaps %.1f  %.1f  %.1f dots" : "dash %.1f, gaps %.1f  %.1f dots", (double)f->dash, (double)f->gap, (double)f->between, (double)f->word);
        if (y < y1) y += fact(x, y, w, "RATIO", t, TXT);
        /* noise moves the ends of a mark as well, so a weak one says nothing about the hand */
        if (st->snr_db > 10) {
            snprintf(t, sizeof(t), "%.0f %%, %s", (double)f->swing, f->swing < 3 ? "as even as a machine" : f->swing < 7 ? "very even" : f->swing < 14 ? "sent by hand" : "a rough hand");
            if (y < y1) y += fact(x, y, w, "SWING", t, f->swing < 3 ? CYN : MAG);
        }
    }
}

static void page_station(trial_rect_t in)
{
    if (s.t.h <= 0) { radios_view(in.x, in.y, in.w, in.h); return; }
    if (!s.norder) { page_band(in); return; }
    const int i = chosen();
    const lap_cw_station_t *st = &s.cw->st[i];
    lap_cw_fist_t f;
    lap_cw_fist(st, &f);
    char t[48], a[24];
    int cx = in.x;
    for (int k = 0; k < s.norder && cx + 3 < in.x + in.w; k++) {
        const int o = s.order[k];
        snprintf(t, sizeof(t), o == i ? "[%d]" : " %d ", o + 1);
        lap_put_str(cx, in.y, t, ink(o));
        cx += 3;
    }
    const int32_t quiet = s.cw->now_ms - st->last_ms;
    if (quiet > 5000) { ago(quiet, a, sizeof(a)); snprintf(t, sizeof(t), "%s%squiet %s", s.said[i].call, s.said[i].call[0] ? "  " : "", a); }
    else snprintf(t, sizeof(t), "%s", s.said[i].call);
    if (in.x + in.w - (int)strlen(t) > cx) lap_put_str(in.x + in.w - (int)strlen(t), in.y, t, ink(i));
    int y = in.y + 1;
    const int end = in.y + in.h;
    if (!s.small) {
        draw_large(i, in.x, y + 1, in.w);
        y += 7;
    }
    draw_key(i, in.x, y, in.w);
    y += 2;
    const int high = s.small ? 3 : s.wide ? 3 : 6;
    draw_tape(i, in.x, y, in.w, high, s.wide ? 30 : 40);
    y += high + 2;
    if (s.wide) {
        const int l = in.w / 2 - 1;
        const int fh = end - y > 8 ? 6 : 4;
        draw_talk(i, in.x, y, l, end - y - fh);
        draw_facts(st, &f, in.x, end - fh, l, fh);
        draw_hand(st, &f, in.x + l + 2, y, in.w - l - 2, end - y, i);
        return;
    }
    if (s.small) { draw_talk(i, in.x, y, in.w, end - y - 7); draw_facts(st, &f, in.x, end - 6, in.w, 6); return; }
    const int facts = 7, hand = (end - y - facts) / 2, said = end - y - facts - hand - 2;
    trial_rule(in.x, y, in.w, "SAID", NULL, LAP_WHITE | LAP_BRIGHT);
    /* who else is on the band, where there is room for it under the text */
    const int strip = said >= 14 ? said >= 18 ? 9 : 8 : 0;
    draw_talk(i, in.x, y + 1, in.w, said - strip);
    if (strip) {
        trial_rule(in.x, y + 1 + said - strip, in.w, "THE BAND", NULL, LAP_WHITE | LAP_BRIGHT);
        draw_strip(in.x, y + 2 + said - strip, in.w, strip - 4);
    }
    draw_hand(st, &f, in.x, y + said + 2, in.w, hand - 1, i);
    draw_facts(st, &f, in.x, end - facts, in.w, facts);
}

/* ---- HISTORY ---------------------------------------------------------------- */

static void draw_message(int x, int y, int w, int h, const morse_msg_t *m)
{
    char t[64], f[24];
    const int end = x + w, bottom = y + h;
    snprintf(t, sizeof(t), "%02d:%02d:%02d", m->hour, m->minute, m->second);
    int cx = put_seg(x, y, end, t, WHT);
    snprintf(t, sizeof(t), "  %04d-%02d-%02d", m->year, m->month, m->day);
    cx = put_seg(cx, y, end, t, DIM);
    if (!m->synced) put_seg(cx, y, end, "  clock not set", A(LAP_UI_WARN));
    fmt_mhz(f, sizeof(f), m->freq_hz);
    snprintf(t, sizeof(t), "%s MHz  %d wpm  %+d dB  %d %% sure", f, m->wpm, m->snr_db, m->sure);
    put_seg(x, y + 1, end, t, CYN);
    if (m->call[0]) { cx = put_seg(x, y + 2, end, "from ", DIM); put_seg(cx, y + 2, end, m->call, MAG); }
    int row = y + 4;
    const int n = morse_wrap(m->text, m->len, w, s.start, s.count, 48);
    for (int i = 0; i < n && row < bottom; i++) put_text(x, row++, m->text + s.start[i], s.count[i], WHT);
    if (row + 2 >= bottom) return;
    row++;
    const int tl = morse_tape(m->text, m->len, s.tape, sizeof(s.tape)), k = morse_wrap(s.tape, tl, w, s.start, s.count, 48);
    for (int i = 0; i < k && row < bottom; i++) put_text(x, row++, s.tape + s.start[i], s.count[i], A(LAP_GREEN));
}
static void hist_row(int x, int y, int w, const morse_msg_t *m, bool sel, int high)
{
    char t[48], f[24];
    const int end = x + w;
    if (sel) for (int r = 0; r < high; r++) lap_put_cell(x, y + r, LAP_BLOCK, YEL);
    snprintf(t, sizeof(t), "%02d:%02d:%02d", m->hour, m->minute, m->second);
    int cx = put_seg(x + 2, y, end, t, sel ? WHT : TXT) + 1;
    fmt_mhz(f, sizeof(f), m->freq_hz);
    cx = put_seg(cx, y, end, f, CYN) + 1;
    snprintf(t, sizeof(t), w >= 90 ? "%2d wpm %+3d dB" : "%2dw %+3d", m->wpm, m->snr_db);
    cx = put_seg(cx, y, end, t, DIM) + 1;
    put_seg(cx, y, end, m->call, MAG);
    if (high > 1) { x += 2; w -= 2; y++; }
    else { cx += 9; if (cx >= end) return; x = cx; w = end - cx; }
    if (m->len <= w) put_text(x, y, m->text, m->len, GRN);
    else { put_text(x, y, m->text, w - 2, GRN); put_seg(x + w - 2, y, x + w, "..", DIM); }
}
static void page_hist(trial_rect_t in)
{
    const int high = s.wide ? 1 : 2, each = s.wide ? 1 : 3;     /* text of its own line where it is narrow */
    s.hrows = in.h / each; s.hy = in.y;
    if (!s.ring.count) {
        /* nothing is over yet: what is coming in now is the first line of it */
        s.hopen = false;
        if (s.norder) { trial_rule(in.x, in.y, in.w, "STILL COMING IN", NULL, LAP_WHITE | LAP_BRIGHT); draw_said(chosen(), in.x, in.y + 2, in.w, in.h - 2); }
        else page_band(in);
        return;
    }
    if (s.hsel >= s.ring.count) s.hsel = s.ring.count - 1;
    if (s.hsel < 0) s.hsel = 0;
    if (s.hopen) { draw_message(in.x, in.y, in.w, in.h, morse_ring_at(&s.ring, s.hsel)); return; }
    if (s.hrows < 1) return;
    if (s.hsel < s.htop) s.htop = s.hsel;
    if (s.hsel >= s.htop + s.hrows) s.htop = s.hsel - s.hrows + 1;
    if (s.htop > s.ring.count - s.hrows) s.htop = s.ring.count - s.hrows;
    if (s.htop < 0) s.htop = 0;
    for (int i = 0; i < s.hrows; i++) {
        const morse_msg_t *m = morse_ring_at(&s.ring, s.htop + i);
        if (!m) break;
        hist_row(in.x, in.y + i * each, in.w, m, s.htop + i == s.hsel, high);
    }
}

/* ---- the frame --------------------------------------------------------------- */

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
    char *t = s.kt[s.nkeys];
    snprintf(t, 16, "%s", value ? value : "");
    s.keys[s.nkeys++] = (lap_btn_t){ label, value ? t : NULL, k, on, dim, false };
}
static void layout(void)
{
    const int W = lap_cols(), H = lap_rows();
    s.cols = W;                 /* a tap comes outside of draw, where the size is not known */
    s.wide = W >= 90;
    s.small = W < 60 && H < 34;
    s.nkeys = 0;
    char t[16];
    const char *log = !s.pref.log_on ? "OFF" : s.log_err ? "STOPPED" : !s.sd_fitted ? "NO CARD" : "ON";
    if (s.pref.tone_on) snprintf(t, sizeof(t), "%u Hz", (unsigned)s.pref.pitch); else snprintf(t, sizeof(t), "OFF");
    if (s.page == PAGE_BAND || (s.page == PAGE_STATION && !s.norder)) {
        if (!real_keys()) { put_key("<<", "BAND", ',', false, s.t.h <= 0); put_key(">>", "BAND", '.', false, s.t.h <= 0); }
        put_key("RADIO", s.t.radio >= 0 ? s.t.radios[s.t.radio].name : s.t.src >= 0 && s.t.src < s.t.nradios ? s.t.radios[s.t.src].name : "ANY", 'r', false, false);
        if (!s.small) put_key("LOG", log, 'l', s.pref.log_on && !s.log_err, false);
    } else if (s.page == PAGE_STATION) {
        if (!real_keys()) { put_key("<<", NULL, 'p', false, s.norder < 2); put_key(">>", NULL, 'n', false, s.norder < 2); }
        put_key("TONE", t, 's', s.pref.tone_on, false);
        if (!s.small) put_key("LOG", log, 'l', s.pref.log_on && !s.log_err, false);
    } else {
        put_key(s.hopen ? "CLOSE" : "OPEN", NULL, '\r', s.hopen, !s.ring.count);
        put_key("EXPORT", "CSV", 'e', false, !s.ring.count || s.exp_buf);
        if (!s.small) put_key("LOG", log, 'l', s.pref.log_on && !s.log_err, false);
    }
    put_key("OPTIONS", NULL, 'o', false, false);
    s.kh = s.small ? 4 : lap_ui_keys_rows(s.nkeys);
    s.ky = H - s.kh;
    s.tab_y = 2;
    s.tab_h = lap_ui_keys_rows(PAGES) ? 4 : 3;
}
static void head(void)
{
    const int W = s.cols;
    char t[96], a[24];
    lap_put_str(1, 0, "MORSE", GRN);
    fmt_mhz(a, sizeof(a), s.center);
    snprintf(t, sizeof(t), "%s MHz", a);
    lap_put_str(8, 0, t, WHT);
    const int at = 9 + (int)strlen(t);
    snprintf(t, sizeof(t), s.small ? "%luk" : "%lu kHz wide", (unsigned long)(rate() / 1000u));
    lap_put_str(at, 0, t, DIM);
    if (s.t.radio >= 0) { const char *n = s.t.radios[s.t.radio].name; lap_ui_chip(W - (int)strlen(n) - 4, 0, n, true, LAP_GREEN); }
    if (s.t.settling) { lap_put_str(1, 1, "opening the radio", A(LAP_CYAN)); return; }
    if (s.t.h <= 0) { snprintf(t, sizeof(t), "! %s", s.t.why[0] ? s.t.why : "no radio yet"); lap_put_str(1, 1, t, YEL); return; }
    if (!s.t.run_ms || !s.cw) { lap_put_str(1, 1, "starting", DIM); return; }
    int now = 0;
    for (int k = 0; k < s.norder; k++) now += s.cw->now_ms - s.cw->st[s.order[k]].last_ms < 5000;
    ago(s.cw->now_ms, a, sizeof(a));
    if (!s.norder) snprintf(t, sizeof(t), "listening %s, no Morse in this band yet", a);
    else snprintf(t, sizeof(t), "listening %s, %d station%s, %d sending now", a, s.norder, s.norder == 1 ? "" : "s", now);
    if (lap_rx_lost(a, sizeof(a), &s.t.st)[0]) {
        const int at1 = W - (int)strlen(a) - 4;
        char *c;                        /* whole pieces, never half a word under the box */
        while ((int)strlen(t) >= at1 - 1 && (c = strrchr(t, ','))) *c = 0;
        lap_ui_chip(at1, 1, a, true, LAP_RED | LAP_BRIGHT);
        lap_put_str(1, 1, t, s.norder ? GRN : DIM);
        return;
    }
    lap_put_str(1, 1, t, s.norder ? GRN : DIM);
    if (s.cw->most) {
        snprintf(t, sizeof(t), "the board keeps up with %d", s.cw->most);
        if (!s.small && W - (int)strlen(t) - 1 > 48) lap_put_str(W - (int)strlen(t) - 1, 1, t, YEL);
    }
}
static void tabs(void)
{
    static const char *const NAME[PAGES] = { "BAND", "STATION", "HISTORY" };
    char label[PAGES][16];
    lap_btn_t tab[PAGES] = {0};
    for (int i = 0; i < PAGES; i++) {
        char *t = label[i];
        if (i == PAGE_BAND && s.norder) snprintf(t, sizeof(label[i]), "%s %d", NAME[i], s.norder);
        else if (i == PAGE_STATION && s.norder) snprintf(t, sizeof(label[i]), "%s %d", NAME[i], chosen() + 1);
        else if (i == PAGE_HIST && s.ring.count) snprintf(t, sizeof(label[i]), "%s %d%s", NAME[i], s.ring.count, s.hist_new ? "*" : "");
        else snprintf(t, sizeof(label[i]), "%s", NAME[i]);
        tab[i].label = t;
    }
    lap_ui_tabs(s.tab_y, s.tab_h, tab, PAGES, s.page, LAP_GREEN);
}
/* LOG in one line, only when there is something to say. */
static void foot(int x, int y, int w)
{
    char t[96];
    if (s.note_at && lap_millis() - s.note_at < 6000) { put_seg(x, y, x + w, s.note, s.note_attr); return; }
    if (!s.pref.log_on) return;
    if (s.log_err) { snprintf(t, sizeof(t), "LOG stopped, the card would not write (%d). LOG tries again", s.log_err); put_seg(x, y, x + w, t, RED); return; }
    if (!s.sd_fitted) { put_seg(x, y, x + w, "LOG is on, but there is no card in the slot", A(LAP_UI_WARN)); return; }
    if (!s.log_path[0]) return;
    int cx = put_seg(x, y, x + w, base(s.log_path), DIM);
    snprintf(t, sizeof(t), "  %lu saved", (unsigned long)s.log_written);
    cx = put_seg(cx, y, x + w, t, GRN);
    if (s.log_dropped) { snprintf(t, sizeof(t), "  %lu not saved", (unsigned long)s.log_dropped); put_seg(cx, y, x + w, t, YEL); }
}

static bool key(lap_key_t k, char ch);
static void draw(void)
{
    lap_clear(DIM);
    if (!s.iq) {
        s.iq = malloc(READ_PAIRS * 4);
        s.spec = calloc(FILM_BINS, sizeof(float));
        s.store = calloc(MORSE_RING_MAX, sizeof(morse_msg_t));
        s.film_mem = malloc(lap_film_bytes(FILM_BINS, FILM_SLOTS));
        if (!s.iq || !s.spec || !s.store) { lap_put_str(1, 1, "out of memory", RED); return; }
        morse_ring_init(&s.ring, s.store, MORSE_RING_MAX);
    }
    trial_refresh(&s.t);
    keep_radio();
    if (!s.asked || !(lap_frame() % 50)) {
        s.asked = true;
        static lap_caps_t c;
        memset(&c, 0, sizeof(c));
        if (!lap_caps(&c, sizeof(c))) s.sd_fitted = (c.hardware & LAP_HW_SD) != 0;
    }
    if (s.pref.log_on && !s.log_err && s.sd_fitted && !s.log_path[0]) log_new_file();
    pump();
    sort();
    card_step();
    save_step();
    layout();
    if (s.small || (s.page == PAGE_BAND && s.room < s.norder) || (s.page == PAGE_HIST && s.hrows < s.ring.count)) {
        const int way = lap_swipe();
        if (way == LAP_SWIPE_LEFT) key(LAP_KEY_RIGHT, 0);
        else if (way == LAP_SWIPE_RIGHT) key(LAP_KEY_LEFT, 0);
        else if (way == LAP_SWIPE_UP || way == LAP_SWIPE_DOWN) {
            const int d = way == LAP_SWIPE_UP ? 1 : -1;
            if (s.page == PAGE_BAND) { s.top += d * s.room; if (s.norder) s.pick = s.order[s.top < 0 ? 0 : s.top >= s.norder ? s.norder - 1 : s.top]; }
            else if (s.page == PAGE_HIST && !s.hopen) { s.htop += d * s.hrows; s.hsel = s.htop < 0 ? 0 : s.htop; }
            else key(d > 0 ? LAP_KEY_DOWN : LAP_KEY_UP, 0);
        }
    }
    head();
    tabs();
    s.lh = s.sh = 0;
    const trial_rect_t in = { 1, s.tab_y + s.tab_h, s.cols - 2, s.ky - 1 - s.tab_y - s.tab_h };
    if (s.page == PAGE_BAND) page_band(in);
    else if (s.page == PAGE_STATION) page_station(in);
    else page_hist(in);
    foot(1, s.ky - 1, s.cols - 2);
    lap_ui_keys(0, s.ky, s.cols, s.kh, s.keys, s.nkeys, -1);
}

static void show_page(int page)
{
    s.page = (page + PAGES) % PAGES;
    s.hopen = false;
    if (s.page == PAGE_HIST) { s.hsel = s.htop = 0; s.hist_new = false; }
}
static void move(int d)
{
    if (s.page == PAGE_HIST) {
        s.hsel += d;
        if (s.hsel >= s.ring.count) s.hsel = s.ring.count - 1;
        if (s.hsel < 0) s.hsel = 0;
        return;
    }
    if (!s.norder) return;
    const int at = (picked() + (d > 0 ? 1 : s.norder - 1)) % s.norder;
    s.pick = s.order[at];
    if (at < s.top) s.top = at;
    if (s.room && at >= s.top + s.room) s.top = at - s.room + 1;
}
static bool key(lap_key_t k, char ch)
{
    const bool c = k == LAP_KEY_CHAR;
    if (c && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 'a' - 'A');
    if (k == LAP_KEY_BACK) {
        if (s.hopen) { s.hopen = false; return true; }
        return false;
    }
    if (k == LAP_KEY_TAB || k == LAP_KEY_RIGHT || (c && ch == 'v')) { show_page(s.page + 1); return true; }
    if (k == LAP_KEY_LEFT) { show_page(s.page - 1); return true; }
    if (k == LAP_KEY_UP || k == LAP_KEY_WHEEL_UP || (c && ch == 'p')) { move(-1); return true; }
    if (k == LAP_KEY_DOWN || k == LAP_KEY_WHEEL_DOWN || (c && ch == 'n')) { move(1); return true; }
    if (s.page == PAGE_HIST) {
        if (k == LAP_KEY_PGUP) { move(-s.hrows); return true; }
        if (k == LAP_KEY_PGDN) { move(s.hrows); return true; }
        if (k == LAP_KEY_HOME) { s.hsel = 0; return true; }
        if (k == LAP_KEY_END) { move(s.ring.count); return true; }
        if (k == LAP_KEY_ENTER || (c && ch == '\r')) { if (s.ring.count) s.hopen = !s.hopen; return true; }
    } else if (k == LAP_KEY_ENTER) { show_page(PAGE_STATION); return true; }
    if (!c) return false;
    switch (ch) {
    case ',': step(-1); return true;
    case '.': step(1); return true;
    case 'r': trial_pick_radio(&s.t); return true;
    case 's': opt_set(O_SIDE, !s.pref.tone_on); return true;
    case 'h': show_page(s.page == PAGE_HIST ? PAGE_BAND : PAGE_HIST); return true;
    case 'l': log_key(); return true;
    case 'e': export_all(); return true;
    case 'c': clear_screen(); return true;
    case 'o': open_options(); return true;
    default: return false;
    }
}
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return key(LAP_KEY_CHAR, s.keys[k].key);
    if (row >= s.ky) return true;
    if (row >= s.tab_y && row < s.tab_y + s.tab_h) {
        const int i = lap_ui_tab_hit(col, s.cols, PAGES);
        if (i >= 0) show_page(i);
        return true;
    }
    if (s.page == PAGE_HIST) {
        if (s.hopen) { s.hopen = false; return true; }
        const int i = s.htop + (row - s.hy) / (s.wide ? 1 : 3);
        if (row < s.hy || i >= s.ring.count) return false;
        if (i == s.hsel) s.hopen = true;        /* a second tap opens it */
        else s.hsel = i;
        return true;
    }
    if (s.page == PAGE_STATION && s.norder && row == s.tab_y + s.tab_h) {
        const int i = (col - 1) / 3;
        if (i >= 0 && i < s.norder) s.pick = s.order[i];
        return true;
    }
    if (s.page == PAGE_HIST || !s.norder) return false;
    int hit = -1;
    if (s.sh && row >= s.sy && row < s.sy + s.sh) {
        /* the strip: the station next to the finger */
        float least = 1e9f;
        for (int q = 0; q < s.norder; q++) {
            const float at = (float)s.sx + (s.cw->st[s.order[q]].hz / (float)s.cw->rate + 0.5f) * (float)s.sw, d = fabsf(at - (float)col);
            if (d < least) { least = d; hit = q; }
        }
        if (least > 4) return true;
    } else if (s.lh && row >= s.ly) {
        const int down = s.room / s.lcols, r = (row - s.ly) / s.lh, c = (col - s.lx) / s.lw;
        if (r < down && c < s.lcols) hit = s.top + c * down + r;
    }
    if (hit < 0 || hit >= s.norder) return false;
    s.pick = s.order[hit];
    show_page(PAGE_STATION);
    return true;
}

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    trial_init(&s.t, "morse", "MORSE", "Every Morse signal in the band at once", "a Morse signal in reach of the radio", "TRYING");
    s.pick = s.now = s.job = s.save_job = -1;
    load_prefs();
    s.center = s.pref.center;
    trial_refresh(&s.t);
    for (int i = 0; s.pref.radio[0] && i < s.t.nradios; i++) if (!strcmp(s.t.radios[i].name, s.pref.radio)) s.t.src = i;
    s.src = s.t.src;
    s.retry_ms = lap_millis() - 5000;
}
static void leave(void)
{
    close_rx();
    if (s.loglen && !s.log_err && s.sd_fitted && s.dirs) lap_sd_write(s.log_path, LAP_SD_APPEND, s.logbuf, (uint32_t)s.loglen);
    if (s.dirty) save_now();
    lap_cw_close(s.cw);
    free(s.iq); free(s.spec); free(s.store); free(s.film_mem); free(s.exp_buf);
    memset(&s, 0, sizeof(s));
}

LAP_APP(.id = "morse", .name = "MORSE", .sub = "every Morse signal in the band", .version = "2.1.4",
        .author = "LakeShark", .icon = LAP_ICON_RECORD, .color = LAP_GREEN, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "   _o_    ", "  [___]   ", "          ", " .- -. .-.", " -- --- . ", "  MORSE   " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
