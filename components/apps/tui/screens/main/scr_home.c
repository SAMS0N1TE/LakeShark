/* HOME: the directory, and the state of the radio behind it.

   Seven groups - RADIO, SURVEY, NETWORKS, FIELD, COMMS, SYSTEM, USER - as
   icons, folders inside them, apps inside those: no tab bar of its own, a
   BACK on the way down. The tree is a layout (ls_home_layout.h): text that
   ships in the firmware, that the owner rearranges here with EDIT, and that
   goes to and from the card. Apps the layout does not name still show, in
   the place it marks for them, so a new app or a store install is never
   lost for want of a line. */

#include "../../ls_tui_screen.h"
#include "../../ls_i18n.h"
#include "scr_home.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "../../ls_app.h"
#include "../../ls_hills.h"
#include "../../ls_home_layout.h"
#include "../../ls_icons.h"
#include "../../ls_keyboard.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_tui_ui.h"
#include "../../ls_userapp.h"
#include "../../ls_value.h"
#include "../../ls_slide.h"
#if LS_HAS_SLIDES
#include "../ext/scr_sq_kit.h"
#include "ls_lora.h"
#include "ls_imu.h"
#endif

/* Fully qualified: a bare "perf.h" resolved to something else on this
   include path and every call fell through as an implicit declaration. */
#include "core/perf.h"
#include "radio/radio_health.h"
#include "radio/radio_endpoint.h"
#include "board/ls_gauge.h"
#include "core/ls_vitals.h"

#ifdef ESP_PLATFORM
#include "nvs.h"
#include "core/ls_nvs_safe.h"
#endif

extern const ls_tui_screen_t ls_scr_home;
/* Optional in a build: HOME works without either. */
extern bool ls_sdcard_mounted(void) __attribute__((weak));
extern bool ls_scr_subghz_open(int which) __attribute__((weak));
extern bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) __attribute__((weak));

#define MAX_TILES LS_APP_MAX
#define SD_LAYOUT "/sdcard/home_layout.txt"

typedef enum { E_GROUP, E_FOLDER, E_APP, E_LINK } ent_kind_t;
typedef struct {
    uint8_t kind;
    int16_t node;              /* layout node, -1: an app placed by default */
    const ls_app_t *app;       /* E_APP and E_LINK                           */
} ent_t;

/* Directory capacity is not a TUI stack budget. The UI task is the sole
   caller; drawing and input reuse the same zero-init PSRAM scratch. */
EXT_RAM_BSS_ATTR static ls_tile_t s_tiles[MAX_TILES];
EXT_RAM_BSS_ATTR static ent_t s_ent[MAX_TILES];
EXT_RAM_BSS_ATTR static ls_hl_t s_hl;
EXT_RAM_BSS_ATTR static char s_text[LS_HL_TEXT];
/* Where each registered app shows (by app index), and what each layout node
   holds: how many apps under it, which app it names, live, news. */
EXT_RAM_BSS_ATTR static int16_t s_place[LS_APP_MAX];
EXT_RAM_BSS_ATTR static bool s_named[LS_APP_MAX];
EXT_RAM_BSS_ATTR static int16_t s_count[LS_HL_NODES];
EXT_RAM_BSS_ATTR static int16_t s_node_app[LS_HL_NODES];
EXT_RAM_BSS_ATTR static bool s_live_at[LS_HL_NODES], s_news_at[LS_HL_NODES];
static uint32_t s_place_sig;
static bool s_place_ok;

static bool s_hl_ready, s_dirty, s_edit;
static int s_at = -1;                 /* the open group or folder; -1: the groups */
/* ALL APPS: every app A-Z as tiles, page after page, over whatever is open.
   It was a text list cut into letter ranges. */
static bool s_all_on;
static int s_all_back_sel, s_all_back_page;
/* Last rendered capacity also drives keyboard and touch page offsets. */
static int s_page_tiles = 6;
#define PAGE_TILES s_page_tiles
static int s_sel, s_tile_page;
static int s_rfocus = -1;            /* the RECENT app the keys are on, -1: none */
static bool s_error_detail;
static int s_error_page, s_error_pages;
static tui_rect s_error_banner;
static char s_note[64];

/* A newer verified build is known (main/ls_ota.c publishes ota.notify). */
static bool update_known(void)
{
    ls_val_t v;
    return ls_value_read("ota.notify", &v, NULL) && v.kind == LS_VAL_INT && v.i != 0;
}

/* ------------------------------------------------------------ storage -- */

/* The layout lives in NVS as its own text, written from a task whose stack
   is in internal RAM (ls_nvs_run): the UI task's is in PSRAM, where a flash
   write asserts. No key means the shipped layout, so a board nobody
   rearranged follows the firmware's own as it changes. */
/* Two keys: the layout, and the RECENT strip (its ids, '!' first when the
   owner turned the strip off). */
#define K_LAYOUT "layout1"
#define K_RECENT "recent"
#define K_SIDE   "side"      /* what the right edge does: scr_home.h */
#ifdef ESP_PLATFORM
typedef struct { int op; const char *key; char *buf; const char *cbuf; size_t len; } store_job_t;
static esp_err_t store_job(void *arg)
{
    store_job_t *j = arg;
    nvs_handle_t h;
    esp_err_t e = nvs_open("home", j->op ? NVS_READWRITE : NVS_READONLY, &h);
    if (e != ESP_OK) return e;
    if (j->op == 0) {
        size_t n = j->len;
        e = nvs_get_blob(h, j->key, j->buf, &n);
        j->len = e == ESP_OK ? n : 0;
    } else if (j->op == 1) {
        e = nvs_set_blob(h, j->key, j->cbuf, j->len);
        if (e == ESP_OK) e = nvs_commit(h);
    } else {
        e = nvs_erase_key(h, j->key);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = nvs_commit(h);
    }
    nvs_close(h);
    return e;
}
static size_t store_load(const char *key, char *buf, size_t cap)
{
    store_job_t j = {.op = 0, .key = key, .buf = buf, .len = cap - 1};
    if (ls_nvs_run(store_job, &j, 0) != ESP_OK) return 0;
    buf[j.len] = 0;
    return j.len;
}
static bool store_save(const char *key, const char *buf, size_t len)
{
    store_job_t j = {.op = 1, .key = key, .cbuf = buf, .len = len};
    return ls_nvs_run(store_job, &j, 0) == ESP_OK;
}
static bool store_erase(const char *key)
{
    store_job_t j = {.op = 2, .key = key};
    return ls_nvs_run(store_job, &j, 0) == ESP_OK;
}
#else
/* The host keeps them for the run, so the bench can rearrange, "reboot" and
   find them again. */
static char s_host_saved[LS_HL_TEXT];
static char s_host_small[4][256];      /* recent, quick, side, show */
static char *host_key(const char *key, size_t *cap)
{
    if (!strcmp(key, K_LAYOUT)) { *cap = sizeof(s_host_saved); return s_host_saved; }
    *cap = sizeof(s_host_small[0]);
    return s_host_small[!strcmp(key, "recent") ? 0 : !strcmp(key, "quick") ? 1 : !strcmp(key, K_SIDE) ? 2 : 3];
}
static size_t store_load(const char *key, char *buf, size_t cap)
{
    size_t have;
    snprintf(buf, cap, "%s", host_key(key, &have));
    return strlen(buf);
}
static bool store_save(const char *key, const char *buf, size_t len)
{
    (void)len;
    size_t cap;
    char *to = host_key(key, &cap);
    snprintf(to, cap, "%s", buf);
    return true;
}
static bool store_erase(const char *key)
{
    size_t cap;
    host_key(key, &cap)[0] = 0;
    return true;
}
#endif

static void layout_ready(void)
{
    if (s_hl_ready) return;
    s_hl_ready = true;
    char err[48];
    if (store_load(K_LAYOUT, s_text, sizeof(s_text)) && ls_hl_parse(&s_hl, s_text, err, sizeof(err))) return;
    ls_hl_default(&s_hl);
}

static void save_now(void)
{
    if (!s_dirty) return;
    /* Still owed until it is kept: the next save tries again, so a layout
       trimmed after "too large" is not lost at the next restart. */
    const size_t n = ls_hl_write(&s_hl, s_text, sizeof(s_text));
    if (!n) { snprintf(s_note, sizeof(s_note), "%s", ls_tr("Layout too large to keep")); return; }
    if (!strcmp(s_text, LS_HL_DEFAULT_TEXT)) store_erase(K_LAYOUT);
    else if (!store_save(K_LAYOUT, s_text, n)) {
        snprintf(s_note, sizeof(s_note), "%s", ls_tr("Could not save the layout"));
        return;
    }
    s_dirty = false;
}

/* -------------------------------------------------------------- quick -- */

/* QUICK, under the groups: the free rows a fixed bar used to take. Six
   slots the owner fills: an app pinned there, MUTE, or left to the apps
   last opened from HOME. Ids, not pointers, so a card app that goes away
   is just skipped. Kept in NVS on leaving HOME, and only when changed. */
#define RECENT_MAX 6
#define RECENT_ID 24
#define QUICK_SLOTS 6
#define K_QUICK "quick"
#define Q_MUTE_ID "@mute"
static char s_recent[RECENT_MAX][RECENT_ID];
static int s_nrecent;
static char s_quick[QUICK_SLOTS][RECENT_ID];   /* "": a recent app; Q_MUTE_ID; an app id */
static bool s_recent_ready, s_recent_dirty, s_quick_dirty, s_recent_off;
static const char *const RECENT_SEED[] = { "p25", "fm", "adsb", "map" };
/* What shows besides the tiles, each switched in OPTIONS: the receiver's
   panel and the QUICK strip. Kept as one digit; both on is no key. */
#define K_SHOW "show"
#define SHOW_RX 1
#define SHOW_QUICK 2
static uint8_t s_show = SHOW_RX | SHOW_QUICK;
static bool s_show_dirty;
static const char *const QUICK_SEED[QUICK_SLOTS] = { "", "", "", Q_MUTE_ID, "", "" };

/* Optional in a build, like the card: no audio, no MUTE. */
extern bool audio_is_muted(void) __attribute__((weak));
extern void audio_mute_set(bool muted) __attribute__((weak));
static bool mute_here(void) { return audio_is_muted && audio_mute_set; }

static void recent_seed(void)
{
    s_nrecent = 0;
    for (size_t i = 0; i < sizeof(RECENT_SEED) / sizeof(RECENT_SEED[0]) && s_nrecent < RECENT_MAX; i++)
        snprintf(s_recent[s_nrecent++], RECENT_ID, "%s", RECENT_SEED[i]);
}

static void quick_seed(void)
{
    for (int i = 0; i < QUICK_SLOTS; i++) snprintf(s_quick[i], RECENT_ID, "%s", QUICK_SEED[i]);
}

/* "a,b,c" into rows; empty fields kept when `keep_empty` (the slots). */
static int split_ids(const char *p, char (*out)[RECENT_ID], int max, bool keep_empty)
{
    int n = 0;
    while (n < max) {
        const char *c = strchr(p, ',');
        const size_t len = c ? (size_t)(c - p) : strlen(p);
        if (len < RECENT_ID && (len || keep_empty)) { memcpy(out[n], p, len); out[n++][len] = 0; }
        else if (keep_empty) out[n++][0] = 0;      /* an id too long: its slot stays, empty */
        if (!c) break;
        p = c + 1;
    }
    return n;
}

static void recent_ready(void)
{
    if (s_recent_ready) return;
    s_recent_ready = true;
    char t[256];
    quick_seed();
    if (store_load(K_QUICK, t, sizeof(t))) {
        char got[QUICK_SLOTS][RECENT_ID];
        const int n = split_ids(t, got, QUICK_SLOTS, true);
        for (int i = 0; i < n; i++) memcpy(s_quick[i], got[i], RECENT_ID);
        for (int i = n; i < QUICK_SLOTS; i++) s_quick[i][0] = 0;
    }
    if (store_load(K_SHOW, t, sizeof(t)) && t[0] >= '0' && t[0] <= '3') s_show = (uint8_t)(t[0] - '0');
    if (!store_load(K_RECENT, t, sizeof(t))) { recent_seed(); return; }
    s_recent_off = t[0] == '!';
    s_nrecent = split_ids(t + (s_recent_off ? 1 : 0), s_recent, RECENT_MAX, false);
}

static void recent_note(const char *id)
{
    if (!id || !*id || strlen(id) >= RECENT_ID) return;
    recent_ready();
    int at = -1;
    for (int i = 0; i < s_nrecent; i++) if (!strcmp(s_recent[i], id)) { at = i; break; }
    if (at == 0) return;
    const bool grow = at < 0 && s_nrecent < RECENT_MAX;
    if (at < 0) at = grow ? s_nrecent : RECENT_MAX - 1;
    for (int i = at; i > 0; i--) memcpy(s_recent[i], s_recent[i - 1], RECENT_ID);
    snprintf(s_recent[0], RECENT_ID, "%s", id);
    if (grow) s_nrecent++;
    s_recent_dirty = true;
}

static size_t join_ids(char *t, size_t cap, const char *lead, char (*ids)[RECENT_ID], int n)
{
    size_t at = (size_t)snprintf(t, cap, "%s", lead);
    for (int i = 0; i < n && at < cap; i++) {
        const int w = snprintf(t + at, cap - at, "%s%s", i ? "," : "", ids[i]);
        if (w < 0 || (size_t)w >= cap - at) break;
        at += (size_t)w;
    }
    return at < cap ? at : cap - 1;
}

