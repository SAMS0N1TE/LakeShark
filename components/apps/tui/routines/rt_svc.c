/* See rt_svc.h. */
#include "rt_svc.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "esp_console.h"
#endif
#include "esp_heap_caps.h"
#include "../ls_notify.h"
#include "rt_port.h"

#ifdef _WIN32
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif

#ifndef RT_DIR_CARD
#define RT_DIR_CARD "/sdcard/routines"
#endif
#ifndef RT_DIR_BOARD
#define RT_DIR_BOARD "/spiffs/rt"               /* no card: SPIFFS paths are 31 letters at most */
#endif
#ifndef RT_FLAG
#define RT_FLAG "/spiffs/apps/routines.on"      /* the loader brings the module in at boot when it is there */
#endif
#define DAY_BUF   (32u * 1024u)
#define DAY_MAX   (4u * 1024u * 1024u)          /* one day's file */
#define DAY_KEEP  3                             /* days */
#define DRY_CHUNK (16u * 1024u)
#define JOBS 8

typedef enum { J_FREE, J_UI, J_TASK, J_P25 } job_state_t;
typedef struct {
    uint8_t   state, slot;
    bool      ask;                      /* the TAKE / SKIP question, not a step */
    rt_stmt_t s;
    char      name[RT_NAME_CAP], why[80];
    int64_t   ms;
} job_t;

typedef struct {
    rt_engine_t e;
    rt_feed_t feed;
    bool internal[RT_ROUTINES];         /* its file is on the board, not the card */
    bool dirty[RT_ROUTINES];
    char gone[4][64];                   /* files to delete */
    bool places_dirty, flag_dirty;
    bool ready, card;
    job_t job[JOBS];
    int64_t ticked_ms;
    char note[80];
    /* the day's log */
    char *day;
    size_t day_n, day_bytes;            /* waiting, and already in the file */
    int day_date;                       /* yyyymmdd, 0 no clock */
    int64_t day_flush_ms, day_listen_ms, day_offset;
    uint8_t day_mask;
    double fix_lat, fix_lon;
    int64_t fix_ms;
    /* the dry run */
    rt_dry_t dry;
    rt_engine_t *de;
    rt_replay_t *dr;
    char *dbuf;
    long dry_at, dry_size;
    int dry_slot, dry_phase;
} svc_t;
static svc_t *S;
/* Plain flags: a module's statics are in PSRAM, where the P4 has no atomic
   read-change-write. Both are written under the lock. */
static volatile bool s_ui;              /* a job waits for the UI task */
static volatile bool s_on;

