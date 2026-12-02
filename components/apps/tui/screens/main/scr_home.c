/* HOME: the directory, and the state of the radio behind it. */

#include "../../ls_tui_screen.h"
#include "../../ls_i18n.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "../../ls_app.h"
#include "../../ls_braille.h"
#include "../../ls_icons.h"
#include "../../ls_tui_ui.h"
#include "../../ls_userapp.h"
#include "../../ls_value.h"

/* Fully qualified: a bare "perf.h" resolved to something else on this
   include path and every call fell through as an implicit declaration. */
#include "core/perf.h"
#include "radio/radio_health.h"
#include "radio/radio_endpoint.h"

extern const ls_tui_screen_t ls_scr_home;

#define MAX_TILES LS_APP_MAX
/* Directory capacity is not a TUI stack budget. The UI task is the sole
   caller; drawing and input reuse the same zero-init PSRAM scratch. */
EXT_RAM_BSS_ATTR static ls_tile_t s_tiles[MAX_TILES];
EXT_RAM_BSS_ATTR static const ls_app_t *s_apps[MAX_TILES];
/* Last rendered capacity also drives keyboard and touch page offsets. */
static int s_page_tiles = 6;
#define PAGE_TILES s_page_tiles
static int s_group, s_tile_page;
static bool s_error_detail;
static int s_error_page, s_error_pages;
static tui_rect s_error_banner;

static const char *const GROUPS[] = {"RADIO", "FIELD", "SYSTEM", "USER"};

/* The directory, in the order it is shown. NULL closes a group: RADIO, then
   FIELD, then SYSTEM. A built-in missing from this list still appears, at
   the end of RADIO, so a new app is never lost for want of a line here. */
static const char *const LAYOUT[] = {
    "p25", "fm", "adsb", "freqs", "falls", "mesh", "subghz", "tmach", "digi", "labs", "radio", NULL,
    "wardrive", "party", "map", "gps", "compass", "notes", NULL,   /* SWEEP, DRONES, CELL WATCH: in WARDRIVE's folder */
    "set", "link", "radios", "update", "store", "packs", "locker", "chat", "diag", "files", "music", "bootlog", NULL,
};

/* Folders: one tile on HOME for a lead app and the apps that belong with it.
   The children stay registered with their own screens, so anything that
   opens them by id or by screen index is unaffected; only HOME folds them.

   A folder of apps from the card has no lead app: its tile is the folder
   itself (`self`), shown in USER once two of its apps are installed. With
   one, that app has its own tile as before. */
#define FOLDER_KIDS 8
typedef struct {
    const char *lead, *name, *sub;
    const char *kids[FOLDER_KIDS];
    const ls_app_t *self;
} folder_t;

static const ls_app_t KIT_WIFIBT = {
    .id = "kit.wifibt", .name = "WIFI/BT KIT", .sub = "capture, scan, net",
    .icon = LS_ICON_WIRELESS, .hue = TUI_CYAN, .cat = LS_APP_USER,
    .group = LS_APP_GROUP_FIELD,           /* the scanners and hunters: beside WARDRIVE */
};

static const folder_t FOLDERS[] = {
    { "labs",    "LABS",    "lora + trials",   { "experiments", "mixrf", "meters" }, NULL },
    { "map",     "MAP",     "maps, regions",   { "tiles" }, NULL },
    { "compass", "COMPASS", "bearing, hunt",   { "fox", "rfsurvey" }, NULL },
    { "wardrive", "WARDRIVE", "on the move",   { "drones", "cell", "sweep" }, NULL },
    { "diag",    "DIAG",    "health, shell",   { "terminal" }, NULL },
    { NULL,      "WIFI/BT KIT", "capture, scan, net",
      { "tap", "wifi_survey", "wifi_watch", "bughunt", "ble_explorer", "lan_scan", "net_diag", "throughput" },
      &KIT_WIFIBT },
};
#define N_FOLDERS (int)(sizeof(FOLDERS) / sizeof(FOLDERS[0]))

/* The open folder, or -1 for the group's own tiles. */
static int s_folder = -1;

static const char *folder_id(int f) { return FOLDERS[f].self ? FOLDERS[f].self->id : FOLDERS[f].lead; }