static void recent_save(void)
{
    char t[256];
    if (s_recent_dirty) {
        s_recent_dirty = false;
        store_save(K_RECENT, t, join_ids(t, sizeof(t), s_recent_off ? "!" : "", s_recent, s_nrecent));
    }
    if (s_quick_dirty) {
        s_quick_dirty = false;
        bool seed = true;
        for (int i = 0; i < QUICK_SLOTS; i++) seed &= !strcmp(s_quick[i], QUICK_SEED[i]);
        if (seed) store_erase(K_QUICK);
        else store_save(K_QUICK, t, join_ids(t, sizeof(t), "", s_quick, QUICK_SLOTS));
    }
    if (s_show_dirty) {
        s_show_dirty = false;
        if (s_show == (SHOW_RX | SHOW_QUICK)) store_erase(K_SHOW);
        else { t[0] = (char)('0' + s_show); t[1] = 0; store_save(K_SHOW, t, 1); }
    }
}

/* The apps behind the ids, those running first, in the order last used. */
static int recent_list(const ls_app_t **out, int max)
{
    recent_ready();
    int n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < s_nrecent && n < max; i++) {
            const ls_app_t *a = ls_app_by_id(s_recent[i]);
            if (!a || !a->name || a->screen == &ls_scr_home) continue;
            const bool live = a->live && a->live();
            if (live != (pass == 0)) continue;
            int j = 0;
            while (j < n && out[j] != a) j++;
            if (j == n) out[n++] = a;
        }
    return n;
}

static bool quick_pinned(const ls_app_t *a)
{
    for (int i = 0; a && a->id && i < QUICK_SLOTS; i++) if (ls_app_by_id(s_quick[i]) == a) return true;
    return false;
}

/* What the strip shows, slot by slot: a slot left to RECENT takes the next
   recent app not pinned elsewhere, or nothing with RECENT turned off. */
enum { Q_APP, Q_MUTE };
typedef struct { uint8_t kind; int8_t slot; bool pinned; const ls_app_t *app; } qent_t;

static int quick_list(qent_t *out, int max)
{
    recent_ready();
    const ls_app_t *rec[RECENT_MAX];
    const int nr = recent_list(rec, RECENT_MAX);
    int n = 0, ri = 0;
    for (int s = 0; s < QUICK_SLOTS && n < max; s++) {
        const char *q = s_quick[s];
        if (!strcmp(q, Q_MUTE_ID)) {
            if (mute_here()) out[n++] = (qent_t){Q_MUTE, (int8_t)s, true, NULL};
            continue;
        }
        if (q[0]) {
            const ls_app_t *a = ls_app_by_id(q);
            if (a && a->name && a->screen != &ls_scr_home) out[n++] = (qent_t){Q_APP, (int8_t)s, true, a};
            continue;
        }
        if (s_recent_off) continue;
        while (ri < nr && quick_pinned(rec[ri])) ri++;
        if (ri < nr) out[n++] = (qent_t){Q_APP, (int8_t)s, false, rec[ri++]};
    }
    return n;
}

/* ------------------------------------------------------------ placing -- */

static const ls_app_t *link_app(int node, int *arg)
{
    char id[LS_HL_REF];
    snprintf(id, sizeof(id), "%s", s_hl.node[node].ref);
    char *colon = strchr(id, ':');
    if (!colon) return NULL;
    *colon = 0;
    if (arg) *arg = (int)strtol(colon + 1, NULL, 10);
    return ls_app_by_id(id);
}

static void chain(int node, int16_t *count, bool *mark)
{
    for (int g = 0; node >= 0 && node < LS_HL_NODES && g <= LS_HL_DEPTH + 1; g++) {
        if (count) count[node]++;
        if (mark) mark[node] = true;
        node = s_hl.node[node].parent;
    }
}

/* A card app the layout does not name goes to the group its manifest asks
   for, while a group of that name is there; else to the !user folder (CUSTOM APPS). */
static int card_group(const ls_app_t *a)
{
    if (a->cat != LS_APP_USER) return -1;
    const char *want = a->group == LS_APP_GROUP_RADIO ? "RADIO" : a->group == LS_APP_GROUP_FIELD ? "FIELD"
                     : a->group == LS_APP_GROUP_SYSTEM ? "SYSTEM" : NULL;
    if (!want) return -1;
    int16_t g[LS_HL_GROUPS];
    const int ng = ls_hl_children(&s_hl, -1, g, LS_HL_GROUPS);
    for (int i = 0; i < ng; i++) if (!strcmp(s_hl.node[g[i]].name, want)) return g[i];
    return -1;
}

/* Where every app shows. Cheap to ask, so it is asked on every draw; the
   work is redone only when the layout or the set of apps changed. */
static void place_refresh(void)
{
    layout_ready();
    const int na = ls_app_count() < LS_APP_MAX ? ls_app_count() : LS_APP_MAX;
    uint32_t sig = s_hl.gen * 2654435761u + (uint32_t)na;
    for (int i = 0; i < na; i++) {
        const ls_app_t *a = ls_app_at(i);
        sig = sig * 31u + (uint32_t)(uintptr_t)a + (a && a->id ? (uint32_t)(uint8_t)a->id[0] * 7u + (uint32_t)strlen(a->id) : 0u);
    }
    if (s_place_ok && sig == s_place_sig) return;
    s_place_ok = true;
    s_place_sig = sig;
    memset(s_count, 0, sizeof(s_count));
    for (int k = 0; k < LS_HL_NODES; k++) s_node_app[k] = -1;
    for (int i = 0; i < na; i++) {
        const ls_app_t *a = ls_app_at(i);
        s_place[i] = -1;
        s_named[i] = false;
        if (!a || !a->id || a->screen == &ls_scr_home) continue;
        int node = ls_hl_find_app(&s_hl, a->id);
        if (node < 0) node = ls_hl_find_app(&s_hl, ls_app_search_alias(a, NULL));
        if (node >= 0) { s_node_app[node] = (int16_t)i; s_named[i] = true; }
        int c = node >= 0 ? s_hl.node[node].parent : card_group(a);
        if (c < 0) c = ls_hl_drop(&s_hl, a->cat == LS_APP_USER ? LS_HL_DROP_USER : LS_HL_DROP_BUILTIN);
        s_place[i] = (int16_t)c;
        chain(c, s_count, NULL);
    }
    for (int k = 0; k < s_hl.n; k++) {
        if (s_hl.node[k].kind != LS_HL_LINK) continue;
        const ls_app_t *a = link_app(k, NULL);
        for (int i = 0; a && i < na; i++) if (ls_app_at(i) == a) s_node_app[k] = (int16_t)i;
        if (s_node_app[k] >= 0) chain(s_hl.node[k].parent, s_count, NULL);
    }
    if (s_at >= 0 && !ls_hl_is_container(&s_hl, s_at)) s_at = -1;
}

/* Live and news marks for the tiles: a running TIME MACHINE lights its
   folder and its group, and UPDATE's news lights SOFTWARE and SYSTEM. */
static void marks_refresh(void)
{
    memset(s_live_at, 0, sizeof(s_live_at));
    memset(s_news_at, 0, sizeof(s_news_at));
    const bool news = update_known();
    const int na = ls_app_count() < LS_APP_MAX ? ls_app_count() : LS_APP_MAX;
    for (int i = 0; i < na; i++) {
        const ls_app_t *a = ls_app_at(i);
        if (!a || s_place[i] < 0) continue;
        if (a->live && a->live()) chain(s_place[i], NULL, s_live_at);
        if (news && a->id && !strcmp(a->id, "update")) chain(s_place[i], NULL, s_news_at);
    }
}

static int group_of(int node)
{
    for (int g = 0; node >= 0 && g <= LS_HL_DEPTH + 1; g++) {
        if (s_hl.node[node].parent < 0) return node;
        node = s_hl.node[node].parent;
    }
    return -1;
}

static uint8_t hue_of(int node)
{
    const int g = group_of(node);
    if (node >= 0 && s_hl.node[node].hue) return s_hl.node[node].hue;
    return g >= 0 && s_hl.node[g].hue ? s_hl.node[g].hue : TUI_CYAN;
}

/* A folder without an icon of its own shows its first app's. */
static int icon_of(int node, int guard)
{
    if (s_hl.node[node].icon) return s_hl.node[node].icon;
    if (guard > LS_HL_DEPTH) return LS_ICON_FILES;
    int16_t kid[LS_HL_NODES];
    const int nk = ls_hl_children(&s_hl, node, kid, LS_HL_NODES);
    for (int i = 0; i < nk; i++) {
        const ls_hl_node_t *k = &s_hl.node[kid[i]];
        if ((k->kind == LS_HL_APP || k->kind == LS_HL_LINK) && s_node_app[kid[i]] >= 0)
            return k->icon ? k->icon : ls_app_at(s_node_app[kid[i]])->icon;
        if (k->kind == LS_HL_FOLDER && s_count[kid[i]]) return icon_of(kid[i], guard + 1);
    }
    const int na = ls_app_count() < LS_APP_MAX ? ls_app_count() : LS_APP_MAX;
    for (int i = 0; i < na; i++)
        if (s_place[i] == node && !s_named[i]) return ls_app_at(i)->icon;
    return LS_ICON_FILES;
}

static void all_sorted(void);
EXT_RAM_BSS_ATTR static const ls_app_t *s_all[LS_APP_MAX];
EXT_RAM_BSS_ATTR static int16_t s_all_where[LS_APP_MAX];
static int s_nall;

/* ALL APPS' tiles: each app under the name of the group or folder it sits in,
   so the A-Z page also teaches where things live. */
static int build_all(void)
{
    all_sorted();
    marks_refresh();
    int n = 0;
    for (int i = 0; i < s_nall && n < MAX_TILES; i++, n++) {
        const ls_app_t *a = s_all[i];
        const int at = s_all_where[i];
        s_ent[n] = (ent_t){E_APP, -1, a};
        s_tiles[n] = (ls_tile_t){ a->name, at >= 0 ? s_hl.node[at].name : "",
                                  a->icon, a->hue, a->live && a->live(),
                                  a->id && !strcmp(a->id, "update") && update_known(),
                                  0, a->cat == LS_APP_USER };
    }
    return n;
}

#if LS_HAS_SLIDES
/* The Meshnology W16 on the USB port: LAKE TV, and ears for the mesh. */
bool ls_w16_present(void);
#pragma weak ls_w16_present
const char *ls_tv_tile_name(void);
#pragma weak ls_tv_tile_name
static bool w16_here(void) { return ls_w16_present && ls_w16_present() && !ls_lora_present(); }

/* With a W16 in, LAKE TV is what the board does best: first of all tiles,
   under the channel it was last on. Its place in SIGNALS stays. */
static const ls_app_t *tv_first(void)
{
    if (s_edit || !ls_tui_is_square() || !w16_here()) return NULL;
    const int na = ls_app_count() < LS_APP_MAX ? ls_app_count() : LS_APP_MAX;
    for (int i = 0; i < na; i++) if (ls_app_at(i) && ls_app_at(i)->id && !strcmp(ls_app_at(i)->id, "tv")) return ls_app_at(i);
    return NULL;
}
#endif

/* On the small square board a tile says which part its app is waiting for. */
static const char *tile_missing(const char *id)
{
#if LS_HAS_SLIDES
    static const struct { const char *id; char part; } NEEDS[] = {
        {"link", 'w'}, {"update", 'w'}, {"store", 'w'}, {"rtltcp", 'w'}, {"party", 'w'}, {"chat", 'w'},
        {"compass", 'm'}, {"mesh", 'l'}, {"lorasniff", 'l'}, {"tmach", 'l'},
    };
    if (!id || !ls_tui_is_square()) return "";
    for (unsigned i = 0; i < sizeof(NEEDS) / sizeof(NEEDS[0]); i++) {
        if (strcmp(NEEDS[i].id, id)) continue;
        if (!strcmp(id, "mesh") && w16_here()) return "W16 listens";
        if (NEEDS[i].part == 'w') return sq_no_wifi_module() ? "no Wi-Fi card" : "";
        if (NEEDS[i].part == 'l') return !ls_lora_present() ? "no LoRa radio" : "";
        return !ls_imu_has_compass() ? "level only" : "";
    }
#else
    (void)id;
#endif
    return "";
}

/* Waiting for a part this board has not got: last in its group, and dim.
   COMPASS still tells level, so it stays where it is. */
static bool cannot_run(const ent_t *e)
{ return e->kind == E_APP && e->app && !strncmp(tile_missing(e->app->id), "no ", 3); }

static void missing_last(int n)
{
    EXT_RAM_BSS_ATTR static ent_t off[MAX_TILES];
    int keep = 0, no = 0;
    for (int i = 0; i < n; i++) {
        if (cannot_run(&s_ent[i])) off[no++] = s_ent[i];
        else s_ent[keep++] = s_ent[i];
    }
    for (int i = 0; i < no; i++) s_ent[keep + i] = off[i];
}

