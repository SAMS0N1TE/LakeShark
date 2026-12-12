/* MORSE: a Morse (CW / on-off keyed carrier) decoder written as an app.
 *
 * The SDK 2.0 example of a decoder of your own. It opens a receive session,
 * reads every I/Q block with lap_rx_read, and does the whole decode itself:
 *   1. mixes the chosen tone to 0 Hz with a rotating phasor,
 *   2. integrates 1 ms at a time (a boxcar filter about 1 kHz wide) into an
 *      envelope,
 *   3. keys on/off against a threshold between a slow noise floor and a peak
 *      tracker, with hysteresis,
 *   4. times the marks and gaps against an adaptive dot length, and
 *   5. looks the dots and dashes up in the ITU table.
 * It also shows the other half of the audio API: TONE plays the decoded
 * keying as a sidetone through lap_audio_write.
 *
 * Reference: ITU-R M.1677-1 (International Morse code) for the alphabet and
 * the 1:3:7 element, letter and word spacing. The envelope and timing are
 * written for this example.
 *
 * Taps: the strip under the header is the spectrum; tap a peak to listen to
 * it. Keys along the bottom: RADIO r, << , and >> . to step, HISTORY h,
 * OPTIONS o; TONE s, LOG l, CLEAR c, EXPORT e and FIND TONE f work from the
 * keyboard. */
#define LAP_TARGET_API_23
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "morse_core.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define HIST 512                     /* timeline columns, 20 ms each */
#define READ_PAIRS 2048
#define CARD_DIR "/sdcard/lakeshark"
#define LOG_DIR "/sdcard/lakeshark/morse"
#define LOG_CAP 4096
#define SAVE_SLOT "morse"
#define SAVE_SCHEMA 1u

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

typedef struct {
    uint64_t center;
    int32_t offset;
    int32_t gain;
    uint16_t pitch;
    uint8_t thr, snr, fixed, wpm, gap_s, tone_on, volume, log_on, offset_chosen, spare;
    char radio[16];
} morse_pref_t;

enum { PAGE_LIVE, PAGE_HIST };
enum { JOB_NONE, JOB_DIR1, JOB_DIR2, JOB_LOG, JOB_EXPORT };

