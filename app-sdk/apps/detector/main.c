/* DETECTOR: rules over what the board's watchers see, as an SD app.
 *
 * The built-in DETECTOR (firmware 2.21 and before) moved here with SDK 2.2.
 * The board hands over what SWEEP, Remote ID, the drone-link listener,
 * drone watch, REC, CATCH, the pager decoder and P25 see (lap_seen_*); the
 * app reads aircraft (lap_aircraft) and the mesh (lap_mesh_*) itself. The
 * rules are the same file, /sdcard/detector/rules.json, run by the same
 * engine (det_engine.c), and the alerts other boards share over the mesh
 * are the same #LSA/1 line.
 *
 * RUN starts a background service (LAP_CAP_SERVICE) that keeps watching
 * after the screen closes; without it DETECTOR watches only while open.
 * Opening another SD app stops the service, as for any app; RADIOS shows it.
 *
 * NOW lists what the watchers saw, thing by thing, with the rule that came
 * nearest and the condition it failed on (det_try.c). In RULES a threshold is
 * tried on what was seen; KEEP writes it to TUNED_PATH, which wins over
 * rules.json until it is dropped. rules.json itself is never written.
 *
 * Sinks: a banner (lap_notify; an emergency is a lap_alert), a chirp,
 * vibration, speech, the mesh share and a JSONL log of metadata in
 * /sdcard/detector/events. Quiet hours hold back the noisy ones. Every
 * alert also goes on the board's timeline as LAP_EV_DETECT. */
#define LAP_TARGET_API_22     /* API 2.2, as the store has listed it: nothing newer is used */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_cutout.h"
#include "det.h"
#include "det_try.h"
#include "lap_lanes.h"
#include "lap_trail.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define RULES_PATH "/sdcard/detector/rules.json"
#define TUNED_PATH "/sdcard/detector/tuned.txt"
#define TUNED_HEAD "# DETECTOR: values kept in RULES, they win over rules.json\n"
#define LOG_DIR "/sdcard/detector/events"
#define LOG_ROTATE (4u * 1024u * 1024u)
#define LOG_FILES 8
#define AIR_MAX 16
#define MSG_MAX 24
#define NODE_MAX 12
#define LOST_S (30u * 60u)
#define SETTINGS_MAGIC 0x31544544u    /* "DET1" */
#define NSRC 12                       /* DET_RID .. DET_MESH_ALERT */
#define HB 100                        /* activity buckets: 100 x 6 s = ten minutes */
#define HB_MS 6000u

LAP_ICON_PX("....................",
            "......bbbbbbbb......",
            "....bb........bb....",
            "...b...bbbbbb...b...",
            "..b...b......b...b..",
            "..b..b...99...b..b..",
            ".b...b..9999..b...b.",
            ".b...b..9999..b...b.",
            "..b..b...99...b..b..",
            "..b...b......b...b..",
            "...b...bbbbbb...b...",
            "....bb........bb....",
            "......bbbbbbbb......",
            "....................",
            "...3.3.3.3.3.3.3....",
            "....................",
            "..666666666666666...",
            "....................");

enum { VIEW_NOW = 0, VIEW_ALERTS, VIEW_AIR, VIEW_RULES, VIEW_SOURCES, VIEWS };
static const char *const VIEW_NAME[VIEWS] = {"NOW", "ALERTS", "AIRCRAFT", "RULES", "SOURCES"};

typedef struct {
    uint32_t magic;
    uint16_t sources;
    uint8_t sinks, view;
    det_prefs_t prefs;
    bool running;
    uint8_t log_index;
    uint32_t log_bytes;
    uint8_t span, metric, spare[6];     /* since 4.0; views count from NOW then */
} saved_t;
#define SAVED_V3 offsetof(saved_t, span)

static struct {
    bool ready, running;
    det_t *d;
    char *rules_text;
    int rules_job;
    int view, pick, first;
    /* the list stays put: HOLD freezes it, and a picked alert below the
       newest keeps its row while new ones land above (they used to push
       every row down and move the pick onto another alert) */
    bool hold;
    int64_t anchor_at;
    uint32_t anchor_src;
    bool anchor_ok;
    uint32_t air_ord[AIR_MAX];          /* HOLD: aircraft in the order they had */
    int air_ord_n;
    uint32_t seen_mask;
    lap_service_t svc;
    lap_seen_t seen;
    lap_time_t t;
    lap_gps_t gps;
    lap_aircraft_t air[AIR_MAX];
    int air_n;
    uint32_t air_at;
    /* mesh */
    lap_mesh_self_t me;
    lap_mesh_msg_t msgs[MSG_MAX];
    lap_mesh_node_t nodes[NODE_MAX];
    uint32_t mesh_seq, last_msg;
    bool mesh_primed;
    struct { char id[17]; bool lost; } known[NODE_MAX * 2];
    int known_n;
    bool peers_seeded;
    uint32_t peers_at;
    det_alert_gate_t gate;
    det_alert_seen_t heard;
    struct { char text[DET_ALERT_SUMMARY]; uint8_t source, flags; uint32_t hash, extra; int64_t at; bool on; } held;
    uint32_t seq, boot;
    uint32_t shared, held_n, refused, heard_n, repeats, newer;
    uint8_t note;
    char line[160];
    /* SD log */
    char log[4096];
    size_t log_n;
    int log_job, dir_job[2];
    uint8_t log_index;
    uint32_t log_bytes;
    bool log_fresh, dirs_made, sd_failed;
    char log_path[64];
    /* words handed to the board: app memory, not the stack */
    char title[32], body[160], words[96];
    lap_decoded_t emit;
    saved_t saved;
    /* screen */
    lap_btn_t keys[6];
    char key_text[2][16];
    lap_chip_t chips[4];
    int kh, list_x, list_w, list_y, list_rows;
    uint32_t test_at;
    bool builtin;                       /* no rules.json: the rules in the app */
    bool raised;                        /* the engine raised an alert just now */
    /* what each source has done, for its tile: real counts and times only */
    struct { uint32_t seen, hits, seen_ms, hit_ms; bool emerg; } src[NSRC];
    uint16_t rule_hits[DET_RULES];
    lap_lane_t lane[NSRC], hit[NSRC];   /* sightings and matches over time */
    uint32_t lane_ms;
    /* the things seen, and what is done with them */
    det_things_t *things;
    lap_trail_t *trails;                /* one a thing: its level, or tens of feet, over time */
    uint8_t order[DET_THINGS];
    int things_n;
    uint64_t pick_entity;               /* NOW: the picked thing keeps its row's place */
    int item_rows;                      /* rows one entry of the list takes */
    /* thresholds: tried, kept */
    det_tuned_t tuned;
    char *tuned_text;
    int tuned_job, keep_job;
    bool tuned_due, tuned_write, trying;
    int try_v, try_rule;
    int scale_x, scale_w, scale_y, scale_lo, scale_hi, scale_step;
    int from_n;                         /* things seen from the picked rule's sources */
    int nkeys;
    /* the last ten minutes in HB_MS buckets: sightings and matches */
    uint16_t hb_seen[HB], hb_hit[HB];
    uint8_t hb_flag[HB];                /* 1 a match, 2 an emergency */
    uint32_t hb_at, run_bucket;         /* the bucket watching started in */
    float hist[480];                    /* a value a half cell */
} s;

static int64_t now_us(void) { return (int64_t)lap_millis() * 1000; }

/* ---- activity: what the tiles and the history strip show ------------------ */

/* The source's slot 0..11 for a single DET_* bit, or -1. */
static int src_index(unsigned bit) {
    if (!bit || (bit & (bit - 1))) return -1;
    int i = 0;
    while (bit > 1) { bit >>= 1; i++; }
    return i < NSRC ? i : -1;
}
/* The bucket now, emptying the ones the clock has passed. */
static int hb_now(void) {
    const uint32_t at = lap_millis() / HB_MS;
    if (at != s.hb_at) {
        uint32_t gone = at - s.hb_at;
        if (gone > HB) gone = HB;
        for (uint32_t k = 1; k <= gone; k++) {
            const unsigned i = (s.hb_at + k) % HB;
            s.hb_seen[i] = s.hb_hit[i] = 0;
            s.hb_flag[i] = 0;
        }
        s.hb_at = at;
    }
    return (int)(at % HB);
}
/* n more sightings; fresh when one was heard just now (the tile's lamp). */
static void note_seen(unsigned bit, unsigned n, bool fresh) {
    const int i = src_index(bit);
    if (i < 0 || !n) return;
    s.src[i].seen += n;
    if (fresh) s.src[i].seen_ms = lap_millis() ? lap_millis() : 1;
    lap_lane_hit(&s.lane[i], lap_millis(), n);
    const int b = hb_now();
    s.hb_seen[b] = (uint16_t)(s.hb_seen[b] + n > 60000 ? 60000 : s.hb_seen[b] + n);
}
static void note_hit(const det_event_t *e) {
    if (e->test) return;
    const bool emerg = det_emergency(e);
    const int i = src_index(e->source);
    if (i >= 0) {
        s.src[i].hits++;
        s.src[i].hit_ms = lap_millis() ? lap_millis() : 1;
        s.src[i].emerg = emerg;
        lap_lane_hit(&s.hit[i], lap_millis(), 1);
    }
    for (unsigned r = 0; r < DET_RULES; r++)
        if ((e->rules >> r) & 1) s.rule_hits[r]++;
    const int b = hb_now();
    if (s.hb_hit[b] < 60000) s.hb_hit[b]++;
    s.hb_flag[b] |= emerg ? 2 : 1;
    s.raised = true;
}

/* ---- settings ----------------------------------------------------------- */

static void save(void) {
    s.saved = (saved_t){.magic = SETTINGS_MAGIC, .sources = s.d->sources, .sinks = s.d->sinks, .view = (uint8_t)s.view,
                        .prefs = s.d->prefs, .running = lap_service_running(), .log_index = s.log_index, .log_bytes = s.log_bytes,
                        .span = s.saved.span, .metric = s.saved.metric};
    const int fd = lap_file_open("settings", "w");
    if (fd < 0) return;
    lap_file_write(fd, &s.saved, sizeof(s.saved));
    lap_file_close(fd);
}
static void load(void) {
    const int fd = lap_file_open("settings", "r");
    if (fd < 0) return;
    const int n = lap_file_read(fd, &s.saved, sizeof(s.saved));
    lap_file_close(fd);
    const bool old = n == (int)SAVED_V3;            /* before 4.0: no NOW, no span */
    if ((n != (int)sizeof(s.saved) && !old) || s.saved.magic != SETTINGS_MAGIC) { memset(&s.saved, 0, sizeof(s.saved)); return; }
    if (old) { s.saved.view = VIEW_NOW; s.saved.span = s.saved.metric = 0; }
    s.saved.span %= LAP_LANE_SPANS;
    s.d->sources = s.saved.sources & DET_SOURCES;
    s.d->sinks = s.saved.sinks & 127;
    det_prefs_set(s.d, &s.saved.prefs);
    s.view = s.saved.view < VIEWS ? s.saved.view : 0;
    s.running = s.saved.running;
    s.log_index = s.saved.log_index % LOG_FILES;
    s.log_bytes = s.saved.log_bytes;
}

/* ---- the rules file ----------------------------------------------------- */

static void reload(void) {
    if (s.rules_job >= 0 || !s.rules_text) return;
    s.rules_job = lap_sd_read(RULES_PATH, 0, s.rules_text, DET_RULES_BYTES + 1);
    if (s.rules_job < 0) snprintf(s.d->error, sizeof(s.d->error), "SD busy: rules not read");
}
/* New rules, new places in the list: what was counted and tried goes, and the
   kept values are laid over them. */
static void rules_changed(void) {
    memset(&s.held, 0, sizeof(s.held));
    memset(s.rule_hits, 0, sizeof(s.rule_hits));
    memset(s.things, 0, sizeof(*s.things));
    memset(s.trails, 0, DET_THINGS * sizeof(*s.trails));
    s.trying = false;
    det_tuned_start(&s.tuned, s.d);
    s.tuned_due = true;
}
static void rules_poll(void) {
    if (s.tuned_job >= 0) {
        const int r = lap_sd_poll(s.tuned_job);
        if (r == LAP_SD_PENDING) return;
        s.tuned_job = -1;
        if (r > 0 && !s.tuned_due) det_tuned_read(&s.tuned, s.d, s.tuned_text, (size_t)r);
    } else if (s.tuned_due && s.rules_job < 0) {
        const int j = lap_sd_read(TUNED_PATH, 0, s.tuned_text, DET_TUNED_BYTES);
        if (j >= 0) { s.tuned_job = j; s.tuned_due = false; }
        else if (j != LAP_SD_EBUSY) s.tuned_due = false;
    }
    if (s.rules_job < 0) return;
    const int r = lap_sd_poll(s.rules_job);
    if (r == LAP_SD_PENDING) return;
    s.rules_job = -1;
    if (r == LAP_SD_ENOENT) { s.builtin = true; rules_changed(); }
    else if (r < 0) snprintf(s.d->error, sizeof(s.d->error), "Rules unreadable (%d): previous rules kept", r);
    else if (det_parse(s.d, s.rules_text, (size_t)r)) { s.builtin = false; rules_changed(); }   /* a file past the limit is refused there */
}

/* ---- the SD log ----------------------------------------------------------- */