static int kids_present(int f)
{
    int n = 0;
    for (int k = 0; k < FOLDER_KIDS; k++) n += FOLDERS[f].kids[k] && ls_app_by_id(FOLDERS[f].kids[k]);
    return n;
}

/* The folder shows: its lead is in this build, or two of a card folder's apps are installed. */
static bool folder_shown(int f)
{
    return FOLDERS[f].self ? kids_present(f) >= 2 : ls_app_by_id(FOLDERS[f].lead) != NULL;
}

/* Folded away, and reachable: a build without the lead shows the child. */
static bool in_folder(const char *id)
{
    for (int f = 0; f < N_FOLDERS; f++)
        for (int k = 0; k < FOLDER_KIDS; k++)
            if (FOLDERS[f].kids[k] && !strcmp(FOLDERS[f].kids[k], id))
                return folder_shown(f);
    return false;
}

static int folder_of(const char *id)
{
    for (int f = 0; f < N_FOLDERS; f++) if (!strcmp(folder_id(f), id)) return f;
    return -1;
}

static int  s_sel;

/* A newer verified build is known (main/ls_ota.c publishes ota.notify). */
static bool update_known(void)
{
    ls_val_t v;
    return ls_value_read("ota.notify", &v, NULL) && v.kind == LS_VAL_INT && v.i != 0;
}

/* Tiles carry the main title only; the subtitle row stays, blank, so nothing
   else moves. `#define TILE_SUB(s) (s)` brings the subtitles back. */
#define TILE_SUB(s) ""

static void add_tile(ls_tile_t *out, const ls_app_t **apps, int *n, const ls_app_t *a, bool fold)
{
    ls_tile_t *t = &out[*n];
    apps[(*n)++] = a;
    *t = (ls_tile_t){ a->name, TILE_SUB(a->sub), a->icon, a->hue, a->live && a->live(),
                      !strcmp(a->id, "update") && update_known(), 0, a->cat == LS_APP_USER };
    const int f = fold ? folder_of(a->id) : -1;
    if (f < 0) return;
    /* A folder says how much is behind it, and is live when anything in it
       is, so a running TIME MACHINE still shows on HOME. */
    for (int k = 0; k < FOLDER_KIDS; k++) {
        const ls_app_t *c = FOLDERS[f].kids[k] ? ls_app_by_id(FOLDERS[f].kids[k]) : NULL;
        if (!c) continue;
        t->more++;
        if (c->live && c->live()) t->live = true;
    }
    if (t->more) { t->name = FOLDERS[f].name; t->sub = TILE_SUB(FOLDERS[f].sub); }
}

/* The tab an app lives on: a built-in the layout does not place goes in
   RADIO, an app from the card in the group its manifest names. */
/* Card apps whose manifest asks for a group they do not belong in: the
   group HOME puts them in instead, whatever version is installed. */
static const struct { const char *id; int group; } GROUP_FIX[] = {
    { "meshlang", LS_APP_GROUP_SYSTEM },    /* MESH LANGUAGES: a settings-like utility, not a receiver */
};

static int home_group(const ls_app_t *a)
{
    if (a->cat != LS_APP_USER) return 0;
    for (unsigned i = 0; i < sizeof(GROUP_FIX) / sizeof(GROUP_FIX[0]); i++)
        if (a->id && !strcmp(a->id, GROUP_FIX[i].id)) return GROUP_FIX[i].group - 1;
    return a->group >= 1 && a->group <= 4 ? a->group - 1 : 3;
}