static struct {
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    int nradios, radio, h;
    lap_rx_config_t cfg;
    lap_rx_status_t st;
    char why[48];
    uint64_t center;
    int32_t offset;                  /* the tone, Hz from the centre */
    bool offset_chosen, restore_offset;
    int16_t *iq;                     /* READ_PAIRS pairs */
    float *spec, *hold;              /* spectrum strip */
    int bins;
    uint32_t spec_seq, lines;
    /* mixer and integrator */
    float pr, pi, wr, wi;            /* phasor and its step */
    float ar, ai;
    uint32_t acc_n, per_ms, renorm;
    /* envelope and keying */
    float env;
    morse_dec_t dec;
    /* what it decoded */
    morse_seg_t seg;
    morse_ring_t ring;
    morse_msg_t *store, msg;
    uint32_t heard_from;
    /* the timeline: per 20 ms, the peak envelope (0..7) and whether keyed */
    uint8_t lvl[HIST];
    bool on[HIST];
    int head, sub;
    float sub_peak;
    bool sub_on;
    /* the sidetone */
    int16_t pcm[1024];
    int npcm;
    float tone_ph;
    /* layout */
    int strip_y, strip_h, heard_y;
    int page, hsel, htop, hrows;
    bool hopen, hist_new;
    lap_btn_t keys[LAP_KEYS_MAX];
    int nkeys, kh, ky;
    char radio_val[16], hist_val[12], tone_val[12], log_val[12];
    char tape[1600];
    morse_pref_t pref;
    bool dirty;
    uint32_t dirty_at;
    int save_job;
    bool sd_fitted, dirs;
    int dir_stage, job, job_kind, job_msgs, job_file;
    char log_path[96];
    char logbuf[LOG_CAP], line[MORSE_MSG_MAX * 2 + 96];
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

static void changed(void)
{
    s.dirty = true;
    s.dirty_at = lap_millis();
}

static const char *base(const char *p)
{
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}

static void fmt_mhz(char *out, size_t cap, uint64_t hz)
{
    snprintf(out, cap, "%lu.%03lu.%03lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz / 1000u % 1000u),
             (unsigned long)(hz % 1000u));
}

static void apply_keying(void)
{
    morse_dec_tune(&s.dec, s.pref.thr, s.pref.snr, s.pref.fixed ? s.pref.wpm : 0);
}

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
    if (!on) { note(LAP_UI_DIM, "LOG off: HISTORY still keeps the last %d messages", MORSE_RING_MAX); return; }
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

static uint8_t clamp8(int v, int lo, int hi) { return (uint8_t)(v < lo ? lo : v > hi ? hi : v); }

static void load_prefs(void)
{
    s.pref = (morse_pref_t){ .center = 433900000u, .gain = LAP_GAIN_AUTO, .pitch = 700, .thr = 55, .snr = 10,
                             .wpm = 20, .gap_s = 4, .volume = 6 };   /* the SIM radio keys its test carrier at +20 kHz */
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
    s.pref.offset = s.offset;
    s.pref.offset_chosen = s.offset_chosen;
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

static void finish_message(void)
{
    if (morse_seg_take(&s.seg, &s.msg) <= 0) return;
    morse_ring_push(&s.ring, &s.msg);
    log_queue(&s.msg);
    if (s.page == PAGE_HIST && (s.hsel > 0 || s.hopen)) s.hsel++;
    if (s.hsel >= s.ring.count) s.hsel = s.ring.count ? s.ring.count - 1 : 0;
    if (s.page != PAGE_HIST) s.hist_new = true;
}

static void heard(char c)
{
    if (c != ' ' && morse_seg_full(&s.seg)) finish_message();
    if (c != ' ' && morse_seg_empty(&s.seg)) {
        lap_time_t t;
        lap_time(&t);
        morse_msg_t *m = &s.seg.m;
        m->year = (int16_t)t.year;
        m->month = (uint8_t)t.month;
        m->day = (uint8_t)t.day;
        m->hour = (uint8_t)t.hour;
        m->minute = (uint8_t)t.minute;
        m->second = (uint8_t)t.second;
        m->synced = t.synced;
        m->freq_hz = s.center + (int64_t)s.offset;
        m->tone_hz = s.offset;
    }
    morse_seg_add(&s.seg, c, lap_millis(), morse_dec_wpm(&s.dec), (int)morse_dec_snr_db(&s.dec));
}

static void clear_screen(void)
{
    finish_message();
    s.heard_from = s.ring.total;
    s.dec.nsym = 0;
    s.dec.sym[0] = 0;
}

static void clear_history(void)
{
    const int n = s.ring.count;
    morse_ring_clear(&s.ring);
    s.heard_from = s.ring.total;
    s.hsel = s.htop = 0;
    s.hopen = s.hist_new = false;
    note(LAP_UI_DIM, "HISTORY cleared (%d messages); files on the card stay", n);
}

/* ---- one millisecond of envelope ----------------------------------------- */

static void sidetone(bool on)
{
    if (!s.pref.tone_on) return;
    const float step = 6.2831853f * (float)s.pref.pitch / 16000.0f, amp = 800.0f * (float)s.pref.volume;
    for (int i = 0; i < 16 && s.npcm < (int)(sizeof(s.pcm) / sizeof(s.pcm[0])); i++) {
        s.tone_ph += step;
        if (s.tone_ph > 6.2831853f) s.tone_ph -= 6.2831853f;
        s.pcm[s.npcm++] = on ? (int16_t)(amp * sinf(s.tone_ph)) : 0;
    }
}

static void envelope_ms(float e)
{
    s.env = e;
    const char c = morse_dec_ms(&s.dec, e);
    if (c) heard(c);
    sidetone(s.dec.key);
    /* the timeline, 20 ms a column */
    if (e > s.sub_peak) s.sub_peak = e;
    s.sub_on |= s.dec.key;
    if (++s.sub >= 20) {
        const float span = s.dec.peak_e - s.dec.floor_e;
        float t = span > 0 ? (s.sub_peak - s.dec.floor_e) / span : 0;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        s.head = (s.head + 1) % HIST;
        s.lvl[s.head] = (uint8_t)(t * 255.0f + 0.5f);
        s.on[s.head] = s.sub_on;
        s.sub = 0; s.sub_peak = 0; s.sub_on = false;
    }
}

/* Mix the tone down and integrate 1 ms at a time. */
static void process(const int16_t *iq, int n)
{
    for (int i = 0; i < n; i++) {
        const float x = iq[2 * i], y = iq[2 * i + 1];
        s.ar += x * s.pr - y * s.pi;
        s.ai += x * s.pi + y * s.pr;
        const float r = s.pr * s.wr - s.pi * s.wi;
        s.pi = s.pr * s.wi + s.pi * s.wr;
        s.pr = r;
        if (++s.renorm >= 1024) {    /* keep the phasor on the unit circle */
            const float m = 1.0f / sqrtf(s.pr * s.pr + s.pi * s.pi);
            s.pr *= m; s.pi *= m; s.renorm = 0;
        }
        if (++s.acc_n >= s.per_ms) {
            envelope_ms(sqrtf(s.ar * s.ar + s.ai * s.ai) / (float)s.acc_n);
            s.ar = s.ai = 0;
            s.acc_n = 0;
        }
    }
}

static uint32_t rate(void)
{
    return s.st.rate_hz ? s.st.rate_hz : s.cfg.rate_hz;
}

static void set_offset(int32_t hz)
{
    const uint32_t rt = rate();
    s.offset = hz;
    const float w = -6.2831853f * (float)hz / (float)(rt ? rt : 48000);
    s.wr = cosf(w); s.wi = sinf(w);
    s.pr = 1; s.pi = 0;
    s.per_ms = rt / 1000 ? rt / 1000 : 1;
    s.ar = s.ai = 0; s.acc_n = 0;
    morse_dec_rest(&s.dec);
}

/* ---- the radio ------------------------------------------------------- */

static void close_rx(void)
{
    if (s.h > 0) lap_rx_close(s.h);
    s.h = 0;
}

static void reset_hold(void)
{
    s.offset_chosen = false;
    s.lines = 0;
    for (int i = 0; s.hold && i < 512; i++) s.hold[i] = -200;
}

static void open_rx(void)
{
    close_rx();
    if (s.radio < 0 || s.radio >= s.nradios) return;
    const lap_radio_info_t *r = &s.radios[s.radio];
    if (!r->present || r->busy || !(r->features & LAP_RXF_IQ)) {
        snprintf(s.why, sizeof(s.why), "%s: %s", r->name, r->why[0] ? r->why : "no I/Q");
        return;
    }
    if (s.center < r->min_hz || s.center > r->max_hz) s.center = (r->min_hz + r->max_hz) / 2;
    const int g = s.pref.gain;
    const bool fixed_gain = (r->features & LAP_RXF_GAIN) && g != LAP_GAIN_AUTO && g >= r->gain_min && g <= r->gain_max;
    /* The lowest rate the radio has: the least work for the decoder. */
    s.cfg = (lap_rx_config_t){ s.center, r->min_rate, fixed_gain ? g : LAP_GAIN_AUTO, 0 };
    memset(&s.st, 0, sizeof(s.st));
    s.h = lap_rx_open(s.radio, &s.cfg);
    if (s.h < 0) snprintf(s.why, sizeof(s.why), "%s would not open (%d)", r->name, s.h);
    else {
        s.why[0] = 0;
        if (strcmp(s.pref.radio, r->name)) { snprintf(s.pref.radio, sizeof(s.pref.radio), "%s", r->name); changed(); }
    }
    reset_hold();
    set_offset(0);
    if (s.restore_offset) {
        s.restore_offset = false;
        const int64_t half = (int64_t)rate() / 2;
        if (s.pref.offset > -half && s.pref.offset < half) { set_offset(s.pref.offset); s.offset_chosen = true; }
    }
}

static bool usable(const lap_radio_info_t *r) { return r->present && !r->busy && (r->features & LAP_RXF_IQ); }

static void next_radio(void)
{
    s.nradios = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if (s.nradios <= 0) return;
    for (int k = 1; k <= s.nradios; k++) {
        const int i = (s.radio + k) % s.nradios;
        if (usable(&s.radios[i]) || k == s.nradios) { s.radio = i; break; }
    }
    open_rx();
}

static void first_radio(void)
{
    for (int i = 0; s.pref.radio[0] && i < s.nradios; i++)
        if (!strcmp(s.radios[i].name, s.pref.radio) && usable(&s.radios[i])) { s.radio = i; open_rx(); return; }
    next_radio();
}

static void radio_picked(int index)
{
    if (index < 0 || index >= s.nradios) return;
    s.radio = index;
    open_rx();
}

static void choose_radio(void)
{
    s.nradios = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if (s.nradios <= 0) { note(A(LAP_UI_WARN), "no radios on this board"); return; }
    if (!lap_picker_open("RADIO", radio_picked)) { next_radio(); return; }
    for (int i = 0; i < s.nradios; i++) {
        const lap_radio_info_t *r = &s.radios[i];
        static char detail[40];
        if (usable(r))
            snprintf(detail, sizeof(detail), "%lu-%lu MHz", (unsigned long)(r->min_hz / 1000000u),
                     (unsigned long)(r->max_hz / 1000000u));
        else
            snprintf(detail, sizeof(detail), "%s", r->why[0] ? r->why : "no I/Q");
        lap_picker_add(r->name, detail);
    }
    if (s.radio >= 0) lap_picker_select(s.radio);
}

static void step(int dir)
{
    if (s.h <= 0) return;
    const lap_radio_info_t *r = &s.radios[s.radio];
    int64_t hz = (int64_t)s.center + dir * (int64_t)rate() / 2;
    if (hz < (int64_t)r->min_hz || hz > (int64_t)r->max_hz) return;
    if (lap_rx_tune(s.h, (uint64_t)hz) == 0) {
        s.center = (uint64_t)hz;
        reset_hold();
        changed();
    }
}

static void tune_to(uint64_t hz)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    if (r && (hz < r->min_hz || hz > r->max_hz)) {
        note(A(LAP_UI_WARN), "%s tunes %lu to %lu MHz", r->name, (unsigned long)(r->min_hz / 1000000u),
             (unsigned long)(r->max_hz / 1000000u));
        return;
    }
    if (s.h > 0 && lap_rx_tune(s.h, hz) != 0) return;
    s.center = hz;
    reset_hold();
    changed();
}

static void set_gain(int g)
{
    s.pref.gain = g;
    if (s.h > 0) lap_rx_gain(s.h, g);
    changed();
}

/* Read everything waiting (within a frame's budget) and decode it. */
static void pump(void)
{
    lap_iq_meta_t meta;
    for (int budget = 0; budget < 40; budget++) {
        const int n = lap_rx_read(s.h, s.iq, READ_PAIRS, &meta);
        if (n <= 0) break;
        if (meta.flags & (LAP_IQ_GAP | LAP_IQ_RETUNED)) { s.ar = s.ai = 0; s.acc_n = 0; }
        if (meta.rate_hz && meta.rate_hz / 1000 != s.per_ms) set_offset(s.offset);
        process(s.iq, n);
    }
    if (s.npcm) {
        const int took = lap_audio_write(s.pcm, s.npcm);
        if (took > 0 && took < s.npcm) memmove(s.pcm, s.pcm + took, (size_t)(s.npcm - took) * 2);
        s.npcm = took > 0 ? s.npcm - took : 0;
    }
}

/* The strongest steady signal off the centre, from the held spectrum. */
static void auto_offset(void)
{
    const uint32_t rt = rate();
    int best = -1;
    for (int i = 0; i < s.bins; i++) {
        if (i > s.bins / 2 - s.bins / 40 && i < s.bins / 2 + s.bins / 40) continue;   /* not the centre spur */
        if (best < 0 || s.hold[i] > s.hold[best]) best = i;
    }
    if (best >= 0) set_offset((int32_t)(((int64_t)(2 * best + 1) * rt) / (2 * s.bins) - rt / 2));
}

enum { O_RADIO, O_FREQ, O_AUTOGAIN, O_GAIN, O_TONE, O_FIND, O_THR, O_SNR, O_SPEED, O_WPM, O_GAP,
       O_SIDE, O_PITCH, O_VOL, O_LOG, O_NEWFILE, O_EXPORT, O_CLEARHIST, O_CLEAR };

static double opt_get(int id)
{
    switch (id) {
    case O_RADIO: return s.radio < 0 ? 0 : s.radio;
    case O_FREQ: return (double)(s.center / 1000u) / 1000.0;
    case O_AUTOGAIN: return s.pref.gain == LAP_GAIN_AUTO;
    case O_GAIN: return s.pref.gain == LAP_GAIN_AUTO ? 0 : s.pref.gain / 10.0;
    case O_TONE: return s.offset;
    case O_THR: return s.pref.thr;
    case O_SNR: return s.pref.snr;
    case O_SPEED: return s.pref.fixed;
    case O_WPM: return s.pref.wpm;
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
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    switch (id) {
    case O_RADIO: radio_picked(iv); return;
    case O_FREQ: tune_to((uint64_t)(v * 1000000.0 + 0.5)); return;
    case O_AUTOGAIN: set_gain(iv ? LAP_GAIN_AUTO : r ? (r->gain_min + r->gain_max) / 2 : 0); return;
    case O_GAIN: set_gain((int)(v * 10.0 + (v < 0 ? -0.5 : 0.5))); return;
    case O_TONE: set_offset(iv); s.offset_chosen = true; break;
    case O_FIND: auto_offset(); s.offset_chosen = true; break;
    case O_THR: s.pref.thr = clamp8(iv, 30, 80); apply_keying(); break;
    case O_SNR: s.pref.snr = clamp8(iv, 3, 20); apply_keying(); break;
    case O_SPEED: s.pref.fixed = iv != 0; apply_keying(); break;
    case O_WPM: s.pref.wpm = clamp8(iv, 5, 50); apply_keying(); break;
    case O_GAP: s.pref.gap_s = clamp8(iv, 1, 30); break;
    case O_SIDE: s.pref.tone_on = iv != 0; s.npcm = 0; break;
    case O_PITCH: s.pref.pitch = (uint16_t)(iv < 400 ? 400 : iv > 1000 ? 1000 : iv); break;
    case O_VOL: s.pref.volume = clamp8(iv, 1, 10); break;
    case O_LOG: log_set(iv != 0); return;
    case O_NEWFILE:
        if (s.pref.log_on && !s.log_err) { log_new_file(); note(A(LAP_UI_LIVE), "LOG: new file %s", base(s.log_path)); }
        else { s.log_path[0] = 0; note(LAP_UI_DIM, "LOG is off: l starts it in a new file"); }
        return;
    case O_EXPORT: export_all(); return;
    case O_CLEARHIST: clear_history(); return;
    case O_CLEAR: clear_screen(); return;
    default: return;
    }
    changed();
}

static const char *const SPEEDS[] = { "AUTO", "FIXED" };
static const lap_opt_t KEYING_ROWS[] = {
    { .label = "THRESHOLD", .kind = LAP_OPT_LEVEL, .id = O_THR, .lo = 30, .hi = 80, .step = 5, .unit = "%" },
    { .label = "MIN SNR", .kind = LAP_OPT_LEVEL, .id = O_SNR, .lo = 3, .hi = 20, .step = 1, .unit = "dB" },
    { .label = "SPEED", .kind = LAP_OPT_CYCLE, .id = O_SPEED, .names = SPEEDS, .n = 2 },
    { .label = "FIXED WPM", .kind = LAP_OPT_LEVEL, .id = O_WPM, .lo = 5, .hi = 50, .step = 1, .unit = "WPM" },
    { .label = "MESSAGE GAP", .kind = LAP_OPT_LEVEL, .id = O_GAP, .lo = 1, .hi = 30, .step = 1, .unit = "s" },
};
static const lap_opt_list_t KEYING = { "KEYING", KEYING_ROWS, 5, NULL, NULL };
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
    { .label = "CLEAR HISTORY", .kind = LAP_OPT_ACTION, .id = O_CLEARHIST },
};
static const lap_opt_list_t LOG_LIST = { "LOG", LOG_ROWS, 4, NULL, NULL };
static const char *radio_names[LAP_RADIOS_MAX];
static lap_opt_t radio_rows[4], root_rows[7];
static lap_opt_list_t radio_list, root;

static void open_options(void)
{
    const int n = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if (n >= 0) s.nradios = n;
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    int k = 0;
    for (int i = 0; i < s.nradios; i++) radio_names[i] = s.radios[i].name;
    if (s.nradios > 0)
        radio_rows[k++] = (lap_opt_t){ .label = "RADIO", .kind = LAP_OPT_CYCLE, .id = O_RADIO, .names = radio_names, .n = s.nradios };
    radio_rows[k++] = (lap_opt_t){ .label = "FREQUENCY", .kind = LAP_OPT_NUMBER, .id = O_FREQ,
                                   .lo = r ? r->min_hz / 1e6 : 1, .hi = r ? r->max_hz / 1e6 : 6000, .unit = "MHz" };
    if (r && (r->features & LAP_RXF_GAIN)) {
        radio_rows[k++] = (lap_opt_t){ .label = "AUTO GAIN", .kind = LAP_OPT_TOGGLE, .id = O_AUTOGAIN };
        radio_rows[k++] = (lap_opt_t){ .label = "GAIN", .kind = LAP_OPT_LEVEL, .id = O_GAIN, .lo = r->gain_min / 10.0,
                                       .hi = r->gain_max / 10.0, .step = 3, .unit = "dB" };
    }
    radio_list = (lap_opt_list_t){ "RADIO", radio_rows, k, NULL, NULL };
    const double half = (double)(rate() ? rate() : 48000u) / 2.0;
    int m = 0;
    root_rows[m++] = (lap_opt_t){ .label = "RADIO", .kind = LAP_OPT_MENU, .sub = &radio_list };
    root_rows[m++] = (lap_opt_t){ .label = "TONE", .kind = LAP_OPT_LEVEL, .id = O_TONE, .lo = -half, .hi = half, .step = 50, .unit = "Hz" };
    root_rows[m++] = (lap_opt_t){ .label = "FIND TONE", .kind = LAP_OPT_ACTION, .id = O_FIND };
    root_rows[m++] = (lap_opt_t){ .label = "KEYING", .kind = LAP_OPT_MENU, .sub = &KEYING };
    root_rows[m++] = (lap_opt_t){ .label = "SIDETONE", .kind = LAP_OPT_MENU, .sub = &SIDETONE };
    root_rows[m++] = (lap_opt_t){ .label = "LOG", .kind = LAP_OPT_MENU, .sub = &LOG_LIST };
    root_rows[m++] = (lap_opt_t){ .label = "CLEAR SCREEN", .kind = LAP_OPT_ACTION, .id = O_CLEAR };
    root = (lap_opt_list_t){ "MORSE", root_rows, m, opt_get, opt_set };
    lap_options_open(&root);
}

/* ---- the screen ------------------------------------------------------- */

static const uint8_t BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };

static int put_seg(int x, int y, int end, const char *t, uint8_t attr)
{
    for (; *t && x < end; t++, x++) lap_put_cell(x, y, (unsigned char)*t, attr);
    return x;
}

static void put_n(int x, int y, const char *t, int n, uint8_t attr)
{
    for (int i = 0; i < n; i++) lap_put_cell(x + i, y, (unsigned char)t[i], attr);
}

static void draw_strip(int x, int w)
{
    float lo = 0, hi = -200;
    for (int i = 0; i < s.bins; i++) { if (i == 0 || s.spec[i] < lo) lo = s.spec[i]; if (s.spec[i] > hi) hi = s.spec[i]; }
    if (hi - lo < 20) hi = lo + 20;
    const int dots = s.strip_h * 4;
    const uint32_t rt = rate();
    const int mark = rt ? (int)(((int64_t)s.offset + rt / 2) * (w * 2) / rt) / 2 : -1;
    for (int cx = 0; cx < w; cx++)
        for (int cy = 0; cy < s.strip_h; cy++) {
            uint8_t b = 0;
            for (int k = 0; k < 2; k++) {
                const int i = (cx * 2 + k) * s.bins / (w * 2);
                const int top = s.lines ? dots - 1 - (int)((s.spec[i] - lo) / (hi - lo) * (float)(dots - 1)) : dots;
                for (int r = 0; r < 4; r++) if (cy * 4 + r >= top) b |= BIT[k][r];
            }
            const uint8_t col = cx == mark ? LAP_YELLOW | LAP_BRIGHT : cy == s.strip_h - 1 ? LAP_BLUE | LAP_BRIGHT : LAP_CYAN;
            lap_put_cell(x + cx, s.strip_y + cy, b ? LAP_BRAILLE(b) : ' ', A(col));
        }
    if (mark >= 0 && mark < w) lap_put_cell(x + mark, s.strip_y - 1, 'v', A(LAP_YELLOW | LAP_BRIGHT));
}