static void make_dirs(void) {
    if (s.dirs_made) return;
    s.dir_job[0] = lap_sd_mkdir("/sdcard/detector");
    s.dir_job[1] = lap_sd_mkdir(LOG_DIR);
    s.dirs_made = true;
}
/* A value kept or dropped: the small file again, whole. */
static void tuned_poll(void) {
    if (s.keep_job >= 0) {
        const int r = lap_sd_poll(s.keep_job);
        if (r == LAP_SD_PENDING) return;
        s.keep_job = -1;
        if (r < 0) { s.sd_failed = true; snprintf(s.d->error, sizeof(s.d->error), "Not on the card (%d): kept until closed", r); }
    }
    if (!s.tuned_write || s.tuned_job >= 0 || s.dir_job[0] >= 0 || s.dir_job[1] >= 0) return;
    static char t[DET_TUNED_BYTES];
    const size_t h = (size_t)snprintf(t, sizeof(t), TUNED_HEAD), n = h + det_tuned_write(&s.tuned, s.d, t + h, sizeof(t) - h);
    const int j = lap_sd_write(TUNED_PATH, 0, t, (uint32_t)n);
    if (j == LAP_SD_EBUSY) return;
    s.tuned_write = false;
    s.keep_job = j;
    if (j < 0) { s.sd_failed = true; snprintf(s.d->error, sizeof(s.d->error), "Not on the card (%d): kept until closed", j); }
}
static void log_poll(void) {
    for (int i = 0; i < 2; i++)
        if (s.dir_job[i] >= 0 && lap_sd_poll(s.dir_job[i]) != LAP_SD_PENDING) s.dir_job[i] = -1;
    tuned_poll();
    if (s.log_job >= 0) {
        const int r = lap_sd_poll(s.log_job);
        if (r == LAP_SD_PENDING) return;
        s.log_job = -1;
        if (r < 0) { s.sd_failed = true; snprintf(s.d->error, sizeof(s.d->error), "SD log write failed (%d)", r); }
    }
    if (!s.log_n || s.dir_job[0] >= 0 || s.dir_job[1] >= 0) return;
    if (s.log_bytes + s.log_n > LOG_ROTATE) { s.log_index = (uint8_t)((s.log_index + 1) % LOG_FILES); s.log_bytes = 0; s.log_fresh = true; }
    snprintf(s.log_path, sizeof(s.log_path), LOG_DIR "/detector-%u.jsonl", (unsigned)s.log_index);
    /* A new file in the ring starts over the oldest one's bytes. */
    s.log_job = lap_sd_write(s.log_path, s.log_fresh ? 0 : LAP_SD_APPEND, s.log, (uint32_t)s.log_n);
    if (s.log_job >= 0) { s.log_bytes += (uint32_t)s.log_n; s.log_n = 0; s.log_fresh = false; save(); }
}
static bool log_event(const det_event_t *e) {
    make_dirs();
    char *at = s.log + s.log_n;
    const int n = det_log_line(s.d, e, ((uint64_t)s.boot << 32) | s.boot, at, sizeof(s.log) - s.log_n);
    if (n < 0) return false;
    s.log_n += (size_t)n;
    return true;
}

/* ---- into the engine, and remembered ------------------------------------- */

/* How loud each thing was, or how far, over time. Distance goes in below zero,
   so the nearest of a slot is the one kept and near is up. */
static void trail_in(const det_thing_t *t, int v) {
    lap_trail_t *l = &s.trails[t - s.things->t];
    if (t->first == t->at) memset(l, 0, sizeof(*l));    /* another thing had this place */
    lap_trail_add(l, lap_millis(), v);
}
/* The thing first, then the engine: did it raise this one? */
static void raise_mark(det_thing_t *t, int64_t at) { if (s.raised) t->raised = at; s.raised = false; }
static void feed_obs(const det_obs_t *o, int64_t at) {
    det_thing_t *t = (s.d->sources & o->source) ? det_things_obs(s.things, o, at) : NULL;
    s.raised = false;
    if (t && o->rssi && o->rssi != INT8_MIN && (o->source != DET_DRONE_WATCH || o->validated)) trail_in(t, o->rssi);
    if (o->source == DET_DRONE_WATCH) det_drone_watch(s.d, o, at); else det_observe(s.d, o, at);
    if (t) raise_mark(t, at);
}
static void feed_signal(const det_signal_t *g, int64_t at) {
    det_thing_t *t = (s.d->sources & g->source) ? det_things_signal(s.things, s.d, g, at) : NULL;
    s.raised = false;
    if (t && g->rssi && g->rssi != INT8_MIN) trail_in(t, g->rssi);
    det_signal(s.d, g, at);
    if (t) raise_mark(t, at);
}
static void feed_air(const det_air_t *a, int64_t at, uint32_t age_ms) {
    det_thing_t *t = det_things_air(s.things, a, at - (int64_t)age_ms * 1000);
    s.raised = false;
    if (a->distance_x10_km != DET_NO_DISTANCE) trail_in(t, -(int)a->distance_x10_km);
    det_air(s.d, a, at);
    raise_mark(t, at);
}

/* ---- the mesh ------------------------------------------------------------- */

static unsigned bit_index(unsigned bits) { unsigned i = 0; while (bits > 1) { bits >>= 1; i++; } return i; }
static unsigned send_alert(const char *summary, uint8_t source, uint8_t flags) {
    det_alert_t m;
    memset(&m, 0, sizeof(m));
    memcpy(m.origin, s.me.id, 8);
    m.seq = (s.boot & 0xFFFF0000u) | (++s.seq & 0xFFFFu);
    m.source = source;
    m.flags = flags;
    snprintf(m.summary, sizeof(m.summary), "%s", summary);
    if (det_alert_encode(&m, s.line, sizeof(s.line)) < 0) return DET_NOTE_FAILED;
    if (!lap_mesh_send(s.d->prefs.mesh_chan, s.line)) return DET_NOTE_FAILED;
    s.shared++;
    return DET_NOTE_SENT;
}
static unsigned share(const det_event_t *e, int64_t now) {
    unsigned note;
    if (e->source == DET_MESH_ALERT) note = DET_NOTE_RELAYED;
    else if (!lap_mesh_self(&s.me) || !s.me.running || !s.me.tx_armed) note = DET_NOTE_TX_OFF;   /* the operator arms TRANSMIT */
    else if (!lap_mesh_channel_private(s.d->prefs.mesh_chan, NULL, 0)) note = DET_NOTE_NO_CHANNEL;
    else {
        char sum[DET_ALERT_SUMMARY];
        /* Keep the original duplicate key local. Different observations can
           share the same public label without being the same alert. */
        det_describe(e, sum, sizeof(sum));
        const uint32_t hash = det_alert_hash(sum);
        det_mesh_summary(e, sum, sizeof(sum));
        const uint8_t flags = (e->test ? DET_ALERT_F_TEST : 0) | (det_emergency(e) ? DET_ALERT_F_EMERG : 0);
        const int g = det_alert_gate(&s.gate, hash, now);
        if (g == DET_ALERT_REPEAT) note = DET_NOTE_REPEAT;
        else if (g == DET_ALERT_WAIT) {
            /* The newest waits for the minute to end, standing for the rest. */
            s.held.extra += s.held.on;
            snprintf(s.held.text, sizeof(s.held.text), "%s", sum);
            s.held.source = (uint8_t)bit_index(e->test ? 1 : e->source);
            s.held.hash = hash; s.held.flags = flags; s.held.at = now; s.held.on = true;
            note = DET_NOTE_HELD; s.held_n++;
        } else note = send_alert(sum, (uint8_t)bit_index(e->test ? 1 : e->source), flags);
    }
    if (note != DET_NOTE_SENT && note != DET_NOTE_HELD && note != DET_NOTE_RELAYED) s.refused++;
    s.note = (uint8_t)note;
    return note;
}
static void held_poll(int64_t now) {
    if (s.held.on && (!(s.d->sinks & DET_MESH) || now - s.held.at > DET_ALERT_HOLD_US)) { s.held.on = false; s.held.extra = 0; }   /* stale: dropped */
    if (!s.held.on || now < s.gate.next_at) return;
    if (!lap_mesh_self(&s.me) || !s.me.tx_armed || !lap_mesh_channel_private(s.d->prefs.mesh_chan, NULL, 0)) return;
    char sum[DET_ALERT_SUMMARY + 8];
    if (s.held.extra) snprintf(sum, sizeof(sum), "%.48s +%u", s.held.text, (unsigned)s.held.extra);
    else snprintf(sum, sizeof(sum), "%s", s.held.text);
    s.held.on = false; s.held.extra = 0;
    if (det_alert_gate(&s.gate, s.held.hash, now) == DET_ALERT_GO) s.note = (uint8_t)send_alert(sum, s.held.source, s.held.flags);
}
/* Range (0.1 km) and bearing from our fix to where the sender is. */
static bool locate(double lat, double lon, uint16_t *dist, uint16_t *bearing) {
    if (!lap_gps(&s.gps) || !s.gps.fix) return false;
    const float r = 0.0174532925f;
    const float p1 = (float)s.gps.lat * r, p2 = (float)lat * r, dl = (float)(lon - s.gps.lon) * r;
    const float a = sinf((p2 - p1) / 2) * sinf((p2 - p1) / 2) + cosf(p1) * cosf(p2) * sinf(dl / 2) * sinf(dl / 2);
    const float km = 12742.0f * asinf(sqrtf(a > 1 ? 1 : a));
    float brg = atan2f(sinf(dl) * cosf(p2), cosf(p1) * sinf(p2) - sinf(p1) * cosf(p2) * cosf(dl)) / r;
    if (brg < 0) brg += 360;
    *dist = (uint16_t)(km > 6500 ? 65000 : km * 10 + 0.5f);
    *bearing = (uint16_t)((int)(brg + 0.5f) % 360);
    return true;
}
static void mesh_poll(int64_t now) {
    const bool alerts = det_wants(s.d, DET_MESH_ALERT) || (s.d->sources & DET_MESH_ALERT);
    if (alerts) {
        const uint32_t seq = lap_mesh_seq();
        if (seq != s.mesh_seq || !s.mesh_primed) {
            s.mesh_seq = seq;
            const int n = lap_mesh_messages(s.msgs, MSG_MAX);
            uint32_t newest = s.last_msg;
            lap_mesh_self(&s.me);
            for (int i = 0; i < n; i++) {
                const lap_mesh_msg_t *m = &s.msgs[i];
                if ((int32_t)(m->id - newest) > 0) newest = m->id;
                /* The first look only learns where the log ends. Private slots only. */
                if (!s.mesh_primed || m->mine || m->direct || !m->channel || (int32_t)(m->id - s.last_msg) <= 0) continue;
                const char *colon = strstr(m->text, ": ");
                if (!colon) continue;
                det_alert_t a;
                const int r = det_alert_decode(colon + 2, &a);
                if (r == DET_ALERT_NEWER) s.newer++;
                if (r != DET_ALERT_OK) continue;
                if (s.me.id[0] && !strncmp(s.me.id, a.origin, 8)) continue;   /* our own, relayed back */
                uint32_t o = (uint32_t)strtoul(a.origin, NULL, 16);
                if (det_alert_seen(&s.heard, o, a.seq)) { s.repeats++; continue; }
                s.heard_n++;
                note_seen(DET_MESH_ALERT, 1, true);
                det_signal_t g;
                memset(&g, 0, sizeof(g));
                g.source = DET_MESH_ALERT; g.kind = a.source; g.flag = a.flags; g.a = a.seq;
                g.distance_x10_km = DET_NO_DISTANCE;
                memcpy(g.who, a.origin, 8);
                size_t k = (size_t)(colon - m->text);
                memcpy(g.name, m->text, k > 16 ? 16 : k);
                snprintf(g.text, sizeof(g.text), "%s", a.summary);
                bool known = false;
                if (a.has_pos) known = locate(a.lat_e4 / 1e4, a.lon_e4 / 1e4, &g.distance_x10_km, &g.bearing);
                if (!known) {
                    const int nn = lap_mesh_nodes(s.nodes, NODE_MAX);
                    for (int j = 0; j < nn && !known; j++)
                        if (!strncmp(s.nodes[j].id, a.origin, 8) && s.nodes[j].has_loc)
                            known = locate(s.nodes[j].lat, s.nodes[j].lon, &g.distance_x10_km, &g.bearing);
                }
                feed_signal(&g, now);
            }
            s.last_msg = newest;
            s.mesh_primed = true;
        }
    }
    /* New and lost nodes, every 10 s. The first look seeds the list quietly. */
    if (!det_wants(s.d, DET_MESH_PEER) || lap_millis() - s.peers_at < 10000) return;
    s.peers_at = lap_millis();
    const int n = lap_mesh_nodes(s.nodes, NODE_MAX);
    for (int i = 0; i < n; i++) {
        const lap_mesh_node_t *p = &s.nodes[i];
        if (p->heard_s < 10) note_seen(DET_MESH_PEER, 1, true);   /* heard since the last look */
        int k = 0;
        while (k < s.known_n && strcmp(s.known[k].id, p->id)) k++;
        const bool lost = p->heard_s > LOST_S;
        det_signal_t g;
        memset(&g, 0, sizeof(g));
        g.source = DET_MESH_PEER;
        g.rssi = (int8_t)(p->rssi < -127 ? -127 : p->rssi > 0 ? 0 : p->rssi);
        memcpy(g.who, p->id, 16);
        snprintf(g.name, sizeof(g.name), "%s", p->name);
        if (k == s.known_n) {
            if (s.known_n == (int)(sizeof(s.known) / sizeof(*s.known))) continue;
            snprintf(s.known[k].id, sizeof(s.known[k].id), "%s", p->id);
            s.known[s.known_n++].lost = lost;
            if (s.peers_seeded && !lost) feed_signal(&g, now);
        } else if (lost != s.known[k].lost) {
            s.known[k].lost = lost;
            g.kind = lost;
            feed_signal(&g, now);
        }
    }
    s.peers_seeded = true;
}

/* ---- sinks ---------------------------------------------------------------- */