static int build(void)
{
    if (s_all_on) return build_all();
    place_refresh();
    marks_refresh();
    int n = 0;
    int16_t kid[LS_HL_NODES];
    const int nk = ls_hl_children(&s_hl, s_at, kid, LS_HL_NODES);
#if LS_HAS_SLIDES
    if (s_at < 0 && tv_first()) s_ent[n++] = (ent_t){E_APP, -1, tv_first()};
#endif
    for (int i = 0; i < nk && n < MAX_TILES; i++) {
        const int k = kid[i];
        const ls_hl_node_t *nd = &s_hl.node[k];
        if (nd->kind == LS_HL_GROUP) s_ent[n++] = (ent_t){E_GROUP, (int16_t)k, NULL};
        else if (nd->kind == LS_HL_FOLDER) {
            /* An empty folder hides, except to the one rearranging. */
            if (s_count[k] || s_edit) s_ent[n++] = (ent_t){E_FOLDER, (int16_t)k, NULL};
        } else if (s_node_app[k] >= 0) {
            s_ent[n++] = (ent_t){(uint8_t)(nd->kind == LS_HL_LINK ? E_LINK : E_APP), (int16_t)k, ls_app_at(s_node_app[k])};
        }
    }
    const int na = ls_app_count() < LS_APP_MAX ? ls_app_count() : LS_APP_MAX;
    for (int i = 0; s_at >= 0 && i < na && n < MAX_TILES; i++)
        if (s_place[i] == s_at && !s_named[i]) s_ent[n++] = (ent_t){E_APP, -1, ls_app_at(i)};
    if (!s_edit && ls_tui_is_square()) missing_last(n);

    for (int i = 0; i < n; i++) {
        const ent_t *e = &s_ent[i];
        ls_tile_t *t = &s_tiles[i];
        if (e->kind == E_GROUP || e->kind == E_FOLDER) {
            const ls_hl_node_t *nd = &s_hl.node[e->node];
            const int c = s_count[e->node];
            *t = (ls_tile_t){ nd->name, nd->sub, icon_of(e->node, 0), hue_of(e->node),
                              s_live_at[e->node], s_news_at[e->node], (uint8_t)(c > 255 ? 255 : c), false };
            if (strstr(nd->sub, "Wi-Fi") && tile_missing("link")[0]) t->sub = "Wardrive";
        } else {
            const ls_app_t *a = e->app;
            const ls_hl_node_t *nd = e->node >= 0 ? &s_hl.node[e->node] : NULL;
            const bool link = e->kind == E_LINK;
            /* Tiles carry the main title only; the subtitle row stays blank. */
            *t = (ls_tile_t){ link ? nd->name : a->name, tile_missing(a->id),
                              link && nd->icon ? nd->icon : a->icon,
                              link && nd->hue ? nd->hue : a->hue,
                              a->live && a->live(),
                              !link && a->id && !strcmp(a->id, "update") && update_known(),
                              0, a->cat == LS_APP_USER };
            if (cannot_run(e)) t->hue = TUI_BLACK | TUI_BRIGHT;
#if LS_HAS_SLIDES
            if (s_at < 0) t->sub = ls_tv_tile_name && ls_tv_tile_name()[0] ? ls_tv_tile_name() : "W16 ready";
#endif
        }
    }
    return n;
}

/* "RADIO / RECEIVERS" for a container, "HOME" for the top. */
static void path_of(int node, char *out, size_t cap)
{
    if (node < 0) { snprintf(out, cap, "HOME"); return; }
    int up[LS_HL_DEPTH + 2], n = 0;
    for (int k = node; k >= 0 && n < LS_HL_DEPTH + 2; k = s_hl.node[k].parent) up[n++] = k;
    out[0] = 0;
    size_t at = 0;
    for (int i = n - 1; i >= 0 && at < cap; i--) {
        const int w = snprintf(out + at, cap - at, "%s%s", i == n - 1 ? "" : " / ", s_hl.node[up[i]].name);
        if (w < 0) break;
        at += (size_t)w;
    }
}

/* ------------------------------------------------------------ opening -- */

static void open_app(const ls_app_t *app)
{
    if (app) recent_note(app->id);
    for (int i = 0; i < ls_app_count(); i++)
        if (ls_app_at(i) == app) { ls_app_open(i); break; }
}

static void go_into(int node)
{
    s_all_on = false;
    s_at = node;
    s_sel = s_tile_page = 0;
    s_rfocus = -1;
}

static void open_ent(int i)
{
    const ent_t *e = &s_ent[i];
    if (e->kind == E_GROUP || e->kind == E_FOLDER) { go_into(e->node); return; }
    if (e->kind == E_LINK) {
        int arg = 0;
        const ls_app_t *a = link_app(e->node, &arg);
        if (a && a->id && !strcmp(a->id, "subghz") && ls_scr_subghz_open && ls_scr_subghz_open(arg)) { recent_note(a->id); return; }
        if (a) {
            char id[LS_HL_REF];
            snprintf(id, sizeof(id), "%s", s_hl.node[e->node].ref);
            char *colon = strchr(id, ':');
            if (colon) { *colon = 0; ls_app_request_alias(id); }
            open_app(a);
        }
        return;
    }
    if (e->node >= 0) ls_app_request_alias(s_hl.node[e->node].ref);
    open_app(e->app);
}

/* Up one level, with the cursor on the folder that was open. */
static bool go_up(void)
{
    if (s_all_on) {
        s_all_on = false;
        s_sel = s_all_back_sel;
        s_tile_page = s_all_back_page;
        s_rfocus = -1;
        return true;
    }
    if (s_at < 0) return false;
    const int was = s_at;
    s_at = s_hl.node[was].parent;
    s_sel = 0;
    const int n = build();
    for (int i = 0; i < n; i++) if (s_ent[i].node == was) s_sel = i;
    s_tile_page = PAGE_TILES ? s_sel / PAGE_TILES : 0;
    return true;
}

/* ------------------------------------------------------------ editing -- */

static int s_act_ent = -1;            /* the entry being edited                 */
enum { ACT_MOVE, ACT_EARLIER, ACT_LATER, ACT_RENAME, ACT_REMOVE };
static int s_act[6], s_nact;
static int16_t s_dest[LS_PICKER_MAX];
static int s_ndest;
static int s_act_node = -1;           /* its node, once it has one              */

static void changed(void)
{
    s_dirty = true;
    s_place_ok = false;
}

/* An app shown by default has no node until it is moved: it gets one where
   it stands, last. */
static int node_for(int e)
{
    if (e < 0) return -1;
    if (s_ent[e].node >= 0) return s_ent[e].node;
    if (s_ent[e].kind != E_APP || !s_ent[e].app || s_at < 0) return -1;
    const int k = ls_hl_add_app(&s_hl, s_at, s_ent[e].app->id);
    if (k >= 0) { s_ent[e].node = (int16_t)k; changed(); }
    return k;
}

static const char *ent_name(int e)
{
    const ent_t *x = &s_ent[e];
    return x->kind == E_APP ? x->app->name : s_hl.node[x->node].name;
}

static void position_detail(int node, char *out, size_t cap)
{
    int16_t sib[LS_HL_NODES];
    const int n = ls_hl_children(&s_hl, s_hl.node[node].parent, sib, LS_HL_NODES);
    int at = 0;
    for (int i = 0; i < n; i++) if (sib[i] == node) at = i + 1;
    snprintf(out, cap, ls_tr("place %d of %d"), at, n);
}

static void act_done(int idx);
static void act_open(int e);

/* BACK from MOVE TO is the item's own list again. */
static void dest_back(void) { if (s_act_ent >= 0) act_open(s_act_ent); }

static void dest_done(int idx)
{
    if (idx < 0 || idx >= s_ndest) return;
    const int node = node_for(s_act_ent);
    if (node < 0) return;
    if (ls_hl_move(&s_hl, node, s_dest[idx])) {
        changed();
        char p[40];
        path_of(s_dest[idx], p, sizeof(p));
        snprintf(s_note, sizeof(s_note), "%s -> %s", s_hl.node[node].kind == LS_HL_APP && s_ent[s_act_ent].app ? s_ent[s_act_ent].app->name : s_hl.node[node].name, p);
    } else {
        snprintf(s_note, sizeof(s_note), "%s", ls_tr("Cannot go there: too deep"));
    }
    if (s_sel >= build()) s_sel = 0;
}

static void open_dest(void)
{
    ls_picker_open(ls_tr("MOVE TO"), dest_done);
    s_ndest = 0;
    const int node = s_act_ent >= 0 ? s_ent[s_act_ent].node : -1;
    const int here = s_at;
    /* Every group and folder, in tree order, as its path. */
    int16_t stack[LS_HL_NODES];
    int sp = 0;
    int16_t g[LS_HL_GROUPS];
    const int ng = ls_hl_children(&s_hl, -1, g, LS_HL_GROUPS);
    for (int i = ng - 1; i >= 0; i--) stack[sp++] = g[i];
    while (sp && s_ndest < LS_PICKER_MAX) {
        const int k = stack[--sp];
        if (node >= 0 && ls_hl_within(&s_hl, k, node)) continue;      /* not into itself */
        if (k != here) {
            char p[LS_PICKER_TEXT];
            path_of(k, p, sizeof(p));
            char d[24];
            snprintf(d, sizeof(d), ls_tr(s_count[k] == 1 ? "%d app" : "%d apps"), s_count[k]);
            if (ls_picker_add(p, d)) s_dest[s_ndest++] = (int16_t)k;
        }
        int16_t kid[LS_HL_NODES];
        const int nk = ls_hl_children(&s_hl, k, kid, LS_HL_NODES);
        for (int i = nk - 1; i >= 0 && sp < LS_HL_NODES; i--)
            if (s_hl.node[kid[i]].kind == LS_HL_FOLDER) stack[sp++] = kid[i];
    }
    ls_picker_back(dest_back);
}

static void rename_done(const char *text)
{
    if (s_act_node >= 0 && ls_hl_rename(&s_hl, s_act_node, text)) changed();
}

static void act_open(int e)
{
    s_act_ent = e;
    s_act_node = s_ent[e].node;
    const ent_t *x = &s_ent[e];
    char title[40];
    snprintf(title, sizeof(title), "%s %s", ls_tr("EDIT"), ent_name(e));
    ls_picker_open(title, act_done);
    ls_picker_keep_open();
    s_nact = 0;
    char where[24] = "";
    if (s_act_node >= 0) position_detail(s_act_node, where, sizeof(where));
    if (x->kind != E_GROUP) {
        ls_picker_add(ls_tr("Move to..."), ls_tr("another group or folder")); ls_picker_as(LS_PICK_OPEN);
        s_act[s_nact++] = ACT_MOVE;
    }
    ls_picker_add(ls_tr("Move earlier"), where[0] ? where : ls_tr("one place left")); ls_picker_as(LS_PICK_DO);
    s_act[s_nact++] = ACT_EARLIER;
    ls_picker_add(ls_tr("Move later"), where[0] ? where : ls_tr("one place right")); ls_picker_as(LS_PICK_DO);
    s_act[s_nact++] = ACT_LATER;
    if (x->kind == E_GROUP || x->kind == E_FOLDER || x->kind == E_LINK) {
        ls_picker_add(ls_tr("Rename"), s_hl.node[x->node].name); ls_picker_as(LS_PICK_DO);
        s_act[s_nact++] = ACT_RENAME;
    }
    if (x->kind == E_FOLDER) {
        ls_picker_add(ls_tr("Remove folder"), ls_tr("its apps move up here")); ls_picker_as(LS_PICK_ERASE);
        s_act[s_nact++] = ACT_REMOVE;
    } else if (x->kind == E_GROUP && !s_count[x->node]) {
        ls_picker_add(ls_tr("Remove group"), ls_tr("it is empty")); ls_picker_as(LS_PICK_ERASE);
        s_act[s_nact++] = ACT_REMOVE;
    }
}

static void act_done(int idx)
{
    if (idx < 0 || idx >= s_nact || s_act_ent < 0) { ls_picker_close(); return; }
    switch (s_act[idx]) {
    case ACT_MOVE:
        open_dest();
        return;
    case ACT_EARLIER:
    case ACT_LATER: {
        const int node = node_for(s_act_ent);
        if (node < 0) return;
        s_act_node = node;
        if (ls_hl_shift(&s_hl, node, s_act[idx] == ACT_EARLIER ? -1 : 1)) changed();
        char where[24];
        position_detail(node, where, sizeof(where));
        for (int i = 0; i < s_nact; i++)
            if (s_act[i] == ACT_EARLIER || s_act[i] == ACT_LATER) ls_picker_set_detail(i, where);
        /* The cursor follows it, and the entry index with it. */
        const int n = build();
        for (int i = 0; i < n; i++) if (s_ent[i].node == node) { s_sel = s_act_ent = i; }
        s_tile_page = PAGE_TILES ? s_sel / PAGE_TILES : 0;
        return;
    }
    case ACT_RENAME:
        ls_picker_close();
        if (s_act_node >= 0) ls_keyboard_open(ls_tr("RENAME"), s_hl.node[s_act_node].name, LS_HL_NAME - 1, rename_done);
        return;
    case ACT_REMOVE:
        ls_picker_close();
        if (s_act_node >= 0 && ls_hl_remove(&s_hl, s_act_node)) { changed(); s_sel = 0; }
        return;
    }
}

/* EDIT's MORE: what is not about one tile. */
enum { MORE_NEW, MORE_RESET, MORE_EXPORT, MORE_IMPORT, MORE_DONE };
static int s_more[6], s_nmore;