static void draw_timeline(int x, int y, int w, int rows)
{
    /* Rows of braille, 4 dots of envelope height each, newest on the right;
       keyed time in green, the gaps between in blue. */
    const int dots = rows * 4;
    for (int cx = 0; cx < w; cx++) {
        int level[2];
        bool on = false;
        for (int k = 0; k < 2; k++) {
            const int i = (s.head - (w * 2 - 1 - (cx * 2 + k)) + HIST * 4) % HIST;
            level[k] = (s.lvl[i] * dots + 127) / 255;
            on |= s.on[i];
        }
        const uint8_t col = on ? LAP_GREEN | LAP_BRIGHT : LAP_BLUE;
        for (int row = 0; row < rows; row++) {
            uint8_t b = 0;
            for (int k = 0; k < 2; k++)
                for (int r = 0; r < 4; r++)
                    if (level[k] >= dots - (row * 4 + r)) b |= BIT[k][r];
            const bool base_row = row == rows - 1;
            lap_put_cell(x + cx, y + row, b ? LAP_BRAILLE(b) : base_row ? '.' : ' ', A(b || !base_row ? col : LAP_BLUE | LAP_BRIGHT));
        }
    }
}

static void meter_row(int x, int y, int w, const char *label, float frac, uint8_t hue, const char *val, uint8_t vattr)
{
    const int lw = (int)strlen(label), vw = (int)strlen(val), mw = w - lw - vw - 2;
    lap_put_str(x, y, label, LAP_UI_DIM);
    if (mw >= 4) lap_ui_meter(x + lw + 1, y, mw, frac < 0 ? 0 : frac > 1 ? 1 : frac, hue);
    put_seg(x + w - vw, y, x + w, val, vattr);
}

