/* GPS: the app you open outdoors.
 *
 *   HERE     where you are, large, written the way you want to say it; how
 *            fast, how high, which way, and what is left of the day.
 *   SKY      the satellites over your head, whose they are, and how well
 *            each one is heard.
 *   TRIP     how far, how long, how high since you set out, drawn as it goes.
 *   TRACKS   the walks saved on the card.
 *
 * The trip is kept by a small task of its own, so it goes on counting while
 * another app has the screen. Nothing here is drawn that was not received,
 * measured or worked out from a fix.
 */
#include "../../ls_tui_screen.h"
#include "../../../../lakeshark/core/ls_mem_plain.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "core/ls_task_reap.h"
#include "nvs.h"
#endif

#include "../../../../../app-sdk/lib/qrcodegen.h"
#include "../../ls_app.h"
#include "../../ls_braille.h"
#include "../../ls_compass_live.h"
#include "../../ls_coords.h"
#include "../../ls_deskframe.h"
#include "../../ls_deskui.h"
#include "../../ls_fieldkit.h"
#include "../../ls_geo.h"
#include "../../ls_keyboard.h"
#include "../../ls_map_ink.h"
#include "../../ls_map_marks.h"
#include "../../ls_map_share.h"
#include "../../ls_notes.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_quick.h"
#include "../../ls_route_live.h"
#include "../../ls_skyplot.h"
#include "../../ls_sun.h"
#include "../../ls_suntimes.h"
#include "../../ls_trip.h"
#include "../../ls_text.h"
#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "core/ls_nvs_safe.h"
#include "ls_gps.h"
#include "../../ls_radio_select.h"
#include "ls_location.h"
#include "ls_mesh.h"
#include "ls_track.h"
#include "ls_track_log.h"
#include "ls_tz.h"
#include "ls_textpack.h"

enum { PG_HERE, PG_SKY, PG_TRIP, PG_TRACKS, PG_N };
static const fk_tab_t TAB[PG_N] = {
    {"HERE", "--(+)--", TUI_GREEN}, {"SKY", "* . * .", TUI_YELLOW},
    {"TRIP", "o--/\\-->", TUI_CYAN}, {"TRACKS", "[=][=]", TUI_MAGENTA},
};
#define HUE (TAB[page].hue)

/* What a fix is worth on the ground: the receiver's dilution times the few
   metres an open-sky range is good to. Said as "about". */
#define ACCURACY_M_PER_HDOP 3.0f

#define TRAILS 56
#define TRAIL_N 60
#define TRAIL_MS 120000u
#define TRACKS 40
#define QR_MAX 5
#define QR_SIDE (QR_MAX * 4 + 17 + 8)
#define SUN_N 128

typedef struct { uint8_t sys, prn, n, at; uint32_t ms; struct { uint8_t el, az2; } p[TRAIL_N]; } trail_t;
typedef struct {
    char file[32];
    uint32_t size;
    int64_t when;                       /* the first point, or the file's own time */
    ls_trip_sum_t *sum;
    bool read, bad;
} track_t;
typedef struct {
    SemaphoreHandle_t lock;             /* the trip, the trails, the track list */
    ls_trip_t trip;
    trail_t trail[TRAILS];
    uint32_t trail_ms, sampled_ms;
    bool sampled, trailed;
    ls_gps_state_t heard;               /* the sampler's own copy */

    ls_gps_state_t g;                   /* the frame's */
    ls_compass_reading_t imu;
    ls_suntimes_t sun;
    int8_t sun_deg[SUN_N];              /* its height through the day, in degrees */
    time_t sun_at;
    double sun_lat, sun_lon;
    bool sun_ok;

    track_t track[TRACKS], next[TRACKS];
    int ntrack;
    bool listed;
    char job_file[40];
    char chunk[4096];

    ls_share_item_t share;
    char text[LS_SHARE_TEXT + 1];
    struct { char id[17]; int chan; } dest[LS_MESH_MAX_PEERS + LS_MESH_MAX_CHANNELS];
    ls_mesh_chan_t chan[LS_MESH_MAX_CHANNELS];
    int ndest, to;

    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX)], qr_tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX)];
    uint16_t qr_px[QR_SIDE * QR_SIDE];
    char qr_text[64];
    int qr_side;
    uint32_t qr_serial;

    struct { tui_rect r; int16_t id; } hit[96];
    int nhit;
    tui_rect tab[PG_N];
} app_t;
static app_t *G;

static uint8_t page, fmt;
static bool fmt_read, qr_on;
static int focus = -1, slot;
static int sat_sel = -1, sat_count;         /* sat_sel indexes the receiver's table */
static int tr_sel, tr_top;
static bool tr_moved;                       /* someone chose the row */
static atomic_bool s_shown, s_busy;
#ifdef ESP_PLATFORM
static atomic_bool s_sampling;
#endif
static char s_said[96];
static uint32_t s_said_ms;

enum { HIT_FMT = 100, HIT_SAT = 200, HIT_TRACK = 300, HIT_MORE_UP = 400, HIT_MORE_DOWN, HIT_QR };

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void say(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *f, ...)
{
    va_list v;
    va_start(v, f);
    vsnprintf(s_said, sizeof(s_said), f, v);
    va_end(v);
    s_said_ms = now_ms();
}
static void take(void) { if (G->lock) xSemaphoreTake(G->lock, portMAX_DELAY); }
static void give(void) { if (G->lock) xSemaphoreGive(G->lock); }
static void hit(tui_rect r, int id) { if (G->nhit < (int)(sizeof(G->hit) / sizeof(G->hit[0]))) { G->hit[G->nhit].r = r; G->hit[G->nhit++].id = (int16_t)id; } }
static bool fixed_now(const ls_gps_state_t *g) { return ls_gps_running() && g->alive && ls_gps_fix_current(g, esp_timer_get_time()); }
static float mps_of(const ls_gps_state_t *g) { return g->speed_kts * 0.514444f; }
static time_t utc_now(const ls_gps_state_t *g)
{
    if (g->utc_s) return (time_t)g->utc_s + (time_t)((uint32_t)(now_ms() - g->utc_ms) / 1000);
    const time_t t = time(NULL);
    return t > 1704067200 ? t : 0;
}

/* ---- the trip, counted behind every app ----------------------------------- */