static void new_done(const char *text)
{
    char name[LS_HL_NAME];
    snprintf(name, sizeof(name), "%s", text ? text : "");
    const int k = s_at < 0 ? ls_hl_add_group(&s_hl, "NEW") : ls_hl_add_folder(&s_hl, s_at, "NEW");
    if (k < 0) { snprintf(s_note, sizeof(s_note), "%s", ls_tr(s_at < 0 ? "Nine groups at most" : "Too deep for a folder")); return; }
    if (!ls_hl_rename(&s_hl, k, name)) ls_hl_rename(&s_hl, k, s_at < 0 ? "GROUP" : "FOLDER");
    changed();
    const int n = build();
    for (int i = 0; i < n; i++) if (s_ent[i].node == k) s_sel = i;
    s_tile_page = PAGE_TILES ? s_sel / PAGE_TILES : 0;
}

static void reset_done(int idx)
{
    if (idx != 0) return;
    ls_hl_default(&s_hl);
    s_at = -1;
    s_sel = s_tile_page = 0;
    changed();
    snprintf(s_note, sizeof(s_note), "%s", ls_tr("HOME is back to the shipped layout"));
}

static void export_layout(void)
{
    const size_t n = ls_hl_write(&s_hl, s_text, sizeof(s_text));
    FILE *f = n ? fopen(SD_LAYOUT, "w") : NULL;
    const bool ok = f && fwrite(s_text, 1, n, f) == n;
    if (f) fclose(f);
    snprintf(s_note, sizeof(s_note), "%s", ls_tr(ok ? "Saved to home_layout.txt" : "Could not write the card"));
}

static void import_layout(void)
{
    FILE *f = fopen(SD_LAYOUT, "r");
    if (!f) { snprintf(s_note, sizeof(s_note), "%s", ls_tr("No home_layout.txt on the card")); return; }
    const size_t n = fread(s_text, 1, sizeof(s_text) - 1, f);
    const bool more = n == sizeof(s_text) - 1 && fgetc(f) != EOF;
    fclose(f);
    s_text[n] = 0;
    /* Cut short, it could still read, and load without its tail. */
    if (more) { snprintf(s_note, sizeof(s_note), "%s", ls_tr("home_layout.txt is too large")); return; }
    char err[40];
    if (!ls_hl_parse(&s_hl, s_text, err, sizeof(err))) { snprintf(s_note, sizeof(s_note), "%.40s", err); return; }
    s_at = -1;
    s_sel = s_tile_page = 0;
    changed();
    snprintf(s_note, sizeof(s_note), "%s", ls_tr("Loaded home_layout.txt"));
}

static void edit_end(void)
{
    s_edit = false;
    save_now();
    s_place_ok = false;
}

static void more_do(int what)
{
    switch (what) {
    case MORE_NEW:
        ls_keyboard_open(ls_tr(s_at < 0 ? "NEW GROUP" : "NEW FOLDER"), "", LS_HL_NAME - 1, new_done);
        return;
    case MORE_RESET:
        ls_picker_open(ls_tr("RESET HOME?"), reset_done);
        ls_picker_add(ls_tr("Reset"), ls_tr("the shipped eight groups")); ls_picker_as(LS_PICK_ERASE);
        ls_picker_add(ls_tr("Keep mine"), ls_tr("change nothing")); ls_picker_as(LS_PICK_DO);
        return;
    case MORE_EXPORT: export_layout(); return;
    case MORE_IMPORT: import_layout(); return;
    case MORE_DONE: edit_end(); return;
    }
}

static void more_done(int idx)
{
    if (idx >= 0 && idx < s_nmore) more_do(s_more[idx]);
}

static void more_open(void)
{
    ls_picker_open(ls_tr("HOME LAYOUT"), more_done);
    s_nmore = 0;
    const bool card = ls_sdcard_mounted && ls_sdcard_mounted();
    ls_picker_add(ls_tr(s_at < 0 ? "New group" : "New folder here"), ls_tr(s_at < 0 ? "a tile beside the eight" : "then move apps into it")); ls_picker_as(LS_PICK_DO);
    s_more[s_nmore++] = MORE_NEW;
    ls_picker_add(ls_tr("Reset to the shipped layout"), ls_tr("undo every change")); ls_picker_as(LS_PICK_ERASE);
    s_more[s_nmore++] = MORE_RESET;
    if (card) {
        ls_picker_add(ls_tr("Save to the card"), "home_layout.txt"); ls_picker_as(LS_PICK_DO);
        s_more[s_nmore++] = MORE_EXPORT;
        ls_picker_add(ls_tr("Load from the card"), "home_layout.txt"); ls_picker_as(LS_PICK_DO);
        s_more[s_nmore++] = MORE_IMPORT;
    }
    ls_picker_add(ls_tr("Done"), ls_tr("keep this layout")); ls_picker_as(LS_PICK_DO);
    s_more[s_nmore++] = MORE_DONE;
}

/* --------------------------------------------------------------- find -- */

/* Every app A-Z, wherever it sits: the way to an app without knowing its
   folder. A list carries forty-eight rows and there are more apps than
   that, so past it the first list is of letter ranges, each opening its
   own apps with BACK to the ranges. A caller can put rows of its own
   first: QUICK's "Recent app" and "MUTE". */
typedef void (*app_pick_t)(const ls_app_t *a, int extra);
static app_pick_t s_pick_cb;
static void (*s_pick_back)(void);
static char s_pick_title[24];
static const char *const *s_xlabel, *const *s_xdetail;
static int s_nx;
static int16_t s_blo[LS_PICKER_MAX], s_bhi[LS_PICKER_MAX];
static int s_nb, s_bat;                 /* the ranges, and the one open */

static char lead_of(const ls_app_t *a)
{
    const char c = a->name[0];
    return c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}

static void all_sorted(void)
{
    place_refresh();
    s_nall = 0;
    const int na = ls_app_count() < LS_APP_MAX ? ls_app_count() : LS_APP_MAX;
    for (int i = 0; i < na; i++) {
        const ls_app_t *a = ls_app_at(i);
        if (!a || !a->name || !a->name[0] || a->screen == &ls_scr_home || s_place[i] < 0) continue;
        int at = s_nall++;
        while (at > 0 && strcmp(s_all[at - 1]->name, a->name) > 0) {
            s_all[at] = s_all[at - 1];
            s_all_where[at] = s_all_where[at - 1];
            at--;
        }
        s_all[at] = a;
        s_all_where[at] = s_place[i];
    }
}

static void pick_apps(int lo, int hi)
{
    for (int i = lo; i < hi; i++) {
        char p[LS_PICKER_DETAIL];
        path_of(s_all_where[i], p, sizeof(p));
        ls_picker_add(s_all[i]->name, p);
    }
}

static void range_name(int b, char *out, size_t n)
{
    const char a = lead_of(s_all[s_blo[b]]), z = lead_of(s_all[s_bhi[b] - 1]);
    if (a == z) snprintf(out, n, "%c", a);
    else snprintf(out, n, "%c - %c", a, z);
}

static void pick_top(void);

static void pick_range_done(int idx)
{
    if (s_bat < 0 || s_bat >= s_nb || idx < 0) return;
    const int i = s_blo[s_bat] + idx;
    if (i < s_bhi[s_bat] && s_pick_cb) s_pick_cb(s_all[i], -1);
}

static void pick_top_done(int idx)
{
    if (idx < 0) return;
    if (idx < s_nx) { if (s_pick_cb) s_pick_cb(NULL, idx); return; }
    idx -= s_nx;
    if (!s_nb) { if (idx < s_nall && s_pick_cb) s_pick_cb(s_all[idx], -1); return; }
    if (idx >= s_nb) return;
    s_bat = idx;
    char r[12], t[40];
    range_name(idx, r, sizeof(r));
    snprintf(t, sizeof(t), "%s  %s", s_pick_title, r);
    ls_picker_open(t, pick_range_done);
    ls_picker_back(pick_top);
    pick_apps(s_blo[idx], s_bhi[idx]);
}

static void pick_top(void)
{
    ls_picker_open(s_pick_title, pick_top_done);
    if (s_pick_back) ls_picker_back(s_pick_back);
    for (int i = 0; i < s_nx; i++) ls_picker_add(ls_tr(s_xlabel[i]), ls_tr(s_xdetail[i]));
    if (!s_nb) { pick_apps(0, s_nall); return; }
    for (int b = 0; b < s_nb; b++) {
        char l[LS_PICKER_TEXT], d[LS_PICKER_DETAIL];
        range_name(b, l, sizeof(l));
        snprintf(d, sizeof(d), "%.15s .. %.15s", s_all[s_blo[b]]->name, s_all[s_bhi[b] - 1]->name);
        ls_picker_add(l, d);
    }
    if (s_bat >= 0) ls_picker_select(s_nx + s_bat);
}

static void pick_open(const char *title, app_pick_t cb, void (*back)(void),
                      int nx, const char *const *xl, const char *const *xd)
{
    s_pick_cb = cb;
    s_pick_back = back;
    snprintf(s_pick_title, sizeof(s_pick_title), "%s", title);
    s_nx = nx;
    s_xlabel = xl;
    s_xdetail = xd;
    s_bat = -1;
    all_sorted();
    s_nb = 0;
    if (s_nx + s_nall > LS_PICKER_MAX) {
        /* Ranges of fourteen or more, cut where the first letter changes. */
        for (int lo = 0; lo < s_nall && s_nb < LS_PICKER_MAX - s_nx;) {
            int hi = lo + 1;
            while (hi < s_nall && hi - lo < 40 &&
                   (hi - lo < 14 || lead_of(s_all[hi]) == lead_of(s_all[hi - 1]))) hi++;
            s_blo[s_nb] = (int16_t)lo;
            s_bhi[s_nb++] = (int16_t)hi;
            lo = hi;
        }
    }
    pick_top();
}

/* FIND / ALL APPS: the tiles become every app A-Z; again, or BACK, returns. */
static void find_open(void)
{
    if (s_all_on) { go_up(); return; }
    if (s_edit) return;
    s_all_back_sel = s_sel;
    s_all_back_page = s_tile_page;
    s_all_on = true;
    s_sel = s_tile_page = 0;
    s_rfocus = -1;
}

/* ---------------------------------------------------- quick, choosing -- */

/* OPTIONS > Quick strip: the six slots, what each holds, and whether the
   apps last opened fill the ones left free. A slot opens the app list
   with "Recent app" and "MUTE" over it. So does a tap on QUICK while
   rearranging HOME. */
static int s_qedit = -1;
static bool s_q_from_list;
static void quick_list_open(void);

static void quick_pick(const ls_app_t *a, int extra)
{
    if (s_qedit < 0 || s_qedit >= QUICK_SLOTS) return;
    char *q = s_quick[s_qedit];
    if (extra == 0) q[0] = 0;
    else if (extra == 1) snprintf(q, RECENT_ID, "%s", Q_MUTE_ID);
    else if (a && a->id && strlen(a->id) < RECENT_ID) snprintf(q, RECENT_ID, "%s", a->id);
    s_quick_dirty = true;
    recent_save();
    if (s_q_from_list) { quick_list_open(); ls_picker_select(s_qedit); }
}

static void quick_slot_open(int slot, bool from_list)
{
    static const char *const XL[] = { "Recent app", "MUTE" };
    static const char *const XD[] = { "the next one you opened", "sound off and on" };
    char t[24];
    snprintf(t, sizeof(t), ls_tr("QUICK %d"), slot + 1);
    recent_ready();
    s_qedit = slot;
    s_q_from_list = from_list;
    pick_open(t, quick_pick, from_list ? quick_list_open : NULL, mute_here() ? 2 : 1, XL, XD);
}

static void quick_list_done(int idx)
{
    if (idx >= 0 && idx < QUICK_SLOTS) { quick_slot_open(idx, true); return; }
    recent_ready();
    if (idx == QUICK_SLOTS) {
        s_recent_off = !s_recent_off;
        s_recent_dirty = true;
    } else if (idx == QUICK_SLOTS + 1) {
        recent_seed();
        s_recent_dirty = true;
    } else return;
    quick_list_open();
    ls_picker_select(idx);
    if (idx == QUICK_SLOTS + 1) ls_picker_note(ls_tr("Recent apps forgotten"));
}

static void quick_list_open(void)
{
    recent_ready();
    ls_picker_open(ls_tr("QUICK STRIP"), quick_list_done);
    for (int s = 0; s < QUICK_SLOTS; s++) {
        char l[LS_PICKER_TEXT], d[LS_PICKER_DETAIL];
        const char *q = s_quick[s];
        if (!q[0]) {
            snprintf(l, sizeof(l), ls_tr("%d  Recent app"), s + 1);
            snprintf(d, sizeof(d), "%s", ls_tr(s_recent_off ? "empty: recent is off" : "fills itself"));
        } else if (!strcmp(q, Q_MUTE_ID)) {
            snprintf(l, sizeof(l), ls_tr("%d  MUTE"), s + 1);
            snprintf(d, sizeof(d), "%s", ls_tr(mute_here() ? "sound off and on" : "no audio on this build"));
        } else {
            const ls_app_t *a = ls_app_by_id(q);
            snprintf(l, sizeof(l), "%d  %.24s", s + 1, a && a->name ? a->name : q);
            snprintf(d, sizeof(d), "%s", ls_tr(a ? "pinned" : "not installed"));
        }
        ls_picker_add(l, d);
    }
    ls_picker_add(ls_tr("Recent apps fill the rest"), ls_tr(s_recent_off ? "OFF" : "ON"));
    ls_picker_kind(QUICK_SLOTS, LS_PICK_SWITCH, !s_recent_off);
    ls_picker_add(ls_tr("Forget recent apps"), ls_tr("back to P25 FM ADS-B MAP")); ls_picker_as(LS_PICK_ERASE);
}