static void draw_log_line(int x, int y, int w)
{
    const int end = x + w;
    char t[64];
    if (s.note_at && lap_millis() - s.note_at < 6000) { put_seg(x, y, end, s.note, s.note_attr); return; }
    int cx = put_seg(x, y, end, "LOG ", LAP_UI_DIM);
    if (s.pref.log_on && s.log_err) {
        snprintf(t, sizeof(t), "stopped: card write failed (%d)", s.log_err);
        cx = put_seg(cx, y, end, t, A(LAP_UI_ALARM));
        put_seg(cx, y, end, "  l tries again", LAP_UI_DIM);
        return;
    }
    if (!s.pref.log_on) {
        cx = put_seg(cx, y, end, "off", A(LAP_UI_VALUE));
        put_seg(cx, y, end, "  l saves each message to the card", LAP_UI_DIM);
        return;
    }
    if (!s.sd_fitted) { put_seg(cx, y, end, "on, but no card in the slot", A(LAP_UI_WARN)); return; }
    cx = put_seg(cx, y, end, "ON ", A(LAP_UI_LIVE));
    cx = put_seg(cx, y, end, s.log_path[0] ? base(s.log_path) : "next message", A(LAP_UI_VALUE));
    snprintf(t, sizeof(t), "  %lu saved", (unsigned long)s.log_written);
    cx = put_seg(cx, y, end, t, A(LAP_UI_LIVE));
    if (s.log_msgs) { snprintf(t, sizeof(t), "  %d waiting", s.log_msgs); cx = put_seg(cx, y, end, t, LAP_UI_DIM); }
    if (s.log_dropped) { snprintf(t, sizeof(t), "  %lu not saved", (unsigned long)s.log_dropped); cx = put_seg(cx, y, end, t, A(LAP_UI_WARN)); }
    lap_time_t now;
    lap_time(&now);
    if (!now.synced) put_seg(cx, y, end, "  clock not set", A(LAP_UI_WARN));
}

static void draw_header(int W)
{
    /* Header: a straight key, and what is tuned. */
    lap_put_str(0, 0, " _o_ ", A(LAP_YELLOW | LAP_BRIGHT));
    lap_put_str(0, 1, "[___]", A(LAP_WHITE));
    lap_put_str(6, 0, "MORSE", A(LAP_GREEN | LAP_BRIGHT));
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    char t[64], f[24];
    snprintf(t, sizeof(t), "%s", r ? r->name : "no radio");
    const int rx = W - (int)strlen(t) - 1;
    const char *code = s.page == PAGE_HIST ? ".... .. ... -" : "-- --- .-. ... .";
    if (12 + (int)strlen(code) < rx) lap_put_str(12, 0, code, A(LAP_GREEN));
    lap_put_str(rx, 0, t, A(LAP_UI_VALUE));
    fmt_mhz(f, sizeof(f), s.center + (int64_t)s.offset);
    snprintf(t, sizeof(t), "%s MHz", f);
    lap_put_str(6, 1, t, LAP_UI_TEXT);
    const int fx = 6 + (int)strlen(t) + 2;
    snprintf(t, sizeof(t), "tone %+ld Hz", (long)s.offset);
    if (fx + (int)strlen(t) >= W) snprintf(t, sizeof(t), "%+ldHz", (long)s.offset);
    if (fx + (int)strlen(t) < W) lap_put_str(W - (int)strlen(t) - 1, 1, t, A(LAP_UI_VALUE));
}

static void draw_heard(int x, int y, int w, int h)
{
    const int pre = w >= 24 ? 6 : 0, tw = w - pre;
    int start[32], count[32], row = y + h - 1;
    bool any = false;
    for (int k = -1; row >= y; k++) {
        const morse_msg_t *m;
        const bool cur = k < 0;
        if (cur) {
            if (morse_seg_empty(&s.seg)) continue;
            m = &s.seg.m;
        } else {
            m = morse_ring_at(&s.ring, k);
            if (!m || m->seq < s.heard_from) break;
        }
        any = true;
        const int n = morse_wrap(m->text, m->len, tw, start, count, 32);
        for (int i = n - 1; i >= 0 && row >= y; i--, row--) {
            put_n(x + pre, row, m->text + start[i], count[i], cur ? LAP_UI_TEXT : A(LAP_GREEN));
            if (i == 0 && pre) {
                char t[8];
                snprintf(t, sizeof(t), "%02d:%02d", m->hour, m->minute);
                lap_put_str(x, row, t, cur ? A(LAP_UI_LIVE) : LAP_UI_DIM);
            }
        }
    }
    if (!any) lap_put_str(x + 1, y, "listening for keying...", LAP_UI_DIM);
}