static void *psram(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

rt_engine_t *rt_svc_lock(const rt_feed_t **feed)
{
    if (!S) return NULL;
    rt_port_lock();
    if (feed) *feed = &S->feed;
    return &S->e;
}
void rt_svc_unlock(void) { rt_port_unlock(); }
bool rt_svc_ready(void) { return S && S->ready; }
bool rt_svc_on(void) { return s_on; }
bool ls_routines_running(void) { return rt_svc_on(); }
const char *rt_svc_note(void) { return S ? S->note : ""; }
bool rt_svc_card(void) { return S && S->card; }

void rt_ago(char *out, size_t cap, rt_now_t now, int64_t ms, int64_t local_s)
{
    const int64_t s = (now.ms - ms) / 1000;
    static const char *const D[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    if (!local_s && now.local_s) local_s = now.local_s - s;
    if (s < 60) snprintf(out, cap, "just now");
    else if (s < 3600) snprintf(out, cap, "%dm ago", (int)(s / 60));
    else if (!local_s) snprintf(out, cap, "%dh ago", (int)(s / 3600));
    else {
        char at[16];
        rt_clock(at, sizeof(at), (int)(local_s % 86400 / 60));
        if (local_s / 86400 == now.local_s / 86400) snprintf(out, cap, "%s", at);
        else snprintf(out, cap, "%s %s", D[(local_s / 86400 + 4) % 7], at);
    }
}

/* ----------------------------------------------------------------- files -- */

typedef struct { const char *dir; char (*name)[40]; char *text; uint16_t *len; int n; char places[2048]; size_t places_len; } load_t;
static size_t slurp(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}
static void load_job(void *ctx)
{
    load_t *l = ctx;
    char path[96];
    DIR *d = opendir(l->dir);
    if (d) {
        struct dirent *en;
        while ((en = readdir(d)) != NULL && l->n < RT_ROUTINES) {
            const size_t k = strlen(en->d_name);
            if (k < 5 || k >= 40 || en->d_name[0] == '.' || strcmp(en->d_name + k - 4, ".lsr")) continue;
            memcpy(l->name[l->n], en->d_name, k + 1);
            snprintf(path, sizeof(path), "%s/%.39s", l->dir, en->d_name);
            /* One byte more than a file may have, so a longer one is seen as too long. */
            l->len[l->n] = (uint16_t)slurp(path, l->text + l->n * (RT_FILE_MAX + 1), RT_FILE_MAX + 1);
            l->n++;
        }
        closedir(d);
    }
    snprintf(path, sizeof(path), "%s/places.txt", l->dir);
    l->places_len = slurp(path, l->places, sizeof(l->places));
}

/* Reads one folder into the engine; names already there are left alone. */
static void load_dir(const char *dir, bool internal)
{
    load_t *l = psram(sizeof(*l));
    rt_routine_t *r = psram(sizeof(*r));
    rt_place_t *p = psram(sizeof(*p) * RT_PLACES);
    if (l) {
        l->dir = dir;
        l->name = psram(40 * RT_ROUTINES);
        l->text = psram((RT_FILE_MAX + 1) * RT_ROUTINES);
        l->len = psram(sizeof(uint16_t) * RT_ROUTINES);
    }
    if (l && r && p && l->name && l->text && l->len) {
        rt_port_files(!internal, load_job, l);
        /* The list keeps the names' order, whatever order the card gives. */
        uint8_t order[RT_ROUTINES];
        for (int i = 0; i < l->n; i++) {
            int at = i;
            for (; at > 0 && strcmp(l->name[order[at - 1]], l->name[i]) > 0; at--) order[at] = order[at - 1];
            order[at] = (uint8_t)i;
        }
        rt_port_lock();
        for (int k = 0; k < l->n; k++) {
            const int i = order[k];
            rt_err_t err;
            bool have = false;
            for (int j = 0; j < RT_ROUTINES; j++) have |= S->e.slot[j].used && !strcmp(S->e.slot[j].file, l->name[i]);
            if (have) continue;
            rt_parse(l->text + i * (RT_FILE_MAX + 1), l->len[i], r, &err);
            if (!r->name[0]) snprintf(r->name, sizeof(r->name), "%.32s", l->name[i]);
            const int at = rt_engine_add(&S->e, l->name[i], r, &err);
            if (at >= 0) S->internal[at] = internal;
        }
        if (l->places_len && !S->e.places) {
            rt_err_t err;
            const int n = rt_places_parse(l->places, l->places_len, p, RT_PLACES, &err);
            rt_engine_places(&S->e, p, n);
            if (err.line) snprintf(S->note, sizeof(S->note), "places.txt line %d: %.50s", err.line, err.msg);
        }
        rt_port_unlock();
    }
    if (l) { heap_caps_free(l->name); heap_caps_free(l->text); heap_caps_free(l->len); }
    heap_caps_free(l);
    heap_caps_free(r);
    heap_caps_free(p);
}

static void flag_job(void *ctx)
{
    int *on = ctx;
    if (*on < 0) { struct stat st; *on = stat(RT_FLAG, &st) == 0; return; }
    if (*on) { FILE *f = fopen(RT_FLAG, "wb"); if (f) { fputs("on\n", f); fclose(f); } }
    else unlink(RT_FLAG);
}

static void load_all(void)
{
    rt_port_lock();
    for (int i = 0; i < RT_ROUTINES; i++) rt_engine_drop(&S->e, i);
    S->e.places = 0;
    S->card = rt_port_card();
    rt_port_unlock();
    if (S->card) load_dir(RT_DIR_CARD, false);
    load_dir(RT_DIR_BOARD, true);
}

typedef struct { char path[96]; const char *text; size_t n; bool ok, append; } write_t;
static void parents(char *path, const char *root)
{
    for (char *p = path + strlen(root); *p; p++)
        if (*p == '/') { *p = 0; mkdir(path, 0777); *p = '/'; }
}
static void write_job(void *ctx)
{
    write_t *w = ctx;
    char tmp[104];
    parents(w->path, "/x");                     /* past the first letter: every folder on the way */
    snprintf(tmp, sizeof(tmp), "%s%s", w->path, w->append ? "" : "~");
    FILE *f = fopen(tmp, w->append ? "ab" : "wb");
    w->ok = false;
    if (!f) return;
    w->ok = fwrite(w->text, 1, w->n, f) == w->n;
    if (fclose(f)) w->ok = false;
    if (w->append) return;
    if (w->ok) { unlink(w->path); w->ok = rename(tmp, w->path) == 0; }
    else unlink(tmp);
}
static void delete_job(void *ctx) { unlink((const char *)ctx); }

/* What the screen changed, written from here so a tap never waits on a card. */
static void write_changes(void)
{
    rt_routine_t *r = NULL;
    char *text = NULL;
    for (int i = 0; i < RT_ROUTINES; i++) {
        char file[40];
        bool internal = false, go = false;
        if (!S->dirty[i]) continue;
        if (!r) { r = psram(sizeof(*r)); text = psram(RT_FILE_MAX); }
        if (!r || !text) break;
        rt_port_lock();
        if (S->dirty[i] && S->e.slot[i].used) { *r = S->e.slot[i].r; snprintf(file, sizeof(file), "%s", S->e.slot[i].file); internal = S->internal[i]; go = true; }
        S->dirty[i] = false;
        rt_port_unlock();
        if (!go) continue;
        write_t w = { .text = text, .n = rt_write(r, text, RT_FILE_MAX) };
        snprintf(w.path, sizeof(w.path), "%s/%s", internal ? RT_DIR_BOARD : RT_DIR_CARD, file);
        rt_port_files(!internal, write_job, &w);
        rt_port_lock();
        if (w.ok) S->note[0] = 0;
        else snprintf(S->note, sizeof(S->note), "%.24s was not saved: %s", r->name, internal ? "the board's storage is full" : "the card did not take it");
        rt_port_unlock();
    }
    if (S->places_dirty && (text || (text = psram(RT_FILE_MAX)))) {
        rt_port_lock();
        S->places_dirty = false;
        write_t w = { .text = text, .n = rt_places_write(S->e.place, S->e.places, text, RT_FILE_MAX) };
        rt_port_unlock();
        snprintf(w.path, sizeof(w.path), "%s/places.txt", S->card ? RT_DIR_CARD : RT_DIR_BOARD);
        rt_port_files(S->card, write_job, &w);
        if (!w.ok) snprintf(S->note, sizeof(S->note), "the places were not saved");
    }
    heap_caps_free(r);
    heap_caps_free(text);
    for (int i = 0; i < 4; i++) {
        char path[64];
        rt_port_lock();
        memcpy(path, S->gone[i], sizeof(path));
        S->gone[i][0] = 0;
        rt_port_unlock();
        if (path[0]) rt_port_files(!strncmp(path, RT_DIR_CARD, sizeof(RT_DIR_CARD) - 1), delete_job, path);
    }
    if (S->flag_dirty) {
        int on = rt_svc_on();
        S->flag_dirty = false;
        rt_port_files(false, flag_job, &on);
    }
}

/* ------------------------------------------------------------- the day log -- */

static int date_of(int64_t local_s)
{
    if (local_s <= 0) return 0;
    const time_t t = (time_t)local_s;           /* already local: read it as UTC */
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}
static void day_path(char *out, size_t cap, int date)
{
    if (date) snprintf(out, cap, "%s/day/%08d.txt", RT_DIR_CARD, date);
    else snprintf(out, cap, "%s/day/nodate.txt", RT_DIR_CARD);
}

/* Lock held. Full with no card to take it: the oldest half goes. */
static void day_put(const char *line, size_t n)
{
    if (!S->day || !n || S->day_bytes + S->day_n > DAY_MAX) return;
    if (S->day_n + n > DAY_BUF) {
        size_t cut = DAY_BUF / 2;
        while (cut < S->day_n && S->day[cut - 1] != '\n') cut++;
        memmove(S->day, S->day + cut, S->day_n - cut);
        S->day_n -= cut;
    }
    memcpy(S->day + S->day_n, line, n);
    S->day_n += n;
}
static void day_event(const rt_event_t *ev, int64_t ms)
{
    char line[RT_DAY_LINE];
    day_put(line, rt_day_format(ev, ms, line, sizeof(line)));
}
/* A run's first lines: the clock and every fact as it stands. */
static void day_open(rt_now_t now, bool start)
{
    char line[64];
    rt_event_t ev = { .kind = RT_EV_BATT, .n = S->e.percent, .on = S->e.charging };
    day_put(line, rt_day_clock(now, start, line, sizeof(line)));
    S->day_offset = now.local_s ? now.local_s * 1000 - now.ms : 0;
    if (S->e.have_batt) day_event(&ev, now.ms);
    if (S->e.card >= 0) { ev = (rt_event_t){ .kind = RT_EV_CARD, .on = S->e.card }; day_event(&ev, now.ms); }
    ev = (rt_event_t){ .kind = RT_EV_LINK, .on = S->e.joined };
    snprintf(ev.text, sizeof(ev.text), "%s", S->e.ssid);
    day_event(&ev, now.ms);
    ev = (rt_event_t){ .kind = RT_EV_APP };
    snprintf(ev.text, sizeof(ev.text), "%s", S->e.app);
    day_event(&ev, now.ms);
    S->day_listen_ms = 0;
    S->fix_ms = 0;
}

typedef struct { char path[96]; char *text; size_t n; bool ok; int today; size_t size; } day_job_t;
static void day_job(void *ctx)
{
    day_job_t *j = ctx;
    parents(j->path, "/x");
    FILE *f = fopen(j->path, "ab");
    if (!f) return;
    j->ok = fwrite(j->text, 1, j->n, f) == j->n;
    fseek(f, 0, SEEK_END);
    j->size = (size_t)ftell(f);
    if (fclose(f)) j->ok = false;
}
/* Days past the last few go, once a day. */
static void day_old_job(void *ctx)
{
    const day_job_t *j = ctx;
    char old[96] = "";
    int seen = 0, first = 0;
    DIR *d = opendir(RT_DIR_CARD "/day");
    struct dirent *en;
    if (!d) return;
    while ((en = readdir(d)) != NULL) {
        const int date = atoi(en->d_name);
        if (date < 20200101 || date >= j->today) continue;
        seen++;
        if (!first || date < first) first = date;
    }
    closedir(d);
    if (seen < DAY_KEEP) return;
    day_path(old, sizeof(old), first);
    unlink(old);
}
static void day_flush(bool now_please)
{
    const rt_now_t now = rt_port_now();
    const int date = date_of(now.local_s);
    if (!S->card || !S->day) return;
    if (!now_please && S->day_n < DAY_BUF / 2 && now.ms - S->day_flush_ms < 60000 && date == S->day_date) return;
    S->day_flush_ms = now.ms;
    day_job_t j = { .text = psram(DAY_BUF), .today = date };
    if (!j.text) return;
    rt_port_lock();
    j.n = S->day_n;
    memcpy(j.text, S->day, j.n);
    S->day_n = 0;
    const int was = S->day_date;
    S->day_date = date;
    if (date != was) { S->day_bytes = 0; if (rt_svc_on()) day_open(now, false); }     /* midnight: the new file stands alone */
    rt_port_unlock();
    if (j.n) {
        day_path(j.path, sizeof(j.path), was);
        rt_port_files(true, day_job, &j);
        if (j.ok && date == was) S->day_bytes = j.size;
    }
    heap_caps_free(j.text);
    if (date && date != was) rt_port_files(true, day_old_job, &j);
}

/* ----------------------------------------------------------------- events -- */

/* Lock held. */
static void take(const rt_event_t *ev, rt_now_t now)
{
    rt_engine_event(&S->e, now, ev);
    if (!S->e.on) return;
    /* The clock was set, or moved: the log says so once. */
    const int64_t off = now.local_s ? now.local_s * 1000 - now.ms : 0;
    if (off && llabs(off - S->day_offset) > 3000) {
        char line[64];
        day_put(line, rt_day_clock(now, false, line, sizeof(line)));
        S->day_offset = off;
    }
    switch (ev->kind) {
    case RT_EV_LISTEN:
        if (ev->cats == S->day_mask && now.ms - S->day_listen_ms < 60000) return;
        S->day_mask = ev->cats;
        S->day_listen_ms = now.ms;
        break;
    case RT_EV_FIX:
        if (S->fix_ms && now.ms - S->fix_ms < 60000 && rt_far_m(S->fix_lat, S->fix_lon, ev->lat, ev->lon) < 30) return;
        S->fix_ms = now.ms; S->fix_lat = ev->lat; S->fix_lon = ev->lon;
        break;
    case RT_EV_AIR:
        if ((now.ms / 1000 + ev->id) % 15 >= 5) return;
        break;
    default:
        if (!rt_feed_log(&S->feed, ev, now.ms)) return;
        break;
    }
    day_event(ev, now.ms);
}
void rt_svc_event(const rt_event_t *ev)
{
    if (!S) return;
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    take(ev, now);
    rt_port_unlock();
}
void rt_svc_advert(const uint8_t addr[6], uint8_t type, int rssi, const uint8_t *data, size_t len, int64_t ms)
{
    rt_event_t ev;
    if (!S) return;
    rt_port_lock();
    if (rt_feed_advert(&S->feed, ms, addr, type, rssi, data, len, &ev)) take(&ev, rt_port_now());
    rt_port_unlock();
}
void rt_svc_ap(const uint8_t bssid[6], const char *ssid, int rssi)
{
    rt_event_t ev;
    if (!S) return;
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    if (rt_feed_ap(&S->feed, now.ms, bssid, ssid, rssi, &ev)) take(&ev, now);
    rt_port_unlock();
}
void rt_svc_node(uint32_t id, const char *name, uint32_t heard)
{
    rt_event_t ev;
    if (!S) return;
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    if (rt_feed_node(&S->feed, now.ms, id, name, heard, &ev)) take(&ev, now);
    rt_port_unlock();
}
void rt_svc_alert(const same_alert_t *a, const same_options_t *o)
{
    rt_event_t ev;
    if (!S) return;
    rt_port_lock();
    if (rt_feed_alert(&S->feed, a, o, &ev)) take(&ev, rt_port_now());
    rt_port_unlock();
}
void rt_svc_press(const aprs_packet_t *p, int n, bool fix, double lat, double lon, int64_t now_us)
{
    rt_event_t ev;
    if (!S) return;
    rt_port_lock();
    if (rt_feed_press(&S->feed, p, n, fix, lat, lon, now_us, &ev)) take(&ev, rt_port_now());
    rt_port_unlock();
}
void rt_svc_said(const char *app, uint32_t type, const void *data, size_t len)
{
    rt_event_t ev;
    if (!S) return;
    rt_port_lock();
    if (rt_feed_said(&S->feed, app, type, data, len, &ev)) take(&ev, rt_port_now());
    rt_port_unlock();
}
unsigned rt_svc_needs(void)
{
    if (!S || !rt_svc_on()) return 0;
    rt_port_lock();
    const unsigned n = rt_engine_needs(&S->e);
    rt_port_unlock();
    return n;
}

/* ------------------------------------------------------------------ steps -- */

/* Lock held, on whichever task fed the engine: only hands the step on. */
static rt_act_t act(void *ctx, rt_engine_t *e, int slot, const rt_stmt_t *s, char *res, size_t cap)
{
    (void)ctx;
    for (int i = 0; i < JOBS; i++) {
        job_t *j = &S->job[i];
        if (j->state != J_FREE) continue;
        *j = (job_t){ .slot = (uint8_t)slot, .s = *s, .ms = e->now.ms };
        snprintf(j->name, sizeof(j->name), "%s", e->slot[slot].r.name);
        snprintf(j->why, sizeof(j->why), "%s", e->slot[slot].why);
        const bool ui = s->verb == RT_V_NOTIFY || s->verb == RT_V_ALERT || s->verb == RT_V_BEEP || s->verb == RT_V_OPEN ||
                        s->verb == RT_V_HOME || s->verb == RT_V_P25_PROFILE || s->verb == RT_V_APP_DO;
        j->state = ui ? J_UI : J_TASK;
        if (ui) s_ui = true;
        return RT_ACT_LATER;
    }
    snprintf(res, cap, "too many steps at once");
    return RT_ACT_FAILED;
}
static void ask(void *ctx, rt_engine_t *e, int slot)
{
    (void)ctx;
    for (int i = 0; i < JOBS; i++) {
        job_t *j = &S->job[i];
        if (j->state != J_FREE) continue;
        *j = (job_t){ .slot = (uint8_t)slot, .ask = true, .ms = e->now.ms };
        snprintf(j->name, sizeof(j->name), "%s", e->slot[slot].r.name);
        snprintf(j->why, sizeof(j->why), "%s", e->slot[slot].pend_why);
        j->state = J_UI;
        s_ui = true;
        return;
    }
}
static void answered(job_t *j, bool ok, const char *why)
{
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    const int slot = j->slot;
    j->state = J_FREE;                          /* first: the next step may need the place */
    rt_engine_done(&S->e, now, slot, ok, why);
    rt_port_unlock();
}

static void chosen(uint32_t item, int action)
{
    if (!S || action < 0) return;
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    rt_engine_answer(&S->e, now, (int)item, action == 0);
    rt_port_unlock();
}

void rt_svc_ui(void)
{
    if (!S || !s_ui) return;
    job_t *j = NULL;
    rt_port_lock();
    for (int i = 0; i < JOBS; i++) if (S->job[i].state == J_UI && (!j || S->job[i].ms < j->ms)) j = &S->job[i];
    if (!j) s_ui = false;
    rt_port_unlock();
    if (!j) return;
    ls_notice_t n = { .hue = TUI_CYAN, .accent = TUI_CYAN, .screen = -1, .steady = true };
    snprintf(n.title, sizeof(n.title), "%.19s", j->name);
    if (j->ask) {
        snprintf(n.body, sizeof(n.body), "Wants to open another app: %.80s", j->why);
        snprintf(n.actions[0], sizeof(n.actions[0]), "TAKE");
        snprintf(n.actions[1], sizeof(n.actions[1]), "SKIP");
        n.accent = TUI_YELLOW;
        n.item = j->slot;
        n.activate = chosen;
        ls_notify_post_hold(&n, 30);
        j->state = J_FREE;
        return;
    }
    char why[64] = "";
    bool ok = true;
    switch (j->s.verb) {
    case RT_V_NOTIFY: case RT_V_ALERT:
        snprintf(n.body, sizeof(n.body), "%s", j->s.text);
        if (j->s.verb == RT_V_NOTIFY) ls_notify_post_quiet(&n);
        else {
            n.accent = TUI_RED;
            n.quiet = true;                     /* the sound is ours: vibrate only when the rule says so */
            ls_notify_post_hold(&n, 15);
            rt_port_sound(true, j->s.opts & 1);
        }
        break;
    case RT_V_BEEP: rt_port_sound(true, false); break;
    case RT_V_APP_DO: {
        char app[24];
        const char *word = strchr(j->s.text, '/');
        snprintf(app, sizeof(app), "%.*s", word ? (int)(word - j->s.text) : 0, j->s.text);
        ok = word && rt_port_app_do(app, word + 1);
        if (!ok) snprintf(why, sizeof(why), "%s is not running, or not listening", app);
        break;
    }
    case RT_V_HOME: rt_port_home(); break;
    case RT_V_OPEN: ok = rt_port_app(j->s.text); if (!ok) snprintf(why, sizeof(why), "no app named %.30s", j->s.text); break;
    case RT_V_P25_PROFILE:
        ok = rt_port_app("p25");
        if (!ok) { snprintf(why, sizeof(why), "P25 is not on this board"); break; }
        j->state = J_P25;                       /* the profile loads once P25 is up */
        return;
    default: break;
    }
    answered(j, ok, why);
}

static bool log_line(const job_t *j)
{
    char line[200];
    const rt_now_t now = rt_port_now();
    const int d = date_of(now.local_s), m = (int)(now.local_s % 86400);
    write_t w = { .text = line, .append = true };
    if (d) w.n = (size_t)snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d, %s, %s\n", d / 10000, d / 100 % 100, d % 100, m / 3600, m / 60 % 60, m % 60, j->name, j->why);
    else w.n = (size_t)snprintf(line, sizeof(line), "up %ds, %s, %s\n", (int)(now.ms / 1000), j->name, j->why);
    snprintf(w.path, sizeof(w.path), "%s/logs/%s.txt", RT_DIR_CARD, j->s.text);
    rt_port_files(true, write_job, &w);
    return w.ok;
}

static void do_jobs(void)
{
    for (int i = 0; i < JOBS; i++) {
        job_t *j = &S->job[i];
        char why[64] = "";
        bool ok = true;
        if (j->state == J_P25) {
            const int r = rt_port_p25(j->s.text, !j->ask, why, sizeof(why));
            j->ask = true;                      /* asked for once */
            if (r) answered(j, r > 0, why);
            continue;
        }
        if (j->state != J_TASK) continue;
        if (j->s.verb == RT_V_LOG) {
            ok = S->card && log_line(j);
            if (!ok) snprintf(why, sizeof(why), S->card ? "the card did not take the line" : "no memory card for the log");
        } else rt_port_sweep(j->s.verb == RT_V_SWEEP_START ? j->s.n[0].v : 0, j->s.verb == RT_V_SWEEP_START);
        answered(j, ok, why);
    }
}

/* ---------------------------------------------------------------- dry run -- */

static void dry_note(void *ctx, rt_engine_t *e, const rt_hist_t *h)
{
    (void)ctx; (void)e;
    rt_dry_t *d = &S->dry;
    if (strcmp(h->name, d->name)) return;
    rt_port_lock();
    if (d->count[h->outcome] < 65535) d->count[h->outcome]++;
    if (h->times > 1 && d->rows) d->rows--;
    if (d->rows == RT_HISTORY) { memmove(d->row, d->row + 1, sizeof(d->row[0]) * (RT_HISTORY - 1)); d->rows--; }
    d->row[d->rows++] = *h;
    rt_port_unlock();
}
static void dry_ask(void *ctx, rt_engine_t *e, int slot) { (void)ctx; e->slot[slot].pend = RT_P_NONE; }

static void dry_free(void)
{
    heap_caps_free(S->de);
    heap_caps_free(S->dr);
    heap_caps_free(S->dbuf);
    S->de = NULL; S->dr = NULL; S->dbuf = NULL;
}

bool rt_svc_dry(const rt_routine_t *r)
{
    if (!S || S->dry.running) return false;
    static const rt_host_t HOST = { .ask = dry_ask, .note = dry_note };
    dry_free();
    S->de = psram(sizeof(*S->de));
    S->dr = psram(sizeof(*S->dr));
    S->dbuf = psram(DRY_CHUNK + DAY_BUF);
    if (!S->de || !S->dr || !S->dbuf) { dry_free(); return false; }
    rt_engine_init(S->de, &HOST);
    rt_port_lock();
    memset(&S->dry, 0, sizeof(S->dry));
    snprintf(S->dry.name, sizeof(S->dry.name), "%s", r->name);
    S->dry.needs = rt_routine_needs(r);
    S->dry_slot = rt_engine_add(S->de, "dry", r, NULL);
    rt_set_enabled(&S->de->slot[S->dry_slot].r, true);
    /* The others too: one may run it, or wait for it. */
    for (int i = 0; i < RT_ROUTINES; i++)
        if (S->e.slot[i].used && !S->e.slot[i].bad && strcmp(S->e.slot[i].r.name, r->name)) rt_engine_add(S->de, "", &S->e.slot[i].r, NULL);
    rt_engine_places(S->de, S->e.place, S->e.places);
    S->de->metric = S->e.metric;
    S->dry_at = 0;
    S->dry_phase = 0;
    S->dry.running = true;
    rt_port_unlock();
    rt_replay_begin(S->dr, S->de);
    return true;
}
void rt_svc_dry_get(rt_dry_t *out)
{
    if (!S) { memset(out, 0, sizeof(*out)); return; }
    rt_port_lock();
    *out = S->dry;
    rt_port_unlock();
}

typedef struct { char path[96]; long at, size; size_t n; } chunk_t;
static void chunk_job(void *ctx)
{
    chunk_t *c = ctx;
    FILE *f = fopen(c->path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    c->size = ftell(f);
    if (!fseek(f, c->at, SEEK_SET)) c->n = fread(S->dbuf, 1, DRY_CHUNK, f);
    fclose(f);
}
/* A piece of the day each time round, so the rules that are on keep running. */
static void dry_step(void)
{
    if (!S->dry.running) return;
    size_t n = 0;
    if (S->dry_phase == 0) {
        chunk_t c = { .at = S->dry_at };
        if (S->card) { day_path(c.path, sizeof(c.path), S->day_date); rt_port_files(true, chunk_job, &c); }
        n = c.n;
        while (n && n < (size_t)c.size - (size_t)c.at && S->dbuf[n - 1] != '\n') n--;   /* whole lines */
        S->dry_at += (long)n;
        S->dry.percent = c.size ? (uint8_t)(S->dry_at * 95 / c.size) : 95;
        if (!n) S->dry_phase = 1;
    }
    if (S->dry_phase == 1) {                    /* and what has not reached the card */
        rt_port_lock();
        n = S->day_n;
        memcpy(S->dbuf, S->day, n);
        rt_port_unlock();
        S->dry_phase = 2;
    }
    /* The rows go into S->dry as they come; the screen copies them whole. */
    rt_replay_text(S->dr, S->dbuf, n);
    if (S->dry_phase != 2) return;
    rt_replay_end(S->dr);
    rt_port_lock();
    memcpy(S->dry.heard_s, S->dr->heard_s, sizeof(S->dry.heard_s));
    S->dry.gps_s = S->dr->gps_s;
    S->dry.total_s = S->dr->total_s;
    S->dry.first_s = S->dr->first_s;
    S->dry.last_s = S->dr->last_s;
    S->dry.empty = !S->dr->lines;
    S->dry.percent = 100;
    S->dry.running = false;
    S->dry.done = true;
    rt_port_unlock();
    dry_free();
}

/* ------------------------------------------------------------ the service -- */

void rt_svc_power(bool on)
{
    if (!S || rt_svc_on() == on) return;
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    rt_engine_power(&S->e, now, on);
    s_on = on;
    if (on) day_open(now, true);
    rt_port_unlock();
    /* A SWEEP it started must not outlive it. */
    if (!on) rt_port_sweep(-1, false);
    S->flag_dirty = true;
}

void rt_svc_tick(void)
{
    if (!S) return;
    if (!S->ready) {
        int on = -1;
        load_all();
        rt_port_files(false, flag_job, &on);
        S->ready = true;
        if (on > 0) { rt_svc_power(true); S->flag_dirty = false; }
        const rt_event_t boot = { .kind = RT_EV_BOOT };
        rt_svc_event(&boot);                    /* off: nobody listens */
    }
    if (rt_port_card() != S->card) {
        write_changes();
        load_all();                             /* a card came or went: its rules with it */
        if (rt_svc_on()) { rt_port_lock(); rt_engine_power(&S->e, rt_port_now(), true); rt_port_unlock(); }
    }
    write_changes();
    do_jobs();
    const rt_now_t now = rt_port_now();
    if (now.ms - S->ticked_ms >= 1000) {
        S->ticked_ms = now.ms;
        rt_port_lock();
        S->e.metric = !rt_port_imperial();
        rt_h12 = rt_port_h12();
        rt_engine_tick(&S->e, now);
        rt_port_unlock();
    }
    if (rt_svc_on()) day_flush(false);
    dry_step();
}

bool rt_svc_start(void)
{
    static const rt_host_t HOST = { .act = act, .ask = ask };
    if (S) return true;
    svc_t *s = psram(sizeof(*s));
    if (!s || !(s->day = psram(DAY_BUF))) { heap_caps_free(s); return false; }
    rt_engine_init(&s->e, &HOST);
    S = s;
    rt_port_start();
    return true;
}
void rt_svc_boot(void) { (void)rt_svc_start(); }

/* ----------------------------------------------------- changes by the user -- */

static void file_for(const char *name, char *out, size_t cap)
{
    char base[21];
    int n = 0;
    for (const char *p = name; *p && n < 20; p++) {
        const char c = (char)tolower((unsigned char)*p);
        if (isalnum((unsigned char)c)) base[n++] = c;
        else if (n && base[n - 1] != '_') base[n++] = '_';
    }
    while (n && base[n - 1] == '_') n--;
    if (!n) base[n++] = 'r';
    base[n] = 0;
    for (int k = 1;; k++) {
        bool used = false;
        if (k == 1) snprintf(out, cap, "%s.lsr", base);
        else snprintf(out, cap, "%.17s_%d.lsr", base, k);
        for (int i = 0; i < RT_ROUTINES; i++) used |= S->e.slot[i].used && !strcmp(S->e.slot[i].file, out);
        if (!used) return;
    }
}

int rt_svc_keep(int slot, const rt_routine_t *r, char *why, size_t cap)
{
    rt_err_t err;
    if (cap) why[0] = 0;
    if (!S) { snprintf(why, cap, "ROUTINES isn't running"); return -1; }
    if (!rt_check(r, &err)) { snprintf(why, cap, "%s", err.msg); return -1; }
    rt_port_lock();
    for (int i = 0; i < RT_ROUTINES; i++)
        if (i != slot && S->e.slot[i].used && !strcmp(S->e.slot[i].r.name, r->name)) {
            rt_port_unlock();
            snprintf(why, cap, "another routine has that name");
            return -1;
        }
    if (slot >= 0 && S->e.slot[slot].used) rt_engine_set(&S->e, slot, r);
    else {
        char file[40];
        file_for(r->name, file, sizeof(file));
        slot = rt_engine_add(&S->e, file, r, NULL);
        if (slot >= 0) S->internal[slot] = !S->card;
    }
    if (slot >= 0) S->dirty[slot] = true;
    else snprintf(why, cap, "%d routines at most", RT_ROUTINES);
    rt_port_unlock();
    return slot;
}

void rt_svc_delete(int slot)
{
    if (!S || slot < 0 || slot >= RT_ROUTINES) return;
    rt_port_lock();
    if (S->e.slot[slot].used)
        for (int i = 0; i < 4; i++) if (!S->gone[i][0]) {
            char path[64];
            snprintf(path, sizeof(path), "%s/%s", S->internal[slot] ? RT_DIR_BOARD : RT_DIR_CARD, S->e.slot[slot].file);
            memcpy(S->gone[i], path, sizeof(path));
            break;
        }
    S->dirty[slot] = false;
    rt_engine_drop(&S->e, slot);
    rt_port_unlock();
}

bool rt_svc_enable(int slot, bool on)
{
    if (!S || slot < 0 || slot >= RT_ROUTINES) return false;
    rt_routine_t *r = psram(sizeof(*r));
    if (!r) return false;
    rt_port_lock();
    const bool ok = S->e.slot[slot].used && !S->e.slot[slot].bad;
    if (ok) {
        *r = S->e.slot[slot].r;
        rt_set_enabled(r, on);
        rt_engine_set(&S->e, slot, r);
        S->dirty[slot] = true;
    }
    rt_port_unlock();
    heap_caps_free(r);
    return ok;
}

bool rt_svc_fire(int slot)
{
    if (!S) return false;
    const rt_now_t now = rt_port_now();
    rt_port_lock();
    const bool ok = rt_engine_fire(&S->e, now, slot, "run by hand");
    rt_port_unlock();
    return ok;
}

bool rt_svc_place(const rt_place_t *p, char *why, size_t cap)
{
    if (!S || !rt_word_ok(p->name, sizeof(p->name))) { snprintf(why, cap, "a place name has only letters, digits, _ and -"); return false; }
    rt_port_lock();
    int at = 0;
    while (at < S->e.places && strcmp(S->e.place[at].name, p->name)) at++;
    const bool ok = at < RT_PLACES;
    if (ok) {
        S->e.place[at] = *p;
        if (at == S->e.places) S->e.places++;
        S->places_dirty = true;
    } else snprintf(why, cap, "%d places at most", RT_PLACES);
    rt_port_unlock();
    return ok;
}
void rt_svc_place_drop(const char *name)
{
    if (!S) return;
    rt_port_lock();
    for (int i = 0; i < S->e.places; i++) if (!strcmp(S->e.place[i].name, name)) {
        memmove(&S->e.place[i], &S->e.place[i + 1], sizeof(rt_place_t) * (size_t)(S->e.places - i - 1));
        S->e.places--;
        S->places_dirty = true;
        break;
    }
    rt_port_unlock();
}

/* ---------------------------------------------------------------- console -- */

static int find(const char *s)
{
    char *end;
    const long n = strtol(s, &end, 10);
    int at = -1;
    if (!S) return -1;
    rt_port_lock();
    if (!*end && n >= 1 && n <= RT_ROUTINES && S->e.slot[n - 1].used) at = (int)n - 1;
    else for (int i = 0; i < RT_ROUTINES && at < 0; i++) if (S->e.slot[i].used && rt_named(s, S->e.slot[i].r.name)) at = i;
    rt_port_unlock();
    return at;
}

static const char *state_word(const rt_slot_t *s, rt_now_t now)
{
    return s->bad ? "MISTAKE" : !rt_enabled(&s->r) ? "off" : s->running ? "running" : s->pend == RT_P_ASK ? "asking" : s->pend ? "waiting"
         : s->level ? "active" : now.ms < s->cool_ms ? "resting" : "armed";
}

static void show(int i)
{
    rt_slot_t *s = &S->e.slot[i];
    char line[160], fact[64];
    rt_port_lock();
    printf("ROUTINE %s   (%s%s)\n", s->r.name, S->internal[i] ? "on the board: " : "", s->file);
    if (s->bad) printf("  line %d: %s\n", s->err.line, s->err.msg);
    for (int k = 0; k < s->r.lines; k++) {
        const rt_stmt_t *q = &s->r.st[k];
        rt_write_line(q, line, sizeof(line));
        if (q->kind == RT_WHEN || q->kind == RT_IF) {
            const rt_truth_t t = rt_engine_truth(&S->e, i, k, fact, sizeof(fact));
            printf("  %-44s now %s%s%s\n", line, t == RT_TRUE ? "true" : t == RT_FALSE ? "false" : "unknown", fact[0] ? ", " : "", fact);
        } else printf("  %s\n", line);
    }
    rt_port_unlock();
}

void rt_needs_text(const rt_routine_t *r, char *out, size_t cap)
{
    static const struct { unsigned bit; const char *what; } W[] = {
        { RT_N_BLE, "Bluetooth" }, { RT_N_WIFI, "Wi-Fi" }, { RT_N_GPS, "GPS" }, { RT_N_SPACE, "a card" },
        { RT_N_AIR, "ADS-B open" }, { RT_N_P25, "P25 open" }, { RT_N_PAGE, "FM on a pager channel" },
        { RT_N_MESH | RT_N_NODE, "the mesh running" }, { RT_N_WX, "FM on the weather channel" }, { RT_N_PRESS, "FM on APRS" },
    };
    const unsigned need = rt_routine_needs(r);
    int left = 0;
    size_t c = 0;
    for (size_t i = 0; i < sizeof(W) / sizeof(W[0]); i++) left += (need & W[i].bit) != 0;
    if (cap) out[0] = 0;
    for (size_t i = 0; i < sizeof(W) / sizeof(W[0]) && c < cap; i++) {
        if (!(need & W[i].bit)) continue;
        c += (size_t)snprintf(out + c, cap - c, "%s%s", !c ? "Needs " : --left > 1 ? ", " : " and ", W[i].what);
    }
}
bool rt_svc_why(const rt_engine_t *e, int slot, char *out, size_t cap)
{
    const rt_slot_t *s = &e->slot[slot];
    out[0] = 0;
    if (!s->used) return false;
    if (s->bad) { snprintf(out, cap, "line %d: %s", s->err.line, s->err.msg); return false; }
    if (!rt_enabled(&s->r)) { snprintf(out, cap, "it is switched off"); return false; }
    if (!e->on) { snprintf(out, cap, "routines are off"); return false; }
    rt_port_trouble(rt_routine_needs(&s->r), out, cap);
    if (out[0]) return true;
    if (!s->tried_ms) {
        char fact[64];
        const int w = rt_find(&s->r, RT_WHEN);
        if (w >= 0) rt_engine_truth(e, slot, w, fact, sizeof(fact)); else fact[0] = 0;
        if (fact[0]) snprintf(out, cap, "now: %s", fact);
        return false;
    }
    if (s->outcome < RT_O_IF && s->outcome != RT_O_FAILED) return false;
    if (s->outcome == RT_O_COOLDOWN) {
        const int left = (int)((s->cool_ms - e->now.ms + 999) / 1000);
        if (left > 0) snprintf(out, cap, "rests %d:%02d more", left / 60, left % 60); else snprintf(out, cap, "it was resting");
        return false;
    }
    for (int i = 0; i < RT_HISTORY; i++) {
        const rt_hist_t *h = rt_engine_history(e, i);
        if (!h) break;
        if (!strcmp(h->name, s->r.name)) { snprintf(out, cap, "%s", h->note); break; }
    }
    return false;
}
static void hist_line(const rt_hist_t *h, rt_now_t now)
{
    char when[24];
    rt_ago(when, sizeof(when), now, h->ms, h->local_s);
    printf("  %-10s %-9s %-24s %s%s%s", when, rt_outcome_word(h->outcome), h->name, h->why, h->note[0] ? " / " : "", h->note);
    if (h->times > 1) printf("  x%d", h->times);
    printf("\n");
}

int routine_console_command(int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "list";
    char why[128] = "";
    if (!rt_svc_start()) { printf("routine: no memory\n"); return 1; }
    for (int i = 0; i < 40 && !S->ready; i++) usleep(100000);
    const int at = argc > 2 ? find(argv[2]) : -1;
    const rt_now_t now = rt_port_now();
    if (!strcmp(op, "list")) {
        printf("routines are %s, %d on %s\n", rt_svc_on() ? "ON" : "OFF", S->e.count, S->card ? "the card" : "the board");
        for (int i = 0; i < RT_ROUTINES; i++) {
            rt_port_lock();
            const rt_slot_t *s = &S->e.slot[i];
            const bool used = s->used;
            char ago[24] = "never";
            if (s->fired_ms) rt_ago(ago, sizeof(ago), now, s->fired_ms, s->fired_local_s);
            if (used) printf(" %2d %-8s %-32s ran %u, last %s\n", i + 1, state_word(s, now), s->r.name, (unsigned)s->fired, ago);
            if (used) rt_svc_why(&S->e, i, why, sizeof(why));
            if (used && why[0]) printf("    %s\n", why);
            rt_port_unlock();
        }
        if (S->note[0]) printf("%s\n", S->note);
    } else if (!strcmp(op, "on") || !strcmp(op, "off")) {
        if (argc > 2) {
            if (at < 0) { printf("routine: no '%s'\n", argv[2]); return 1; }
            if (!rt_svc_enable(at, !strcmp(op, "on"))) { printf("routine: fix its mistake first\n"); return 1; }
        } else rt_svc_power(!strcmp(op, "on"));
        printf("routine: %s\n", op);
    } else if (!strcmp(op, "show") || !strcmp(op, "test")) {
        if (at < 0) { printf("routine: %s <number or name>\n", op); return 1; }
        show(at);
    } else if (!strcmp(op, "fire")) {
        if (at < 0 || !rt_svc_fire(at)) { printf("routine: could not run it\n"); return 1; }
        printf("routine: running\n");
    } else if (!strcmp(op, "delete")) {
        if (at < 0) { printf("routine: delete <number or name>\n"); return 1; }
        rt_svc_delete(at);
        printf("routine: deleted\n");
    } else if (!strcmp(op, "log")) {
        rt_hist_t h;
        for (int i = RT_HISTORY - 1; i >= 0; i--) {
            rt_port_lock();
            const rt_hist_t *p = rt_engine_history(&S->e, i);
            if (p) h = *p;
            rt_port_unlock();
            if (p) hist_line(&h, now);
        }
        /* And the ones it says nothing about: what each is waiting for. */
        for (int i = 0, n = 0; i < RT_ROUTINES; i++) {
            char name[RT_NAME_CAP], c[100] = "";
            rt_port_lock();
            const rt_slot_t *s = &S->e.slot[i];
            const bool quiet = s->used && !s->tried_ms;
            if (quiet) {
                snprintf(name, sizeof(name), "%s", s->bad ? s->file : s->r.name);
                if (!s->bad) rt_write_clause(&s->r.st[rt_find(&s->r, RT_WHEN)], c, sizeof(c));
                rt_svc_why(&S->e, i, why, sizeof(why));
            }
            rt_port_unlock();
            if (!quiet) continue;
            if (!n++) printf("has not happened yet:\n");
            printf("  %-24s %s%s%s\n", name, c, c[0] && why[0] ? " / " : "", why);
        }
    } else if (!strcmp(op, "dry")) {
        rt_routine_t *r = at >= 0 ? psram(sizeof(*r)) : NULL;
        rt_dry_t *d = psram(sizeof(*d));
        if (!r || !d) { printf("routine: dry <number or name>\n"); heap_caps_free(r); heap_caps_free(d); return 1; }
        rt_port_lock();
        *r = S->e.slot[at].r;
        rt_port_unlock();
        if (S->e.slot[at].bad || !rt_svc_dry(r)) printf("routine: can't do a dry run now\n");
        else {
            do { usleep(200000); rt_svc_dry_get(d); } while (d->running);
            if (d->empty) printf("nothing is logged for today yet\n");
            else {
                printf("today so far: would run %d, held back %d. Listened: Bluetooth %dm, Wi-Fi %dm, GPS %dm of %dm\n", d->count[RT_O_FIRED],
                       d->count[RT_O_IF] + d->count[RT_O_COOLDOWN] + d->count[RT_O_HOURS] + d->count[RT_O_ELSE], (int)d->heard_s[RT_S_BLE] / 60, (int)d->heard_s[RT_S_WIFI] / 60,
                       (int)d->gps_s / 60, (int)d->total_s / 60);
                for (int i = 0; i < d->rows; i++) hist_line(&d->row[i], (rt_now_t){ d->row[i].ms + 7200000, d->last_s });
            }
        }
        heap_caps_free(r);
        heap_caps_free(d);
    } else if (!strcmp(op, "new") && argc > 2) {
        /* routine new "ROUTINE Name | WHEN boot | DO notify 'Hello'" */
        char *t = psram(RT_FILE_MAX);
        rt_routine_t *r = psram(sizeof(*r));
        rt_err_t err = { 0 };
        size_t n = 0;
        if (!t || !r) { heap_caps_free(t); heap_caps_free(r); return 1; }
        for (int i = 2; i < argc; i++)
            for (const char *p = argv[i]; ; p++) {
                if (n + 2 >= RT_FILE_MAX) break;
                if (!*p) { t[n++] = ' '; break; }
                t[n++] = *p == '|' ? '\n' : *p == '\'' ? '"' : *p;
            }
        const bool ok = rt_parse(t, n, r, &err) && rt_svc_keep(find(r->name), r, why, sizeof(why)) >= 0;
        if (ok) printf("routine: kept %s\n", r->name);
        else if (err.msg[0]) printf("routine: line %d: %s\n", err.line, err.msg);
        else printf("routine: %s\n", why);
        heap_caps_free(t);
        heap_caps_free(r);
        return ok ? 0 : 1;
    } else if (!strcmp(op, "example")) {
        const int n = argc > 2 ? atoi(argv[2]) : 0;
        if (n < 1 || n > rt_examples_count) { for (int i = 0; i < rt_examples_count; i++) printf(" %d %s\n", i + 1, rt_examples[i].what); return 0; }
        rt_routine_t *r = psram(sizeof(*r));
        bool ok = r && rt_parse(rt_examples[n - 1].text, strlen(rt_examples[n - 1].text), r, NULL);
        if (ok) rt_set_enabled(r, false);
        const int at = ok ? rt_svc_keep(find(r->name), r, why, sizeof(why)) : -1;
        if (at >= 0) printf("routine: added as %d, switched off. routine on %d switches it on\n", at + 1, at + 1);
        else printf("routine: %s\n", why);
        heap_caps_free(r);
    } else if (!strcmp(op, "place")) {
        if (argc >= 4) {
            rt_place_t p = { .r = { 8000, RT_U_M } };
            char line[96] = "";
            double la, lo;
            if (!strcmp(argv[3], "here")) {
                if (!rt_port_fix(&la, &lo)) { printf("routine: no GPS fix\n"); return 1; }
                snprintf(line, sizeof(line), "%.23s %.5f %.5f %.12s", argv[2], la, lo, argc > 4 ? argv[4] : "800m");
            } else if (!strcmp(argv[3], "delete")) { rt_svc_place_drop(argv[2]); return 0; }
            else if (argc >= 6) snprintf(line, sizeof(line), "%.23s %.16s %.16s %.12s", argv[2], argv[3], argv[4], argv[5]);
            rt_err_t err = { 0 };
            if (rt_places_parse(line, strlen(line), &p, 1, &err) != 1 || !rt_svc_place(&p, why, sizeof(why))) { printf("routine: %s\n", err.msg[0] ? err.msg : why); return 1; }
        }
        rt_port_lock();
        for (int i = 0; i < S->e.places; i++) printf(" %-20s %.5f %.5f  %d m\n", S->e.place[i].name, S->e.place[i].lat, S->e.place[i].lon, (int)rt_metres(&S->e.place[i].r));
        rt_port_unlock();
    } else {
        printf("routine list | on | off | on <n> | off <n> | show <n> | fire <n> | dry <n> | log | delete <n>\n"
               "routine new \"ROUTINE Name | WHEN time every 1m | DO notify 'Hi'\" | example [n]\n"
               "routine place <name> here [800m] | place <name> <lat> <lon> <radius> | place <name> delete\n");
        return strcmp(op, "help") ? 1 : 0;
    }
    return 0;
}

#ifdef ESP_PLATFORM
void routine_console_register(void)     /* a build without modules: no loader to start the service */
{
    int on = -1;
    rt_port_files(false, flag_job, &on);
    if (on > 0) rt_svc_start();
    const esp_console_cmd_t c = { .command = "routine", .help = "ROUTINES: list | on | off | show | fire | dry | log | new | example | place", .func = &routine_console_command };
    esp_console_cmd_register(&c);
}
#endif