/* ------------------------------------------------- the right edge -- */

#if LS_HAS_SLIDES
static char s_side[RECENT_ID];
static bool s_side_ready;
static const char *const SIDE_ID[] = { LS_SIDE_LAST, LS_SIDE_HOME, LS_SIDE_PAGE, LS_SIDE_OPTIONS, LS_SIDE_MUTE, LS_SIDE_DARK, LS_SIDE_LOCK };

const char *ls_home_side(void)
{
    if (!s_side_ready) {
        s_side_ready = true;
        if (!store_load(K_SIDE, s_side, sizeof(s_side))) s_side[0] = 0;
    }
    if (s_side[0] && s_side[0] != '@' && !ls_app_by_id(s_side)) return LS_SIDE_LAST;   /* its app is gone */
    return s_side[0] ? s_side : LS_SIDE_LAST;
}

static void side_pick(const ls_app_t *a, int extra)
{
    const char *id = extra >= 0 && extra < (int)(sizeof(SIDE_ID) / sizeof(SIDE_ID[0])) ? SIDE_ID[extra] : a ? a->id : NULL;
    if (!id || strlen(id) >= sizeof(s_side)) return;
    snprintf(s_side, sizeof(s_side), "%s", id);
    s_side_ready = true;
    (void)store_save(K_SIDE, s_side, strlen(s_side));
}

void ls_home_side_choose(void)
{
    static const char *const XL[] = { "Last app", "HOME", "Next page", "Options", "Mute", "Screen off", "Touch lock" };
    static const char *const XD[] = { "the one you were in before", "from anywhere", "the next main screen", "of the open app",
                                      "sound off and on", "a touch wakes it", "for a pocket" };
    pick_open(ls_tr("RIGHT EDGE"), side_pick, NULL, (int)(sizeof(XL) / sizeof(XL[0])), XL, XD);
}

const ls_app_t *ls_home_recent(const ls_app_t *but)
{
    const ls_app_t *r[RECENT_MAX];
    const int n = recent_list(r, RECENT_MAX);
    for (int i = 0; i < n; i++) if (r[i] != but) return r[i];
    return NULL;
}
#endif

/* ------------------------------------------------------------ options -- */

/* Rearranging is something done once in a while, so it sits in OPTIONS on
   'o' like every other app's settings, not on a key of its own over the
   groups. */
static void edit_toggle(void);
enum { OA_FIND = 100, OA_EDIT, OA_QUICK, OA_SIDE };

static void o_act(const ls_opt_t *o)
{
    if (o->arg == OA_FIND) find_open();
    else if (o->arg == OA_EDIT) { if (!s_edit) edit_toggle(); }
    else if (o->arg == OA_QUICK) quick_list_open();
#if LS_HAS_SLIDES
    else if (o->arg == OA_SIDE) ls_home_side_choose();
#endif
    else more_do(o->arg);
}

static void o_show(const ls_opt_t *o, char *out, size_t n)
{
    switch (o->arg) {
    case OA_FIND: snprintf(out, n, "%s", ls_tr(LS_KEYS("A-Z  /", "A-Z"))); return;
    case OA_EDIT: snprintf(out, n, "%s", ls_tr(s_edit ? "on now" : "move, rename")); return;
    case OA_QUICK: {
        recent_ready();
        int pins = 0;
        for (int i = 0; i < QUICK_SLOTS; i++) pins += s_quick[i][0] != 0;
        snprintf(out, n, ls_tr("%d pinned"), pins);
        return;
    }
#if LS_HAS_SLIDES
    case OA_SIDE: {
        const char *id = ls_home_side();
        const ls_app_t *a = id[0] == '@' ? NULL : ls_app_by_id(id);
        snprintf(out, n, "%s", a ? a->name : ls_tr(!strcmp(id, LS_SIDE_LAST) ? "last app" : id + 1));
        return;
    }
#endif
    case MORE_NEW: snprintf(out, n, "%s", ls_tr(s_at < 0 ? "a group" : "a folder here")); return;
    case MORE_EXPORT: case MORE_IMPORT: snprintf(out, n, "home_layout.txt"); return;
    case MORE_RESET: snprintf(out, n, "%s", ls_tr("the shipped eight")); return;
    default: out[0] = 0; return;
    }
}

static const char *o_card(const ls_opt_t *o)
{
    (void)o;
    return ls_sdcard_mounted && ls_sdcard_mounted() ? NULL : "No card in";
}

/* Saved at once: a panel switched off stays off through a power cut. */
static int o_panel_get(const ls_opt_t *o) { recent_ready(); return (s_show & o->arg) != 0; }
static void o_panel_set(const ls_opt_t *o, int v)
{
    recent_ready();
    if (v) s_show |= (uint8_t)o->arg;
    else s_show &= (uint8_t)~o->arg;
    s_show_dirty = true;
    recent_save();
}

static const ls_opt_t OPT_HOME[] = {
    {.label = "Find an app", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .arg = OA_FIND, .act = o_act, .show = o_show, .leaves = true},
    {.label = "Receiver panel", .kind = LS_OPT_TOGGLE, .arg = SHOW_RX, .get = o_panel_get, .set = o_panel_set},
    {.label = "Quick strip", .kind = LS_OPT_TOGGLE, .arg = SHOW_QUICK, .get = o_panel_get, .set = o_panel_set},
    {.label = "Quick strip slots", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .arg = OA_QUICK, .act = o_act, .show = o_show},
#if LS_HAS_SLIDES
    {.label = "Right edge swipe", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .arg = OA_SIDE, .act = o_act, .show = o_show},
#endif
    {.label = "Edit layout", .kind = LS_OPT_ACTION, .arg = OA_EDIT, .act = o_act, .show = o_show, .leaves = true},
    {.label = "New group or folder", .kind = LS_OPT_ACTION, .arg = MORE_NEW, .act = o_act, .show = o_show, .leaves = true},
    {.label = "Save layout to card", .kind = LS_OPT_ACTION, .arg = MORE_EXPORT, .act = o_act, .show = o_show, .why_not = o_card, .leaves = true},
    {.label = "Load layout from card", .kind = LS_OPT_ACTION, .arg = MORE_IMPORT, .act = o_act, .show = o_show, .why_not = o_card, .leaves = true},
    {.label = "Reset layout", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .arg = MORE_RESET, .act = o_act, .show = o_show, .leaves = true},
};
static const ls_opt_ctx_t HOME_OPT = {
    .name = "HOME", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_HOME), .tag = "LAYOUT",
};

/* ------------------------------------------------------------ drawing -- */

/* The pack: how full, what it is doing, and how long that lasts at the
   current it is drawing now. Returns the row after it. */
static int draw_battery(tui_surface *sf, tui_rect a, int row, uint8_t good, uint8_t val, uint8_t bad, uint8_t dim)
{
    ls_gauge_t g;
    if (!ls_gauge_get(&g) || !g.present || !g.millivolts || a.h - 1 - row < 3) return row;
    char buf[32];
    const uint8_t ink = g.percent <= 15 ? bad : g.percent <= 35 ? val : good;
    row++;
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)g.percent);
    ls_kv(sf, a, row, "BATTERY", buf, ink);
    const int mx = a.x + 11, mw = a.x + a.w - 2 - (int)strlen(buf) - 2 - mx;
    if (mw >= 8) ls_meter_ascii(sf, a, mx, a.y + row, mw, g.percent / 100.0f,
                                (g.percent <= 15 ? TUI_RED : g.percent <= 35 ? TUI_YELLOW : TUI_GREEN) | TUI_BRIGHT);
    row++;
    /* Quarter hours: the current moves with every screen, the plan does not. */
    const int ma = g.milliamps < 0 ? -g.milliamps : g.milliamps;
    const int left = g.milliamps < 0 ? g.remaining_mah : g.full_mah > g.remaining_mah ? g.full_mah - g.remaining_mah : 0;
    if (g.full) ls_kv(sf, a, row++, "POWER", "plugged in, full", good);
    else if (ma >= 20 && left > 0) {
        const int q = (left * 4 + ma / 2) / ma;
        if (q < 400) {
            if (q < 4) snprintf(buf, sizeof(buf), ls_tr("about %d min"), q ? q * 15 : 10);
            else snprintf(buf, sizeof(buf), ls_tr("about %d h %02d min"), q / 4, q % 4 * 15);
            ls_kv(sf, a, row++, g.milliamps < 0 ? "LASTS" : "FULL IN", buf, g.milliamps < 0 && q < 4 ? bad : val);
        }
    } else if (g.plugged) ls_kv(sf, a, row++, "POWER", "plugged in", dim);
    return row;
}