static void draw_live(int W, int H)
{
    /* Taller graphs when the screen is tall (portrait), the same layout otherwise. */
    const int tl_rows = H >= 48 ? 4 : 2;
    s.strip_y = 3; s.strip_h = H >= 48 ? 5 : 3;
    const int sx = 1, sw = W - 2;
    const int y = s.strip_y + s.strip_h + 1, my = y + 1 + tl_rows, ly = my + 1;
    char t[64];
    if (s.h <= 0 || s.st.state < 0) {
        const char *m = s.why[0] ? s.why : "no radio open yet";
        const char *hint = "tap RADIO or press r to pick a radio";
        lap_put_str((W - (int)strlen(m)) / 2 > 0 ? (W - (int)strlen(m)) / 2 : 0, s.strip_y + 1, m,
                    s.why[0] ? A(LAP_UI_ALARM) : A(LAP_UI_WARN));
        lap_put_str((W - (int)strlen(hint)) / 2 > 0 ? (W - (int)strlen(hint)) / 2 : 0, s.strip_y + 2, hint, LAP_UI_DIM);
    } else {
        draw_strip(sx, sw);
        lap_hline(sx, s.strip_y + s.strip_h, sw, '-', LAP_UI_FAINT);
        /* Lamp, keying and timing. */
        lap_put_str(sx, y, s.dec.key ? "(#)" : "( )", s.dec.key ? A(LAP_UI_LIVE) : LAP_UI_FAINT);
        lap_put_str(sx + 4, y, s.dec.key ? "KEY DOWN" : "key up", s.dec.key ? A(LAP_UI_LIVE) : LAP_UI_DIM);
        lap_put_str(sx + 14, y, s.dec.sym, A(LAP_YELLOW | LAP_BRIGHT));
        snprintf(t, sizeof(t), "%2d WPM%s", morse_dec_wpm(&s.dec), s.pref.fixed ? " FIXED" : "");
        lap_put_str(W - (int)strlen(t) - 1, y, t, s.pref.fixed ? A(LAP_UI_VALUE) : A(LAP_UI_LIVE));
        draw_timeline(sx, y + 1, sw, tl_rows);
        const float snr = morse_dec_snr_db(&s.dec);
        const int half = sw / 2;
        snprintf(t, sizeof(t), "%2d dB", (int)snr);
        meter_row(sx, my, half - 1, "SNR", snr / 40.0f, snr > 10 ? LAP_UI_LIVE : LAP_UI_WARN, t,
                  snr > 10 ? A(LAP_UI_LIVE) : A(LAP_UI_WARN));
        const uint32_t gap = (uint32_t)s.pref.gap_s * 1000u;
        if (morse_seg_empty(&s.seg)) {
            snprintf(t, sizeof(t), "%us", (unsigned)s.pref.gap_s);
            meter_row(sx + half + 1, my, sw - half - 1, "MSG", 0, LAP_CYAN | LAP_BRIGHT, t, A(LAP_UI_VALUE));
        } else {
            const uint32_t quiet = s.dec.key ? 0 : lap_millis() - s.seg.last_ms;
            const uint32_t left = quiet >= gap ? 0 : (gap - quiet + 999u) / 1000u;
            snprintf(t, sizeof(t), "%lus", (unsigned long)left);
            meter_row(sx + half + 1, my, sw - half - 1, "MSG", (float)quiet / (float)gap, LAP_CYAN | LAP_BRIGHT, t, A(LAP_UI_LIVE));
        }
    }
    draw_log_line(sx, ly, sw);
    /* The newest letters large, as a headline, when there is room for them. */
    int ty = ly + 2;
    if (s.ky - ty - 1 >= 12) {
        const bool cur = !morse_seg_empty(&s.seg);
        const morse_msg_t *m = cur ? &s.seg.m : morse_ring_at(&s.ring, 0);
        if (m && (cur || m->seq >= s.heard_from)) {
            const int fit = (W - 2) / 4;
            const int n = m->len < fit ? m->len : fit, first = m->len - n;
            for (int i = 0; i < n; i++) {
                const char c = m->text[first + i];
                const bool newest = first + i == m->len - 1;
                if (c != ' ') lap_big_char(1 + i * 4, ty, c, A(newest ? LAP_YELLOW | LAP_BRIGHT : LAP_GREEN));
            }
        }
        ty += 7;
    }
    const int th = s.ky - ty - 1;
    s.heard_y = th > 0 ? ty - 1 : s.ky;
    if (th > 0 && W > 6) {
        lap_box(0, ty - 1, W, th + 2, "HEARD", A(LAP_UI_FRAME));
        if (s.ring.count) {
            snprintf(t, sizeof(t), " %d in HISTORY ", s.ring.count);
            if ((int)strlen(t) + 10 < W) lap_put_str(W - (int)strlen(t) - 2, ty - 1, t, LAP_UI_DIM);
        }
        draw_heard(1, ty, W - 2, th);
    }
}

static void draw_empty(int x, int y, int w, int h)
{
    static const char *const REEL[5] = {
        "   .-----.",
        "  /  .-.  \\",
        " |  ( o )  |",
        "  \\  '-'  /",
        "   '-----'",
    };
    static const char TAPE[] = "===[ .-.. --- --. ]===";
    char t[64];
    const int aw = 12 + (int)sizeof(TAPE) - 1, ah = 8;
    const int ax = x + (w > aw ? (w - aw) / 2 : 0), ay = y + (h > ah ? (h - ah) / 2 : 0);
    const int end = x + w;
    for (int i = 0; i < 5 && ay + i < y + h; i++) put_seg(ax, ay + i, end, REEL[i], A(LAP_WHITE));
    if (ay + 2 < y + h) {
        int cx = ax + 12;
        for (const char *p = TAPE; *p && cx < end; p++, cx++)
            lap_put_cell(cx, ay + 2, (unsigned char)*p, *p == '.' || *p == '-' ? A(LAP_GREEN | LAP_BRIGHT) : A(LAP_UI_FRAME));
    }
    if (ay + 6 < y + h) put_seg(ax, ay + 6, end, "no messages yet", LAP_UI_TEXT);
    snprintf(t, sizeof(t), "each one is kept after %u s of quiet", (unsigned)s.pref.gap_s);
    if (ay + 7 < y + h) put_seg(ax, ay + 7, end, t, LAP_UI_DIM);
}

static void draw_message(int x, int y, int w, int h, const morse_msg_t *m)
{
    char t[48], f[24];
    const int end = x + w, bottom = y + h;
    int start[48], count[48];
    snprintf(t, sizeof(t), "%02d:%02d:%02d", m->hour, m->minute, m->second);
    int cx = put_seg(x, y, end, t, LAP_UI_TEXT);
    snprintf(t, sizeof(t), "  %04d-%02d-%02d", m->year, m->month, m->day);
    cx = put_seg(cx, y, end, t, LAP_UI_DIM);
    if (!m->synced) put_seg(cx, y, end, "  clock not set", A(LAP_UI_WARN));
    fmt_mhz(f, sizeof(f), m->freq_hz);
    cx = put_seg(x, y + 1, end, f, LAP_UI_TEXT);
    cx = put_seg(cx, y + 1, end, " MHz   tone ", LAP_UI_DIM);
    snprintf(t, sizeof(t), "%+ld", (long)m->tone_hz);
    cx = put_seg(cx, y + 1, end, t, LAP_UI_TEXT);
    put_seg(cx, y + 1, end, " Hz", LAP_UI_DIM);
    snprintf(t, sizeof(t), "%d", m->wpm);
    cx = put_seg(x, y + 2, end, t, LAP_UI_TEXT);
    cx = put_seg(cx, y + 2, end, " WPM   SNR ", LAP_UI_DIM);
    snprintf(t, sizeof(t), "%d", m->snr_db);
    cx = put_seg(cx, y + 2, end, t, LAP_UI_TEXT);
    cx = put_seg(cx, y + 2, end, " dB   ", LAP_UI_DIM);
    snprintf(t, sizeof(t), "%d", m->len);
    cx = put_seg(cx, y + 2, end, t, LAP_UI_TEXT);
    put_seg(cx, y + 2, end, " characters", LAP_UI_DIM);
    lap_hline(x, y + 3, w, '-', LAP_UI_FAINT);
    int row = y + 4;
    const int n = morse_wrap(m->text, m->len, w, start, count, 48);
    for (int i = 0; i < n && row < bottom; i++) put_n(x, row++, m->text + start[i], count[i], LAP_UI_TEXT);
    if (row + 2 >= bottom) return;
    row++;
    lap_put_str(x, row, "TAPE", LAP_UI_DIM);
    if (w > 6) lap_hline(x + 5, row, w - 5, '-', LAP_UI_FAINT);
    row++;
    const int tl = morse_tape(m->text, m->len, s.tape, sizeof(s.tape));
    const int k = morse_wrap(s.tape, tl, w, start, count, 48);
    for (int i = 0; i < k && row < bottom; i++) put_n(x, row++, s.tape + start[i], count[i], A(LAP_GREEN | LAP_BRIGHT));
}