static int build_tiles(ls_tile_t *out, const ls_app_t **apps, int cap)
{
    int n = 0;
    if (s_folder >= 0) {
        /* Inside a folder: the lead app first, then the rest of it. */
        const ls_app_t *a = FOLDERS[s_folder].lead ? ls_app_by_id(FOLDERS[s_folder].lead) : NULL;
        if (a) add_tile(out, apps, &n, a, false);
        for (int k = 0; k < FOLDER_KIDS && n < cap; k++) {
            a = FOLDERS[s_folder].kids[k] ? ls_app_by_id(FOLDERS[s_folder].kids[k]) : NULL;
            if (a) add_tile(out, apps, &n, a, false);
        }
        return n;
    }
    if (s_group < 3) {
        int g = 0;
        for (unsigned i = 0; i < sizeof(LAYOUT) / sizeof(LAYOUT[0]) && n < cap; i++) {
            if (!LAYOUT[i]) { g++; continue; }
            const ls_app_t *a = g == s_group ? ls_app_by_id(LAYOUT[i]) : NULL;
            if (a && a->cat != LS_APP_USER) add_tile(out, apps, &n, a, true);
        }
    }
    /* Then the card's own: its folders, then the apps outside them, each in
       the group it asked for (USER when it did not say). */
    for (int f = 0; f < N_FOLDERS && n < cap; f++)
        if (FOLDERS[f].self && folder_shown(f) && home_group(FOLDERS[f].self) == s_group)
            add_tile(out, apps, &n, FOLDERS[f].self, true);
    for (int i = 0; i < ls_app_count() && n < cap; i++) {
        const ls_app_t *a = ls_app_at(i);
        if (!a || !a->id || a->screen == &ls_scr_home) continue;
        if (home_group(a) != s_group) continue;
        if (a->cat == LS_APP_USER) {
            if (in_folder(a->id)) continue;
        } else {
            /* Built-ins the layout or a folder already placed. */
            bool placed = in_folder(a->id);
            for (unsigned l = 0; l < sizeof(LAYOUT) / sizeof(LAYOUT[0]) && !placed; l++)
                placed = LAYOUT[l] && !strcmp(LAYOUT[l], a->id);
            if (placed) continue;
        }
        add_tile(out, apps, &n, a, false);
    }
    return n;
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
    if (e && row < a.h - 1)
        tui_put_str(sf, a, a.x + 2, a.y + a.h - 2, e,
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
}

/* ---------------------------------------------------- TOUCH KEYS panel -- */

/* What the board is doing, as history: one sample a second of the figures
   above, drawn as braille areas that only move when the figures do. */
#define HIST_N 128
EXT_RAM_BSS_ATTR static uint16_t s_h_int[HIST_N], s_h_ps[HIST_N], s_h_adsb[HIST_N];
static int s_h_head, s_h_count;
static int64_t s_h_last;

static void hist_sample(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_h_count && now - s_h_last < 1000000) return;
    s_h_last = now;
    s_h_int[s_h_head]  = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 256);    /* 256 B steps */
    s_h_ps[s_h_head]   = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 65536);    /* 64 KB steps */
    const int r = perf_get_msgs_per_sec();
    s_h_adsb[s_h_head] = (uint16_t)(r < 0 ? 0 : r > 65535 ? 65535 : r);
    s_h_head = (s_h_head + 1) % HIST_N;
    if (s_h_count < HIST_N) s_h_count++;
}

/* Newest at the right, two samples a cell, scaled between the window's own
   low and high so a heap that breathes a few KB is seen breathing. */
static void hist_draw(tui_surface *sf, tui_rect r, const uint16_t *v, bool from_zero,
                      uint8_t lo_ink, uint8_t hi_ink)
{
    const int want = r.w * 2;
    const int n = s_h_count < want ? s_h_count : want;
    if (n < 1 || r.h < 1) return;
    uint16_t mn = 0xFFFF, mx = 0;
    for (int s = 0; s < n; s++) {
        const uint16_t x = v[(s_h_head - 1 - s + HIST_N) % HIST_N];
        if (x < mn) mn = x;
        if (x > mx) mx = x;
    }
    if (from_zero) mn = 0;
    const int span = mx > mn ? mx - mn : 1;
    const int dots = r.h * 4;
    for (int cx = 0; cx < r.w; cx++) {
        int h[2] = { -1, -1 };
        for (int half = 0; half < 2; half++) {
            const int back = want - 1 - (cx * 2 + half);
            if (back >= n) continue;
            const uint16_t x = v[(s_h_head - 1 - back + HIST_N) % HIST_N];
            h[half] = mx == mn ? (from_zero && !mx ? 0 : dots / 2) : 1 + (x - mn) * (dots - 1) / span;
        }
        for (int ry = 0; ry < r.h; ry++) {
            const int base = (r.h - 1 - ry) * 4;
            uint8_t bits = 0;
            for (int half = 0; half < 2; half++) {
                if (h[half] < 0) continue;
                int k = h[half] - base;
                if (k > 4) k = 4;
                if (k > 0) bits |= ls_braille_column((unsigned)k, half);
            }
            /* the floor shows as a dotted rule where nothing stands on it */
            if (!bits && ry == r.h - 1) bits = (h[0] >= 0 ? ls_braille_dot(0, 0) : 0);
            if (bits) ls_braille_put(sf, r, r.x + cx, r.y + ry, (int16_t)(0x2800 | bits),
                                     ry < r.h / 2 ? hi_ink : lo_ink);
        }
    }
}