static const char *compass(unsigned b) { static const char *const p[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"}; return p[(b + 22) / 45 % 8]; }
static uint8_t deliver(det_t *d, det_event_t *e, uint8_t sinks) {
    uint8_t ok = 0;
    note_hit(e);
    if (sinks & DET_BANNER) {
        snprintf(s.title, sizeof(s.title), "%s", e->source == DET_MESH_ALERT ? "MESH" : det_label(e));
        char line[96];
        det_describe(e, line, sizeof(line));
        if (e->source == DET_MESH_ALERT) {
            if (e->distance_x10_km != DET_NO_DISTANCE)
                snprintf(s.body, sizeof(s.body), "%.16s: %.80s / %u.%u km %s", e->name[0] ? e->name : e->origin, line,
                         e->distance_x10_km / 10, e->distance_x10_km % 10, compass(e->bearing));
            else snprintf(s.body, sizeof(s.body), "%.16s: %.80s", e->name[0] ? e->name : e->origin, line);
        } else if (e->coalesced) snprintf(s.body, sizeof(s.body), "%.120s +%u grouped", line, (unsigned)e->coalesced);
        else snprintf(s.body, sizeof(s.body), "%s", e->test ? "sink test" : line);
        const bool sent = det_emergency(e) ? lap_alert(s.title, s.body, LAP_ALERT_ALARM) || lap_notify(s.title, s.body)
                                           : lap_notify(s.title, s.body);
        if (sent) ok |= DET_BANNER;
    }
    if (sinks & DET_TONE) { lap_sound(LAP_SOUND_CHIRP); ok |= DET_TONE; }
    if ((sinks & DET_VIBRATE) && lap_vibrate(400, 80)) ok |= DET_VIBRATE;
    if (sinks & DET_TTS) { det_speech(e, s.words, sizeof(s.words)); if (lap_say(s.words)) ok |= DET_TTS; }
    if (sinks & DET_MESH) {
        const unsigned note = share(e, e->at);
        e->mesh_note = (uint8_t)note;
        if (note == DET_NOTE_SENT || note == DET_NOTE_HELD) ok |= DET_MESH;
    }
    if (sinks & DET_SD) {
        e->delivered = ok | DET_SD;            /* the record says what the others did */
        if (log_event(e)) ok |= DET_SD;
    }
    /* An alert, not a test: onto the board's timeline (TIME MACHINE). */
    if (!e->test) {
        memset(&s.emit, 0, sizeof(s.emit));
        s.emit.kind = LAP_EV_DETECT;
        s.emit.address = e->icao;
        snprintf(s.emit.from, sizeof(s.emit.from), "%s", det_source_name(e->source));
        snprintf(s.emit.text, sizeof(s.emit.text), "%s", e->reason);
        lap_emit(&s.emit);
    }
    (void)d;
    return ok;
}

/* ---- watching ------------------------------------------------------------- */

static void watch_mask(void) {
    const uint32_t m = s.running ? det_seen_mask(s.d) : 0;
    if (m != s.seen_mask) { s.seen_mask = m; lap_seen_watch(m); }
}
static void take_seen(int64_t now) {
    for (int budget = 0; budget < 48 && lap_seen_next(&s.seen) == 1; budget++) {
        const lap_seen_t *x = &s.seen;
        const int64_t at = now - (int64_t)x->age_ms * 1000;
        note_seen(x->source, 1, x->age_ms < 2000);
        if (x->source & (LAP_SEEN_REC | LAP_SEEN_CATCH | LAP_SEEN_PAGER | LAP_SEEN_P25)) {
            det_signal_t g;
            memset(&g, 0, sizeof(g));
            g.source = x->source;
            g.rssi = x->rssi;
            g.a = x->a;
            g.b = x->b;
            g.flag = (x->flags & (LAP_SEEN_F_NEW | LAP_SEEN_F_EMERGENCY)) ? 1 : 0;
            g.distance_x10_km = DET_NO_DISTANCE;
            snprintf(g.text, sizeof(g.text), "%s", x->text);
            feed_signal(&g, at);
            continue;
        }
        det_obs_t o = {.entity = x->entity, .source = x->source, .category = x->category, .section = x->section,
                       .rssi = x->rssi, .validated = x->flags & LAP_SEEN_F_VALIDATED, .flood = x->flags & LAP_SEEN_F_FLOOD,
                       .approaching = x->flags & LAP_SEEN_F_APPROACHING, .band = x->band,
                       .rate_guess = (uint16_t)(x->source == LAP_SEEN_LORA ? x->b : 0), .hits_per_min = x->hits_per_min};
        feed_obs(&o, at);
    }
    s.d->dropped = lap_seen_dropped();
}
/* HOLD: the aircraft keep the rows they had; new ones join at the bottom. */
static void air_keep_order(void) {
    if (!s.hold) {
        s.air_ord_n = 0;
        for (int i = 0; i < s.air_n; i++) s.air_ord[s.air_ord_n++] = s.air[i].icao;
        return;
    }
    static lap_aircraft_t tmp[AIR_MAX];
    bool used[AIR_MAX] = {false};
    int n = 0;
    for (int k = 0; k < s.air_ord_n; k++)
        for (int i = 0; i < s.air_n; i++)
            if (!used[i] && s.air[i].icao == s.air_ord[k]) { tmp[n++] = s.air[i]; used[i] = true; break; }
    for (int i = 0; i < s.air_n; i++) if (!used[i]) tmp[n++] = s.air[i];
    memcpy(s.air, tmp, sizeof(lap_aircraft_t) * (size_t)n);
    s.air_ord_n = 0;
    for (int i = 0; i < n; i++) s.air_ord[s.air_ord_n++] = s.air[i].icao;
}
static void air_poll(int64_t now) {
    if (lap_millis() - s.air_at < 1000) return;
    s.air_at = lap_millis();
    s.air_n = lap_aircraft(s.air, AIR_MAX);
    if (s.air_n < 0) s.air_n = 0;
    air_keep_order();
    if (!det_wants(s.d, DET_ADSB)) return;
    for (int i = 0; i < s.air_n; i++) {
        const lap_aircraft_t *p = &s.air[i];
        if (p->age_ms > 60000) continue;           /* stale aircraft never alert */
        note_seen(DET_ADSB, 1, p->age_ms < 1500);   /* the engine counts each look; fresh when just heard */
        det_air_t a = {.icao = p->icao, .emergency = p->emergency, .category = (int8_t)det_air_category_bit(p->category),
                       .squawk = p->squawk, .altitude_ft = p->has_alt ? p->alt_ft : INT32_MIN,
                       .distance_x10_km = p->range_km >= 0 ? (uint16_t)(p->range_km >= 6553 ? 65534 : p->range_km * 10 + 0.5f) : DET_NO_DISTANCE};
        memcpy(a.callsign, p->callsign, sizeof(a.callsign));
        feed_air(&a, now, p->age_ms);
    }
}
/* Everything a tick does; the screen does it too when there is no service. */
static void pump(void) {
    const int64_t now = now_us();
    lap_time(&s.t);
    s.d->utc = s.t.synced ? s.t.unix : 0;
    rules_poll();
    log_poll();
    if (!s.running) return;
    watch_mask();
    if (lap_millis() - s.lane_ms >= 1000) {     /* listened, whether anything comes or not */
        s.lane_ms = lap_millis();
        for (int i = 0; i < NSRC; i++) if (det_wants(s.d, 1u << i)) lap_lane_look(&s.lane[i], s.lane_ms);
    }
    take_seen(now);
    air_poll(now);
    mesh_poll(now);
    held_poll(now);
}
static void tick(void) { pump(); }
static void stopped(void) { s.ready = false; }
/* Open, it always watches. RUN says whether it goes on once it is closed. */
static void run(bool on) {
    if (on) {
        s.svc = (lap_service_t){tick, stopped, 200};
        if (lap_service_start(&s.svc) != LAP_SVC_OK) snprintf(s.d->error, sizeof(s.d->error), "Background not allowed: watching while open");
    } else if (lap_service_running()) lap_service_stop();
    save();
}

/* ---- OPTIONS -------------------------------------------------------------- */

enum { O_SRC = 100, O_SINK = 200, O_QUIET = 300, O_FROM, O_UNTIL, O_UTC, O_QMESH, O_CHAN = 400, O_RX = 410, O_RELOAD = 500, O_CLEAR, O_TEST, O_DROP, O_SPAN, O_UNITS };
static const char *const SPANS[] = {"15 MIN", "8 HOURS"};
static const char *const UNITS[] = {"MILES", "KM"};
static const char *const CHANS[] = {"1", "2", "3"};
static const lap_opt_t SOURCES[] = {
    {.label = "REMOTE ID", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 0},
    {.label = "SWEEP BLE", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 1},
    {.label = "SWEEP WI-FI", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 2},
    {.label = "DRONE LINK", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 3},
    {.label = "AIRCRAFT", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 4},
    {.label = "DRONE WATCH", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 5},
    {.label = "REC WATCH", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 6},
    {.label = "REC CATCH", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 7},
    {.label = "PAGER", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 8},
    {.label = "P25", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 9},
    {.label = "MESH NODES", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 10},
    {.label = "MESH ALERTS", .kind = LAP_OPT_TOGGLE, .id = O_SRC + 11},
};
static const lap_opt_t SINKS[] = {
    {.label = "BANNER", .kind = LAP_OPT_TOGGLE, .id = O_SINK + 0},
    {.label = "VIBRATE", .kind = LAP_OPT_TOGGLE, .id = O_SINK + 1},
    {.label = "SD LOG", .kind = LAP_OPT_TOGGLE, .id = O_SINK + 2},
    {.label = "SPEECH", .kind = LAP_OPT_TOGGLE, .id = O_SINK + 3},
    {.label = "CHIRP", .kind = LAP_OPT_TOGGLE, .id = O_SINK + 4},
    {.label = "MESH", .kind = LAP_OPT_TOGGLE, .id = O_SINK + 6},
};
static const lap_opt_t QUIET[] = {
    {.label = "QUIET HOURS", .kind = LAP_OPT_TOGGLE, .id = O_QUIET},
    {.label = "QUIET FROM", .kind = LAP_OPT_LEVEL, .id = O_FROM, .lo = 0, .hi = 23, .step = 1, .unit = "local hour"},
    {.label = "QUIET UNTIL", .kind = LAP_OPT_LEVEL, .id = O_UNTIL, .lo = 0, .hi = 23, .step = 1, .unit = "local hour"},
    {.label = "UTC OFFSET", .kind = LAP_OPT_LEVEL, .id = O_UTC, .lo = -12, .hi = 14, .step = 1, .unit = "hours"},
    {.label = "NIGHT MESH", .kind = LAP_OPT_TOGGLE, .id = O_QMESH},
};
static const lap_opt_t MESH[] = {
    {.label = "CHANNEL SLOT", .kind = LAP_OPT_CYCLE, .id = O_CHAN, .names = CHANS, .n = 3},
    {.label = "RECEIVED: BANNER", .kind = LAP_OPT_TOGGLE, .id = O_RX + 0},
    {.label = "RECEIVED: VIBRATE", .kind = LAP_OPT_TOGGLE, .id = O_RX + 1},
    {.label = "RECEIVED: SPEECH", .kind = LAP_OPT_TOGGLE, .id = O_RX + 3},
    {.label = "RECEIVED: CHIRP", .kind = LAP_OPT_TOGGLE, .id = O_RX + 4},
};
static double opt_get(int id);
static void opt_set(int id, double v);
static const lap_opt_list_t SOURCES_LIST = {"SOURCES", SOURCES, 12, NULL, NULL};
static const lap_opt_list_t SINKS_LIST = {"SINKS", SINKS, 6, NULL, NULL};
static const lap_opt_list_t QUIET_LIST = {"QUIET", QUIET, 5, NULL, NULL};
static const lap_opt_list_t MESH_LIST = {"MESH", MESH, 5, NULL, NULL};
static const lap_opt_t ROOT[] = {
    {.label = "SOURCES", .kind = LAP_OPT_MENU, .sub = &SOURCES_LIST},
    {.label = "ALERT BY", .kind = LAP_OPT_MENU, .sub = &SINKS_LIST},
    {.label = "QUIET HOURS", .kind = LAP_OPT_MENU, .sub = &QUIET_LIST},
    {.label = "MESH SHARE", .kind = LAP_OPT_MENU, .sub = &MESH_LIST},
    {.label = "TEST ALERT", .kind = LAP_OPT_ACTION, .id = O_TEST},
    {.label = "HISTORY", .kind = LAP_OPT_CYCLE, .id = O_SPAN, .names = SPANS, .n = 2},
    {.label = "DISTANCES", .kind = LAP_OPT_CYCLE, .id = O_UNITS, .names = UNITS, .n = 2},
    {.label = "RELOAD RULES", .kind = LAP_OPT_ACTION, .id = O_RELOAD},
    {.label = "DROP ALL KEPT VALUES", .kind = LAP_OPT_ACTION, .id = O_DROP, .step = LAP_OPT_ERASES },
    {.label = "CLEAR ALERTS", .kind = LAP_OPT_ACTION, .id = O_CLEAR, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t OPTIONS = {"DETECTOR", ROOT, 10, opt_get, opt_set};
static double opt_get(int id) {
    const det_prefs_t *p = &s.d->prefs;
    if (id >= O_SRC && id < O_SRC + 12) return (s.d->sources >> (id - O_SRC)) & 1;
    if (id >= O_SINK && id < O_SINK + 7) return (s.d->sinks >> (id - O_SINK)) & 1;
    if (id >= O_RX && id < O_RX + 5) return (p->mesh_rx_sinks >> (id - O_RX)) & 1;
    switch (id) {
    case O_QUIET: return p->quiet_on;
    case O_FROM: return p->quiet_start;
    case O_UNTIL: return p->quiet_end;
    case O_UTC: return p->utc_offset;
    case O_QMESH: return p->quiet_mesh;
    case O_CHAN: return p->mesh_chan - 1;
    case O_SPAN: return s.saved.span;
    case O_UNITS: return s.saved.metric;
    default: return 0;
    }
}
static void opt_set(int id, double v) {
    if (id == O_CHAN || (id >= O_SINK && id < O_SINK + 7 && (1u << (id - O_SINK)) == DET_MESH))
        memset(&s.held, 0, sizeof(s.held));
    det_prefs_t p = s.d->prefs;
    const bool on = v != 0;
    if (id >= O_SRC && id < O_SRC + 12) { const uint16_t b = (uint16_t)(1u << (id - O_SRC)); s.d->sources = on ? s.d->sources | b : s.d->sources & ~b; }
    else if (id >= O_SINK && id < O_SINK + 7) { const uint8_t b = (uint8_t)(1u << (id - O_SINK)); s.d->sinks = on ? s.d->sinks | b : s.d->sinks & ~b; }
    else if (id >= O_RX && id < O_RX + 5) { const uint8_t b = (uint8_t)(1u << (id - O_RX)); p.mesh_rx_sinks = on ? p.mesh_rx_sinks | b : p.mesh_rx_sinks & ~b; }
    else switch (id) {
    case O_QUIET: p.quiet_on = on; break;
    case O_FROM: p.quiet_start = (int8_t)v; break;
    case O_UNTIL: p.quiet_end = (int8_t)v; break;
    case O_UTC: p.utc_offset = (int8_t)v; break;
    case O_QMESH: p.quiet_mesh = on; break;
    case O_CHAN: p.mesh_chan = (uint8_t)((int)v + 1); break;
    case O_RELOAD: reload(); return;
    case O_TEST: det_test(s.d, now_us()); return;
    case O_SPAN: s.saved.span = (uint8_t)on; break;
    case O_UNITS: s.saved.metric = on; break;
    case O_DROP:
        for (unsigned i = 0; i < s.d->n_rules; i++) det_tuned_drop(&s.tuned, s.d, i);
        s.trying = false; s.tuned_write = true; make_dirs();
        return;
    case O_CLEAR:
        s.d->history_n = 0; s.pick = s.first = 0;
        for (int i = 0; i < NSRC; i++) { s.src[i].hits = s.src[i].hit_ms = 0; s.src[i].emerg = false; }
        memset(s.rule_hits, 0, sizeof(s.rule_hits));
        memset(s.hit, 0, sizeof(s.hit));
        memset(s.hb_hit, 0, sizeof(s.hb_hit));
        memset(s.hb_flag, 0, sizeof(s.hb_flag));
        return;
    default: return;
    }
    det_prefs_set(s.d, &p);
    save();
}

/* ---- screen --------------------------------------------------------------- */

/* Each source: its name, a short tag and the hue of its family. Drones are
   magenta, the BLE/Wi-Fi sweep cyan, aircraft blue, REC green, the pager and
   P25 yellow, the mesh white; red is kept for emergencies. */
typedef struct { const char *name, *tag; uint8_t hue; const char *art[3]; } src_look_t;
static const src_look_t LOOK[NSRC] = {
    {"REMOTE ID", "RID", LAP_MAGENTA, {"x-.-x", " |o| ", "x-'-x"}},
    {"SWEEP BLE", "BLE", LAP_CYAN, {" .-. ", "(|o|)", " '-' "}},
    {"SWEEP WIFI", "WIFI", LAP_CYAN, {".---.", " .-. ", "  o  "}},
    {"DRONE LINK", "LORA", LAP_MAGENTA, {"/\\/\\/", "\\/\\/\\", " -o- "}},
    {"AIRCRAFT", "ADSB", LAP_BLUE, {"  |  ", "--o--", " -'- "}},
    {"DRONE WATCH", "DRNW", LAP_MAGENTA, {".-=-.", "(-o-)", "'-=-'"}},
    {"REC WATCH", "REC", LAP_GREEN, {".---.", "|o-o|", "'---'"}},
    {"REC CATCH", "CTCH", LAP_GREEN, {"  |  ", "  | .", "  '-o"}},
    {"PAGER", "PAGE", LAP_YELLOW, {".---.", "|===|", "'-o-'"}},
    {"P25", "P25", LAP_YELLOW, {" |   ", "[=o=]", "[###]"}},
    {"MESH NODES", "NODE", LAP_WHITE, {"o---o", " \\ / ", "  o  "}},
    {"MESH ALERTS", "ALRT", LAP_WHITE, {"  .  ", " /!\\ ", "/_o_\\"}},
};

static uint8_t event_hue(const det_event_t *e) {
    static const uint8_t cats[] = {LAP_YELLOW, LAP_MAGENTA, LAP_CYAN, LAP_GREEN, LAP_RED};
    if (e->test) return LAP_WHITE;
    if (det_emergency(e)) return LAP_RED | LAP_BRIGHT;
    if ((e->source & (DET_BLE | DET_WIFI)) && e->category < 5) return cats[e->category] | LAP_BRIGHT;   /* SWEEP's own */
    const int i = src_index(e->source);
    return (uint8_t)((i >= 0 ? LOOK[i].hue : LAP_CYAN) | LAP_BRIGHT);
}
/* Brightness is age: a fresh alert in its own bright hue, the last ten
   minutes in the plain hue, anything older faint. */
static uint8_t aged(uint8_t hue, int64_t at) {
    const int64_t a = (now_us() - at) / 1000000;
    if (a < 60) return A(hue | LAP_BRIGHT);
    if (a < 600) return A(hue & 7);
    return LAP_UI_FAINT;
}
static void age_text(int64_t at, char *out, size_t cap) {
    const int64_t a = (now_us() - at) / 1000000;
    if (a < 60) snprintf(out, cap, "%lds", (long)(a < 0 ? 0 : a));
    else if (a < 3600) snprintf(out, cap, "%ldm", (long)(a / 60));
    else snprintf(out, cap, "%ldh", (long)(a / 3600));
}
static void count_text(char *out, size_t cap, uint32_t v) {
    if (v < 10000) snprintf(out, cap, "%lu", (unsigned long)v);
    else if (v < 1000000) snprintf(out, cap, "%luk", (unsigned long)(v / 1000));
    else snprintf(out, cap, "%luM", (unsigned long)(v / 1000000));
}
static void clip(int x, int y, int w, const char *t, uint8_t attr) {
    char b[128];
    if (w <= 0) return;
    snprintf(b, sizeof(b), "%.*s", w < 127 ? w : 127, t);
    lap_put_str(x, y, b, attr);
}
/* "== TITLE ======================= right" across w. */
static void rule(int x, int y, int w, const char *title, const char *right, uint8_t hue) {
    if (w < 8) return;
    lap_hline(x, y, w, '=', LAP_UI_FRAME);
    char t[64];
    snprintf(t, sizeof(t), " %s ", title);
    lap_put_str(x + 2, y, t, A(hue));
    if (right && right[0]) {
        const int left_end = x + 2 + (int)strlen(t);
        snprintf(t, sizeof(t), " %s ", right);
        const int n = (int)strlen(t);
        const int right_x = lap_text_right(x + w, y, 1) - 1 - n;
        if (right_x > left_end) lap_put_str(right_x, y, t, LAP_UI_DIM);
    }
}
/* A label in DIM and its value in attr, from x; returns where the next one goes. */
static int stat(int x, int y, int end, const char *label, const char *value, uint8_t attr) {
    const int need = (int)strlen(label) + 1 + (int)strlen(value);
    if (x + need > end) return end;
    lap_put_str(x, y, label, LAP_UI_DIM);
    lap_put_str(x + (int)strlen(label) + 1, y, value, attr);
    return x + need + 2;
}
static int rules_on(void) {
    int n = 0;
    for (unsigned r = 0; r < s.d->n_rules; r++) n += s.d->rules[r].enabled;
    return n;
}
static bool watched(int i) { return ((s.d->sources >> i) & 1) && det_wants(s.d, 1u << i); }

/* ---- sources over time ---- */

static int src_rows(void) { int n = 0; for (int i = 0; i < NSRC; i++) n += watched(i); return n; }
/* The lamp of a source: white for two seconds after a real sighting, amber
   or red for a minute after a match. */
static uint8_t lamp(int i) {
    const uint32_t now = lap_millis();
    if (s.src[i].hit_ms && now - s.src[i].hit_ms < 60000) return s.src[i].emerg ? LAP_UI_ALARM : LAP_UI_VALUE;
    if (s.src[i].seen_ms && now - s.src[i].seen_ms < 2000) return LAP_UI_TEXT;
    return A(LOOK[i].hue | LAP_BRIGHT);
}
/* A lane a source: dots listened, marks heard, '!' a rule matched. */
static void draw_lanes(int x, int y, int w, int h) {
    char t[96], n[12];
    snprintf(t, sizeof(t), "%d of %d watched", src_rows(), NSRC);
    rule(x, y, w, "SOURCES", t, LAP_UI_TEXT);
    const uint32_t now = lap_millis();
    const int lx = x + 20, lw = w - 21, last = y + h;
    int row = y + 1;
    for (int i = 0; i < NSRC && row < last; i++) {
        if (!watched(i)) continue;
        lap_put_cell(x + 1, row, 'o', lamp(i));
        clip(x + 3, row, 11, LOOK[i].name, LAP_UI_TEXT);
        count_text(n, sizeof(n), s.src[i].seen);
        clip(x + 14 + 5 - (int)strlen(n), row, 5, n, s.src[i].seen ? LAP_UI_LIVE : LAP_UI_FAINT);
        lap_lane_draw(&s.lane[i], lx, row, lw, now, s.saved.span, A(LOOK[i].hue | LAP_BRIGHT));
        lap_lane_mark(&s.hit[i], lx, row, lw, now, s.saved.span, '!', s.src[i].emerg ? LAP_UI_ALARM : LAP_UI_VALUE);
        row++;
    }
    if (row < last) lap_lane_axis(lx, row++, lw, s.saved.span, LAP_UI_FAINT);
    if (row < last && src_rows() < NSRC) {
        size_t k = (size_t)snprintf(t, sizeof(t), "no rule on:");
        for (int i = 0; i < NSRC && k + 14 < sizeof(t); i++)
            if (!watched(i)) k += (size_t)snprintf(t + k, sizeof(t) - k, " %s", LOOK[i].tag);
        clip(x + 1, row, w - 2, t, LAP_UI_FAINT);
    }
}
/* A square has no rows for lanes: the counts, two sources a row. */
static int draw_sources_small(int x, int y, int w) {
    char t[32];
    snprintf(t, sizeof(t), "%d of %d watched", src_rows(), NSRC);
    rule(x, y, w, "SOURCES", t, LAP_UI_TEXT);
    const int cw = w / 2;
    int k = 0;
    for (int i = 0; i < NSRC; i++) {
        if (!watched(i)) continue;
        const int cx = x + k % 2 * cw, cy = y + 1 + k / 2;
        k++;
        lap_put_cell(cx + 1, cy, 'o', lamp(i));
        clip(cx + 3, cy, 12, LOOK[i].name, LAP_UI_TEXT);
        if (s.src[i].seen) count_text(t, sizeof(t), s.src[i].seen); else snprintf(t, sizeof(t), "--");
        clip(cx + 15, cy, cw - 16, t, s.src[i].seen ? LAP_UI_LIVE : LAP_UI_FAINT);
    }
    return 1 + (k + 1) / 2;
}

/* ---- NOW: what was seen, and why it did or did not match ---- */

static const char *rule_name(int r) {
    return r == DET_RULES ? "drone-link-nearby" : r == DET_RULES + 1 ? "mesh-alert" : r >= 0 ? s.d->rules[r].id : "";
}
static void km10_text(char *o, size_t cap, uint16_t km10) {
    const float v = km10 / 10.0f * (s.saved.metric ? 1 : 0.621371f);
    snprintf(o, cap, v < 10 ? "%.1f %s" : "%.0f %s", (double)v, s.saved.metric ? "km" : "mi");
}
/* What it is, which one, and its figure. */
static void thing_text(const det_thing_t *t, char *kind, size_t kc, char *who, size_t wc, char *fig, size_t fc) {
    const int i = src_index(t->source);
    snprintf(kind, kc, "%s", i >= 0 ? LOOK[i].name : "?");
    who[0] = fig[0] = 0;
    if (t->kind == DET_THING_AIR) {
        const det_air_t *a = &t->u.air;
        if (a->callsign[0]) snprintf(who, wc, "%s", a->callsign); else snprintf(who, wc, "%06lX", (unsigned long)(a->icao & 0xFFFFFF));
        if (a->distance_x10_km != DET_NO_DISTANCE) km10_text(fig, fc, a->distance_x10_km);
        else if (a->altitude_ft != INT32_MIN) snprintf(fig, fc, "%ld ft", (long)a->altitude_ft);
        return;
    }
    if (t->kind == DET_THING_SIGNAL) {
        const det_signal_t *g = &t->u.sig;
        switch (t->source) {
        case DET_POCSAG: snprintf(who, wc, "cap %lu", (unsigned long)g->a); break;
        case DET_P25: snprintf(who, wc, "TG %lu unit %lu", (unsigned long)g->a, (unsigned long)g->b); break;
        case DET_REC: case DET_CATCH: snprintf(who, wc, "%lu.%03lu MHz %.10s", (unsigned long)(g->a / 1000000), (unsigned long)(g->a / 1000 % 1000), g->text); break;
        case DET_MESH_PEER: snprintf(who, wc, "%.16s %s", g->name[0] ? g->name : "node", g->kind ? "lost" : "new"); break;
        default: snprintf(who, wc, "%s", g->text);
        }
        if (g->rssi && g->rssi != INT8_MIN) snprintf(fig, fc, "%d dBm", g->rssi);
        return;
    }
    const det_obs_t *o = &t->u.obs;
    if (o->category < DET_CATS && (t->source & (DET_BLE | DET_WIFI))) snprintf(kind, kc, "%s", det_category_name(o->category));
    if (t->source == DET_LORA) snprintf(who, wc, "%u MHz", o->band);
    else snprintf(who, wc, "%s #%04lX", LOOK[i < 0 ? 0 : i].tag, (unsigned long)((t->entity ^ (t->entity >> 16) ^ (t->entity >> 32)) & 0xFFFF));
    if (o->rssi && o->rssi != INT8_MIN) snprintf(fig, fc, "%d %s", o->rssi, t->source == DET_DRONE_WATCH && !o->validated ? "dB" : "dBm");
}
static uint8_t thing_hue(const det_thing_t *t) {
    static const uint8_t cats[] = {LAP_YELLOW, LAP_MAGENTA, LAP_CYAN, LAP_GREEN, LAP_RED};
    if (t->kind == DET_THING_AIR && det_air_alarm(t->u.air.squawk, t->u.air.emergency)) return LAP_RED | LAP_BRIGHT;
    if (t->kind == DET_THING_OBS && (t->source & (DET_BLE | DET_WIFI)) && t->u.obs.category < 5) return cats[t->u.obs.category] | LAP_BRIGHT;
    const int i = src_index(t->source);
    return (uint8_t)((i >= 0 ? LOOK[i].hue : LAP_CYAN) | LAP_BRIGHT);
}
/* What one rule made of it, in words; the colour says how near it was. */
static uint8_t verdict(const det_thing_t *t, int r, uint32_t why, bool brief, bool judged, char *o, size_t cap) {
    if (r < 0) { snprintf(o, cap, "no rule takes this source"); return LAP_UI_FAINT; }
    const bool on = r >= (int)s.d->n_rules || s.d->rules[r].enabled;
    if (why) {
        int more = -1;
        for (uint32_t v = why; v; v &= v - 1) more++;
        (brief ? det_why_brief : det_why_text)(s.d, (unsigned)r, t, why, s.saved.metric, o, cap);
        const size_t n = strlen(o);
        if (more) snprintf(o + n, cap - n, " (+%d)", more);
        if (!on && !judged) { const size_t k = strlen(o); snprintf(o + k, cap - k, ", off"); }
        return more || !on ? LAP_UI_DIM : LAP_UI_VALUE;
    }
    if (!on) { snprintf(o, cap, judged ? "would take it" : "is off, fits"); return LAP_UI_WARN; }
    const unsigned wait = det_wait_s(s.d, (unsigned)r, t, now_us());
    if (t->raised) {
        char age[8];
        age_text(t->raised, age, sizeof(age));
        if (wait && !brief) snprintf(o, cap, "alert %s ago, next in %us", age, wait); else snprintf(o, cap, "alert %s ago", age);
        return LAP_UI_LIVE;
    }
    if (wait) { snprintf(o, cap, brief ? "held for %us" : "takes it, held for %us", wait); return A(LAP_CYAN | LAP_BRIGHT); }
    snprintf(o, cap, "takes it");
    return LAP_UI_LIVE;
}
static void order_things(void) {
    if (s.hold && s.things_n) return;
    s.things_n = det_things_order(s.things, s.order);
    if (s.view == VIEW_NOW && s.pick > 0)               /* the picked one is followed as others come in above */
        for (int i = 0; i < s.things_n; i++) if (s.things->t[s.order[i]].entity == s.pick_entity) { s.pick = i; break; }
    if (s.view == VIEW_NOW && s.pick >= s.things_n) s.pick = s.things_n ? s.things_n - 1 : 0;
}
static const det_thing_t *picked(void) { return s.view == VIEW_NOW && s.pick < s.things_n ? &s.things->t[s.order[s.pick]] : NULL; }
/* The things in `at` over time, each in its own colour, and the value a rule
   asks for as a dotted line: how often, and by how much, it was past it. */
static bool draw_trails(int x, int y, int w, int h, const uint8_t *at, int n, int kind, int wants) {
    static lap_plot_t P;
    char t[48], hi_t[12], lo_t[12];
    int lo = 0, hi = 0, a, b, drawn = 0;
    uint32_t secs = 0;
    const uint32_t now = lap_millis();
    const bool km = kind == DET_TUNE_KM, line = kind == DET_TUNE_DBM ? wants > DET_ANY_DBM : km && wants > 0;
    if (h < 6) return false;
    for (int i = 0; i < n; i++) {
        const lap_trail_t *l = &s.trails[at[i]];
        if ((s.things->t[at[i]].kind == DET_THING_AIR) != km || !lap_trail_ends(l, &a, &b)) continue;
        if (!drawn || a < lo) lo = a;
        if (!drawn || b > hi) hi = b;
        if (lap_trail_secs(l, now) > secs) secs = lap_trail_secs(l, now);
        drawn++;
    }
    if (!drawn || secs < 5) return false;
    if (km) wants *= -10;
    if (line) { if (wants < lo) lo = wants; if (wants > hi) hi = wants; }
    if (km) { hi = 0; lo -= 5; } else { hi += 4; lo -= 4; }
    if (h > 20) h = 20;
    if (secs < 30) secs = 30;
    if (secs < 600) snprintf(t, sizeof(t), "last %u:%02u", (unsigned)(secs / 60), (unsigned)(secs % 60));
    else if (secs < 36000) snprintf(t, sizeof(t), "last %u min", (unsigned)(secs / 60));
    else snprintf(t, sizeof(t), "last %u h", (unsigned)(secs / 3600));
    rule(x, y, w, km ? "HOW FAR" : "HOW LOUD", t, LAP_UI_TEXT);
    if (km) { snprintf(hi_t, sizeof(hi_t), "here"); km10_text(lo_t, sizeof(lo_t), (uint16_t)-lo); }
    else { snprintf(hi_t, sizeof(hi_t), "%d", hi); snprintf(lo_t, sizeof(lo_t), "%d", lo); }
    if (!lap_plot_begin(&P, x + 8, y + 1, w - 9, h - 1, -(float)secs, 0, (float)lo, (float)hi)) return false;
    if (line) lap_plot_line(&P, -(float)secs, (float)wants, 0, (float)wants, 3, LAP_UI_VALUE);
    for (int i = n - 1; i >= 0; i--)
        if ((s.things->t[at[i]].kind == DET_THING_AIR) == km) lap_trail_draw(&P, &s.trails[at[i]], now, 60000, A(thing_hue(&s.things->t[at[i]])));
    lap_plot_flush(&P);
    clip(x + 7 - (int)strlen(hi_t), y + 1, 7, hi_t, LAP_UI_DIM);
    clip(x + 7 - (int)strlen(lo_t), y + h - 1, 7, lo_t, LAP_UI_DIM);
    if (line) {
        const int ry = y + 1 + (int)((float)(hi - wants) / (float)(hi - lo) * (float)(h - 1));
        if (km) km10_text(t, sizeof(t), (uint16_t)-wants); else snprintf(t, sizeof(t), "%d", wants);
        if (ry > y + 1 && ry < y + h - 1) clip(x + 7 - (int)strlen(t), ry, 7, t, LAP_UI_VALUE);
    }
    return true;
}
/* The picked thing against every rule for its source. */
static void draw_judged(int x, int y, int w, int h, const det_thing_t *t) {
    char kind[16], who[72], fig[16], a[8], b[8], l[128], v[80];
    thing_text(t, kind, sizeof(kind), who, sizeof(who), fig, sizeof(fig));
    snprintf(l, sizeof(l), "%s %.20s", kind, who);
    lap_box(x, y, w, h, l, A(thing_hue(t)));
    age_text(t->first, a, sizeof(a));
    age_text(t->at, b, sizeof(b));
    int n = snprintf(l, sizeof(l), "%lu times, first %s, last %s ago", (unsigned long)t->count, a, b);
    if (t->best != -128 && n + 20 < w) snprintf(l + n, sizeof(l) - (size_t)n, ", best %d dBm", t->best);
    clip(x + 1, y + 1, w - 2, l, LAP_UI_DIM);
    int rows = 0, row = y + 2, left = 0;
    const int nw = w >= 60 ? 24 : 20;
    for (unsigned r = 0; r < s.d->n_rules; r++) {
        const uint32_t why = det_why(s.d, r, t);
        if (why & DET_NO_SOURCE) continue;
        if (++rows > h - 3) { left++; continue; }
        const uint8_t ink = verdict(t, (int)r, why, w < 60, true, v, sizeof(v));
        const bool on = s.d->rules[r].enabled;
        lap_put_str(x + 1, row, on ? "[x]" : "[ ]", on ? LAP_UI_LIVE : LAP_UI_FAINT);
        clip(x + 5, row, nw, s.d->rules[r].id, on ? LAP_UI_TEXT : LAP_UI_DIM);
        clip(x + 6 + nw, row, w - 7 - nw, v, ink);
        row++;
    }
    if (left) { snprintf(v, sizeof(v), " +%d rules ", left); clip(x + w - 2 - (int)strlen(v), y + h - 1, (int)strlen(v), v, LAP_UI_DIM); }
    if (!rows) clip(x + 1, row, w - 2, t->source == DET_DRONE_WATCH || t->source == DET_MESH_ALERT ? "The app's own rule takes it." : "No rule names this source.", LAP_UI_DIM);
    uint32_t why;
    const uint8_t me = (uint8_t)(t - s.things->t);
    const int near = det_nearest(s.d, t, &why), kind_of = t->kind == DET_THING_AIR ? DET_TUNE_KM : DET_TUNE_DBM;
    const bool same = near >= 0 && near < (int)s.d->n_rules && det_tune_kind(&s.d->rules[near]) == kind_of;
    if (!rows) row++;
    draw_trails(x + 1, row, w - 2, y + h - 1 - row, &me, 1, kind_of, same ? det_tune_get(&s.d->rules[near]) : kind_of == DET_TUNE_KM ? 0 : DET_ANY_DBM);
}
static void draw_now(int x, int y, int w, int h) {
    char t[128], kind[16], who[72], fig[16], age[8];
    order_things();
    if (s.things_n) snprintf(t, sizeof(t), "%d things, newest first", s.things_n); else snprintf(t, sizeof(t), "%d rules on", rules_on());
    rule(x, y, w, "SEEN", t, LAP_UI_TEXT);
    y++; h--;
    s.list_x = x; s.list_w = w; s.list_y = y; s.list_rows = 0;
    if (!s.things_n) { clip(x + 1, y + 1, w - 2, "Nothing heard yet.", LAP_UI_DIM); return; }
    const bool wide = w >= 70;
    const int each = wide ? 1 : 2, left = h - s.things_n * 2;
    const int box = wide || h < 18 ? 0 : h < 34 ? 7 : left > 20 ? 20 : left > 13 ? left : 13;     /* wide: it stands under the lanes */
    const int rows = (h - box) / each;
    if (s.pick < s.first) s.first = s.pick;
    if (s.pick >= s.first + rows) s.first = s.pick - rows + 1;
    s.list_rows = rows * each;
    s.item_rows = each;
    for (int k = 0; k < rows && s.first + k < s.things_n; k++) {
        const int i = s.first + k, ry = y + k * each;
        const det_thing_t *o = &s.things->t[s.order[i]];
        uint32_t why;
        const int r = det_nearest(s.d, o, &why);
        const uint8_t hue = thing_hue(o), ink = aged(hue, o->at);
        thing_text(o, kind, sizeof(kind), who, sizeof(who), fig, sizeof(fig));
        age_text(o->at, age, sizeof(age));
        lap_put_cell(x, ry, i == s.pick ? '>' : ' ', LAP_UI_VALUE);
        clip(x + 1, ry, 4, age, LAP_UI_DIM);
        clip(x + 5, ry, 11, kind, ink);
        const uint8_t v = verdict(o, r, why, true, false, t, sizeof(t));
        const int name = (int)strlen(rule_name(r));
        if (wide) {
            const int f = x + (w >= 90 ? 46 : 35), l = (int)strlen(fig);    /* the figure ends here, the rule starts after */
            clip(x + 16, ry, f - l - x - 17, who, LAP_UI_TEXT);
            clip(f - l, ry, l, fig, LAP_UI_TEXT);
            clip(f + 1, ry, x + w - f - 1, rule_name(r), LAP_UI_DIM);
            clip(f + 2 + name, ry, x + w - f - 2 - name, t, v);
        } else {
            clip(x + 17, ry, w - 18 - (int)strlen(fig) - 1, who, LAP_UI_TEXT);
            clip(x + w - 1 - (int)strlen(fig), ry, 10, fig, LAP_UI_TEXT);
            clip(x + 5, ry + 1, w - 6, rule_name(r), LAP_UI_DIM);
            clip(x + 5 + name + (name > 0), ry + 1, w - 7 - name, t, v);
        }
    }
    if (box && picked()) draw_judged(x, y + h - box, w, box, picked());
}

static const struct { uint8_t bit; const char *name; } SINK_CHIPS[] = {
    {DET_BANNER, "BANNER"}, {DET_TONE, "CHIRP"}, {DET_VIBRATE, "VIBRATE"},
    {DET_TTS, "SPEECH"}, {DET_SD, "SD"}, {DET_MESH, "MESH"},
};
static void draw_alerts(int x, int y, int w, int h) {
    const det_t *d = s.d;
    char t[128], u[96];
    snprintf(u, sizeof(u), d->history_n ? "%u, newest first" : "", d->history_n);
    rule(x, y, w, "ALERTS", u, LAP_UI_TEXT);
    y++; h--;
    s.list_x = x; s.list_w = w; s.list_y = y; s.list_rows = 0;
    if (!d->history_n) { clip(x + 1, y + 1, w - 2, "No alert yet. NOW has what was seen and why it did not match.", LAP_UI_DIM); return; }
    s.item_rows = 1;
    const bool split = h >= 12;
    const int rows = split ? h - 7 : h;
    /* keep the picked alert where it was: below the newest, or held */
    if (s.anchor_ok && (s.hold || s.pick > 0)) {
        for (int i = 0; i < (int)d->history_n; i++)
            if (d->history[i].at == s.anchor_at && d->history[i].source == s.anchor_src) {
                s.first += i - s.pick;
                if (s.first < 0) s.first = 0;
                s.pick = i;
                break;
            }
    }
    if (s.pick >= (int)d->history_n) s.pick = (int)d->history_n - 1;
    if (s.pick < s.first) s.first = s.pick;
    if (s.pick >= s.first + rows) s.first = s.pick - rows + 1;
    s.list_rows = rows;
    s.anchor_at = d->history[s.pick].at;
    s.anchor_src = d->history[s.pick].source;
    s.anchor_ok = true;
    if (s.first > 0 && (s.hold || s.pick > 0)) {
        char up[24];
        snprintf(up, sizeof(up), " %d newer ^ ", s.first);
        clip(x + w - 1 - (int)strlen(up), y - 1, (int)strlen(up), up, LAP_ATTR(LAP_BLACK, LAP_YELLOW));
    }
    for (int r = 0; r < rows && s.first + r < (int)d->history_n; r++) {
        const int i = s.first + r;
        const det_event_t *e = &d->history[i];
        char age[8];
        age_text(e->at, age, sizeof(age));
        det_describe(e, t, sizeof(t));
        const uint8_t hue = event_hue(e), ink = aged(hue, e->at);
        const int si = src_index(e->source);
        lap_put_cell(x, y + r, i == s.pick ? '>' : ' ', A(hue));
        clip(x + 1, y + r, 4, age, ink == LAP_UI_FAINT ? LAP_UI_FAINT : LAP_UI_DIM);
        clip(x + 6, y + r, 4, e->test ? "" : si >= 0 ? LOOK[si].tag : "?", ink);
        clip(x + 11, y + r, w - 12, t, i == s.pick ? A(hue) : ink == LAP_UI_FAINT ? LAP_UI_FAINT : LAP_UI_TEXT);
    }
    if (!split) return;
    const det_event_t *e = &d->history[s.pick];
    const int by = y + rows;
    lap_box(x, by, w, 7, det_label(e), A(event_hue(e)));
    det_describe(e, t, sizeof(t));
    clip(x + 1, by + 1, w - 2, t, LAP_UI_TEXT);
    /* Where it went: delivered green, failed red, held back amber, not asked faint. */
    int cx = x + 1;
    for (unsigned k = 0; k < sizeof(SINK_CHIPS) / sizeof(*SINK_CHIPS) && cx < x + w - 2; k++) {
        const uint8_t b = SINK_CHIPS[k].bit;
        const uint8_t at = e->failed & b ? LAP_UI_ALARM : e->delivered & b ? LAP_UI_LIVE
                         : e->selected & b ? LAP_UI_WARN : LAP_UI_FAINT;
        snprintf(u, sizeof(u), "%s%s", (e->delivered | e->failed) & b ? "+" : e->selected & b ? "~" : "", SINK_CHIPS[k].name);
        clip(cx, by + 2, x + w - 1 - cx, u, at);
        cx += (int)strlen(u) + 1;
    }
    snprintf(u, sizeof(u), "%s%s%s", e->quiet ? "quiet hours held some back  " : "",
             e->mesh_note ? "mesh " : "", e->mesh_note ? det_note_name(e->mesh_note) : "");
    clip(x + 1, by + 3, w - 2, u, LAP_UI_DIM);
    if (e->source == DET_MESH_ALERT && e->distance_x10_km != DET_NO_DISTANCE) {
        char far[16];
        km10_text(far, sizeof(far), e->distance_x10_km);
        snprintf(u, sizeof(u), "from %.16s, %s %s", e->name[0] ? e->name : e->origin, far, compass(e->bearing));
        clip(x + 1, by + 4, w - 2, u, LAP_UI_VALUE);
    } else if (e->coalesced) {
        snprintf(u, sizeof(u), "+%u more held by cooldowns", (unsigned)e->coalesced);
        clip(x + 1, by + 4, w - 2, u, LAP_UI_VALUE);
    }
    size_t n = (size_t)snprintf(t, sizeof(t), "rule ");
    for (unsigned r = 0; r < d->n_rules && r < 64 && n + 2 < sizeof(t); r++)
        if ((e->rules >> r) & 1) n += (size_t)snprintf(t + n, sizeof(t) - n, "%s%s", n > 5 ? ", " : "", d->rules[r].id);
    if (n > 5) clip(x + 1, by + 5, w - 2, t, LAP_UI_FAINT);
}

static void draw_air(int x, int y, int w, int h) {
    char t[64];
    snprintf(t, sizeof(t), s.air_n ? "%d heard" : "", s.air_n);
    rule(x, y, w, "AIRCRAFT", t, A(LAP_BLUE | LAP_BRIGHT));
    y++; h--;
    s.list_x = x; s.list_w = w; s.list_y = y; s.list_rows = 0;
    if (!s.air_n) {
        clip(x + 1, y + 1, w - 2, "No aircraft heard.", LAP_UI_TEXT);
        clip(x + 1, y + 2, w - 2, "The ADS-B app does the receiving.", LAP_UI_DIM);
        return;
    }
    const bool wide = w >= 60;
    const int mw = wide ? 20 : 12;              /* the altitude ladder, 0 to 45,000 ft */
    lap_put_str(x + 1, y, "CALL", LAP_UI_FAINT);
    lap_put_str(x + 10, y, "SQK", LAP_UI_FAINT);
    lap_put_str(x + 15, y, "ALTITUDE", LAP_UI_FAINT);
    lap_put_str(x + 16 + mw, y, "   FT", LAP_UI_FAINT);
    lap_put_str(x + 22 + mw, y, s.saved.metric ? "   KM" : "   MI", LAP_UI_FAINT);
    lap_put_str(x + 28 + mw, y, "RULE", LAP_UI_FAINT);
    s.list_y = y + 1; s.list_rows = h - 1;
    for (int i = 0; i < s.air_n && i < h - 1; i++) {
        const lap_aircraft_t *p = &s.air[i];
        const int ry = y + 1 + i;
        det_air_t a = {.icao = p->icao, .emergency = p->emergency, .category = (int8_t)det_air_category_bit(p->category),
                       .squawk = p->squawk, .altitude_ft = p->has_alt ? p->alt_ft : INT32_MIN,
                       .distance_x10_km = p->range_km >= 0 ? (uint16_t)(p->range_km * 10 + 0.5f) : DET_NO_DISTANCE};
        memcpy(a.callsign, p->callsign, sizeof(a.callsign));
        char ids[64] = "";
        size_t n = 0;
        for (unsigned r = 0; r < s.d->n_rules && n + 2 < sizeof(ids); r++)
            if (s.d->rules[r].enabled && s.d->rules[r].sources == DET_ADSB && det_air_match(&s.d->rules[r], &a))
                n += (size_t)snprintf(ids + n, sizeof(ids) - n, "%s%s", n ? "," : "", s.d->rules[r].id);
        const bool alarm = det_air_alarm(a.squawk, a.emergency);
        const bool old = p->age_ms > 60000;
        const uint8_t name_ink = alarm ? LAP_UI_ALARM : old ? LAP_UI_FAINT : ids[0] ? A(LAP_BLUE | LAP_BRIGHT) : LAP_UI_TEXT;
        lap_put_cell(x, ry, alarm ? '!' : ids[0] ? '*' : ' ', alarm ? LAP_UI_ALARM : LAP_UI_VALUE);
        if (p->callsign[0]) snprintf(t, sizeof(t), "%.8s", p->callsign);
        else snprintf(t, sizeof(t), "%06lX", (unsigned long)(p->icao & 0xFFFFFF));
        clip(x + 1, ry, 8, t, name_ink);
        if (p->squawk) { snprintf(t, sizeof(t), "%04u", (unsigned)p->squawk); clip(x + 10, ry, 4, t, alarm ? LAP_UI_ALARM : LAP_UI_DIM); }
        else lap_put_str(x + 10, ry, "----", LAP_UI_FAINT);
        /* [=====------] coloured by height: low green, middle cyan, high blue. */
        lap_put_cell(x + 15, ry, '[', LAP_UI_FAINT);
        lap_put_cell(x + 16 + mw - 2, ry, ']', LAP_UI_FAINT);
        const int lit = p->has_alt ? (int)((p->alt_ft < 0 ? 0 : p->alt_ft > 45000 ? 45000 : p->alt_ft) * (mw - 2) / 45000.0f + 0.5f) : 0;
        const uint8_t band = !p->has_alt ? LAP_UI_FAINT : p->alt_ft < 10000 ? A(LAP_GREEN | LAP_BRIGHT)
                           : p->alt_ft < 25000 ? A(LAP_CYAN | LAP_BRIGHT) : A(LAP_BLUE | LAP_BRIGHT);
        for (int k = 0; k < mw - 2; k++)
            lap_put_cell(x + 16 + k, ry, k < lit ? '=' : '-', k < lit ? (old ? LAP_UI_FAINT : band) : LAP_UI_FAINT);
        if (p->has_alt) { snprintf(t, sizeof(t), "%5ld", (long)p->alt_ft); clip(x + 16 + mw, ry, 5, t, old ? LAP_UI_FAINT : LAP_UI_DIM); }
        else lap_put_str(x + 16 + mw, ry, "   --", LAP_UI_FAINT);
        if (p->range_km >= 0) { snprintf(t, sizeof(t), "%5.1f", (double)(p->range_km * (s.saved.metric ? 1 : 0.621371f))); clip(x + 22 + mw, ry, 5, t, LAP_UI_DIM); }
        else lap_put_str(x + 22 + mw, ry, "   --", LAP_UI_FAINT);
        clip(x + 28 + mw, ry, w - 29 - mw, ids, alarm ? LAP_UI_ALARM : LAP_UI_VALUE);
    }
}
static bool drafting(void) { return s.trying && s.try_rule == s.pick; }
/* A rule's threshold over what was seen: each thing that fits the rule
   otherwise, at its strongest (nearest, lowest), and what the value takes. */
static void draw_try(int x, int y, int w, int r) {
    const det_rule_t *k = &s.d->rules[r];
    const int kind = det_tune_kind(k), now = drafting() ? s.try_v : det_tune_get(k);
    int all, lo, hi, step;
    char t[96], u[24];
    const int n = det_try(s.d, (unsigned)r, now, s.things, &all);
    s.scale_w = 0;
    if (kind == DET_TUNE_NONE) {
        snprintf(t, sizeof(t), "takes %d of the %d seen that it listens to", n, s.from_n);
        clip(x, y, w, t, n ? LAP_UI_LIVE : LAP_UI_DIM);
        return;
    }
    det_tune_range(kind, &lo, &hi, &step);
    s.scale_x = x; s.scale_w = w; s.scale_y = y; s.scale_lo = lo; s.scale_hi = hi; s.scale_step = step;
    const float per = (float)(w - 1) / (hi - lo);
    const int at = (int)(((now > hi ? hi : now < lo ? lo : now) - lo) * per + 0.5f);
    const bool up = kind == DET_TUNE_DBM;               /* louder counts; nearer and lower count */
    uint8_t many[128] = {0};
    for (int i = 0; i < DET_THINGS; i++) {
        const det_thing_t *o = &s.things->t[i];
        int v;
        if (!o->kind || (det_why(s.d, (unsigned)r, o) & ~(uint32_t)(DET_NO_LEVEL | DET_NO_KM | DET_NO_ALT)) || !det_tune_of(kind, o, &v)) continue;
        const int c = (int)(((v > hi ? hi : v < lo ? lo : v) - lo) * per + 0.5f);
        if (c >= 0 && c < w && c < (int)sizeof(many) && many[c] < 9) many[c]++;
    }
    for (int c = 0; c < w; c++) {
        const bool in = up ? c >= at : c <= at;
        if (c < (int)sizeof(many) && many[c]) lap_put_cell(x + c, y, many[c] > 1 ? '0' + many[c] : 'o', in ? LAP_UI_LIVE : LAP_UI_DIM);
        lap_put_cell(x + c, y + 1, c == at ? '|' : in ? '=' : '-', c == at ? LAP_UI_VALUE : in ? A(LAP_GREEN) : LAP_UI_FAINT);
    }
    const char *unit = kind == DET_TUNE_DBM ? "dBm" : kind == DET_TUNE_FT ? "ft" : s.saved.metric ? "km" : "mi";
#define TUNED(v) (kind == DET_TUNE_KM && !s.saved.metric ? (int)((v) * 0.621371f + 0.5f) : (v))
    if (up && now <= lo) snprintf(u, sizeof(u), "any level"); else if (kind == DET_TUNE_KM && !s.saved.metric && now < 16) snprintf(u, sizeof(u), "%.1f mi", (double)(now * 0.621371f)); else snprintf(u, sizeof(u), "%d %s", TUNED(now), unit);
    int ux = at - (int)strlen(u) / 2;
    if (ux + (int)strlen(u) > w) ux = w - (int)strlen(u);
    if (ux < 0) ux = 0;
    snprintf(t, sizeof(t), "%d", TUNED(lo));
    if (ux > (int)strlen(t)) clip(x, y + 2, 8, t, LAP_UI_FAINT);
    snprintf(t, sizeof(t), "%d", TUNED(hi));
    if (ux + (int)strlen(u) < w - (int)strlen(t)) clip(x + w - (int)strlen(t), y + 2, 8, t, LAP_UI_FAINT);
    clip(x + ux, y + 2, (int)strlen(u), u, LAP_UI_VALUE);
    snprintf(t, sizeof(t), "%s %d of the %d seen that fit it", drafting() ? "would take" : "takes", n, all);
    clip(x, y + 3, w, t, n ? LAP_UI_LIVE : LAP_UI_DIM);
    if (s.tuned.on[r]) {
        const int was = (int)s.tuned.file[r];
        if (up && was <= lo) snprintf(t, sizeof(t), "kept by you, the file says any level"); else snprintf(t, sizeof(t), "kept by you, the file says %d %s", TUNED(was), unit);
        clip(x, y + 4, w, t, LAP_UI_VALUE);
    }
#undef TUNED
}
/* What fits the picked rule apart from its threshold, the strongest (nearest,
   lowest) first: the marks on the scale by name. */
static void draw_fits(int x, int y, int w, int h, int r) {
    const int kind = det_tune_kind(&s.d->rules[r]), now = drafting() ? s.try_v : det_tune_get(&s.d->rules[r]);
    const uint32_t own = DET_NO_LEVEL | DET_NO_KM | DET_NO_ALT;
    const bool up = kind == DET_TUNE_DBM;
    uint8_t at[DET_THINGS];
    int val[DET_THINGS], n = 0;
    for (int k = 0; k < s.things_n; k++) {
        const det_thing_t *t = &s.things->t[s.order[k]];
        int v = 0;
        if (det_why(s.d, (unsigned)r, t) & ~(kind ? own : 0u)) continue;
        if (kind && !det_tune_of(kind, t, &v)) continue;
        int j = n++;
        for (; j > 0 && kind && (up ? val[j - 1] < v : val[j - 1] > v); j--) { at[j] = at[j - 1]; val[j] = val[j - 1]; }
        at[j] = s.order[k];
        val[j] = v;
    }
    char t[48], what[16], who[72], fig[16];
    snprintf(t, sizeof(t), "%d of %d heard", n, s.from_n);
    rule(x, y, w, "FITS IT", t, LAP_UI_TEXT);
    if (!n) clip(x + 1, y + 1, w - 2, "Nothing seen so far.", LAP_UI_DIM);
    for (int k = 0; k < n && k < h - 1; k++) {
        const det_thing_t *o = &s.things->t[at[k]];
        const bool in = !kind || (up ? val[k] >= now : val[k] <= now);
        thing_text(o, what, sizeof(what), who, sizeof(who), fig, sizeof(fig));
        if (up) snprintf(fig, sizeof(fig), "%d dBm", val[k]);
        else if (kind == DET_TUNE_FT) snprintf(fig, sizeof(fig), "%d ft", val[k]);
        else if (kind) km10_text(fig, sizeof(fig), o->nearest_x10_km);
        lap_put_cell(x + 1, y + 1 + k, in ? '+' : '-', in ? LAP_UI_LIVE : LAP_UI_FAINT);
        clip(x + 3, y + 1 + k, 11, what, in ? A(thing_hue(o)) : LAP_UI_DIM);
        clip(x + 15, y + 1 + k, w - 17 - (int)strlen(fig), who, in ? LAP_UI_TEXT : LAP_UI_DIM);
        clip(x + w - 1 - (int)strlen(fig), y + 1 + k, 10, fig, in ? LAP_UI_LIVE : LAP_UI_DIM);
    }
    if (n && kind != DET_TUNE_FT) draw_trails(x, y + n + 2, w, h - n - 2, at, n, kind == DET_TUNE_KM ? kind : DET_TUNE_DBM, kind ? now : DET_ANY_DBM);
}
static void draw_rules(int x, int y, int w, int h) {
    const det_t *d = s.d;
    char t[48];
    snprintf(t, sizeof(t), "%d on of %u, %s", rules_on(), d->n_rules, s.builtin ? "built in" : "rules.json");
    rule(x, y, w, "RULES", t, LAP_UI_TEXT);
    y++; h--;
    const int idw = w >= 60 ? 24 : 21;
    lap_put_str(x + 1, y, "ON", LAP_UI_FAINT);
    lap_put_str(x + 5, y, "RULE", LAP_UI_FAINT);
    lap_put_str(x + 6 + idw, y, "ALERTS", LAP_UI_FAINT);
    lap_put_str(x + 13 + idw, y, "FROM", LAP_UI_FAINT);
    y++; h--;
    if (s.pick >= (int)d->n_rules) s.pick = d->n_rules ? (int)d->n_rules - 1 : 0;
    s.list_x = x; s.list_w = w; s.list_y = y; s.item_rows = 1; s.scale_w = 0;
    if (!d->n_rules) { s.list_rows = 0; clip(x + 1, y, w - 2, "The file has no rules.", LAP_UI_WARN); return; }
    const int box = h >= 16 ? 9 : 7;                    /* a square: the scale without the rest */
    h -= box;
    if (s.pick < s.first) s.first = s.pick;
    if (s.pick >= s.first + h) s.first = s.pick - h + 1;
    s.list_rows = h;
    const int spare = h - (int)d->n_rules - 1;          /* a tall glass has rows to spare under the list */
    if (spare >= 4) { s.list_rows = (int)d->n_rules; draw_fits(x, y + s.list_rows + 1, w, spare, s.pick); }
    /* The picked rule in full: where it alerts, how often, and its threshold. */
    const det_rule_t *k = &d->rules[s.pick];
    int by = y + h;
    lap_box(x, by, w, box, k->id, k->enabled ? LAP_UI_LIVE : LAP_UI_DIM);
    s.from_n = 0;
    for (int i = 0; i < DET_THINGS; i++) s.from_n += s.things->t[i].kind && !(det_why(d, (unsigned)s.pick, &s.things->t[i]) & DET_NO_SOURCE);
    if (box > 7) {
        char u[96];
        int cx = x + 1;
        for (unsigned q = 0; q < sizeof(SINK_CHIPS) / sizeof(*SINK_CHIPS); q++) {
            const uint8_t b = SINK_CHIPS[q].bit;
            if (!(k->sinks & b)) continue;
            clip(cx, by + 1, x + w - 1 - cx, SINK_CHIPS[q].name, (d->sinks & b) ? LAP_UI_LIVE : LAP_UI_WARN);
            cx += (int)strlen(SINK_CHIPS[q].name) + 1;
        }
        snprintf(u, sizeof(u), "again after %lus, the same thing %lus", (unsigned long)k->rule_cooldown_s, (unsigned long)k->cooldown_s);
        clip(x + 1, by + 2, w - 2, u, LAP_UI_DIM);
        by += 2;
    }
    order_things();
    draw_try(x + 1, by + 1, w - 2, s.pick);
    for (int r = 0; r < h && s.first + r < (int)d->n_rules; r++) {
        const int i = s.first + r;
        k = &d->rules[i];
        lap_put_cell(x, y + r, i == s.pick ? '>' : ' ', LAP_UI_VALUE);
        lap_put_str(x + 1, y + r, k->enabled ? "[x]" : "[ ]", k->enabled ? LAP_UI_LIVE : LAP_UI_FAINT);
        clip(x + 5, y + r, idw, k->id, i == s.pick ? LAP_UI_VALUE : k->enabled ? LAP_UI_TEXT : LAP_UI_DIM);
        if (s.rule_hits[i]) { count_text(t, sizeof(t), s.rule_hits[i]); clip(x + 6 + idw, y + r, 6, t, LAP_UI_VALUE); }
        else lap_put_str(x + 6 + idw, y + r, "-", LAP_UI_FAINT);
        int sx = x + 13 + idw;
        for (int b = 0; b < NSRC; b++)
            if (k->sources & (1u << b)) {
                if (sx + (int)strlen(LOOK[b].tag) > x + w) break;
                clip(sx, y + r, x + w - sx, LOOK[b].tag, k->enabled ? A(LOOK[b].hue | LAP_BRIGHT) : LAP_UI_FAINT);
                sx += (int)strlen(LOOK[b].tag) + 1;
            }
    }
}
/* One source: picture, name, what it has seen, its last match. The picture
   is in its family's hue (bright while it is being watched, faint when
   OPTIONS has it off); the lamp flashes white for two seconds after a real
   sighting and stays red or amber for a minute after a match. Nothing moves
   on its own. */
static void tile(int x, int y, int w, int i) {
    const src_look_t *l = &LOOK[i];
    const bool allowed = (s.d->sources >> i) & 1, used = watched(i);
    const uint32_t now = lap_millis();
    const bool fresh = s.running && used && s.src[i].seen_ms && now - s.src[i].seen_ms < 2000;
    const bool hit = s.src[i].hit_ms && now - s.src[i].hit_ms < 60000;
    const uint8_t body = !allowed ? LAP_UI_FAINT : used && s.running ? A(l->hue | LAP_BRIGHT) : A(l->hue);
    const bool art = lap_cols() >= 50;              /* a narrow tile spells its name out instead */
    const uint8_t lamp = hit ? (s.src[i].emerg ? LAP_UI_ALARM : LAP_UI_VALUE) : fresh ? LAP_UI_TEXT : body;
    if (!art) lap_put_cell(x, y, 'o', lamp);
    for (int r = 0; art && r < 3; r++)
        for (int k = 0; l->art[r][k] && k < 5; k++)
            if (l->art[r][k] != ' ') lap_put_cell(x + k, y + r, l->art[r][k], l->art[r][k] == 'o' ? lamp : body);
    const int tx = x + (art ? 6 : 2), tw = w - (art ? 6 : 2);
    clip(tx, y, tw, l->name, used ? LAP_UI_TEXT : LAP_UI_DIM);
    char t[24], n[12];
    if (!allowed) clip(tx, y + 1, tw, "off", LAP_UI_DIM);
    else if (!used) clip(tx, y + 1, tw, "no rule on", LAP_UI_DIM);
    else if (!s.running) clip(tx, y + 1, tw, "ready", LAP_UI_DIM);
    else if (!s.src[i].seen) clip(tx, y + 1, tw, "listening", LAP_UI_DIM);
    else {
        count_text(n, sizeof(n), s.src[i].seen);
        lap_put_str(tx, y + 1, n, fresh ? LAP_UI_LIVE : A(LAP_GREEN));
        clip(tx + (int)strlen(n) + 1, y + 1, tw - (int)strlen(n) - 1, "seen", LAP_UI_DIM);
    }
    if (s.src[i].hits) {
        count_text(n, sizeof(n), s.src[i].hits);
        age_text((int64_t)s.src[i].hit_ms * 1000, t, sizeof(t));
        lap_put_str(tx, y + 2, n, hit ? lamp : LAP_UI_DIM);
        char rest[24];
        snprintf(rest, sizeof(rest), "hit %s", t);
        clip(tx + (int)strlen(n) + 1, y + 2, tw - (int)strlen(n) - 1, rest, LAP_UI_DIM);
    }
}
/* The twelve sources in `cols` columns; gap puts a blank row between rows of
   tiles. Returns the rows used. */
static int draw_sources(int x, int y, int w, int cols, int gap) {
    int on = 0;
    for (int i = 0; i < NSRC; i++) on += watched(i);
    char right[32];
    snprintf(right, sizeof(right), "%d of %d watched", on, NSRC);
    rule(x, y, w, "SOURCES", right, LAP_UI_TEXT);
    const int tw = (w - 1) / cols, rows = (NSRC + cols - 1) / cols;
    for (int i = 0; i < NSRC; i++) {
        const int c = i % cols, tx = x + 1 + c * tw;
        /* the last column runs to the edge, so its names may be a letter longer */
        tile(tx, y + 1 + (i / cols) * (3 + gap), c == cols - 1 ? x + w - tx : tw - 1, i);
    }
    return 1 + rows * (3 + gap) - gap;
}
/* n values as one braille line in w x h cells, two a cell, newest at the
   right edge, each joined to the one before; values before `from` are left
   out. */
static void braille_line(int x, int y, int w, int h, const float *v, int n, int from, float lo, float hi, uint8_t attr) {
    static const uint8_t BITS[4][2] = {{0x01, 0x08}, {0x02, 0x10}, {0x04, 0x20}, {0x40, 0x80}};
    if (w < 1 || h < 1 || hi <= lo) return;
    const int dots = h * 4, first = w * 2 - n;
    int prev = -1;
    uint8_t cell[16];
    const int rows = h < 16 ? h : 16;
    for (int cx = 0; cx < w; cx++) {
        memset(cell, 0, sizeof(cell));
        bool any = false;
        for (int half = 0; half < 2; half++) {
            const int k = cx * 2 + half - first;
            if (k < from || k >= n) continue;
            int d = (int)((hi - v[k]) / (hi - lo) * (dots - 1) + 0.5f);
            d = d < 0 ? 0 : d >= dots ? dots - 1 : d;
            const int a = prev >= 0 && prev < d ? prev : d, b = prev >= 0 && prev > d ? prev : d;
            for (int q = a; q <= b; q++)
                if (q / 4 < rows) cell[q / 4] |= BITS[q % 4][half];
            prev = d;
            any = true;
        }
        if (!any) continue;
        for (int r = 0; r < rows; r++)
            if (cell[r]) lap_put_cell(x + cx, y + r, LAP_BRAILLE(cell[r]), attr);
    }
}
/* Sightings over the last minutes as a braille line, matches as ticks under
   it on the same time line (red for an emergency), oldest at the left. */
static int draw_activity(int x, int y, int w, int h) {
    const int now = hb_now();
    const int cells = w - 2 > 240 ? 240 : w - 2, dots = cells * 2;
    const int n = dots < HB ? dots : HB;        /* a wide page draws each bucket wider */
    if (n < 4 || h < 5) return 0;
    uint32_t seen = 0, hits = 0;
    float top = 4;
    for (int k = 0; k < n; k++) {
        const int b = ((now - (n - 1 - k)) % HB + HB) % HB;
        if (s.hb_seen[b] > top) top = s.hb_seen[b];
        seen += s.hb_seen[b];
        hits += s.hb_hit[b];
    }
    const unsigned mins = (unsigned)(n * HB_MS / 60000u);
    char right[48], a[12], b[12];
    count_text(a, sizeof(a), seen);
    count_text(b, sizeof(b), hits);
    snprintf(right, sizeof(right), "%s seen  %s hit  %u min", a, b, mins);
    rule(x, y, w, "ACTIVITY", right, LAP_UI_TEXT);
    const int gh = h - 3;
    /* Only the buckets since watching began: before it nothing was watched, not nothing seen. */
    int from = 0;
    while (from < n && (int64_t)s.hb_at - (n - 1 - from) < (int64_t)s.run_bucket) from++;
    for (int d = 0; d < dots; d++) s.hist[d] = s.hb_seen[((now - (n - 1 - d * n / dots)) % HB + HB) % HB];
    braille_line(x + 1, y + 1, cells, gh, s.hist, dots, (from * dots + n - 1) / n, 0, top * 1.25f, LAP_UI_LIVE);
    const int ty = y + 1 + gh;
    for (int c = 0; c < cells; c++) {
        uint8_t f = 0;
        for (int j = 0; j < 2; j++) {
            const int k = (c * 2 + j) * n / dots;
            f |= s.hb_flag[((now - (n - 1 - k)) % HB + HB) % HB];
        }
        lap_put_cell(x + 1 + c, ty, f ? '|' : '.', f & 2 ? LAP_UI_ALARM : f ? LAP_UI_VALUE : LAP_UI_FAINT);
    }
    char l[12];
    snprintf(l, sizeof(l), "-%um", mins);
    lap_put_str(x + 1, ty + 1, l, LAP_UI_DIM);
    lap_put_str(x + 1 + cells - 3, ty + 1, "now", LAP_UI_DIM);
    lap_put_str(x + 1 + cells / 2 - 3, ty + 1, "hits ^", LAP_UI_DIM);
    return h;
}
/* A listening post, its lamp lit by real sightings only. */
static const char *const POST[] = {
    "  .    '    .  ",
    "'   .-\"\"\"-.   '",
    "   /  .-.  \\   ",
    "  |  ( o )  |  ",
    "   \\  '-'  /   ",
    ".   '-._.-'   .",
    "      |||      ",
    "     /|||\\     ",
    "    / ||| \\    ",
    "   /__|||__\\   ",
};
static void draw_idle(int x, int y, int w, int h) {
    int fresh = 0, used = 0;
    for (int i = 0; i < NSRC; i++) {
        used += watched(i);
        fresh += s.running && s.src[i].seen_ms && lap_millis() - s.src[i].seen_ms < 2000;
    }
    const int art = (int)(sizeof(POST) / sizeof(*POST));
    int ty = y + 1;
    if (h >= art + 3 && w >= 20) {
        const int ax = x + (w - 15) / 2, ay = y + (h - art - 2) / 2;
        for (int r = 0; r < art; r++)
            for (int k = 0; POST[r][k]; k++) {
                const char c = POST[r][k];
                if (c == ' ') continue;
                const uint8_t at = c == 'o' ? (fresh ? LAP_UI_LIVE : s.running ? A(LAP_GREEN) : LAP_UI_DIM)
                                 : r < 6 && (c == '.' || c == '\'') && (k < 3 || k > 11) ? LAP_UI_FAINT
                                 : r < 6 ? (s.running ? LAP_UI_FRAME : LAP_UI_DIM) : LAP_UI_DIM;
                lap_put_cell(ax + k, ay + r, c, at);
            }
        ty = ay + art + 1;
    }
    char t[64];
    if (s.running) snprintf(t, sizeof(t), "WATCHING %d sources, %d rules on", used, rules_on());
    else snprintf(t, sizeof(t), "STOPPED, %d rules on", rules_on());
    const int n = (int)strlen(t);
    clip(x + 1 + (n < w - 2 ? (w - 2 - n) / 2 : 0), ty, w - 2, t, s.running ? LAP_UI_LIVE : LAP_UI_WARN);
}
/* SOURCES: every source as a tile, what came in over ten minutes, the post while there is room. */
static void draw_tiles(int x, int y, int w, int h) {
    const int cols = w >= 100 ? 4 : w >= 45 ? 3 : 2, rows = (NSRC + cols - 1) / cols;
    if (h < 1 + rows * 3) { draw_sources_small(x, y, w); return; }
    const int gap = h >= 1 + rows * 4 + 8;
    int used = draw_sources(x, y, w, cols, gap) + 1;
    if (h - used >= 6) used += draw_activity(x, y + used, w, h - used >= 32 ? 18 : h - used >= 26 ? 12 : h - used > 13 ? 13 : h - used) + 1;
    if (h - used >= (int)(sizeof(POST) / sizeof(*POST)) + 3) draw_idle(x, y + used, w, h - used);
}
static void draw(void) {
    if (!s.d) { lap_clear(LAP_UI_DIM); lap_put_str(1, 1, "Out of memory", LAP_UI_ALARM); return; }
    if (!lap_service_running()) pump();            /* without the service, only while open */
    const int W = lap_cols(), H = lap_rows();
    const det_t *d = s.d;
    lap_clear(LAP_UI_DIM);
    s.kh = lap_ui_keys_rows(4);
    const bool quiet = det_quiet(d) && d->prefs.quiet_on;
    s.chips[0] = (lap_chip_t){s.running ? (lap_service_running() ? "WATCHING" : "ON SCREEN") : "STOPPED", s.running,
                              s.running ? LAP_UI_LIVE : LAP_UI_WARN};
    s.chips[1] = (lap_chip_t){"QUIET", quiet, LAP_UI_VALUE};
    s.chips[2] = (lap_chip_t){"MESH", (d->sinks & DET_MESH) != 0, LAP_CYAN};
    s.chips[3] = (lap_chip_t){VIEW_NAME[s.view], true, LAP_UI_VALUE};
    lap_ui_rail(0, 0, W, s.chips, 3, &s.chips[3], 1);
    /* The engine's counts, each value in what it means. */
    char v[16];
    int x = 1;
    snprintf(v, sizeof(v), "%d/%u", rules_on(), d->n_rules);
    x = stat(x, 1, W - 1, "rules", v, LAP_UI_TEXT);
    count_text(v, sizeof(v), d->observations);
    x = stat(x, 1, W - 1, "seen", v, d->observations ? LAP_UI_LIVE : LAP_UI_FAINT);
    count_text(v, sizeof(v), d->matches);
    x = stat(x, 1, W - 1, "match", v, d->matches ? LAP_UI_VALUE : LAP_UI_FAINT);
    count_text(v, sizeof(v), d->suppressed);
    x = stat(x, 1, W - 1, "held", v, d->suppressed ? A(LAP_CYAN | LAP_BRIGHT) : LAP_UI_FAINT);
    count_text(v, sizeof(v), d->dropped);
    stat(x, 1, W - 1, "drop", v, d->dropped ? LAP_UI_WARN : LAP_UI_FAINT);
    /* The rules in the app are no fault: RULES says so. */
    const bool fault = s.sd_failed || (d->error[0] && !s.builtin);
    if (fault) clip(1, 2, W - 2, d->error, LAP_UI_WARN);
    const int top = 2 + fault, body_h = H - s.kh - top, lanes = src_rows() + (src_rows() < NSRC ? 3 : 2);
    void (*const LIST[VIEWS])(int, int, int, int) = {draw_now, draw_alerts, draw_air, draw_rules, draw_tiles};
    s.scale_w = 0;
    if (s.view == VIEW_SOURCES) draw_tiles(0, top, W, body_h);
    else if (W >= 100) {                         /* landscape: the lanes left, the list right */
        draw_lanes(0, top, 46, lanes);
        LIST[s.view](47, top, W - 47, body_h);
        if (picked() && body_h - lanes >= 5) draw_judged(0, top + lanes, 46, body_h - lanes, picked());
        else if (s.view == VIEW_RULES && d->n_rules && body_h - lanes >= 4) draw_fits(0, top + lanes, 46, body_h - lanes, s.pick);
    } else if (body_h < 34) {                    /* a square: the counts under NOW only */
        const int used = s.view == VIEW_NOW || s.view == VIEW_ALERTS ? 1 + (src_rows() + 1) / 2 : 0;
        LIST[s.view](0, top, W, body_h - used);
        if (used) draw_sources_small(0, top + body_h - used, W);
    } else {
        LIST[s.view](0, top, W, body_h - lanes);
        draw_lanes(0, top + body_h - lanes, W, lanes);
    }
    snprintf(s.key_text[0], sizeof(s.key_text[0]), "%s", lap_service_running() ? "GOES ON" : "STOPS");
    snprintf(s.key_text[1], sizeof(s.key_text[1]), "%s", VIEW_NAME[s.view]);
    int n = 0;
    const bool rules = s.view == VIEW_RULES && d->n_rules, draft = rules && drafting();
    s.keys[n++] = draft ? (lap_btn_t){"KEEP", NULL, 'k', true, false, false}
                        : (lap_btn_t){"CLOSED", s.key_text[0], 'r', lap_service_running(), false, false};
    s.keys[n++] = (lap_btn_t){"VIEW", s.key_text[1], 'v', false, false, false};
    /* the picked rule's own key; ENTER and a tap on it switch it too */
    if (draft) s.keys[n++] = (lap_btn_t){"UNDO", NULL, 'u', false, false, false};
    else if (rules && s.tuned.on[s.pick]) s.keys[n++] = (lap_btn_t){"DROP", "KEPT", 'd', false, false, false};
    else if (rules) s.keys[n++] = (lap_btn_t){"TOGGLE", NULL, 't', false, false, false};
    else s.keys[n++] = (lap_btn_t){s.hold ? "RESUME" : "HOLD", NULL, 'h', s.hold, false, false};
    s.keys[n++] = (lap_btn_t)LAP_BTN_OPTIONS;
    lap_ui_keys(0, H - s.kh, W, s.kh, s.keys, n, -1);
}

/* ---- input ---------------------------------------------------------------- */

static void toggle_rule(void) {
    if (s.pick < 0 || s.pick >= (int)s.d->n_rules) return;
    det_rule_t r = s.d->rules[s.pick];
    r.enabled = !r.enabled;
    det_rule_set(s.d, (unsigned)s.pick, &r);
}
static void pick_is(int i) {
    s.pick = i;
    s.anchor_ok = false;
    s.trying = false;
    if (s.view == VIEW_NOW && i < s.things_n) s.pick_entity = s.things->t[s.order[i]].entity;
}
static void view_is(int v) { s.view = v; s.first = 0; s.hold = false; pick_is(0); save(); }
static void try_at(int v) {
    if (v < s.scale_lo) v = s.scale_lo;
    if (v > s.scale_hi) v = s.scale_hi;
    s.trying = true;
    s.try_rule = s.pick;
    s.try_v = v;
}
/* The rule that came nearest to the picked thing, to try its threshold. */
static void to_rule(void) {
    const det_thing_t *t = picked();
    uint32_t why;
    const int r = t ? det_nearest(s.d, t, &why) : -1;
    if (r < 0 || r >= (int)s.d->n_rules) return;
    view_is(VIEW_RULES);
    pick_is(r);
}
static void keep(int v) {
    det_tuned_keep(&s.tuned, s.d, (unsigned)s.pick, v);
    s.trying = false;
    s.tuned_write = true;
    make_dirs();
}
static bool key(lap_key_t k, char ch) {
    if (!s.d) return false;
    const int count = s.view == VIEW_NOW ? s.things_n : s.view == VIEW_ALERTS ? (int)s.d->history_n : s.view == VIEW_RULES ? (int)s.d->n_rules : s.view == VIEW_SOURCES ? 0 : s.air_n;
    const bool rules = s.view == VIEW_RULES && s.d->n_rules;
    if (k == LAP_KEY_UP) { if (s.pick > 0) pick_is(s.pick - 1); return true; }
    if (k == LAP_KEY_DOWN) { if (s.pick + 1 < count) pick_is(s.pick + 1); return true; }
    if ((k == LAP_KEY_LEFT || k == LAP_KEY_RIGHT) && rules && s.scale_w) {
        const int v = drafting() ? s.try_v : det_tune_get(&s.d->rules[s.pick]);
        try_at(v + (k == LAP_KEY_RIGHT ? s.scale_step : -s.scale_step));
        return true;
    }
    if (k == LAP_KEY_ENTER && rules) { if (drafting()) keep(s.try_v); else toggle_rule(); return true; }
    if (k == LAP_KEY_ENTER && s.view == VIEW_NOW) { to_rule(); return true; }
    if (k != LAP_KEY_CHAR) return false;
    switch (ch | 0x20) {
    case 'r': run(!lap_service_running()); return true;
    case 'v': view_is((s.view + 1) % VIEWS); return true;
    case 't':
        if (rules) toggle_rule(); else det_test(s.d, now_us());
        return true;
    case 'k': if (rules && drafting()) keep(s.try_v); return true;
    case 'u': s.trying = false; return true;
    case 'd': if (rules && !drafting() && s.tuned.on[s.pick]) keep((int)s.tuned.file[s.pick]); return true;
    case 'l': reload(); return true;
    case 'h': s.hold = !s.hold; if (!s.hold) { s.first = 0; pick_is(0); } return true;
    case 'o': lap_options_open(&OPTIONS); return true;
    default: return false;
    }
}
static bool touch(int col, int row) {
    if (!s.d) return false;
    const int i = lap_ui_key_hit(col, row);
    if (i >= 0) return key(LAP_KEY_CHAR, s.keys[i].key);
    if (s.scale_w && row >= s.scale_y && row < s.scale_y + 3 && col >= s.scale_x && col < s.scale_x + s.scale_w) {
        const float v = s.scale_lo + (float)(col - s.scale_x) * (s.scale_hi - s.scale_lo) / (s.scale_w - 1);
        try_at(s.scale_lo + (int)((v - s.scale_lo) / s.scale_step + 0.5f) * s.scale_step);
        return true;
    }
    if (row >= s.list_y && row < s.list_y + s.list_rows && col >= s.list_x && col < s.list_x + s.list_w) {
        const int at = s.first + (row - s.list_y) / (s.item_rows > 0 ? s.item_rows : 1);
        const int count = s.view == VIEW_NOW ? s.things_n : s.view == VIEW_ALERTS ? (int)s.d->history_n : (int)s.d->n_rules;
        if (at >= count) return true;
        if (at == s.pick && s.view == VIEW_RULES) toggle_rule();
        else if (at == s.pick && s.view == VIEW_NOW) to_rule();
        else if (s.view != VIEW_AIR) pick_is(at);
        return true;
    }
    return false;
}

static void enter(void) {
    if (s.ready) return;                         /* back from the background: everything is still here */
    memset(&s, 0, sizeof(s));
    s.rules_job = s.log_job = s.dir_job[0] = s.dir_job[1] = s.tuned_job = s.keep_job = -1;
    s.boot = lap_random() | 1;
    s.d = calloc(1, sizeof(det_t));
    s.rules_text = malloc(DET_RULES_BYTES + 1);
    s.things = calloc(1, sizeof(*s.things));
    s.trails = calloc(DET_THINGS, sizeof(*s.trails));
    s.tuned_text = malloc(DET_TUNED_BYTES + 1);
    if (!s.d || !s.rules_text || !s.things || !s.trails || !s.tuned_text) { free(s.d); free(s.rules_text); free(s.things); free(s.trails); free(s.tuned_text); s.d = NULL; return; }
    s.d->deliver = deliver;
    det_init(s.d);
    rules_changed();
    s.builtin = true;
    load();
    reload();
    s.ready = true;
    const bool closed = s.running;               /* it was watching closed when it was last here */
    s.running = true;
    s.run_bucket = lap_millis() / HB_MS;
    if (closed) run(true);
}
static void leave(void) {
    if (lap_service_running()) return;           /* it goes on watching: keep it all */
    if (s.log_n || s.tuned_write) log_poll();    /* hand the last lines to the card */
    lap_seen_watch(0);
    s.ready = false;
}

LAP_APP(.id = "detector", .name = "DETECTOR", .sub = "what was seen, and why", .version = "4.0.2",
        .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX | LAP_CAP_SERVICE,
        .icon_art = {"  .----.  ", " / .--. \\ ", "| ( () ) |", " \\ '--' / ", "  '----'  ", " DETECTOR "},
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