static void hist_row(int x, int y, int w, const morse_msg_t *m, bool sel)
{
    char t[40], f[24];
    const int end = x + w;
    lap_put_cell(x, y, sel ? '>' : ' ', A(LAP_UI_VALUE));
    snprintf(t, sizeof(t), "%02d:%02d:%02d", m->hour, m->minute, m->second);
    int cx = put_seg(x + 2, y, end, t, sel ? LAP_UI_TEXT : LAP_UI_DIM) + 1;
    if (w >= 72) {
        fmt_mhz(f, sizeof(f), m->freq_hz);
        snprintf(t, sizeof(t), "%12s %+6ld", f, (long)m->tone_hz);
        cx = put_seg(cx, y, end, t, A(LAP_CYAN)) + 1;
        snprintf(t, sizeof(t), "%3d %3d", m->wpm, m->snr_db);
    } else
        snprintf(t, sizeof(t), "%3d", m->wpm);
    cx = put_seg(cx, y, end, t, A(LAP_CYAN)) + 1;
    if (cx >= end) return;
    const int room = end - cx;
    const uint8_t at = sel ? LAP_UI_TEXT : A(LAP_GREEN);
    if (m->len <= room) put_n(cx, y, m->text, m->len, at);
    else if (room > 2) {
        put_n(cx, y, m->text, room - 2, at);
        put_seg(cx + room - 2, y, end, "..", LAP_UI_DIM);
    }
}

static void draw_history(int W)
{
    const int top = 2, bh = s.ky - top;
    char t[64];
    if (bh < 5) return;
    lap_box(0, top, W, bh, s.hopen ? "MESSAGE" : "HISTORY", A(LAP_UI_FRAME));
    const int x = 2, iw = W - 4, y0 = top + 1, last = s.ky - 3;
    draw_log_line(x, s.ky - 2, iw);
    s.hrows = last - y0;
    if (!s.ring.count) { s.hopen = false; draw_empty(x, y0, iw, last - y0 + 1); return; }
    if (s.hsel >= s.ring.count) s.hsel = s.ring.count - 1;
    if (s.hsel < 0) s.hsel = 0;
    snprintf(t, sizeof(t), " %d of %d ", s.hsel + 1, s.ring.count);
    if ((int)strlen(t) + 12 < W) lap_put_str(W - (int)strlen(t) - 2, top, t, LAP_UI_DIM);
    if (s.hopen) { draw_message(x, y0, iw, last - y0 + 1, morse_ring_at(&s.ring, s.hsel)); return; }
    if (iw >= 72) snprintf(t, sizeof(t), "  %-8s %12s %6s %3s %3s %s", "TIME", "MHz", "TONE", "WPM", "SNR", "TEXT");
    else snprintf(t, sizeof(t), "  %-8s %3s %s", "TIME", "WPM", "TEXT");
    put_seg(x, y0, x + iw, t, LAP_UI_DIM);
    if (s.hrows < 1) return;
    if (s.hsel < s.htop) s.htop = s.hsel;
    if (s.hsel >= s.htop + s.hrows) s.htop = s.hsel - s.hrows + 1;
    if (s.htop > s.ring.count - s.hrows) s.htop = s.ring.count - s.hrows;
    if (s.htop < 0) s.htop = 0;
    for (int i = 0; i < s.hrows; i++) {
        const morse_msg_t *m = morse_ring_at(&s.ring, s.htop + i);
        if (!m) break;
        hist_row(x, y0 + 1 + i, iw, m, s.htop + i == s.hsel);
    }
}

static void add_key(const char *label, const char *value, char k, bool on, bool dim, bool badge)
{
    if (s.nkeys < LAP_KEYS_MAX) s.keys[s.nkeys++] = (lap_btn_t){ label, value, k, on, dim, badge };
}

static void build_keys(void)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    const bool roomy = lap_ui_keys_rows(7) == lap_ui_keys_rows(5);
    const bool logging = s.pref.log_on && !s.log_err;
    snprintf(s.log_val, sizeof(s.log_val), "%s", !s.pref.log_on ? "off" : s.log_err ? "stopped" : !s.sd_fitted ? "no card" : "on");
    s.nkeys = 0;
    if (s.page == PAGE_LIVE) {
        snprintf(s.radio_val, sizeof(s.radio_val), "%s", r ? r->name : "none");
        snprintf(s.hist_val, sizeof(s.hist_val), "%d", s.ring.count);
        if (s.pref.tone_on) snprintf(s.tone_val, sizeof(s.tone_val), "%u Hz", (unsigned)s.pref.pitch);
        else snprintf(s.tone_val, sizeof(s.tone_val), "off");
        add_key("RADIO", s.radio_val, 'r', false, false, false);
        add_key("<<", NULL, ',', false, s.h <= 0, false);
        add_key(">>", NULL, '.', false, s.h <= 0, false);
        if (roomy) {
            add_key("TONE", s.tone_val, 's', s.pref.tone_on, false, false);
            add_key("LOG", s.log_val, 'l', logging, false, false);
        }
        add_key("HISTORY", s.hist_val, 'h', false, false, s.hist_new);
    } else {
        add_key("LIVE", NULL, 'h', false, false, false);
        add_key("OLDER", NULL, ',', false, s.hsel >= s.ring.count - 1, false);
        add_key("NEWER", NULL, '.', false, s.hsel <= 0, false);
        add_key(s.hopen ? "CLOSE" : "OPEN", NULL, 'v', s.hopen, !s.ring.count, false);
        if (roomy) {
            add_key("EXPORT", NULL, 'e', false, !s.ring.count || s.exp_buf, false);
            add_key("LOG", s.log_val, 'l', logging, false, false);
        }
    }
    add_key("OPTIONS", NULL, 'o', false, false, false);
    s.kh = lap_ui_keys_rows(s.nkeys);
    s.ky = lap_rows() - s.kh;
}