static void sample(const ls_gps_state_t *g, uint32_t ms)
{
    take();
    if (g->fix) ls_trip_fix(&G->trip, ms, g->lat_deg, g->lon_deg, g->alt_m, mps_of(g), g->hdop);
    else ls_trip_blank(&G->trip, ms);
    G->sampled = true;
    G->sampled_ms = ms;
    if (!G->trailed || ms - G->trail_ms >= TRAIL_MS) {
        G->trailed = true;
        G->trail_ms = ms;
        for (int i = 0; i < g->sat_count && i < LS_GPS_MAX_SATS; i++) {
            const ls_gps_sat_t *s = &g->sats[i];
            if (!s->prn || s->elevation > 90 || s->azimuth >= 360 || !ls_sky_located(s->azimuth, s->elevation)) continue;
            trail_t *t = NULL, *old = &G->trail[0];
            for (int k = 0; k < TRAILS && !t; k++) {
                trail_t *c = &G->trail[k];
                if (c->n && c->sys == s->sys && c->prn == s->prn) t = c;
                else if (!c->n || (old->n && ms - c->ms > ms - old->ms)) old = c;
            }
            /* One that was gone an hour comes back somewhere else in the sky. */
            if (!t || ms - t->ms > 3600000u) { if (!t) t = old; memset(t, 0, sizeof(*t)); t->sys = s->sys; t->prn = s->prn; }
            t->p[t->at].el = s->elevation;
            t->p[t->at].az2 = (uint8_t)(s->azimuth / 2);
            t->at = (uint8_t)((t->at + 1) % TRAIL_N);
            if (t->n < TRAIL_N) t->n++;
            t->ms = ms;
        }
    }
    give();
}
#ifdef ESP_PLATFORM
static void sampler(void *arg)
{
    (void)arg;
    for (;;) {
        ls_gps_get(&G->heard);
        sample(&G->heard, now_ms());
        if (!s_shown && !ls_gps_running()) break;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    s_sampling = false;
    ls_task_retire_self();
}
#else
/* The simulator and the tests walk the clock themselves. */
void ls_scr_gps_sample(const ls_gps_state_t *g, uint32_t ms);
#endif
static bool ready(void)
{
    if (!G) {
#ifdef ESP_PLATFORM
        G = heap_caps_calloc(1, sizeof(*G), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        G = calloc(1, sizeof(*G));
#endif
        if (!G) return false;
        G->lock = xSemaphoreCreateMutex();
        ls_trip_reset(&G->trip);
    }
#ifdef ESP_PLATFORM
    if (!s_sampling) {
        s_sampling = true;
        if (xTaskCreateWithCaps(sampler, "gps_trip", 3584, NULL, 2, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) s_sampling = false;
    }
#endif
    return true;
}
#ifndef ESP_PLATFORM
void ls_scr_gps_sample(const ls_gps_state_t *g, uint32_t ms) { if (ready()) sample(g, ms); }
#endif

/* ---- the card -------------------------------------------------------------- */

typedef enum { JOB_LIST, JOB_EXPORT, JOB_CLEAR, JOB_STOP, JOB_DELETE } job_t;

static const char *track_dir(void)
{
#ifndef ESP_PLATFORM
    const char *d = getenv("LSSIM_TRACKS");
    if (d) return d;
#endif
    return "/sdcard/lakeshark";
}
static void read_track(track_t *t)
{
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", track_dir(), t->file);
#ifdef ESP_PLATFORM
    if (!t->sum) t->sum = ls_mem_plain(heap_caps_malloc(sizeof(*t->sum), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    if (!t->sum) t->sum = malloc(sizeof(*t->sum));
#endif
    FILE *f = t->sum ? fopen(path, "rb") : NULL;
    if (f) {
        ls_trip_sum_begin(t->sum);
        size_t n;
        while ((n = fread(G->chunk, 1, sizeof(G->chunk), f)) > 0) {
            ls_trip_sum_feed(t->sum, G->chunk, n);
#ifdef ESP_PLATFORM
            vTaskDelay(1);              /* the recorder shares this card */
#endif
        }
        t->bad = ferror(f) || !t->sum->points;
        fclose(f);
        if (t->sum->first) t->when = t->sum->first;
    } else t->bad = true;
    t->read = true;
}
/* Newest first; a file already read is not read again. */
static void list_tracks(void)
{
    int n = 0;
    DIR *d = opendir(track_dir());
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const size_t len = strlen(e->d_name);
            if (len < 5 || len >= sizeof(G->next[0].file) || strcasecmp(e->d_name + len - 4, ".gpx")) continue;
            char path[160];
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", track_dir(), e->d_name);
            if (stat(path, &st)) continue;
            track_t t = {.size = (uint32_t)st.st_size, .when = (int64_t)st.st_mtime};
            snprintf(t.file, sizeof(t.file), "%s", e->d_name);
            for (int i = 0; i < G->ntrack; i++)
                if (G->track[i].read && G->track[i].size == t.size && !strcmp(G->track[i].file, t.file)) t = G->track[i];
            int at = n;
            while (at > 0 && G->next[at - 1].when < t.when) at--;
            if (at >= TRACKS) continue;
            if (n == TRACKS) n--;
            memmove(&G->next[at + 1], &G->next[at], (size_t)(n - at) * sizeof(track_t));
            G->next[at] = t;
            n++;
        }
        closedir(d);
    }
    take();
    for (int i = 0; i < G->ntrack; i++) {       /* what is no longer there gives its memory back */
        bool kept = false;
        for (int k = 0; k < n; k++) kept |= G->next[k].sum && G->next[k].sum == G->track[i].sum;
        if (!kept) free(G->track[i].sum);
    }
    memcpy(G->track, G->next, sizeof(G->track));
    G->ntrack = n;
    G->listed = true;
    give();
    for (int i = 0; i < n; i++) if (!G->track[i].read) read_track(&G->track[i]);
    /* A card copied from another has one date on every file; the points
       themselves say when each was walked. */
    take();
    char chosen[32] = "";
    if (tr_sel < n) snprintf(chosen, sizeof(chosen), "%s", G->track[tr_sel].file);
    for (int i = 1; i < n; i++) {
        const track_t t = G->track[i];
        int at = i;
        while (at > 0 && G->track[at - 1].when < t.when) { G->track[at] = G->track[at - 1]; at--; }
        G->track[at] = t;
    }
    if (tr_moved) for (int i = 0; i < n; i++) if (!strcmp(G->track[i].file, chosen)) tr_sel = i;
    if (!tr_moved) tr_sel = 0;
    give();
}
static void run_job(job_t job)
{
    char path[80] = "";
    if (job == JOB_STOP) {
        ls_track_rec_stop();
        say("%s", ls_track_rec_requested() ? "Could not cancel the resume after a restart" : "Recording stopped");
    } else if (job == JOB_CLEAR) say("%s", ls_track_clear() ? "Recording cleared" : "Not cleared. Stop recording first.");
    else if (job == JOB_EXPORT) {
        const int n = ls_track_export(NULL, path, sizeof(path));
        const char *leaf = strrchr(path, '/');
        if (n > 0) say("Saved %d points as %s", n, leaf ? leaf + 1 : path);
        else say("%s", n == LS_TRACK_EXPORT_NO_LOG ? "Nothing recorded to save yet" : n ? "The card would not take it" : "The recording has no points yet");
    } else if (job == JOB_DELETE) {
        char full[160];
        snprintf(full, sizeof(full), "%s/%s", track_dir(), G->job_file);
        say(remove(full) ? "%s could not be deleted" : "%s deleted", G->job_file);
    }
    if (job == JOB_LIST || job == JOB_EXPORT || job == JOB_DELETE) list_tracks();
    s_busy = false;
}
#ifdef ESP_PLATFORM
static void worker(void *arg)
{
    run_job((job_t)(intptr_t)arg);
    ls_task_retire_self();
}
#endif
static bool work(job_t job)
{
    if (s_busy) { if (job != JOB_LIST) say("Still working on the card"); return false; }
    s_busy = true;
#ifdef ESP_PLATFORM
    if (xTaskCreateWithCaps(worker, "gps_card", 6144, (void *)(intptr_t)job, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_busy = false;
        say("No memory to work on the card");
        return false;
    }
#else
    run_job(job);
#endif
    return true;
}

/* ---- options ---------------------------------------------------------------- */

static void act_job(const ls_opt_t *o) { (void)work((job_t)o->arg); }
static const char *card_blocked(const ls_opt_t *o) { (void)o; return s_busy ? "Working on the card" : ls_track_rec_running() ? "Stop recording first" : NULL; }
static const char *card_busy(const ls_opt_t *o) { (void)o; return s_busy ? "Working on the card" : NULL; }
static void job_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", s_busy ? "working" : ls_track_points() ? "ready" : "nothing yet"); }
static double rule_value(const ls_opt_t *o)
{
    float move; uint32_t gap;
    ls_track_get_rule(&move, &gap);
    return o->arg == 1 ? gap : o->arg == 2 ? move * 3.28084f : move;
}
static void rule_set(const ls_opt_t *o, double v)
{
    float move; uint32_t gap;
    ls_track_get_rule(&move, &gap);
    ls_track_set_rule(o->arg == 1 ? move : (float)(o->arg == 2 ? v / 3.28084 : v), o->arg == 1 ? (uint32_t)v : gap);
}
static char s_reset_result[48];
static void reset_action(const ls_opt_t *o)
{
    (void)o;
    snprintf(s_reset_result, sizeof(s_reset_result), "%s", ls_gps_factory_reset() ? "Sent; set up again in a few seconds" : "No receiver to reset");
}
static void reset_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", s_reset_result); }
static const ls_opt_t RESET_OPT[] = {{.label = "YES, reset", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = reset_action, .show = reset_show}};
static const ls_opt_ctx_t RESET_CTX = {.name = "CONFIRM RESET", .job = -1, .radio = LS_RSEL_NONE, .menu_arrows = true, LS_OPT_ROWS(RESET_OPT)};
static const ls_opt_t CLEAR_OPT[] = {{.label = "YES, clear", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .arg = JOB_CLEAR, .act = act_job, .why_not = card_blocked, .show = job_show}};
static const ls_opt_ctx_t CLEAR_CTX = {.name = "CONFIRM CLEAR", .job = -1, .radio = LS_RSEL_NONE, .menu_arrows = true, LS_OPT_ROWS(CLEAR_OPT)};

#ifdef ESP_PLATFORM
static esp_err_t fmt_nvs(void *write)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("gpsapp", write ? NVS_READWRITE : NVS_READONLY, &h);
    if (e) return e;
    e = write ? nvs_set_u8(h, "fmt", fmt) : nvs_get_u8(h, "fmt", &fmt);
    if (write && !e) e = nvs_commit(h);
    nvs_close(h);
    return e;
}
#endif
static void set_fmt(int f)
{
    fmt = (uint8_t)((f + LS_COORD_FORMATS) % LS_COORD_FORMATS);
#ifdef ESP_PLATFORM
    (void)ls_nvs_run(fmt_nvs, &fmt, 0);
#endif
}
static const char *FMT_NAMES[LS_COORD_FORMATS];
static int o_fmt(const ls_opt_t *o) { (void)o; return fmt; }
static void o_set_fmt(const ls_opt_t *o, int v) { (void)o; set_fmt(v); }
static bool o_metric(void) { return !ls_units_imperial(); }
static const ls_opt_t OPT_FT[] = {
    {.label = "Position format", .kind = LS_OPT_CYCLE, .names = FMT_NAMES, .n = LS_COORD_FORMATS, .get = o_fmt, .set = o_set_fmt, .step = 1},
    {.label = "Save the recording as GPX", .kind = LS_OPT_ACTION, .arg = JOB_EXPORT, .act = act_job, .why_not = card_blocked, .show = job_show},
    {.label = "A point every, feet", .kind = LS_OPT_LEVEL, .arg = 2, .num = rule_value, .set_num = rule_set, .lo = 0, .hi = 3000, .step = 5, .unit = "feet; 0 turns it off"},
    {.label = "A point every, seconds", .kind = LS_OPT_LEVEL, .arg = 1, .num = rule_value, .set_num = rule_set, .lo = 0, .hi = 3600, .step = 5, .unit = "seconds; 0 turns it off"},
    {.label = "Clear the recording", .kind = LS_OPT_MENU, .mark = LS_OPT_ERASES, .sub = &CLEAR_CTX, .why_not = card_blocked},
    {.label = "Stop recording / cancel resume", .kind = LS_OPT_ACTION, .arg = JOB_STOP, .act = act_job, .why_not = card_busy},
    {.label = "Reset receiver to factory", .kind = LS_OPT_MENU, .mark = LS_OPT_ERASES, .sub = &RESET_CTX},
};
static const ls_opt_t OPT_M[] = {
    {.label = "Position format", .kind = LS_OPT_CYCLE, .names = FMT_NAMES, .n = LS_COORD_FORMATS, .get = o_fmt, .set = o_set_fmt, .step = 1},
    {.label = "Save the recording as GPX", .kind = LS_OPT_ACTION, .arg = JOB_EXPORT, .act = act_job, .why_not = card_blocked, .show = job_show},
    {.label = "A point every, metres", .kind = LS_OPT_LEVEL, .num = rule_value, .set_num = rule_set, .lo = 0, .hi = 1000, .step = 1, .unit = "metres; 0 turns it off"},
    {.label = "A point every, seconds", .kind = LS_OPT_LEVEL, .arg = 1, .num = rule_value, .set_num = rule_set, .lo = 0, .hi = 3600, .step = 5, .unit = "seconds; 0 turns it off"},
    {.label = "Clear the recording", .kind = LS_OPT_MENU, .mark = LS_OPT_ERASES, .sub = &CLEAR_CTX, .why_not = card_blocked},
    {.label = "Stop recording / cancel resume", .kind = LS_OPT_ACTION, .arg = JOB_STOP, .act = act_job, .why_not = card_busy},
    {.label = "Reset receiver to factory", .kind = LS_OPT_MENU, .mark = LS_OPT_ERASES, .sub = &RESET_CTX},
};
static const ls_opt_ctx_t CTX_FT = {.name = "GPS", .job = -1, .radio = LS_RSEL_NONE, .menu_arrows = true, LS_OPT_ROWS(OPT_FT)};
static const ls_opt_ctx_t CTX_M = {.name = "GPS", .job = -1, .radio = LS_RSEL_NONE, .menu_arrows = true, LS_OPT_ROWS(OPT_M)};
static const ls_opt_ctx_t *ctx(void) { return o_metric() ? &CTX_M : &CTX_FT; }

/* ---- mark and share ---------------------------------------------------------- */

static const ls_quick_t QUICK[] = {
    {.label = "GPS", .kind = LS_QUICK_TOGGLE, .action = "gps.on", .value = "gps.on", .key = 'g'},
    {.label = "TRACK", .kind = LS_QUICK_TOGGLE, .action = "track.rec", .value = "track.on", .key = 'r'},
    {.label = "TO MAP", .kind = LS_QUICK_ACTION, .action = "map.here", .key = 'm'},
};
static bool quick(char k) { return ls_quick_key(k, QUICK, 3, ls_quick_grant_builtin(), NULL); }
static bool need_fix(void)
{
    if (fixed_now(&G->g)) return true;
    say("No position yet");
    return false;
}
static void place_name(char *out, size_t n)
{
    char t[12];
    fk_clock(utc_now(&G->g), t, sizeof(t));
    snprintf(out, n, "Here %s", t);
}
static void mark_here(void)
{
    if (!need_fix()) return;
    char name[LS_MARK_NAME];
    place_name(name, sizeof(name));
    ls_marks_load();
    const int i = ls_marks_add(G->g.lat_deg, G->g.lon_deg, LS_MARK_STAR, name);
    if (i < 0) { say("The map has no room for another marker"); return; }
    say(ls_marks_save() ? "Marked \"%s\" on the map" : "Marked \"%s\"; the card did not take it", name);
}
static void note_here(void)
{
    char body[240], t[48], a[24], v[24];
    int n = snprintf(body, sizeof(body), "> GPS %.6f, %.6f\n", G->g.lat_deg, G->g.lon_deg);
    if (ls_coord_text(LS_COORD_MGRS, G->g.lat_deg, G->g.lon_deg, t, sizeof(t))) n += snprintf(body + n, sizeof(body) - (size_t)n, "MGRS %s\n", t);
    snprintf(body + n, sizeof(body) - (size_t)n, "Height %s, good to about %s", fk_len(G->g.alt_m, a, sizeof(a)), fk_len(G->g.hdop * ACCURACY_M_PER_HDOP, v, sizeof(v)));
    char name[LS_MARK_NAME];
    place_name(name, sizeof(name));
    say("%s", ls_notes_mark(name, body) ? "Saved in NOTES" : "NOTES is busy. Try again.");
}
static void mesh_send(const char *text)
{
    if (!text || !*text) return;
    if (!ls_mesh_tx_enabled()) { say("Nothing sent. Turn on transmit in MESH first."); return; }
    const esp_err_t e = G->dest[G->to].chan < 0 ? ls_mesh_send_dm_id(G->dest[G->to].id, text) : ls_mesh_send_text_on(G->dest[G->to].chan, text);
    if (e == ESP_OK) say("Queued. MESH shows when it arrives.");
    else say("Not sent: %s", esp_err_to_name(e));
}
static void mesh_to(int i)
{
    if (i < 0 || i >= G->ndest) return;
    G->to = i;
    ls_keyboard_open("SEND THIS PLACE", G->text, LS_SHARE_TEXT, mesh_send);
}
static void mesh_pick(void)
{
    memset(&G->share, 0, sizeof(G->share));
    G->share.id = (uint32_t)esp_timer_get_time() | 1;
    G->share.n = 1;
    G->share.lat[0] = G->g.lat_deg;
    G->share.lon[0] = G->g.lon_deg;
    place_name(G->share.name, sizeof(G->share.name));
    if (!ls_share_encode(&G->share, 1, G->text, sizeof(G->text))) { say("This place cannot be written for MESH"); return; }
    ls_picker_open("SEND TO", mesh_to);
    ls_picker_note(ls_mesh_tx_enabled() ? "you see the message before it goes" : "transmit is off in MESH");
    G->ndest = 0;
    ls_mesh_peer_t p;
    for (int i = 0; i < LS_MESH_MAX_PEERS && ls_mesh_peer_at(i, &p); i++) {
        snprintf(G->dest[G->ndest].id, sizeof(G->dest[0].id), "%s", p.id);
        G->dest[G->ndest++].chan = -1;
        ls_picker_add(p.name[0] ? p.name : p.id, "direct");
    }
    const int n = ls_mesh_channels(G->chan, LS_MESH_MAX_CHANNELS);
    for (int i = 0; i < n; i++) if (G->chan[i].fixed || G->chan[i].psk[0]) {
        G->dest[G->ndest++].chan = i;
        ls_picker_add(G->chan[i].name, "channel");
    }
    ls_picker_empty_reason("no contacts and no channels in MESH yet");
}
static bool qr_make(const char *text)
{
    if (!qrcodegen_encodeText(text, G->qr_tmp, G->qr, qrcodegen_Ecc_LOW, 1, QR_MAX, qrcodegen_Mask_AUTO, true)) return false;
    G->qr_side = qrcodegen_getSize(G->qr) + 8;
    for (int y = 0; y < G->qr_side; y++)
        for (int x = 0; x < G->qr_side; x++)
            G->qr_px[y * G->qr_side + x] = qrcodegen_getModule(G->qr, x - 4, y - 4) ? 0 : 0xffff;
    snprintf(G->qr_text, sizeof(G->qr_text), "%s", text);
    G->qr_serial++;
    return true;
}
static void share_done(int i)
{
    if (i < 0 || !need_fix()) return;
    if (i == 0) {
        char t[64];
        snprintf(t, sizeof(t), "geo:%.6f,%.6f", G->g.lat_deg, G->g.lon_deg);
        qr_on = qr_make(t);
        if (!qr_on) say("The code could not be made");
    } else if (i == 1) note_here();
    else if (i == 2) mesh_pick();
}
static void share_open(void)
{
    if (!need_fix()) return;
    char t[48];
    ls_picker_open("SHARE THIS PLACE", share_done);
    if (ls_coord_text((ls_coord_fmt_t)fmt, G->g.lat_deg, G->g.lon_deg, t, sizeof(t))) ls_picker_note(t);
    ls_picker_add("QR CODE", "opens a map"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("TO NOTES", "with height"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("SEND MESH", ls_mesh_tx_enabled() ? "choose who" : "TX is off"); ls_picker_as(LS_PICK_OPEN);
}

/* ---- HERE ----------------------------------------------------------------------- */

/* The fix, else the last place the board knew, else home; said which. */
static ls_loc_src_t best_place(double *lat, double *lon)
{
    if (fixed_now(&G->g)) { *lat = G->g.lat_deg; *lon = G->g.lon_deg; return LS_LOC_SRC_LIVE; }
    if (G->g.last_fix_us > 0) { *lat = G->g.lat_deg; *lon = G->g.lon_deg; return LS_LOC_SRC_LAST; }
    const ls_loc_src_t src = ls_location_here(lat, lon);
    return src == LS_LOC_SRC_LIVE ? LS_LOC_SRC_LAST : src;
}
static const char *trouble(const ls_gps_state_t *g)
{
    if (!ls_gps_running()) return "The receiver is off.";
    if (g->alive && g->antenna == LS_GPS_ANT_OPEN) return "The receiver says its antenna is not connected.";
    if (g->alive && g->antenna == LS_GPS_ANT_SHORT) return "The receiver says its antenna is shorted.";
    if (!g->alive) {
        if (esp_timer_get_time() - g->start_us < LS_GPS_PROBE_US + LS_GPS_TRY_9600_US + LS_GPS_CONFIRM_US) return "Starting the receiver.";
        return g->bytes ? "The receiver talks, but nothing reads right: wrong speed." : "Nothing from the receiver: check its power and wires.";
    }
    if (g->checksum_errors > g->sentences / 4) return "Half of what the receiver sends is broken: a loose wire.";
    return !g->sats_visible ? "Listening for the first satellite." : g->sats_tracked < 4 ? "A position needs four satellites heard at once." : "Heard enough; working out where this is.";
}
static void draw_place(tui_surface *sf, tui_rect r)
{
    const ls_gps_state_t *g = &G->g;
    const bool fix = fixed_now(g);
    const tui_rect in = fk_glass(sf, r, fix ? " YOU ARE HERE " : ls_rsel_heard(LS_RSEL_GPS) ? " LOOKING FOR THE SKY " : " NOTHING HEARD ");
    char t[64], a[24], b[24];
    if (!fix) {
        /* Honest nothing: how long, how many, how strong, and where it was. */
        const int64_t up = ls_gps_running() ? (esp_timer_get_time() - g->start_us) / 1000000 : 0;
        snprintf(t, sizeof(t), "%d:%02d", (int)(up / 60), (int)(up % 60));
        const int x = fk_big(sf, in, in.x, in.y, ls_gps_running() ? t : "OFF", ls_gps_running() ? FK_B(TUI_YELLOW) : FK_B(TUI_WHITE)) + 2;
        if (ls_gps_running()) {
            fk_put(sf, in, x, in.y, FK_B(TUI_WHITE), "%u in the sky", g->sats_visible);
            fk_put(sf, in, x, in.y + 1, FK_B(TUI_YELLOW), "%u heard", g->sats_tracked);
            if (g->cn0_best) fk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, "best %u dB-Hz", g->cn0_best);
        }
        char w[3][64];
        const int n = ls_wrap_text(trouble(g), in.w < 63 ? in.w : 63, (char *)w, sizeof(w[0]), 2);
        for (int i = 0; i < n; i++) tui_put_str(sf, in, in.x, in.y + 4 + i, w[i], FK_A(TUI_CYAN));
        double lat, lon;
        const ls_loc_src_t src = best_place(&lat, &lon);
        if (r.h < 10) {
            /* No list of formats under this one: the place itself. */
            if (src != LS_LOC_SRC_NONE && ls_coord_text((ls_coord_fmt_t)fmt, lat, lon, t, sizeof(t)))
                fk_put(sf, in, in.x, in.y + in.h - 1, FK_B(TUI_WHITE), "%s %s", src == LS_LOC_SRC_HOME ? "home" : "last", t);
        } else if (g->last_fix_us > 0) fk_put(sf, in, in.x, in.y + in.h - 1, FK_B(TUI_WHITE), "Below: where you were %s ago", fk_span((uint32_t)((esp_timer_get_time() - g->last_fix_us) / 1000000), a, sizeof(a)));
        else if (src != LS_LOC_SRC_NONE) tui_put_str(sf, in, in.x, in.y + in.h - 1, src == LS_LOC_SRC_HOME ? "Below: the home you set" : "Below: the last place it knew", FK_B(TUI_WHITE));
        return;
    }
    const float acc = g->hdop * ACCURACY_M_PER_HDOP;
    fk_put(sf, in, in.x, in.y, FK_B(TUI_GREEN), "%s", ls_coord_name((ls_coord_fmt_t)fmt));
    snprintf(t, sizeof(t), "%u satellites   within about %s", g->sats_used, fk_len(acc, a, sizeof(a)));
    if ((int)strlen(t) > in.w - 14) snprintf(t, sizeof(t), "%u sats  ~%s", g->sats_used, a);
    fk_right(sf, in, in.x + in.w, in.y, g->hdop > 5 ? FK_B(TUI_YELLOW) : FK_A(TUI_CYAN), t);
    if (!ls_coord_pair((ls_coord_fmt_t)fmt, g->lat_deg, g->lon_deg, a, sizeof(a), b, sizeof(b))) {
        ls_coord_pair(LS_COORD_DECIMAL, g->lat_deg, g->lon_deg, a, sizeof(a), b, sizeof(b));
        fk_put(sf, in, in.x, in.y, FK_B(TUI_YELLOW), "decimal: no grid at the poles");
    }
    const int gap = in.h >= 8 ? 1 : 0, y = in.y + 1 + (in.h - 7 - gap > 1 ? 1 : 0);
    const uint8_t at = g->hdop > 5 ? FK_B(TUI_YELLOW) : FK_B(TUI_WHITE);
    const char *two[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        const int w = fk_big_width(two[i]), yy = y + i * (3 + gap);
        /* The hemisphere stands beside the figures in ordinary type. */
        char num[24];
        snprintf(num, sizeof(num), "%s", two[i]);
        const size_t len = strlen(num);
        const char *side = len > 3 && num[len - 2] == ' ' && strchr("NSEW", num[len - 1]) ? two[i] + len - 1 : NULL;
        if (side) num[len - 2] = 0;
        if (w <= in.w) {
            const int x = fk_big(sf, in, in.x + (in.w - w) / 2, yy, num, at);
            if (side) tui_put_str(sf, in, x + 1, yy + 2, side, FK_B(TUI_GREEN));
        }
        else fk_mid(sf, in, yy + 1, at, two[i]);
    }
}
/* The same place, the other ways: tap one and it takes the large figures. */
static void draw_formats(tui_surface *sf, tui_rect r)
{
    double lat, lon;
    const ls_loc_src_t src = best_place(&lat, &lon);
    const bool fix = src == LS_LOC_SRC_LIVE;
    const int cols = 2, w = r.w / cols;
    for (int i = 0; i < LS_COORD_FORMATS; i++) {
        const tui_rect c = tui_rect_make(r.x + i % cols * w, r.y + i / cols * 2, i % cols == cols - 1 ? r.w - w * (cols - 1) : w - 1, 2);
        if (c.y + 2 > r.y + r.h) break;
        char t[48] = "--";
        if (src != LS_LOC_SRC_NONE && !ls_coord_text((ls_coord_fmt_t)i, lat, lon, t, sizeof(t))) snprintf(t, sizeof(t), "not at the poles");
        const bool on = i == fmt;
        const uint8_t lit = TUI_ATTR(TUI_BLACK, TUI_GREEN);
        if (on) tui_fill(sf, c, ' ', lit);
        else tui_vline(sf, c, c.x, c.y, 2, '|', FK_A(TUI_GREEN));
        tui_put_str(sf, c, c.x + 1, c.y, ls_coord_name((ls_coord_fmt_t)i), on ? lit : FK_A(TUI_CYAN));
        tui_put_str(sf, c, c.x + 1, c.y + 1, t, on ? lit : fix ? FK_B(TUI_WHITE) : LS_ATTR_DIM);
        hit(c, HIT_FMT + i);
    }
}
typedef struct { const ls_trip_hist_t *h; bool speed; int n; } hist_ctx_t;
static bool hist_get(void *p, int i, float *v)
{
    const hist_ctx_t *c = p;
    float a, s;
    if (!ls_trip_hist_at(c->h, c->n - 1 - i, &a, &s)) return false;
    *v = c->speed ? s : a;
    return true;
}
/* The range of a history, opened to at least `least` so a flat line is flat. */
static bool hist_range(hist_ctx_t *c, float least, float *lo, float *hi)
{
    bool any = false;
    float v;
    for (int i = 0; i < c->n; i++) if (hist_get(c, i, &v)) {
        if (!any || v < *lo) *lo = v;
        if (!any || v > *hi) *hi = v;
        any = true;
    }
    if (!any) return false;
    if (c->speed) *lo = 0;
    if (*hi - *lo < least) { const float m = c->speed ? least / 2 : (*hi + *lo) / 2; *lo = m - least / 2; *hi = m + least / 2; }
    return true;
}
static void draw_gauge(tui_surface *sf, tui_rect r, bool speed)
{
    const tui_rect in = fk_glass(sf, r, speed ? " SPEED " : " HEIGHT ");
    const bool fix = fixed_now(&G->g);
    char t[32], b[32];
    if (!fix) snprintf(t, sizeof(t), "--");
    else if (speed) { const double v = fk_speed(mps_of(&G->g)); snprintf(t, sizeof(t), v < 100 ? "%.1f" : "%.0f", v); }
    else snprintf(t, sizeof(t), "%.0f", ls_units_imperial() ? G->g.alt_m * 3.28084 : (double)G->g.alt_m);
    const int x = fk_big(sf, in, in.x, in.y, t, fix ? FK_B(speed ? TUI_CYAN : TUI_YELLOW) : LS_ATTR_DIM) + 1;
    tui_put_str(sf, in, x, in.y + 2, speed ? fk_speed_unit() : ls_units_imperial() ? "ft" : "m", FK_A(speed ? TUI_CYAN : TUI_YELLOW));
    take();
    const ls_trip_t *tr = &G->trip;
    if (speed) {
        snprintf(b, sizeof(b), "top %.1f", fk_speed(tr->max_mps));
        fk_right(sf, in, in.x + in.w, in.y, FK_B(TUI_WHITE), b);
        snprintf(b, sizeof(b), "avg %.1f", fk_speed(ls_trip_average(tr)));
        fk_right(sf, in, in.x + in.w, in.y + 1, LS_ATTR_DIM, b);
    } else if (tr->started) {
        char v[16];
        snprintf(b, sizeof(b), "+%s", fk_len(tr->climb_m, v, sizeof(v)));
        fk_right(sf, in, in.x + in.w, in.y, FK_B(TUI_GREEN), b);
        snprintf(b, sizeof(b), "-%s", fk_len(tr->drop_m, v, sizeof(v)));
        fk_right(sf, in, in.x + in.w, in.y + 1, FK_A(TUI_CYAN), b);
    }
    if (in.h >= 6) {
        hist_ctx_t c = {&tr->fine, speed, tr->fine.n < 60 ? 60 : tr->fine.n};
        float lo = 0, hi = 0;
        const tui_rect h = tui_rect_make(in.x, in.y + 3, in.w, in.h - 4);
        const int y = in.y + in.h - 1;
        if (hist_range(&c, speed ? 2 : 10, &lo, &hi)) {
            fk_hills(sf, h, hist_get, &c, c.n, lo, hi, 0);
            if (speed) snprintf(b, sizeof(b), "0-%.0f %s", fk_speed(hi), fk_speed_unit());
            else snprintf(b, sizeof(b), "%.0f-%s", ls_units_imperial() ? lo * 3.28084 : (double)lo, fk_len(hi, t, sizeof(t)));
            tui_put_str(sf, in, in.x, y, b, LS_ATTR_DIM);
            snprintf(b, sizeof(b), "%d min", (c.n + 30) / 60);
            fk_right(sf, in, in.x + in.w, y, LS_ATTR_DIM, b);
        } else tui_hline(sf, in, in.x, y - 1, in.w, '.', LS_ATTR_DIM);
    }
    give();
}
/* The way you are going, or the way the board points when you stand still. */
static bool heading_now(float *deg, const char **from)
{
    if (fixed_now(&G->g) && mps_of(&G->g) > 0.7f) { *deg = G->g.course_deg; *from = "the way you move"; return true; }
    if (G->imu.valid && !G->imu.low_confidence) {
        *deg = G->imu.true_valid ? G->imu.true_deg : G->imu.magnetic;
        *from = !G->imu.calibrated ? "compass, not set up" : G->imu.interference ? "compass, metal close by" : G->imu.true_valid ? "compass" : "compass, magnetic";
        return true;
    }
    *from = "standing still";
    return false;
}
static void draw_heading(tui_surface *sf, tui_rect r)
{
    const tui_rect in = fk_glass(sf, r, " HEADING ");
    float deg = 0;
    const char *from = "";
    const bool ok = heading_now(&deg, &from);
    const int cx = in.x + in.w / 2;
    char t[64];
    if (ok) for (int x = in.x; x < in.x + in.w; x++) {
        /* A cell is two degrees; a tick every ten, a name every thirty. */
        const int d = ((int)lroundf(deg / 2) * 2 + (x - cx) * 2 + 720) % 360;
        const bool ten = d % 10 == 0;
        tui_put_char(sf, in, x, in.y + 1, ten ? '|' : '.', ten ? FK_B(d % 90 ? TUI_CYAN : TUI_YELLOW) : LS_ATTR_DIM);
        if (d % 30) continue;
        if (d % 90) snprintf(t, sizeof(t), "%d", d); else snprintf(t, sizeof(t), "%c", "NESW"[d / 90]);
        tui_put_str(sf, in, x - (int)strlen(t) / 2, in.y, t, d % 90 ? FK_A(TUI_CYAN) : FK_B(d ? TUI_YELLOW : TUI_RED));
    } else tui_hline(sf, in, in.x, in.y + 1, in.w, '.', LS_ATTR_DIM);
    double lat, lon, brg = 0, rng = 0;
    char name[24], v[24];
    const bool target = ls_compass_target(&lat, &lon, name, sizeof(name)) && fixed_now(&G->g);
    if (target) {
        ls_geo_bearing_range(G->g.lat_deg, G->g.lon_deg, lat, lon, &brg, &rng);
        const int off = (int)lround(remainder(brg - deg, 360) / 2);
        if (ok && abs(off) <= in.w / 2) tui_put_char(sf, in, cx + off, in.y + 1, 'V', FK_B(TUI_MAGENTA));
    }
    tui_put_char(sf, in, cx, in.y + 2, '^', FK_B(TUI_WHITE));
    if (ok) snprintf(t, sizeof(t), "%03.0f %s", (double)deg, ls_geo_compass(deg)); else snprintf(t, sizeof(t), "---");
    tui_put_str(sf, in, cx + 2, in.y + 2, t, FK_B(ok ? TUI_WHITE : TUI_CYAN));
    if ((int)strlen(from) < in.w / 2 - 1) tui_put_str(sf, in, in.x, in.y + 2, from, LS_ATTR_DIM);
    if (in.h < 4) return;
    if (target) fk_put(sf, in, in.x, in.y + 3, FK_B(TUI_MAGENTA), "%s  %s  %03.0f %s", name, fk_dist(rng, v, sizeof(v)), brg, ls_geo_compass(brg));
    else {
        take();
        if (G->trip.started && fixed_now(&G->g)) {
            ls_geo_bearing_range(G->g.lat_deg, G->g.lon_deg, G->trip.from_lat, G->trip.from_lon, &brg, &rng);
            if (rng > 15) fk_put(sf, in, in.x, in.y + 3, FK_A(TUI_GREEN), "Back to the start  %s  %03.0f %s", fk_dist(rng, v, sizeof(v)), brg, ls_geo_compass(brg));
            else fk_put(sf, in, in.x, in.y + 3, LS_ATTR_DIM, "Where the trip began");
        }
        give();
    }
}
static bool sun_ready(void)
{
    const time_t now = utc_now(&G->g);
    double lat, lon;
    if (!now || best_place(&lat, &lon) == LS_LOC_SRC_NONE) return false;
    if (!G->sun_ok || llabs((long long)(now - G->sun_at)) > 60 || ls_trip_metres(lat, lon, G->sun_lat, G->sun_lon) > 1000) {
        const time_t was = G->sun_ok ? G->sun.noon : 0;
        G->sun_ok = ls_suntimes(now, lat, lon, &G->sun);
        G->sun_at = now;
        G->sun_lat = lat;
        G->sun_lon = lon;
        if (G->sun_ok && llabs((long long)(G->sun.noon - was)) > 30)
            for (int i = 0; i < SUN_N; i++) {
                ls_sun_t s;
                ls_sun_position(G->sun.noon - 43200 + (time_t)i * 86400 / (SUN_N - 1), lat, lon, &s);
                G->sun_deg[i] = (int8_t)lround(s.elevation);
            }
    }
    return G->sun_ok;
}
static void draw_day(tui_surface *sf, tui_rect r)
{
    const tui_rect in = fk_glass(sf, r, " THE DAY ");
    const time_t now = utc_now(&G->g);
    char t[64], a[16], b[16];
    struct tm tm;
    if (!now) {
        tui_put_str(sf, in, in.x, in.y, "No clock yet: the first satellite brings the time.", LS_ATTR_DIM);
        return;
    }
    if (ls_tz_local(now, &tm)) {
        char z[8], c[12];
        ls_tz_abbr(&tm, z, sizeof(z));
        ls_tz_clock_text(c, sizeof(c), tm.tm_hour, tm.tm_min, ls_tz_24h());
        static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec", DAY[] = "SunMonTueWedThuFriSat";
        fk_put(sf, in, in.x, in.y, FK_B(TUI_WHITE), "%s :%02d %s  %.3s %.3s %d", c, tm.tm_sec, z, DAY + tm.tm_wday * 3, MON + tm.tm_mon * 3, tm.tm_mday);
    }
    const long s = (long)(now % 86400);
    snprintf(t, sizeof(t), "%02ld:%02ld:%02ld UTC", s / 3600, s / 60 % 60, s % 60);
    fk_right(sf, in, in.x + in.w, in.y, FK_A(TUI_CYAN), t);
    if (!sun_ready()) {
        /* No place, so no sun; the time is true anywhere. */
        snprintf(t, sizeof(t), "%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
        const int w = fk_big_width(t);
        if (in.h >= 6 && w <= in.w) fk_big(sf, in, in.x + (in.w - w) / 2, in.y + in.h / 2 - 1, t, FK_B(TUI_YELLOW));
        fk_mid(sf, in, in.y + in.h - 1, LS_ATTR_DIM, "sunrise and sunset come with a position");
        return;
    }
    const ls_suntimes_t *u = &G->sun;
    const int rows = in.h - 3;
    if (rows >= 2) {
        /* The sun's real height from midnight to midnight; what is under the
           line is night, and dimmer. */
        const tui_rect p = tui_rect_make(in.x, in.y + 1, in.w, rows);
        ls_ink_keep(p);
        int hi = 10, lo = 0;
        for (int i = 0; i < SUN_N; i++) { if (G->sun_deg[i] > hi) hi = G->sun_deg[i]; if (G->sun_deg[i] < lo) lo = G->sun_deg[i]; }
        if (lo < -hi / 2) lo = -hi / 2;
        if (ls_ink_begin_braille(p)) {
            const int W = p.w * 2, H = p.h * 4, y0 = (int)((float)hi / (hi - lo) * (H - 1));
            int px = 0, py = 0;
            for (int x = 0; x < W; x++) {
                const float d = G->sun_deg[x * (SUN_N - 1) / (W - 1)];
                int y = (int)((hi - (d < lo ? lo : d)) / (hi - lo) * (H - 1));
                if (y > H - 1) y = H - 1;
                if (x && d >= lo) ls_ink_line(px, py, x, y, d > 0 ? FK_B(TUI_YELLOW) : FK_A(TUI_CYAN), 2, 0);
                px = x; py = y;
            }
            ls_ink_line(0, y0, W - 1, y0, LS_ATTR_DIM, 1, -3);
            const double f = (double)(now - (u->noon - 43200)) / 86400;
            ls_sun_t at;
            ls_sun_position(now, G->sun_lat, G->sun_lon, &at);
            const int sx = (int)(f * (W - 1));
            int sy = (int)((hi - (at.elevation < lo ? lo : at.elevation)) / (hi - lo) * (H - 1));
            if (sx >= 0 && sx < W) {
                const float asp = fk_dot_aspect();
                for (int k = 1; k <= 3; k++) ls_ink_ellipse(sx, sy, (int)lroundf(k / asp), k, at.elevation > 0 ? FK_B(TUI_WHITE) : FK_A(TUI_WHITE), 5, 0);
            }
            ls_ink_flush(sf, tui_rect_make(0, 0, 0, 0));
        }
    }
    const int y = in.y + in.h - 2;
    if (u->rises) {
        fk_put(sf, in, in.x, y, FK_B(TUI_YELLOW), "rise %s", fk_clock(u->rise, a, sizeof(a)));
        snprintf(t, sizeof(t), "set %s", fk_clock(u->set, b, sizeof(b)));
        fk_right(sf, in, in.x + in.w, y, FK_B(TUI_RED), t);
        const long len = (long)(u->set - u->rise), to = now < u->rise ? (long)(u->rise - now) : now < u->set ? (long)(u->set - now) : -1;
        snprintf(t, sizeof(t), "%ld h %02ld of sun", len / 3600, len / 60 % 60);
        if (to >= 0) snprintf(t, sizeof(t), "%s in %ld:%02ld", now < u->rise ? "up" : "down", to / 3600, to / 60 % 60);
        fk_mid(sf, tui_rect_make(in.x, y, in.w, 1), y, FK_B(TUI_WHITE), t);
    } else fk_mid(sf, in, y, FK_B(TUI_YELLOW), u->noon_deg > 0 ? "The sun does not set today" : "The sun does not rise today");
    if (u->twilight) fk_put(sf, in, in.x, y + 1, LS_ATTR_DIM, "light %s to %s", fk_clock(u->dawn, a, sizeof(a)), fk_clock(u->dusk, b, sizeof(b)));
    float age;
    const float lit = ls_moon_lit(now, &age);
    snprintf(t, sizeof(t), "moon %.0f%% %s", (double)(lit * 100), age < 14.77f ? "growing" : "fading");
    fk_right(sf, in, in.x + in.w, y + 1, LS_ATTR_DIM, t);
}
static void draw_here(tui_surface *sf, tui_rect r)
{
    if (r.w >= 90) {
        const tui_rect l = tui_rect_make(r.x, r.y, r.w / 2, r.h), q = tui_rect_make(r.x + l.w, r.y, r.w - l.w, r.h);
        const int head = r.h >= 20 ? 6 : 5, place = r.h - 6 - head > 10 ? 10 : r.h - 6 - head;
        draw_place(sf, tui_rect_make(l.x, l.y, l.w, place));
        draw_formats(sf, tui_rect_make(l.x, l.y + place, l.w, 6));
        draw_heading(sf, tui_rect_make(l.x, l.y + place + 6, l.w, r.h - place - 6));
        const int gauge = r.h / 2;
        draw_gauge(sf, tui_rect_make(q.x, q.y, q.w / 2, gauge), true);
        draw_gauge(sf, tui_rect_make(q.x + q.w / 2, q.y, q.w - q.w / 2, gauge), false);
        draw_day(sf, tui_rect_make(q.x, q.y + gauge, q.w, r.h - gauge));
        return;
    }
    const bool small = r.h < 36;
    const int place = small ? r.h < 16 ? 8 : 9 : 10, form = small ? 0 : 6, head = small ? r.h >= 27 ? 5 : 0 : 6;
    int left = r.h - place - form - head, y = r.y;
    const int gauge = small ? left >= 12 ? 5 + (left - 12) / 2 : left : left * 9 / 20, day = left - gauge;
    draw_place(sf, tui_rect_make(r.x, y, r.w, place)); y += place;
    if (form) { draw_formats(sf, tui_rect_make(r.x, y, r.w, form)); y += form; }
    draw_gauge(sf, tui_rect_make(r.x, y, r.w / 2, gauge), true);
    draw_gauge(sf, tui_rect_make(r.x + r.w / 2, y, r.w - r.w / 2, gauge), false); y += gauge;
    if (head) { draw_heading(sf, tui_rect_make(r.x, y, r.w, head)); y += head; }
    if (day >= 5) draw_day(sf, tui_rect_make(r.x, y, r.w, day));
}

/* ---- SKY ------------------------------------------------------------------------- */

static const uint8_t SYS_HUE[LS_GPS_SYS_COUNT] = {
    [LS_GPS_SYS_GPS] = TUI_GREEN, [LS_GPS_SYS_GLONASS] = TUI_RED, [LS_GPS_SYS_GALILEO] = TUI_CYAN,
    [LS_GPS_SYS_BEIDOU] = TUI_YELLOW, [LS_GPS_SYS_QZSS] = TUI_MAGENTA,
};
static uint8_t sys_hue(int s) { return s < LS_GPS_SYS_COUNT && SYS_HUE[s] ? SYS_HUE[s] : TUI_WHITE; }
static const char *sys_short(int s)
{
    static const char *const N[LS_GPS_SYS_COUNT] = {[LS_GPS_SYS_GPS] = "GPS", [LS_GPS_SYS_GLONASS] = "GLO", [LS_GPS_SYS_GALILEO] = "GAL", [LS_GPS_SYS_BEIDOU] = "BEI", [LS_GPS_SYS_QZSS] = "QZS"};
    return s < LS_GPS_SYS_COUNT && N[s] ? N[s] : "OTH";
}
/* The table in the order the bars stand: by constellation, then by number. */
static int sat_order(uint8_t *out)
{
    int n = 0;
    for (int i = 0; i < G->g.sat_count && i < LS_GPS_MAX_SATS; i++) {
        const ls_gps_sat_t *s = &G->g.sats[i];
        if (!s->prn) continue;
        int at = n++;
        while (at > 0) {
            const ls_gps_sat_t *o = &G->g.sats[out[at - 1]];
            if (o->sys < s->sys || (o->sys == s->sys && o->prn <= s->prn)) break;
            out[at] = out[at - 1];
            at--;
        }
        out[at] = (uint8_t)i;
    }
    return n;
}
static bool sky_fresh(void) { return ls_gps_running() && G->g.last_gsv_us && esp_timer_get_time() - G->g.last_gsv_us < 10000000; }
static void sky_dot(float az, float el, float cx, float cy, float rad, float asp, int *x, int *y)
{
    const float d = (90 - el) / 90 * rad, a = az * (float)M_PI / 180;
    *x = (int)lroundf(cx + sinf(a) * d / asp);
    *y = (int)lroundf(cy - cosf(a) * d);
}
static void draw_plot(tui_surface *sf, tui_rect r)
{
    const tui_rect in = fk_glass(sf, r, " OVERHEAD, NORTH UP ");
    ls_ink_keep(in);
    const float asp = fk_dot_aspect();
    const int W = in.w * 2, H = in.h * 4;
    float rad = (H - 6) / 2.0f;
    if (rad > (W - 8) / 2.0f * asp) rad = (W - 8) / 2.0f * asp;
    const float cx = W / 2.0f, cy = H / 2.0f;
    const bool fresh = sky_fresh();
    int x, y;
    float head;
    const char *from;
    const bool way = heading_now(&head, &from);
    ls_sun_t sun = {0, -90};
    if (sun_ready()) ls_sun_position(utc_now(&G->g), G->sun_lat, G->sun_lon, &sun);
    if (ls_ink_begin_braille(in)) {
        for (int e = 0; e < 90; e += 30) {
            const float d = (90 - e) / 90.0f * rad;
            ls_ink_ellipse((int)cx, (int)cy, (int)lroundf(d / asp), (int)lroundf(d), e ? FK_A(TUI_BLUE) : FK_A(TUI_CYAN), 1, e ? -3 : 0);
        }
        for (int a = 0; a < 180; a += 90) {
            int x1, y1;
            sky_dot((float)a, 0, cx, cy, rad, asp, &x, &y);
            sky_dot((float)a + 180, 0, cx, cy, rad, asp, &x1, &y1);
            ls_ink_line(x, y, x1, y1, FK_A(TUI_BLUE), 0, -4);
        }
        if (way) {
            int x1, y1;
            sky_dot(head, 0, cx, cy, rad, asp, &x, &y);
            sky_dot(head, 12, cx, cy, rad, asp, &x1, &y1);
            ls_ink_line(x, y, x1, y1, FK_B(TUI_WHITE), 3, 0);
        }
        if (fresh) {
            take();
            for (int i = 0; i < TRAILS; i++) {
                const trail_t *t = &G->trail[i];
                if (t->n < 2) continue;
                const ls_gps_sat_t *s = NULL;
                for (int k = 0; k < G->g.sat_count && !s; k++) if (G->g.sats[k].sys == t->sys && G->g.sats[k].prn == t->prn) s = &G->g.sats[k];
                if (!s) continue;
                int lx = 0, ly = 0;
                for (int k = 0; k < t->n; k++) {
                    const int at = (t->at + TRAIL_N - t->n + k) % TRAIL_N;
                    sky_dot(t->p[at].az2 * 2.0f, t->p[at].el, cx, cy, rad, asp, &x, &y);
                    if (k && abs(x - lx) + abs(y - ly) < W / 4) ls_ink_line(lx, ly, x, y, FK_A(sys_hue(t->sys)), 2, 0);
                    lx = x; ly = y;
                }
            }
            give();
            if (sat_sel >= 0 && sat_sel < G->g.sat_count && ls_sky_located(G->g.sats[sat_sel].azimuth, G->g.sats[sat_sel].elevation)) {
                sky_dot(G->g.sats[sat_sel].azimuth, G->g.sats[sat_sel].elevation, cx, cy, rad, asp, &x, &y);
                ls_ink_line((int)cx, (int)cy, x, y, FK_B(TUI_WHITE), 4, 2);
            }
        }
        ls_ink_flush(sf, tui_rect_make(0, 0, 0, 0));
    }
    for (int k = 0; k < 4; k++) {
        sky_dot(k * 90.0f, 0, cx, cy, rad, asp, &x, &y);
        tui_put_char(sf, in, in.x + x / 2, in.y + y / 4, "NESW"[k], FK_B(k ? TUI_CYAN : TUI_RED));
    }
    if (sun.elevation > 0) {
        sky_dot((float)sun.azimuth, (float)sun.elevation, cx, cy, rad, asp, &x, &y);
        tui_put_str(sf, in, in.x + x / 2 - 1, in.y + y / 4, "sun", FK_B(TUI_YELLOW));
    }
    if (!fresh) {
        fk_mid(sf, in, in.y + in.h / 2, FK_B(TUI_YELLOW), !ls_gps_running() ? " the receiver is off " : G->g.last_gsv_us ? " the sky report has stopped " : " no satellite reported yet ");
        return;
    }
    for (int pass = 0; pass < 2; pass++)            /* those in the fix go over those that are not */
        for (int i = 0; i < G->g.sat_count && i < LS_GPS_MAX_SATS; i++) {
            const ls_gps_sat_t *s = &G->g.sats[i];
            if (!s->prn || s->used != pass || s->elevation > 90 || s->azimuth >= 360 || !ls_sky_located(s->azimuth, s->elevation)) continue;
            sky_dot(s->azimuth, s->elevation, cx, cy, rad, asp, &x, &y);
            char t[8];
            const int n = snprintf(t, sizeof(t), s->used ? " %u " : "%u", s->prn), c = in.x + x / 2 - n / 2, row = in.y + y / 4;
            const uint8_t h = sys_hue(s->sys);
            tui_put_str(sf, in, c, row, t, s->used ? TUI_ATTR(TUI_BLACK, h) : s->snr ? FK_B(h) : LS_ATTR_DIM);
            if (i == sat_sel) { tui_put_char(sf, in, c - 1, row, '[', FK_B(TUI_WHITE)); tui_put_char(sf, in, c + n, row, ']', FK_B(TUI_WHITE)); }
            hit(tui_rect_make(c - 1, row - 1, n + 2, 3), HIT_SAT + i);
        }
}
static void draw_deck(tui_surface *sf, tui_rect in, const uint8_t *ord, int n)
{
    const int left = 3, foot = 3, room = in.w - left, h = in.h - foot;
    int step = n ? room / n : 4;
    if (step > 4) step = 4;
    if (step < 1) step = 1;
    const int bw = step > 1 ? step - 1 : 1;
    if (h < 2) return;
    for (int v = 0; v <= 50; v += 25) {
        const int y = in.y + h - 1 - v * (h * 4 - 1) / 55 / 4;
        fk_put(sf, in, in.x, y, LS_ATTR_DIM, "%2d", v);
        for (int x = in.x + left; x < in.x + in.w; x += 2) tui_put_char(sf, in, x, y, '.', FK_A(TUI_BLUE));
    }
    int was = -1;
    for (int i = 0; i < n && i * step < room; i++) {
        const ls_gps_sat_t *s = &G->g.sats[ord[i]];
        const int x = in.x + left + i * step, up = s->snr > 55 ? h * 4 : s->snr * h * 4 / 55;
        const uint8_t hue = sys_hue(s->sys), at = s->used ? FK_B(hue) : FK_A(hue);
        for (int row = 0; row < h; row++) {
            const int base = (h - 1 - row) * 4, d = up - base > 4 ? 4 : up - base;
            if (d <= 0) continue;
            uint8_t bits = (uint8_t)(ls_braille_column((unsigned)d, 0) | ls_braille_column((unsigned)d, 1));
            if (!s->used) bits &= 0x55;         /* heard, but not in the fix: every other dot */
            for (int k = 0; k < bw; k++) ls_braille_put(sf, in, x + k, in.y + row, (int16_t)(0x2800 | bits), at);
        }
        char t[4];
        snprintf(t, sizeof(t), "%2u", s->prn % 100);
        const bool on = ord[i] == sat_sel;
        const uint8_t la = on ? TUI_ATTR(TUI_BLACK, TUI_WHITE) : s->used ? FK_B(TUI_WHITE) : LS_ATTR_DIM;
        if (step >= 3) tui_put_str(sf, in, x, in.y + h, t, la);
        else { if (t[0] != ' ') tui_put_char(sf, in, x, in.y + h, t[0], la); tui_put_char(sf, in, x, in.y + h + 1, t[1], la); }
        if (s->sys != was) { tui_put_str(sf, in, x, in.y + h + 2, sys_short(s->sys), FK_B(hue)); was = s->sys; }
        hit(tui_rect_make(x, in.y, step, in.h), HIT_SAT + ord[i]);
    }
}
static void draw_bars(tui_surface *sf, tui_rect r)
{
    const tui_rect in = fk_glass(sf, r, " HOW WELL EACH IS HEARD, dB-Hz ");
    uint8_t ord[LS_GPS_MAX_SATS];
    const int n = sky_fresh() ? sat_order(ord) : 0;
    sat_count = n;
    if (!n) { tui_put_str(sf, in, in.x, in.y, "Nothing reported yet", LS_ATTR_DIM); return; }
    ls_ink_keep(in);
    int cut = n;
    if ((in.w - 3) / n < 3 && in.h >= 12) {
        /* Too many for bars a finger can find: two decks, cut between two
           constellations as near the middle as they allow. */
        cut = (n + 1) / 2;
        for (int d = 0; d < n / 4; d++) {
            if (G->g.sats[ord[n / 2 + d]].sys != G->g.sats[ord[n / 2 + d - 1]].sys) { cut = n / 2 + d; break; }
            if (G->g.sats[ord[n / 2 - d]].sys != G->g.sats[ord[n / 2 - d - 1]].sys) { cut = n / 2 - d; break; }
        }
    }
    const int h = cut < n ? in.h / 2 : in.h;
    draw_deck(sf, tui_rect_make(in.x, in.y, in.w, h), ord, cut);
    if (cut < n) draw_deck(sf, tui_rect_make(in.x, in.y + in.h - h, in.w, h), ord + cut, n - cut);
}
static void draw_sky_words(tui_surface *sf, tui_rect r)
{
    const ls_gps_state_t *g = &G->g;
    char t[96], a[24];
    int y = r.y;
    if (sat_sel >= 0 && sat_sel < g->sat_count && sky_fresh()) {
        const ls_gps_sat_t *s = &g->sats[sat_sel];
        snprintf(t, sizeof(t), "%s %u", ls_gps_sys_name(s->sys), s->prn);
        int x = r.x + fk_put(sf, r, r.x, y, FK_B(sys_hue(s->sys)), "%s", t) + 2;
        x += fk_put(sf, r, x, y, FK_B(TUI_WHITE), "%u up  %u %s", s->elevation, s->azimuth, ls_geo_compass(s->azimuth)) + 2;
        x += s->snr ? fk_put(sf, r, x, y, FK_B(TUI_WHITE), "%u dB-Hz", s->snr) + 2 : fk_put(sf, r, x, y, LS_ATTR_DIM, "not heard") + 2;
        fk_put(sf, r, x, y, s->used ? FK_B(TUI_GREEN) : LS_ATTR_DIM, s->used ? "in the fix" : "not in the fix");
    } else {
        int used[LS_GPS_SYS_COUNT] = {0}, seen[LS_GPS_SYS_COUNT] = {0};
        for (int i = 0; i < g->sat_count && i < LS_GPS_MAX_SATS; i++) if (g->sats[i].prn && g->sats[i].sys < LS_GPS_SYS_COUNT) { seen[g->sats[i].sys]++; used[g->sats[i].sys] += g->sats[i].used; }
        int x = r.x;
        for (int i = 0; i < LS_GPS_SYS_COUNT; i++) if (seen[i]) x += fk_put(sf, r, x, y, FK_B(sys_hue(i)), "%s %d/%d", sys_short(i), used[i], seen[i]) + 3;
        if (x == r.x) fk_put(sf, r, x, y, LS_ATTR_DIM, "no constellation reported");
    }
    if (++y >= r.y + r.h) return;
    int n = snprintf(t, sizeof(t), "%u used  %u heard  %u in the sky", g->sats_used, g->sats_tracked, g->sats_visible);
    if (fixed_now(g)) snprintf(t + n, sizeof(t) - (size_t)n, "   dilution %.1f", (double)g->hdop);
    tui_put_str(sf, r, r.x, y, t, FK_A(TUI_CYAN));
    if (++y >= r.y + r.h) return;
    if (g->first_fix_us > 0) n = snprintf(t, sizeof(t), "first fix after %s", fk_span((uint32_t)((g->first_fix_us - g->start_us) / 1000000), a, sizeof(a)));
    else n = snprintf(t, sizeof(t), "%s without a fix", fk_span((uint32_t)((esp_timer_get_time() - g->start_us) / 1000000), a, sizeof(a)));
    snprintf(t + n, sizeof(t) - (size_t)n, "   antenna %s", ls_gps_antenna_name(g->antenna));
    tui_put_str(sf, r, r.x, y, t, g->antenna >= LS_GPS_ANT_OPEN ? FK_B(TUI_RED) : LS_ATTR_DIM);
    if (++y >= r.y + r.h) return;
    fk_put(sf, r, r.x, y, g->checksum_errors ? FK_A(TUI_YELLOW) : LS_ATTR_DIM, "%lu sentences, %lu broken, %lu bytes", (unsigned long)g->sentences, (unsigned long)g->checksum_errors, (unsigned long)g->bytes);
}
static void draw_sky(tui_surface *sf, tui_rect r)
{
    if (sat_sel >= G->g.sat_count) sat_sel = -1;
    if (r.w >= 90) {
        const int w = r.w * 9 / 20;
        draw_plot(sf, tui_rect_make(r.x, r.y, w, r.h));
        draw_sky_words(sf, tui_rect_make(r.x + w + 2, r.y, r.w - w - 2, 4));
        draw_bars(sf, tui_rect_make(r.x + w, r.y + 5, r.w - w, r.h - 5));
        return;
    }
    if (r.h < 30) {
        /* A small square: the sky, and beside it who is in it. */
        int w = (int)((4 * (r.h - 2) - 6) / fk_dot_aspect() / 2) + 8;
        if (w > r.w - 13) w = r.w - 13;
        draw_plot(sf, tui_rect_make(r.x, r.y, w, r.h));
        const tui_rect q = tui_rect_make(r.x + w + 1, r.y, r.w - w - 1, r.h);
        uint8_t ord[LS_GPS_MAX_SATS];
        const ls_gps_state_t *g = &G->g;
        sat_count = sky_fresh() ? sat_order(ord) : 0;
        int y = q.y;
        for (int k = 0; k < LS_GPS_SYS_COUNT; k++) {
            int seen = 0, used = 0;
            for (int i = 0; i < sat_count; i++) if (g->sats[ord[i]].sys == k) { seen++; used += g->sats[ord[i]].used; }
            if (seen) fk_put(sf, q, q.x, y++, FK_B(sys_hue(k)), "%s %d/%d", sys_short(k), used, seen);
        }
        y++;
        fk_put(sf, q, q.x, y++, FK_B(TUI_WHITE), "%u used", g->sats_used);
        fk_put(sf, q, q.x, y++, FK_A(TUI_CYAN), "%u heard", g->sats_tracked);
        fk_put(sf, q, q.x, y++, LS_ATTR_DIM, "best %u dB", g->cn0_best);
        y++;
        if (sat_sel >= 0 && sat_sel < g->sat_count) {
            const ls_gps_sat_t *s = &g->sats[sat_sel];
            fk_put(sf, q, q.x, y++, TUI_ATTR(TUI_BLACK, sys_hue(s->sys)), " %s %u ", sys_short(s->sys), s->prn);
            fk_put(sf, q, q.x, y++, FK_B(TUI_WHITE), "%u up", s->elevation);
            fk_put(sf, q, q.x, y++, FK_B(TUI_WHITE), "%u %s", s->azimuth, ls_geo_compass(s->azimuth));
            fk_put(sf, q, q.x, y++, FK_B(TUI_WHITE), s->snr ? "%u dB-Hz" : "not heard", s->snr);
            fk_put(sf, q, q.x, y++, s->used ? FK_B(TUI_GREEN) : LS_ATTR_DIM, s->used ? "in the fix" : "not in it");
        }
        return;
    }
    /* As tall as the circle that fills the width, no taller. */
    int plot = (int)(((r.w - 4) * 2 - 8) * fk_dot_aspect() + 6) / 4 + 3;
    if (plot > r.h - 17) plot = r.h - 17;
    draw_plot(sf, tui_rect_make(r.x, r.y, r.w, plot));
    draw_sky_words(sf, tui_rect_make(r.x + 1, r.y + plot, r.w - 2, 4));
    draw_bars(sf, tui_rect_make(r.x, r.y + plot + 5, r.w, r.h - plot - 5));
}

/* ---- TRIP and TRACKS share their pictures ----------------------------------------- */

typedef struct { double lat, lon; float alt; bool start; } pt_t;
typedef bool (*pt_fn)(const void *p, int i, pt_t *out);
static bool trip_pt(const void *p, int i, pt_t *o)
{
    const ls_trip_t *t = p;
    if (i < 0 || i >= t->npath) return false;
    *o = (pt_t){t->path[i].lat_e7 / 1e7, t->path[i].lon_e7 / 1e7, NAN, t->path[i].start};
    return true;
}
static bool sum_pt(const void *p, int i, pt_t *o)
{
    const ls_trip_sum_t *t = p;
    if (i < 0 || i >= t->npt) return false;
    *o = (pt_t){t->pt[i].lat_e7 / 1e7, t->pt[i].lon_e7 / 1e7, t->pt[i].alt, t->pt[i].start};
    return true;
}
/* A track as it lies on the ground, north up, with its own scale. */
static void draw_path(tui_surface *sf, tui_rect in, pt_fn get, const void *src, const pt_t *me, uint8_t hue)
{
    pt_t p;
    double s = 90, n = -90, w = 180, e = -180;
    int count = 0;
    for (int i = 0; get(src, i, &p); i++, count++) {
        if (p.lat < s) s = p.lat;
        if (p.lat > n) n = p.lat;
        if (p.lon < w) w = p.lon;
        if (p.lon > e) e = p.lon;
    }
    if (!count || in.w < 6 || in.h < 3) return;
    ls_ink_keep(in);
    const double klat = 111195, klon = 111195 * cos((n + s) / 2 * M_PI / 180), asp = fk_dot_aspect();
    const int W = in.w * 2, H = (in.h - 1) * 4;
    /* metres a dot is tall; never closer than a city block across */
    double k = ((n - s) * klat) / (H - 6), kx = ((e - w) * klon) / ((W - 8) * asp);
    if (kx > k) k = kx;
    if (k < 100.0 / H) k = 100.0 / H;
    const double mid_lat = (n + s) / 2, mid_lon = (e + w) / 2;
#define PX(lo) ((int)lround(W / 2.0 + ((lo) - mid_lon) * klon / (k * asp)))
#define PY(la) ((int)lround(H / 2.0 - ((la) - mid_lat) * klat / k))
    if (!ls_ink_begin_braille(tui_rect_make(in.x, in.y, in.w, in.h - 1))) return;
    int px = 0, py = 0, sx = 0, sy = 0;
    for (int i = 0; get(src, i, &p); i++) {
        const int x = PX(p.lon), y = PY(p.lat);
        if (i && !p.start) {
            const uint8_t at = i > count * 3 / 4 ? FK_B(hue) : FK_A(hue);
            const bool steep = abs(y - py) > abs(x - px);
            ls_ink_line(px, py, x, y, at, 2, 0);
            ls_ink_line(px + steep, py + !steep, x + steep, y + !steep, at, 2, 0);
        }
        if (!i) { sx = x; sy = y; }
        px = x; py = y;
    }
    ls_ink_flush(sf, tui_rect_make(0, 0, 0, 0));
    tui_put_char(sf, in, in.x + sx / 2, in.y + sy / 4, 'o', FK_B(TUI_GREEN));
    if (me) { px = PX(me->lon); py = PY(me->lat); }
#undef PX
#undef PY
    if (px >= 0 && px < W && py >= 0 && py < H) tui_put_char(sf, in, in.x + px / 2, in.y + py / 4, me ? '@' : 'x', FK_B(me ? TUI_WHITE : TUI_RED));
    fk_scale(sf, in, in.x, in.y + in.h - 1, in.w / 3, k * 2 * asp, FK_A(TUI_CYAN));
    tui_put_str(sf, in, in.x + in.w - 3, in.y, "N ^", FK_B(TUI_RED));
}
static void cell_value(tui_surface *sf, tui_rect c, int i, int cols, const char *label, const char *v, uint8_t at)
{
    fk_value(sf, c, c.x + i % cols * (c.w / cols), c.y + i / cols * 3, label, v, at);
}
static const char *rec_line(char *t, size_t n, uint8_t *at)
{
    const bool on = ls_track_rec_running();
    const esp_err_t e = ls_track_rec_error();
    *at = e != ESP_OK ? FK_B(TUI_RED) : on ? FK_B(TUI_GREEN) : FK_A(TUI_CYAN);
    if (e == ESP_ERR_NOT_FOUND) snprintf(t, n, "Not recording: there is no card");
    else if (e != ESP_OK) snprintf(t, n, "Recording failed: %s", esp_err_to_name(e));
    else if (on) snprintf(t, n, fixed_now(&G->g) ? "Recording to the card: %d points" : "Recording, waiting for a fix: %d points", ls_track_points());
    else if (ls_track_points()) snprintf(t, n, "Not recording. %d points kept from last time", ls_track_points());
    else snprintf(t, n, "Not recording to the card");
    return t;
}
static void draw_trip_small(tui_surface *sf, tui_rect r)
{
    char t[32], a[24];
    take();
    const ls_trip_t *tr = &G->trip;
    const tui_rect in = fk_glass(sf, tui_rect_make(r.x, r.y, 23, r.h), " TRIP ");
    fk_dist(tr->dist_m, t, sizeof(t));
    char *unit = strchr(t, ' ');
    if (unit) *unit++ = 0;
    const int x = fk_big(sf, in, in.x, in.y, t, FK_B(TUI_CYAN)) + 1;
    tui_put_str(sf, in, x, in.y + 2, unit ? unit : "", FK_A(TUI_CYAN));
    double brg = 0, rng = 0;
    const bool back = tr->started && fixed_now(&G->g);
    if (back) ls_geo_bearing_range(G->g.lat_deg, G->g.lon_deg, tr->from_lat, tr->from_lon, &brg, &rng);
    static const char *const L[8] = {"MOVING", "BACK", "FASTEST", "AVERAGE", "CLIMBED", "STOPPED", "DOWN", "HIGHEST"};
    static const uint8_t C[8] = {TUI_GREEN, TUI_MAGENTA, TUI_YELLOW, TUI_CYAN, TUI_GREEN, TUI_WHITE, TUI_CYAN, TUI_YELLOW};
    for (int i = 0; i < 8 && 4 + i < in.h; i++) {
        if (i == 0) fk_span(tr->moving_ms / 1000, t, sizeof(t));
        else if (i == 1) { if (back) snprintf(t, sizeof(t), "%s %s", fk_dist(rng, a, sizeof(a)), rng > 5 ? ls_geo_compass(brg) : ""); else snprintf(t, sizeof(t), "--"); }
        else if (i == 2 || i == 3) snprintf(t, sizeof(t), "%.1f %s", fk_speed(i == 2 ? tr->max_mps : ls_trip_average(tr)), fk_speed_unit());
        else if (i == 5) fk_span(tr->still_ms / 1000, t, sizeof(t));
        else if (i == 7 && !tr->started) snprintf(t, sizeof(t), "--");
        else fk_len(i == 4 ? tr->climb_m : i == 6 ? tr->drop_m : tr->alt_hi, t, sizeof(t));
        tui_put_str(sf, in, in.x, in.y + 4 + i, L[i], LS_ATTR_DIM);
        fk_right(sf, in, in.x + in.w, in.y + 4 + i, FK_B(C[i]), t);
    }
    const tui_rect pi = fk_glass(sf, tui_rect_make(r.x + 23, r.y, r.w - 23, r.h), " YOUR WAY ");
    const pt_t me = {G->g.lat_deg, G->g.lon_deg, 0, false};
    if (tr->npath) draw_path(sf, pi, trip_pt, tr, fixed_now(&G->g) ? &me : NULL, TUI_CYAN);
    else fk_mid(sf, pi, pi.y + pi.h / 2, LS_ATTR_DIM, "waiting for a fix");
    give();
}
static void draw_trip(tui_surface *sf, tui_rect r)
{
    if (r.w < 90 && r.h < 30) { draw_trip_small(sf, r); return; }
    const bool wide = r.w >= 90, small = !wide && r.h < 36;
    char t[96], a[24];
    take();
    const ls_trip_t *tr = &G->trip;
    const int nh = small ? 8 : 12;
    const tui_rect nr = wide ? tui_rect_make(r.x, r.y, r.w * 2 / 5, r.h) : tui_rect_make(r.x, r.y, r.w, nh);
    const tui_rect in = fk_glass(sf, nr, " SINCE YOU SET OUT ");
    fk_dist(tr->dist_m, t, sizeof(t));
    char *unit = strchr(t, ' ');
    if (unit) *unit++ = 0;
    int x = fk_big(sf, in, in.x, in.y, t, FK_B(TUI_CYAN)) + 1;
    tui_put_str(sf, in, x, in.y + 2, unit ? unit : "", FK_A(TUI_CYAN));
    if (tr->started && fixed_now(&G->g)) {
        double brg, rng;
        ls_geo_bearing_range(G->g.lat_deg, G->g.lon_deg, tr->from_lat, tr->from_lon, &brg, &rng);
        fk_right(sf, in, in.x + in.w, in.y, LS_ATTR_DIM, "straight back");
        snprintf(t, sizeof(t), "%s %s", fk_dist(rng, a, sizeof(a)), rng > 5 ? ls_geo_compass(brg) : "");
        fk_right(sf, in, in.x + in.w, in.y + 1, FK_B(TUI_GREEN), t);
    }
    fk_right(sf, in, in.x + in.w, in.y + 2, tr->moving ? FK_B(TUI_GREEN) : LS_ATTR_DIM, !tr->started ? "waiting for a fix" : tr->moving ? "moving" : "standing still");
    const int cols = 4;
    const tui_rect g = tui_rect_make(in.x, in.y + 3 + (small ? 0 : 1), in.w, in.h - 3);
    char v[8][24];
    fk_span(tr->moving_ms / 1000, v[0], 24);
    fk_span(tr->still_ms / 1000, v[1], 24);
    snprintf(v[2], 24, "%.1f %s", fk_speed(ls_trip_average(tr)), fk_speed_unit());
    snprintf(v[3], 24, "%.1f %s", fk_speed(tr->max_mps), fk_speed_unit());
    fk_len(tr->climb_m, v[4], 24);
    fk_len(tr->drop_m, v[5], 24);
    if (tr->started) { fk_len(tr->alt_hi, v[6], 24); fk_len(tr->alt_lo, v[7], 24); } else { strcpy(v[6], "--"); strcpy(v[7], "--"); }
    static const char *const L[8] = {"MOVING", "STOPPED", "AVERAGE", "FASTEST", "CLIMBED", "CAME DOWN", "HIGHEST", "LOWEST"};
    static const uint8_t C[8] = {TUI_GREEN, TUI_WHITE, TUI_CYAN, TUI_YELLOW, TUI_GREEN, TUI_CYAN, TUI_YELLOW, TUI_WHITE};
    for (int i = 0; i < 8 && i / cols * 3 + 1 < g.h; i++) cell_value(sf, g, i, cols, L[i], v[i], FK_B(C[i]));
    const tui_rect pr = wide ? tui_rect_make(r.x + nr.w, r.y, r.w - nr.w, r.h)
                             : tui_rect_make(r.x, r.y + nh, r.w, r.h - nh - (small ? 0 : r.h >= 46 ? 12 : 9));
    const tui_rect pi = fk_glass(sf, pr, " THE WAY YOU CAME ");
    const pt_t me = {G->g.lat_deg, G->g.lon_deg, 0, false};
    if (tr->npath) draw_path(sf, pi, trip_pt, tr, fixed_now(&G->g) ? &me : NULL, TUI_CYAN);
    else fk_mid(sf, pi, pi.y + pi.h / 2, LS_ATTR_DIM, "the line starts with the first fix");
    /* height and speed over the hours, under the numbers or under the map */
    tui_rect hr = wide ? tui_rect_make(nr.x + 2, g.y + 6, nr.w - 4, nr.y + nr.h - 1 - g.y - 6)
                       : tui_rect_make(r.x, pr.y + pr.h, r.w, r.y + r.h - pr.y - pr.h);
    if (hr.h >= 5) {
        const bool longer = tr->coarse.n > 48;
        const ls_trip_hist_t *h = longer ? &tr->coarse : &tr->fine;
        hist_ctx_t c = {h, false, h->n < 60 ? 60 : h->n};
        float lo = 0, hi = 0;
        const tui_rect hi_r = wide ? hr : fk_glass(sf, hr, " HOW HIGH ");
        if (hist_range(&c, 20, &lo, &hi)) {
            fk_hills(sf, tui_rect_make(hi_r.x, hi_r.y, hi_r.w, hi_r.h - 1), hist_get, &c, c.n, lo, hi, 0);
            snprintf(t, sizeof(t), "%.0f to %s", ls_units_imperial() ? lo * 3.28084 : (double)lo, fk_len(hi, a, sizeof(a)));
            tui_put_str(sf, hi_r, hi_r.x, hi_r.y + hi_r.h - 1, t, LS_ATTR_DIM);
            const int mins = c.n * (longer ? 15 : 1) / 60;
            snprintf(t, sizeof(t), mins >= 120 ? "the last %d hours" : "the last %d minutes", mins >= 120 ? (mins + 30) / 60 : mins);
            fk_right(sf, hi_r, hi_r.x + hi_r.w, hi_r.y + hi_r.h - 1, LS_ATTR_DIM, t);
        } else tui_put_str(sf, hi_r, hi_r.x, hi_r.y, "height starts with the first 3D fix", LS_ATTR_DIM);
    }
    give();
}

static void when_text(int64_t w, char *out, size_t n)
{
    static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    struct tm tm;
    char c[12];
    if (w <= 0 || !ls_tz_local((time_t)w, &tm)) { snprintf(out, n, "no date"); return; }
    snprintf(out, n, "%.3s %d %s", MON + tm.tm_mon * 3, tm.tm_mday, fk_clock((time_t)w, c, sizeof(c)));
}
/* The recorder writes one name on every file; the file's own says more. */
static bool named(const track_t *k) { return k->sum && k->read && k->sum->name[0] && strcmp(k->sum->name, "LakeShark track"); }
static bool prof_get(void *p, int i, float *v) { const ls_trip_sum_t *t = p; if (i >= t->npt) return false; *v = t->pt[i].alt; return true; }
static ls_slide_pick_t tr_drag;
static void draw_tracks(tui_surface *sf, tui_rect r)
{
    char t[96], a[24], b[24];
    if (!G->listed && !s_busy) (void)work(JOB_LIST);
    const bool wide = r.w >= 90 || r.h < 30, small = !wide && r.h < 36;
    take();
    if (tr_sel >= G->ntrack) tr_sel = G->ntrack - 1;
    if (tr_sel < 0) tr_sel = 0;
    const int lh = wide ? r.h : small ? 9 : r.h / 3 + 1;
    const tui_rect lr = wide ? tui_rect_make(r.x, r.y, r.w >= 90 ? r.w * 2 / 5 : r.w / 2 + 1, r.h) : tui_rect_make(r.x, r.y, r.w, lh);
    const tui_rect in = fk_glass(sf, lr, " ON THE CARD ");
    const int fit = (in.h - 1) / 2;
    if (ls_slide_view(&tr_drag, tui_rect_make(in.x, in.y + 1, in.w, fit * 2), 2, &tr_top, G->ntrack, fit, &tr_sel)) tr_moved = true;
    if (!G->ntrack) {
        fk_put(sf, in, in.x, in.y, FK_B(TUI_WHITE), "%s", s_busy ? "Reading the card" : "No saved tracks on the card yet");
        fk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "%d points in the recording now", ls_track_points());
    } else {
        double all = 0, up = 0;
        uint32_t moving = 0;
        for (int i = 0; i < G->ntrack; i++) if (G->track[i].read && !G->track[i].bad) { all += G->track[i].sum->dist_m; up += G->track[i].sum->climb_m; moving += G->track[i].sum->moving_s; }
        fk_put(sf, in, in.x, in.y, FK_B(TUI_CYAN), in.w < 40 ? "%d tracks  %s" : "%d tracks  %s  %u h  +%s", G->ntrack, fk_dist(all, a, sizeof(a)), (unsigned)((moving + 1800) / 3600), fk_len(up, b, sizeof(b)));
    }
    for (int i = 0; i < fit && tr_top + i < G->ntrack; i++) {
        const track_t *k = &G->track[tr_top + i];
        const bool on = tr_top + i == tr_sel;
        const tui_rect c = tui_rect_make(in.x, in.y + 1 + i * 2, in.w, 2);
        if (on) tui_fill(sf, c, ' ', TUI_ATTR(TUI_BLACK, TUI_MAGENTA));
        const uint8_t hi = on ? TUI_ATTR(TUI_BLACK, TUI_MAGENTA) : FK_B(TUI_WHITE), lo = on ? hi : FK_A(TUI_CYAN);
        when_text(k->when, a, sizeof(a));
        fk_put(sf, c, c.x + 1, c.y, hi, "%s", a);
        if (c.w >= 40) fk_right(sf, c, c.x + c.w - 1, c.y, lo, named(k) ? k->sum->name : k->file);
        if (!k->read) fk_put(sf, c, c.x + 1, c.y + 1, lo, "reading");
        else if (k->bad) fk_put(sf, c, c.x + 1, c.y + 1, lo, "no track in this file");
        else {
            fk_put(sf, c, c.x + 1, c.y + 1, lo, "%s", fk_dist(k->sum->dist_m, a, sizeof(a)));
            if (k->sum->last > k->sum->first) fk_put(sf, c, c.x + (c.w < 40 ? 10 : 13), c.y + 1, lo, "%s", fk_span((uint32_t)(k->sum->last - k->sum->first), b, sizeof(b)));
            snprintf(t, sizeof(t), "+%s", fk_len(k->sum->climb_m, b, sizeof(b)));
            if (c.w >= 40) fk_right(sf, c, c.x + c.w - 1, c.y + 1, lo, t);
        }
        hit(c, HIT_TRACK + tr_top + i);
    }
    if (tr_top) hit(tui_rect_make(lr.x, lr.y, lr.w, 2), HIT_MORE_UP);
    if (tr_top + fit < G->ntrack) {
        snprintf(t, sizeof(t), " %d more v ", G->ntrack - tr_top - fit);
        fk_right(sf, lr, lr.x + lr.w - 3, lr.y + lr.h - 1, FK_B(TUI_MAGENTA), t);
        hit(tui_rect_make(lr.x, lr.y + lr.h - 2, lr.w, 2), HIT_MORE_DOWN);
    }
    const track_t *k = tr_sel < G->ntrack ? &G->track[tr_sel] : NULL;
    const tui_rect pr = wide ? tui_rect_make(r.x + lr.w, r.y, r.w - lr.w, r.h) : tui_rect_make(r.x, r.y + lh, r.w, r.h - lh);
    snprintf(t, sizeof(t), " %.30s ", k ? k->file : "NOTHING CHOSEN");
    const tui_rect pi = fk_glass(sf, pr, t);
    if (k && k->read && !k->bad) {
        ls_trip_sum_t *s = k->sum;
        if (named(k) && pi.w < 40) fk_mid(sf, tui_rect_make(pr.x, pr.y + pr.h - 1, pr.w, 1), pr.y + pr.h - 1, FK_B(TUI_WHITE), s->name);
        const int prof = pi.h >= 24 ? 6 : pi.h >= 15 ? 4 : 0, num = pi.h >= 13 && pi.w >= 40 ? 3 : 0;
        draw_path(sf, tui_rect_make(pi.x, pi.y, pi.w, pi.h - prof - num), sum_pt, s, NULL, TUI_MAGENTA);
        int y = pi.y + pi.h - prof - num;
        if (prof) {
            const float lo = s->alt_lo, hi = s->alt_hi - s->alt_lo < 20 ? s->alt_lo + 20 : s->alt_hi;
            fk_hills(sf, tui_rect_make(pi.x, y, pi.w, prof), prof_get, s, s->npt, lo, hi, 0);
            fk_right(sf, pi, pi.x + pi.w, y, FK_B(TUI_WHITE), fk_len(s->alt_hi, a, sizeof(a)));
            y += prof;
        }
        if (num) {
            const tui_rect g = tui_rect_make(pi.x, y + 1, pi.w, 2);
            cell_value(sf, g, 0, 4, "MOVING", fk_span(s->moving_s, a, sizeof(a)), FK_B(TUI_GREEN));
            snprintf(t, sizeof(t), "%.1f %s", s->moving_s ? fk_speed(s->dist_m / s->moving_s) : 0, fk_speed_unit());
            cell_value(sf, g, 1, 4, "AVERAGE", t, FK_B(TUI_CYAN));
            snprintf(t, sizeof(t), "%.1f %s", fk_speed(s->max_mps), fk_speed_unit());
            cell_value(sf, g, 2, 4, "FASTEST", t, FK_B(TUI_YELLOW));
            snprintf(t, sizeof(t), "%d", s->points);
            cell_value(sf, g, 3, 4, "POINTS", t, FK_B(TUI_WHITE));
        }
    } else if (k) fk_mid(sf, pi, pi.y + pi.h / 2, LS_ATTR_DIM, k->bad ? "no track in this file" : "reading");
    give();
}

/* ---- the code for a phone ----------------------------------------------------------- */

static void draw_qr(tui_surface *sf, tui_rect r)
{
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (ls_dui_desk()) ls_dui_well(sf, r, NULL); else tui_fill(sf, r, ' ', FK_A(TUI_WHITE));
    char t[64];
    ls_coord_text((ls_coord_fmt_t)fmt, G->g.lat_deg, G->g.lon_deg, t, sizeof(t));
    int h = r.h - 5, w = (h * ch + cw / 2) / cw;
    if (w > r.w - 2) { w = r.w - 2; h = w * cw / ch; }
    const tui_rect box = tui_rect_make(r.x + (r.w - w) / 2, r.y + 2 + (r.h - 5 - h) / 2, w, h);
    fk_mid(sf, r, r.y, FK_B(TUI_WHITE), "This place, for a phone's camera");
    if (ls_tui_has_images()) {
        tui_fill(sf, box, LS_TUI_IMAGE_CELL, TUI_DEFAULT_ATTR);
        ls_tui_image(box, G->qr_px, G->qr_side, G->qr_side, G->qr_serial);
    } else {
        for (int y = 0; y < (G->qr_side + 1) / 2 && y < box.h; y++)
            for (int x = 0; x < G->qr_side && x < box.w; x++) {
                const bool u = G->qr_px[y * 2 * G->qr_side + x] != 0, d = y * 2 + 1 < G->qr_side && G->qr_px[(y * 2 + 1) * G->qr_side + x] != 0;
                tui_put_char(sf, box, box.x + x, box.y + y, LS_TUI_QUAD(u, u, d, d), FK_B(TUI_WHITE));
            }
    }
    fk_mid(sf, r, r.y + r.h - 2, FK_B(TUI_GREEN), t);
    fk_mid(sf, r, r.y + r.h - 1, LS_ATTR_DIM, G->qr_text);
    hit(r, HIT_QR);
}

/* ---- the frame ------------------------------------------------------------------------ */

#define KEYS 4
static void page_keys(ls_btn_t *k)
{
    const bool on = ls_gps_running(), rec = ls_track_rec_running(), fix = fixed_now(&G->g);
    memset(k, 0, KEYS * sizeof(*k));
    k[3] = ls_opt_button(ctx());
    if (qr_on) {
        k[0] = (ls_btn_t){"DONE", "close the code", 'q', false, false, false};
        k[1] = (ls_btn_t){"NOTES", "copy it", 'c', false, false, false};
        k[2] = (ls_btn_t){"MESH", "send it", 'e', false, false, false};
        return;
    }
    if (page == PG_HERE) {
        k[0] = on ? (ls_btn_t){"MARK", "this place", 'p', false, !fix, false} : (ls_btn_t){"TURN ON", "receiver off", 'g', false, false, false};
        k[1] = (ls_btn_t){"SHARE", "code note mesh", 's', false, !fix, false};
        k[2] = (ls_btn_t){"MAP", "show me", 'm', false, !fix, false};
    } else if (page == PG_SKY) {
        k[0] = (ls_btn_t){"RECEIVER", on ? "on" : "off", 'g', on, false, false};
        k[1] = (ls_btn_t){"<", "satellite", 'k', false, !sat_count, false};
        k[2] = (ls_btn_t){">", "satellite", 'j', false, !sat_count, false};
    } else if (page == PG_TRIP) {
        k[0] = (ls_btn_t){rec ? "STOP" : "RECORD", rec ? "recording" : "to the card", 'r', rec, s_busy, false};
        k[1] = (ls_btn_t){"NEW TRIP", "from zero", 'z', false, false, false};
        k[2] = (ls_btn_t){"MAP", "show me", 'm', false, !fix, false};
    } else {
        const bool have = G->ntrack > 0 && G->track[tr_sel < G->ntrack ? tr_sel : 0].read;
        k[0] = (ls_btn_t){"SAVE", "the recording", 'e', false, s_busy || rec || !ls_track_points(), false};
        k[1] = (ls_btn_t){"ON MAP", "follow it", 'l', false, !have, false};
        k[2] = (ls_btn_t){"DELETE", "this track", 'd', false, !have || s_busy, false};
    }
}
static void go(int p) { page = (uint8_t)((p + PG_N) % PG_N); focus = -1; qr_on = false; if (page == PG_TRACKS && !s_busy) (void)work(JOB_LIST); }
static void sat_step(int d)
{
    uint8_t ord[LS_GPS_MAX_SATS];
    const int n = sat_order(ord);
    if (!n) return;
    int at = d > 0 ? -1 : n;
    for (int i = 0; i < n; i++) if (ord[i] == sat_sel) at = i;
    sat_sel = ord[(at + d + n) % n];
}
static void delete_done(int i)
{
    if (i != 0) return;
    if (work(JOB_DELETE)) return;
}
static void follow_track(void)
{
    if (tr_sel >= G->ntrack) return;
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", track_dir(), G->track[tr_sel].file);
    if (!ls_route_live_load(path, false)) { say("MAP could not read %s", G->track[tr_sel].file); return; }
    const ls_app_t *app = ls_app_by_id("map");
    const int at = app && app->screen ? ls_tui_screen_index_of(app->screen) : -1;
    if (at >= 0) ls_tui_screen_show(at);
}
static bool press(char c)
{
    switch (c) {
    case 'g': case 'm': return quick(c);
    case 'r': if (!s_busy) (void)quick('r'); return true;
    case 'p': mark_here(); return true;
    case 's': share_open(); return true;
    case 'q': qr_on = false; return true;
    case 'c': if (need_fix()) note_here(); return true;
    case 'f': set_fmt(fmt + 1); return true;
    case 'j': sat_step(1); return true;
    case 'k': sat_step(-1); return true;
    case 'z': take(); ls_trip_reset(&G->trip); give(); say("A new trip starts here"); return true;
    case 'l': follow_track(); return true;
    case 'e': if (qr_on) { if (need_fix()) mesh_pick(); } else (void)work(JOB_EXPORT); return true;
    case 'd':
        if (page != PG_TRACKS || tr_sel >= G->ntrack) return false;
        snprintf(G->job_file, sizeof(G->job_file), "%s", G->track[tr_sel].file);
        ls_picker_open("DELETE THIS TRACK?", delete_done);
        ls_picker_note(G->job_file);
        ls_picker_add("YES, DELETE", "it cannot come back"); ls_picker_as(LS_PICK_ERASE);
        ls_picker_add("KEEP IT", ""); ls_picker_as(LS_PICK_DO);
        ls_picker_select(1);
        return true;
    default: return false;
    }
}
static const char *news(uint8_t *at)
{
    static char t[96];
    *at = FK_B(TUI_GREEN);
    if (s_said[0] && now_ms() - s_said_ms < 6000) return s_said;
    s_said[0] = 0;
    if (s_busy) { *at = FK_A(TUI_CYAN); return "Working on the card"; }
    if (!fixed_now(&G->g) && page != PG_HERE) { *at = FK_B(TUI_YELLOW); return trouble(&G->g); }
    return rec_line(t, sizeof(t), at);
}
static void body(tui_surface *sf, tui_rect r)
{
    G->nhit = 0;
    if (qr_on) { draw_qr(sf, r); return; }
    if (page == PG_HERE) draw_here(sf, r);
    else if (page == PG_SKY) draw_sky(sf, r);
    else if (page == PG_TRIP) draw_trip(sf, r);
    else draw_tracks(sf, r);
}

static bool key(ls_tk_t k, char c);
#if LS_TUI_HAS_COMPACT
enum { DC_PAGE, DC_FMT = DC_PAGE + PG_N };
static const char *const MENUS[] = {"GPS", "View"};
static void desk_cmd(int n) { if (n < DC_FMT) go(n - DC_PAGE); else set_fmt(n - DC_FMT); }
static void desk_fill(int which, ls_dui_menu_t *m)
{
    if (which == 0) {
        ls_dui_menu_item(m, "Receiver on", "G", 'g', ls_gps_running() ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Record to the card", "R", 'r', (ls_track_rec_running() ? LS_DUI_CHECK : 0) | (s_busy ? LS_DUI_OFF : 0));
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Mark this place", "P", 'p', 0);
        ls_dui_menu_item(m, "Share this place...", "S", 's', 0);
        ls_dui_menu_item(m, "Here on MAP", "M", 'm', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "New trip", "Z", 'z', 0);
        ls_dui_menu_item(m, "Options...", "O", 'o', 0);
        return;
    }
    for (int i = 0; i < PG_N; i++) ls_dui_menu_item(m, TAB[i].name, NULL, LS_DF_CMD + DC_PAGE + i, page == i ? LS_DUI_CHECK : 0);
    ls_dui_menu_rule(m);
    for (int i = 0; i < LS_COORD_FORMATS; i++) ls_dui_menu_item(m, ls_coord_name((ls_coord_fmt_t)i), NULL, LS_DF_CMD + DC_FMT + i, fmt == i ? LS_DUI_CHECK : 0);
}
static const ls_df_app_t DESK = {MENUS, 2, desk_fill, key, desk_cmd, TUI_GREEN};
#endif

static void draw(tui_surface *sf, tui_rect a)
{
    if (!ready()) { ls_panel_notice(sf, a, NULL, "Not enough memory for GPS", "Close an app and come back"); return; }
    if (a.w < 36 || a.h < 16) { ls_panel_notice(sf, a, NULL, "Enlarge the pane", NULL); return; }
    if (!FMT_NAMES[0]) for (int i = 0; i < LS_COORD_FORMATS; i++) FMT_NAMES[i] = ls_coord_name((ls_coord_fmt_t)i);
    if (!fmt_read) {
        fmt_read = true;
#ifdef ESP_PLATFORM
        (void)ls_nvs_run(fmt_nvs, NULL, 0);
        if (fmt >= LS_COORD_FORMATS) fmt = 0;
#endif
    }
    ls_gps_get(&G->g);
    ls_compass_live(&G->imu);
#ifndef ESP_PLATFORM
    if (!G->sampled || now_ms() - G->sampled_ms >= 1000) sample(&G->g, now_ms());
#endif
    if (qr_on && !G->qr_side) qr_on = false;
    ls_btn_t k[KEYS];
    page_keys(k);
    uint8_t at;
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && a.w >= 60) {
        const tui_rect in = ls_df_begin(sf, a, &DESK, true);
        for (int i = 0; i < PG_N; i++) ls_df_tool(sf, TAB[i].name, '1' + i, page == i, false, TAB[i].hue);
        ls_df_gap();
        for (int i = 0; i < KEYS; i++) ls_df_tool(sf, k[i].label, k[i].key, k[i].on, k[i].dim, HUE);
        body(sf, in);
        ls_tui_status_set(news(&at), NULL);
        ls_df_end(sf);
        return;
    }
#endif
    const bool low = a.w >= 90 || a.h < 34;
    const int th = low ? 3 : 5, kh = ls_btn_page_height(low ? 4 : 6);
    fk_tabs(sf, tui_rect_make(a.x, a.y, a.w, th), TAB, PG_N, page, G->tab);
    body(sf, tui_rect_make(a.x, a.y + th, a.w, a.h - th - kh - 1));
    const char *n = news(&at);
    ls_safe_line(sf, a, a.y + a.h - kh - 1, n, at);
    const uint8_t hues[KEYS] = {HUE, HUE, HUE, TUI_CYAN};
    if (kh) ls_btn_bar_grid_slot(sf, tui_rect_make(a.x, a.y + a.h - kh, a.w, kh), k, KEYS, focus, 0, 1, hues);
    else ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y, a.w, 0), k, KEYS, focus, LS_BTN_SLOT_SCREEN);
}

/* Started on the way in: a screen about the receiver should not open on one
   nobody has started. Left running on the way out, with the trip. */
static void enter(void)
{
    s_shown = true;
    if (!ls_gps_running()) (void)ls_gps_start();
    focus = -1;
    qr_on = false;
    if (ready()) G->listed = false;
}
static void leave(void) { s_shown = false; qr_on = false; }

static bool key(ls_tk_t k, char c)
{
    if (!G) return false;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, c)) return true;
#endif
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (k == LS_TK_ESC && qr_on) { qr_on = false; return true; }
    if (k == LS_TK_TAB) { go(page + 1); return true; }
    const int d = k == LS_TK_DOWN || k == LS_TK_RIGHT ? 1 : k == LS_TK_UP || k == LS_TK_LEFT ? -1 : 0;
    if (d && page == PG_SKY) { sat_step(d); return true; }
    if (page == PG_TRACKS && (k == LS_TK_DOWN || k == LS_TK_UP)) { tr_moved = true; if (tr_sel + d >= 0 && tr_sel + d < G->ntrack) tr_sel += d; return true; }
    if (ls_btn_navigate(k, &slot, &focus, false)) return true;
    ls_btn_t b[KEYS];
    page_keys(b);
    if (k == LS_TK_ENTER) {
        if (focus >= 0 && focus < KEYS && ls_btn_enabled(0, focus)) { if (focus == 3) ls_opt_open(ctx()); else (void)press(b[focus].key); }
        else if (page == PG_TRACKS) follow_track();
        return true;
    }
    if (k != LS_TK_CHAR || !c) return false;
    if (c >= '1' && c < '1' + PG_N) { go(c - '1'); return true; }
    if (c == 'v') { go(page + 1); return true; }
    if (ls_opt_key(ctx(), c)) return true;
    return press(c);
}
static bool touch(int x, int y)
{
    if (page == PG_TRACKS && ls_slide_pick_tap_is_lift(&tr_drag)) return true;
    if (!G) return false;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_touch(x, y)) return true;