/* Free fast memory over the last minutes, where the box has room for it. */
static void draw_memory(tui_surface *sf, tui_rect a, int row, bool low)
{
    EXT_RAM_BSS_ATTR static float v[LS_TREND_MAX];
    const ls_trend_t *t = ls_vitals_internal();
    const int n = ls_trend_len(t);
    row++;
    tui_rect g = tui_rect_make(a.x + 2, a.y + row + 1, a.w - 4, a.h - row - 2);
    if (n < 8 || g.h < 2) return;
    if (g.h > 8) g.h = 8;
    float lo = ls_trend_min(t, 0) / 16.0f, hi = ls_trend_max(t, 0) / 16.0f;
    for (int i = 0; i < n; i++) v[i] = ls_trend_at(t, n - 1 - i) / 16.0f;
    char buf[40];
    const int secs = (n - 1) * (int)(LS_VITALS_INTERVAL_US / 1000000);
    if (secs < 90) snprintf(buf, sizeof(buf), ls_tr("%d s"), secs);
    else snprintf(buf, sizeof(buf), ls_tr("%d min"), (secs + 30) / 60);
    tui_put_str(sf, a, g.x, g.y - 1, ls_tr("MEMORY"), ls_ink_hue(TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
    tui_put_str(sf, a, g.x + 8, g.y - 1, buf, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    snprintf(buf, sizeof(buf), "%d..%d KB", (int)lo, (int)hi);
    tui_put_str(sf, a, g.x + g.w - (int)strlen(buf), g.y - 1, buf, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    /* 24 KB at least from floor to top, so a flutter stays a flutter. */
    if (hi - lo < 24) lo = hi - 24;
    lo -= (hi - lo) * 0.35f;
    ls_hills(sf, g, v, NULL, n, lo < 0 ? 0 : lo, hi + 2, ls_ink_hue(TUI_ATTR((low ? TUI_RED : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK)));
}

static void draw_status(tui_surface *sf, tui_rect a)
{
    char buf[48];
    const uint8_t val  = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad  = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim  = TUI_ATTR(TUI_WHITE, TUI_BLACK);

    ls_panel_box(sf, a, "RECEIVER", TUI_CYAN);

    int row = 1;
    radio_health_snapshot_t h;
    static const char *const SDRS[] = {
        LS_RADIO_ENDPOINT_RTL_USB, LS_RADIO_ENDPOINT_HACKRF_USB
    };
    bool present = false;
    for (int i = 0; i < 2; i++) {
        if (!radio_health_get(SDRS[i], &h) || h.state == RH_ABSENT) continue;
        present = true;
        ls_kv(sf, a, row++, i ? "HACKRF" : "RTL-SDR",
              radio_health_state_name(h.state), h.state == RH_OK ? good : bad);
        snprintf(buf, sizeof(buf), ls_tr("%lu B/s"), (unsigned long)h.bytes_per_second);
        ls_kv(sf, a, row++, "STREAM", buf, h.bytes_per_second ? val : dim);
        if (h.recoveries) {
            snprintf(buf, sizeof(buf), "%u", (unsigned)h.recoveries);
            ls_kv(sf, a, row++, "RECOVER", buf, bad);
        }
        if (ls_radios_holder && a.h >= 16 && ls_radios_holder(SDRS[i], buf, sizeof(buf)))
            ls_kv(sf, a, row++, "IN USE BY", buf, val);
    }
    if (!present) ls_kv(sf, a, row++, "SDR", "absent", bad);

    snprintf(buf, sizeof(buf), ls_tr("%d/s"), perf_get_msgs_per_sec());
    ls_kv(sf, a, row++, "ADS-B RATE", buf, val);
    snprintf(buf, sizeof(buf), ls_tr("%d err"), perf_get_crc_err());
    ls_kv(sf, a, row++, "ADS-B CRC TOTAL", buf, perf_get_crc_err() ? dim : good);

    if (row < a.h - 3) row++;
    /* Heap figures move with every allocation; shown in 4 KB steps with a
       dead band so an idle HOME does not redraw for a few bytes. */
    static size_t inter_shown, psram_shown;
    size_t inter = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (inter + 4096 <= inter_shown || inter >= inter_shown + 4096 || !inter_shown) inter_shown = inter;
    const bool inter_low = inter < 40000;
    inter = inter_shown;
    snprintf(buf, sizeof(buf), ls_tr("%u KB"), (unsigned)(inter / 1024));
    ls_kv(sf, a, row++, "INTERNAL", buf, inter_low ? bad : val);
    {
        const size_t ps = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (ps + 16384 <= psram_shown || ps >= psram_shown + 16384 || !psram_shown) psram_shown = ps;
    }
    snprintf(buf, sizeof(buf), ls_tr("%u KB"), (unsigned)(psram_shown / 1024));
    ls_kv(sf, a, row++, "PSRAM", buf, val);

    /* Seconds in steps of ten: an idle HOME is not redrawn every second. */
    int64_t up = esp_timer_get_time() / 1000000;
    up -= up % 10;
    snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", (long long)(up / 3600),
             (long long)((up / 60) % 60), (long long)(up % 60));
    ls_kv(sf, a, row++, "UPTIME", buf, dim);

    const char *e = ls_userapp_last_error();
    row = draw_battery(sf, a, row, good, val, bad, dim);
    if (!e) draw_memory(sf, a, row, inter_low);
    if (e && row < a.h - 1)
        tui_put_str(sf, a, a.x + 2, a.y + a.h - 2, e,
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
}

static void draw_error(tui_surface *sf, tui_rect area, const char *error)
{
    ls_panel_box(sf, area, "USER APP ERROR", TUI_RED);
    int width = area.w - 4;
    if (width > 63) width = 63;
    const int rows = area.h - 4;
    const int len = (int)strlen(error), page_chars = width * rows;
    s_error_pages = (len + page_chars - 1) / page_chars;
    if (s_error_page >= s_error_pages) s_error_page = 0;
    int at = s_error_page * page_chars;
    char line[64];
    for (int row = 0; row < rows && at < len; row++) {
        int n = len - at;
        if (n > width) n = width;
        if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, error + at, n); line[n] = 0; at += n;
        tui_put_str(sf, area, area.x + 2, area.y + 2 + row, line, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
    tui_put_str(sf, area, area.x + 2, area.y + area.h - 2,
                ls_tr(s_error_pages > 1 ? LS_KEYS("Tap next / ESC back", "Tap for the next page") : LS_KEYS("Tap or ESC to return", "Tap to return")), LS_ATTR_DIM);
}

/* The SD-app error shows at the top and in the group holding the !user folder,
   where the app that failed would have been. */
static const char *error_here(void)
{
    const char *e = ls_userapp_last_error();
    if (!e) return NULL;
    if (s_at < 0) return e;
    const int drop = ls_hl_drop(&s_hl, LS_HL_DROP_USER);
    return drop >= 0 && group_of(drop) == group_of(s_at) ? e : NULL;
}

static int count_apps(int n)
{
    int a = 0;
    for (int i = 0; i < n; i++) a += s_ent[i].kind == E_APP || s_ent[i].kind == E_LINK;
    return a;
}

/* ------------------------------------------------------------ the desk -- */

/* In a desk window HOME is a program group the way Program Manager showed
   one: the groups as icons, the apps as icons with their names under them
   (no frame round each one), the chosen one's name on the selection band,
   the receiver's figures in a group box at the right, and the page keys in
   the page's bottom corner only when there is more than one page. A
   toolbar carries Back, where you are, Find and Options. */
#if LS_TUI_HAS_COMPACT
#include "../../ls_deskui.h"
enum { HC_PREV = 100, HC_NEXT, HC_BACK, HC_FIND, HC_EDIT, HC_MORE, HC_OPT };
static EXT_RAM_BSS_ATTR ls_dui_hits_t s_dhits;
static EXT_RAM_BSS_ATTR tui_rect s_dtile[24];
static int s_dtile_n, s_dcols = 1;
static bool s_desk;

static void desk_home(tui_surface *sf, tui_rect area, const ls_tile_t *tiles, int n, const char *error)
{
    s_desk = true;
    s_dhits.n = 0;
    s_dtile_n = 0;
    s_error_banner = tui_rect_make(0, 0, 0, 0);
    tui_fill(sf, area, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    tui_rect body = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 2);
    recent_ready();
    const int status_w = body.w >= 90 && (s_show & SHOW_RX) ? 32 : 0;
    if (status_w) {
        draw_status(sf, tui_rect_make(body.x + body.w - status_w, body.y + 2, status_w, body.h - 2));
        body.w -= status_w + 1;
    }
    {
        const tui_rect tb = tui_rect_make(body.x, body.y, body.w, 1);
        int x = tb.x;
        if (s_edit) x += ls_dui_tbtn(sf, tb, x, "&Done", HC_EDIT, LS_DUI_B_BASE, &s_dhits) + 1;
        else if (s_at >= 0) x += ls_dui_tbtn(sf, tb, x, "< &Back", HC_BACK, LS_DUI_B_BASE, &s_dhits) + 1;
        char t[64], p[48];
        path_of(s_at, p, sizeof(p));
        snprintf(t, sizeof(t), s_edit ? "%s: editing" : "%s", p);
        tui_put_str(sf, tb, x + 1, tb.y, t, ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)));
        const int wf = ls_dui_button_width("&Find"), we = ls_dui_button_width(s_edit ? "&More" : "&Options");
        int rx = tb.x + tb.w - we;
        ls_dui_tbtn(sf, tb, rx, s_edit ? "&More" : "&Options", s_edit ? HC_MORE : HC_OPT, 0, &s_dhits);
        if (!s_edit) ls_dui_tbtn(sf, tb, rx - wf - 1, "&Find", HC_FIND, 0, &s_dhits);
    }
    tui_rect page = ls_dui_group(sf, tui_rect_make(body.x, body.y + 2, body.w, body.h - 2), NULL);
    page = tui_rect_make(page.x + 1, page.y + 1, page.w - 2, page.h - 2);
    if (error) {
        s_error_banner = tui_rect_make(page.x, page.y, page.w, 2);
        tui_put_str(sf, page, page.x, page.y, "An SD app was rejected: click here, or E, for why.",
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
        page.y += 2;
        page.h -= 2;
    }
    if (s_note[0] || s_edit) {
        tui_put_str(sf, page, page.x, page.y, s_note[0] ? s_note : "Click an item to move, rename or remove it.",
                    ls_ink(LS_INK_DIM, LS_ATTR_DIM));
        page.y += 2;
        page.h -= 2;
    }
    /* The icons: a cell wider than the longest name, the art, the name. */
    int longest = 0;
    for (int i = 0; i < n; i++) {
        const int len = tiles[i].name ? (int)strlen(ls_tr(tiles[i].name)) : 0;
        if (len > longest) longest = len;
    }
    const int pw = longest + 3 > LS_ICON_COLS + 4 ? longest + 3 : LS_ICON_COLS + 4, ph = LS_ICON_ROWS + 4;   /* the glass round the art, the name, a row of air */
    int cols = page.w / pw, rows = (page.h - 1) / ph;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    s_dcols = cols;
    int per = cols * rows;
    if (per > 24) per = 24;
    s_page_tiles = per;
    const int pages = (n + per - 1) / per;
    if (s_tile_page >= pages) s_tile_page = 0;
    const int first = s_tile_page * per;
    int shown = n - first;
    if (shown > per) shown = per;
    if (s_sel < first || s_sel >= first + shown) s_sel = first;
    if (!shown) {
        ls_dui_empty(sf, page, "Nothing in here yet.", "Edit moves apps in; store apps land in USER.");
        return;
    }
    const int gx = page.x + (page.w - cols * pw) / 2;
    for (int k = 0; k < shown; k++) {
        const ls_tile_t *t = &tiles[first + k];
        const int x = gx + (k % cols) * pw, y = page.y + (k / cols) * ph;
        const bool sel = first + k == s_sel;
        const uint8_t hue = t->hue ? t->hue : TUI_CYAN;
        const tui_rect cell = tui_rect_make(x, y, pw, ph - 1);
        s_dtile[s_dtile_n++] = cell;
        /* The art on its own black glass: its inks are its own in every scheme. */
        const tui_rect art = ls_dui_art(sf, tui_rect_make(x + (pw - LS_ICON_COLS) / 2, y + 1, LS_ICON_COLS, LS_ICON_ROWS));
        ls_icon_draw(sf, art, art.x, art.y, t->icon, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        char name[40];
        snprintf(name, sizeof(name), "%s%s%s", t->badge ? "* " : "", ls_tr(t->name ? t->name : ""), t->more ? " >" : "");
        int nw = (int)strlen(name);
        if (nw > pw - 1) nw = pw - 1;
        name[nw] = 0;
        const int nx = x + (pw - nw) / 2;
        const tui_rect nr = tui_rect_make(nx - 1, y + LS_ICON_ROWS + 2, nw + 2, 1);
        const uint8_t band = ls_dui_line(sf, nr, sel, true);
        if (sel) tui_fill(sf, nr, ' ', band);
        tui_put_str(sf, cell, nx, y + LS_ICON_ROWS + 2, name,
                    band ? band : t->live ? ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK))
                                : ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)));
    }
    if (pages > 1) {
        const tui_rect pr = tui_rect_make(page.x, page.y + page.h - 1, page.w, 1);
        char t[32];
        snprintf(t, sizeof(t), "Page %d of %d", s_tile_page + 1, pages);
        const int bw = ls_dui_button_width("<") + ls_dui_button_width(">") + 1;
        const int x = pr.x + pr.w - bw;
        tui_put_str(sf, pr, x - (int)strlen(t) - 2, pr.y, t, ls_ink(LS_INK_DIM, LS_ATTR_DIM));
        ls_dui_tbtn(sf, pr, x, "<", HC_PREV, 0, &s_dhits);
        ls_dui_tbtn(sf, pr, x + ls_dui_button_width("<") + 1, ">", HC_NEXT, 0, &s_dhits);
    }
}
#endif /* LS_TUI_HAS_COMPACT */

/* -------------------------------------------------------------- quick -- */

/* QUICK under the groups. With the rows for it: a framed strip of each
   slot's picture and name, as the groups show. Without (landscape, where
   the receiver panel has the side): a row of keys with the names. A
   running app says LIVE, and MUTE shows the speaker as it is. */
static tui_rect s_rhit[QUICK_SLOTS];
static qent_t s_rent[QUICK_SLOTS];
static int s_rn;
static bool s_rchips;

static void quick_face(const qent_t *e, const char **name, int *icon, uint8_t *hue, bool *lit)
{
    if (e->kind == Q_MUTE) {
        const bool m = mute_here() && audio_is_muted();
        *name = "SOUND";
        *icon = m ? LS_ICON_MUTED : LS_ICON_SPEAKER;
        *hue = m ? TUI_RED : TUI_GREEN;
        *lit = m;
        return;
    }
    *name = e->app->name;
    *icon = e->app->icon;
    *hue = e->app->hue ? e->app->hue : TUI_CYAN;
    *lit = e->app->live && e->app->live();
}

/* Fewer places than entries: what the owner pinned stays, recent apps go
   from the end, and the slots keep their order. */
static int quick_fit(qent_t *list, int n, int fit)
{
    if (n <= fit) return n;
    int pins = 0;
    for (int i = 0; i < n; i++) pins += list[i].pinned;
    int keep_auto = fit - pins, keep_pin = fit, k = 0;
    for (int i = 0; i < n && k < fit; i++) {
        const bool keep = list[i].pinned ? keep_pin-- > 0 : keep_auto-- > 0;
        if (keep) list[k++] = list[i];
    }
    return k;
}

/* Rows the QUICK strip takes over the bar, the same on every page of HOME so
   it stays put while the tiles turn: its pictures where they cost no row of
   tiles, else a row of keys. None when it is off, has nothing pinned, or would
   leave no room for a tile. `rows`: what the tiles and the strip share. */
static int quick_rows(int rows)
{
    if (!(s_show & SHOW_QUICK)) return 0;
    qent_t list[QUICK_SLOTS];
    if (!quick_list(list, QUICK_SLOTS)) return 0;
    const int tile = LS_ICON_ROWS + 4, tall = LS_ICON_ROWS + 4, fit = (rows + 1) / tile;
    if ((rows - tall + 1) / tile >= (fit > 1 ? fit : 1)) return tall;
    if (rows - tall >= tile && fit > 2) return tall;
    return rows - 3 >= tile - 1 ? 4 : 0;
}

static void draw_quick(tui_surface *sf, tui_rect r)
{
    s_rn = 0;
    s_rchips = false;
    if (!(s_show & SHOW_QUICK) || r.h < 3 || r.w < 24) return;
    qent_t list[QUICK_SLOTS];
    const int n = quick_list(list, QUICK_SLOTS);
    if (!n) return;
    if (s_rfocus >= n) s_rfocus = n - 1;
    const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t text = ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (r.h >= LS_ICON_ROWS + 3) {
        if (r.h > LS_ICON_ROWS + 4) r.h = LS_ICON_ROWS + 4;
        ls_panel_box(sf, r, ls_tr("QUICK"), TUI_MAGENTA);
        int longest = 0;
        for (int i = 0; i < n; i++) {
            const char *name; int icon; uint8_t hue; bool lit;
            quick_face(&list[i], &name, &icon, &hue, &lit);
            const int len = (int)strlen(ls_tr(name));
            if (len > longest) longest = len;
        }
        const int cw = longest + 2 > LS_ICON_COLS + 2 ? longest + 2 : LS_ICON_COLS + 2;
        const int inner = r.w - 2;
        int fit = inner / cw;
        fit = quick_fit(list, n, fit);
        if (fit < 1) return;
        const int gap = (inner - fit * cw) / (fit + 1);
        for (int i = 0; i < fit; i++) {
            const char *nm; int icon; uint8_t hue; bool lit;
            quick_face(&list[i], &nm, &icon, &hue, &lit);
            const bool mute = list[i].kind == Q_MUTE;
            const int x = r.x + 1 + gap + i * (cw + gap);
            const bool foc = s_rfocus == i;
            const tui_rect cell = tui_rect_make(x, r.y + 1, cw, r.h - 2);
            const uint8_t band = TUI_ATTR(TUI_BLACK, hue);
            if (foc) tui_fill(sf, cell, ' ', band);
            ls_icon_draw(sf, cell, x + (cw - LS_ICON_COLS) / 2, r.y + 1, icon,
                         foc ? band : TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
            char name[24];
            if (mute) snprintf(name, sizeof(name), "%s %s", ls_tr(nm), ls_tr(lit ? "OFF" : "ON"));
            else snprintf(name, sizeof(name), "%s", ls_tr(nm));
            int nw = (int)strlen(name);
            if (nw > cw) { nw = cw; name[nw] = 0; }
            tui_put_str(sf, cell, x + (cw - nw) / 2, r.y + r.h - 2, name,
                        foc ? band : lit ? (mute ? bad : good) : text);
            if (lit && !mute && cw >= 6) tui_put_str(sf, r, x + cw - 5, r.y, " LIVE", good);
            s_rhit[s_rn] = cell;
            s_rent[s_rn++] = list[i];
        }
        return;
    }
    s_rchips = true;
    ls_btn_t b[QUICK_SLOTS];
    uint8_t hues[QUICK_SLOTS];
    int fit = r.w / 12;
    fit = quick_fit(list, n, fit);
    for (int i = 0; i < fit; i++) {
        const char *nm; int icon; uint8_t hue; bool lit;
        quick_face(&list[i], &nm, &icon, &hue, &lit);
        const char *v = list[i].kind == Q_MUTE ? (lit ? "OFF" : "ON")
                      : lit ? "LIVE" : list[i].pinned ? "PINNED" : "RECENT";
        b[i] = (ls_btn_t){nm, ls_tr(v), 0, lit, false, false};
        hues[i] = hue;
        s_rent[s_rn++] = list[i];
    }
    ls_btn_bar_grid_slot(sf, r, b, fit, s_rfocus, LS_BTN_SLOT_QUICK, 1, hues);
}

/* A tap or ENTER on one: open it, or flip MUTE. While rearranging HOME,
   choose what its slot holds instead. */
static void quick_use(int i)
{
    if (i < 0 || i >= s_rn) return;
    const qent_t e = s_rent[i];
    if (s_edit) { s_rfocus = -1; quick_slot_open(e.slot, false); return; }
    if (e.kind == Q_MUTE) { if (mute_here()) audio_mute_set(!audio_is_muted()); return; }
    s_rfocus = -1;
    if (e.pinned) ls_app_request_alias(s_quick[e.slot]);
    open_app(e.app);
}

static bool quick_tap(int col, int row)
{
    int i = -1;
    if (s_rchips) i = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
    else for (int k = 0; k < s_rn; k++) if (tui_rect_contains(s_rhit[k], col, row)) i = k;
    if (i < 0 || i >= s_rn) return false;
    quick_use(i);
    return true;
}

/* ---------------------------------------------------------------- bar -- */

/* The bar under the tiles: the way back and the page keys at the bottom,
   where a thumb is, and OPTIONS. At the top FIND has BACK's place; while
   rearranging, DONE and MORE. */
enum { BA_BACK, BA_FIND, BA_OPT, BA_DONE, BA_MORE, BA_PREV, BA_NEXT };
static int s_bar_act[4];

static int bar_buttons(ls_btn_t *b, uint8_t *hues, int pages)
{
    static char pg[24];
    int nb = 0;
    if (s_edit) {
        b[nb] = (ls_btn_t){"DONE", "SAVE", 0, false, false, false};
        hues[nb] = TUI_GREEN; s_bar_act[nb++] = BA_DONE;
        b[nb] = (ls_btn_t){"MORE", s_at < 0 ? ls_tr("+ GROUP") : ls_tr("+ FOLDER"), 0, false, false, false};
        hues[nb] = TUI_BLUE; s_bar_act[nb++] = BA_MORE;
    } else {
        if (s_at >= 0 || s_all_on) {
            b[nb] = (ls_btn_t){"< BACK", "ESC", 0, false, false, false};
            hues[nb] = 0; s_bar_act[nb++] = BA_BACK;
        } else {
            b[nb] = (ls_btn_t){"FIND", ls_tui_is_wide() ? LS_KEYS("ALL APPS  /", "ALL APPS") : "ALL APPS", 0, false, false, false};
            hues[nb] = TUI_CYAN; s_bar_act[nb++] = BA_FIND;
        }
        b[nb] = ls_opt_button(&HOME_OPT);
        hues[nb] = TUI_BLUE; s_bar_act[nb++] = BA_OPT;
    }
    if (pages > 1) {
        snprintf(pg, sizeof(pg), ls_tr("%d OF %d"), s_tile_page + 1, pages);
        b[nb] = (ls_btn_t){"< PAGE", pg, 0, false, false, false};
        hues[nb] = 0; s_bar_act[nb++] = BA_PREV;
        b[nb] = (ls_btn_t){"PAGE >", ls_tui_is_wide() ? "PGDN" : NULL, 0, false, false, false};
        hues[nb] = 0; s_bar_act[nb++] = BA_NEXT;
    }
    return nb;
}

/* One line over a group's or folder's tiles: where you are, in its colour,
   and how much is in it. */
static void draw_where(tui_surface *sf, tui_rect r, int n_tiles)
{
    char p[64], c[24];
    if (s_all_on) {
        /* ALL APPS, the letters this page runs over, and the count. */
        const int first = s_tile_page * PAGE_TILES;
        int last = first + PAGE_TILES - 1;
        if (last >= n_tiles) last = n_tiles - 1;
        int x = r.x + 1;
        tui_put_str(sf, r, x, r.y, ls_tr("ALL APPS"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        x += (int)strlen(ls_tr("ALL APPS")) + 2;
        if (first <= last && s_tiles[first].name && s_tiles[last].name) {
            const char a = s_tiles[first].name[0], z = s_tiles[last].name[0];
            if (a == z) snprintf(p, sizeof(p), "%c", a);
            else snprintf(p, sizeof(p), "%c - %c", a, z);
            tui_put_str(sf, r, x, r.y, p, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        }
        snprintf(c, sizeof(c), ls_tr(n_tiles == 1 ? "%d APP" : "%d APPS"), n_tiles);
        const int cw = (int)strlen(c);
        if (x + 6 + cw + 2 < r.x + r.w) tui_put_str(sf, r, r.x + r.w - cw - 1, r.y, c, LS_ATTR_DIM);
        return;
    }
    path_of(s_at, p, sizeof(p));
    const uint8_t hue = s_at >= 0 ? hue_of(s_at) : TUI_CYAN;
    int x = r.x + 1;
    if (s_edit) {
        tui_put_str(sf, r, x, r.y, ls_tr("EDITING"), TUI_ATTR(TUI_BLACK, TUI_YELLOW));
        x += (int)strlen(ls_tr("EDITING")) + 1;
    }
    tui_put_str(sf, r, x, r.y, p, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    const int apps = count_apps(n_tiles);
    snprintf(c, sizeof(c), ls_tr(apps == n_tiles ? (n_tiles == 1 ? "%d APP" : "%d APPS") : "%d ITEMS"), n_tiles);
    const int cw = (int)strlen(c);
    if (x + (int)strlen(p) + cw + 3 < r.x + r.w)
        tui_put_str(sf, r, r.x + r.w - cw - 1, r.y, c, LS_ATTR_DIM);
}

#if LS_HAS_SLIDES
static void draw_marks(tui_surface *sf, tui_rect r, int page, int pages);
static tui_rect s_win, s_peeked;
#endif
static void draw(tui_surface *sf, tui_rect area)
{
    ls_btn_bar_raised_slot(sf, tui_rect_make(0, 0, 0, 0), NULL, 0, -1, LS_BTN_SLOT_QUICK);
    s_rn = 0;
    if(area.w<24 || area.h<12) {
        ls_panel_notice(sf,area,"HOME","Enlarge pane","");return;
    }
    layout_ready();
    const char *error = error_here();
    s_error_banner = tui_rect_make(0,0,0,0);
    if (s_error_detail && error) {
        draw_error(sf, area, error); return;
    }
    ls_tile_t *tiles = s_tiles;
    const int n = build();
    if (s_sel >= n) s_sel = n ? n - 1 : 0;

#if LS_TUI_HAS_COMPACT
    s_desk = false;
    if (ls_dui_desk()) {
        desk_home(sf, area, tiles, n, error);
        return;
    }
#endif
    const bool root = s_at < 0 && !s_edit && !s_all_on;
#if LS_HAS_SLIDES
    tui_rect marks = tui_rect_make(0, 0, 0, 0);
    if (ls_btn_deck_on() && !s_edit) {
        marks = tui_rect_make(area.x, area.y + area.h - 1, area.w, 1);
        area.h--;
    }
#endif
    recent_ready();
    const bool show_rx = s_show & SHOW_RX;
    /* The rows over the tiles: where you are, an SD app's error, and what
       EDIT is doing or the last change did. */
    const int top = (root ? 0 : 1) + (error ? 3 : 0) + (s_edit || s_note[0] ? 2 : 0);
    int status_w = 0;
    /* Below 72 columns a third of the width cuts the panel's own words. */
    if (ls_tui_is_wide() && area.w >= 72 && show_rx) {
        status_w = area.w / 3; if (status_w > 34) status_w = 34;
    }
    /* The bar is sized for the keys it carries: two, or four with the page
       keys, which a narrow pane may have to give a second row. */
    int bar_h = 0, pages = 1;
    const int qh = quick_rows(area.h - ls_btn_raised_height(area, 2) - 1);
    for (int keys = 2; keys <= 4; keys += 2) {
        bar_h = ls_btn_raised_height(area, keys);
        const int tw = area.w - status_w, th = area.h - bar_h - top - qh;
        /* Preserve the icon, label and comfortable touch area on every tile. */
        int fit_cols = tw / (LS_ICON_COLS + 5);
        int fit_rows = (th + 1) / (LS_ICON_ROWS + 4);   /* no air under the last row */
        if (fit_cols < 1) fit_cols = 1;
        if (fit_rows < 1) fit_rows = 1;
        const int previous_capacity = s_page_tiles;
        s_page_tiles = fit_cols * fit_rows;
        if (s_page_tiles > 24) s_page_tiles = 24;
        if (previous_capacity != s_page_tiles) s_tile_page = s_sel / s_page_tiles;
        pages = (n + PAGE_TILES - 1) / PAGE_TILES;
        if (pages <= 1) break;
    }
    if (pages < 1) pages = 1;
    if (s_tile_page >= pages) s_tile_page = 0;
#if LS_HAS_SLIDES
    if (marks.w) draw_marks(sf, marks, s_tile_page, pages);
#endif
    int first = s_tile_page * PAGE_TILES;
    int shown = n - first; if (shown > PAGE_TILES) shown = PAGE_TILES;
    if (s_sel < first || s_sel >= first + shown) s_sel = first;

    tui_rect body = tui_rect_make(area.x, area.y, area.w - status_w, area.h - bar_h);
    if (!root) {
        draw_where(sf, tui_rect_make(body.x, body.y, body.w, 1), n);
        body.y += 1; body.h -= 1;
    }
    if (error) {
        s_error_banner = tui_rect_make(body.x, body.y, body.w, 3);
        tui_put_str(sf, s_error_banner, body.x + 1, body.y, ls_tr(LS_KEYS("SD app error: tap / E", "SD app error: tap for why")), TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, s_error_banner, body.x + 1, body.y + 1, error,
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
        body.y += 3; body.h -= 3;
    }
    if (s_edit || s_note[0]) {
        const char *say = s_note[0] ? s_note : ls_tr(s_at < 0 ? "Tap a group to rename it, QUICK to pin" : "Tap an item to move, reorder or rename it");
        tui_put_str(sf, body, body.x + 1, body.y, say,
                    s_note[0] ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_DIM);
        body.y += 2; body.h -= 2;
    }

    ls_btn_t bar[4];
    uint8_t hues[4];
    const int nb = bar_buttons(bar, hues, pages);
    ls_btn_bar_raised_hued(sf, tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h), bar, nb, -1, hues);
    if (status_w) {
        /* A camera hole on the left edge gets the text panel, which bends
           round it; a tile under it would lose its picture. */
        tui_rect hole;
        const bool hole_left = ls_tui_cutout(&hole) && hole.x == 0 &&
                               hole.y < body.y + body.h &&
                               hole.y + hole.h > body.y;
        tui_rect right = tui_rect_make(body.x + body.w, body.y, status_w, body.h - qh);
        if (hole_left) {
            /* Mirrored, with the same two columns of air the tiles leave
               on the other side. */
            right = tui_rect_make(body.x, body.y, status_w - 2, body.h - qh);
            body.x += status_w;
        }
        draw_status(sf, right);
    }
    /* QUICK lies on the bar and does not turn with the page. */
    if (qh) {
        body.h -= qh;
        draw_quick(sf, tui_rect_make(area.x, body.y + body.h, area.w, qh));
    }
#if LS_HAS_SLIDES
    s_win = body;
#endif
    /* The tiles take the rows they need and no more where the receiver has a
       use for the rest (portrait); ALL APPS is every tile and nothing else. */
    tui_rect grid = body;
    if (pages <= 1 && shown > 0 && !s_all_on && !status_w && show_rx) {
        int longest = 0;
        for (int i = 0; i < shown; i++) {
            const int len = tiles[first + i].name ? (int)strlen(tiles[first + i].name) : 0;
            if (len > longest) longest = len;
        }
        const int pitch = longest + 2 > 15 ? longest + 2 : 15;
        int gc = body.w / pitch;
        if (gc < 2) gc = 2;
        if (gc > 6) gc = 6;
        if (gc > shown) gc = shown;
        const int gr = (shown + gc - 1) / gc;
        const int lead = ls_tile_lead(body);
        int gh = gr * (LS_ICON_ROWS + 5) + lead;
        if (body.h - gh < 13) gh = gr * (LS_ICON_ROWS + 4) + lead;
        /* Below 12 rows the panel says nothing: the tiles keep them. */
        if (body.h - gh - 1 >= 12) {
            grid.h = gh;
            draw_status(sf, tui_rect_make(body.x, body.y + gh + 1, body.w, body.h - gh - 1));
        }
    }
    if (!s_rn) s_rfocus = -1;
    ls_tile_grid(sf, grid, tiles + first, shown, s_rfocus >= 0 || (ls_tui_is_square() && !ls_tui_keys_shown() && !s_edit) ? -1 : s_sel - first);
    if (!shown) {
        char p[48];
        path_of(s_at, p, sizeof(p));
        ls_panel_notice(sf, body, p, error ? "SD app rejected" : "Nothing in here yet",
                        error ? "Tap error above for details" : "OPTIONS > Edit layout moves apps in");
    }
}

/* ------------------------------------------------------------- input -- */

static void edit_toggle(void)
{
    if (s_edit) { edit_end(); return; }
    if (s_all_on) return;              /* ALL APPS is sorted, not arranged */
    s_edit = true;
    s_rfocus = -1;
    s_note[0] = 0;
    s_place_ok = false;
}

/* Arrows inside QUICK: along it, UP back to the tiles above. */
static bool quick_key(ls_tk_t k)
{
    switch (k) {
    case LS_TK_LEFT: if (s_rfocus > 0) s_rfocus--; return true;
    case LS_TK_RIGHT: if (s_rfocus + 1 < s_rn) s_rfocus++; return true;
    case LS_TK_UP: case LS_TK_ESC: s_rfocus = -1; return true;
    case LS_TK_DOWN: return true;
    case LS_TK_ENTER: quick_use(s_rfocus); return true;
    default: s_rfocus = -1; return false;
    }
}

static bool key(ls_tk_t k, char ch)
{
    if (s_error_detail) {
        if (k == LS_TK_UP && s_error_page > 0) s_error_page--;
        else if (k == LS_TK_DOWN && s_error_page + 1 < s_error_pages) s_error_page++;
        else if (k == LS_TK_ESC || k == LS_TK_ENTER) s_error_detail = false;
        return true;
    }
    layout_ready();
    if (k == LS_TK_CHAR && (ch == 'e' || ch == 'E') && error_here() && !s_edit) {
        s_error_detail = true; s_error_page = 0; return true;
    }
    const int n = build();
    int cols = 1, rows = 1;
    ls_tile_shape(&cols, &rows);
#if LS_TUI_HAS_COMPACT
    if (s_desk) cols = s_dcols;
#endif
    if (cols < 1) cols = 1;
    if (k != LS_TK_NONE) s_note[0] = 0;
    if (s_rfocus >= 0 && quick_key(k)) return true;

    /* The F-keys are the router's here too: F1-F4 are the tabs printed on
       the strip (HOME, MESH, RADIOS, SETTINGS) on every screen. Groups open
       from their tiles (1-9, Enter). */
    if (k == LS_TK_MENU) { if (s_edit) edit_end(); else ls_opt_open(&HOME_OPT); return true; }
    if (k == LS_TK_CHAR && ch == '*') { edit_toggle(); return true; }
    if (k == LS_TK_CHAR && ch == '/') { find_open(); return true; }
    if (k == LS_TK_CHAR && ls_opt_key(&HOME_OPT, ch)) return true;
    if (k == LS_TK_ESC) {
        if (s_edit) { edit_end(); return true; }
        return go_up();
    }
    if (k == LS_TK_BACKSPACE && s_at >= 0) return go_up();
    if (k == LS_TK_PGUP || k == LS_TK_PGDN) {
        int pages=(n+PAGE_TILES-1)/PAGE_TILES;
        if(pages>1) s_tile_page=(s_tile_page+pages+(k==LS_TK_PGUP?-1:1))%pages;
        s_sel=s_tile_page*PAGE_TILES; return true;
    }
    if (k==LS_TK_CHAR && ch>='1' && ch<='9') {
        int target=s_tile_page*PAGE_TILES+ch-'1';
        if(target<n && ch-'1'<PAGE_TILES) { s_sel=target; return key(LS_TK_ENTER,0); }
        return true;
    }
    switch (k) {
    case LS_TK_LEFT:
        if (s_sel > 0) { s_sel--; s_tile_page = s_sel / PAGE_TILES; }
        return true;
    case LS_TK_RIGHT:
        if (s_sel + 1 < n) { s_sel++; s_tile_page = s_sel / PAGE_TILES; return true; }
        return true;
    case LS_TK_UP:
        if (s_sel - cols >= 0) { s_sel -= cols; s_tile_page = s_sel / PAGE_TILES; }
        return true;
    case LS_TK_DOWN:
        if (s_sel + cols < n) { s_sel += cols; s_tile_page = s_sel / PAGE_TILES; }
        else if (s_rn > 0) s_rfocus = s_sel % cols < s_rn ? s_sel % cols : s_rn - 1;
        return true;
    case LS_TK_ENTER:
        if (s_sel < n) { if (s_edit) act_open(s_sel); else open_ent(s_sel); }
        return true;
    case LS_TK_CHAR:
        /* Type the first letter of a name to jump to it. Cheap, and it is
           the one keyboard idiom every launcher has. The search starts after
           the chosen tile, so F again steps through every F. */
        for (int j = 1; j <= n; j++) {
            const int i = (s_sel + j) % n;
            const char a = s_tiles[i].name ? s_tiles[i].name[0] : 0;
            const char b = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
            if (a == b) { s_sel = i; s_tile_page = s_sel / PAGE_TILES; return true; }
        }
        return false;
    default:
        return false;
    }
}

/* A miss is a miss, and on this screen that matters twice over. */

static bool tap_bar(int b)
{
    if (b < 0 || b >= 4) return true;
    switch (s_bar_act[b]) {
    case BA_BACK: go_up(); return true;
    case BA_FIND: find_open(); return true;
    case BA_OPT: ls_opt_open(&HOME_OPT); return true;
    case BA_DONE: edit_end(); return true;
    case BA_MORE: more_open(); return true;
    case BA_PREV: return key(LS_TK_PGUP, 0);
    case BA_NEXT: return key(LS_TK_PGDN, 0);
    default: return true;
    }
}

static bool touch(int col, int row)
{
    if (s_error_detail) {
        if (s_error_page + 1 < s_error_pages) s_error_page++;
        else s_error_detail = false;
        return true;
    }
    if (s_error_banner.w && col >= s_error_banner.x && col < s_error_banner.x + s_error_banner.w &&
        row >= s_error_banner.y && row < s_error_banner.y + s_error_banner.h) {
        s_error_detail = true; s_error_page = 0; return true;
    }
    s_note[0] = 0;
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int c = ls_dui_hits_at(&s_dhits, col, row);
        if (c == HC_BACK) { go_up(); return true; }
        if (c == HC_PREV) return key(LS_TK_PGUP, 0);
        if (c == HC_NEXT) return key(LS_TK_PGDN, 0);
        if (c == HC_FIND) { find_open(); return true; }
        if (c == HC_EDIT) { edit_toggle(); return true; }
        if (c == HC_MORE) { more_open(); return true; }
        if (c == HC_OPT) { ls_opt_open(&HOME_OPT); return true; }
        for (int k = 0; k < s_dtile_n; k++) {
            if (!tui_rect_contains(s_dtile[k], col, row)) continue;
            const int n = build();
            const int i = s_tile_page * PAGE_TILES + k;
            if (i < n) { s_sel = i; if (s_edit) act_open(i); else open_ent(i); }
            return true;
        }
        return true;
    }
#endif
    const int b = ls_btn_hit(col, row);
    if (b >= 0) return tap_bar(b);
    if (quick_tap(col, row)) return true;
    const int hit = ls_tile_hit(col, row);
    if (hit < 0) return true;
    const int i = hit + s_tile_page * PAGE_TILES;
    const int n = build();
    if (i >= n) return true;
    s_sel = i;
    s_rfocus = -1;
    if (s_edit) act_open(i);
    else open_ent(i);
    return true;
}

#if LS_HAS_SLIDES
/* ------------------------------------------------- pages by finger -- */

/* One line of pages, left to right: the groups, then every app A-Z. Inside a
   group: its own pages, and to the left of the first, the level above. */
static int pages_now(void)
{
    const int n = build();
    return PAGE_TILES > 0 && n > PAGE_TILES ? (n + PAGE_TILES - 1) / PAGE_TILES : 1;
}

/* Somewhere ESC comes back from. */
bool ls_home_deep(void) { return s_at >= 0 || s_all_on || s_edit || s_error_detail; }
bool ls_home_turns(void) { return !s_edit && !s_error_detail && !ls_tui_compact(); }

bool ls_home_turn(int dir)
{
    if (!ls_home_turns()) return false;
    layout_ready();
    s_rfocus = -1;
    s_note[0] = 0;
    if (dir > 0) {
        if (s_tile_page + 1 < pages_now()) s_tile_page++;
        else if (s_at < 0 && !s_all_on) { find_open(); return true; }
        else return false;
    } else {
        if (s_tile_page <= 0) return go_up();
        s_tile_page--;
    }
    s_sel = s_tile_page * PAGE_TILES;
    return true;
}

/* titled: that page has this one's title row, so only what is under it moves. */
bool ls_home_peek(int dir, tui_surface *sf, bool *titled)
{
    const struct { bool all; int at, sel, page, rf, tiles, bs, bp; } was =
        { s_all_on, s_at, s_sel, s_tile_page, s_rfocus, s_page_tiles, s_all_back_sel, s_all_back_page };
    char note[sizeof(s_note)];
    memcpy(note, s_note, sizeof(note));
    const bool there = ls_home_turn(dir);
    *titled = there && s_all_on == was.all && s_at == was.at && (s_at >= 0 || s_all_on);
    const tui_rect win = s_win;
    if (there) { ls_btn_unseen(true); ls_tui_router_page(sf); ls_btn_unseen(false); s_peeked = s_win; }
    s_win = win;
    s_all_on = was.all; s_at = was.at; s_sel = was.sel; s_tile_page = was.page; s_rfocus = was.rf;
    s_page_tiles = was.tiles; s_all_back_sel = was.bs; s_all_back_page = was.bp;
    memcpy(s_note, note, sizeof(note));
    return there;
}

tui_rect ls_home_window(void) { return s_win; }
tui_rect ls_home_peeked(void) { return s_peeked; }

uint32_t ls_home_look(void)
{
    const int v[] = { s_all_on, s_at, s_tile_page, s_page_tiles, s_show, s_note[0], ls_app_count(), s_nrecent };
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); i++) h = (h ^ (uint32_t)v[i]) * 16777619u;
    return h;
}

/* Where this page is in the line: a mark a page on the last row. */
static void draw_marks(tui_surface *sf, tui_rect r, int page, int pages)
{
    int before = 0, after = 0;
    if (s_all_on) {                              /* the groups' pages */
        int16_t kid[LS_HL_NODES];
        before = (ls_hl_children(&s_hl, -1, kid, LS_HL_NODES) + (tv_first() != NULL) + PAGE_TILES - 1) / PAGE_TILES;
    } else if (s_at < 0) {                       /* every app, A-Z */
        all_sorted();
        after = (s_nall + PAGE_TILES - 1) / PAGE_TILES;
    }
    const int n = before + pages + after;
    if (n < 2) return;
    int x = r.x + (r.w - (n * 3 - 2)) / 2;
    for (int i = 0; i < n; i++, x += 3) {
        const bool on = i == before + page;
        tui_put_char(sf, r, x, r.y, on ? 'O' : 'o', on ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    }
}
#endif

/* Leaving HOME mid-edit keeps what was done. */
static void leave(void)
{
    if (s_edit) edit_end();
    else save_now();
    recent_save();
}

const ls_tui_screen_t ls_scr_home = {
    .diff_switch = true,
    .name = "HOME",
    .hint = "1-9 open  A-Z jump  / find  o options  ESC up",
    .enter = NULL,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
};