/* The receiver panel for TOUCH KEYS: the same figures, each with its last
   minute or two beside it, and the shark under it all. */
static void draw_status_tk(tui_surface *sf, tui_rect a)
{
    hist_sample();
    char buf[48];
    const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad  = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim  = LS_ATTR_DIM;
    const uint8_t lab  = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    ls_panel_box(sf, a, "RECEIVER", TUI_CYAN);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    int y = in.y;

    radio_health_snapshot_t h;
    static const char *const SDRS[] = { LS_RADIO_ENDPOINT_RTL_USB, LS_RADIO_ENDPOINT_HACKRF_USB };
    bool present = false;
    for (int i = 0; i < 2; i++) {
        if (!radio_health_get(SDRS[i], &h) || h.state == RH_ABSENT) continue;
        present = true;
        snprintf(buf, sizeof(buf), "%s  %lu B/s", radio_health_state_name(h.state), (unsigned long)h.bytes_per_second);
        tui_put_str(sf, in, in.x, y, i ? "HACKRF" : "RTL-SDR", lab);
        tui_put_str(sf, in, in.x + in.w - (int)strlen(buf), y++, buf, h.state == RH_OK ? good : bad);
    }
    if (!present) {
        tui_put_str(sf, in, in.x, y, "SDR", lab);
        tui_put_str(sf, in, in.x + in.w - 6, y++, ls_tr("absent"), bad);
    }
    y++;

    /* three histories, each a caption, its figure and a strip of braille */
    const int rest = in.y + in.h - y - 8;          /* the shark keeps eight rows */
    int gh = rest / 3 - 2;
    if (gh > 7) gh = 7;
    if (gh < 1) gh = 1;
    const struct { const char *name; const uint16_t *v; bool zero; uint8_t lo, hi; } G[3] = {
        { "ADS-B /s",  s_h_adsb, true,  TUI_YELLOW, TUI_YELLOW | TUI_BRIGHT },
        { "INTERNAL",  s_h_int,  false, TUI_CYAN,   TUI_CYAN | TUI_BRIGHT },
        { "PSRAM",     s_h_ps,   false, TUI_MAGENTA, TUI_MAGENTA | TUI_BRIGHT },
    };
    const int last = (s_h_head - 1 + HIST_N) % HIST_N;
    for (int g = 0; g < 3 && y + gh + 1 < in.y + in.h; g++) {
        tui_put_str(sf, in, in.x, y, G[g].name, ls_ink_hue(TUI_ATTR(G[g].hi, TUI_BLACK)));
        if (g == 0)      snprintf(buf, sizeof(buf), "%d/s  %d err", perf_get_msgs_per_sec(), perf_get_crc_err());
        else if (g == 1) snprintf(buf, sizeof(buf), "%u KB free", (unsigned)(s_h_int[last] / 4));
        else             snprintf(buf, sizeof(buf), "%u.%u MB free", (unsigned)(s_h_ps[last] / 16), (unsigned)(s_h_ps[last] % 16 * 10 / 16));
        const bool low = g == 1 && s_h_int[last] < 40000 / 256;
        tui_put_str(sf, in, in.x + in.w - (int)strlen(buf), y, buf, low ? bad : lab);
        y++;
        hist_draw(sf, tui_rect_make(in.x, y, in.w, gh), G[g].v, G[g].zero,
                  ls_ink_hue(TUI_ATTR(G[g].lo, TUI_BLACK)), ls_ink_hue(TUI_ATTR(G[g].hi, TUI_BLACK)));
        y += gh + 1;
    }

    /* the shark, cruising the bottom of the panel (still art; nothing here
       pretends to move) */
    static const char *const SHARK[] = {
        "               ,-.",
        "              /  |",
        "   _,.--~~``~~    `~~--..__       ,",
        " <  o   )))                `~~-./ |",
        "  `--..___________.....---~~``   `|",
        "~ ~ ~  ~ ~ ~ ~  ~ ~ ~ ~ ~  ~ ~ ~ ~ ~",
    };
    const int sy = in.y + in.h - 7;
    if (sy > y) {
        const uint8_t fin  = ls_ink_hue(TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        const uint8_t body = ls_ink_hue(TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        const uint8_t sea  = ls_ink_hue(TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK));
        const int sx = in.x + (in.w - 36) / 2;
        for (int i = 0; i < 6; i++)
            tui_put_str(sf, in, sx, sy + i, SHARK[i], i < 2 ? fin : i == 5 ? sea : body);
        tui_put_char(sf, in, sx + 4, sy + 3, 'o', ls_ink_hue(TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
        int64_t up = esp_timer_get_time() / 1000000;
        up -= up % 10;
        snprintf(buf, sizeof(buf), "up %lld:%02lld:%02lld", (long long)(up / 3600), (long long)((up / 60) % 60), (long long)(up % 60));
        tui_put_str(sf, in, in.x + in.w - (int)strlen(buf), in.y + in.h - 1, buf, dim);
        const char *e = ls_userapp_last_error();
        if (e) tui_put_str(sf, in, in.x, in.y + in.h - 1, e, bad);
    }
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
                ls_tr(s_error_pages > 1 ? "Tap next / ESC back" : "Tap or ESC to return"), LS_ATTR_DIM);
}

/* ------------------------------------------------------------ the desk -- */

/* In a desk window HOME is a program group the way Program Manager showed
   one: the four groups as tabs, the apps as icons with their names under
   them on the tab's page (no frame round each one), the chosen one's name
   on the selection band, the receiver's figures in a group box at the
   right, and the page keys in the page's bottom corner only when there is
   more than one page. An open folder trades the tabs for a Back button. */
#if LS_TUI_HAS_COMPACT
#include "../../ls_deskui.h"
enum { HC_PREV = 100, HC_NEXT, HC_BACK };
static EXT_RAM_BSS_ATTR ls_dui_hits_t s_dhits;
static EXT_RAM_BSS_ATTR tui_rect s_dtile[24];
static int s_dtile_n, s_dcols = 1, s_dtab_y = -100;
static int16_t s_dtab_x[4], s_dtab_w[4];
static bool s_desk;

static void desk_home(tui_surface *sf, tui_rect area, const ls_tile_t *tiles, int n, bool news, const char *error)
{
    s_desk = true;
    s_dhits.n = 0;
    s_dtile_n = 0;
    s_dtab_y = -100;
    s_error_banner = tui_rect_make(0, 0, 0, 0);
    tui_fill(sf, area, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    tui_rect body = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 2);
    const int status_w = body.w >= 90 ? 32 : 0;
    if (status_w) {
        draw_status(sf, tui_rect_make(body.x + body.w - status_w, body.y + 2, status_w, body.h - 2));
        body.w -= status_w + 1;
    }
    tui_rect page;
    if (s_folder >= 0) {
        const tui_rect tb = tui_rect_make(body.x, body.y, body.w, 1);
        const int x = tb.x + ls_dui_tbtn(sf, tb, tb.x, "< &Back", HC_BACK, LS_DUI_B_BASE, &s_dhits);
        char t[48];
        snprintf(t, sizeof(t), "%s: %d apps", FOLDERS[s_folder].name, n);
        tui_put_str(sf, tb, x + 1, tb.y, t, ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)));
        page = ls_dui_group(sf, tui_rect_make(body.x, body.y + 2, body.w, body.h - 2), NULL);
    } else {
        static const char *const NAME[4] = {"Radio", "Field", "System", "User"};
        const char *names[4] = {NAME[0], NAME[1], news ? "System *" : NAME[2], NAME[3]};
        page = ls_dui_tabs(sf, body, names, 4, s_group, s_dtab_x, s_dtab_w);
        s_dtab_y = body.y;
    }
    page = tui_rect_make(page.x + 1, page.y + 1, page.w - 2, page.h - 2);
    if (error) {
        s_error_banner = tui_rect_make(page.x, page.y, page.w, 2);
        tui_put_str(sf, page, page.x, page.y, "An SD app was rejected: click here, or E, for why.",
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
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
        ls_dui_empty(sf, page, "No apps in this group.", "User apps load from the SD card.");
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
        char t[24];
        snprintf(t, sizeof(t), "Page %d of %d", s_tile_page + 1, pages);
        const int bw = ls_dui_button_width("<") + ls_dui_button_width(">") + 1;
        const int x = pr.x + pr.w - bw;
        tui_put_str(sf, pr, x - (int)strlen(t) - 2, pr.y, t, ls_ink(LS_INK_DIM, LS_ATTR_DIM));
        ls_dui_tbtn(sf, pr, x, "<", HC_PREV, 0, &s_dhits);
        ls_dui_tbtn(sf, pr, x + ls_dui_button_width("<") + 1, ">", HC_NEXT, 0, &s_dhits);
    }
}
#endif /* LS_TUI_HAS_COMPACT */

static void draw(tui_surface *sf, tui_rect area)
{
    if(area.w<24 || area.h<12) {
        ls_btn_bar_raised_slot(sf,tui_rect_make(0,0,0,0),NULL,0,-1,LS_BTN_SLOT_QUICK);
        ls_panel_notice(sf,area,"HOME","Enlarge pane","");return;
    }
    const char *error = s_group == 3 ? ls_userapp_last_error() : NULL;
    s_error_banner = tui_rect_make(0,0,0,0);
    if (s_error_detail && error) {
        ls_btn_bar_raised_slot(sf,tui_rect_make(0,0,0,0),NULL,0,-1,LS_BTN_SLOT_QUICK);
        draw_error(sf, area, error); return;
    }
    ls_tile_t *tiles = s_tiles;
    const ls_app_t **apps = s_apps;
    const int n = build_tiles(tiles, apps, MAX_TILES);
    if (s_sel >= n) s_sel = n ? n - 1 : 0;

    const bool news = update_known();
#if LS_TUI_HAS_COMPACT
    s_desk = false;
    if (ls_dui_desk()) {
        ls_btn_bar_raised_slot(sf, tui_rect_make(0, 0, 0, 0), NULL, 0, -1, LS_BTN_SLOT_QUICK);
        desk_home(sf, area, tiles, n, news, error);
        return;
    }
#endif
    /* TOUCH KEYS: tall keys, the F-key legend only under a keyboard. */
    const bool tk = ls_tui_touchkeys_wide();
    const bool legends = ls_tui_is_wide() && (!tk || ls_tui_keyboard_mode());
    ls_btn_t groups[4];
    for (int i = 0; i < 4; i++) groups[i] = (ls_btn_t){GROUPS[i], legends?(const char *const[]){"F1","F2","F3","F4"}[i]:NULL, 0, s_group == i, false, news && !strcmp(GROUPS[i], "SYSTEM")};
    /* An open folder swaps the group bar for the way back out of it. */
    char count[16];
    if (s_folder >= 0) {
        snprintf(count, sizeof(count), ls_tr("%d APPS"), n);
        groups[0] = (ls_btn_t){"< BACK", legends ? "ESC" : NULL, 0, false, false, false};
        groups[1] = (ls_btn_t){FOLDERS[s_folder].name, count, 0, true, false, false};
    }
    const int nb = s_folder >= 0 ? 2 : 4;
    const int bar_h = ls_btn_raised_height(area, nb);
    /* Each group in its own colour; an open folder in its group's. */
    static const uint8_t HUES[4] = { TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA };
    const uint8_t folder_hues[2] = { 0, HUES[s_group] };
    ls_btn_bar_raised_hued(sf, tui_rect_make(area.x, area.y, area.w, bar_h), groups, nb, -1,
                           s_folder >= 0 ? folder_hues : HUES);
    tui_rect body=tui_rect_make(area.x,area.y+bar_h,area.w,area.h-bar_h-1);
    int status_w = 0;
    if (ls_tui_is_wide()) {
        const int smax = tk ? 46 : 34;
        status_w = body.w / 3; if (status_w > smax) status_w = smax;
        body.w -= status_w;
    }
    if (error) {
        s_error_banner = tui_rect_make(body.x, body.y, body.w, 3);
        tui_put_str(sf, s_error_banner, body.x + 1, body.y, ls_tr("SD app error: tap / E"), TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, s_error_banner, body.x + 1, body.y + 1, error,
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
        body.y += 3; body.h -= 3;
    }
    /* Preserve the icon, label and comfortable touch area on every tile. */
    int fit_cols = body.w / (LS_ICON_COLS + 5);
    int fit_rows = body.h / (LS_ICON_ROWS + 4);
    if (fit_cols < 1) fit_cols = 1;
    if (fit_rows < 1) fit_rows = 1;
    const int page_h = tk ? 7 : ls_tui_is_wide()?4:6;
    if (n > fit_cols * fit_rows || n > 24) {
        body.h -= page_h;
        fit_rows = body.h / (LS_ICON_ROWS + 4);
        if (fit_rows < 1) fit_rows = 1;
    }
    const int previous_capacity=s_page_tiles;
    s_page_tiles = fit_cols * fit_rows;
    if (s_page_tiles > 24) s_page_tiles = 24;
    if(previous_capacity!=s_page_tiles) s_tile_page=s_sel/s_page_tiles;
    const int pages = (n + PAGE_TILES - 1) / PAGE_TILES;
    if (s_tile_page >= pages) s_tile_page = 0;
    int first = s_tile_page * PAGE_TILES;
    int shown = n - first; if (shown > PAGE_TILES) shown = PAGE_TILES;
    if (s_sel < first || s_sel >= first + shown) s_sel = first;
    char paging[24];
    snprintf(paging,sizeof(paging),ls_tr("PAGE %d/%d"),pages?s_tile_page+1:1,pages?pages:1);
    ls_btn_t pager[]={
        {"< PREV",legends?"F5":NULL,0,false,pages<=1},
        {paging,pages<=1?"SINGLE PAGE":"APP PAGES",0,true,true},
        {"NEXT >",legends?"F6":NULL,0,false,pages<=1}};
    ls_btn_bar_raised_slot(sf,pages>1?tui_rect_make(area.x,area.y+area.h-page_h,area.w,page_h):tui_rect_make(0,0,0,0),pager,pages>1?3:0,-1,LS_BTN_SLOT_QUICK);
    if (status_w) {
        /* A camera hole on the left edge gets the text panel, which bends
           round it; a tile under it would lose its picture. */
        tui_rect hole;
        const bool hole_left = ls_tui_cutout(&hole) && hole.x == 0 &&
                               hole.y < body.y + body.h &&
                               hole.y + hole.h > body.y;
        tui_rect right = tui_rect_make(body.x + body.w, body.y, status_w, body.h);
        if (hole_left) {
            /* Mirrored, with the same two columns of air the tiles leave
               on the other side. */
            right = tui_rect_make(body.x, body.y, status_w - 2, body.h);
            body.x += status_w;
        }
        if (tk) draw_status_tk(sf, right);
        else draw_status(sf, right);
    }
    ls_tile_grid(sf, body, tiles + first, shown, s_sel - first);
    if (!shown) ls_panel_notice(sf, body, GROUPS[s_group], error ? "SD app rejected" : "No apps in this group", error ? "Tap error above for details" : "User apps load from the SD card");

}

/* A folder tile opens the folder; every other tile opens its app. */
static void open_tile(const ls_app_t *app, int more)
{
    if (more) { s_folder = folder_of(app->id); s_sel = s_tile_page = 0; return; }
    for (int i = 0; i < ls_app_count(); i++)
        if (ls_app_at(i) == app) { ls_app_open(i); break; }
}

static bool key(ls_tk_t k, char ch)
{
    if (s_error_detail) {
        if (k == LS_TK_UP && s_error_page > 0) s_error_page--;
        else if (k == LS_TK_DOWN && s_error_page + 1 < s_error_pages) s_error_page++;
        else if (k == LS_TK_ESC || k == LS_TK_ENTER) s_error_detail = false;
        return true;
    }
    if (s_group == 3 && k == LS_TK_CHAR && (ch == 'e' || ch == 'E') && ls_userapp_last_error()) {
        s_error_detail = true; s_error_page = 0; return true;
    }
    ls_tile_t *tiles = s_tiles;
    const ls_app_t **apps = s_apps;
    const int n = build_tiles(tiles, apps, MAX_TILES);
    int cols = 1, rows = 1;
    ls_tile_shape(&cols, &rows);
#if LS_TUI_HAS_COMPACT
    if (s_desk) cols = s_dcols;
#endif
    if (cols < 1) cols = 1;

    if (k>=LS_TK_F1 && k<=LS_TK_F4) {
        s_group=k-LS_TK_F1; s_tile_page=s_sel=0; s_folder=-1; return true;
    }
    if (k==LS_TK_ESC && s_folder>=0) {
        /* Back on the folder's own tile, where the operator left. */
        const char *lead=folder_id(s_folder);
        s_folder=-1; s_sel=0;
        const int m=build_tiles(tiles,apps,MAX_TILES);
        for(int i=0;i<m;i++) if(!strcmp(apps[i]->id,lead)) s_sel=i;
        s_tile_page=s_sel/PAGE_TILES; return true;
    }
    if (k==LS_TK_F5 || k==LS_TK_F6) {
        int pages=(n+PAGE_TILES-1)/PAGE_TILES;
        if(pages>1) s_tile_page=(s_tile_page+pages+(k==LS_TK_F5?-1:1))%pages;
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
        return true;
    case LS_TK_ENTER:
        if (s_sel < n) open_tile(apps[s_sel], tiles[s_sel].more);
        return true;
    case LS_TK_CHAR:
        /* Type the first letter of an app name to jump to it. Cheap, and it
           is the one keyboard idiom every launcher has. */
        for (int i = 0; i < n; i++) {
            const char a = tiles[i].name ? tiles[i].name[0] : 0;
            const char b = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
            if (a == b) { s_sel = i; s_tile_page = s_sel / PAGE_TILES; return true; }
        }
        return false;
    default:
        return false;
    }
}

/* A miss is a miss, and on this screen that matters twice over. */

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
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int c = ls_dui_hits_at(&s_dhits, col, row);
        if (c == HC_BACK) return key(LS_TK_ESC, 0);
        if (c == HC_PREV) return key(LS_TK_F5, 0);
        if (c == HC_NEXT) return key(LS_TK_F6, 0);
        if (row == s_dtab_y || row == s_dtab_y + 1)
            for (int g = 0; g < 4; g++)
                if (s_dtab_x[g] >= 0 && col >= s_dtab_x[g] && col < s_dtab_x[g] + s_dtab_w[g]) {
                    s_group = g; s_tile_page = s_sel = 0; return true;
                }
        for (int k = 0; k < s_dtile_n; k++) {
            if (!tui_rect_contains(s_dtile[k], col, row)) continue;
            const int n = build_tiles(s_tiles, s_apps, MAX_TILES);
            const int i = s_tile_page * PAGE_TILES + k;
            if (i < n) { s_sel = i; open_tile(s_apps[i], s_tiles[i].more); }
            return true;
        }
        return true;
    }
#endif
    const int group = ls_btn_hit(col, row);
    if (s_folder >= 0 && group >= 0) return group ? true : key(LS_TK_ESC, 0);
    if (group >= 0 && group < 4) { s_group = group; s_tile_page = s_sel = 0; return true; }
    const int page=ls_btn_hit_slot(col,row,LS_BTN_SLOT_QUICK);
    if(page>=0) {if(page==0)return key(LS_TK_F5,0);if(page==2)return key(LS_TK_F6,0);return true;}
    const int hit = ls_tile_hit(col, row);
    if (hit < 0) return true;
    const int i = hit + s_tile_page * PAGE_TILES;

    ls_tile_t *tiles = s_tiles;
    const ls_app_t **apps = s_apps;
    const int n = build_tiles(tiles, apps, MAX_TILES);
    if (i >= n) return true;

    s_sel = i;
    open_tile(apps[i], tiles[i].more);
    return true;
}

const ls_tui_screen_t ls_scr_home = {
    .diff_switch = true,
    .name = "HOME",
    .hint = "F1-F4 group  1-9 open  F5/F6 page  ESC back",
    .enter = NULL,
    .leave = NULL,
    .draw = draw,
    .key = key,
    .touch = touch,
};