#endif
    const int b = ls_btn_hit(x, y);
    if (b >= 0 && b < KEYS) {
        ls_btn_t k[KEYS];
        page_keys(k);
        if (b == 3) ls_opt_open(ctx());
        else if (!k[b].dim) (void)press(k[b].key);
        return true;
    }
#if LS_TUI_HAS_COMPACT
    if (!ls_df_on(&DESK))
#endif
    {
        const int p = fk_tab_at(G->tab, PG_N, x, y);
        if (p >= 0) { go(p); return true; }
    }
    for (int i = G->nhit - 1; i >= 0; i--) if (tui_rect_contains(G->hit[i].r, x, y)) {
        const int id = G->hit[i].id;
        if (id >= HIT_TRACK) tr_moved = true;
        if (id == HIT_QR) qr_on = false;
        else if (id == HIT_MORE_UP) { if (tr_sel > 0) tr_sel = tr_top - 1; }
        else if (id == HIT_MORE_DOWN) { if (tr_sel + 1 < G->ntrack) tr_sel = tr_sel < G->ntrack - 4 ? tr_sel + 4 : G->ntrack - 1; }
        else if (id >= HIT_TRACK) tr_sel = id - HIT_TRACK;
        else if (id >= HIT_SAT) sat_sel = sat_sel == id - HIT_SAT ? -1 : id - HIT_SAT;
        else if (id >= HIT_FMT) set_fmt(id - HIT_FMT);
        return true;
    }
    return true;
}

/* Sideways on the square glass: the next page. */
static bool swipe(int dx, int dy, int col, int row) { (void)dy; (void)col; (void)row; if (dx) go(page + (dx < 0 ? 1 : -1)); return dx != 0; }

const ls_tui_screen_t ls_scr_gps = {
    .name = "GPS",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
};