static void draw(void)
{
    const int W = lap_cols(), H = lap_rows();
    lap_clear(LAP_UI_DIM);
    if (!s.iq) {
        s.iq = malloc(READ_PAIRS * 4);
        s.spec = calloc(512, sizeof(float));
        s.hold = calloc(512, sizeof(float));
        s.store = calloc(MORSE_RING_MAX, sizeof(morse_msg_t));
        for (int i = 0; s.hold && i < 512; i++) s.hold[i] = -200;
        if (!s.iq || !s.spec || !s.hold || !s.store) { lap_put_str(1, 1, "out of memory", A(LAP_UI_ALARM)); return; }
        morse_ring_init(&s.ring, s.store, MORSE_RING_MAX);
    }
    if (!s.nradios || !(lap_frame() % 25)) {
        const int n = lap_radio_list(s.radios, LAP_RADIOS_MAX);
        if (n >= 0) s.nradios = n;
        if (s.nradios && s.radio < 0) first_radio();
    }
    if (!(lap_frame() % 50)) {
        lap_caps_t c;
        memset(&c, 0, sizeof(c));
        if (!lap_caps(&c, sizeof(c))) s.sd_fitted = (c.hardware & LAP_HW_SD) != 0;
    }
    if (s.pref.log_on && !s.log_err && s.sd_fitted && !s.log_path[0]) log_new_file();
    build_keys();
    const int sw = W - 2;
    if (s.h > 0) {
        lap_rx_status(s.h, &s.st);
        if (s.st.state == LAP_RX_RUNNING) {
            pump();
            s.bins = sw * 2 > 512 ? 512 : sw * 2;
            uint32_t seq;
            if (lap_rx_spectrum(s.h, s.spec, s.bins, &seq) == s.bins && seq != s.spec_seq) {
                s.spec_seq = seq;
                s.lines++;
                for (int i = 0; i < s.bins; i++) if (s.spec[i] > s.hold[i]) s.hold[i] = s.spec[i];
                if (!s.offset_chosen && s.lines == 12) auto_offset();
            }
        } else if (s.st.state < 0)
            snprintf(s.why, sizeof(s.why), "the radio stopped (%d)", s.st.state);
    }
    if (morse_seg_due(&s.seg, lap_millis(), (uint32_t)s.pref.gap_s * 1000u, s.dec.key)) finish_message();
    card_step();
    save_step();
    draw_header(W);
    if (s.page == PAGE_HIST) draw_history(W);
    else draw_live(W, H);
    lap_ui_keys(0, s.ky, W, s.kh, s.keys, s.nkeys, -1);
}

static void hist_move(int d)
{
    if (!s.ring.count) return;
    s.hsel += d;
    if (s.hsel >= s.ring.count) s.hsel = s.ring.count - 1;
    if (s.hsel < 0) s.hsel = 0;
}

static void show_page(int page)
{
    s.page = page;
    s.hopen = false;
    if (page == PAGE_HIST) { s.hsel = s.htop = 0; s.hist_new = false; }
}

static bool key(lap_key_t k, char ch)
{
    const bool c = k == LAP_KEY_CHAR;
    if (k == LAP_KEY_BACK) {
        if (s.page == PAGE_HIST && s.hopen) { s.hopen = false; return true; }
        if (s.page == PAGE_HIST) { show_page(PAGE_LIVE); return true; }
        return false;
    }
    if (s.page == PAGE_HIST) {
        const int page = s.hrows > 1 ? s.hrows - 1 : 1;
        if (k == LAP_KEY_UP || k == LAP_KEY_WHEEL_UP || (c && ch == '.')) { hist_move(-1); return true; }
        if (k == LAP_KEY_DOWN || k == LAP_KEY_WHEEL_DOWN || (c && ch == ',')) { hist_move(1); return true; }
        if (k == LAP_KEY_PGUP) { hist_move(-page); return true; }
        if (k == LAP_KEY_PGDN) { hist_move(page); return true; }
        if (k == LAP_KEY_HOME) { s.hsel = 0; return true; }
        if (k == LAP_KEY_END) { hist_move(s.ring.count); return true; }
        if (k == LAP_KEY_ENTER || (c && ch == 'v')) { if (s.ring.count) s.hopen = !s.hopen; return true; }
    } else {
        if (k == LAP_KEY_LEFT || (c && ch == ',')) { step(-1); return true; }
        if (k == LAP_KEY_RIGHT || (c && ch == '.')) { step(1); return true; }
        if (c && ch == 'v') { show_page(PAGE_HIST); s.hopen = s.ring.count > 0; return true; }
    }
    if (!c) return false;
    switch (ch) {
    case 'r': choose_radio(); return true;
    case 's': opt_set(O_SIDE, !s.pref.tone_on); return true;
    case 'c': clear_screen(); return true;
    case 'h': show_page(s.page == PAGE_HIST ? PAGE_LIVE : PAGE_HIST); return true;
    case 'l': log_key(); return true;
    case 'e': export_all(); return true;
    case 'f': opt_set(O_FIND, 0); return true;
    case 'o': open_options(); return true;
    default: return false;
    }
}

static bool touch(int col, int row)
{
    const int W = lap_cols();
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return key(LAP_KEY_CHAR, s.keys[k].key);
    if (row >= s.ky) return true;
    if (s.page == PAGE_HIST) {
        if (s.hopen || row < 4 || row >= 4 + s.hrows || col < 1 || col >= W - 1) return false;
        const int i = s.htop + row - 4;
        if (i >= s.ring.count) return false;
        if (i == s.hsel) s.hopen = true;
        else s.hsel = i;
        return true;
    }
    /* The spectrum strip: listen to what was tapped. */
    if (row >= s.strip_y - 1 && row < s.strip_y + s.strip_h && col >= 1 && col < W - 1 && s.h > 0) {
        const uint32_t rt = rate();
        const int w = W - 2;
        set_offset((int32_t)(((int64_t)(col - 1) * 2 + 1) * rt / (2 * w) - rt / 2));
        s.offset_chosen = true;
        changed();
        return true;
    }
    if (row >= s.heard_y) { show_page(PAGE_HIST); return true; }
    return false;
}

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    s.radio = -1;
    s.job = s.save_job = -1;
    load_prefs();
    s.center = s.pref.center;
    s.restore_offset = s.pref.offset_chosen;
    morse_dec_init(&s.dec);
    apply_keying();
    lap_caps_t c;
    memset(&c, 0, sizeof(c));
    if (!lap_caps(&c, sizeof(c))) s.sd_fitted = (c.hardware & LAP_HW_SD) != 0;
}

static void leave(void)
{
    finish_message();
    if (s.loglen && !s.log_err && s.sd_fitted && s.dirs) lap_sd_write(s.log_path, LAP_SD_APPEND, s.logbuf, (uint32_t)s.loglen);
    if (s.dirty) save_now();
    close_rx();
    free(s.iq); free(s.spec); free(s.hold); free(s.store); free(s.exp_buf);
    memset(&s, 0, sizeof(s));
}

LAP_APP(.id = "morse", .name = "MORSE", .sub = "CW decoder on I/Q", .version = "1.1",
        .author = "LakeShark", .icon = LAP_ICON_RECORD, .color = LAP_GREEN, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "   _o_    ", "  [___]   ", "          ", " .- -. .-.", " -- --- . ", "  MORSE   " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
