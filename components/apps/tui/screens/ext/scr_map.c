#include "../../../../lakeshark/core/ls_mem_plain.h"
#include "../../ls_cells.h"
#include "../../ls_tiles.h"
#include "../../ls_cartocore_map.h"
#include "ls_textpack.h"
#include "../../ls_key_face.h"
#include "ls_tz.h"
#ifdef LS_MAP_AUDIT
static size_t s_carto_audit_count;
static int s_carto_audit_bad,s_carto_low_masked;
#endif
/* MAP: vector tiles off the card, drawn in pixels the grid lends it, with
   the live picture over them: aircraft, mesh nodes, this receiver, and the
   markers and lines placed by hand. */

#include "../../ls_tui_screen.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "../../ls_app.h"
#include "../../ls_compass_live.h"
#include "../../ls_geo.h"
#include "../../ls_keyboard.h"
#include "../../ls_map.h"
#include "../../ls_maptiles.h"
#include "../../ls_route_live.h"
#include "../../ls_map_ink.h"
#include "../../ls_globe.h"
#include "../../ls_map_label_policy.h"
#include "../../ls_map_marks.h"
#include "../../ls_map_share.h"
#include "../../ls_map_share_ui.h"
#include "../../ls_rfmap.h"
#include <time.h>
#include "../../ls_motion.h"
#include "../../ls_map_motion.h"
#include "../../ls_notes.h"
#include "../../ls_notify.h"
#include "../../ls_picker.h"
#include "../../ls_quick.h"
#include "scr_sq_kit.h"
#include "../../ls_slide.h"
#include "../../ls_tray.h"
#include "../../ls_square_tune.h"
#include "../../ls_square_list.h"
#include "../../ls_theme.h"
#include "../../ls_tui.h"
#include "../../ls_tui_touch.h"
#include "../../ls_map_scale.h"
#include "../../../../../app-sdk/include/lap_map_pinch.h"
#include "../../ls_tui_ui.h"
#include "../../ls_rid.h"
#include "../../ls_rid_wifi.h"
#include "../../ls_wireless.h"
#pragma weak ls_wireless_rid_request
#ifndef ESP_PLATFORM
#pragma weak ls_rid_wifi_step
#pragma weak ls_rid_wifi_want
#endif
#include "ls_cold.h"
#include "../../ls_stroke.h"
#include "carto/style.h"
#include "carto/raster.h"
#include "core/settings.h"
#include "core/ls_map_view.h"
/* The nodes drawn on the map are the mesh's own peers. */
#include "esp_attr.h"
#include "ls_mesh.h"
#include "../../ls_extnodes.h"
#include <stdatomic.h>
#include "ls_nodes.h"
#include "../../ls_map_layer.h"
#include "../../ls_map_overlay.h"
#include "../../ls_mapkit.h"
#include "ls_gps.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/ais_store.h"
#include "../../experiments/rs41_store.h"
/* And the aircraft are ADS-B's own table - the one its list and radar
   read, not a copy of it. */
#include "apps/adsb/adsb_state.h"

#define MAP_DIR "/sdcard/maps"

static bool     s_opened;
static int s_notice_screen=-1;
static bool s_have_covered_view;
static double s_covered_lat,s_covered_lon;
static tui_rect s_map_cells;      /* the rectangle the grid lent us */
static tui_rect s_quick_rect;
static tui_rect s_pad_rect;
static tui_rect s_card_rect;
static int s_header_h;
/* The header row that names a map download, or -1; a tap opens TILES. */
static int s_dl_row = -1;
/* TILES (scr_tiles.c) answers this; builds without TILES download nothing. */
__attribute__((weak)) int ls_maps_activity(char lines[][64], float *fraction, int max)
{ (void)lines; (void)fraction; (void)max; return 0; }
static double pinch_scale=1;
static bool pinching;
static bool s_controls_hidden;
/* With the controls hidden, the one way back: a see-through chip in the
   map's bottom right corner. */
static tui_rect s_show_rect;
/* Set-up, archives, layers and leaving: run on a key or on entering MAP. */
LS_COLD_BEGIN
static bool s_desk_window;                 /* the last frame was drawn in a desk window */
static void controls_toggle(void)
{
    if (s_desk_window) return;             /* a desk window keeps its toolbar (F11 gives the map the screen) */
    s_controls_hidden = !s_controls_hidden;
    ls_tui_screen_set_bare(s_controls_hidden);
    ls_tui_invalidate();
}
static tui_rect s_controls_hit;
static EXT_RAM_BSS_ATTR struct {
    tui_rect area;
    bool enabled, open, moving, turning, list, settling, lit;
    int height, depth, page, focus, shift, pixels, finger;
    ls_tray_grid_t grid;
    int travel, release_pixels, release_travel;
    int64_t released;
} panel;

static void panel_set(bool open)
{
    if (panel.open!=open) ls_tui_touch_changed();
    panel.open = open;
    panel.depth=open?panel.height:0;
    panel.shift=0;
    panel.travel=0;
    panel.moving=panel.turning=panel.settling=false;
    panel.lit=open;
    panel.focus=-1;
    if (!open) panel.page=0;
}
/* The resting handle has one cell at the bottom. The moving tray covers
   the map, its legends and its cards at their existing coordinates. */
static int panel_foot(void) { return panel.enabled?1:0; }

static char     s_note[96];
static char     s_toast[64];
static int64_t  s_toast_us;
EXT_RAM_BSS_ATTR static ls_gps_state_t s_receiver;
static bool s_receiver_fresh;

/* Pan by a third of the frame, which is far enough to be worth the tap and
   short enough to keep your place. */
#define PAN_FRACTION 3

/* ------------------------------------------------------------- layers -- */

/* What is drawn over the tiles, one bit each, remembered in NVS. */
enum {
    L_AIR     = 1u << 0,
    L_TRAILS  = 1u << 1,
    L_BLOCKS  = 1u << 2,    /* two line data blocks; otherwise callsign only */
    L_NOLABEL = 1u << 3,    /* symbols only                                  */
    L_MESH    = 1u << 4,
    L_MARKS   = 1u << 5,
    L_RINGS   = 1u << 6,
    L_COVER   = 1u << 7,
    L_PLACES  = 1u << 8,
    L_LINKS   = 1u << 9,
    L_VECTORS = 1u << 10,
    L_APRS    = 1u << 11,
    L_ROUTE   = 1u << 12,
    L_AIS     = 1u << 13,
    L_SONDE   = 1u << 14,
    /* Off bits, so the overlays show on a map whose layers were saved before
       they existed: RF SURVEY's heat and the FOX HUNT bearings. */
    L_RF_HIDE  = 1u << 15,
    L_FOX_HIDE = 1u << 16,
    L_CLASSIC = 1u << 18,
    L_PHOTO = 3u << 19,
    L_DRONE_HIDE = 1u << 17,   /* DRONES' Remote ID positions */
};
#define LAYERS_DEFAULT (L_AIR | L_TRAILS | L_MESH | L_MARKS | L_RINGS | \
                        L_PLACES | L_LINKS | L_VECTORS | L_APRS | L_ROUTE | L_AIS | L_SONDE)

static uint32_t s_layers = LAYERS_DEFAULT;
static bool     s_layers_loaded;

/* A request ends when MAP closes. Never start capture from a saved style. */
#define MAP_RID_RX 0u  /* A command row has no persistent layer bit. */
static bool s_rid_rx;
static void map_rid_rx(bool on)
{
    if (on == s_rid_rx) return;
    if (ls_wireless_rid_request) ls_wireless_rid_request(on);
#ifndef ESP_PLATFORM
    if (ls_rid_wifi_want)
#endif
        ls_rid_wifi_want(on);
    s_rid_rx = on;
}
static bool layer(uint32_t bit) { return (s_layers & bit) != 0; }
/* What a LAYERS row shows: on, for the two that are stored as off bits. */
static bool layer_shown(uint32_t bit)
{
    if (bit == MAP_RID_RX) return s_rid_rx;
    return layer(bit) != ((bit & (L_RF_HIDE | L_FOX_HIDE | L_DRONE_HIDE)) != 0);
}

#define LAYER_BITS 0x001FFFFFu
/* Above the layers: where the map comes from (SOURCE) and how it is drawn
   (STYLE). Bit 23 marks a save in this layout; one without it is from before
   the source setting and takes the defaults. */
#define STYLE_V2 (1u << 23)
#define STYLE_CRISP (1u << 31) /* older saves default to smooth */
static bool s_crisp;
typedef enum { SRC_AUTO = 0, SRC_LOCAL, SRC_ONLINE, SRC__COUNT } map_source_t;
/* DETAILED is the newest and keeps the saved numbers of the others; STYLE
   lists it second (LOOK_ORDER). */
typedef enum { LOOK_LINES = 0, LOOK_FILLED, LOOK_BLOCKS, LOOK_DOTS, LOOK_DETAILED, LOOK__COUNT } map_look_t;
static map_source_t s_source;
static map_look_t s_look;
static int s_force_view = -1;     /* the simulator pins an engine for its tests */
static bool s_use_archive;        /* a .pmtiles file was opened by hand */
static void engine_update(void);
static bool world_source(void) { return s_force_view < 0 && s_source != SRC_LOCAL; }
/* 'carto frames' (the frame trace, near draw): what this frame did that the
   picture alone does not show. */
static bool s_mf_on;
static int s_mf_fill;       /* map cells the outlines stood in for */
static char s_mf_sw;        /* the engine changed: why (a letter), else 0 */
static bool s_mf_pan;       /* a finger moved the view */
static int s_mf_lc;         /* place names the engine handed over this frame */
static bool s_mf_held;      /* CartoCore repeated the frame on show (its worker was publishing) */
static int s_mf_off;        /* the last frame's off: a repeated frame is that far off too */
/* The card's engine holds the view's middle (engine_update, from the worker's
   list of catalogued cells and map files). */
static bool s_card_covers;
static bool cartocore_view(void);
/* Drawn as lines: the line look, and Detailed where the card has no
   detailed map and the world line map stands in for it. */
static bool look_lines(void) { return s_look == LOOK_LINES || (s_look == LOOK_DETAILED && !cartocore_view()); }
/* Zoomed out past z8, where the card's maps hold detail (cells and region
   files start there), MAP draws the world's outlines on the blue graticule
   and nothing else; the card's engine stays idle. It used to draw the card's
   dotted overview and paint the outlines over every frame that was not ready
   yet, so each zoom or pan flipped between the two (12-14), and a region
   file's own lowest zoom pulled a zoom out back to z8. ONLINE world tiles and
   a .pmtiles file opened by hand still draw at every zoom. */
#define MAP_DETAIL_Z 8
static bool outline_zoom(void)
{
    return s_force_view < 0 && s_source != SRC_ONLINE && !(s_use_archive && ls_map_archive()) &&
           ls_map_zoom() < MAP_DETAIL_Z;
}
static void palette_load(void);
static uint32_t style_bits(void);

static void layers_set(uint32_t bits)
{
    s_layers = bits & LAYER_BITS;
    settings_set_map_layers(s_layers | style_bits());
}

static void say(const char *text)
{
    snprintf(s_toast, sizeof(s_toast), "%s", text);
    s_toast_us = esp_timer_get_time();
}

/* --------------------------------------------------------------- quick -- */

static const ls_quick_t QUICK[] = {
    { .label = "ZOOM+", .min_rows=5, .max_columns=5, .kind = LS_QUICK_ACTION, .action = "map.zoom",
      .choices = (const char *const[]){ "1" }, .nchoices = 1, .key = '=' },
    { .label = "ZOOM-", .kind = LS_QUICK_ACTION, .action = "map.zoom",
      .choices = (const char *const[]){ "-1" }, .nchoices = 1, .key = '-' },
    { .label = "GO TO", .kind = LS_QUICK_ACTION, .action = "map.find", .key = 'f' },
    { .label = "ROUTE", .kind = LS_QUICK_ACTION, .action = "map.route", .key = 'u' },
    { .label = "OPTIONS", .kind = LS_QUICK_ACTION, .action = "map.route_options", .key = 'o' },
    { .label = "FOLLOW", .kind = LS_QUICK_ACTION, .action = "map.track", .key = 'g' },
    /* Two words a line where the box is narrow (min_rows), one line wide. */
    { .label = "GOTO GPS", .min_rows = 5, .kind = LS_QUICK_ACTION, .action = "map.gps", .key = 'p' },
    { .label = "MARK", .kind = LS_QUICK_ACTION, .action = "map.mark", .key = 'k' },
    { .label = "DRAW", .kind = LS_QUICK_ACTION, .action = "map.draw", .key = 'd' },
    { .label = "LAYERS", .kind = LS_QUICK_ACTION, .action = "map.layers", .key = 'l' },
    { .label = "SET HOME", .min_rows = 5, .kind = LS_QUICK_ACTION, .action = "map.home", .key = 'h' },
    { .label = "LOOK", .min_rows = 5, .kind = LS_QUICK_ACTION, .action = "map.view", .key = 'v' },
    { .label = "STYLE", .kind = LS_QUICK_ACTION, .action = "map.style", .key = 's' },
    { .label = "MEASURE", .kind = LS_QUICK_ACTION, .action = "map.context",
      .choices = (const char *const[]){ "y" }, .nchoices = 1, .key = 'y' },
    { .label = "REPLAY", .kind = LS_QUICK_ACTION, .action = "map.context",
      .choices = (const char *const[]){ "w" }, .nchoices = 1, .key = 'w' },
};
#define N_QUICK ((int)(sizeof(QUICK) / sizeof(QUICK[0])))

/* While a line is being drawn the row is about the line. */
static const ls_quick_t QUICK_DRAW[] = {
    { .label = "ADD POINT", .min_rows=5, .max_columns=5, .kind = LS_QUICK_ACTION, .action = "map.draw_add", .key = 'a' },
    { .label = "UNDO", .kind = LS_QUICK_ACTION, .action = "map.draw_undo", .key = 'u' },
    { .label = "FINISH", .kind = LS_QUICK_ACTION, .action = "map.draw_done", .key = 'o' },
    { .label = "CANCEL", .kind = LS_QUICK_ACTION, .action = "map.draw_cancel", .key = 'c' },
    { .label = "ZOOM+", .min_rows=5, .max_columns=5, .kind = LS_QUICK_ACTION, .action = "map.zoom",
      .choices = (const char *const[]){ "1" }, .nchoices = 1, .key = '=' },
    { .label = "ZOOM-", .kind = LS_QUICK_ACTION, .action = "map.zoom",
      .choices = (const char *const[]){ "-1" }, .nchoices = 1, .key = '-' },
};
#define N_QUICK_DRAW ((int)(sizeof(QUICK_DRAW) / sizeof(QUICK_DRAW[0])))

/* On the bar, by its key: one row upright and sideways, zoom being on the map
   itself. A desk's toolbar and the square's sheet have room for more. The rest
   are in OPTIONS, and every key works. */
static const char BAR[] = "gkywo", BAR_LONG[] = "=-fgpkywlo";

static const ls_quick_t *quick_table(int *n);

/* ---------------------------------------------------------------- entry -- */

/* Defined with the action it registers, further down; declared here because
   this is where it is called. */
static ls_act_status_t a_map_context(const ls_args_t *in,ls_val_t *out);

static void register_view_action(void);
static void rescan(void);
static void open_options(void);
static void open_style(void);
/* The OPTIONS row a list came from; -1 when a key on the map opened it. */
static int s_opt_at=-1;
static void options_again(void);
static void list_back(void) { if(s_opt_at>=0) ls_picker_back(options_again); }
static bool marks_notice(ls_notice_t *out);
static bool cartocore_view(void);

/* Likewise: the cell cache is defined with the pass that fills it, and
   leave() is the one place that gives it back. */
static void cells_free(void);

static bool s_have_archive;
EXT_RAM_BSS_ATTR static char s_archives[LS_PICKER_MAX][128];
static int s_archive_n;
static const char *s_file_error;

static int archive_order(const void *a, const void *b)
{
    return strcasecmp((const char *)a, (const char *)b);
}

static void pick_archive(int i)
{
    if (i < 0 || i >= s_archive_n) return;
    if(cartocore_view()) {
        s_file_error=ls_carto_map_select(s_archives[i])?NULL:"cannot open .ctile map";
        return;
    }
    if (!ls_map_open(s_archives[i])) {
        s_file_error = ls_map_open_error();
        return;
    }
    /* A file opened by hand is the map until SOURCE says otherwise. */
    s_source = SRC_LOCAL; s_use_archive = true;
    layers_set(s_layers);
    s_file_error = NULL;
    s_have_archive = true;

}

static ls_act_status_t a_map_files(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    if(cartocore_view()) {
        /* None back can mean the list was busy: the last list read stays. */
        const int n=(int)ls_carto_map_files(s_archives,LS_PICKER_MAX);
        if(n>0) s_archive_n=n;
        qsort(s_archives,s_archive_n,sizeof(s_archives[0]),archive_order);
        ls_picker_open("CTILE MAPS",pick_archive);
        for(int i=0;i<s_archive_n;i++) {
            const bool states=!strcmp(s_archives[i]+sizeof(MAP_DIR),"cells");
            ls_picker_add(states?"DOWNLOADED STATES":s_archives[i]+sizeof(MAP_DIR),states?"states":NULL);
        }
        list_back();
        if(!s_archive_n) ls_picker_empty_reason(LS_TEXT(t_scr_map_no_cached_ctile_list, "No cached .ctile list; reopen after map loads"));
        out->kind=LS_VAL_TEXT;out->s="choose a map";return LS_ACT_OK;
    }
    s_archive_n = 0;
    DIR *d = opendir(MAP_DIR);
    const struct dirent *e;
    if (d) {
        while ((e = readdir(d)) != NULL && s_archive_n < LS_PICKER_MAX) {
            const size_t n = strlen(e->d_name);
            const char *suffix=cartocore_view()?".ctile":".pmtiles";
            size_t ext=strlen(suffix);
            if (n<=ext || strcasecmp(e->d_name+n-ext,suffix)) continue;
            if (n + sizeof(MAP_DIR) + 1 > sizeof(s_archives[0])) continue;
            snprintf(s_archives[s_archive_n++], sizeof(s_archives[0]), "%s/%.*s", MAP_DIR, (int)n, e->d_name);
        }
        closedir(d);
    }
    qsort(s_archives, s_archive_n, sizeof(s_archives[0]), archive_order);
    ls_picker_open("SD MAPS", pick_archive);
    list_back();
    for (int i = 0; i < s_archive_n; i++) {
        const char *error = cartocore_view()?NULL:ls_map_check_archive(s_archives[i]);
        const char *current = ls_map_archive();
        ls_picker_add(s_archives[i] + sizeof(MAP_DIR), error ? "unsupported" :
            current && !strcmp(current, s_archives[i]) ? "current" : NULL);
    }
    if (!s_archive_n) ls_picker_empty_reason(cartocore_view()?"put .ctile files in SD /maps":"put .pmtiles files in SD /maps");
    out->kind = LS_VAL_TEXT;
    out->s = "choose a map";
    return LS_ACT_OK;
}

/* Where MAP opens. Nothing has placed it yet this boot (a node's MAP button):
   the view it was left at, else the saved home. Until 2026-11-14 it was the
   compiled place every boot, home or not.

   The mini maps (ADS-B, notes) borrow the same map and frame it their own
   way. That framing is not MAP's: coming back with nothing else having
   placed the map, MAP is where MAP was, and the mini map gets its zoom back
   when it is next drawn. A button that centres the map and opens MAP (FULL
   MAP, a note's place) still lands there, but only a view moved in MAP
   itself is kept across a restart. */
static double s_kept_lat, s_kept_lon;
static int s_kept_zoom = -1;
static int64_t s_kept_since;
static bool s_kept_fresh;
static struct { double lat, lon; int zoom; bool valid; } s_own;
static unsigned s_pv_serial;      /* ls_map_center_serial() as the last mini map frame left it */
static int s_pv_zoom = -1;        /* the mini map's zoom, while MAP has the map */
static bool s_pv_live, s_pv_back, s_pv_leaving;
static void view_enter(void)
{
    const bool borrowed = s_pv_serial && s_pv_serial == ls_map_center_serial();
    s_pv_back = s_pv_zoom >= 0;
    if (s_kept_zoom < 0) {
        double lat, lon; int zoom = borrowed ? 12 : ls_map_zoom();
        float hl = 0, ho = 0;
        const bool home = settings_get_home(&hl, &ho);
        uint64_t saved = 0;
        if (settings_get_map_view(&lat, &lon, &zoom)) saved = ls_map_view_pack(lat, lon, zoom);
        else zoom = borrowed ? 12 : ls_map_zoom();
        if ((!ls_map_placed() || borrowed) && ls_map_view_start(saved, home, hl, ho, &lat, &lon, &zoom)) {
            ls_map_center(lat, lon);
            ls_map_zoom_by(zoom - ls_map_zoom());
        }
    } else if (borrowed && s_own.valid) {
        ls_map_center(s_own.lat, s_own.lon);
        ls_map_zoom_by(s_own.zoom - ls_map_zoom());
    }
    /* What MAP opens on is not a view moved here: nothing to keep yet. Taken
       at the first frame, since a button may centre the map after opening it. */
    s_kept_zoom = 0; s_kept_fresh = true;
}
/* The view is kept once it has stood still three seconds, and on leaving. */
static void view_keep(bool now)
{
    double lat, lon; ls_map_get_center(&lat, &lon);
    const int zoom = ls_map_zoom();
    const int64_t t = esp_timer_get_time();
    if (s_kept_zoom < 0) return;
    if (s_kept_fresh) {
        if (now) return;
        s_kept_fresh = false; s_kept_lat = lat; s_kept_lon = lon; s_kept_zoom = zoom; s_kept_since = 0;
        return;
    }
    if (lat == s_kept_lat && lon == s_kept_lon && zoom == s_kept_zoom) { s_kept_since = 0; return; }
    if (!now) {
        static double held_lat, held_lon; static int held_zoom;
        if (!s_kept_since || lat != held_lat || lon != held_lon || zoom != held_zoom) {
            held_lat = lat; held_lon = lon; held_zoom = zoom; s_kept_since = t; return;
        }
        if (t - s_kept_since < 3000000) return;
    }
    s_kept_lat = lat; s_kept_lon = lon; s_kept_zoom = zoom; s_kept_since = 0;
    settings_set_map_view(lat, lon, zoom);
}

/* The saved layers and STYLE, once. The mini maps need them as much as MAP:
   loaded only on entering MAP, ADS-B's map drew the old picture engine
   (no CartoCore) until MAP had been opened once that boot. */
static void style_load(void)
{
    if (s_layers_loaded) return;
    s_layers_loaded = true;
    s_layers = settings_get_map_layers(LAYERS_DEFAULT) & LAYER_BITS;
#ifdef LS_MAP_AUDIT
    if(getenv("LSSIM_MAP_QUIET")) s_layers=L_PLACES|L_RF_HIDE|L_FOX_HIDE|L_DRONE_HIDE;
#endif
    palette_load();
}

bool ls_map_cartocore_style(void) { engine_update(); return cartocore_view(); }

static void drag_reset(void);
#if defined(LS_CARTOCORE_HOST) || CONFIG_LS_DEV_CONSOLE
static void ny_start(void);
#endif
static void enter(void)
{
    drag_reset();
    panel_set(false);
    ls_carto_map_scan_request();  /* the card may have new cells since */
    ls_overlay_want();
    view_enter();
#if defined(LS_CARTOCORE_HOST) || CONFIG_LS_DEV_CONSOLE
    ny_start();
#endif
    register_view_action();
    s_notice_screen=ls_tui_screen_current();
    ls_notify_add_probe(marks_notice);
    engine_update();
    if (!layer(L_CLASSIC) && !ls_tui_compact()) ls_tui_screen_set_bare(true);
    if(cartocore_view()) {
        ls_map_external_view(0,0);cells_free();s_have_archive=false;s_opened=false;s_file_error=NULL;
        return;
    }
    ls_marks_load();
    /* The archive is opened once and kept: pmtiles_open reads and parses the
       root directory, and doing that on every entry would stall the first
       frame of a screen somebody just tapped into. */
    if (!s_opened) {
        s_opened = true;
        rescan();
        return;
    }
    /* Nothing open means look again, every time this screen is entered: the
       card is usually put in after boot, and a screen that only ever looked
       once needed a reboot to notice. */
    if (!s_have_archive) rescan();
}

/* Look again. The card is usually inserted after boot, and a screen that
   only ever looked once would need a reboot to notice - which reads as the
   card not working. */
static void rescan(void)
{
    if(cartocore_view()) {
        ls_map_external_view(0,0);s_have_archive=false;s_opened=false;s_file_error=NULL;
        ls_carto_map_leave();return;
    }
    if (world_source()) {
        s_file_error = ls_map_world_request(s_source==SRC_ONLINE) ? NULL : ls_map_open_error();
        s_have_archive = ls_map_world();
        return;
    }
    s_file_error=ls_map_open_default()?NULL:ls_map_open_error();
    s_have_archive=!s_file_error || ls_map_archive()!=NULL;
}

static void picture_release(void);
static double merc_y(double lat);
static uint16_t *mixed;
static int mix_w,mix_h;
static unsigned photo_layer;
static void mix_drop(void)
{
    const ls_mapkit *kit=ls_kit();
    if(kit) kit->photo(0,0,0,0,0,0,0,NULL,NULL,0,0);
    ls_map_buffer_release(LS_MAP_MIX);
    mixed=NULL;
}
/* The vector frame stays immutable. Reuse the image layer and its serial
   only when there are actually card pixels for this view. */
static bool mix_photo(tui_rect area,const uint16_t *src,int w,int h,int tile,uint16_t ground,unsigned key)
{
    const ls_mapkit *kit=ls_kit();
    if(!photo_layer || !kit || !src || w<=0 || h<=0 || tile<=0) return false;
    if(!mixed || mix_w!=w || mix_h!=h) {
        uint16_t *p=ls_map_buffer(LS_MAP_MIX,(size_t)w*h*2);
        if(!p) return false;
        ls_map_buffer_return(mixed);mixed=p;mix_w=w;mix_h=h;
    }
    double lat,lon;ls_map_get_center(&lat,&lon);
    int z=ls_map_zoom();
    double world=ldexp(256.,z);
    unsigned serial=kit->photo(photo_layer,z,(lon+180)/360*world,merc_y(lat)*world,
                               256./(tile*pinch_scale),w,h,src,mixed,ground,key);
    if(!serial) return false;
    ls_tui_image(area,mixed,w,h,serial);
    return true;
}
static void leave(void)
{
    memset(&panel, 0, sizeof panel);
    map_rid_rx(false);
    s_controls_hidden = false;
    pinch_scale=1;pinching=false;scale_release();ls_carto_zoom_hint(0);
    ls_place_search_close();
    ls_globe_flat_release();
    picture_release();mix_drop();photo_layer=0;
#ifdef LS_MAP_AUDIT
    s_carto_audit_count=0;s_carto_audit_bad=0;s_carto_low_masked=0;
#endif
    ls_tui_release_layers();
    s_map_cells = tui_rect_make(0, -1, 0, 0);
    s_pad_rect = tui_rect_make(0, -1, 0, 0);
    s_card_rect = tui_rect_make(0, -1, 0, 0);
    cells_free();
    ls_carto_map_leave();
    /* The world tile store can be megabytes; the next app may need them. */
    ls_map_trim();
    if(ls_map_worker_active()) s_opened=false;
    if (s_pv_leaving) return;      /* a mini map's framing is neither kept nor MAP's */
    view_keep(true);
    ls_map_get_center(&s_own.lat, &s_own.lon); s_own.zoom = ls_map_zoom(); s_own.valid = true;
}

LS_COLD_END

/* --------------------------------------------------------------- draw --- */

/* TILES answers which regions are on the card (a TUI colour, 0 for none). */
__attribute__((weak)) uint8_t ls_maps_region_fill(const char *code, void *ctx)
{ (void)code; (void)ctx; return 0; }

static void draw_placeholder(tui_surface *sf, tui_rect area, const char *why)
{
    const uint8_t dim = LS_ATTR_DIM;
    ls_panel_box(sf, area, "MAP", TUI_CYAN);
    tui_put_str(sf, area, area.x + 2, area.y + 2, why, dim);
    if(!cartocore_view() || !strcmp(why,"No map installed"))
        tui_put_str(sf, area, area.x + 2, area.y + 4,
                cartocore_view()?"Download a region in TILES > SEARCH":"put a .pmtiles archive at " MAP_DIR, dim);
}

/* Sub-pixels per cell, and why they are not the same in both axes. */

/* Picture pixels per text cell. CartoCore's text views put one braille dot
   (2x4 a cell) on one world pixel; its picture view draws six across a cell,
   twice FIELD's three, and as many down as keeps the pixels square. */
static bool cartocore_view(void);
static bool cc_picture(void);
/* Share the view choice across projection, drawing and input. */
static __attribute__((noinline)) int sub_x(void)
{
    return cc_picture() ? 6 : cartocore_view() ? 2 : 3;
}

static int sub_y(void)
{
    if(cartocore_view() && !cc_picture()) return 4;
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw < 1) cw = 10;
    int sy = (sub_x() * ch + cw / 2) / cw;
    if (sy < 3) sy = 3;
    if (sy > (cc_picture() ? 16 : 8)) sy = cc_picture() ? 16 : 8;
    return sy;
}

/* Where the card has no tiles: the world's outlines flat on a graticule,
   the regions on the card picked out in colour, so a pan or a zoom out finds
   the way to them. Panning, zoom and tap-to-centre keep working over it. */
/* The chip to the nearest region on the card; a tap goes there. */
static tui_rect s_near_rect;
static float s_near_lat, s_near_lon;
/* World pixels (256 a tile) a cell covers: CartoCore draws 256-pixel tiles
   sub_x() across a cell; FIELD scales its tiles to the font instead. */
static void flat_scale(double *ppx, double *ppy)
{
    const double k = cartocore_view() ? 1.0 : 256.0 / (ls_map_tile_px() > 0 ? ls_map_tile_px() : 256);
    *ppx = sub_x() * k; *ppy = sub_y() * k;
}
/* Off the card's maps under a CartoCore style: the way to the nearest cell
   or map file it holds, anywhere in the world, or that it holds none. The
   outlines' own chip names US states only, and the text styles said nothing
   at all over bare ground. A tap on the chip goes there. */
static bool near_chip(tui_surface *sf, tui_rect body, int y)
{
    static double at_lat, at_lon, to_lat, to_lon; static int found = -1;
    double lat, lon; ls_map_get_center(&lat, &lon);
    static unsigned scanned;
    unsigned serial=ls_carto_map_scan_serial();
    if (serial!=scanned) { found=-1;scanned=serial; }
    if (found < 0 || lat != at_lat || lon != at_lon) {
        double la = 0, lo = 0;
        const int r = ls_carto_map_nearest(lat, lon, &la, &lo);
        if (r >= 0) { found = r; at_lat = lat; at_lon = lon; to_lat = la; to_lon = lo; }
    }
    if (found < 0 || found == 2) return false;
    char b[48];
    if (!found) snprintf(b, sizeof(b), " NO MAP ON CARD: GET ONE IN TILES ");
    else {
        static const char *const DIR[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
        const double dy = (to_lat - lat) * 69.0, dx = (fmod(to_lon - lon + 540.0, 360.0) - 180.0) * 69.0 * cos(lat * M_PI / 180.0);
        snprintf(b, sizeof(b), " NO MAP HERE: GO TO MAP %.0f mi %s > ", sqrt(dx * dx + dy * dy), DIR[(int)lrint(atan2(dx, dy) / (M_PI / 4)) & 7]);
        s_near_rect = tui_rect_make(body.x, y, (int)strlen(b), 1); s_near_lat = (float)to_lat; s_near_lon = (float)to_lon;
    }
    tui_put_str(sf, body, body.x, y, b, TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT));
    return true;
}

/* 'carto trace': a part of the MAP frame's picture step long enough to be seen */
static void sub_mark(const char *what, int64_t since)
{
    const int64_t u = esp_timer_get_time() - since;
    if (u > 15000) ls_map_trace(what, (int32_t)(u / 1000), 0);
}
/* The square glass: the colours' names in their colours, and only the ones
   there are; no plates over the coast. */
static bool flat_words(tui_surface *sf, tui_rect body, int y, double lat, double lon)
{
    char code[8]; float la, lo; bool inside = false;
    const bool some = ls_globe_nearest(lat, lon, ls_maps_region_fill, NULL, code, &la, &lo, &inside);
    int x = body.x;
    if (some) {
        tui_put_str(sf, body, x, y, "ON CARD", TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, body, x + 9, y, "PART", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        x += 15;
    } else {
        double a0, o0;
        const int on = ls_carto_map_nearest(lat, lon, &a0, &o0);      /* 0 the card has none, 1 elsewhere, below 0 not read yet */
        tui_put_str(sf, body, x, y, on > 0 ? "NO MAP OF THIS PLACE" : on < 0 ? "READING THE CARD" : "NO MAPS ON THE CARD", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
    if (outline_zoom()) return true;
    if (some && inside) tui_put_str(sf, body, x, y, "NOT THIS PART", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    else if (some) {
        static const char *const DIR[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
        const double dy = (la - lat) * 69.0, dx = (fmod(lo - lon + 540.0, 360.0) - 180.0) * 69.0 * cos(lat * M_PI / 180.0);
        char b[32]; snprintf(b, sizeof(b), "GO TO %s %.0f mi %s", strncmp(code, "US-", 3) ? code : code + 3, sqrt(dx * dx + dy * dy), DIR[(int)lrint(atan2(dx, dy) / (M_PI / 4)) & 7]);
        s_near_rect = tui_rect_make(x, y - 1, (int)strlen(b), 2); s_near_lat = la; s_near_lon = lo;
        tui_put_str(sf, body, x, y, b, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
    return true;
}
/* opening: the map is still loading its first frame, so the outlines stand in
   for it and nothing claims the card has no tiles here. */
static bool map_flat(tui_surface *sf, tui_rect body, bool opening)
{
    double lat, lon, ppx, ppy; ls_map_get_center(&lat, &lon); flat_scale(&ppx, &ppy);
    int64_t tf = esp_timer_get_time();
    /* Shifted outlines while it pans; a zoom with nothing to shift draws in
       full, except while the map is still opening: the first frame of MAP
       held the UI 400 ms for outlines the picture replaces a moment later.
       "opening map" stands in until the view has been still 250 ms. */
    if (!ls_globe_flat_lazy(sf, body, lat, lon, ls_map_zoom(), ppx, ppy, !opening, ls_maps_region_fill, NULL) &&
        (opening || !ls_globe_flat(sf, body, lat, lon, ls_map_zoom(), ppx, ppy, ls_maps_region_fill, NULL))) return false;
    sub_mark("flat outlines", tf); tf = esp_timer_get_time();
    const int y = body.y + body.h - 1 - panel_foot();
    if (opening) return true;
    /* Zoomed out the outlines are the map, not a stand-in for a missing one:
       only the key to the colours, and the card's maps return at z8. */
    if (ls_tui_is_square()) return flat_words(sf, body, y, lat, lon);
    const int k = outline_zoom() ? 0 : 16;
    if (k) tui_put_str(sf, body, body.x, y, " NO TILES HERE ", TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
    tui_put_str(sf, body, body.x + k, y, " ON CARD ", TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT));
    tui_put_str(sf, body, body.x + k + 10, y, " PART ", TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    if (outline_zoom()) return true;
    /* how far, and which way, to the nearest map on the card */
    if (cartocore_view()) { near_chip(sf, body, y - 1); return true; }
    char code[8]; float nla, nlo; bool inside = false;
    const bool near_ok = ls_globe_nearest(lat, lon, ls_maps_region_fill, NULL, code, &nla, &nlo, &inside);
    sub_mark("flat nearest", tf);
    if (near_ok && inside) {
        /* in a region on the card, on a part of it the card has no tiles for */
        char b[48]; snprintf(b, sizeof(b), " %s: NOT DOWNLOADED HERE ", strncmp(code, "US-", 3) ? code : code + 3);
        tui_put_str(sf, body, body.x, y - 1, b, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    } else if (ls_globe_nearest(lat, lon, ls_maps_region_fill, NULL, code, &nla, &nlo, NULL)) {
        static const char *const DIR[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
        const double dy = (nla - lat) * 69.0, dx = (fmod(nlo - lon + 540.0, 360.0) - 180.0) * 69.0 * cos(lat * M_PI / 180.0);
        const int o = (int)lrint(atan2(dx, dy) / (M_PI / 4)) & 7;
        char b[48]; snprintf(b, sizeof(b), " GO TO %s  %.0f mi %s > ", strncmp(code, "US-", 3) ? code : code + 3, sqrt(dx * dx + dy * dy), DIR[o]);
        s_near_rect = tui_rect_make(body.x, y - 1, (int)strlen(b), 1); s_near_lat = nla; s_near_lon = nlo;
        tui_put_str(sf, body, body.x, y - 1, b, TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT));
    }
    return true;
}

/* The palette a class is drawn in. Water reads as water, parks as green,
   roads as the brightest thing on the screen because they are what the eye
   follows, and buildings as the dim grey that everything structural in this
   interface uses. */
static uint8_t ink_attr(ls_map_ink_t k)
{
    switch (k) {
    case LS_MAP_WATER:    return TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK);
    case LS_MAP_PARK:     return TUI_ATTR(TUI_GREEN, TUI_BLACK);
    case LS_MAP_BUILDING: return TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK);
    case LS_MAP_ROAD:     return TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    default:              return TUI_ATTR(TUI_BLACK, TUI_BLACK);
    }
}

typedef enum { MAP_VIEW_FIELD = 0, MAP_VIEW_COLOUR, MAP_VIEW_MONO, MAP_VIEW_CC_SMOOTH, MAP_VIEW_CC_BRAILLE,
               MAP_VIEW_CC_PICTURE, MAP_VIEW__COUNT } map_view_t;
static map_view_t s_view;
static bool cartocore_view(void) { return s_view>=MAP_VIEW_CC_SMOOTH; }
static bool cc_picture(void) { return s_view==MAP_VIEW_CC_PICTURE; }

static const char *const LOOK_NAME[LOOK__COUNT] = { "lines", "filled", "blocks", "dots", "detailed" };
static const uint8_t LOOK_ORDER[LOOK__COUNT] = { LOOK_LINES, LOOK_DETAILED, LOOK_FILLED, LOOK_BLOCKS, LOOK_DOTS };
static const char *const LOOK_WHAT[LOOK__COUNT] = {
    "roads, borders, coast as lines", "water, parks, buildings filled",
    "coloured blocks of text cells", "outlines drawn in characters",
    "full colour atlas from card maps" };
/* The LOOK key's word for each look: lines is the simple one. */
static const char *const LOOK_WORD[LOOK__COUNT] = { "SIMPLE", "FILLED", "BLOCKS", "DOTS", "DETAILED" };
static const char *look_word(map_look_t l) { return l < LOOK__COUNT ? LOOK_WORD[l] : "?"; }
/* What the picture is made from right now, for the header. */

/* The map's colours. Each names what every class libcarto draws becomes,
   whether water and parks are filled or only outlined, which roads are
   worth drawing at all, and the one colour, if any, that everything over
   the map is drawn in. The vector palettes are the look of a classic radar
   terminal: black, the coast and the water as thin lines, major roads only. */
typedef struct {
    const char *name, *what;
    carto_rgb ground, water, park, building, road_lo, road_hi, major, edge;
    uint8_t   fill;           /* PF_* */
    uint8_t   road_min;       /* roads below this priority are not drawn */
    uint8_t   tint;           /* 0, or the TUI colour everything over the map takes */
} map_palette_t;

enum { PF_WATER = 1, PF_PARK = 2, PF_BUILDING = 4, PF_EDGE_WATER = 8, PF_EDGE_PARK = 16 };

#include "../../ls_map_colours.h"
#define RGB_COMPONENTS(r, g, b) { r, g, b }
static const map_palette_t PALETTES[] = {
    { "NIGHT", "dark ground, full colour",
      LS_MAP_NIGHT(RGB_COMPONENTS), {0, 0, 0}, PF_WATER | PF_PARK | PF_BUILDING, 1, 0 },
    { "PAPER", "a light chart for the sun",
      LS_MAP_PAPER(RGB_COMPONENTS), {0, 0, 0}, PF_WATER | PF_PARK | PF_BUILDING, 1, 0 },
    { "RED", "night vision: nothing but red",
      {0, 0, 0}, {48, 0, 0}, {24, 0, 0}, {34, 4, 4}, {70, 10, 10}, {170, 25, 20},
      {235, 45, 30}, {0, 0, 0}, PF_WATER | PF_PARK | PF_BUILDING, 1, TUI_RED },
    { "GREEN", "green phosphor",
      {0, 6, 0}, {0, 44, 14}, {0, 24, 6}, {8, 30, 10}, {20, 80, 30}, {60, 170, 70},
      {130, 255, 130}, {0, 0, 0}, PF_WATER | PF_PARK | PF_BUILDING, 1, TUI_GREEN },
    { "AMBER", "amber terminal",
      {8, 4, 0}, {54, 28, 0}, {28, 14, 0}, {40, 22, 4}, {90, 50, 0}, {190, 110, 10},
      {255, 175, 45}, {0, 0, 0}, PF_WATER | PF_PARK | PF_BUILDING, 1, TUI_YELLOW },
    { "BLUE", "cold blue",
      {0, 4, 12}, {10, 40, 82}, {6, 22, 36}, {20, 30, 45}, {40, 70, 110}, {90, 150, 210},
      {170, 220, 255}, {0, 0, 0}, PF_WATER | PF_PARK | PF_BUILDING, 1, TUI_CYAN },
    /* The two scopes keep the map well under the targets: dim outlines,
       main roads only, so an aircraft is the brightest thing on the glass. */
    { "VECTOR", "radar terminal: outlines, full colour targets",
      {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {34, 42, 46}, {58, 72, 78},
      {90, 104, 112}, {28, 64, 88}, PF_EDGE_WATER, 7, 0 },
    { "SCOPE", "radar scope: green outlines, green targets",
      {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 40, 16}, {0, 62, 24},
      {0, 105, 40}, {0, 66, 26}, PF_EDGE_WATER, 7, TUI_GREEN },
};
#undef RGB_COMPONENTS
#define N_PALETTES ((int)(sizeof(PALETTES) / sizeof(PALETTES[0])))
enum { PAL_NIGHT = 0, PAL_PAPER = 1, PAL_RED = 2, PAL_VECTOR = 6 };

/* The STYLE colour choice, as saved: 0 and 6 follow the TUI theme (with
   NIGHT's fills, or VECTOR's outlines), the others name a palette. Before
   2.10 made the theme the map's colours 0 and 6 were NIGHT and VECTOR, so
   those two are 8 and 9 now, and every saved choice keeps its meaning. */
enum { STYLE_THEME = 0, STYLE_THEME_OUTLINES = 6, STYLE_NIGHT = 8, STYLE_VECTOR = 9, STYLE__COUNT = 10 };
static int s_palette;

/* The palette a style names, or -1 when the TUI theme gives the colours. */
static int style_palette(int style)
{
    if (style == STYLE_NIGHT) return PAL_NIGHT;
    if (style == STYLE_VECTOR) return PAL_VECTOR;
    if (style > 0 && style < N_PALETTES && style != STYLE_THEME_OUTLINES) return style;
    return -1;
}
static int palette_style(int pal) { return pal == PAL_NIGHT ? STYLE_NIGHT : pal == PAL_VECTOR ? STYLE_VECTOR : pal; }
/* The palette in use now: NIGHT in the sun is PAPER. */
static int palette_own(void)
{
    const int own = style_palette(s_palette);
    return own == PAL_NIGHT && ls_tui_daylight() ? PAL_PAPER : own;
}

/* With the theme, class colours derive from every active TUI theme,
 * including Daylight, and the style only sets fills and road filtering.
 * A palette chosen in STYLE has its own colours and overlay tint. */
static bool s_basemap_busy, s_map_crowded;
static int s_palette_key;
static uint16_t s_map_colours[16];
/* The CartoCore views' own ramp. Their sixteen inks carry meaning the field
   ramp folds away (yellow highways, a lit-slope green, river blue against
   open-water blue), and land has to read as land: forest a clear green,
   water a clear blue, both still well under the overlay colours. */
static uint16_t s_cc_colours[16];
/* Only rebuilt on a palette change. Sharing the arithmetic keeps the
   theme ramps from expanding into dozens of RGB conversions in flash. */
static __attribute__((noinline)) carto_rgb rgb565(uint16_t c) {
    return (carto_rgb){((c>>11)&31)*255/31,((c>>5)&63)*255/63,(c&31)*255/31};
}
static __attribute__((noinline)) carto_rgb rgb_mix(carto_rgb a,carto_rgb b,int n,int d) {
    return (carto_rgb){a.r+(b.r-a.r)*n/d,a.g+(b.g-a.g)*n/d,a.b+(b.b-a.b)*n/d};
}

static __attribute__((noinline)) uint16_t ramp_ink(carto_rgb ground, uint16_t colour, int n, int keep)
{
    carto_rgb ink=rgb_mix(ground,rgb565(colour),n,16);
    return carto_rgb565(rgb_mix(ground,ink,keep,4));
}

/* The line look's inks, one per class, each set by its contrast on the
   ground rather than by a fixed share of the ink, so a dim theme's roads do
   not sink into its ground: the ATC video map, minor roads faint but there,
   main roads bright, water outlined in its own shade, names brightest. */
enum { LI_SERVICE, LI_MINOR, LI_SECONDARY, LI_MAJOR, LI_MOTORWAY, LI_BORDER, LI_WATER, LI_RAIL, LI__COUNT };
/* Contrast on the ground x10 (WCAG ratio): the bright tier, and the dim one
   for night vision and the radar scopes (dim, never gone). */
static const uint8_t LI_RATIO[2][LI__COUNT] = {
    { 26, 34, 50, 80, 110, 30, 36, 28 },
    { 19, 23, 31, 44, 58, 20, 25, 19 },
};
static carto_rgb s_line[LI__COUNT];
static float lum1(int v) { const float x = v / 255.0f; return x * x * (0.7f + 0.3f * x); }
static float lum(carto_rgb c) { return 0.2126f * lum1(c.r) + 0.7152f * lum1(c.g) + 0.0722f * lum1(c.b); }
static float contrast(carto_rgb a, carto_rgb b)
{
    const float x = lum(a) + 0.05f, y = lum(b) + 0.05f;
    return x > y ? x / y : y / x;
}
/* The first colour on the way from the ground to the ink, and on past the
   ink to white (black on a light ground) when the ink is too faint, that
   stands `ratio` off the ground. Every class comes off one ink: one hue. */
static carto_rgb ink_at(carto_rgb ground, carto_rgb ink, float ratio)
{
    const carto_rgb far = lum(ground) < 0.2f ? (carto_rgb){255, 255, 255} : (carto_rgb){0, 0, 0};
    int lo = 0, hi = 512;
    while (lo < hi) {
        const int t = (lo + hi) / 2;
        const carto_rgb c = t <= 256 ? rgb_mix(ground, ink, t, 256) : rgb_mix(ink, far, t - 256, 256);
        if (contrast(c, ground) >= ratio) hi = t; else lo = t + 1;
    }
    return lo <= 256 ? rgb_mix(ground, ink, lo, 256) : rgb_mix(ink, far, lo - 256, 256);
}
static void line_inks(carto_rgb ground, carto_rgb ink, carto_rgb wet, carto_rgb label, bool dim, bool busy)
{
    const float names = contrast(label, ground) * 0.7f;   /* names stay the brightest */
    for (int i = 0; i < LI__COUNT; i++) {
        float r = LI_RATIO[dim][i] / 10.0f;
        if (busy) r = 1.0f + (r - 1.0f) * 0.85f;           /* live overlays: a step back */
        if (r > names) r = names;
        s_line[i] = ink_at(ground, i == LI_WATER ? wet : ink, r);
    }
}
static const map_palette_t *palette(void)
{
    static map_palette_t p;
    static const ls_tui_theme_t *previous;
    static int key=-1;
    const ls_tui_theme_t *t=ls_tui_active_theme();
    const int own=palette_own();
    const int next=(own+1)*2+(look_lines()?40:0)+(s_basemap_busy?1:0);
    if(previous==t && key==next) return &p;
    previous=t;key=next;s_palette_key++;
    if(own>=0) p=PALETTES[own];
    else {
        p=PALETTES[PAL_NIGHT];
        p.name=t->name;p.tint=0;
        carto_rgb ground=rgb565(t->palette[0]), blue=rgb565(t->palette[TUI_BLUE]);
        carto_rgb green=rgb565(t->palette[TUI_GREEN]), white=rgb565(t->palette[TUI_WHITE]);
        p.ground=rgb_mix(ground,blue,1,16);
        p.water=rgb_mix(p.ground,blue,5,8);
        p.park=rgb_mix(p.ground,green,2,8);
        p.building=rgb_mix(p.ground,white,2,8);
        p.road_lo=rgb_mix(p.ground,white,3,8);
        p.road_hi=rgb_mix(p.ground,white,6,8);
        p.major=rgb_mix(p.ground,white,7,8);
        p.edge=p.water;
    }
    if(look_lines()) {
        /* One ink on the ground, like a radar terminal's video map: roads by
           weight and brightness, coast and water as outlines, nothing filled.
           The colours are the palette's or the theme's; the look is not. */
        const carto_rgb label=rgb565(t->palette[TUI_WHITE|TUI_BRIGHT]);
        const carto_rgb ink=own>=0?p.major:label;
        /* Water's own shade: the palette's water, or the theme's blue, which in
           the one-colour themes is still their colour. */
        const carto_rgb wet=rgb_mix(own<0?rgb565(t->palette[TUI_BLUE|TUI_BRIGHT]):(p.fill&PF_WATER)?p.water:p.edge,ink,1,3);
        const bool dim=own<0?t==&ls_theme_night:(own==PAL_RED||own>=PAL_VECTOR);   /* Night, RED, the scopes */
        line_inks(p.ground,ink,wet,label,dim,s_basemap_busy);
        p.fill=PF_EDGE_WATER;p.road_min=1;
        p.water=p.park=p.building=p.ground;
        p.edge=s_line[LI_WATER];
        p.road_lo=s_line[LI_SERVICE];p.road_hi=s_line[LI_SECONDARY];
        p.major=s_line[LI_MAJOR];
        if(own<0) p.tint=0;
    }
    if(s_basemap_busy && !look_lines()) {
        p.water=rgb_mix(p.ground,p.water,3,4);p.park=rgb_mix(p.ground,p.park,3,4);
        p.building=rgb_mix(p.ground,p.building,3,4);
        p.road_lo=rgb_mix(p.ground,p.road_lo,3,4);p.road_hi=rgb_mix(p.ground,p.road_hi,3,4);
        p.major=rgb_mix(p.ground,p.major,3,4);
    }
    for(int i=0;i<16;i++) s_map_colours[i]=carto_rgb565(p.ground);
    s_map_colours[2]=s_map_colours[10]=carto_rgb565(p.park);
    s_map_colours[4]=s_map_colours[12]=carto_rgb565(p.water);
    s_map_colours[6]=s_map_colours[14]=carto_rgb565(p.water);
    s_map_colours[8]=carto_rgb565(p.building);
    s_map_colours[7]=carto_rgb565(p.road_lo);
    s_map_colours[15]=carto_rgb565(p.road_hi);
    s_map_colours[3]=s_map_colours[11]=carto_rgb565(p.major);
    s_map_colours[5]=s_map_colours[13]=carto_rgb565(p.building);
    s_map_colours[1]=s_map_colours[9]=carto_rgb565(p.building);
    if(own>=0) {
        /* A palette's own inks in the same places, its fill rules kept: an
           outline palette leaves water and parks as ground, its rivers in
           the edge colour, and draws main roads only. */
        const uint16_t g=carto_rgb565(p.ground);
        const bool water=p.fill&PF_WATER, park=p.fill&PF_PARK, building=p.fill&PF_BUILDING, minor=p.road_min<=1;
        for(int i=0;i<16;i++) s_cc_colours[i]=g;
        s_cc_colours[2]=park?carto_rgb565(p.park):g;
        s_cc_colours[10]=park?carto_rgb565(rgb_mix(p.park,p.road_hi,1,4)):g;
        s_cc_colours[4]=s_cc_colours[6]=water?carto_rgb565(p.water):g;
        s_cc_colours[12]=s_cc_colours[14]=carto_rgb565(water?rgb_mix(p.water,p.road_hi,1,4):p.edge);
        s_cc_colours[8]=minor?carto_rgb565(p.road_lo):g;
        s_cc_colours[7]=s_cc_colours[15]=minor?carto_rgb565(p.road_hi):g;
        s_cc_colours[3]=s_cc_colours[11]=carto_rgb565(p.major);
        s_cc_colours[5]=s_cc_colours[13]=carto_rgb565(minor?p.road_lo:p.edge);
        s_cc_colours[1]=s_cc_colours[9]=building?carto_rgb565(p.building):g;
    } else {
        const uint16_t *tp=t->palette;
        const int keep=s_basemap_busy?3:4;   /* of 4: overlays present dim it */
        for(int i=0;i<16;i++) s_cc_colours[i]=carto_rgb565(p.ground);
        s_cc_colours[2]=ramp_ink(p.ground,tp[TUI_GREEN],9,keep);              /* forest, park       */
        s_cc_colours[10]=ramp_ink(p.ground,tp[TUI_GREEN|TUI_BRIGHT],13,keep); /* lit slopes         */
        s_cc_colours[4]=s_cc_colours[6]=ramp_ink(p.ground,tp[TUI_BLUE],10,keep);           /* water */
        s_cc_colours[12]=s_cc_colours[14]=ramp_ink(p.ground,tp[TUI_BLUE|TUI_BRIGHT],14,keep); /* rivers, shores */
        s_cc_colours[8]=ramp_ink(p.ground,tp[TUI_WHITE],7,keep);              /* local roads        */
        s_cc_colours[7]=ramp_ink(p.ground,tp[TUI_WHITE],12,keep);             /* secondary roads    */
        s_cc_colours[15]=ramp_ink(p.ground,tp[TUI_WHITE|TUI_BRIGHT],14,keep);
        s_cc_colours[3]=ramp_ink(p.ground,tp[TUI_YELLOW],12,keep);            /* highways           */
        s_cc_colours[11]=ramp_ink(p.ground,tp[TUI_YELLOW|TUI_BRIGHT],14,keep);/* motorways, names   */
        s_cc_colours[5]=s_cc_colours[13]=ramp_ink(p.ground,tp[TUI_MAGENTA],9,keep); /* rail, borders */
        s_cc_colours[1]=s_cc_colours[9]=ramp_ink(p.ground,tp[TUI_RED],9,keep);
    }
    return &p;
}
/* Warm accent is reserved for data strokes; basemap roads use neutral ink.
 * In monochrome themes its lightness still clears the muted class range. */
static uint8_t radar_attr(void) { return TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK); }

static void glass(tui_surface *sf, tui_rect clip, int x, int y, char ch, uint8_t attr)
{
    ls_tui_put_glass(sf, clip, x, y, ch, ls_ink_tinted(attr));
}

/* LOOK: the three ways of drawing a tap apart, DETAILED (the atlas where the
   card has it), DOTS (outlines in characters), SIMPLE (lines). STYLE keeps
   every look; from FILLED or BLOCKS a tap comes back to DETAILED. Saved the
   way STYLE saves it. */
static const uint8_t LOOK_CYCLE[3] = { LOOK_DETAILED, LOOK_DOTS, LOOK_LINES };
static ls_act_status_t a_map_view(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    int at = 0;
    while (at < 3 && LOOK_CYCLE[at] != s_look) at++;
    s_look = (map_look_t)LOOK_CYCLE[at < 3 ? (at + 1) % 3 : 0];
    layers_set(s_layers);
    engine_update();
    static char said[64];
    snprintf(said, sizeof(said), "%s: %s", look_word(s_look), LOOK_WHAT[s_look]);
    say(said);
    out->kind = LS_VAL_TEXT;
    out->s = said;
    return LS_ACT_OK;
}

/* The cells the picture became, kept until the picture changes. */

#define CELL_COLS_MAX 160

static char    *s_cc_glyph;        /* 0 means "nothing here, leave it black" */
static uint8_t *s_cc_attr;
static int      s_cc_w, s_cc_h;
static uint32_t s_cc_serial;
static int      s_cc_view = -1;
static bool     s_cc_valid;
static uint32_t s_cells_us;        /* what the last rebuild cost */
static uint16_t *s_field_pixels;
static int s_field_w, s_field_h;
static uint32_t s_field_serial;
static bool s_field_valid;

EXT_RAM_BSS_ATTR static uint8_t s_acc[CELL_COLS_MAX * 4];
EXT_RAM_BSS_ATTR static uint8_t s_ink[CELL_COLS_MAX * 4];
static EXT_RAM_BSS_ATTR uint8_t s_prev[CELL_COLS_MAX * 3];

EXT_RAM_BSS_ATTR static uint8_t s_cur[CELL_COLS_MAX * 3];

/* The one ink mono draws in. White because the point of a single-colour
   mode is contrast; the Flipper's orange is its screen, not its design. */
#define MONO_ATTR TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)

static bool cells_fit(int w, int h)
{
    if (w <= 0 || h <= 0) return false;
    if (s_cc_glyph && s_cc_w == w && s_cc_h == h) return true;

    const size_t need=(size_t)w*h;
    char *pair=ls_map_buffer(LS_MAP_CELLS,2*need);
    if(!pair) return false;
    ls_map_buffer_return(s_cc_glyph);
    s_cc_glyph=pair;s_cc_attr=(uint8_t *)pair+need;
    s_cc_w = w;
    s_cc_h = h;
    s_cc_valid = false;
    return true;
}

static uint16_t *s_world_view;
static int s_wv_w, s_wv_h;
static void cells_free(void)
{
    ls_map_buffer_release(LS_MAP_FIELD); s_field_pixels = NULL;
    s_field_valid = false;
    ls_map_buffer_release(LS_MAP_WARP); s_world_view = NULL; s_wv_w = s_wv_h = 0;
    ls_map_buffer_release(LS_MAP_CELLS);s_cc_glyph=NULL;s_cc_attr=NULL;
    s_cc_w = s_cc_h = 0;
    s_cc_valid = false;
}

/* A finished row of accumulators becomes a finished row of cells. */
static void flush_row(int cy, int left, int w, bool mono)
{
    if (cy < 0 || cy >= s_cc_h) return;
    char    *g  = s_cc_glyph + (size_t)cy * s_cc_w + left;
    uint8_t *at = s_cc_attr  + (size_t)cy * s_cc_w + left;

    for (int cx = 0; cx < w; cx++) {
        if (mono) {
            const uint8_t *b = &s_ink[cx * 4];
            const char st = ls_stroke_glyph(b[0], b[1], b[2], b[3]);
            if (!st) { g[cx] = 0; continue; }
            g[cx]  = st;
            uint8_t top=s_acc[cx*4];
            for(int i=1;i<4;i++) if(s_acc[cx*4+i]>top) top=s_acc[cx*4+i];
            at[cx] = ls_ink_tinted(top==LS_MAP_ROAD?MONO_ATTR:ink_attr((ls_map_ink_t)top));
            continue;
        }

        const uint8_t *q = &s_acc[cx * 4];
        uint8_t top = q[0];
        for (int i = 1; i < 4; i++) if (q[i] > top) top = q[i];
        if (top == LS_MAP_GROUND) { g[cx] = 0; continue; }

        /* The glyph says WHICH quarters had that class in them. */
        g[cx]  = LS_TUI_QUAD(q[0] == top, q[1] == top,
                             q[2] == top, q[3] == top);
        at[cx] = ls_ink_tinted(ink_attr((ls_map_ink_t)top));
    }
}

/* The framebuffer, walked once, in the order it is stored. */

static void build_strip(tui_rect a, const uint16_t *px, int pw, int ph, int start, int w)
{
    const bool mono = (s_view == MAP_VIEW_MONO);
    const int  sx_n = sub_x(), sy_n = sub_y();
    const int  qx = (sx_n + 1) / 2;      /* first sub-column of the right half */
    const int  qy = (sy_n + 1) / 2;

    const int offset = start * sx_n;
    const int xmax = w * sx_n < pw - offset ? w * sx_n : pw - offset;
    if (xmax <= 0) return;
    memset(s_acc, 0, sizeof s_acc);
    memset(s_ink, 0, sizeof s_ink);
    memset(s_prev, 0, sizeof s_prev);

    int cy = 0;
    for (int y = 0; y < ph; y++) {
        const int ncy = y / sy_n;
        if (ncy != cy) {
            flush_row(cy, start, w, mono);
            memset(s_acc, 0, sizeof s_acc);
            memset(s_ink, 0, sizeof s_ink);
            cy = ncy;
            if (cy >= a.h) break;
        }
        const int qh = ((y % sy_n) >= qy) ? 2 : 0;
        const uint16_t *row = px + (size_t)y * (size_t)pw + offset;

        /* One call for the row. See ls_map_classify_row. */
        ls_map_classify_row(row, s_cur, xmax);

        uint8_t left = LS_MAP_GROUND;
        if (mono && offset) ls_map_classify_row(row - 1, &left, 1);
        for (int x = 0; x < xmax; x++) {
            const uint8_t k = s_cur[x];
            const int cx = x / sx_n;
            const int q  = qh + (((x % sx_n) >= qx) ? 1 : 0);

            uint8_t *slot = &s_acc[cx * 4 + q];
            if (k > *slot) *slot = k;

            if (mono) {
                /* Mono is a LINE DRAWING, which is not colour turned off and is not shading either. */

                const bool edge = (offset + x > 0 && k != left) ||
                                  (y > 0 && k != s_prev[x]);
                if (k == LS_MAP_ROAD || edge) s_ink[cx * 4 + q] = 1;
            }

            left = k;
        }
        /* The row just walked becomes the row above. */
        memcpy(s_prev, s_cur, (size_t)xmax);
    }
    flush_row(cy, start, w, mono);
}

static void build_cells(tui_rect a, const uint16_t *px, int pw, int ph)
{
    memset(s_cc_glyph, 0, (size_t)s_cc_w * (size_t)s_cc_h);
    for (int start = 0; start < a.w; start += CELL_COLS_MAX) {
        const int w = a.w - start;
        build_strip(a, px, pw, ph, start, w < CELL_COLS_MAX ? w : CELL_COLS_MAX);
    }
}

/* The field picture, through the palette. Each pixel is first named by
   the colour libcarto drew it in - ground, water, park, building, a road
   of some priority, a major road - and then painted as the palette says.
   Outlines need the neighbours' names, so three rows of names are kept. */
enum { K_GROUND = 0, K_WATER, K_PARK, K_BUILDING, K_ROAD = 4, K_MAJOR = 4 + CARTO_ROAD_PRIO_MAX, K_BORDER, K_OTHER };

typedef struct { uint16_t rgb; uint8_t k; } field_key_t;
static field_key_t s_keys[6 + CARTO_ROAD_PRIO_MAX];
static int s_nkeys;

static void field_keys(void)
{
    if (s_nkeys) return;
    carto_style st;
    carto_style_default(&st);
    s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.bg), K_GROUND };
    s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.water), K_WATER };
    s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.park), K_PARK };
    s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.road_color), K_MAJOR };
    s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.building), K_BUILDING };
    s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.boundary), K_BORDER };
    for (int p = CARTO_ROAD_PRIO_MIN; p < CARTO_ROAD_PRIO_MAX; p++)
        s_keys[s_nkeys++] = (field_key_t){ carto_rgb565(st.road_color_by_prio[p]), (uint8_t)(K_ROAD + p) };
}

static uint8_t field_kind(uint16_t v)
{
    for (int k = 0; k < s_nkeys; k++) if (s_keys[k].rgb == v) return s_keys[k].k;
    return K_OTHER;
}

static uint16_t mix565(carto_rgb a, carto_rgb b, int num, int den)
{
    const carto_rgb c = { (uint8_t)(a.r + (b.r - a.r) * num / den), (uint8_t)(a.g + (b.g - a.g) * num / den),
                          (uint8_t)(a.b + (b.b - a.b) * num / den) };
    return carto_rgb565(c);
}

EXT_RAM_BSS_ATTR static uint8_t s_krow[3][CELL_COLS_MAX * 3];

static void field_paint(const map_palette_t *pal, const uint16_t *px, uint16_t *out, int pw, int ph)
{
    field_keys();
    uint16_t ink[K_OTHER + 1];
    const uint16_t ground = carto_rgb565(pal->ground);
    ink[K_GROUND] = ground;
    ink[K_ROAD] = ground;
    ink[K_WATER] = (pal->fill & PF_WATER) ? carto_rgb565(pal->water) : ground;
    ink[K_PARK] = (pal->fill & PF_PARK) ? carto_rgb565(pal->park) : ground;
    ink[K_BUILDING] = (pal->fill & PF_BUILDING) ? carto_rgb565(pal->building) : ground;
    for (int p = CARTO_ROAD_PRIO_MIN; p < CARTO_ROAD_PRIO_MAX; p++)
        ink[K_ROAD + p] = p < pal->road_min ? ground
                        : mix565(pal->road_lo, pal->road_hi, p - CARTO_ROAD_PRIO_MIN,
                                 CARTO_ROAD_PRIO_MAX - 1 - CARTO_ROAD_PRIO_MIN);
    ink[K_MAJOR] = carto_rgb565(pal->major);
    ink[K_BORDER] = mix565(pal->ground, pal->major, 9, 16);
    if (look_lines()) {
        /* Tracks and service ways, streets, secondaries, primaries and
           trunks, motorways: each class its own contrast. */
        static const uint8_t TIER[CARTO_ROAD_PRIO_MAX] = { 0, LI_SERVICE, LI_SERVICE, LI_SERVICE, LI_MINOR, LI_MINOR,
                                                          LI_SECONDARY, LI_SECONDARY, LI_MAJOR, LI_MAJOR };
        for (int p = CARTO_ROAD_PRIO_MIN; p < CARTO_ROAD_PRIO_MAX; p++) ink[K_ROAD + p] = carto_rgb565(s_line[TIER[p]]);
        ink[K_MAJOR] = carto_rgb565(s_line[LI_MOTORWAY]);
        ink[K_BORDER] = carto_rgb565(s_line[LI_BORDER]);
    }
    const uint16_t edge = carto_rgb565(pal->edge);
    const bool edges = (pal->fill & (PF_EDGE_WATER | PF_EDGE_PARK)) != 0;
    /* Only the core is emitted. Classify a pixel on either side so a
       shoreline crossing a strip uses the same neighbours as a short row.
       pw is always the source and destination stride, including padding. */
    const int span = CELL_COLS_MAX * 3 - 2;
    for (int start = 0; start < pw; start += span) {
        const int stop = start + span < pw ? start + span : pw;
        const int left = start ? start - 1 : 0, right = stop < pw ? stop + 1 : pw;
        for (int x = left; x < right; x++) s_krow[0][x-left] = field_kind(px[x]);
        for (int y = 0; y < ph; y++) {
            const uint8_t *up = y > 0 ? s_krow[(y + 2) % 3] : NULL;
            const uint8_t *cur = s_krow[y % 3];
            uint8_t *down = s_krow[(y + 1) % 3];
            if (y + 1 < ph) for (int x = left; x < right; x++) down[x-left] = field_kind(px[(size_t)(y + 1) * pw + x]);
            uint16_t *o = out + (size_t)y * pw;
            for (int x = start; x < stop; x++) {
                const int i = x - left;
                const uint8_t k = cur[i];
                uint16_t c = k == K_OTHER ? ink[K_BUILDING] : ink[k];
                if (k == K_BORDER && (((x + 2 * y) >> 1) & 1)) c = ground;
                if (edges && ((k == K_WATER && (pal->fill & PF_EDGE_WATER)) ||
                              (k == K_PARK && (pal->fill & PF_EDGE_PARK)))) {
                    const bool rim = (x > 0 && cur[i - 1] != k) || (x + 1 < pw && cur[i + 1] != k) ||
                                     (up && up[i] != k) || (y + 1 < ph && down[i] != k);
                    if (rim) c = k == K_WATER ? edge : mix565(pal->ground, pal->edge, 1, 2);
                }
                o[x] = c;
            }
        }
    }
}

static int s_field_pal = -1;

/* How a picture drawn for one view is shown for another: view pixel x is
   source pixel ax + x * k, and y alike. Its names ride along through the
   same numbers. */
typedef struct { double ax, ay, k; } map_warp_t;
static const map_warp_t WARP_NONE = { 0, 0, 1 };
static int s_warp_blank;    /* per mille of the last warp's view the source did not reach */
static bool warp(const uint16_t *src, uint16_t *dst, int pw, int ph, double slat, double slon, int sz,
                 double lat, double lon, int z, double tile, uint16_t ground, map_warp_t *w);

/* World tiles: the last finished frame, moved and scaled to the view the
   overlays are drawn for, until the next render is done (ls_map_render_view).
   PSRAM. s_world_warp is how; draw_labels moves the names by it. */
static int s_wv_z = -1, s_wv_blank;
static uint32_t s_wv_src = UINT32_MAX, s_wv_shown;
static double s_wv_lat, s_wv_lon;
static bool s_wv_on;
static map_warp_t s_world_warp = { 0, 0, 1 };
static const uint16_t *world_view(const uint16_t *px, int pw, int ph, uint32_t key, uint16_t ground)
{
    double lat, lon, flat, flon; int fz;
    ls_map_get_center(&lat, &lon);
    const int z = ls_map_zoom();
    s_wv_on = false; s_world_warp = WARP_NONE; s_wv_blank = 0;
    if (!ls_map_render_view(&flat, &flon, &fz) || (pinch_scale==1 && flat == lat && flon == lon && fz == z)) return px;
    if (!s_world_view || s_wv_w != pw || s_wv_h != ph) {
        uint16_t *next=ls_map_buffer(LS_MAP_WARP,(size_t)pw*ph*sizeof(uint16_t));
        if(!next) return px;
        ls_map_buffer_return(s_world_view);s_world_view=next;
        s_wv_w = s_world_view ? pw : 0; s_wv_h = s_world_view ? ph : 0; s_wv_src = UINT32_MAX;
        if (!s_world_view) return px;
    }
    static map_warp_t built;
    static int built_blank;
    static double built_scale;
    if (built_scale!=pinch_scale || s_wv_src != key || s_wv_lat != lat || s_wv_lon != lon || s_wv_z != z) {
        if (!warp(px, s_world_view, pw, ph, flat, flon, fz, lat, lon, z, (double)ls_map_tile_px(), ground, &built)) {
            s_wv_src = UINT32_MAX; return px;
        }
        built_scale=pinch_scale; s_wv_src = key; s_wv_lat = lat; s_wv_lon = lon; s_wv_z = z; s_wv_shown++;
        built_blank = s_warp_blank;
    }
    s_wv_on = true; s_world_warp = built; s_wv_blank = built_blank;
    return s_world_view;
}

static void draw_cells(tui_surface *sf, tui_rect a,
                       const uint16_t *px, int pw, int ph)
{
    s_wv_on = false; s_world_warp = WARP_NONE; s_wv_blank = 0;
    if (a.w <= 0 || a.h <= 0 || !px) return;
    if (s_view == MAP_VIEW_FIELD) {
        const uint32_t serial = ls_map_render_serial();
        const map_palette_t *pal = palette();
        const int pal_i = s_palette_key;
        if (!s_field_pixels || s_field_w != pw || s_field_h != ph) {
            uint16_t *next=ls_map_buffer(LS_MAP_FIELD,(size_t)pw*ph*sizeof(uint16_t));
            if(!next) return;
            ls_map_buffer_return(s_field_pixels);s_field_pixels=next;
            s_field_w = pw; s_field_h = ph; s_field_valid = false;
        }
        if (s_field_pixels && (!s_field_valid || s_field_serial != serial || s_field_pal != pal_i)) {
            const int64_t t0 = esp_timer_get_time();
            field_paint(pal, px, s_field_pixels, pw, ph);
            sub_mark("field paint", t0);
            s_field_serial = serial; s_field_valid = true; s_field_pal = pal_i;
        }
        const uint32_t key = serial ^ ((uint32_t)pal_i << 24);
        int64_t t1 = esp_timer_get_time();
        const uint16_t *show = s_field_pixels ? world_view(s_field_pixels, pw, ph, key, carto_rgb565(pal->ground)) : px;
        sub_mark("field world", t1); t1 = esp_timer_get_time();
        unsigned shown=s_wv_on ? 0x5EED0000u ^ s_wv_shown : key;
        if(!mix_photo(a,show,pw,ph,ls_map_tile_px(),carto_rgb565(pal->ground),shown))
            ls_tui_image(a,show,pw,ph,shown);
        sub_mark("field image", t1);
        for (int y = a.y; y < a.y + a.h; y++)
            for (int x = a.x; x < a.x + a.w; x++)
                tui_put_char(sf, a, x, y, LS_TUI_IMAGE_CELL, 0);
        return;
    }
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    if (!cells_fit(a.w, a.h)) {

        ls_panel_notice(sf, a, "MAP", LS_TEXT(t_scr_map_no_memory_to_lay, "no memory to lay the map out in cells"),
                        LS_TEXT(t_scr_map_close_an_app_and, "close an app and come back"));
        return;
    }

    palette();
    /* The cells are laid out from the frame as it is shown: moved to the
       view like FIELD's picture, its bare ground the renderer's own. */
    static uint16_t raw_ground;
    if (!raw_ground) { carto_style st; carto_style_default(&st); raw_ground = carto_rgb565(st.bg); }
    const uint32_t drawn = ls_map_render_serial() ^ 0x80000000u;
    px = world_view(px, pw, ph, drawn, raw_ground);
    const uint32_t serial = s_wv_on ? 0x5EED0000u ^ s_wv_shown : drawn;
    const int cc_key = (int)s_view * 65536 + s_palette_key;
    if (!s_cc_valid || s_cc_serial != serial || s_cc_view != cc_key) {
        const int64_t t0 = esp_timer_get_time();
        build_cells(a, px, pw, ph);
        s_cells_us  = (uint32_t)(esp_timer_get_time() - t0);
        s_cc_serial = serial;
        s_cc_view   = cc_key;
        s_cc_valid  = true;
    }

    for (int cy = 0; cy < a.h; cy++) {
        const char    *g  = s_cc_glyph + (size_t)cy * s_cc_w;
        const uint8_t *at = s_cc_attr  + (size_t)cy * s_cc_w;
        for (int cx = 0; cx < a.w; cx++)
            if (g[cx]) tui_put_char(sf, a, a.x + cx, a.y + cy, g[cx], at[cx]);
    }
}

/* ----------------------------------------------------- CartoCore picture -- */

/* The picture view's colours are the MAP palette's (NIGHT, PAPER, the tints),
   per CartoCore ink, so it looks like FIELD and follows STYLE the same way. */
static uint32_t pack_rgb(carto_rgb c) { return (uint32_t)c.r << 16 | (uint32_t)c.g << 8 | (uint32_t)c.b; }
/* Detailed: an atlas. Every class of ground and road has its own colour:
   towns, industry, farmland, parks and forest as fills, lakes against
   rivers, buildings on their blocks, and the road hierarchy from grey lanes
   through white streets to yellow highways and orange motorways. One sheet
   for a dark ground and one for a light one (PAPER, daylight); the ground
   itself stays the palette's, so the map sits in the theme. */
static const uint32_t ATLAS_DARK[LS_ATLAS__COUNT] = {
    0x0b1014, 0x1b2026, 0x2a2434, 0x26301a, 0x1d5230, 0x123c22, 0x14507e, 0x3a8cc8, 0x6a5d50,
    0x4c5258, 0x8b9299, 0xeceff2, 0xf4c84e, 0xff8f3a, 0xa890d0, 0xc060a8, 0x4d3d28, 0x705838 };
static const uint32_t ATLAS_LIGHT[LS_ATLAS__COUNT] = {
    0xf2efe6, 0xe4dfd4, 0xe2d6e2, 0xecefc8, 0xbfe0aa, 0xa3cf98, 0xa2cbea, 0x5b9fd4, 0xc4b3a2,
    0xbab4a8, 0x8c877d, 0x4e4a43, 0xdf861a, 0xd8452a, 0x66568a, 0xae4c98, 0xd4bf9a, 0xb8996a };
static uint32_t atlas_mix(uint32_t a, uint32_t b, int n, int d)
{
    uint32_t out = 0;
    for (int k = 0; k < 24; k += 8) {
        const int x = (int)((a >> k) & 255), y = (int)((b >> k) & 255);
        out |= (uint32_t)(x + (y - x) * n / d) << k;
    }
    return out;
}
static void picture_style(void)
{
    const map_palette_t *p = palette();
    /* The night-vision tints and the scopes stay one hue: their own inks. */
    if (s_look == LOOK_DETAILED && !p->tint && (p->fill & PF_WATER)) {
        const uint32_t ground = pack_rgb(p->ground);
        const bool light = p->ground.r * 3 + p->ground.g * 6 + p->ground.b > 1280;
        const uint32_t *sheet = light ? ATLAS_LIGHT : ATLAS_DARK;
        uint32_t ink[LS_ATLAS__COUNT];
        /* Under live overlays the fills step back a quarter; lines keep their weight. */
        for (int i = 0; i < LS_ATLAS__COUNT; i++)
            ink[i] = s_basemap_busy && i < LS_ATLAS_SERVICE && i != LS_ATLAS_RIVER ? atlas_mix(ground, sheet[i], 3, 4) : sheet[i];
        /* The sheet's ground, moved onto the palette's. */
        for (int i = LS_ATLAS_RESIDENTIAL; i <= LS_ATLAS_FARM; i++) ink[i] = atlas_mix(ground, ink[i], 3, 4);
        ink[LS_ATLAS_LAND] = ground;
        ls_carto_map_pixel_atlas(ink, 70);
        return;
    }
    if (s_look == LOOK_LINES) {
        /* Lines: nothing filled. Water comes back in a key one step off the
           ground, and the worker keeps only its shore. */
        uint32_t ink[LS_ATLAS__COUNT];
        const uint32_t ground = pack_rgb(p->ground);
        for (int i = 0; i < LS_ATLAS__COUNT; i++) ink[i] = ground;
        ink[LS_ATLAS_WATER] = ground ^ 0x08;
        ink[LS_ATLAS_RIVER] = pack_rgb(s_line[LI_WATER]);
        ink[LS_ATLAS_SERVICE] = pack_rgb(s_line[LI_SERVICE]);
        ink[LS_ATLAS_MINOR] = pack_rgb(s_line[LI_MINOR]);
        ink[LS_ATLAS_SECONDARY] = pack_rgb(s_line[LI_SECONDARY]);
        ink[LS_ATLAS_MAJOR] = pack_rgb(s_line[LI_MAJOR]);
        ink[LS_ATLAS_MOTORWAY] = pack_rgb(s_line[LI_MOTORWAY]);
        ink[LS_ATLAS_RAIL] = pack_rgb(s_line[LI_RAIL]);
        ink[LS_ATLAS_BOUNDARY] = pack_rgb(s_line[LI_BORDER]);
        ls_carto_map_pixel_atlas(ink, 0);
        return;
    }
    const uint32_t pal[7] = { pack_rgb(p->ground), pack_rgb(p->water), pack_rgb(p->park), pack_rgb(p->building),
                              pack_rgb(p->road_lo), pack_rgb(p->road_hi), pack_rgb(p->major) };
    ls_carto_map_pixel_style(pal, s_look == LOOK_LINES ? 0 : 70);
}
static double merc_y(double lat);

/* The newest picture, and what is shown: that picture moved by however far
   the view has panned since it was drawn, so a drag follows the finger while
   the next one renders. PSRAM. */
static uint16_t *s_pic, *s_pic_view;
static int s_pic_w, s_pic_h;
static uint32_t s_pic_serial, s_pic_shown;
static double s_pic_lat, s_pic_lon;
static unsigned s_pic_z;
static bool s_pic_have;
/* What s_pic_view was last built from. A view that has not changed keeps its
   serial, so the image layer neither redraws nor re-compares it. */
static bool s_pic_built;
static uint32_t s_pic_built_serial;
static uint16_t s_pic_built_ground;
static int s_pic_built_z = -1;              /* the zoom it was built for */
static double s_pic_built_lat, s_pic_built_lon;
static uint32_t s_pic_epoch;
static int32_t s_pic_left,s_pic_top;
static unsigned s_pic_epoch_z;
/* 'carto trace' prints a pan or zoom frame by frame: what each frame showed
   under the overlays. err: picture pixels between where the picture is and
   where the overlays put the view (999: another view entirely); blank: per
   mille of it that is ground fill, not map; fresh: rendered for this view. */
static int s_probe_err, s_probe_blank, s_probe_labels;
#ifdef LS_CARTOCORE_HOST
static unsigned live_placed,live_wanted;
void ls_map_nyc_stats(void)
{
    printf("NYC labels live %u/%u map %d/%d\n",live_placed,live_wanted,s_probe_labels,s_mf_lc);
}
#define LIVE_COUNT(action) do { action; } while(0)
#else
#define LIVE_COUNT(action) do {} while(0)
#endif
static bool s_probe_fresh;

/* dst: src, a pw x ph picture drawn for (slat, slon) at zoom sz, moved and
   scaled to show (lat, lon) at zoom z, `tile` pixels a tile, ground where it
   does not reach. One rule for every picture MAP shows, so a pan moves the
   map with its markers in the same frame and a zoom scales it about the
   centre at once; the next render replaces it whole. False past four zooms. */
static bool warp(const uint16_t *src, uint16_t *dst, int pw, int ph, double slat, double slon, int sz,
                 double lat, double lon, int z, double tile, uint16_t ground, map_warp_t *w)
{
    const int dz = sz - z;
    if (dz < -4 || dz > 4 || pw <= 0 || ph <= 0) return false;
    const double ws = tile * ldexp(1.0, sz), k = ldexp(1.0, dz)/pinch_scale;
    double dl = (lon - slon) / 360.0;
    if (dl > 0.5) dl -= 1;
    if (dl < -0.5) dl += 1;
    double ax = dl * ws + pw / 2.0 * (1.0 - k), ay = (merc_y(lat) - merc_y(slat)) * ws + ph / 2.0 * (1.0 - k);
    if (k==1) { ax = floor(ax + 0.5); ay = floor(ay + 0.5); }
    w->ax = ax; w->ay = ay; w->k = k;
    const double x0 = fmax(0.0, -ax / k), x1 = fmin((double)pw, (pw - ax) / k);
    const double y0 = fmax(0.0, -ay / k), y1 = fmin((double)ph, (ph - ay) / k);
    const double seen = (x1 > x0 && y1 > y0) ? (x1 - x0) * (y1 - y0) : 0.0;
    s_warp_blank = (int)(1000.0 - seen * 1000.0 / ((double)pw * ph) + 0.5);
    if (map_scale(src,dst,pw,ph,ax,ay,k,ground)) return true;
    if (k==1) {
        /* A pan: rows of the old picture, shifted. */
        const int dx = (int)ax, dy = (int)ay;
        const int c0 = dx < 0 ? (-dx < pw ? -dx : pw) : 0, c1 = dx > 0 ? (dx < pw ? pw - dx : 0) : pw;
        for (int y = 0; y < ph; y++) {
            uint16_t *out = dst + (size_t)y * pw;
            const int sy = y + dy;
            if (sy < 0 || sy >= ph || c1 <= c0) { for (int x = 0; x < pw; x++) out[x] = ground; continue; }
            for (int x = 0; x < c0; x++) out[x] = ground;
            memcpy(out + c0, src + (size_t)sy * pw + c0 + dx, (size_t)(c1 - c0) * sizeof(uint16_t));
            for (int x = c1; x < pw; x++) out[x] = ground;
        }
        return true;
    }
    /* Source columns in 16.16 fixed point: a double floor per pixel cost
       ~40 ms a frame on the P4. */
    const int64_t fx0 = (int64_t)floor(ax * 65536.0), fstep = (int64_t)llround(k * 65536.0);
    for (int y = 0; y < ph; y++) {
        uint16_t *out = dst + (size_t)y * pw;
        const int sy = (int)floor(ay + y * k);
        if (sy < 0 || sy >= ph) { for (int x = 0; x < pw; x++) out[x] = ground; continue; }
        const uint16_t *in = src + (size_t)sy * pw;
        int64_t f = fx0;
        for (int x = 0; x < pw; x++, f += fstep) { const int64_t sx = f >> 16; out[x] = sx >= 0 && sx < pw ? in[sx] : ground; }
    }
    return true;
}
static map_warp_t s_pic_warp = { 0, 0, 1 };   /* s_pic_view from s_pic */
static int s_pic_blank;
/* What the view shows of a pw x ph picture moved by w: the fraction of the
   view across and down that the picture reaches. The rest is waiting for the
   next render, not empty ground. */
static void mf_reach(map_warp_t w, int pw, int ph, double r[4])
{
    r[0] = fmax(0.0, -w.ax / w.k) / pw; r[1] = fmin((double)pw, (pw - w.ax) / w.k) / pw;
    r[2] = fmax(0.0, -w.ay / w.k) / ph; r[3] = fmin((double)ph, (ph - w.ay) / w.k) / ph;
}
/* CartoCore's text frames move with the view by its middle in world dots. */
static void view_dot(double lat, double lon, unsigned z)
{
    const double world = 256.0 * ldexp(1.0, (int)z);
    ls_carto_map_view_dot(lat, lon, z, (lon + 180.0) / 360.0 * world, merc_y(lat) * world);
}

static bool picture_prepare(double lat, double lon, unsigned z, int pw, int ph, int tw, int th, bool labels)
{
    if (pw != s_pic_w || ph != s_pic_h || !s_pic || !s_pic_view) {
        uint16_t *pair=ls_map_buffer(LS_MAP_PICTURE,(size_t)pw*ph*4);
        if(!pair) {
            /* Post the new grid immediately. Keep the previous lease for
               presentation until the worker supplies replacement storage. */
            ls_carto_map_pixels(lat,lon,z,pw,ph,tw,th,labels,NULL,NULL,NULL,NULL,NULL);
            return s_pic_have;
        }
        ls_tui_image(tui_rect_make(0,0,0,0),NULL,0,0,0);
        uint16_t *old=s_pic;
        const int ow=s_pic_w,oh=s_pic_h;
        const bool keep=old && s_pic_have;
        s_pic=pair;s_pic_view=pair+(size_t)pw*ph;
        s_pic_epoch++;s_pic_w = pw; s_pic_h = ph; s_pic_built = false;
        if (keep && s_pic) {
            /* A new size (a window resized, focused mode): the old picture,
               centred at its own scale, until the render for this size lands.
               Freeing it showed "opening map..." on black for seconds. */
            const uint16_t ground = carto_rgb565(palette()->ground);
            const int ox = (pw - ow) / 2, oy = (ph - oh) / 2;
            for (int y = 0; y < ph; y++) {
                uint16_t *out = s_pic + (size_t)y * pw;
                const int sy = y - oy;
                for (int x = 0; x < pw; x++) {
                    const int sx = x - ox;
                    out[x] = sy >= 0 && sy < oh && sx >= 0 && sx < ow ? old[(size_t)sy * ow + sx] : ground;
                }
            }
            s_pic_serial ^= 0x80000000u;         /* not the render's serial: its next frame replaces this */
        } else { s_pic_serial = 0; s_pic_have = false; }
        ls_map_buffer_return(old);
        if (!s_pic || !s_pic_view) { s_pic_have = false; return false; }
    }
    double flat, flon; unsigned fz;
    if (ls_carto_map_pixels(lat, lon, z, pw, ph, tw, th, labels, s_pic, &s_pic_serial, &flat, &flon, &fz)) {
        s_pic_have = true; s_pic_lat = flat; s_pic_lon = flon; s_pic_z = fz;
    }
    if (!s_pic_have) return false;
    const uint16_t ground = carto_rgb565(palette()->ground);
    static double built_scale;
    if (built_scale==pinch_scale && s_pic_built && s_pic_built_serial == s_pic_serial && s_pic_built_z == (int)z &&
        s_pic_built_lat == lat && s_pic_built_lon == lon && s_pic_built_ground == ground) return true;
    /* The newest picture as it is when it was drawn for this view; else moved
       (a pan) or scaled (a zoom) to it in this frame, where the markers are
       drawn. Waiting for a fast render first left the picture a third of the
       view behind them for two frames on every pan. Zoomed, the outline
       fallback drawn instead projected the world's outlines again on the UI
       task (~340 ms on a Nano). Coarse or edged with ground for a moment; the
       render replaces it. */
    if (pinch_scale==1 && s_pic_z == z && s_pic_lat == lat && s_pic_lon == lon) {
        memcpy(s_pic_view, s_pic, (size_t)pw * ph * 2);
        s_pic_warp = WARP_NONE; s_warp_blank = 0;
    } else if (!warp(s_pic, s_pic_view, pw, ph, s_pic_lat, s_pic_lon, (int)s_pic_z, lat, lon, (int)z, 256.0, ground, &s_pic_warp)) {
        return false;
    } else if (s_pic_z != z) ls_map_trace("zoom preview", (int32_t)z, (int)s_pic_z - (int)z);
    if(built_scale!=pinch_scale) s_pic_epoch++;
    built_scale=pinch_scale;
    s_pic_blank = s_warp_blank;
    /* The desk's copy scrolls within an epoch: a new one for a new zoom, a
       new ground, or a picture that is scaled rather than moved. */
    if (s_pic_epoch_z != z || s_pic_z != z || (s_pic_built && s_pic_built_ground != ground)) { s_pic_epoch++; s_pic_epoch_z = z; }
    const double world = 256.0 * ldexp(1.0, (int)z);
    s_pic_left = (int32_t)llround((lon + 180.0) / 360.0 * world) - pw / 2;
    s_pic_top = (int32_t)llround(merc_y(lat) * world) - ph / 2;
    s_pic_built = true; s_pic_built_serial = s_pic_serial; s_pic_built_z = (int)z;
    s_pic_built_lat = lat; s_pic_built_lon = lon; s_pic_built_ground = ground;
    s_pic_shown++;
    return true;
}

static void picture_release(void)
{
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    ls_map_buffer_release(LS_MAP_PICTURE);
    s_pic = s_pic_view = NULL; s_pic_w = s_pic_h = 0; s_pic_have = false; s_pic_serial = 0;
    s_pic_built = false;s_pic_epoch++;
}

static void picture_present(tui_surface *sf, tui_rect a, int pw, int ph)
{
    if (!s_pic_view) return;
    pw=s_pic_w;ph=s_pic_h;
    if(!mix_photo(a,s_pic_view,pw,ph,256,s_pic_built_ground,s_pic_shown))
        ls_tui_image_pan(a,s_pic_view,pw,ph,0xC0000000u ^ s_pic_shown,
                     s_pic_epoch,s_pic_left,s_pic_top,s_pic_built_ground);
    tui_fill(sf,a,LS_TUI_IMAGE_CELL,0);
}

/* The outlines under the map where it has nothing to draw: CartoCore draws
   an empty frame, not an error, where the card has no tiles. Zoomed out (z7
   and under) every empty cell takes them, so the regions on the card show
   among the borders around them; closer in, only a view with nothing in it
   at all, so outlines never lie over streets the card holds. Which cells of
   a picture are empty is worked out once per picture. PSRAM. */
EXT_RAM_BSS_ATTR static uint8_t s_under_empty[LS_INK_MASK];
static uint32_t s_under_shown = UINT32_MAX;
static int s_under_w, s_under_h, s_under_n;
static bool map_flat(tui_surface *sf, tui_rect body, bool opening);
/* The notice and the key to the outlines are words on a coloured ground. Rings
   and trails go over the whole view and broke them ("OUTLINES ONL  o map"), so
   those cells are kept before the symbols and put back after, but not where a
   card lies. Rows: the top one and the two at the foot. */
enum { PLATE_COLS = 160 };             /* wider windows: the words end long before */
static EXT_RAM_BSS_ATTR tui_cell s_plate[3][PLATE_COLS];
static void plates(tui_surface *sf, tui_rect body, tui_rect card, tui_rect strip, bool keep)
{
    const int end = body.y + body.h - panel_foot();
    const int row[3] = { body.y, end - 2, end - 1 };
    const int w = body.w < PLATE_COLS ? body.w : PLATE_COLS;
    for (int i = 0; i < 3; i++)
        for (int c = 0; c < w; c++) {
            const int x = body.x + c, y = row[i];
            if (x < 0 || x >= sf->w || y < 0 || y >= sf->h) continue;
            tui_cell *at = &sf->back[y * sf->w + x];
            if (keep) { s_plate[i][c] = *at; continue; }
            /* the square glass writes its foot on black */
            const bool word = i > 0 && ls_tui_is_square() && s_plate[i][c].ch > ' ' && s_plate[i][c].ch < 0x7F;
            if ((TUI_ATTR_BG(s_plate[i][c].attr) == TUI_BLACK && !word) || tui_rect_contains(card, x, y) || tui_rect_contains(strip, x, y)) continue;
            *at = s_plate[i][c];
        }
}
/* reach: the part of the view the picture reaches (mf_reach); cells beyond it
   wait for the render and never take outlines, so a pan never paints the
   coarse world over its new edge for the detail to replace a moment later.
   fresh: the picture was drawn for this very view and is finished; only then
   is a frame with nothing in it a frame of nothing. */
static void flat_under(tui_surface *sf, tui_rect body, int pw, int ph, const uint16_t *pix, uint32_t serial,
                       const double reach[4], bool fresh)
{
    const int n = body.w * body.h;
    if (n <= 0 || n > LS_INK_MASK * 8) return;
    const tui_rect a = tui_rect_intersect(body, tui_surface_rect(sf));
    if (a.w != body.w || a.h != body.h) return;
    /* Pictures only (CartoCore's and FIELD's): the text views draw a lake or a
       forest as the same cell everywhere, which cannot be told from nothing.
       A failed text frame still gets the outlines (map_flat). */
    if (!pix) return;
    const uint16_t ground = cartocore_view() ? s_pic_built_ground : carto_rgb565(palette()->ground);
    int64_t tu = esp_timer_get_time();
    if (s_under_shown != serial || s_under_w != body.w || s_under_h != body.h) {
        s_under_n = 0;
        memset(s_under_empty, 0, (size_t)(n + 7) / 8);
        for (int r = 0; r < body.h; r++)
            for (int c = 0; c < body.w; c++) {
                bool e = (double)c / body.w >= reach[0] && (double)(c + 1) / body.w <= reach[1] + 1e-9 &&
                         (double)r / body.h >= reach[2] && (double)(r + 1) / body.h <= reach[3] + 1e-9;
                const int x0 = c * pw / body.w, x1 = (c + 1) * pw / body.w, y0 = r * ph / body.h, y1 = (r + 1) * ph / body.h;
                for (int y = y0; e && y < y1; y++)
                    for (int x = x0; x < x1; x++)
                        if (pix[(size_t)y * pw + x] != ground) { e = false; break; }
                if (e) {
                    const int i = r * body.w + c;
                    s_under_empty[i >> 3] |= 1u << (i & 7);
                    s_under_n++;
                }
            }
        s_under_shown = serial; s_under_w = body.w; s_under_h = body.h;
    }
    sub_mark("under scan", tu); tu = esp_timer_get_time();
    const bool all = fresh && s_under_n == n;
    /* Zoomed out over the downloaded states the picture is the national
       overview, whose bare ground is land between its roads and rivers: there
       only a frame with nothing in it at all is a missing map. */
    const bool overview = pix == s_pic_view && ls_carto_map_picture_cells();
    if (!s_under_n || ((ls_map_zoom() > 7 || overview) && !all)) return;
    if (all && ls_map_zoom() > 7) {
        /* close in, a frame of bare ground where the card's engine holds the
           place (a downloaded cell, a map file around it, a region held
           whole) is open country or open water, not a missing map. The region
           list knows only US states: asked alone, open pampa under downloaded
           Argentina was "NO TILES HERE, GO TO AL". */
        if (pix == s_pic_view && (ls_carto_map_picture_covered() || s_card_covers)) return;
        double lat, lon; ls_map_get_center(&lat, &lon);
        char code[8]; float la, lo; bool inside = false;
        const bool got = ls_globe_nearest(lat, lon, ls_maps_region_fill, NULL, code, &la, &lo, &inside);
        sub_mark("under nearest", tu);
        if (got && inside && ls_maps_region_fill(code, NULL) == TUI_GREEN) return;
    }
    if (all) {
        if (map_flat(sf, body, false)) s_mf_fill = n;
    } else {
        double lat, lon, ppx, ppy; ls_map_get_center(&lat, &lon); flat_scale(&ppx, &ppy);
        if (ls_globe_flat_under(sf, body, lat, lon, ls_map_zoom(), ppx, ppy, ls_maps_region_fill, NULL, s_under_empty))
            s_mf_fill = s_under_n;
    }
}

/* ------------------------------------------------------- reservations -- */

/* Symbols own a bit per cell. The separate list holds furniture and labels
   with their spacing rules. Both are pane-relative and UI-owned. */
typedef struct { int16_t x0, x1, y; uint8_t hair, vair; } lbox;
#define OVERLAY_BOXES_MAX 1024
EXT_RAM_BSS_ATTR static lbox s_taken[OVERLAY_BOXES_MAX];
static int  s_ntaken;

/* Same-row names always need a separator. Only symbol padding and
   inter-row spacing can be relaxed. */
static int s_tier;
static bool s_cluster_caption, s_reports_few;
static bool s_ink_claimed;

static bool box_free(int x0, int x1, int y)
{
    const int pad = s_tier < 2;
    if (s_ntaken >= OVERLAY_BOXES_MAX) return false;
    if (s_ink_claimed && ls_ink_reserved(x0 - pad, x1 + pad, y)) return false;
    for (int i = 0; i < s_ntaken; i++) {
        const int dy = s_taken[i].y - y;
        if (dy < -1 || dy > 1) continue;
        /* A name is not read next to another name, nor a symbol, without a
           cell of air; the row above and below counts for names only. */
        if (dy != 0 && (!s_taken[i].vair || s_tier > 0)) continue;
        const int hair = s_taken[i].hair;
        if (x0 <= s_taken[i].x1 + hair && x1 >= s_taken[i].x0 - hair) return false;
    }
    return true;
}

static void box_take_air(int x0, int x1, int y, int hair, int vair)
{
    if (s_ntaken >= OVERLAY_BOXES_MAX) return;
    s_taken[s_ntaken].x0 = (int16_t)x0;
    s_taken[s_ntaken].x1 = (int16_t)x1;
    s_taken[s_ntaken].y  = (int16_t)y;
    s_taken[s_ntaken].hair = (uint8_t)hair;
    s_taken[s_ntaken].vair = (uint8_t)vair;
    s_ntaken++;
}

static void box_take(int x0, int x1, int y) { box_take_air(x0, x1, y, 1, 1); }

static void box_take_rect(tui_rect a, tui_rect r)
{
    if (r.h <= 0 || r.w <= 0) return;
    const int x0 = r.x - a.x, x1 = x0 + r.w - 1;
    for (int y = r.y - a.y; y < r.y - a.y + r.h; y++) box_take(x0, x1, y);
}

static bool in_rect(tui_rect r, int x, int y)
{
    return r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

#ifdef LS_MAP_AUDIT
/* Host check: where every label went and which cells a symbol covers, so a
   test can say that no label sits on a symbol or on another label. */
#define AUDIT_LABELS_MAX 160
static struct { int16_t x, y, w; } s_audit_lab[AUDIT_LABELS_MAX];
static int s_audit_n;
static uint8_t s_audit_sym[LS_INK_MASK];
static int s_audit_w, s_audit_h;
static void audit_label(int x, int y, int w)
{
    if (s_audit_n < AUDIT_LABELS_MAX) {
        s_audit_lab[s_audit_n].x = (int16_t)x;
        s_audit_lab[s_audit_n].y = (int16_t)y;
        s_audit_lab[s_audit_n].w = (int16_t)w;
        s_audit_n++;
    }
}
int ls_map_label_audit(int *labels)
{
    int bad = 0;
    for (int i = 0; i < s_audit_n; i++) {
        for (int j = i + 1; j < s_audit_n; j++)
            if (s_audit_lab[i].y == s_audit_lab[j].y &&
                s_audit_lab[i].x <= s_audit_lab[j].x + s_audit_lab[j].w &&
                s_audit_lab[j].x <= s_audit_lab[i].x + s_audit_lab[i].w) bad++;
        for (int x = s_audit_lab[i].x; x < s_audit_lab[i].x + s_audit_lab[i].w; x++) {
            if (x < 0 || x >= s_audit_w || s_audit_lab[i].y < 0 || s_audit_lab[i].y >= s_audit_h) continue;
            const int k = s_audit_lab[i].y * s_audit_w + x;
            if (s_audit_sym[k >> 3] & (1u << (k & 7))) bad++;
        }
    }
    if (labels) *labels = s_audit_n;
    return bad;
}
#endif

/* The dot pass has already marked all priority cells, including sparse
   runs beyond the old reservation-list limit. Only the host audits a copy. */
static void claim_ink(tui_rect a)
{
    s_ink_claimed = true;
#ifdef LS_MAP_AUDIT
    memset(s_audit_sym, 0, sizeof(s_audit_sym));
    s_audit_w = a.w <= LS_INK_COLS ? a.w : LS_INK_COLS;
    s_audit_h = a.h <= LS_INK_ROWS ? a.h : LS_INK_ROWS;
    for (int y = 0; y < s_audit_h; y++)
        for (int x = 0; x < s_audit_w; x++) if (ls_ink_reserved(x, x, y)) {
            const int i = y * s_audit_w + x;
            s_audit_sym[i >> 3] |= (uint8_t)(1u << (i & 7));
        }
#else
    (void)a;
#endif
}

/* The pad and the card are already-taken ground. */
static void overlay_reset(tui_rect a, tui_rect pad, tui_rect card)
{
    s_ntaken = 0;
    s_ink_claimed = false;
#ifdef LS_MAP_AUDIT
    s_audit_n = 0;
#endif
    box_take_rect(a, pad);
    box_take_rect(a, card);
}

static EXT_RAM_BSS_ATTR map_label_history s_label_history;
static EXT_RAM_BSS_ATTR map_sticky_history s_live_labels, s_preview_labels;
static map_sticky_history *s_live_history = &s_live_labels;
static bool label_slot_free(void *context,int x,int y,int w,int rows) {
    const tui_rect *a=context;
    if(x<0 || y<0 || x+w>a->w || y+rows>a->h) return false;
    for(int r=0;r<rows;r++) if(!box_free(x,x+w-1,y+r)) return false;
    return true;
}

/* Live labels may relax padding, but never overlap an occupied cell.
 * Keep hysteresis in one choose call so a failed padded slot does not start
 * the hold timer before the unpadded fallback has been considered. */
static bool live_label_slot_free(void *context,int x,int y,int w,int rows) {
    s_tier=1;
    if(label_slot_free(context,x,y,w,rows)) return true;
    s_tier=2;
    bool free=label_slot_free(context,x,y,w,rows);
    s_tier=1;
    return free;
}

static bool nearby_slot(tui_rect,int,int,int,int,int,int *,int *);
static bool basemap_label_slot_free(void *context,int x,int y,int w,int rows) {
    if(!label_slot_free(context,x,y,w,rows)) return false;
    for(int r=0;r<rows;r++) for(int c=0;c<w;c++)
        if(s_ink_claimed && ls_ink_cell_used(x+c,y+r)) return false;
    return true;
}

/* ---------------------------------------------------------- place names -- */

#define LABELS_DRAWN_MAX 16
static int map_label_cap(tui_rect a) {
    int z=ls_map_zoom();int cap=z<=10?6:z<=13?10:16;
    int area_cap=a.w*a.h/(s_basemap_busy?180:120);
    if(cap>area_cap) cap=area_cap;
    return cap<2?2:cap;
}

/* Bigger is more important. min_zoom is the cartographer's own answer and
   comes first; rank breaks ties and covers tiles that omit min_zoom. */
static int importance(const carto_label *L)
{
    return (L->min_zoom ? (32 - L->min_zoom) * 8 : 0) + L->rank;
}

static void draw_labels(tui_surface *sf, tui_rect a, int sx, int sy,
                        tui_rect avoid)
{
    const carto_label *L = NULL;
    const int n = ls_map_labels(&L);
    s_mf_lc = n;
    if (!L || n <= 0) return;

    const int zoom = ls_map_zoom();

    int order[64];
    int m = 0;
    for (int i = 0; i < n && i < 64; i++) {
        if (L[i].min_zoom && zoom < (int)L[i].min_zoom) continue;
        int j = m++;
        while (j > 0 && importance(&L[order[j - 1]]) < importance(&L[i])) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
    }

    const uint8_t attr = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t dot  = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);

    int drawn = 0;
    for (int k = 0; k < m && drawn < map_label_cap(a); k++) {
        const carto_label *lb = &L[order[k]];

        /* The names are the shown frame's: moved with it (world_view). */
        const int cx = (int)floor((lb->x - s_world_warp.ax) / s_world_warp.k / sx);
        const int cy = (int)floor((lb->y - s_world_warp.ay) / s_world_warp.k / sy);
        if (cx < 0 || cy < 0 || cx >= a.w || cy >= a.h) continue;
        if (in_rect(avoid, a.x + cx, a.y + cy)) continue;
        s_tier = 1;
        const bool dot_free = box_free(cx, cx, cy) && !ls_ink_cell_used(cx,cy);
        s_tier = 0;
        /* FIELD has a separate MVT place list. Its leading name
           survives a covered anchor just like the regional city. */
        const bool lead=k==0 && zoom==8;
        if (!dot_free && !lead) continue;

        /* Names in the tiles are UTF-8; everything below measures and cuts
           by bytes, so it works on the name as one byte a cell. */
        char text[CARTO_LABEL_MAX_TEXT];
        tui_utf8_to_cells(text, sizeof(text), lb->text);
        int len = (int)strlen(text);
        const int room = a.w / (s_basemap_busy?4:3);
        if (len > room) {
            len = room;
            while (len > 4 && text[len] != ' ' && text[len - 1] != ' ')
                len--;
            while (len > 1 && text[len - 1] == ' ') len--;
        }
        if (len > a.w) continue;

        /* Under the dot when there is room, then over it, then beside it. */
        int top = cx - len / 2;
        if (top < 0) top = 0;
        if (top + len > a.w) top = a.w - len;
        const int spot[6][2] = { { top, cy + 1 }, { top, cy - 1 }, { cx + 2, cy },
                                 { cx - 1 - len, cy }, { top, cy + 2 }, { top, cy - 2 } };
        int x0=0,y=0;s_tier=1;
        bool placed=map_label_choose(&s_label_history,map_label_key(text,1+s_view),
            cx,cy,len,1,spot,2,6,esp_timer_get_time(),basemap_label_slot_free,&a,&x0,&y);
        if(!placed && lead) {
            s_tier=2;
            placed=nearby_slot(a,cx,cy,len,1,a.w+a.h,&x0,&y);
        }
        s_tier=0;if(!placed) continue;

        if(dot_free && (cy!=y || cx<x0 || cx>=x0+len)) {
            glass(sf, a, a.x + cx, a.y + cy, '.', dot);
            box_take(cx, cx, cy);
        }
        ls_ink_text(sf, a, a.x + x0, a.y + y, text, len, attr);
        box_take(x0, x0 + len - 1, y);
#ifdef LS_MAP_AUDIT
        audit_label(x0, y, len);
#endif
        drawn++; s_probe_labels++;
    }
}

/* CartoCore publishes names separately from its clean terrain frame. Keep the
 * marker/text reservations, relocate whole names, then protect them from ring
 * scales and the centre reticle. No glass: spaces also get a solid dark plate. */
static EXT_RAM_BSS_ATTR ls_carto_label s_carto_labels[LS_CARTO_LABEL_MAX];
#ifdef LS_MAP_AUDIT
int ls_map_carto_low_masked(void) { return s_carto_low_masked; }
int ls_map_carto_label_audit(void) { return s_carto_audit_bad; }
static int carto_audit_cells(const tui_surface *sf) {
    int bad=0;
    for(size_t i=0;i<s_carto_audit_count;i++) {
        const ls_carto_label *l=&s_carto_labels[i];
        for(int k=0;l->text[k];k++) {
            tui_cell c=sf->back[l->y*sf->w+l->x+k];
            if(c.ch!=l->text[k] || c.attr!=l->attr || TUI_ATTR_BG(c.attr)!=TUI_BLACK ||
               !(TUI_ATTR_FG(c.attr)&TUI_BRIGHT)) bad++;
        }
    }
    return bad;
}
#endif
/* The names of a picture shown for another view (map_warp_t), moved with it,
   each by its middle: a pane of a.w x a.h cells over a pw x ph picture. */
static size_t labels_warped(ls_carto_label *l,size_t n,tui_rect a,int pw,int ph,map_warp_t w) {
    size_t kept=0;
    for(size_t i=0;i<n;i++) {
        ls_carto_label m=l[i];
        const int len=(int)strlen(m.text),half=len/2;
        const double sx=(m.x+half+0.5)*pw/a.w,sy=(m.y+0.5)*ph/a.h;
        m.x=(int16_t)((int)floor((sx-w.ax)/w.k*a.w/pw)-half);
        m.y=(int16_t)floor((sy-w.ay)/w.k*a.h/ph);
        if(m.y<0 || m.y>=a.h || m.x<=-len || m.x>=a.w) continue;
        l[kept++]=m;
    }
    return kept;
}
static void carto_name(tui_surface *sf,tui_rect a,ls_carto_label *l,int x,int y,int len) {
    l->attr=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);
    for(int k=0;k<len;k++) {
#ifdef LS_MAP_AUDIT
        int prio=ls_ink_cell_prio(x+k,y);if(prio>0 && prio<5) s_carto_low_masked++;
#endif
        tui_put_char(sf,a,a.x+x+k,a.y+y,l->text[k],l->attr);
    }
    box_take(x,x+len-1,y);s_probe_labels++;
#ifdef LS_MAP_AUDIT
    audit_label(x,y,len);l->x=a.x+x;l->y=a.y+y;
#endif
}

static void prepare_carto_labels(tui_surface *sf,tui_rect a) {
    size_t n=ls_carto_map_labels(s_carto_labels,LS_CARTO_LABEL_MAX,a.w,a.h);
    map_warp_t held;
    if((!n || pinch_scale!=1) && cc_picture() && s_pic_have && s_pic_built && s_pic_w>0 && s_pic_h>0) {
        /* A picture moved or scaled while its successor renders: its names
           ride along. Dropped while zoomed, they blinked out on every step. */
        if(!n) n=ls_carto_map_labels_held(s_carto_labels,LS_CARTO_LABEL_MAX,a.w,a.h);
        n=labels_warped(s_carto_labels,n,a,s_pic_w,s_pic_h,s_pic_warp);
    } else if(!n && !cc_picture() && ls_carto_map_held_warp(&held.ax,&held.ay,&held.k)) {
        n=ls_carto_map_labels_held(s_carto_labels,LS_CARTO_LABEL_MAX,a.w,a.h);
        n=labels_warped(s_carto_labels,n,a,a.w*2,a.h*4,held);
    }
#ifdef LS_MAP_AUDIT
    s_carto_audit_count=n;
#endif
    s_mf_lc=(int)n;
    /* Reserve regional names after mandatory tags, before ordinary
       captions. Keep symbols and the card clear even in dense traffic. */
    for(size_t i=0;i<n;i++) {
        ls_carto_label *l=&s_carto_labels[i];
        if(l->label_class) continue;
        int len=strlen(l->text),x,y;
        s_tier=2;
        if(len<=a.w && nearby_slot(a,l->x+len/2,l->y,len,1,a.w+a.h,&x,&y))
            carto_name(sf,a,l,x,y,len);
        else l->text[0]=0;
        s_tier=0;
    }
}

static void draw_carto_labels(tui_surface *sf,tui_rect a) {
    size_t n=s_mf_lc;
    /* Rank once per publication. Former winners get first choice within
       their class, then a stable name key breaks ties across tile order.
       A held crop can drop candidates, so it has no reusable ordering. */
    static EXT_RAM_BSS_ATTR uint32_t keys[LS_CARTO_LABEL_MAX], prior[LABELS_DRAWN_MAX];
    LS_PLAIN_STATIC(keys);
    LS_PLAIN_STATIC(prior);
    static EXT_RAM_BSS_ATTR uint8_t rank[LS_CARTO_LABEL_MAX], order[LS_CARTO_LABEL_MAX];
    static uint32_t serial;
    static int previous, count, view;
    const uint32_t frame=ls_carto_map_fresh() ?
        (cc_picture()?s_pic_serial:ls_carto_map_frame_serial()) : 0;
    if(!frame || serial!=frame || count!=(int)n || view!=(int)s_view) {
        serial=frame;count=(int)n;view=s_view;
        for(size_t i=0;i<n;i++) {
            keys[i]=map_label_key(s_carto_labels[i].text,1+s_view);
            rank[i]=2*s_carto_labels[i].label_class+1;
            for(int k=0;k<previous;k++) if(prior[k]==keys[i]) {rank[i]--;break;}
            int j=i;
            while(j>0) {
                int p=order[j-1];
                if(rank[p]<rank[i] || (rank[p]==rank[i] && keys[p]<=keys[i])) break;
                order[j--]=p;
            }
            order[j]=i;
        }
    }
    const int64_t now=esp_timer_get_time();
    if(frame) previous=0;
    int drawn=s_probe_labels,minor=0,cap=map_label_cap(a);
    /* At regional scale leave room in the six-name budget on both
       sides of the centre rather than filling it from one corner. */
    uint8_t sides[3]={0};
    const bool wide=ls_map_zoom()==8 && a.w>=2*a.h && cap==6;
    for(size_t i=0;i<n;i++) {
        ls_carto_label *l=&s_carto_labels[order[i]];
        if(!l->label_class) continue;
        int len=(int)strlen(l->text),x=0,y=0;
        if(drawn>=cap || (l->label_class>=4 && minor>=(s_basemap_busy?2:4))) { l->text[0]=0;continue; }
        int side=(l->x+len/2)*3/a.w;
        if(side<0 || side>2) side=1;
        if(wide && sides[side]>=2) { l->text[0]=0;continue; }
        int room=a.w/(s_basemap_busy?3:2);
        if(len>room) { len=room;while(len>4 && l->text[len]!=' ') len--;l->text[len]=0; }
        int spots[9][2]={{l->x,l->y},{l->x,l->y+1},{l->x,l->y-1},
            {l->x,l->y+2},{l->x,l->y-2},{l->x+2,l->y},{l->x-2,l->y},
            {l->x+1,l->y+1},{l->x-1,l->y-1}};
        s_tier=1;
        const uint32_t key=keys[order[i]];
        bool placed=map_label_choose(&s_label_history,key,
            l->x,l->y,len,1,spots,2,9,now,
            l->label_class<=3 ? label_slot_free : basemap_label_slot_free,&a,&x,&y);
        /* Town and water names may cross faint range rings. Protected
           symbols and live text remain hard exclusions. */
        if(!placed && l->label_class<=3)
            placed=nearby_slot(a,l->x+len/2,l->y,len,1,5,&x,&y);
        s_tier=0;
        const bool retained=placed || map_label_held(&s_label_history,key);
        if(frame && retained) prior[previous++]=key;
        if(!placed) {
            /* Held names keep their share: a lesser one must not flash in. */
            if(retained) { drawn++;if(l->label_class>=4) minor++; }
            l->text[0]=0;continue;
        }
        carto_name(sf,a,l,x,y,len);
        sides[side]++;drawn++;if(l->label_class>=4) minor++;
    }
}

/* ----------------------------------------------------------- projection -- */

/* Latitude to the web mercator y the tiles are cut in, as a fraction of the
   world. Not the equirectangular approximation ls_geo uses: that is fine for
   a range and a bearing between two nearby points and wrong for placing a
   pixel on a projected tile. */
static double merc_y(double lat)
{
    if (lat >  85.05) lat =  85.05;
    if (lat < -85.05) lat = -85.05;
    const double r = lat * M_PI / 180.0;
    return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0;
}

static double world_px(void)
{
    const int tp = ls_map_tile_px() > 0 ? ls_map_tile_px() : 256;
    return pinch_scale*(double)(cartocore_view()?256:tp) * ldexp(1.0, ls_map_zoom());
}

/* Where a coordinate lands in the rendered frame, in frame pixels, on or
   off the frame. False only for a coordinate that is not on the map. */
static bool frame_px(double lat, double lon, int pw, int ph, double *fx, double *fy)
{
    if (!isfinite(lat) || !isfinite(lon) || fabs(lat) > 85 || fabs(lon) > 180) return false;
    double clat = 0, clon = 0;
    ls_map_get_center(&clat, &clon);
    static double last_lat = 999, centre_y;
    if (last_lat != clat) { centre_y = merc_y(clat); last_lat = clat; }
    const double world = world_px();
    double delta = (lon - clon) / 360.0;
    if (delta > 0.5) delta -= 1;
    if (delta < -0.5) delta += 1;
    *fx = pw / 2.0 + delta * world;
    *fy = ph / 2.0 + (merc_y(lat) - centre_y) * world;
    return true;
}

/* The other way: a frame pixel back to a coordinate. */
static void frame_ll(double fx, double fy, int pw, int ph, double *lat, double *lon)
{
    double clat = 0, clon = 0;
    ls_map_get_center(&clat, &clon);
    const double world = world_px();
    double nx = (clon + 180.0) / 360.0 + (fx - pw / 2.0) / world;
    double ny = merc_y(clat) + (fy - ph / 2.0) / world;
    nx -= floor(nx);
    if (ny < 0) ny = 0;
    if (ny > 1) ny = 1;
    *lon = nx * 360.0 - 180.0;
    *lat = atan(sinh(M_PI * (1.0 - 2.0 * ny))) * 180.0 / M_PI;
}

/* Metres of ground per frame pixel at the centre. */
static double frame_mpp(void)
{
    double lat = 0, lon = 0;
    ls_map_get_center(&lat, &lon);
    const int tp = cartocore_view()?256:ls_map_tile_px();
    return 156543.03392 / pinch_scale * cos(lat * M_PI / 180.0) / ldexp(1.0, ls_map_zoom())
           * (256.0 / (double)(tp > 0 ? tp : 256));
}

/* Frame pixels to canvas dots: two across and three down per cell. */
static void px_dot(double fx, double fy, int *dx, int *dy)
{
    *dx = (int)floor(fx * 2.0 / sub_x());
    *dy = (int)floor(fy * 3.0 / sub_y());
}

/* Where a coordinate lands in the rendered frame, in cells of `a`. False when
   it is off the pane. */
static bool map_cell_of(double lat, double lon, tui_rect a, int pw, int ph,
                        int *cx, int *cy)
{
    double fx, fy;
    if (!frame_px(lat, lon, pw, ph, &fx, &fy)) return false;
    if (fx < 0 || fy < 0 || fx >= pw || fy >= ph) return false;
    *cx = (int)(fx / sub_x());
    *cy = (int)(fy / sub_y());
    return (*cx >= 0 && *cy >= 0 && *cx < a.w && *cy < a.h);
}

/* Where this receiver is: a fresh fix, or the saved home. */
static bool receiver_at(double *lat, double *lon, bool *live)
{
    if (s_receiver_fresh) {
        *lat = s_receiver.lat_deg; *lon = s_receiver.lon_deg;
        if (live) *live = true;
        return true;
    }
    float hl, ho;
    if (settings_get_home(&hl, &ho) && fabs(hl) <= 85 && fabs(ho) <= 180) {
        *lat = hl; *lon = ho;
        if (live) *live = false;
        return true;
    }
    return false;
}

static void refresh_receiver(int64_t now)
{
    ls_gps_get(&s_receiver);
    s_receiver_fresh = s_receiver.fix && s_receiver.last_fix_us > 0 &&
        now >= s_receiver.last_fix_us && now - s_receiver.last_fix_us <= 10000000 &&
        isfinite(s_receiver.lat_deg) && fabs(s_receiver.lat_deg) <= 85 &&
        isfinite(s_receiver.lon_deg) && fabs(s_receiver.lon_deg) <= 180;
}

/* Range and bearing in the words the card and the lists use. */
static void range_words(char *out, size_t cap, double lat0, double lon0, double lat1, double lon1)
{
    double brg = 0, m = 0;
    ls_geo_bearing_range(lat0, lon0, lat1, lon1, &brg, &m);
    const bool miles = ls_units_imperial();
    const double far = m / (miles ? LS_GEO_M_PER_MILE : 1000);
    if (m < 50) snprintf(out, cap, "here");
    else if (ls_tui_is_square()) snprintf(out, cap, far < 10 ? "%.1f %s %s" : "%.0f %s %s", far, miles ? "mi" : "km", ls_geo_compass(brg));
    else snprintf(out, cap, far < 10 ? "%.1f%s %s %03d" : "%.0f%s %s %03d", far, miles ? "mi" : "km", ls_geo_compass(brg), (int)lround(brg) % 360);
}

/* ------------------------------------------------------------ selection -- */

typedef enum { SEL_NONE = 0, SEL_AIR, SEL_NODE, SEL_MARK, SEL_LINE, SEL_REPORT, SEL_KIT } sel_kind_t;

static sel_kind_t s_sel;
static uint32_t   s_sel_icao;
static char       s_sel_node[17];
static int        s_sel_index;          /* marker or line */
static mk_ref     s_sel_ref;            /* SEL_KIT: anything else on the map, or a place */
static int64_t    s_lock_us;            /* when the lock-on began */
static bool       s_track;              /* keep the selection in view */
static bool       s_card_hidden;
static bool s_delete_armed;
static uint32_t s_arrival_id;
static int64_t s_arrival_us;

static void select_none(void)
{
    s_delete_armed=false;
    s_controls_hidden=false;
    s_sel = SEL_NONE;
    s_track = false;
}

static void select_air(uint32_t icao)
{
    s_delete_armed=false;
    s_controls_hidden=false;
    s_sel = SEL_AIR;
    s_sel_icao = icao;
    adsb_select_set_icao(icao);
    s_lock_us = esp_timer_get_time();
}

static void select_node(const char *id)
{
    s_delete_armed=false;
    s_controls_hidden=false;
    s_sel = SEL_NODE;
    snprintf(s_sel_node, sizeof(s_sel_node), "%s", id);
    s_lock_us = esp_timer_get_time();
}

static void select_ref(const mk_ref *r)
{
    if (r->kind == MK_AIR) { select_air((uint32_t)r->id); return; }
    if (r->kind == MK_NONE) { select_none(); return; }
    s_delete_armed=false;
    s_controls_hidden=false;
    s_card_hidden=false;
    if (s_sel != SEL_KIT || s_sel_ref.kind != r->kind || s_sel_ref.id != r->id) s_track = false;
    s_sel = SEL_KIT;
    s_sel_ref = *r;
    s_lock_us = esp_timer_get_time();
}

static void select_mark(sel_kind_t kind, int index)
{
    s_delete_armed=false;
    s_controls_hidden=false;
    s_sel = kind;
    s_sel_index = index;
    s_lock_us = esp_timer_get_time();
}

/* The existing MAP key bar owns both tap and shortcut dispatch. Only the
 * current context is materialised; no extra screen or persistent UI table. */
static EXT_RAM_BSS_ATTR ls_quick_t s_context[16];
static EXT_RAM_BSS_ATTR const char *s_context_args[16];
static char s_sheet_keys[16];        /* the bottom sheet's keys, in its order */
static int s_context_n;
static void context_add(const char *label,const char *command,char shortcut)
{
    int i=s_context_n++;
    s_context_args[i]=command;
    s_context[i]=(ls_quick_t){.label=label,.kind=LS_QUICK_ACTION,
        .min_rows=5,.max_columns=5,.action="map.context",.choices=&s_context_args[i],.nchoices=1,.key=shortcut,
        .danger=s_delete_armed && command[0]=='v'};
}
static bool selected_received(void)
{
    const ls_mark_t *m=s_sel==SEL_MARK ? ls_marks_at(s_sel_index) : NULL;
    const ls_sketch_t *l=s_sel==SEL_LINE ? ls_sketch_at(s_sel_index) : NULL;
    return (m && m->origin.received) || (l && l->origin.received);
}
static mk_ref sel_ref(void);
/* The square glass: a line being drawn, a thing picked, a ruler or a time has
   its keys in sight; the rest are on the sheet. */
static bool square_keys(void)
{
    return ls_sketch_drawing() || s_sel != SEL_NONE || (ls_kit() && ls_kit()->title());
}
static void zoom_add(void)
{
    if(!s_desk_window) return;
    s_context[s_context_n++]=QUICK[0];
    s_context[s_context_n++]=QUICK[1];
}
static const ls_quick_t *quick_table(int *n)
{
    if(ls_sketch_drawing()) { *n=N_QUICK_DRAW-(ls_tui_is_square() && !s_desk_window?2:0);return QUICK_DRAW; }
    s_context_n=0;
    const ls_mapkit *kit=ls_kit();
    if(kit) {
        /* What the kit has open, or has keys for: a time, a ruler, a card. */
        static EXT_RAM_BSS_ATTR mk_key keys[8];
        static EXT_RAM_BSS_ATTR char cmd[8][2];
        const mk_ref r=sel_ref();
        const int k=kit->keys(&r,keys,8);
        for(int i=0;i<k;i++) {
            if(i==k-1) zoom_add();            /* the way out stays last */
            cmd[i][0]=keys[i].cmd;cmd[i][1]=0;
            context_add(keys[i].label,cmd[i],keys[i].cmd);
        }
        if(k) { *n=s_context_n;return s_context; }
    }
    if(s_sel==SEL_MARK || s_sel==SEL_LINE) {
        if(selected_received()) context_add("SAVE","w",'w');
        else {
            context_add("PREV","p",'p');context_add("NEXT","j",'j');
            context_add("RENAME","e",'e');
            if(s_sel==SEL_MARK) {
                context_add("MOVE HERE","m",'m');
                int cols;
                ls_tui_geometry(&cols,NULL,NULL,NULL);
                if (cols < 54) s_context[s_context_n-1].max_columns=4;
            }
        }
        context_add(s_delete_armed ? "SURE?" : "DELETE","v",'v');
        if(!selected_received()) context_add("SEND","s",'s');
        context_add("DONE","q",'q');
    } else if(s_sel==SEL_REPORT) {
        context_add("DONE","q",'q');
    } else if(s_sel==SEL_NODE) {
        context_add("MESSAGE","c",'c');
        if(kit) context_add("MEASURE","y",'y');
        zoom_add();
        context_add("DONE","q",'q');
    } else if(s_sel==SEL_AIR) {
        context_add("FOLLOW","g",'g');
        if(kit) context_add("MEASURE","y",'y');
        zoom_add();
        context_add("DONE","q",'q');
    } else {
        int gc=0,gr,gw,gh;
        ls_tui_geometry(&gc,&gr,&gw,&gh);
        /* Under 50 columns five names do not fit; MARK is on a tapped place's card. */
        const char *bar=s_desk_window || ls_tui_is_square() ? BAR_LONG + (s_desk_window ? 0 : 2) : gc && gc<50 && kit ? "gywo" : BAR;
        /* The square has + and - on the glass. */
        for(const char *p=bar;*p;p++) {
            if(!kit && (*p=='y' || *p=='w')) continue;
            for(int i=0;i<N_QUICK;i++) if(QUICK[i].key==*p) { s_context[s_context_n]=QUICK[i];s_context[s_context_n++].min_rows=5; }
        }
        if(ls_tui_is_square() && !s_desk_window) context_add("SELECT","j",'j');
    }
    *n=s_context_n;return s_context;
}

/* Go there: centre on it, and start the lock-on so the eye finds it. */
static void jump_to(double lat, double lon)
{
    s_track=false;
    ls_map_follow_set(false);
    ls_map_center(lat, lon);
    s_lock_us = esp_timer_get_time();
}

/* What the last frame drew and where, so a tap selects what is on the
   glass. Cells are absolute. */
typedef enum { HIT_AIR = 1, HIT_NODE, HIT_MARK, HIT_LINE, HIT_REPORT, HIT_KIT = 0x20, HIT_EDGE = 0x80 } hit_kind_t;
typedef struct { int16_t x, y, x1, y1; uint8_t kind; uint32_t id; double lat, lon; } hit_t;
#if defined(LS_CARTOCORE_HOST) || CONFIG_LS_DEV_CONSOLE
#define HITS_MAX 320
#else
#define HITS_MAX 96
#endif
EXT_RAM_BSS_ATTR static hit_t s_hits[HITS_MAX];
static int s_nhits;

static void hit_add(int x, int y, uint8_t kind, uint32_t id, double lat, double lon)
{
    if (s_nhits >= HITS_MAX) return;
    s_hits[s_nhits++] = (hit_t){ (int16_t)x, (int16_t)y, (int16_t)x, (int16_t)y, kind, id, lat, lon };
}

/* Where the last label went, absolute cells, so the label itself can be
   tapped: a name is a bigger target than the shape beside it. */
static tui_rect s_label_rect;

static void hit_label(uint8_t kind, uint32_t id, double lat, double lon)
{
    if (s_label_rect.h <= 0 || s_nhits >= HITS_MAX) return;
    const tui_rect r = s_label_rect;
    s_hits[s_nhits++] = (hit_t){ (int16_t)r.x, (int16_t)r.y, (int16_t)(r.x + r.w - 1),
                                 (int16_t)(r.y + r.h - 1), kind, id, lat, lon };
}

/* ------------------------------------------------------------- symbols -- */

/* Aircraft are plain shapes: an arrowhead along the track for anything
   with wings, and a ring, a diamond or a square for the few that are not.
   A shape is a filled outline in dot units, nose to the north, turned to
   the heading and sampled back onto the dot grid four times a dot. Only the
   right half is written; the left is its mirror. */
typedef struct { float x, y; } pt_t;

static const pt_t SHAPE_ARROW[] = {
    { 0.0f, -3.4f }, { 2.8f, 2.8f }, { 0.0f, 1.2f },
};
static const pt_t SHAPE_DIAMOND[] = {
    { 0.0f, -2.6f }, { 2.0f, 0.0f }, { 0.0f, 2.6f },
};
static const pt_t SHAPE_SQUARE[] = {
    { 0.0f, -2.0f }, { 2.0f, -2.0f }, { 2.0f, 2.0f }, { 0.0f, 2.0f },
};

static void silhouette(int cx, int cy, const pt_t *half, int n, double deg, double scale,
                       uint8_t attr, uint8_t prio)
{
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    /* The silhouette is independent of position, selection and ink.
       Reuse the exact supersampled offsets for steady courses. A larger
       future shape just falls through and is never kept partially. */
    typedef struct {
        const pt_t *shape;
        double heading,scale;
        int cw,ch,n,count;
        int8_t dx[80],dy[80];
    } stamp;
    static EXT_RAM_BSS_ATTR stamp stamps[4];
    static unsigned next;
    for(unsigned i=0;i<4;i++) {
        const stamp *m=stamps+i;
        if(m->shape!=half || m->n!=n || m->heading!=deg || m->scale!=scale ||
           m->cw!=cw || m->ch!=ch) continue;
        for(int k=0;k<m->count;k++)
            ls_ink_dot(cx+m->dx[k],cy+m->dy[k],attr,prio);
        return;
    }
    stamp *out=stamps+(next++%4);
    out->shape=half; out->heading=deg; out->scale=scale;
    out->cw=cw; out->ch=ch; out->n=n; out->count=0;
    /* A dot is cw/2 wide and ch/3 tall; the outline is in dot widths.
       Single precision throughout: this part has no double FPU. */
    const float asp = (ch > 0 && cw > 0) ? (ch / 3.0f) / (cw / 2.0f) : 1.1f;
    const float r = (float)deg * 0.017453293f, c = cosf(r), sn = sinf(r);
    const float sc = (float)scale;
    float ox[16], oy[16];
    const int total = 2 * n < 16 ? 2 * n : 16;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (int i = 0; i < total; i++) {
        const pt_t p = i < n ? half[i] : (pt_t){ -half[total - 1 - i].x, half[total - 1 - i].y };
        const float mx = p.x * sc, my = p.y * sc;
        ox[i] = mx * c - my * sn;
        oy[i] = (mx * sn + my * c) / asp;
        if (ox[i] < x0) x0 = ox[i];
        if (ox[i] > x1) x1 = ox[i];
        if (oy[i] < y0) y0 = oy[i];
        if (oy[i] > y1) y1 = oy[i];
    }
    for (int j = (int)floorf(y0); j <= (int)ceilf(y1); j++)
        for (int i = (int)floorf(x0); i <= (int)ceilf(x1); i++) {
            int hits = 0;
            for (int k = 0; k < 4; k++) {
                const float x = i + ((k & 1) ? 0.25f : -0.25f);
                const float y = j + ((k & 2) ? 0.25f : -0.25f);
                bool in = false;
                for (int a = 0, b = total - 1; a < total; b = a++)
                    if ((oy[a] > y) != (oy[b] > y) &&
                        x < (ox[b] - ox[a]) * (y - oy[a]) / (oy[b] - oy[a]) + ox[a]) in = !in;
                if (in) hits++;
            }
            if (hits >= 2) {
                ls_ink_dot(cx+i,cy+j,attr,prio);
                if(out->count>=80 || i<-128 || i>127 || j<-128 || j>127) out->shape=NULL;
                else { out->dx[out->count]=i; out->dy[out->count++]=j; }
            }
        }
}

typedef enum { SYM_KIND_JET, SYM_KIND_HEAVY, SYM_KIND_LIGHT, SYM_KIND_ROTOR,
               SYM_KIND_BALLOON, SYM_KIND_UAV, SYM_KIND_VEHICLE } sym_kind_t;

static sym_kind_t sym_for(const adsb_aircraft_t *ac)
{
    const int tc = ac->emitter_tc, ca = ac->emitter_ca;
    if (tc == 4) {
        if (ca == 1 || ca == 2) return SYM_KIND_LIGHT;
        if (ca == 4 || ca == 5) return SYM_KIND_HEAVY;
        if (ca == 7) return SYM_KIND_ROTOR;
        return SYM_KIND_JET;
    }
    if (tc == 3) {
        if (ca == 1 || ca == 4) return SYM_KIND_LIGHT;
        if (ca == 2 || ca == 3) return SYM_KIND_BALLOON;
        if (ca == 6) return SYM_KIND_UAV;
        return SYM_KIND_JET;
    }
    if (tc == 2 && ca >= 1 && ca <= 3) return SYM_KIND_VEHICLE;
    return SYM_KIND_JET;
}

#define SIL(a) (a), (int)(sizeof(a) / sizeof((a)[0]))

/* One aircraft centred on dot (cx, cy); `size` 1 is the normal arrowhead,
   smaller for a wide or crowded view. */
static void air_symbol(int cx, int cy, sym_kind_t k, int heading, uint8_t attr, uint8_t prio,
                       double size)
{
    switch (k) {
    case SYM_KIND_HEAVY: silhouette(cx, cy, SIL(SHAPE_ARROW), heading, 1.25 * size, attr, prio); break;
    case SYM_KIND_LIGHT: silhouette(cx, cy, SIL(SHAPE_ARROW), heading, 0.8 * size, attr, prio); break;
    case SYM_KIND_UAV:   silhouette(cx, cy, SIL(SHAPE_DIAMOND), 0, size, attr, prio); break;
    case SYM_KIND_VEHICLE: silhouette(cx, cy, SIL(SHAPE_SQUARE), 0, size, attr, prio); break;
    case SYM_KIND_BALLOON:
        ls_ink_ellipse(cx, cy, 2, 2, attr, prio, 0);
        break;
    case SYM_KIND_ROTOR: {
        /* A ring with a tick for the way it is going. */
        const float r = heading * 0.017453293f;
        ls_ink_ellipse(cx, cy, 2, 2, attr, prio, 0);
        ls_ink_dot(cx, cy, attr, prio);
        ls_ink_line(cx, cy, cx + (int)lrintf(4.0f * sinf(r)), cy - (int)lrintf(3.6f * cosf(r)), attr, prio, 0);
        break;
    }
    default: silhouette(cx, cy, SIL(SHAPE_ARROW), heading, size, attr, prio); break;
    }
}

/* Claim the cells a symbol of radius r dots covers, so no label lands on it. */
static void claim_dots(int cx, int cy, int r, int aw, int ah)
{
    int x0 = (cx - r) / 2, x1 = (cx + r) / 2;
    int y0 = (cy - r) / 3, y1 = (cy + r) / 3;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= aw) x1 = aw - 1;
    if (y1 >= ah) y1 = ah - 1;
    for (int y = y0; y <= y1; y++) ls_ink_reserve(x0, x1, y);
}

/* A ring that grows outward from a fresh report, then starts again. A
   report, not an accuracy: it says "just heard" and nothing about where. */
static void ping_ring(int cx, int cy, uint8_t attr, int period_ms)
{
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    const int step = ls_motion_phase(5, period_ms);
    const double r_px = (1.5 + step) * (cw > 0 ? cw : 10);
    const int rx = (int)lround(r_px / ((cw > 0 ? cw : 10) / 2.0));
    const int ry = (int)lround(r_px / ((ch > 0 ? ch : 17) / 3.0));
    /* A pulse: it changes every step, so it must not move a place name. */
    ls_ink_pulse(true);
    ls_ink_ellipse(cx, cy, rx, ry, attr, 1, step < 2 ? -2 : -3);
    ls_ink_pulse(false);
}

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }

/* Corner brackets closing in on a target of radius r dots: wide and fast at
   the moment of selection, then a steady frame. A cell has one colour and
   one glyph, so a bracket dot in a symbol's cell repainted and reshaped that
   symbol. The brackets settle in the cells just outside the target's own,
   and are drawn after every symbol, skipping any cell one holds. */
static struct { bool on; int x0, y0, x1, y1; uint8_t attr; } s_brackets;

static void lock_brackets(int cx, int cy, int r, uint8_t attr, int64_t now)
{
    double t = (double)(now - s_lock_us) / 700000.0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    const double ease = 1.0 - (1.0 - t) * (1.0 - t);
    const int grow = (int)lround(12 * (1.0 - ease));
    s_brackets.x0 = 2 * floor_div(cx - r, 2) - 1 - grow;
    s_brackets.x1 = 2 * floor_div(cx + r, 2) + 2 + grow;
    s_brackets.y0 = 3 * floor_div(cy - r, 3) - 1 - grow;
    s_brackets.y1 = 3 * floor_div(cy + r, 3) + 3 + grow;
    s_brackets.attr = attr;
    s_brackets.on = true;
}

static void bracket_dot(int x, int y)
{
    const int p = x < 0 || y < 0 ? 0 : ls_ink_cell_prio(x / 2, y / 3);
    if (x < 0 || y < 0 || (p >= 5 && p < 9)) return;
    ls_ink_dot(x, y, s_brackets.attr, 9);
}

static void brackets_canvas(void)
{
    if (!s_brackets.on) return;
    s_brackets.on = false;
    const int arm = 3;
    for (int sx = -1; sx <= 1; sx += 2)
        for (int sy = -1; sy <= 1; sy += 2) {
            const int x = sx < 0 ? s_brackets.x0 : s_brackets.x1;
            const int y = sy < 0 ? s_brackets.y0 : s_brackets.y1;
            for (int k = 0; k <= arm; k++) {
                bracket_dot(x - sx * k, y);
                if (k) bracket_dot(x, y - sy * k);
            }
        }
}

/* Where full size symbols already are, this frame: aircraft and nodes
   both, so one never sits full size on the other. */
#include "map_nyc.h"
#define PLACED_MAX (MAP_AIR_CAP + LS_MESH_MAX_PEERS)
static EXT_RAM_BSS_ATTR int16_t s_placed_x[PLACED_MAX], s_placed_y[PLACED_MAX];
static int     s_nplaced;

static bool crowded_at(int dx, int dy)
{
    for (int k = 0; k < s_nplaced; k++)
        if (abs(s_placed_x[k] - dx) < 8 && abs(s_placed_y[k] - dy) < 7) return true;
    if (s_nplaced < PLACED_MAX) { s_placed_x[s_nplaced] = (int16_t)dx; s_placed_y[s_nplaced] = (int16_t)dy; s_nplaced++; }
    return false;
}

/* ------------------------------------------------------------- aircraft -- */

#define AIRCRAFT_SHOW_US   LS_MAP_AIR_SHOW_US
#define AIRCRAFT_FRESH_US   (30 * 1000000LL)
#define AIRCRAFT_RECKON_US LS_MAP_AIR_RECKON_US

typedef struct {
    bool     on;             /* has a position worth drawing */
    bool     inside;         /* on the pane */
    int      slot;
    double   lat, lon;       /* where it is drawn, reckoned forward */
    double   fx, fy;         /* frame pixels */
    int      dx, dy;         /* canvas dots */
    uint8_t  hue;
    bool     fresh, emergency;
    bool     compact;        /* drawn as the small arrowhead */
    int      squawk;
    unsigned age_s;
} air_view_t;

EXT_RAM_BSS_ATTR static air_view_t     s_air[MAP_AIR_CAP];
EXT_RAM_BSS_ATTR static ls_map_glide_t s_air_glide[MAP_AIR_CAP];
EXT_RAM_BSS_ATTR static adsb_trail_pt_t s_trail[ADSB_TRAIL_N];

/* A trail's dots, kept until the trail or the view changes: projecting
   every point every frame was most of a frame's time on this part. */
typedef struct {
    uint32_t icao;
    int      n, pw, ph, zoom;
    int64_t  newest;
    double   clat, clon;
    int16_t  x[ADSB_TRAIL_N], y[ADSB_TRAIL_N];
    int64_t  ts[ADSB_TRAIL_N];
} trail_dots_t;
EXT_RAM_BSS_ATTR static trail_dots_t s_trail_dots[ADSB_MAX_TRACKED];
EXT_RAM_BSS_ATTR static int s_trail_kept[ADSB_MAX_TRACKED];

static const trail_dots_t *trail_dots(int slot, uint32_t icao, int pw, int ph)
{
    trail_dots_t *t = &s_trail_dots[slot];
    const int n = adsb_state_trail(slot, s_trail, ADSB_TRAIL_N);
    double clat, clon;
    ls_map_get_center(&clat, &clon);
    const int64_t newest = n ? s_trail[n - 1].ts_us : 0;
    if (t->icao == icao && t->n == n && t->newest == newest && t->pw == pw && t->ph == ph &&
        t->zoom == ls_map_zoom() && t->clat == clat && t->clon == clon)
        return t;
    t->icao = icao; t->n = 0; t->newest = newest; t->pw = pw; t->ph = ph;
    t->zoom = ls_map_zoom(); t->clat = clat; t->clon = clon;
    for (int i = 0; i < n; i++) {
        double fx, fy;
        if (!frame_px(s_trail[i].lat, s_trail[i].lon, pw, ph, &fx, &fy)) continue;
        int qx, qy;
        px_dot(fx, fy, &qx, &qy);
        if (qx < -32000 || qx > 32000 || qy < -32000 || qy > 32000) continue;
        t->x[t->n] = (int16_t)qx; t->y[t->n] = (int16_t)qy; t->ts[t->n] = s_trail[i].ts_us;
        t->n++;
    }
    /* Keyed on the input count, so an unchanged trail is recognised even
       when a point fell off the pane. */
    const int kept = t->n;
    t->n = n;
    t->x[0] = kept > 0 ? t->x[0] : 0;
    t->newest = newest;
    s_trail_kept[slot] = kept;
    return t;
}

static uint8_t air_band(int altitude)
{
    return altitude < 5000 ? TUI_YELLOW : altitude < 20000 ? TUI_GREEN : TUI_CYAN;
}

static bool squawk_emergency(int sq) { return sq == 7500 || sq == 7600 || sq == 7700; }

/* The speed leader's reach, the same for every aircraft in view so their
   lengths compare: the time a 300 kt aircraft takes to cross about six
   cells, rounded to a time worth reading. */
static int s_vector_s;

static int vector_seconds(void)
{
    const double mpp = frame_mpp();
    if (!(mpp > 0)) return 60;
    const double px_per_s = 300.0 * LS_GEO_M_PER_NM / 3600.0 / mpp;
    const double want = 6.0 * sub_x() / px_per_s;
    static const int NICE[] = { 10, 15, 30, 60, 120, 180, 300, 600, 900 };
    int best = NICE[0];
    for (unsigned i = 0; i < sizeof(NICE) / sizeof(NICE[0]); i++)
        if (fabs(NICE[i] - want) < fabs(best - want)) best = NICE[i];
    return best;
}

/* Reuse projected coordinates only within an identical viewport. The live
 * radio has a moving clock, while a recorded snapshot has one sample time. */
typedef struct {
    double lat,lon,world;
    int pw,ph,sx,sy;
    int64_t revision;
    uint32_t selected;
} projection_key;
static bool same_projection(projection_key *last,int pw,int ph,int64_t revision)
{
    double lat,lon,world=world_px();
    ls_map_get_center(&lat,&lon);
    int sx=sub_x(),sy=sub_y();
    uint32_t selected=s_sel==SEL_AIR?s_sel_icao:0;
    if(last->revision==revision && last->selected==selected &&
       last->lat==lat && last->lon==lon && last->world==world &&
       last->pw==pw && last->ph==ph && last->sx==sx && last->sy==sy) return true;
    *last=(projection_key){lat,lon,world,pw,ph,sx,sy,revision,selected};
    return false;
}
static int s_air_count, s_air_inside;
/* Aircraft off each side: how many, and the nearest. */
static EXT_RAM_BSS_ATTR struct { double d; int slot, n; } away[4];
/* Compact per-projection indices. Only changed projections need to walk
 * every target. Keep off-screen IDs for sticky history, even with air off. */
static EXT_RAM_BSS_ATTR struct {
    uint16_t inside[MAP_AIR_CAP], outside[MAP_AIR_CAP];
    int nout;
    uint32_t id[2*MAP_AIR_CAP+1];
} tracks;
static uint32_t *track_key(uint32_t id)
{
    const unsigned size=sizeof tracks.id / sizeof *tracks.id;
    unsigned index=id%size;
    while(tracks.id[index] && tracks.id[index]!=id)
        if(++index==size) index=0;
    return &tracks.id[index];
}
/* Cache geometry, never attributes. Reuse only when all inputs to
 * dead reckoning and projection match, including on slot recycling. */
static EXT_RAM_BSS_ATTR struct {
    double lat,lon;
    int ns,ew,kt,hdg,seconds,x,y;
} vectors[MAP_AIR_CAP];

static bool (*s_air_shows)(int slot, int64_t now_us);   /* the picture is the ADS-B page's, with its filter */
bool (*ls_map_preview_shows)(int slot, int64_t now_us);
static void air_prepare(tui_rect a, int pw, int ph, int64_t now)
{
#if MAP_NYC
    static EXT_RAM_BSS_ATTR projection_key view;
    if(ny_scene==1) {
        now=ny_air[0].pos_ts_us;
        if(same_projection(&view,pw,ph,now)) return;
    } else view.pw=0;
#endif
    memset(away,0,sizeof away);
    tracks.nout=0;
    memset(tracks.id,0,sizeof tracks.id);
    s_air_count = s_air_inside = 0;
    const uint32_t sel = s_sel == SEL_AIR ? s_sel_icao : 0;
    for (int slot = 0; slot < MAP_AIR_COUNT; slot++) {
        air_view_t *v = &s_air[slot];
        v->on = v->inside = false;
        const adsb_aircraft_t *ac = map_air(slot);
        if (!ac || !ac->active || !ac->pos_valid || ac->pos_ts_us <= 0) continue;
        if (s_air_shows && !s_air_shows(slot, now)) continue;
        const int64_t age = now - ac->pos_ts_us;
        if (age < 0 || age > AIRCRAFT_SHOW_US) continue;
        v->age_s = (unsigned)(age / 1000000);

        double lat = ac->lat, lon = ac->lon;
        int ns = ac->ns_velocity, ew = ac->ew_velocity;
        if (age && !ns && !ew && ac->velocity > 0) {
            ns = (int)lround(ac->velocity * cos(ac->heading * M_PI / 180.0));
            ew = (int)lround(ac->velocity * sin(ac->heading * M_PI / 180.0));
        }
        double rlat, rlon;
        ls_map_dead_reckon(lat, lon, ns, ew, ac->pos_ts_us, now, AIRCRAFT_RECKON_US, &rlat, &rlon);
        ls_map_glide(&s_air_glide[slot], adsb_state_key(ac), ac->pos_ts_us, rlat, rlon, now, &v->lat, &v->lon);

        if (!frame_px(v->lat, v->lon, pw, ph, &v->fx, &v->fy)) continue;
        v->on = true;
        s_air_count++;
        v->slot = slot;
        v->inside = v->fx >= 0 && v->fy >= 0 && v->fx < pw && v->fy < ph;
        if (v->inside) tracks.inside[s_air_inside++]=slot;
        px_dot(v->fx, v->fy, &v->dx, &v->dy);
        v->fresh = age <= AIRCRAFT_FRESH_US;
        v->squawk = map_squawk(slot);
        v->emergency = squawk_emergency(v->squawk);
        uint32_t id=adsb_state_key(ac);
        *track_key(id)=id;
        if(!v->inside && (v->emergency || id==sel)) tracks.outside[tracks.nout++]=slot;
        if(!v->inside && !v->emergency && id!=sel) {
            const double x=v->fx-pw*.5,y=v->fy-ph*.5,d=x*x+y*y;
            const int side=fabs(x)*ph>fabs(y)*pw?x>0:2+(y>0);
            if(!away[side].n++ || d<away[side].d) { away[side].d=d;away[side].slot=slot; }
        }
        const uint8_t band = air_band(ac->altitude);
        v->hue = v->emergency ? (uint8_t)(TUI_RED | TUI_BRIGHT)
               : adsb_state_key(ac) == sel ? (uint8_t)(TUI_WHITE | TUI_BRIGHT)
               : v->fresh ? (uint8_t)(band | TUI_BRIGHT) : LS_DIM_FG;
    }
    (void)a;
}

static void air_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    if (!layer(L_AIR)) return;
    const uint32_t sel = s_sel == SEL_AIR ? s_sel_icao : 0;
    const int vec_s = s_vector_s;

    /* Trails and leaders first, so the symbols sit on them. */
    static EXT_RAM_BSS_ATTR projection_key geometry;
    if(!same_projection(&geometry,pw,ph,0)) memset(vectors,0,sizeof vectors);
    bool trails=layer(L_TRAILS);
#if MAP_NYC
    /* A snapshot has positions and velocities, no previous fixes. */
    if(ny_scene==1) trails=false;
#endif
    bool leaders_only=s_map_crowded && !trails;
    for (int idx=0;idx<(leaders_only?s_air_inside+tracks.nout:MAP_AIR_COUNT);idx++) {
        int slot=!leaders_only ? idx : idx<s_air_inside ? tracks.inside[idx] : tracks.outside[idx-s_air_inside];
        const air_view_t *v = &s_air[slot];
        if (!v->on) continue;
        const adsb_aircraft_t *ac = map_air(slot);
        if (
#if MAP_NYC
            ny_scene!=1 &&
#endif
            (trails || adsb_state_key(ac)==sel)) {
            const trail_dots_t *t = trail_dots(slot, adsb_state_key(ac), pw, ph);
            const int n = s_trail_kept[slot];
            int px = v->dx, py = v->dy;
            /* Newest to oldest, from the symbol backwards; the last minute
               bright, older track dim. */
            for (int i = n - 1; i >= 0; i--) {
                const int qx = t->x[i], qy = t->y[i];
                const bool recent = now - t->ts[i] < 60000000LL;
                const uint8_t hue = v->emergency ? TUI_RED|TUI_BRIGHT : TUI_YELLOW|TUI_BRIGHT;
                ls_ink_line(px, py, qx, qy, TUI_ATTR(hue, TUI_BLACK), 3, recent ? 0 : 1);
                px = qx; py = qy;
            }
        }
        if (s_map_crowded && !v->emergency && adsb_state_key(ac)!=sel) continue;
        if (!v->inside && (v->dx < -24 || v->dy < -24 ||
                           v->dx > 2*a.w+24 || v->dy > 3*a.h+24)) continue;
        if (layer(L_VECTORS) && v->fresh && ac->velocity > 30 && vec_s > 0) {
            if(vectors[slot].seconds==vec_s && vectors[slot].lat==v->lat &&
               vectors[slot].lon==v->lon && vectors[slot].ns==ac->ns_velocity &&
               vectors[slot].ew==ac->ew_velocity && vectors[slot].kt==ac->velocity &&
               vectors[slot].hdg==ac->heading) {
                ls_ink_line(v->dx,v->dy,vectors[slot].x,vectors[slot].y,radar_attr(),3,2);
                continue;
            }
            int ns = ac->ns_velocity, ew = ac->ew_velocity;
            if (!ns && !ew) {
                ns = (int)lround(ac->velocity * cos(ac->heading * M_PI / 180.0));
                ew = (int)lround(ac->velocity * sin(ac->heading * M_PI / 180.0));
            }
            double lat2, lon2, fx, fy;
            ls_map_dead_reckon(v->lat, v->lon, ns, ew, 0, (int64_t)vec_s * 1000000LL,
                               (int64_t)vec_s * 1000000LL, &lat2, &lon2);
            if (frame_px(lat2, lon2, pw, ph, &fx, &fy)) {
                int qx, qy;
                px_dot(fx, fy, &qx, &qy);
                /* Never longer than twelve cells, whatever the speed says. */
                const double len = hypot(qx - v->dx, qy - v->dy), cap = 24.0;
                if (len > cap) {
                    qx = v->dx + (int)lround((qx - v->dx) * cap / len);
                    qy = v->dy + (int)lround((qy - v->dy) * cap / len);
                }
                vectors[slot].x=qx; vectors[slot].y=qy;
                vectors[slot].seconds=vec_s;
                vectors[slot].lat=v->lat; vectors[slot].lon=v->lon;
                vectors[slot].ns=ac->ns_velocity; vectors[slot].ew=ac->ew_velocity;
                vectors[slot].kt=ac->velocity; vectors[slot].hdg=ac->heading;
                ls_ink_line(v->dx, v->dy, qx, qy, radar_attr(), 3, 2);
            }
        }
    }

    /* Full symbols only where there is room for them: zoomed in far enough
       that aircraft are apart, and not on top of one already drawn. The
       selection is always full size. */
    const bool wide = ls_map_zoom() < 10;
    for (int pass = 0; pass < 2; pass++) {
        for (int k=0;k<s_air_inside;k++) {
        int slot=tracks.inside[k];
            air_view_t *v = &s_air[slot];
            if (!v->on || !v->inside) continue;
            const adsb_aircraft_t *ac = map_air(slot);
            /* The selection last, so it is on top of anything it crosses. */
            if ((adsb_state_key(ac) == sel) != (pass == 1)) continue;
            if(s_map_crowded && !v->emergency && !pass) {
                v->compact=true;
                ls_ink_dot(v->dx,v->dy,TUI_ATTR(v->hue,TUI_BLACK),7);
                hit_add(a.x+v->dx/2,a.y+v->dy/3,HIT_AIR,adsb_state_key(ac),v->lat,v->lon);
                continue;
            }
            v->compact = adsb_state_key(ac) != sel && (wide || crowded_at(v->dx, v->dy));
            const bool blink_off = v->emergency && ls_motion_phase(2, 500) == 1;
            uint8_t hue = blink_off ? (uint8_t)TUI_RED : v->hue;
            /* A ring for a contact just heard for the first time, and for an
               emergency; a report every half second is not news. */
            if (!v->emergency && now - ac->first_seen_us < 10000000)
                ping_ring(v->dx, v->dy, TUI_ATTR(air_band(ac->altitude), TUI_BLACK), 1500);
            if (v->emergency) ping_ring(v->dx, v->dy, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK), 900);
            air_symbol(v->dx, v->dy, sym_for(ac), ac->heading, TUI_ATTR(hue, TUI_BLACK),
                       adsb_state_key(ac) == sel ? 8 : 7, v->compact ? 0.75 : 1.0);
            claim_dots(v->dx, v->dy, v->compact ? 2 : 4, a.w, a.h);
            if (adsb_state_key(ac) == sel) lock_brackets(v->dx, v->dy, 5, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), now);
            hit_add(a.x + v->dx / 2, a.y + v->dy / 3, HIT_AIR, adsb_state_key(ac), v->lat, v->lon);
        }
    }
}

/* The data block beside an aircraft: callsign, then altitude in hundreds
   of feet with a climb mark and speed in knots - "340^460" - the way a
   controller's screen writes it. */
static void air_block_lines(const adsb_aircraft_t *ac, const air_view_t *v, char *l1, char *l2, size_t cap)
{
    if (ac->callsign[0]) snprintf(l1, cap, "%.8s", ac->callsign);
    else snprintf(l1, cap, "%06lX", (unsigned long)ac->icao);
    if (v->emergency) { snprintf(l2, cap, "SQ%04d", v->squawk); return; }
    const char climb = ac->vert_rate > 300 ? '^' : ac->vert_rate < -300 ? 'v' : '-';
    int hundreds = (ac->altitude + 50) / 100;
    if (hundreds < 0) hundreds = 0;
    if (hundreds > 999) hundreds = 999;
    if (ac->velocity > 0) snprintf(l2, cap, "%03d%c%d", hundreds, climb, ac->velocity);
    else snprintf(l2, cap, "%03d%c", hundreds, climb);
}

/* Where a one or two line label of w cells could go around a symbol at cell
   (cx, cy): right, left, above, below, nudged a row up or down, and each a
   few cells further out. spot[i][2] is how far the label's nearest cell is
   from the symbol, a cell being 10 and a row 17, and the list is sorted so
   the nearest comes first. */
#define LABEL_SPOTS_MAX 72
static int label_spots(int cx, int cy, int gap, int w, int rows, int a_w, int spot[][3])
{
    int n = 0;
    int top = cx - w / 2;
    if (top + w > a_w) top = a_w - w;
    if (top < 0) top = 0;
    int cand[LABEL_SPOTS_MAX][2];
    for (int k = 0; k < 5 && n + 10 <= LABEL_SPOTS_MAX; k++) {
        const int g = gap + k;
        const int pos[10][2] = {
            { cx + g, cy - (rows - 1) }, { cx - g - w + 1, cy - (rows - 1) },
            { top, cy - g - (rows - 1) }, { top, cy + g },
            { cx + g, cy }, { cx - g - w + 1, cy },
            { cx + g, cy - (rows - 1) - 1 }, { cx - g - w + 1, cy - (rows - 1) - 1 },
            { cx + g, cy - (rows - 1) + 1 }, { cx - g - w + 1, cy - (rows - 1) + 1 } };
        for (int i = 0; i < 10; i++) {
            if (rows == 1 && (i == 4 || i == 5)) continue;
            cand[n][0] = pos[i][0];
            cand[n][1] = pos[i][1];
            n++;
        }
    }
    /* Last resort, so a name that fits today does not move: above and below
       with the name hung off either side of the symbol, for a pane short of
       rows where the centred spot above or below is crowded. */
    const int primary = n;
    int hang_l = cx - w + 1, hang_r = cx;
    if (hang_l + w > a_w) hang_l = a_w - w;
    if (hang_r + w > a_w) hang_r = a_w - w;
    if (hang_l < 0) hang_l = 0;
    if (hang_r < 0) hang_r = 0;
    for (int k = 0; k < 5 && n + 4 <= LABEL_SPOTS_MAX; k++) {
        const int g = gap - 1 + k;
        const int ys[2] = { cy - g - (rows - 1), cy + g };
        for (int j = 0; j < 2; j++) {
            cand[n][0] = hang_l; cand[n][1] = ys[j]; n++;
            cand[n][0] = hang_r; cand[n][1] = ys[j]; n++;
        }
    }
    int m = 0;
    for (int i = 0; i < n; i++) {
        const int x0 = cand[i][0], y0 = cand[i][1];
        const int from = i < primary ? 0 : primary;
        const int dxn = x0 > cx ? x0 - cx : (x0 + w - 1 < cx ? cx - (x0 + w - 1) : 0);
        const int dyn = y0 > cy ? y0 - cy : (y0 + rows - 1 < cy ? cy - (y0 + rows - 1) : 0);
        const int cost = 10 * dxn + 17 * dyn;
        int j = m++;
        while (j > from && spot[j - 1][2] > cost) {
            spot[j][0] = spot[j - 1][0]; spot[j][1] = spot[j - 1][1]; spot[j][2] = spot[j - 1][2];
            j--;
        }
        spot[j][0] = x0; spot[j][1] = y0; spot[j][2] = cost;
    }
    return m;
}

/* Search outward beyond the sticky slots when symbols form a solid
   cluster. Try each row near the anchor before moving farther away.
   Required labels own the first pass, so this never displaces a peer. */
static bool nearby_slot(tui_rect a,int cx,int cy,int w,int rows,int limit,int *x,int *y)
{
    for(int d=0;d<=limit;d++) {
        for(int k=-d;k<=d;k++) {
            int r=cy+k;
            if(r<0 || r+rows>a.h) continue;
            int dx=d-abs(k);
            for(int side=-1;side<=1;side+=2) {
                int c=cx-w/2+side*dx;
                if(label_slot_free(&a,c,r,w,rows)) {
                    *x=c; *y=r;
                    return true;
                }
                if(!dx) break;
            }
        }
    }
    return false;
}

/* Put a one or two line label next to a symbol at cell (cx, cy), the nearest
   spot that is clear with air round it, then the nearest at all. Dropped only
   when no spot is free of every symbol and every other label. */
static bool place_label_key(tui_surface *sf, tui_rect a, int cx, int cy, int gap,
                        const char *l1, const char *l2, uint8_t attr, bool solid,
                        uint64_t key, int preferred)
{
    /* Weather dots are painted separately from symbol ink. Reserve
       their anchor and separator as well as the reading itself. */
    if((key>>32)==LS_MAP_WX_SITE) box_take(cx-solid,cx+solid,cy);
    LIVE_COUNT(live_wanted++);
    s_label_rect=tui_rect_make(0,-1,0,0);
    if(!solid && layer(L_NOLABEL)) return false;
    /* Node names and marks can be UTF-8; placement measures in bytes, so it
       works on the names as one byte a cell. */
    char b1[64], b2[64];
    tui_utf8_to_cells(b1, sizeof(b1), l1);
    l1 = b1;
    if (l2) {
        tui_utf8_to_cells(b2, sizeof(b2), l2);
        l2 = b2;
    }
    const int n1 = (int)strlen(l1), n2 = l2 ? (int)strlen(l2) : 0;
    const int w = n1 > n2 ? n1 : n2;
    const int rows = n2 ? 2 : 1;
    s_label_rect = tui_rect_make(0, -1, 0, 0);
    static EXT_RAM_BSS_ATTR int spot[LABEL_SPOTS_MAX][3]; /* UI scratch */
    int x0=0,y0=0;
    s_tier=1;
    /* Check the previous slot before sorting alternate positions in PSRAM.
       Both attempts share the same clock for blocked/dwell accounting. */
    int64_t now=esp_timer_get_time();
    bool placed=false;
    for(int pass=0;pass<2 && !placed;pass++) {
        int ns=pass ? label_spots(cx,cy,gap,w,rows,a.w,spot) : 0;
        placed=map_sticky_choose(s_live_history,key,preferred,
            cx,cy,w,rows,a.w,a.h,spot,3,ns,now,live_label_slot_free,&a,&x0,&y0);
    }
    /* Aircraft and node reports look further for room, unless the map is full of them. */
    const uint32_t kind=key>>32;
    const bool wide=kind==1 ? !s_map_crowded || s_air_inside<=8 : kind>=32 && kind<40 && s_reports_few;
    if(!placed && (solid || wide)) {
        s_tier=2;
        placed=nearby_slot(a,cx,cy,w,rows,solid ? a.w+a.h : 12,&x0,&y0);
    }
    s_tier=0;if(!placed) return false;
    /* Keep the pins and hit targets. Omit a second cluster caption
       if its rows would read as part of the first one. */
    if(s_cluster_caption) for(int i=0;i<s_ntaken;i++) {
        const lbox *b=s_taken+i;
        if(b->vair==2 && b->y>=y0-1 && b->y<=y0+rows &&
           x0<=b->x1+1 && x0+w>=b->x0) return false;
    }
            for (int r = 0; r < rows; r++) {
                const char *s = r ? l2 : l1;
                const int n = r ? n2 : n1;
                if (solid) {
                    for (int i = 0; i < w; i++)
                        tui_put_char(sf, a, a.x + x0 + i, a.y + y0 + r, i < n ? s[i] : ' ', ls_ink_tinted(attr));
                } else {
                    ls_ink_text(sf, a, a.x + x0, a.y + y0 + r, s, n, attr);
                }
                box_take_air(x0, x0 + w - 1, y0 + r,1,s_cluster_caption?2:1);
#ifdef LS_MAP_AUDIT
                audit_label(x0, y0 + r, w);
#endif
            }
    LIVE_COUNT(live_placed++);
    s_label_rect=tui_rect_make(a.x+x0,a.y+y0,w,rows);
    return true;
}

#ifdef LS_MAP_AUDIT
static int s_air_label_audit[MAP_AIR_CAP][6];
bool ls_map_air_label_trace(uint32_t icao,int out[6]) {
    for(int i=0;i<MAP_AIR_COUNT;i++) {
        const adsb_aircraft_t *ac=map_air(i);
        if(ac && ac->icao==icao && s_air[i].on) {
            memcpy(out,s_air_label_audit[i],sizeof(s_air_label_audit[i]));return true;
        }
    }
    return false;
}
#endif
static void air_text(tui_surface *sf, tui_rect a, bool priority)
{
    if (!layer(L_AIR) || (!priority && layer(L_NOLABEL))) return;
    /* Saturated views retain every symbol and hit. Bound ordinary
       candidates separately from the mandatory emergency/selection pass. */
    int budget=s_air_inside<=8 ? 8 : a.w*a.h/720+2; /* a handful all keep their names */
    const uint32_t sel = s_sel == SEL_AIR ? s_sel_icao : 0;
    for (int k=0;k<s_air_inside;k++) {
        int slot=tracks.inside[k];
        const air_view_t *v = &s_air[slot];
        if (!v->on || !v->inside) continue;
        const adsb_aircraft_t *ac = map_air(slot);
        /* The selection first this time, so its label gets the best spot. */
        if ((v->emergency || adsb_state_key(ac) == sel) != priority) continue;
        if(!priority && s_map_crowded && budget--<=0) {
            LIVE_COUNT(live_wanted++);
            continue;
        }
        char l1[12], l2[12];
        const bool full = priority || (layer(L_BLOCKS) && !s_map_crowded);
        if(full || !ac->callsign[0]) air_block_lines(ac,v,l1,l2,sizeof(l1));
        else { memcpy(l1,ac->callsign,sizeof(ac->callsign)); l1[sizeof(ac->callsign)]=0; }
        const int cx = v->dx / 2, cy = v->dy / 3;
        const int gap = v->compact ? 2 : 3;
        uint8_t tag = TUI_ATTR(v->hue, TUI_BLACK);
        if (priority) tag = v->emergency ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED)
                                         : TUI_ATTR(TUI_BLACK, air_band(ac->altitude) | TUI_BRIGHT);
        place_label_key(sf, a, cx, cy, gap, l1, full ? l2 : NULL, tag, priority,
                        map_object_key(1,adsb_state_key(ac)),map_air_label_side(ac->heading));
        hit_label(HIT_AIR, adsb_state_key(ac), v->lat, v->lon);
#ifdef LS_MAP_AUDIT
        int *trace=s_air_label_audit[slot];
        trace[0]=a.x+cx;trace[1]=a.y+cy;
        trace[2]=s_label_rect.x;trace[3]=s_label_rect.y;
        trace[4]=s_label_rect.w;trace[5]=s_label_rect.h;
#endif
    }
}

/* APRS shares the map's symbol reservations, age colours and receive rings. */
static EXT_RAM_BSS_ATTR aprs_packet_t s_aprs_points[APRS_STATIONS];
LS_PLAIN_STATIC(s_aprs_points);
static int s_aprs_count;
static void aprs_prepare_map(int64_t now)
{
    s_aprs_count = 0;
    aprs_options_t o; aprs_options_get(&o);
    if (!layer(L_APRS) || !o.map) return;
    int count = aprs_store_snapshot(s_aprs_points, APRS_STATIONS, now);
    for (int i = 0; i < count; ++i) {
        aprs_packet_t *p = &s_aprs_points[i];
        if (!p->position ||
            now < p->position_us || now-p->position_us > (int64_t)o.keep_minutes*60000000) continue;
        if (aprs_visible(p, &o, now, s_receiver_fresh, s_receiver.lat_deg, s_receiver.lon_deg,
                         s_receiver.last_fix_us, NULL, NULL)) {
            s_aprs_points[s_aprs_count++] = *p;
        }
    }
}
static uint8_t aprs_hue(const aprs_packet_t *p, int64_t now)
{
    int64_t age = now-p->position_us;
    uint8_t hue = p->weather || p->symbol == '_' ? TUI_YELLOW : TUI_CYAN;
    return age < 300000000 ? hue | TUI_BRIGHT : age < 900000000 ? hue : LS_DIM_FG;
}
static void aprs_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    aprs_prepare_map(now);
    for (int i = 0; i < s_aprs_count; ++i) {
        const aprs_packet_t *p = &s_aprs_points[i]; double fx, fy;
        if (!frame_px(p->lat, p->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy; px_dot(fx, fy, &dx, &dy);
        uint8_t attr = TUI_ATTR(aprs_hue(p, now), TUI_BLACK);
        if (now-p->heard_us < 2500000) ping_ring(dx, dy, attr, 2000);
        claim_dots(dx, dy, 2, a.w, a.h);
        hit_add(a.x + dx / 2, a.y + dy / 3, HIT_KIT | MK_APRS, (uint32_t)i, p->lat, p->lon);
    }
}
static void aprs_text(tui_surface *sf, tui_rect a, int pw, int ph, int64_t now)
{
    for (int i = 0; i < s_aprs_count; ++i) {
        const aprs_packet_t *p = &s_aprs_points[i]; double fx, fy;
        if (!frame_px(p->lat, p->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy; px_dot(fx, fy, &dx, &dy);
        uint8_t attr = TUI_ATTR(aprs_hue(p, now), TUI_BLACK);
        if (ls_ink_cell_prio(dx/2, dy/3) < 3)
            tui_put_char(sf, a, a.x+dx/2, a.y+dy/3, p->symbol, attr);
        place_label_key(sf, a, dx/2, dy/3, 2, p->call, p->name[0] ? p->name : NULL, attr, false,
            map_object_key(3,map_label_key(p->call,0)),MAP_LABEL_RIGHT);
        hit_label(HIT_KIT | MK_APRS, (uint32_t)i, p->lat, p->lon);
    }
}

/* Sonde tracks use the same geographic projection and age palette as aircraft. */
static EXT_RAM_BSS_ATTR rs41_sonde_t s_map_sonde;
static struct { double lat, lon; char serial[9]; int64_t us; } s_sonde_labels[RS41_SONDES];
static int s_sonde_labels_n;
static void sonde_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    s_sonde_labels_n = 0;
    if (!layer(L_SONDE) || !rs41_show_map()) return;
    for (int slot = 0; slot < RS41_SONDES; ++slot) {
        if (!rs41_store_copy(slot,&s_map_sonde,now) || !s_map_sonde.fix_us) continue;
        uint8_t hue = now-s_map_sonde.fix_us < 300000000 ? TUI_YELLOW|TUI_BRIGHT : LS_DIM_FG;
        uint8_t attr = TUI_ATTR(hue,TUI_BLACK);
        int px = 0, py = 0; bool previous = false;
        for (unsigned i = 0; i < s_map_sonde.count; ++i) {
            double fx, fy; int dx, dy;
            const rs41_point_t *p = &s_map_sonde.track[i];
            if (!frame_px(p->lat,p->lon,pw,ph,&fx,&fy)) { previous = false; continue; }
            px_dot(fx,fy,&dx,&dy);
            if (previous) ls_ink_line(px,py,dx,dy,attr,1,0);
            px = dx; py = dy; previous = true;
        }
        double fx,fy; int dx,dy;
        if (!frame_px(s_map_sonde.report.lat,s_map_sonde.report.lon,pw,ph,&fx,&fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        px_dot(fx,fy,&dx,&dy);
        ls_ink_ellipse(dx,dy,2,3,attr,3,0);
        ls_ink_line(dx,dy+3,dx,dy+5,attr,3,0);
        if (now-s_map_sonde.fix_us < 2500000) ping_ring(dx,dy,attr,2000);
        claim_dots(dx,dy,3,a.w,a.h);
        int k = s_sonde_labels_n++;
        s_sonde_labels[k].lat = s_map_sonde.report.lat; s_sonde_labels[k].lon = s_map_sonde.report.lon;
        s_sonde_labels[k].us = s_map_sonde.fix_us;
        memcpy(s_sonde_labels[k].serial,s_map_sonde.report.serial,9);
        hit_add(a.x+dx/2,a.y+dy/3,HIT_KIT|MK_SONDE,(uint32_t)k,s_sonde_labels[k].lat,s_sonde_labels[k].lon);
    }
}
static void sonde_text(tui_surface *sf, tui_rect a, int pw, int ph, int64_t now)
{
    if (layer(L_NOLABEL)) return;
    for (int i = 0; i < s_sonde_labels_n; ++i) {
        double fx,fy; int dx,dy;
        if (!frame_px(s_sonde_labels[i].lat,s_sonde_labels[i].lon,pw,ph,&fx,&fy)) continue;
        px_dot(fx,fy,&dx,&dy);
        place_label_key(sf,a,dx/2,dy/3,3,s_sonde_labels[i].serial,"RS41",
            TUI_ATTR(now-s_sonde_labels[i].us < 300000000 ? TUI_YELLOW|TUI_BRIGHT : LS_DIM_FG,TUI_BLACK),false,
            map_object_key(5,map_label_key(s_sonde_labels[i].serial,0)),MAP_LABEL_RIGHT);
        hit_label(HIT_KIT|MK_SONDE,(uint32_t)i,s_sonde_labels[i].lat,s_sonde_labels[i].lon);
    }
}

/* DRONES' Remote ID (ls_rid.h), heard while the DRONES watch runs, in front
   or in a window behind: each drone with a position as a diamond, a dotted
   line back to its operator when the operator says where it is, and its id
   with its height. Fresh positions bright, a minute old dim, two gone. */
static EXT_RAM_BSS_ATTR ls_rid_drone_t s_map_rid[LS_RID_MAX];
static int s_map_rid_n;
static uint8_t drone_hue(const ls_rid_drone_t *d, int64_t now)
{
    const int64_t age = now - d->location_us;
    return age < 10000000 ? (TUI_RED | TUI_BRIGHT) : age < 60000000 ? TUI_RED : LS_DIM_FG;
}
static void drone_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    s_map_rid_n = 0;
    if (layer(L_DRONE_HIDE)) return;
    const int n = (int)ls_rid_snapshot(s_map_rid, LS_RID_MAX, now);
    for (int i = 0; i < n; i++) {
        const ls_rid_drone_t *d = &s_map_rid[i];
        if (!d->position_valid || now < d->location_us || now - d->location_us > 120000000) continue;
        s_map_rid[s_map_rid_n++] = *d;
    }
    for (int i = 0; i < s_map_rid_n; i++) {
        const ls_rid_drone_t *d = &s_map_rid[i];
        double fx, fy;
        if (!frame_px(d->lat, d->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy; px_dot(fx, fy, &dx, &dy);
        const uint8_t attr = TUI_ATTR(drone_hue(d, now), TUI_BLACK);
        double ox, oy;
        if (d->operator_valid && frame_px(d->operator_lat, d->operator_lon, pw, ph, &ox, &oy)) {
            int odx, ody; px_dot(ox, oy, &odx, &ody);
            ls_ink_line(dx, dy, odx, ody, TUI_ATTR(TUI_MAGENTA, TUI_BLACK), 1, -3);
            ls_ink_ellipse(odx, ody, 1, 1, TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK), 2, 0);
        }
        ls_ink_line(dx - 2, dy, dx, dy - 3, attr, 5, 0);
        ls_ink_line(dx, dy - 3, dx + 2, dy, attr, 5, 0);
        ls_ink_line(dx + 2, dy, dx, dy + 3, attr, 5, 0);
        ls_ink_line(dx, dy + 3, dx - 2, dy, attr, 5, 0);
        if (now - d->location_us < 2500000) ping_ring(dx, dy, attr, 2000);
        claim_dots(dx, dy, 3, a.w, a.h);
        hit_add(a.x + dx / 2, a.y + dy / 3, HIT_KIT | MK_DRONE, (uint32_t)i, d->lat, d->lon);
    }
}
static void drone_text(tui_surface *sf, tui_rect a, int pw, int ph, int64_t now)
{
    if (layer(L_NOLABEL)) return;
    for (int i = 0; i < s_map_rid_n; i++) {
        const ls_rid_drone_t *d = &s_map_rid[i];
        double fx, fy;
        if (!frame_px(d->lat, d->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy; px_dot(fx, fy, &dx, &dy);
        const char *id = d->uas_id[0] ? d->uas_id : d->self_id[0] ? d->self_id : "DRONE";
        char name[16], high[16];
        snprintf(name, sizeof(name), "%.12s", id);
        if (d->height_m > -999.0f && d->height_m < 9999.0f)
            snprintf(high, sizeof(high), ls_units_imperial() ? "%dft" : "%dm", (int)lroundf(d->height_m * (ls_units_imperial() ? 3.28084f : 1)));
        else snprintf(high, sizeof(high), "DRONE");
        place_label_key(sf, a, dx / 2, dy / 3, 3, name, high, TUI_ATTR(drone_hue(d, now), TUI_BLACK), false,
                        map_object_key(9, map_label_key(id, 0)), MAP_LABEL_RIGHT);
        hit_label(HIT_KIT | MK_DRONE, (uint32_t)i, d->lat, d->lon);
    }
}

/* Vessel positions expire independently of static identity reports. */
static EXT_RAM_BSS_ATTR ais_vessel_t s_ais_points[AIS_VESSELS];
LS_PLAIN_STATIC(s_ais_points);
static int s_ais_count;
static const pt_t SHAPE_VESSEL[] = { { 0, -3.5f }, { 1.8f, -0.8f }, { 1.8f, 2.8f }, { 0, 2.8f } };
static uint8_t ais_hue(const ais_vessel_t *p, int64_t now)
{
    ais_options_t o; ais_options_get(&o);
    int64_t age = now-p->position_us, keep = (int64_t)o.keep_minutes*60000000;
    return age < keep/6 ? TUI_CYAN | TUI_BRIGHT : age < keep/2 ? TUI_CYAN : LS_DIM_FG;
}
static void ais_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    s_ais_count = 0; ais_options_t o; ais_options_get(&o);
    if (!layer(L_AIS) || !o.map) return;
    int count = ais_store_snapshot(s_ais_points, AIS_VESSELS, now);
    for (int i = 0; i < count; ++i) {
        ais_vessel_t *p = &s_ais_points[i];
        if (!p->position || now < p->position_us || now-p->position_us > (int64_t)o.keep_minutes*60000000 ||
            !ais_visible(p, &o, now, s_receiver_fresh, s_receiver.lat_deg, s_receiver.lon_deg,
                         s_receiver.last_fix_us, NULL, NULL)) continue;
        s_ais_points[s_ais_count++] = *p;
    }
    for (int i = 0; i < s_ais_count; ++i) {
        const ais_vessel_t *p = &s_ais_points[i]; double fx, fy;
        if (!frame_px(p->lat, p->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy; px_dot(fx, fy, &dx, &dy);
        uint8_t attr = TUI_ATTR(ais_hue(p, now), TUI_BLACK);
        if (layer(L_VECTORS) && p->sog < 1023 && p->sog > 0 && p->cog < 3600) {
            double lat, lon, x, y;
            double angle = p->cog*M_PI/1800;
            /* A three-minute course vector uses the same geographic projection as aircraft. */
            ls_map_dead_reckon(p->lat, p->lon, (int)lround(p->sog/10.0*cos(angle)),
                (int)lround(p->sog/10.0*sin(angle)), 0, 180000000, 180000000, &lat, &lon);
            if (frame_px(lat, lon, pw, ph, &x, &y)) {
                int qx, qy; px_dot(x, y, &qx, &qy);
                double length = hypot(qx-dx, qy-dy);
                if (length > 24) { qx = dx+(int)lround((qx-dx)*24/length); qy = dy+(int)lround((qy-dy)*24/length); }
                ls_ink_line(dx, dy, qx, qy, attr, 3, 2);
            }
        }
        double heading = p->heading < 360 ? p->heading : p->cog/10.0;
        if (heading < 360) silhouette(dx, dy, SIL(SHAPE_VESSEL), heading, 1, attr, 7);
        else silhouette(dx, dy, SIL(SHAPE_DIAMOND), 0, 1, attr, 7);
        if (now-p->heard_us < 2500000) ping_ring(dx, dy, attr, 2000);
        claim_dots(dx, dy, 4, a.w, a.h);
        hit_add(a.x + dx / 2, a.y + dy / 3, HIT_KIT | MK_SHIP, (uint32_t)i, p->lat, p->lon);
    }
}
static void ais_text(tui_surface *sf, tui_rect a, int pw, int ph, int64_t now)
{
    ais_options_t o; ais_options_get(&o);
    if (!o.names) return;
    for (int i = 0; i < s_ais_count; ++i) {
        const ais_vessel_t *p = &s_ais_points[i]; double fx, fy;
        if (!frame_px(p->lat, p->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy; px_dot(fx, fy, &dx, &dy); char mmsi[12];
        snprintf(mmsi, sizeof(mmsi), "%09lu", (unsigned long)p->mmsi);
        /* Names are not identities: two vessels may share the same name. */
        place_label_key(sf, a, dx/2, dy/3, 3, p->name[0] ? p->name : mmsi, NULL,
                    TUI_ATTR(ais_hue(p, now), TUI_BLACK), false,
                    map_object_key(4,p->mmsi),MAP_LABEL_RIGHT);
        hit_label(HIT_KIT | MK_SHIP, (uint32_t)i, p->lat, p->lon);
    }
}

/* --------------------------------------------------------- mesh nodes -- */

/* The peers, and they are NOT on the stack: twelve of them is 480 bytes and
   the TUI task's stack is under 4 KB. */
EXT_RAM_BSS_ATTR static ls_mesh_peer_t s_map_peers[LS_MESH_MAX_PEERS];
static int s_npeers;

/* Colour is age, not signal. Signal is a property of the path between two
   radios and changes with a step sideways; how long ago a node was heard is
   a property of the node, and it is the one that answers "is that thing
   still there". */
static uint8_t node_hue(uint32_t age, bool selected)
{
    if (selected) return TUI_WHITE | TUI_BRIGHT;
    return age < 300 ? (TUI_MAGENTA | TUI_BRIGHT) : age < 1800 ? TUI_MAGENTA : LS_DIM_FG;
}

static uint32_t node_age(const ls_mesh_peer_t *p)
{
    if(!p->last_heard) return UINT32_MAX;
    const uint32_t now = ls_mesh_now();
    return now > p->last_heard ? now - p->last_heard : 0;
}

static void age_words(char *out, size_t cap, uint32_t s)
{
    if (s < 90) snprintf(out, cap, "%lus", (unsigned long)s);
    else if (s < 5400) snprintf(out, cap, "%lum", (unsigned long)(s / 60));
    else if (s < 172800) snprintf(out, cap, "%luh", (unsigned long)(s / 3600));
    else snprintf(out, cap, "%lud", (unsigned long)(s / 86400));
}

/* A node is a plain shape that says what it is: a triangle for a
   repeater, a square for a room server, a ring for a sensor, a diamond for
   a person's radio. They do not turn; a node has no heading. */
static const pt_t SHAPE_TRIANGLE[] = {
    { 0.0f, -2.8f }, { 2.7f, 2.2f }, { 0.0f, 2.2f },
};

static void node_symbol(int cx, int cy, uint8_t type, uint8_t attr, uint8_t prio, double size)
{
    switch (type) {
    case LS_MESH_ROLE_REPEATER: silhouette(cx, cy, SIL(SHAPE_TRIANGLE), 0, size, attr, prio); break;
    case LS_MESH_ROLE_ROOM:     silhouette(cx, cy, SIL(SHAPE_SQUARE), 0, 0.9 * size, attr, prio); break;
    case LS_MESH_ROLE_SENSOR: {
        const int r = size < 1.0 ? 1 : 2;
        ls_ink_ellipse(cx, cy, r, r, attr, prio, 0);
        break;
    }
    default: silhouette(cx, cy, SIL(SHAPE_DIAMOND), 0, size, attr, prio); break;
    }
}

static bool s_node_compact[LS_MESH_MAX_PEERS];

static EXT_RAM_BSS_ATTR ls_node_t s_mapn[LS_NODES_MAX];
LS_PLAIN_STATIC(s_mapn);
static EXT_RAM_BSS_ATTR ls_extnode_t s_marks[LS_EXTNODES_MAX];
static EXT_RAM_BSS_ATTR uint64_t s_live_ids[LS_MESH_MAX_PEERS];
static int s_nmapn, s_nmarks;
static uint32_t s_mapn_rev = UINT32_MAX;

static EXT_RAM_BSS_ATTR ls_map_layer reports;
static uint64_t selected_report;
static uint8_t selected_source;

#if CONFIG_LS_DEV_CONSOLE
/* Cumulative 25 us buckets for the offline board replay. */
static EXT_RAM_BSS_ATTR atomic_uint report_cost[81];
static atomic_uint first_report_ms, latest_report_ms;
static uint32_t report_revision;
static uint32_t report_draw_us;
static atomic_uint report_parts[3];
#define REPORT_TIME(action) do { int64_t start_=esp_timer_get_time(); action; \
    report_draw_us+=(uint32_t)(esp_timer_get_time()-start_); } while(0)
#else
#define REPORT_TIME(action) do { action; } while(0)
#endif

static int report_for(uint8_t source,uint64_t id)
{
    for(int i=0;i<reports.count;i++) {
        const lap_observation_t *r=&reports.point[i].sample;
        if(r->source==source && r->reporter==id) return i;
    }
    return -1;
}

static const char *save_or_say(void);
static void nodes_prepare(void)
{
#if CONFIG_LS_DEV_CONSOLE
    report_draw_us=0;
#endif
    REPORT_TIME(ls_map_layer_refresh(&reports));
#if CONFIG_LS_DEV_CONSOLE
    if(reports.count) report_parts[0]+=report_draw_us;
#endif
    if(s_sel==SEL_REPORT && (s_sel_index=report_for(selected_source,selected_report))<0) select_none();
#if MAP_NYC
    /* The isolated scene must not inherit the four inbox demo peers,
       even though none of them lands inside the Midtown viewport. */
    if(ny_scene==2) {
        s_npeers=s_nmarks=s_nmapn=0;
        s_mapn_rev=UINT32_MAX-2;
        return;
    }
    if(ny_scene==1) {
        s_npeers=s_nmarks=0;
        if(s_mapn_rev!=UINT32_MAX-1) {
            s_mapn_rev=UINT32_MAX-1;
            s_nmapn=0;
            for(int i=0;i<60;i++) {
                if(!ny_nodes[i].located) continue;
                ls_node_t *p=s_mapn+s_nmapn++;
                *p=(ls_node_t){.net=i%2?LS_NODE_NET_MESHCORE:LS_NODE_NET_MESHTASTIC,
                    .id=((uint64_t)(i+1)<<32)|(i+1),.flags=LS_NODE_F_POS,.seq=1,.rssi_tenths=LS_NODE_SIG_UNKNOWN,
                    .lat_e7=ny_nodes[i].lat,.lon_e7=ny_nodes[i].lon,.hops=ny_nodes[i].hops,
                    .heard_us=esp_timer_get_time()-ny_nodes[i].age*1000000LL};
                memcpy(p->name,ny_nodes[i].name,sizeof ny_nodes[i].name);
            }
        }
        return;
    }
#endif
    int n = ls_mesh_peers_snapshot(s_map_peers, LS_MESH_MAX_PEERS);
    if (n >= 0) s_npeers = n;
    for (int i = 0; i < s_npeers; i++) s_live_ids[i] = ls_node_id_from_hex(s_map_peers[i].id);
    const uint32_t rev = ls_nodes_rev();
    if (rev != s_mapn_rev) {
        s_mapn_rev = rev;
        s_nmapn = ls_nodes_copy(s_mapn, LS_NODES_MAX, LS_NODE_F_POS);
    }
    s_nmarks = ls_extmarks(s_marks, LS_EXTNODES_MAX);
}

static bool mapn_live(const ls_node_t *n)
{
    if (n->net==LS_NODE_NET_MESHTASTIC && report_for(LAP_OBS_MT,n->id)>=0) return true;
    if (n->net != LS_NODE_NET_MESHCORE) return false;
    for (int i = 0; i < s_npeers; i++)
        if (s_live_ids[i] == n->id && s_map_peers[i].has_loc) return true;
    return false;
}

static uint8_t net_colour(uint8_t net)
{
    switch (net) {
    case LS_NODE_NET_MESHCORE: return TUI_MAGENTA;
    case LS_NODE_NET_LORAWAN: return TUI_YELLOW;
    case LS_NODE_NET_PARTY: return TUI_CYAN;
    default: return TUI_GREEN;
    }
}

static uint8_t ext_hue(uint8_t colour, uint32_t age)
{
    return age < 300 ? (colour | TUI_BRIGHT) : age < 1800 ? colour : LS_DIM_FG;
}

static uint32_t mark_age(const ls_extnode_t *n)
{
    const int64_t d = esp_timer_get_time() - n->heard_us;
    return d > 0 ? (uint32_t)(d / 1000000) : 0;
}

static void ext_dot(tui_rect a, int pw, int ph, bool have_rx, int rdx, int rdy,
                    double lat, double lon, uint8_t colour, uint8_t role, uint32_t age)
{
    double fx, fy;
    if (!frame_px(lat, lon, pw, ph, &fx, &fy)) return;
    int dx, dy;
    px_dot(fx, fy, &dx, &dy);
    if(s_map_crowded) {
        if(fx>=0 && fy>=0 && fx<pw && fy<ph)
            ls_ink_dot(dx,dy,TUI_ATTR(ext_hue(colour,age),TUI_BLACK),6);
        return;
    }
    if (layer(L_LINKS) && have_rx && age < 600)
        ls_ink_line(rdx, rdy, dx, dy, TUI_ATTR(colour, TUI_BLACK), 1, 1);
    if (fx < 0 || fy < 0 || fx >= pw || fy >= ph) return;
    if (age < 60) ping_ring(dx, dy, TUI_ATTR(colour, TUI_BLACK), 2000);
    const bool compact = ls_map_zoom() < 10 || crowded_at(dx, dy);
    node_symbol(dx, dy, role, TUI_ATTR(ext_hue(colour, age), TUI_BLACK), 6, compact ? 0.75 : 1.0);
    claim_dots(dx, dy, compact ? 2 : 3, a.w, a.h);
}

/* The node directory changes on publication. Share its projection
 * between canvas and labels, including positions outside the viewport. */
static EXT_RAM_BSS_ATTR struct { int16_t dx,dy; uint16_t index,age; } visible[LS_NODES_MAX];
static int nvisible;
static void ext_canvas(tui_rect a, int pw, int ph, bool have_rx, int rdx, int rdy)
{
    for (int i = 0; i < s_nmarks; i++) {
        const ls_extnode_t *n = &s_marks[i];
        if (!n->has_pos) continue;
        ext_dot(a, pw, ph, have_rx, rdx, rdy, n->lat, n->lon, TUI_GREEN, 0, mark_age(n));
        int cx, cy;
        if (map_cell_of(n->lat, n->lon, a, pw, ph, &cx, &cy)) hit_add(a.x + cx, a.y + cy, HIT_KIT | MK_HEARD, (uint32_t)i, n->lat, n->lon);
    }
    static EXT_RAM_BSS_ATTR projection_key view;
    if(!same_projection(&view,pw,ph,s_mapn_rev)) {
        nvisible=0;
        for(int i=0;i<s_nmapn;i++) {
            const ls_node_t *n=s_mapn+i;
            double x,y;
            if(!frame_px(n->lat_e7/1e7,n->lon_e7/1e7,pw,ph,&x,&y) ||
               x<0 || y<0 || x>=pw || y>=ph) continue;
            int dx,dy;
            px_dot(x,y,&dx,&dy);
            visible[nvisible].index=i;
            visible[nvisible].dx=dx;
            visible[nvisible++].dy=dy;
        }
    }
    for(int i=0;i<nvisible;i++) {
        const ls_node_t *n=s_mapn+visible[i].index;
        if(mapn_live(n)) continue;
        uint32_t age=ls_nodes_age_s(n);
        visible[i].age=age>65535?65535:age;
        hit_add(a.x+visible[i].dx/2,a.y+visible[i].dy/3,HIT_KIT|MK_NODE,visible[i].index,n->lat_e7/1e7,n->lon_e7/1e7);
        if(s_map_crowded) {
            ls_ink_dot(visible[i].dx,visible[i].dy,TUI_ATTR(ext_hue(net_colour(n->net),age),TUI_BLACK),6);
            continue;
        }
        const uint8_t role=n->role<=LS_NODE_ROLE_SENSOR?n->role:0;
        ext_dot(a,pw,ph,have_rx,rdx,rdy,n->lat_e7/1e7,n->lon_e7/1e7,net_colour(n->net),role,age);
    }
}

static void ext_label(tui_surface *sf, tui_rect a, int pw, int ph, double lat, double lon,
                      const char *l1, const char *l2, const char *key, uint8_t attr)
{
    double fx, fy;
    s_label_rect = tui_rect_make(0, -1, 0, 0);
    if (!frame_px(lat, lon, pw, ph, &fx, &fy)) return;
    if (fx < 0 || fy < 0 || fx >= pw || fy >= ph) return;
    int dx, dy;
    px_dot(fx, fy, &dx, &dy);
    place_label_key(sf, a, dx / 2, dy / 3, 3, l1, layer(L_BLOCKS) ? l2 : NULL, attr, false,
                    map_object_key(2, map_label_key(key, 0)), MAP_LABEL_RIGHT);
}

static void ext_text(tui_surface *sf, tui_rect a, int pw, int ph)
{
    int budget=a.w*a.h/800+1;
    char l1[26], l2[40], ago[12], key[24];
    for (int i = 0; i < s_nmarks; i++) {
        const ls_extnode_t *n = &s_marks[i];
        if (!n->has_pos) continue;
        snprintf(l1, sizeof(l1), "%.12s", n->name[0] ? n->name : n->short_name);
        snprintf(l2, sizeof(l2), "%s", n->src);
        snprintf(key, sizeof(key), "wp%08lx", (unsigned long)n->id);
        ext_label(sf, a, pw, ph, n->lat, n->lon, l1, l2, key, TUI_ATTR(ext_hue(TUI_GREEN, mark_age(n)), TUI_BLACK));
        hit_label(HIT_KIT | MK_HEARD, (uint32_t)i, n->lat, n->lon);
    }
    for(int i=0;i<nvisible;i++) {
        const ls_node_t *n=s_mapn+visible[i].index;
        if(mapn_live(n)) continue;
        if(s_map_crowded) {
            if(budget--<=0) { LIVE_COUNT(live_wanted++); continue; }
            if(n->name[0]) {
                uint32_t id=(uint32_t)(n->id+31*(n->id>>32));
                place_label_key(sf,a,visible[i].dx/2,visible[i].dy/3,2,n->name,NULL,
                    TUI_ATTR(ext_hue(net_colour(n->net),visible[i].age),TUI_BLACK),false,
                    map_object_key(40+n->net,id),MAP_LABEL_RIGHT);
                hit_label(HIT_KIT|MK_NODE,visible[i].index,n->lat_e7/1e7,n->lon_e7/1e7);
                continue;
            }
        }
        const uint32_t age = ls_nodes_age_s(n);
        if (n->name[0]) snprintf(l1, sizeof(l1), "%.12s", n->name);
        else if (n->short_name[0]) snprintf(l1, sizeof(l1), "%.8s", n->short_name);
        else snprintf(l1, sizeof(l1), "%08lX", (unsigned long)(n->id >> (n->net == LS_NODE_NET_MESHCORE ? 32 : 0)));
        int k = snprintf(l2, sizeof(l2), "%s", ls_node_net_tag(n->net));
        if (age != UINT32_MAX) {
            age_words(ago, sizeof(ago), age);
            k += snprintf(l2 + k, sizeof(l2) - (size_t)k, " %s", ago);
        } else k += snprintf(l2 + k, sizeof(l2) - (size_t)k, " saved");
        if (n->rssi_tenths != LS_NODE_SIG_UNKNOWN && n->seq)
            k += snprintf(l2 + k, sizeof(l2) - (size_t)k, " %ddB", n->rssi_tenths / 10);
        if (n->link_net && k < (int)sizeof(l2))
            snprintf(l2 + k, sizeof(l2) - (size_t)k, " =%s", ls_node_net_tag(n->link_net));
        if (n->net == LS_NODE_NET_MESHCORE) snprintf(key, sizeof(key), "%016llX", (unsigned long long)n->id);
        else snprintf(key, sizeof(key), "%s%016llx", ls_node_net_tag(n->net), (unsigned long long)n->id);
        ext_label(sf, a, pw, ph, n->lat_e7 / 1e7, n->lon_e7 / 1e7, l1, l2, key,
                  TUI_ATTR(ext_hue(net_colour(n->net), age), TUI_BLACK));
        hit_label(HIT_KIT | MK_NODE, visible[i].index, n->lat_e7 / 1e7, n->lon_e7 / 1e7);
    }
}

static uint32_t report_age(const ls_obs_point *p)
{
    return ((uint32_t)(esp_timer_get_time()/1000)-p->received_ms)/1000;
}

/* A ring belongs to a reporting receiver, not to the device it heard.
   Cycle coincident reports by tapping the same point. Keep the selected
   member's own name and anchor even inside a cluster. */
static void report_project(tui_rect a,int pw,int ph)
{
    static EXT_RAM_BSS_ATTR struct {
        unsigned revision;
        int pw,ph,w,h,sy;
        double lat,lon,world;
    } last;
    double lat0,lon0,world=world_px();
    ls_map_get_center(&lat0,&lon0);
    int sy=sub_y();
    if(last.revision==reports.revision && last.pw==pw && last.ph==ph &&
       last.w==a.w && last.h==a.h && last.sy==sy &&
       last.lat==lat0 && last.lon==lon0 && last.world==world) return;
    last.revision=reports.revision;
    last.pw=pw; last.ph=ph; last.w=a.w; last.h=a.h; last.sy=sy;
    last.lat=lat0; last.lon=lon0; last.world=world;
    for(int i=0;i<reports.count;i++) {
        const ls_obs_point *p=&reports.point[i];
        const lap_observation_t *r=&p->sample;
        reports.pin[i].members=0;
        if(r->source==LAP_OBS_MC && !(r->flags&LAP_OBS_REPLAY)) continue; /* native peer symbol */
        int x,y;
        double lat=r->lat_e7/1e7,lon=r->lon_e7/1e7;
        if(!map_cell_of(lat,lon,a,pw,ph,&x,&y)) continue;
        reports.pin[i].x=x; reports.pin[i].y=y; reports.pin[i].next=i;
        int j=0;
        for(;j<i;j++) if(reports.pin[j].members && reports.pin[j].x==x && reports.pin[j].y==y) break;
        if(j<i) {
            reports.pin[i].next=reports.pin[j].next;
            reports.pin[j].next=i;
            reports.pin[j].members++;
            continue;
        }
        reports.pin[i].members=1;
        reports.pin[i].lat=lat;
        reports.pin[i].lon=lon;
    }
}

static void report_canvas(tui_rect a,int pw,int ph)
{
    if(!layer(L_MESH) || !reports.count) return;
    report_project(a,pw,ph);
    for(int i=0;i<reports.count;i++) {
        if(!reports.pin[i].members) continue;
        int x=reports.pin[i].x,y=reports.pin[i].y;
        int dx=x*2+1,dy=y*3+1;
        uint8_t colour=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
        if(s_map_crowded && s_sel!=SEL_REPORT && reports.pin[i].members==1) {
            ls_ink_dot(dx,dy,colour,7);
            ls_ink_dot(dx,dy-1,colour,7);
        } else {
            node_symbol(dx,dy,LS_MESH_ROLE_SENSOR,colour,7,1.0);
            claim_dots(dx,dy,3,a.w,a.h);
        }
        hit_add(a.x+x,a.y+y,HIT_REPORT,i,reports.pin[i].lat,reports.pin[i].lon);
    }
}

static void report_text(tui_surface *sf,tui_rect a,bool priority,const ls_weather *weather)
{
    if(!layer(L_MESH)) return;
    int budget=a.w*a.h/1100+1;
    for(int i=0;i<reports.count;i++) {
        if(!reports.pin[i].members) continue;
        int j=i;
        do {
            if(s_sel==SEL_REPORT && s_sel_index==j) break;
            j=reports.pin[j].next;
        } while(j!=i);
        if(priority!=(s_sel==SEL_REPORT && s_sel_index==j)) continue;
        const ls_obs_point *p=&reports.point[j];
        const lap_observation_t *r=&p->sample;
        /* A placed WX label identifies the same station. Preserve the
           report's hit target, selected card and multi-reporter clusters. */
        if(weather && !priority && reports.pin[i].members==1 && r->source==LAP_OBS_BEAM &&
           weather->captioned(r->reporter)) continue;
        bool compact=s_map_crowded && !priority && reports.pin[i].members==1;
        if(compact && budget--<=0) { LIVE_COUNT(live_wanted++); continue; }
        unsigned seconds=report_age(p);
        bool stale=seconds+r->fix_age>15 && !(r->flags&LAP_OBS_FIXED);
        ls_report_caption *cap=&reports.caption[j];
        if(!cap->label[0] || cap->revision!=reports.revision || cap->seconds!=seconds ||
           cap->members!=reports.pin[i].members || cap->selected!=priority) {
            cap->revision=reports.revision;
            cap->seconds=seconds;
            cap->members=reports.pin[i].members;
            cap->selected=priority;
            char age[12];
            age_words(age,sizeof(age),seconds);
            if(cap->members>1 && !priority)
                snprintf(cap->label,sizeof(cap->label),"+%d NODES",cap->members);
            else snprintf(cap->label,sizeof(cap->label),"%.11s",r->name[0]?r->name:"NODE");
            snprintf(cap->detail,sizeof(cap->detail),"%s %s",stale?"STALE":r->error_m?"GPS":"REPORTED",age);
        }
        uint8_t attr=priority ? TUI_ATTR(TUI_BLACK,TUI_CYAN|TUI_BRIGHT) :
                       TUI_ATTR(stale?TUI_YELLOW:TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
        s_cluster_caption=!priority && cap->members>1;
        place_label_key(sf,a,reports.pin[i].x,reports.pin[i].y,3,cap->label,compact && !stale?NULL:cap->detail,attr,priority,
                        map_object_key(32+r->source,(uint32_t)r->reporter),MAP_LABEL_RIGHT);
        s_cluster_caption=false;
        hit_label(HIT_REPORT,i,reports.pin[i].lat,reports.pin[i].lon);
    }
}

static void nodes_canvas(tui_rect a, int pw, int ph)
{
    if (!layer(L_MESH) || (s_npeers <= 0 && s_nmapn <= 0 && s_nmarks <= 0)) return;

    double rlat = 0, rlon = 0;
    const bool have_rx = receiver_at(&rlat, &rlon, NULL);
    int rdx = 0, rdy = 0;
    if (have_rx) {
        double fx, fy;
        if (frame_px(rlat, rlon, pw, ph, &fx, &fy)) px_dot(fx, fy, &rdx, &rdy);
    }
    ext_canvas(a, pw, ph, have_rx, rdx, rdy);

    for (int i = 0; i < s_npeers; i++) {
        const ls_mesh_peer_t *p = &s_map_peers[i];
        if (!p->has_loc) continue;
        double fx, fy;
        if (!frame_px(p->lat_e6 / 1e6, p->lon_e6 / 1e6, pw, ph, &fx, &fy)) continue;
        int dx, dy;
        px_dot(fx, fy, &dx, &dy);
        const uint32_t age = node_age(p);
        const bool selected = s_sel == SEL_NODE && !strcmp(p->id, s_sel_node);
        const uint8_t hue = node_hue(age, selected);
        /* Heard in the last ten minutes: a thin line from here to it. */
        if (layer(L_LINKS) && have_rx && age < 600)
            ls_ink_line(rdx, rdy, dx, dy, TUI_ATTR(TUI_MAGENTA, TUI_BLACK), 1, 1);
        if (fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        /* A ring only when it has just been heard. */
        if (age < 60) ping_ring(dx, dy, TUI_ATTR(TUI_MAGENTA, TUI_BLACK), 2000);
        const bool compact = !selected && (ls_map_zoom() < 10 || crowded_at(dx, dy));
        s_node_compact[i] = compact;
        node_symbol(dx, dy, p->type, TUI_ATTR(hue, TUI_BLACK), selected ? 8 : 6, compact ? 0.75 : 1.0);
        claim_dots(dx, dy, compact ? 2 : 3, a.w, a.h);
        if (selected) lock_brackets(dx, dy, 3, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), esp_timer_get_time());
        hit_add(a.x + dx / 2, a.y + dy / 3, HIT_NODE, (uint32_t)i, p->lat_e6 / 1e6, p->lon_e6 / 1e6);
    }
}

static void nodes_text(tui_surface *sf, tui_rect a, int pw, int ph, bool priority)
{
    if (!layer(L_MESH)) return;
    if (!priority) ext_text(sf, a, pw, ph);
    for (int i = 0; i < s_npeers; i++) {
        const ls_mesh_peer_t *p = &s_map_peers[i];
        if (!p->has_loc) continue;
        double fx, fy;
        if (!frame_px(p->lat_e6 / 1e6, p->lon_e6 / 1e6, pw, ph, &fx, &fy)) continue;
        if (fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy;
        px_dot(fx, fy, &dx, &dy);
        const uint32_t age = node_age(p);
        const bool selected = s_sel == SEL_NODE && !strcmp(p->id, s_sel_node);
        if (selected != priority) continue;
        char l1[LS_MESH_PEER_NAME], l2[24], ago[12];
        if (p->name[0]) snprintf(l1, sizeof(l1), "%.12s", p->name);
        else snprintf(l1, sizeof(l1), "%.8s", p->id);
        age_words(ago, sizeof(ago), age);
        if(p->last_heard) snprintf(l2, sizeof(l2), "%s %.0fdB", ago, (double)p->rssi);
        else snprintf(l2,sizeof(l2),"saved contact");
        const int gap = s_node_compact[i] ? 2 : 3;
        if (selected)
            place_label_key(sf, a, dx / 2, dy / 3, gap, l1, l2, TUI_ATTR(TUI_BLACK, TUI_MAGENTA | TUI_BRIGHT), true,
                map_object_key(2,map_label_key(p->id,0)),MAP_LABEL_RIGHT);
        else
            place_label_key(sf, a, dx / 2, dy / 3, gap, l1, layer(L_BLOCKS) ? l2 : NULL,
                        TUI_ATTR(node_hue(age, false), TUI_BLACK), false,
                map_object_key(2,map_label_key(p->id,0)),MAP_LABEL_RIGHT);
        hit_label(HIT_NODE, (uint32_t)i, p->lat_e6 / 1e6, p->lon_e6 / 1e6);
    }
}

/* ----------------------------------------------- receiver, rings, cover -- */

/* The saved home, when a live fix has taken the receiver's place and the
   two are more than a cell apart. */
static bool home_apart(tui_rect a, int pw, int ph, int *cx, int *cy)
{
    float hl, ho;
    if (!s_receiver_fresh || !settings_get_home(&hl, &ho) || fabs(hl) > 85 || fabs(ho) > 180) return false;
    int gx, gy;
    if (!map_cell_of(hl, ho, a, pw, ph, cx, cy)) return false;
    if (map_cell_of(s_receiver.lat_deg, s_receiver.lon_deg, a, pw, ph, &gx, &gy) &&
        abs(gx - *cx) <= 1 && abs(gy - *cy) <= 1) return false;
    return true;
}

static void receiver_canvas(tui_rect a, int pw, int ph)
{
    int hx, hy;
    if (home_apart(a, pw, ph, &hx, &hy)) {
        const int dx = hx * 2 + 1, dy = hy * 3 + 1;
        const uint8_t at = TUI_ATTR(TUI_CYAN, TUI_BLACK);
        ls_ink_line(dx - 2, dy - 2, dx + 2, dy - 2, at, 7, 0);
        ls_ink_line(dx - 2, dy + 2, dx + 2, dy + 2, at, 7, 0);
        ls_ink_line(dx - 2, dy - 2, dx - 2, dy + 2, at, 7, 0);
        ls_ink_line(dx + 2, dy - 2, dx + 2, dy + 2, at, 7, 0);
        claim_dots(dx, dy, 2, a.w, a.h);
    }
    double lat, lon;
    bool live = false;
    if (!receiver_at(&lat, &lon, &live)) return;
    double fx, fy;
    if (!frame_px(lat, lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) return;
    int dx, dy;
    px_dot(fx, fy, &dx, &dy);
    const uint8_t at = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    if (live) ping_ring(dx, dy, TUI_ATTR(TUI_CYAN, TUI_BLACK), 2000);
    ls_ink_line(dx - 4, dy, dx - 2, dy, at, 8, 0);
    ls_ink_line(dx + 2, dy, dx + 4, dy, at, 8, 0);
    ls_ink_line(dx, dy - 4, dx, dy - 2, at, 8, 0);
    ls_ink_line(dx, dy + 2, dx, dy + 4, at, 8, 0);
    ls_ink_dot(dx, dy, at, 8);
    claim_dots(dx, dy, 3, a.w, a.h);
}

static void receiver_text(tui_surface *sf, tui_rect a, int pw, int ph)
{
    int hx, hy;
    if (home_apart(a, pw, ph, &hx, &hy))
        place_label_key(sf, a, hx, hy, 3, "HOME", NULL, TUI_ATTR(TUI_CYAN, TUI_BLACK), false,
            map_object_key(8,1),MAP_LABEL_RIGHT);
    double lat, lon;
    bool live = false;
    if (!receiver_at(&lat, &lon, &live)) return;
    int cx, cy;
    if (!map_cell_of(lat, lon, a, pw, ph, &cx, &cy)) return;
    place_label_key(sf, a, cx, cy, 3, live ? "GPS" : "HOME", NULL, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), false,
        map_object_key(8,2),MAP_LABEL_RIGHT);
}

static void rings_canvas(tui_surface *sf, tui_rect a, int pw, int ph, bool text)
{
    if(text && layer(L_NOLABEL)) return;
    if (!layer(L_RINGS)) return;
    double lat, lon;
    if (!receiver_at(&lat, &lon, NULL)) return;
    double fx, fy;
    if (!frame_px(lat, lon, pw, ph, &fx, &fy)) return;
    const double mpp = frame_mpp();
    if (!(mpp > 0)) return;
    const bool miles = ls_units_imperial();
    const double unit = miles ? LS_GEO_M_PER_MILE : 1000;
    const double half = (pw > ph ? pw : ph) / 2.0 * mpp / unit;
    static const double NICE[] = { 0.25, 0.5, 1, 2, 5, 10, 20, 25, 50, 100, 200, 250 };
    double step = NICE[0];
    for (unsigned i = 0; i < sizeof(NICE) / sizeof(NICE[0]); i++)
        if (NICE[i] <= half / 2.0) step = NICE[i];
    /* The farthest corner: a ring past it has no dot on the map, and each
       costs up to 1200 plotting steps (the old bound, the whole diagonal
       plus the offset, plotted ~half the rings for nothing). */
    const double far_x = fx > pw / 2.0 ? fx : pw - fx, far_y = fy > ph / 2.0 ? fy : ph - fy;
    const double diag = hypot(far_x, far_y) + 2.0;
    int dx, dy;
    px_dot(fx, fy, &dx, &dy);
    const uint8_t at = radar_attr();
    for (int k = 1; k <= 12; k++) {
        const double r_px = k * step * unit / mpp;
        if (r_px > diag) break;
        const int rx = (int)lround(r_px * 2.0 / sub_x()), ry = (int)lround(r_px * 3.0 / sub_y());
        if (!text) {
            ls_ink_ellipse(dx, dy, rx, ry, at, 1, -3);
            continue;
        }
        char lab[12];
        snprintf(lab, sizeof(lab), "%g %s", k * step, miles ? "mi" : "km");
        const int n = (int)strlen(lab);
        const int cx = dx / 2 - n / 2;
        if (cx < 0 || cx + n > a.w) continue;
        /* A place name can occupy the north end of every visible ring.
           Try the opposite end before dropping its distance. */
        for (int sign = -1; sign <= 1; sign += 2) {
            const int y = dy + sign * ry;
            if (y < 0 || y >= 3 * a.h) continue;
            const int cy = y / 3;
            if (!box_free(cx, cx + n - 1, cy)) continue;
            ls_ink_text(sf, a, a.x + cx, a.y + cy, lab, n, at);
            box_take(cx, cx + n - 1, cy);
            break;
        }
    }
}

/* How far out aircraft have been heard, by bearing, since boot: 36 sectors
   of ten degrees about the receiver, each holding its furthest position. */
#define COVER_SECTORS 36
EXT_RAM_BSS_ATTR static float s_cover_nm[COVER_SECTORS];
static double s_cover_lat = 999, s_cover_lon;
static float  s_cover_max;
static int64_t s_cover_epoch;

static void cover_update(void)
{
    const int64_t now=esp_timer_get_time();
    double lat, lon;
    if (!receiver_at(&lat, &lon, NULL)) return;
    /* A receiver that moved more than a mile starts a new outline. */
    double b, m;
    if (s_cover_lat > 90) m = 1e9;
    else ls_geo_bearing_range(s_cover_lat, s_cover_lon, lat, lon, &b, &m);
    if (m > LS_GEO_M_PER_MILE) {
        /* The first outline is no reset: said then, it greeted every
           first visit and took the key hint's row. */
        if (s_cover_lat <= 90)
            say(LS_TEXT(t_scr_map_coverage_reset_fresh_direct, "Coverage reset: fresh direct positions from now"));
        memset(s_cover_nm, 0, sizeof(s_cover_nm));
        s_cover_epoch=now;
        s_cover_lat = lat; s_cover_lon = lon; s_cover_max = 0;
    }
    for (int slot = 0; slot < MAP_AIR_COUNT && !adsb_state_replay(); slot++) {
        const adsb_aircraft_t *ac = map_air(slot);
        if (!ac || !ac->active || !ac->pos_valid || ac->rebroadcast ||
            ac->pos_ts_us<=s_cover_epoch || ac->pos_ts_us>now ||
            now-ac->pos_ts_us>AIRCRAFT_SHOW_US) continue;
        ls_geo_bearing_range(s_cover_lat, s_cover_lon, ac->lat, ac->lon, &b, &m);
        const float nm = (float)(m / LS_GEO_M_PER_NM);
        if (nm > 400) continue;
        const int s = ((int)(b / 10.0)) % COVER_SECTORS;
        if (nm > s_cover_nm[s]) s_cover_nm[s] = nm;
        if (nm > s_cover_max) s_cover_max = nm;
    }
}

static void cover_canvas(int pw, int ph)
{
    if (!layer(L_COVER) || s_cover_lat > 90) return;
    const double mpp = frame_mpp();
    if (!(mpp > 0)) return;
    double fx0, fy0;
    if (!frame_px(s_cover_lat, s_cover_lon, pw, ph, &fx0, &fy0)) return;
    int px = 0, py = 0, first_x = 0, first_y = 0;
    bool have_prev = false, have_first = false;
    const uint8_t at = TUI_ATTR(TUI_GREEN, TUI_BLACK);
    for (int s = 0; s <= COVER_SECTORS; s++) {
        const int k = s % COVER_SECTORS;
        if (s_cover_nm[k] <= 0) { have_prev = false; continue; }
        const double brg = (k * 10 + 5) * M_PI / 180.0;
        const double r_px = s_cover_nm[k] * LS_GEO_M_PER_NM / mpp;
        int dx, dy;
        px_dot(fx0 + r_px * sin(brg), fy0 - r_px * cos(brg), &dx, &dy);
        if (s == COVER_SECTORS) { if (have_prev && have_first) ls_ink_line(px, py, first_x, first_y, at, 1, 2); break; }
        if (have_prev) ls_ink_line(px, py, dx, dy, at, 1, 2);
        if (!have_first && s == 0) { first_x = dx; first_y = dy; have_first = true; }
        px = dx; py = dy; have_prev = true;
    }
}

/* ------------------------------------------------------ marks and lines -- */

static uint8_t mark_hue(int icon)
{
    switch (icon) {
    case LS_MARK_HAZARD: case LS_MARK_TARGET: case LS_MARK_AID: return TUI_RED | TUI_BRIGHT;
    case LS_MARK_CAMP:  return TUI_GREEN | TUI_BRIGHT;
    case LS_MARK_WATER: return TUI_BLUE | TUI_BRIGHT;
    case LS_MARK_FLAG:  return TUI_MAGENTA | TUI_BRIGHT;
    case LS_MARK_CAR:   return TUI_WHITE | TUI_BRIGHT;
    default:            return TUI_YELLOW | TUI_BRIGHT;
    }
}

static void sketch_canvas(const ls_sketch_t *s, int pw, int ph, bool open)
{
    if (!s || s->n <= 0) return;
    const uint8_t at = TUI_ATTR(s->origin.received ? TUI_MAGENTA|TUI_BRIGHT : s->hue | TUI_BRIGHT, TUI_BLACK);
    int px = 0, py = 0;
    for (int i = 0; i < s->n; i++) {
        double fx, fy;
        if (!frame_px(s->lat[i], s->lon[i], pw, ph, &fx, &fy)) continue;
        int dx, dy;
        px_dot(fx, fy, &dx, &dy);
        if (i) {
            /* Two dots wide, so a line reads over any ground. */
            ls_ink_line(px, py, dx, dy, at, 4, 0);
            ls_ink_line(px + 1, py, dx + 1, dy, at, 4, 0);
        }
        const int r = open && i == s->n - 1 ? 2 + ls_motion_phase(2, 600) : 1;
        ls_ink_line(dx - r, dy - r, dx + r, dy - r, at, 5, 0);
        ls_ink_line(dx - r, dy + r, dx + r, dy + r, at, 5, 0);
        ls_ink_line(dx - r, dy - r, dx - r, dy + r, at, 5, 0);
        ls_ink_line(dx + r, dy - r, dx + r, dy + r, at, 5, 0);
        px = dx; py = dy;
    }
}

/* A single expanding outline, driven only by a completed receipt. */
static void arrival_outline(uint32_t id,int x,int y,int64_t now)
{
    int64_t age=now-s_arrival_us;
    if(!s_arrival_id || id!=s_arrival_id || age<0 || age>=750000) return;
    int r=4+(int)(age/125000);
    ls_ink_ellipse(x,y,r,r,TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK),6,0);
}

static void marks_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    if (!layer(L_MARKS)) return;
    for (int i = 0; i < ls_sketch_count(); i++) {
        const ls_sketch_t *s = ls_sketch_at(i);
        sketch_canvas(s, pw, ph, false);
        if (s && s->n > 0) {
            double fx, fy;
            if (frame_px(s->lat[s->n - 1], s->lon[s->n - 1], pw, ph, &fx, &fy) &&
                fx >= 0 && fy >= 0 && fx < pw && fy < ph) {
                int dx, dy;
                px_dot(fx, fy, &dx, &dy);
                hit_add(a.x + dx / 2, a.y + dy / 3, HIT_LINE, (uint32_t)i, s->lat[s->n - 1], s->lon[s->n - 1]);
                arrival_outline(s->id,dx,dy,now);
                if (s_sel == SEL_LINE && s_sel_index == i)
                    lock_brackets(dx, dy, 2, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), now);
            }
        }
    }
    for (int i = 0; i < ls_marks_count(); i++) {
        const ls_mark_t *m = ls_marks_at(i);
        double fx, fy;
        if (!frame_px(m->lat, m->lon, pw, ph, &fx, &fy) || fx < 0 || fy < 0 || fx >= pw || fy >= ph) continue;
        int dx, dy;
        px_dot(fx, fy, &dx, &dy);
        /* A pin: a ring about the cell the symbol letter sits in. */
        const int cdx = (dx / 2) * 2 + 1, cdy = (dy / 3) * 3 + 1;
        const uint8_t at = TUI_ATTR((m->origin.received ? TUI_MAGENTA|TUI_BRIGHT : mark_hue(m->icon)), TUI_BLACK);
        ls_ink_line(cdx - 3, cdy - 2, cdx + 3, cdy - 2, at, 5, 0);
        ls_ink_line(cdx - 3, cdy + 2, cdx + 3, cdy + 2, at, 5, 0);
        ls_ink_line(cdx - 3, cdy - 2, cdx - 3, cdy + 2, at, 5, 0);
        ls_ink_line(cdx + 3, cdy - 2, cdx + 3, cdy + 2, at, 5, 0);
        ls_ink_line(cdx, cdy + 2, cdx, cdy + 4, at, 5, 0);
        claim_dots(cdx, cdy, 3, a.w, a.h);
        arrival_outline(m->id,cdx,cdy,now);
        const bool sel = s_sel == SEL_MARK && s_sel_index == i;
        if (sel && (now / 250000) % 2 == 0) lock_brackets(cdx, cdy, 3, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), now);
        hit_add(a.x + dx / 2, a.y + dy / 3, HIT_MARK, (uint32_t)i, m->lat, m->lon);
    }
    /* The compass's GO TO target, so the map and the compass agree. */
    double tlat, tlon;
    if (ls_compass_target(&tlat, &tlon, NULL, 0)) {
        double fx, fy;
        if (frame_px(tlat, tlon, pw, ph, &fx, &fy) && fx >= 0 && fy >= 0 && fx < pw && fy < ph) {
            int dx, dy;
            px_dot(fx, fy, &dx, &dy);
            const uint8_t at = TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK);
            ls_ink_line(dx, dy + 3, dx, dy - 4, at, 5, 0);
            ls_ink_line(dx, dy - 4, dx + 4, dy - 3, at, 5, 0);
            ls_ink_line(dx + 4, dy - 3, dx, dy - 2, at, 5, 0);
            claim_dots(dx, dy, 3, a.w, a.h);
        }
    }
    const ls_sketch_t *open = ls_sketch_open();
    if (open) sketch_canvas(open, pw, ph, true);
}

static void marks_text(tui_surface *sf, tui_rect a, int pw, int ph, bool priority)
{
    if (!layer(L_MARKS)) return;
    for (int i = 0; i < ls_marks_count(); i++) {
        const ls_mark_t *m = ls_marks_at(i);
        int cx, cy;
        if (!map_cell_of(m->lat, m->lon, a, pw, ph, &cx, &cy)) continue;
        const uint8_t hue = (m->origin.received ? TUI_MAGENTA|TUI_BRIGHT : mark_hue(m->icon));
        const bool sel = s_sel == SEL_MARK && s_sel_index == i;
        if (sel != priority) continue;
        glass(sf, a, a.x + cx, a.y + cy, ls_mark_icon_char(m->icon), TUI_ATTR(hue, TUI_BLACK));
        place_label_key(sf, a, cx, cy, 3, m->name, NULL,
                    sel ? TUI_ATTR(TUI_BLACK, hue) : TUI_ATTR(hue, TUI_BLACK), sel,map_object_key(6,m->id),MAP_LABEL_RIGHT);
        hit_label(HIT_MARK, (uint32_t)i, m->lat, m->lon);
    }
    for (int i = 0; i < ls_sketch_count(); i++) {
        const ls_sketch_t *s = ls_sketch_at(i);
        if (!s || s->n < 2) continue;
        int cx, cy;
        if (!map_cell_of(s->lat[s->n - 1], s->lon[s->n - 1], a, pw, ph, &cx, &cy)) continue;
        char len[24];
        const bool miles = ls_units_imperial();
        snprintf(len, sizeof(len), "%.2f%s", ls_sketch_length_m(s) / (miles ? LS_GEO_M_PER_MILE : 1000), miles ? "mi" : "km");
        const bool sel = s_sel == SEL_LINE && s_sel_index == i;
        if (sel != priority) continue;
        place_label_key(sf, a, cx, cy, 2, s->name, len,
                    sel ? TUI_ATTR(TUI_BLACK, s->hue | TUI_BRIGHT) : TUI_ATTR(s->origin.received ? TUI_MAGENTA|TUI_BRIGHT : s->hue | TUI_BRIGHT, TUI_BLACK), sel,map_object_key(7,s->id),MAP_LABEL_RIGHT);
        hit_label(HIT_LINE, (uint32_t)i, s->lat[s->n - 1], s->lon[s->n - 1]);
    }
    if (priority) return;
    double tlat, tlon;
    char tname[24];
    if (ls_compass_target(&tlat, &tlon, tname, sizeof(tname))) {
        int cx, cy;
        if (map_cell_of(tlat, tlon, a, pw, ph, &cx, &cy)) {
            char l1[32];
            snprintf(l1, sizeof(l1), "GO TO %.18s", tname);
            place_label_key(sf, a, cx, cy, 3, l1, NULL, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK), false,
                map_object_key(8,3),MAP_LABEL_RIGHT);
        }
    }
}

/* -------------------------------------------------------- off the pane -- */

/* Something worth finding that is not in view gets an arrow on the edge of
   the pane pointing at it, with its name and how far. Tapping the arrow
   goes there. */
typedef struct { double fx, fy, lat, lon, ex, ey; uint8_t kind; uint32_t id; char name[12]; uint8_t hue, count; int squawk; bool priority; } edge_t;
#define EDGES_MAX 8
EXT_RAM_BSS_ATTR static edge_t s_edges[EDGES_MAX];
static int    s_nedges;

static void edge_add(double fx, double fy, double lat, double lon, uint8_t kind, uint32_t id,
                     const char *name, uint8_t hue)
{
    if (s_nedges >= EDGES_MAX) return;
    edge_t *e = &s_edges[s_nedges++];
    e->fx = fx; e->fy = fy; e->lat = lat; e->lon = lon; e->kind = kind; e->id = id; e->hue = hue;
    e->squawk=0;
    e->priority=true;
    snprintf(e->name, sizeof(e->name), "%.10s", name);
}

static void edges_collect(int pw, int ph)
{
    s_nedges = 0;
    /* The selection always, then the nearest aircraft out of view. */
    if (s_sel == SEL_AIR) {
        for(int k=0;k<tracks.nout;k++) {
            int s=tracks.outside[k];
            const air_view_t *v = &s_air[s];
            const adsb_aircraft_t *ac = map_air(s);
            if (v->on && !v->inside && adsb_state_key(ac) == s_sel_icao)
                edge_add(v->fx, v->fy, v->lat, v->lon, HIT_AIR, adsb_state_key(ac),
                         ac->callsign[0] ? ac->callsign : "selected", TUI_WHITE | TUI_BRIGHT);
        }
    } else if (s_sel == SEL_MARK) {
        const ls_mark_t *m = ls_marks_at(s_sel_index);
        double fx, fy;
        if (m && frame_px(m->lat, m->lon, pw, ph, &fx, &fy) && (fx < 0 || fy < 0 || fx >= pw || fy >= ph))
            edge_add(fx, fy, m->lat, m->lon, HIT_MARK, (uint32_t)s_sel_index, m->name, (m->origin.received ? TUI_MAGENTA|TUI_BRIGHT : mark_hue(m->icon)));
    } else if (s_sel == SEL_LINE) {
        const ls_sketch_t *line=ls_sketch_at(s_sel_index);
        double fx,fy;
        if(line && line->n>=2) {
            int i=line->n-1;
            if(frame_px(line->lat[i],line->lon[i],pw,ph,&fx,&fy) && (fx<0 || fy<0 || fx>=pw || fy>=ph))
                edge_add(fx,fy,line->lat[i],line->lon[i],HIT_LINE,s_sel_index,line->name,line->hue);
        }
    } else if (s_sel == SEL_NODE) {
        for (int i = 0; i < s_npeers; i++) {
            const ls_mesh_peer_t *p = &s_map_peers[i];
            double fx, fy;
            if (p->has_loc && !strcmp(p->id, s_sel_node) &&
                frame_px(p->lat_e6 / 1e6, p->lon_e6 / 1e6, pw, ph, &fx, &fy) &&
                (fx < 0 || fy < 0 || fx >= pw || fy >= ph))
                edge_add(fx, fy, p->lat_e6 / 1e6, p->lon_e6 / 1e6, HIT_NODE, (uint32_t)i,
                         p->name[0] ? p->name : p->id, TUI_MAGENTA | TUI_BRIGHT);
        }
    }
    if (!layer(L_AIR)) return;
    for (int k=0;k<tracks.nout && s_nedges<EDGES_MAX;k++) {
        int i=tracks.outside[k];
        const air_view_t *v=&s_air[i];
        if(!v->on || v->inside || !v->emergency) continue;
        const adsb_aircraft_t *ac=map_air(i);
        if(s_sel!=SEL_AIR || s_sel_icao!=adsb_state_key(ac))
            edge_add(v->fx,v->fy,v->lat,v->lon,HIT_AIR,adsb_state_key(ac),
                     ac->callsign[0]?ac->callsign:"EMERG",TUI_RED|TUI_BRIGHT);
        s_edges[s_sel==SEL_AIR && s_sel_icao==adsb_state_key(ac)?0:s_nedges-1].squawk=v->squawk;
    }
    /* The rest as a count at the side they are off, pointing at the nearest
       of them; a tap goes to that one. */
    for (int i = 0; i < 4 && s_nedges < EDGES_MAX; i++) {
        if (!away[i].n) continue;
        const air_view_t *v = &s_air[away[i].slot];
        char name[12];
        snprintf(name, sizeof name, "%d AIR", away[i].n);
        edge_add(v->fx, v->fy, v->lat, v->lon, HIT_AIR, adsb_state_key(map_air(away[i].slot)), name, TUI_YELLOW);
        s_edges[s_nedges - 1].priority = false;
        s_edges[s_nedges - 1].count = (uint8_t)(i + 1);
    }
}

/* Where the line from the centre to (fx, fy) leaves the frame, pulled in
   by a margin. */
static void edge_point(int pw, int ph, double fx, double fy, double margin, double *ex, double *ey)
{
    const double cx = pw / 2.0, cy = ph / 2.0;
    const double vx = fx - cx, vy = fy - cy;
    double t = 1e9;
    if (vx > 0) t = fmin(t, (pw - margin - cx) / vx);
    if (vx < 0) t = fmin(t, (margin - cx) / vx);
    if (vy > 0) t = fmin(t, (ph - margin - cy) / vy);
    if (vy < 0) t = fmin(t, (margin - cy) / vy);
    if (t > 1) t = 1;
    *ex = cx + vx * t;
    *ey = cy + vy * t;
}

static void edges_canvas(tui_rect a, int pw, int ph)
{
    for (int i = 0; i < s_nedges; i++) {
        edge_t *e = &s_edges[i];
        double ex, ey;
        edge_point(pw, ph, e->fx, e->fy, 2.0 * sub_x(), &ex, &ey);
        /* Two that way: the second stands beside the first, not on it. */
        for (int j = 0; j < i; j++) {
            if (fabs(ex - s_edges[j].ex) >= 12 * sub_x() || fabs(ey - s_edges[j].ey) >= 4 * sub_y()) continue;
            if (ex < 3 * sub_x() || ex > pw - 3 * sub_x()) ey = s_edges[j].ey + (ey > ph / 2.0 ? -4 : 4) * sub_y();
            else ex = s_edges[j].ex + (ex > pw / 2.0 ? -12 : 12) * sub_x();
        }
        e->ex = ex; e->ey = ey;
        int tx, ty;
        px_dot(ex, ey, &tx, &ty);
        const double ang = atan2(e->fy - ph / 2.0, e->fx - pw / 2.0);
        const uint8_t at = TUI_ATTR(e->hue, TUI_BLACK);
        /* An arrowhead pointing out of the pane, and its shaft. */
        for (int side = -1; side <= 1; side += 2) {
            const double b = ang + M_PI + side * 0.55;
            ls_ink_line(tx, ty, tx + (int)lround(4 * cos(b)), ty + (int)lround(4 * sin(b) * 1.1), at, 9, 0);
        }
        ls_ink_line(tx, ty, tx - (int)lround(6 * cos(ang)), ty - (int)lround(6 * sin(ang)), at, 9, 0);
        claim_dots(tx, ty, 4, a.w, a.h);
        hit_add(a.x + tx / 2, a.y + ty / 3, (uint8_t)(e->kind | HIT_EDGE), e->id, e->lat, e->lon);
    }
}

static void edges_text(tui_surface *sf, tui_rect a, int pw, int ph, bool priority)
{
    double rlat = 0, rlon = 0, clat = 0, clon = 0;
    const bool have_rx = receiver_at(&rlat, &rlon, NULL);
    ls_map_get_center(&clat, &clon);
    for (int i = 0; i < s_nedges; i++) {
        const edge_t *e = &s_edges[i];
        if (e->priority != priority) continue;
        const double ex = e->ex, ey = e->ey;
        const int cx = (int)(ex / sub_x()), cy = (int)(ey / sub_y());
        char dist[24];
        range_words(dist, sizeof(dist), have_rx ? rlat : clat, have_rx ? rlon : clon, e->lat, e->lon);
        char *sp = strchr(dist, ' ');
        if (sp && strchr(sp + 1, ' ')) *strchr(sp + 1, ' ') = 0;   /* "12nm NE" */
        uint32_t identity=e->count ? e->count : e->id;
        if(e->kind==HIT_NODE && e->id<(uint32_t)s_npeers)
            identity=map_label_key(s_map_peers[e->id].id,0);
        if (e->squawk) snprintf(dist,sizeof(dist),"SQ%04d",e->squawk);
        tui_rect in = a;
        in.w -= 2;                                       /* clear of the glass's edge */
        place_label_key(sf, in, cx, cy, 3, e->name, e->count ? NULL : dist,
            e->squawk ? TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_RED) : TUI_ATTR(e->hue, TUI_BLACK), priority,
            map_object_key(e->count ? 48 : 16+e->kind,identity),cx > a.w / 2 ? MAP_LABEL_LEFT : MAP_LABEL_RIGHT);
        hit_label((uint8_t)(e->kind | HIT_EDGE), e->id, e->lat, e->lon);
    }
}

/* Retain tracked objects even outside the viewport or with labels hidden.
 * Only absent identities are evicted; changing a view cannot reset dwell. */
static void live_labels_begin(bool preview) {
    map_sticky_begin(s_live_history);
#ifdef LS_MAP_AUDIT
    if (getenv("LSSIM_STICKY_FULL")) s_live_history->count=MAP_STICKY_MEMORY;
#endif
    for(int i=0;i<s_live_history->count;i++) {
        map_sticky_entry *entry=s_live_history->at+i;
        unsigned domain=entry->key>>32;
        if(domain!=1 && domain!=16+HIT_AIR) continue;
        uint32_t id=(uint32_t)entry->key;
        entry->seen=id && *track_key(id)==id;
    }
    if(preview) return;
    for(int i=0;i<s_npeers;i++) {
        uint32_t id=map_label_key(s_map_peers[i].id,0);
        map_sticky_retain(s_live_history,map_object_key(2,id));
        map_sticky_retain(s_live_history,map_object_key(16+HIT_NODE,id));
    }
    for(int i=0;i<s_aprs_count;i++)
        map_sticky_retain(s_live_history,map_object_key(3,map_label_key(s_aprs_points[i].call,0)));
    for(int i=0;i<s_ais_count;i++)
        map_sticky_retain(s_live_history,map_object_key(4,s_ais_points[i].mmsi));
    for(int i=0;i<s_sonde_labels_n;i++)
        map_sticky_retain(s_live_history,map_object_key(5,map_label_key(s_sonde_labels[i].serial,0)));
    for(int i=0;i<ls_marks_count();i++)
        map_sticky_retain(s_live_history,map_object_key(6,ls_marks_at(i)->id));
    for(int i=0;i<ls_sketch_count();i++)
        map_sticky_retain(s_live_history,map_object_key(7,ls_sketch_at(i)->id));
}

/* ---------------------------------------------------------------- card -- */

/* A report's card. Every other card is the kit's (ls_mapkit.h). */
static int card_lines(char lines[][40], int max, char *title, size_t tcap)
{
    int n = 0;
    if (s_sel != SEL_REPORT) return 0;
    const ls_obs_point *p=&reports.point[s_sel_index];
    const lap_observation_t *r=&p->sample;
    static const char *const metric[]={"","Position","WiFi dBm","BLE dBm","Floor dBFS","Burst","Temp C","RH %","Pa","LoRa dBm","SNR dB"};
    unsigned age=report_age(p);
    snprintf(title,tcap,"%s",r->name[0]?r->name:"REPORT");
    snprintf(lines[n++],40,"%s %llX",r->source==LAP_OBS_BEAM?"BLE":r->source==LAP_OBS_MT?"MT":"MC",
             (unsigned long long)r->reporter);
    const bool imperial=ls_units_imperial();
    if(imperial && r->metric==LAP_OBS_TEMP)
        snprintf(lines[n++],40,"Temp %.1f F",r->value*.018+32);
    else if(r->metric==LAP_OBS_PRESSURE)
        snprintf(lines[n++],40,imperial?"%.2f inHg":"%.1f hPa",r->value*(imperial?.0002952998:.01));
    else if(r->metric!=LAP_OBS_FIX)
        snprintf(lines[n++],40,"%s %.2f",metric[r->metric],r->value/
            (r->metric==LAP_OBS_TEMP || r->metric==LAP_OBS_HUM?100.0:
             r->metric==LAP_OBS_BURST?1.0:10.0));
    snprintf(lines[n++],40,"Age %us   n=%u",age,(unsigned)p->count);
    snprintf(lines[n++],40,"Fix %us  %s",age+r->fix_age,age+r->fix_age>15?"STALE":"reported");
    if(r->error_m) snprintf(lines[n++],40,imperial?"Error %.0f ft":"Error %.0f m",r->error_m*(imperial?3.28084:1.));
    if(r->flags&LAP_OBS_UNVERIFIED) snprintf(lines[n++],40,"Unverified");
    int here=1;
    for(int j=reports.pin[s_sel_index].next;j!=s_sel_index && here<reports.count;j=reports.pin[j].next) here++;
    if(here>1) snprintf(lines[n++],40,"%d reports here  >",here);
    return n < max ? n : max;
}

EXT_RAM_BSS_ATTR static char s_card_text[8][40];
EXT_RAM_BSS_ATTR static char s_card_title[24];

static tui_rect card_rect_for(tui_rect body)
{
    if (s_sel == SEL_NONE || s_card_hidden || body.w < 30 || body.h < 11) return tui_rect_make(0, -1, 0, 0);
    char (*lines)[40] = s_card_text;
    char *title = s_card_title;
    title[0] = 0;
    const int n = card_lines(lines, 8, title, sizeof(s_card_title));
    if (n <= 0) return tui_rect_make(0, -1, 0, 0);
    int w = (int)strlen(title) + 6;
    for (int i = 0; i < n; i++) if ((int)strlen(lines[i]) + 4 > w) w = (int)strlen(lines[i]) + 4;
    if (w > body.w - 2) w = body.w - 2;
    const int h = n + 2;
    if (ls_tui_is_wide()) return tui_rect_make(body.x + 1, body.y + 1, w, h);
    return tui_rect_make(body.x + 1, body.y + body.h - h - 1, w, h);
}

static void draw_card(tui_surface *sf, tui_rect r)
{
    if (r.h <= 0) return;
    char (*lines)[40] = s_card_text;
    char *title = s_card_title;
    title[0] = 0;
    const int n = card_lines(lines, 8, title, sizeof(s_card_title));
    tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_panel_box(sf, r, title, TUI_CYAN);
    for (int i = 0; i < n && i < r.h - 2; i++)
        tui_put_str(sf, r, r.x + 2, r.y + 1 + i, lines[i], TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
}

/* Pickers, marker and line editing, sharing and the actions: each runs on
   a tap, a key or a received message, never per frame. */
LS_COLD_BEGIN
/* ------------------------------------------------------------- pickers -- */

/* Everything worth going to, in one list: aircraft and nodes nearest the
   centre first, then markers, lines and the places named in view. */
typedef struct { uint8_t kind; uint32_t id; double lat, lon; char node[17]; } goto_t;
EXT_RAM_BSS_ATTR static goto_t s_goto[LS_PICKER_MAX];
static int s_ngoto;
static int s_find_pw, s_find_ph;

static void coordinates_done(const char *text) {
    double lat,lon;char tail;
    if(sscanf(text," %lf , %lf %c",&lat,&lon,&tail)!=2 ||
        !isfinite(lat) || !isfinite(lon) || fabs(lat)>85 || fabs(lon)>180) {
        say(LS_TEXT(t_scr_map_use_latitude_longitude_lat, "Use latitude, longitude (lat +/-85, lon +/-180)"));return;
    }
    select_none();jump_to(lat,lon);
}

static void goto_pick(int i)
{
    if (i < 0 || i >= s_ngoto) return;
    const goto_t *g = &s_goto[i];
    if(g->kind==255) { ls_place_search_goto(jump_to);return; }
    if(g->kind==254) { ls_keyboard_open("LATITUDE, LONGITUDE","",63,coordinates_done);return; }
    s_track = false;
    switch (g->kind) {
    case HIT_AIR:  select_air(g->id); break;
    case HIT_NODE: select_node(g->node); break;
    case HIT_MARK: select_mark(SEL_MARK, (int)g->id); break;
    case HIT_LINE: select_mark(SEL_LINE, (int)g->id); break;
    default:       select_none(); break;
    }
    jump_to(g->lat, g->lon);
}

static void goto_add(uint8_t kind, uint32_t id, double lat, double lon, const char *node,
                     const char *label, const char *detail)
{
    if (s_ngoto >= LS_PICKER_MAX) return;
    if (!ls_picker_add(label, detail)) return;
    goto_t *g = &s_goto[s_ngoto++];
    g->kind = kind; g->id = id; g->lat = lat; g->lon = lon;
    snprintf(g->node, sizeof(g->node), "%s", node ? node : "");
}

/* The key carries one range and bearing. Aircraft altitude and contact
   age are on the selected object's card. */
static void goto_range(char *out, size_t n, double lat, double lon, double to_lat, double to_lon)
{
    double bearing, metres;
    ls_geo_bearing_range(lat, lon, to_lat, to_lon, &bearing, &metres);
    const bool miles = ls_units_imperial();
    const double d = metres / (miles ? LS_GEO_M_PER_MILE : 1000);
    if (metres < 50) snprintf(out, n, "here");
    else snprintf(out, n, d < 10 ? "%.1f%s %s" : "%.0f%s %s", d,
                  miles ? "mi" : "km", ls_geo_compass(bearing));
}

static ls_act_status_t a_map_find(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    s_ngoto = 0;
    ls_picker_open("GO TO", goto_pick);
    list_back();
    goto_add(255,0,0,0,NULL,"SEARCH PLACES",NULL);
    goto_add(254,0,0,0,NULL,"COORDINATES",NULL);
    if(s_receiver_fresh) goto_add(0,0,s_receiver.lat_deg,s_receiver.lon_deg,NULL,"RECEIVER","GPS");
    float hl,ho;
    if(settings_get_home(&hl,&ho)) goto_add(0,0,hl,ho,NULL,"HOME","saved");
    double good_lat,good_lon;
    if(s_have_covered_view) { good_lat=s_covered_lat;good_lon=s_covered_lon; }
    if(s_have_covered_view || ls_map_last_good(&good_lat,&good_lon,NULL))
        goto_add(0,0,good_lat,good_lon,NULL,"LAST COVERED VIEW",NULL);
    double clat, clon;
    ls_map_get_center(&clat, &clon);
    double rlat = clat, rlon = clon;
    receiver_at(&rlat, &rlon, NULL);
    char detail[LS_PICKER_DETAIL], label[LS_PICKER_TEXT], rng[28];

    /* Aircraft by range from here. */
    EXT_RAM_BSS_ATTR static int order[MAP_AIR_CAP];
    EXT_RAM_BSS_ATTR static double dist[MAP_AIR_CAP];
    int m = 0;
    const int64_t now = esp_timer_get_time();
    for (int s = 0; s < MAP_AIR_COUNT; s++) {
        const adsb_aircraft_t *ac = map_air(s);
        if (!ac || !ac->active || !ac->pos_valid || now - ac->pos_ts_us > AIRCRAFT_SHOW_US) continue;
        double b, d;
        ls_geo_bearing_range(rlat, rlon, ac->lat, ac->lon, &b, &d);
        int j = m++;
        while (j > 0 && dist[j - 1] > d) { dist[j] = dist[j - 1]; order[j] = order[j - 1]; j--; }
        dist[j] = d; order[j] = s;
    }
    for (int k = 0; k < m; k++) {
        const adsb_aircraft_t *ac = map_air(order[k]);
        if (ac->callsign[0]) snprintf(label, sizeof(label), "AIR %.8s", ac->callsign);
        else snprintf(label, sizeof(label), "AIR %06lX", (unsigned long)ac->icao);
        goto_range(rng, sizeof(rng), rlat, rlon, ac->lat, ac->lon);
        goto_add(HIT_AIR, adsb_state_key(ac), ac->lat, ac->lon, NULL, label, rng);
    }
    ls_mesh_peer_t p;
    for (int r = 0; r < LS_MESH_MAX_PEERS && ls_mesh_peer_at(r, &p); r++) {
        if (!p.has_loc) continue;
        snprintf(label, sizeof(label), "NODE %.20s", p.name[0] ? p.name : p.id);
        goto_range(rng, sizeof(rng), rlat, rlon, p.lat_e6 / 1e6, p.lon_e6 / 1e6);
        goto_add(HIT_NODE, 0, p.lat_e6 / 1e6, p.lon_e6 / 1e6, p.id, label, rng);
    }
    s_mapn_rev = ls_nodes_rev();
    s_nmapn = ls_nodes_copy(s_mapn, LS_NODES_MAX, LS_NODE_F_POS);
    for (int i = 0, shown = 0; i < s_nmapn && shown < 12; i++) {
        const ls_node_t *nd = &s_mapn[i];
        if (mapn_live(nd)) continue;
        shown++;
        if (nd->name[0] || nd->short_name[0])
            snprintf(label, sizeof(label), "%s %.20s", ls_node_net_tag(nd->net),
                     nd->name[0] ? nd->name : nd->short_name);
        else
            snprintf(label, sizeof(label), "%s %08lX", ls_node_net_tag(nd->net), (unsigned long)(nd->id & 0xFFFFFFFFu));
        const double la = nd->lat_e7 / 1e7, lo = nd->lon_e7 / 1e7;
        goto_range(rng, sizeof(rng), rlat, rlon, la, lo);
        goto_add(0, 0, la, lo, NULL, label, rng);
    }
    for (int i = 0; i < ls_marks_count(); i++) {
        const ls_mark_t *mk = ls_marks_at(i);
        snprintf(label, sizeof(label), "%c %.24s", ls_mark_icon_char(mk->icon), mk->name);
        goto_range(rng, sizeof(rng), rlat, rlon, mk->lat, mk->lon);
        goto_add(HIT_MARK, (uint32_t)i, mk->lat, mk->lon, NULL, label, rng);
    }
    for (int i = 0; i < ls_sketch_count(); i++) {
        const ls_sketch_t *s = ls_sketch_at(i);
        snprintf(label, sizeof(label), "~ %.24s", s->name);
        snprintf(detail, sizeof(detail), "%.2f mi", ls_sketch_length_m(s) / LS_GEO_M_PER_MILE);
        goto_add(HIT_LINE, (uint32_t)i, s->lat[0], s->lon[0], NULL, label, detail);
    }
    /* Places named in the current view, most important first. */
    const carto_label *L = NULL;
    const int n = ls_map_labels(&L);
    if (L && n > 0 && !ls_map_status()) {
        ls_map_render(&s_find_pw, &s_find_ph);
        EXT_RAM_BSS_ATTR static int ord[64];
        int mm = 0;
        for (int i = 0; i < n && i < 64; i++) {
            int j = mm++;
            while (j > 0 && importance(&L[ord[j - 1]]) < importance(&L[i])) { ord[j] = ord[j - 1]; j--; }
            ord[j] = i;
        }
        for (int k = 0; k < mm; k++) {
            const carto_label *lb = &L[ord[k]];
            double lat, lon;
            frame_ll(lb->x, lb->y, s_find_pw, s_find_ph, &lat, &lon);
            goto_range(rng, sizeof(rng), rlat, rlon, lat, lon);
            goto_add(0, 0, lat, lon, NULL, lb->text, rng);
        }
    }
    if (!s_ngoto) ls_picker_empty_reason(LS_TEXT(t_scr_map_nothing_to_go_to, "nothing to go to yet: no aircraft, nodes, markers or places in view"));
    static char note[40];
    snprintf(note, sizeof(note), "%d to choose from", s_ngoto);
    out->kind = LS_VAL_TEXT;
    out->s = note;
    return LS_ACT_OK;
}

/* Editing a marker or a line: one list of what can be done to it. */
static int s_edit_index;
static sel_kind_t s_edit_kind;

static void open_app(const char *id)
{
    const ls_app_t *app = ls_app_by_id(id);
    const int idx = (app && app->screen) ? ls_tui_screen_index_of(app->screen) : -1;
    if (idx >= 0) ls_tui_screen_show(idx);
}

static bool marks_notice(ls_notice_t *out) {
    static const char *previous;
    const char *status=ls_marks_save_status();
    bool failed=status && strstr(status,"NOT SAVED") && ls_marks_error();
    bool changed=status!=previous;previous=status;
    if(!failed || !changed) {
        const ls_mapkit *kit=ls_kit();
        if(!kit || !kit->crossing(out->body,sizeof out->body)) return false;
        strcpy(out->title,"MAP FENCE");
        out->accent=TUI_YELLOW;out->steady=true;out->quiet=true;
        out->screen=s_notice_screen;out->notify_visible=true;
        return true;
    }
    snprintf(out->title,sizeof(out->title),"MAP");
    snprintf(out->body,sizeof(out->body),"%s. %s",status,ls_marks_error()?ls_marks_error():"");
    out->accent=TUI_YELLOW;out->quiet=true;
    out->screen=s_notice_screen;out->notify_visible=true;
    return true;
}

static const char *save_or_say(void)
{
    const char *status=ls_marks_save() ? ls_marks_save_status() : ls_marks_error();
    if(!status) status="not saved";
    say(status);return status;
}

static void rename_done(const char *text)
{
    const bool ok = s_edit_kind == SEL_MARK ? ls_marks_rename(s_edit_index, text)
                                            : ls_sketch_rename(s_edit_index, text);
    if (ok) save_or_say();
}

static void open_edit(void);
static void icon_done(int i)
{
    if (ls_marks_set_icon(s_edit_index, i)) save_or_say();
    open_edit();
    ls_picker_select(3);
}

static void open_marks(void);
static void open_lines(void);
static bool s_clear_marks;
static void delete_confirm(int i)
{
    if(i!=0) return;
    if(s_clear_marks) ls_marks_clear();
    else if(s_edit_kind==SEL_MARK) ls_marks_delete(s_edit_index);
    else ls_sketch_delete(s_edit_index);
    select_none();save_or_say();options_again();
}
static void confirm_nav(int i,int dir) { if(dir<0) { if(s_clear_marks) options_again();else open_edit(); } else delete_confirm(i); }
static void confirm_delete(bool all)
{
    s_clear_marks=all;
    ls_picker_open(all ? "CLEAR ALL MARKERS?" : "DELETE SELECTED ITEM?",delete_confirm);
    ls_picker_add("YES, DELETE",all ? "pins only" : NULL);
    ls_picker_as(LS_PICK_ERASE);
    ls_picker_back(all ? options_again : open_edit);ls_picker_navigation(confirm_nav);
}

static EXT_RAM_BSS_ATTR ls_share_rx_t s_share_rx;
static EXT_RAM_BSS_ATTR ls_share_item_t s_share_in,s_share_out;
static EXT_RAM_BSS_ATTR struct { char id[17];int chan; } s_dest[LS_MESH_MAX_PEERS+LS_MESH_MAX_CHANNELS];
static int s_ndest,s_send_dest,s_send_part,s_send_total;
static int64_t s_send_after;
static char s_dm_id[17];

static void received_open(uint32_t id)
{
    for(int i=0;i<ls_marks_count();i++) {
        const ls_mark_t *m=ls_marks_at(i);
        if(m->id==id) { select_mark(SEL_MARK,i);jump_to(m->lat,m->lon);goto shown; }
    }
    for(int i=0;i<ls_sketch_count();i++) {
        const ls_sketch_t *l=ls_sketch_at(i);
        if(l->id==id) { select_mark(SEL_LINE,i);jump_to(l->lat[0],l->lon[0]);goto shown; }
    }
    say(LS_TEXT(t_scr_map_received_item_was_deleted, "received item was deleted"));return;
shown:
    layers_set(s_layers|L_MARKS);s_card_hidden=false;
}
bool ls_scr_map_receive(const ls_mesh_msg_t *m,ls_notice_t *out)
{
    if(!m || m->mine || !out) return false;
    const char *text=m->text;char sender[24],source[48];
    if(m->direct) {
        snprintf(sender,sizeof(sender),"%s",m->sender[0] ? m->sender : m->peer);
        snprintf(source,sizeof(source),"D:%s",m->peer);
    } else {
        const char *colon=strstr(text,": ");
        if(!colon || colon==text || colon-text>=24) return false;
        snprintf(sender,sizeof(sender),"%.*s",(int)(colon-text),text);
        text=colon+2;snprintf(source,sizeof(source),"C%u:%s",m->chan,sender);
    }
    if(ls_share_receive(&s_share_rx,source,text,(uint32_t)(esp_timer_get_time()/1000000),&s_share_in)!=1) return false;
    int i=ls_share_import(&s_share_in,sender);
    if(i<0) {
        memset(out,0,sizeof(*out));
        snprintf(out->title,sizeof(out->title),"MAP FULL");
        LS_SNPRINTF(t_scr_map_s_sent_a_s, out->body,sizeof(out->body),"%s sent a %s; no room. Free space and ask for a resend.",sender,s_share_in.line ? "route" : "marker");
        out->accent=TUI_YELLOW;out->screen=-1;return true;
    }
    memset(out,0,sizeof(*out));
    extern const ls_tui_screen_t ls_scr_map;
    out->screen=ls_tui_screen_index_of(&ls_scr_map);
    out->open=received_open;
    out->item=s_share_in.line ? ls_sketch_at(i)->id : ls_marks_at(i)->id;
    s_arrival_id=out->item;s_arrival_us=esp_timer_get_time();
    out->accent=TUI_MAGENTA;out->notify_visible=true;
    snprintf(out->title,sizeof(out->title),"MAP RECEIVED");
    snprintf(out->body,sizeof(out->body),"%s sent a %s: %s",sender,s_share_in.line ? "route" : "marker",s_share_in.name);
    return true;
}
/* Serviced from MESH's global notice probe, including while MAP is closed. */
void ls_scr_map_share_poll(void)
{
    int64_t now=esp_timer_get_time();
    ls_share_expire(&s_share_rx,(uint32_t)(now/1000000));
    if(!s_send_part || now<s_send_after) return;
    static EXT_RAM_BSS_ATTR char text[LS_SHARE_TEXT+1];
    esp_err_t err=ESP_ERR_NOT_ALLOWED;
    if(ls_mesh_tx_enabled() && ls_share_encode(&s_share_out,s_send_part,text,sizeof(text)))
        err=s_dest[s_send_dest].chan<0 ? ls_mesh_send_dm_id(s_dest[s_send_dest].id,text) :
            ls_mesh_send_text_on(s_dest[s_send_dest].chan,text);
    if(err!=ESP_OK || s_send_part==s_send_total) {
        ls_notice_t n={.title="MAP SEND",.screen=-1,.accent=TUI_MAGENTA,.notify_visible=true};
        if(err==ESP_OK) LS_SNPRINTF(t_scr_map_queued_d_d_parts, n.body,sizeof(n.body),"Queued %d/%d parts. See MESH for delivery status.",s_send_part,s_send_total);
        else LS_SNPRINTF(t_scr_map_stopped_d_d_queued, n.body,sizeof(n.body),"Stopped: %d/%d queued. %s",s_send_part-1,s_send_total,
            !ls_mesh_tx_enabled() ? "TRANSMIT disarmed" : esp_err_to_name(err));
        ls_notify_post(&n);s_send_part=0;
    } else { s_send_part++;s_send_after=now+1000000; }
}
static void destination_nav(int i,int dir);
static void destination_pick(int i)
{
    if(i<0 || i>=s_ndest) return;
    if(!ls_mesh_tx_enabled()) { ls_picker_note(LS_TEXT(t_scr_map_transmit_disarmed_arm_in, "TRANSMIT disarmed; arm in MESH"));return; }
    ls_picker_close();
    s_send_dest=i;s_send_part=1;s_send_after=0;
    say(LS_TEXT(t_scr_map_sharing_queued_mesh_reports, "Sharing queued; MESH reports delivery"));
}
static void destination_nav(int i,int dir) { if(dir<0) open_edit();else destination_pick(i); }
static void send_selected(void)
{
    if(s_send_part) { say(LS_TEXT(t_scr_map_a_share_is_already, "a share is already being sent"));return; }
    memset(&s_share_out,0,sizeof(s_share_out));
    static uint32_t serial;
    s_share_out.id=(uint32_t)esp_timer_get_time() ^ ++serial;
    if(s_sel==SEL_MARK) {
        const ls_mark_t *m=ls_marks_at(s_sel_index);if(!m) return;
        s_share_out.n=1;s_share_out.lat[0]=m->lat;s_share_out.lon[0]=m->lon;
        snprintf(s_share_out.name,sizeof(s_share_out.name),"%s",m->name);
    } else if(s_sel==SEL_LINE) {
        const ls_sketch_t *l=ls_sketch_at(s_sel_index);if(!l) return;
        s_share_out.line=true;s_share_out.n=l->n;
        memcpy(s_share_out.lat,l->lat,sizeof(l->lat));memcpy(s_share_out.lon,l->lon,sizeof(l->lon));
        snprintf(s_share_out.name,sizeof(s_share_out.name),"%s",l->name);
    } else return;
    /* Brackets are protocol delimiters; preserve a readable display name. */
    for(char *p=s_share_out.name;*p;p++) if(*p=='[' || *p==']') *p='-';
    s_send_total=ls_share_parts(&s_share_out);if(!s_send_total) { say(LS_TEXT(t_scr_map_item_cannot_be_encoded, "item cannot be encoded"));return; }
    ls_picker_open("SEND TO",destination_pick);ls_picker_keep_open();ls_picker_back(open_edit);ls_picker_navigation(destination_nav);s_ndest=0;
    char detail[40];snprintf(detail,sizeof(detail),"send %d part%s",s_send_total,s_send_total==1 ? "" : "s");
    ls_picker_note(ls_mesh_tx_enabled() ? detail : "TRANSMIT disarmed; arm in MESH");
    ls_mesh_peer_t peer;
    for(int i=0;ls_mesh_peer_at(i,&peer) && i<LS_MESH_MAX_PEERS;i++) {
        snprintf(s_dest[s_ndest].id,sizeof(s_dest[0].id),"%s",peer.id);
        s_dest[s_ndest++].chan=-1;ls_picker_add(peer.name[0] ? peer.name : peer.id,"DM");
    }
    static EXT_RAM_BSS_ATTR ls_mesh_chan_t channels[LS_MESH_MAX_CHANNELS];
    int n=ls_mesh_channels(channels,LS_MESH_MAX_CHANNELS);
    for(int i=0;i<n;i++) if(channels[i].fixed || channels[i].psk[0]) {
        s_dest[s_ndest++].chan=i;ls_picker_add(channels[i].name,"CHANNEL");
    }
    ls_picker_empty_reason(LS_TEXT(t_scr_map_no_contacts_or_configured, "no contacts or configured channels"));
}
static void dm_done(const char *text)
{
    if(!text || !*text) return;
    if(!ls_mesh_tx_enabled()) { say(LS_TEXT(t_scr_map_transmit_disarmed_nothing_sent, "TRANSMIT disarmed; nothing sent"));return; }
    esp_err_t err=ls_mesh_send_dm_id(s_dm_id,text);
    say(err==ESP_OK ? "DM queued; see MESH for delivery" : esp_err_to_name(err));
}
static void dm_selected(void)
{
    if(s_sel!=SEL_NODE) { say(LS_KEYS(LS_TEXT(t_scr_map_b_selects_a_mesh, "B selects a mesh peer first"), "Tap a mesh peer first"));return; }
    snprintf(s_dm_id,sizeof(s_dm_id),"%s",s_sel_node);
    ls_keyboard_open("MESH DM", "",LS_SHARE_TEXT,dm_done);
}

static void edit_done(int i)
{
    if (s_edit_kind == SEL_MARK) {
        const ls_mark_t *m = ls_marks_at(s_edit_index);
        if (!m) return;
        switch (i) {
        case 0: jump_to(m->lat, m->lon); break;
        case 1:
            ls_compass_set_target(m->lat, m->lon, m->name);
            open_app("compass");
            break;
        case 2: ls_keyboard_open("MARKER NAME", m->name, LS_MARK_NAME - 1, rename_done); break;
        case 3:
            ls_picker_open("SYMBOL", icon_done);
            for (int k = 0; k < LS_MARK__COUNT; k++) {
                char lab[24];
                snprintf(lab, sizeof(lab), "%c  %s", ls_mark_icon_char(k), ls_mark_icon_name(k));
                ls_picker_add(lab, k == m->icon ? "current" : "");
            }
            ls_picker_select(m->icon);
            ls_picker_back(open_edit);
            break;
        case 4: {
            char body[96];
            LS_SNPRINTF(t_scr_map_map_6f_6f_z, body, sizeof(body), "> MAP %.6f, %.6f  z%d", m->lat, m->lon, ls_map_zoom());
            say(ls_notes_mark(m->name, body) ? "saved to NOTES" : "NOTES could not take it");
            break;
        }
        case 5: confirm_delete(false);break;
        case 6: {
            double lat,lon;ls_map_get_center(&lat,&lon);
            if(ls_marks_move(s_edit_index,lat,lon)) save_or_say();
            break;
        }
        case 7: send_selected();break;
        case 8: if(ls_marks_accept(false,s_edit_index)) save_or_say();break;
        default: break;
        }
        return;
    }
    const ls_sketch_t *s = ls_sketch_at(s_edit_index);
    if (!s) return;
    switch (i) {
    case 0: jump_to(s->lat[0], s->lon[0]); break;
    case 1: ls_keyboard_open("LINE NAME", s->name, LS_MARK_NAME - 1, rename_done); break;
    case 2: {
        char body[96];
        LS_SNPRINTF(t_scr_map_map_6f_6f_z_2, body, sizeof(body), "> MAP %.6f, %.6f  z%d\n%.2f mi, %d points", s->lat[0], s->lon[0],
                 ls_map_zoom(), ls_sketch_length_m(s) / LS_GEO_M_PER_MILE, s->n);
        say(ls_notes_mark(s->name, body) ? "saved to NOTES" : "NOTES could not take it");
        break;
    }
    case 3: confirm_delete(false);break;
    case 4: send_selected();break;
    case 5: if(ls_marks_accept(true,s_edit_index)) save_or_say();break;
    default: break;
    }
}

static void edit_nav(int i,int dir) { if(dir>0) edit_done(i);else if(s_edit_kind==SEL_MARK) open_marks();else open_lines(); }
static void open_edit(void)
{
    if (s_sel == SEL_MARK && ls_marks_at(s_sel_index)) {
        s_edit_kind = SEL_MARK;
        s_edit_index = s_sel_index;
        ls_picker_open(ls_marks_at(s_sel_index)->name, edit_done);
        ls_picker_options(1, true);
        ls_picker_add("Go to it", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add(LS_TEXT(t_scr_map_navigate_with_compass, "Navigate with COMPASS"), NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("Rename", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("Symbol", ls_mark_icon_name(ls_marks_at(s_sel_index)->icon));
        ls_picker_add("Save to NOTES", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("DELETE", NULL); ls_picker_as(LS_PICK_ERASE);
        ls_picker_add("MOVE HERE", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("SEND over MeshCore",ls_mesh_tx_enabled() ? "enabled" : "disarmed"); ls_picker_as(LS_PICK_OPEN);
        ls_picker_add("SAVE received item",ls_marks_at(s_sel_index)->origin.received ? "received" : "local"); ls_picker_as(LS_PICK_DO);
        ls_picker_back(open_marks);ls_picker_navigation(edit_nav);
    } else if (s_sel == SEL_LINE && ls_sketch_at(s_sel_index)) {
        s_edit_kind = SEL_LINE;
        s_edit_index = s_sel_index;
        ls_picker_open(ls_sketch_at(s_sel_index)->name, edit_done);
        ls_picker_options(1, true);
        ls_picker_add("Go to its start", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("Rename", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("Save to NOTES", NULL); ls_picker_as(LS_PICK_DO);
        ls_picker_add("DELETE", NULL); ls_picker_as(LS_PICK_ERASE);
        ls_picker_add("SEND over MeshCore",ls_mesh_tx_enabled() ? "enabled" : "disarmed"); ls_picker_as(LS_PICK_OPEN);
        ls_picker_add("SAVE received item",ls_sketch_at(s_sel_index)->origin.received ? "received" : "local"); ls_picker_as(LS_PICK_DO);
        ls_picker_back(open_lines);ls_picker_navigation(edit_nav);
    }
}

/* LAYERS: a list of switches that stays open while they are flipped. */
static ls_act_status_t a_map_layers(const ls_args_t *in, ls_val_t *out);

static const struct { uint32_t bit; const char *name; const char *what; } LAYER_ROWS[] = {
    { L_AIR,     "Aircraft",       "ADS-B positions" },
    { L_TRAILS,  "Flight trails",  "where each has been" },
    { L_VECTORS, "Speed leaders",  "where each will be" },
    { L_BLOCKS,  "Data blocks",    "altitude and speed labels" },
    { L_NOLABEL, "Hide labels",    "symbols only" },
    { L_MESH,    "Mesh nodes",     "peers with a position" },
    { L_APRS,    "APRS stations",  "stations and weather" },
    { L_AIS,     "AIS vessels",    "vessel positions, course" },
    { L_SONDE,   "SONDE",          "RS41 tracks and last fix" },
    { L_LINKS,   "Mesh links",     "lines to nodes heard lately" },
    { L_ROUTE,   "Route",          "planned and walked path" },
    { L_MARKS,   "Markers, lines", "placed by hand" },
    { L_RINGS,   "Range rings",    "distance from here" },
    { L_COVER,   "Coverage",       "furthest aircraft by bearing" },
    { L_RF_HIDE, "RF survey heat", "levels where RF SURVEY walked" },
    { L_FOX_HIDE,"Fox hunt",       "bearings, fix and its ellipse" },
    { L_DRONE_HIDE,"Drones",       "Remote ID positions, operators" },
    { L_PLACES,  "Place names",    "from the map" },
    { MAP_RID_RX,"Remote ID RX", "Request BLE + Wi-Fi on MAP" },
};
#define N_LAYER_ROWS ((int)(sizeof(LAYER_ROWS) / sizeof(LAYER_ROWS[0])))

/* A desk list has room to say what the layer is; a key says on or off. */
static void layer_row(int i)
{
    const bool on=layer_shown(LAYER_ROWS[i].bit);
    char d[LS_PICKER_DETAIL];
    if (ls_tui_compact()) snprintf(d,sizeof(d),"%s  %s",on?"[ON] ":"[off]",LAYER_ROWS[i].what);
    else snprintf(d,sizeof(d),on?"on":"off");
    ls_picker_set_detail(i,d);
    ls_picker_kind(i,LS_PICK_SWITCH,on);
}
static void layer_pick(int i)
{
    if(i>=N_LAYER_ROWS) { ls_layer_menu(N_LAYER_ROWS,i);return; }
    if (i < 0 || i >= N_LAYER_ROWS) return;
    if (LAYER_ROWS[i].bit == MAP_RID_RX) map_rid_rx(!s_rid_rx);
    else layers_set(s_layers ^ LAYER_ROWS[i].bit);
    layer_row(i);
}

static ls_act_status_t a_map_layers(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_picker_open("LAYERS", layer_pick);
    ls_picker_options(0,true);
    ls_picker_keep_open();list_back();
    for (int i = 0; i < N_LAYER_ROWS; i++) {
        ls_picker_add(LAYER_ROWS[i].name, NULL);
        layer_row(i);
        const uint32_t bit=LAYER_ROWS[i].bit;
        const char *group=bit==MAP_RID_RX || (bit & (L_AIR|L_TRAILS|L_VECTORS|L_BLOCKS|L_NOLABEL|L_DRONE_HIDE)) ? "AIR" :
                          bit & (L_MESH|L_LINKS|L_SONDE|L_AIS|L_APRS) ? "STATIONS" : "GROUND";
        ls_picker_group(group);
    }
    out->kind = LS_VAL_TEXT;
    ls_layer_menu(N_LAYER_ROWS,-1);
    out->s = "";
    return LS_ACT_OK;
}

/* STYLE: the map's palette, and how the picture is filled. */
static uint32_t style_bits(void)
{
    return STYLE_V2 | (s_crisp ? STYLE_CRISP : 0) | ((uint32_t)s_source << 21) | ((uint32_t)(s_palette & 0x0F) << 24) | ((uint32_t)s_look << 28);
}

void ls_scr_map_force_view(int view) { s_force_view = view >= 0 && view < MAP_VIEW__COUNT ? view : -1; }
/* Detailed is chosen and the card has no detailed map under the view: the
   world line map is drawn, and a chip says so and leads to TILES. */
static bool s_detail_missing;
static tui_rect s_detail_rect;

/* Which engine draws, from SOURCE and the look: downloaded CartoCore cells
   where the card has them, the world tiles (or a .pmtiles file) elsewhere.
   The look is the same word in both, so nobody chooses tiles by choosing a
   style. */
static void engine_update(void)
{
    style_load();
    /* the outlines alone: no engine to choose until the view is back in */
    if (outline_zoom()) { s_card_covers = false; s_detail_missing = false; return; }
    map_view_t want;
    /* Why the engine changes, for 'carto frames': L look, S source, C what
       the card covers, F forced, A an archive or anything else. */
    static map_look_t was_look = LOOK__COUNT; static map_source_t was_source = SRC__COUNT;
    static bool was_cover;
    bool now_cover = false;
    if (s_force_view >= 0) want = (map_view_t)s_force_view;
    else {
        bool cc = false;
#if LS_CARTOCORE_AVAILABLE
        if (s_source != SRC_ONLINE && !(s_use_archive && ls_map_archive())) {
            /* What the card's engine can draw, from the map worker's list of
               it (catalogued cells and map files, ls_carto_map_nearest): asked
               on arriving, then when the view has moved, never from a frame. */
            static double at_lat = 999, at_lon;
            static int64_t at_us;
            static bool covered, cover_known;
            /* The lowest zoom the map under the view draws (a map file's own,
               the cells catalog's): zoomed out past it the card cannot hold
               the view, and MAP goes on out over the world tiles instead of
               the card's engine pulling the zoom back (11-20: stuck at z8
               over a region file). Kept with the answer, so it needs no lock. */
            static unsigned cover_lo;
            static int at_z = -1;
            double lat, lon;
            ls_map_get_center(&lat, &lon);
            const int64_t now = esp_timer_get_time();
            const bool moved = fabs(lat - at_lat) > 0.02 || fabs(lon - at_lon) > 0.02;
            /* The worker reads the card when asked (cells and map files TILES
               does not list, pushed over USB, a region file count as well) and
               the serial moves once it has. */
            static unsigned scan_seen = ~0u;
            const unsigned scan = ls_carto_map_scan_serial();
            if (at_lat > 900) ls_carto_map_scan_request();
            if (at_lat > 900 || (moved && now - at_us > 1500000) || now - at_us > 20000000 || scan != scan_seen ||
                ls_map_zoom() != at_z) {
                /* Old cells the active catalog does not list never count, so a
                   stale download cannot take the view from the world tiles.
                   While the worker holds its list (it does through every
                   render) the answer is "not known" and the engine stays: read
                   as "not covered", every pan that landed on a render switched
                   to the world tiles and back a moment later. Until the first
                   answer the engine drawn last stays too. */
                double nla, nlo;
                unsigned zlo = 0;
                int near = scan ? ls_carto_map_nearest_lo(lat, lon, &nla, &nlo, &zlo) : -1;
                if (near == 1 && s_map_cells.w > 0 && s_map_cells.h > 0) {
                    /* The card's ground still in view: the card keeps the view
                       (its engine draws the rest from its overview). Decided
                       by the middle alone, every pan across a coast or a
                       download's edge swapped the whole map to the world
                       tiles and back (desk 11-20, z5-z6 over Florida). The
                       span is the narrowest look's (two dots a cell); the
                       nearest place is a cell's middle, so half a z8 cell
                       more, no more than the span itself (close in, the
                       middle decides as before). */
                    const double world = 256.0 * ldexp(1.0, ls_map_zoom());
                    const double half_lon = s_map_cells.w * 2 / 2.0 / world * 360.0;
                    const double half_lat = s_map_cells.h * 4 / 2.0 / world * 360.0 * cos(lat * M_PI / 180.0);
                    const double slack = fmin(0.7, half_lon);
                    const double dlo = fabs(fmod(nlo - lon + 540.0, 360.0) - 180.0);
                    if (dlo < half_lon + slack && fabs(nla - lat) < half_lat + slack) { near = 2; zlo = ls_carto_map_cells_lo(); }
                }
                if (near >= 0 && near != 2) {
                    /* A map file TILES installed counts when it is one the
                       worker lists (it reads /sdcard/maps): one installed
                       where CartoCore never looks drew nothing (11-20). A
                       state TILES holds whole is catalogued cells. */
                    static EXT_RAM_BSS_ATTR ls_tiles_catalog cat;
                    static EXT_RAM_BSS_ATTR char files[32][128];
                    char code[8]; float la, lo; bool inside = false;
                    if (ls_globe_nearest(lat, lon, ls_maps_region_fill, NULL, code, &la, &lo, &inside) && inside &&
                        ls_maps_region_fill(code, NULL) == TUI_GREEN) { near = 2; zlo = ls_carto_map_cells_lo(); }
                    const size_t nf = near == 2 ? 0 : ls_carto_map_files(files, 32);
                    if (near != 2 && !ls_tiles_snapshot(&cat)) near = -1;   /* TILES busy: ask again */
                    else if (near != 2)
                        for (int i = 0; i < cat.count && i < LS_TILES_MAX && near != 2; i++) {
                            const ls_tile_region *r = &cat.region[i];
                            if (r->status != 1 || lon < r->bbox[0] || lon > r->bbox[2] || lat < r->bbox[1] || lat > r->bbox[3]) continue;
                            if (!nf) { near = -1; break; }   /* the worker holds its list: ask again */
                            const char *want = strrchr(r->file, '/') ? strrchr(r->file, '/') + 1 : r->file;
                            for (size_t k = 0; k < nf && near != 2; k++) {
                                const char *have = strrchr(files[k], '/') ? strrchr(files[k], '/') + 1 : files[k];
                                if (*want && !strcmp(want, have)) { near = 2; zlo = 0; }
                            }
                        }
                }
                if (near >= 0) {
                    covered = near == 2; cover_known = true; cover_lo = covered ? zlo : 0;
                    scan_seen = scan; at_lat = lat; at_lon = lon; at_us = now; at_z = ls_map_zoom();
                } else if (!cover_known) covered = cartocore_view();
            }
            const bool drawn = covered && ls_map_zoom() >= (int)cover_lo;
            now_cover = drawn; s_card_covers = drawn && cover_known;
            cc = drawn || s_source == SRC_LOCAL;
        }
#endif
        want = cc ? (s_look == LOOK_BLOCKS ? MAP_VIEW_CC_SMOOTH : s_look == LOOK_DOTS ? MAP_VIEW_CC_BRAILLE : MAP_VIEW_CC_PICTURE)
                  : (s_look == LOOK_BLOCKS ? MAP_VIEW_COLOUR : s_look == LOOK_DOTS ? MAP_VIEW_MONO : MAP_VIEW_FIELD);
        s_detail_missing = s_look == LOOK_DETAILED && !cc;
    }
    const char why = s_force_view >= 0 ? 'F' : s_look != was_look ? 'L' : s_source != was_source ? 'S' :
                     now_cover != was_cover ? 'C' : 'A';
    was_look = s_look; was_source = s_source; was_cover = now_cover;
    if (want == s_view) return;
    s_mf_sw = why;
    s_view = want;
    if (!cartocore_view()) ls_carto_map_leave();
    if (!cc_picture()) picture_release();
    s_opened = false;
}

static void palette_load(void)
{
    const uint32_t v = settings_get_map_layers(LAYERS_DEFAULT);
    const int p = (int)((v >> 24) & 0x0F), src = (int)((v >> 21) & 3);
    const bool v2 = (v & STYLE_V2) != 0;
    s_crisp = v2 && (v & STYLE_CRISP);
    ls_carto_map_crisp(s_crisp);
    s_palette = p < STYLE__COUNT && p != STYLE_THEME_OUTLINES ? p : STYLE_THEME;
    s_look = v2 && ((v >> 28) & 7) < LOOK__COUNT ? (map_look_t)((v >> 28) & 7) : LOOK_LINES;
    s_source = v2 && src < SRC__COUNT ? (map_source_t)src : SRC_AUTO;
}

/* The theme's colours, then the palettes. */
static void style_pick(int i)
{
    const char *what;
    if (i == 0) {
        s_palette = STYLE_THEME;
        what = "colours follow the TUI theme";
    } else if (i > 0 && i <= N_PALETTES) {
        s_palette = palette_style(i - 1);
        what = PALETTES[i - 1].what;
    } else return;
    layers_set(s_layers);
    engine_update();
    say(what);
    if (s_opt_at >= 0) options_again();
}

/* LOOK: how the picture is filled. */
static void look_pick(int i)
{
    if (i < 0 || i >= LOOK__COUNT) return;
    s_look = (map_look_t)LOOK_ORDER[i];
    layers_set(s_layers);
    engine_update();
    say(LOOK_WHAT[s_look]);
    if (s_opt_at >= 0) options_again();
}
static void open_look(void)
{
    ls_picker_open("MAP LOOK", look_pick);
    list_back();
    for (int k = 0; k < LOOK__COUNT; k++) {
        ls_picker_add(look_word((map_look_t)LOOK_ORDER[k]), NULL);
        if (LOOK_ORDER[k] == s_look) ls_picker_select(k);
    }
}
static void edges_flip(void)
{
    s_crisp = !s_crisp;
    ls_carto_map_crisp(s_crisp);
    layers_set(s_layers);
    engine_update();
    options_again();
}

static ls_act_status_t a_map_style(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_picker_open("MAP STYLE", style_pick);
    list_back();
    const int own = style_palette(s_palette);
    ls_picker_add("Theme colours", NULL);
    for (int i = 0; i < N_PALETTES; i++) ls_picker_add(PALETTES[i].name, NULL);
    ls_picker_select(own < 0 ? 0 : own + 1);
    out->kind = LS_VAL_TEXT;
    out->s = "map colours";
    return LS_ACT_OK;
}

/* ------------------------------------------------------------- actions -- */

static int s_pw, s_ph;      /* the frame the last draw used */

static ls_act_status_t a_map_mark(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    double lat, lon;
    ls_map_get_center(&lat, &lon);
    const int i = ls_marks_add(lat, lon, LS_MARK_STAR, NULL);
    out->kind = LS_VAL_TEXT;
    if (i < 0) { out->s = "marker list is full"; say(out->s); return LS_ACT_UNAVAILABLE; }
    select_mark(SEL_MARK, i);
    if (!layer(L_MARKS)) layers_set(s_layers | L_MARKS);
    static char msg[48];
    if (ls_marks_save()) snprintf(msg, sizeof(msg), "%s", ls_marks_save_status());
    else snprintf(msg, sizeof(msg), "%s", ls_marks_error() ? ls_marks_error() : "not saved");
    say(msg);
    out->s = msg;
    return LS_ACT_OK;
}

static ls_act_status_t a_map_draw(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_sketch_begin();
    if (!layer(L_MARKS)) layers_set(s_layers | L_MARKS);
    if (ls_tui_is_square() && !panel.enabled) say("DRAW: tap the map for each point");
    out->kind = LS_VAL_TEXT;
    out->s = "drawing a line";
    return LS_ACT_OK;
}

static ls_act_status_t a_map_draw_add(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    double lat, lon;
    ls_map_get_center(&lat, &lon);
    out->kind = LS_VAL_TEXT;
    out->s = ls_sketch_add_point(lat, lon) ? "point added" : "no room for another point";
    return LS_ACT_OK;
}

static ls_act_status_t a_map_draw_undo(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    out->kind = LS_VAL_TEXT;
    out->s = ls_sketch_undo() ? "last point removed" : "nothing to undo";
    return LS_ACT_OK;
}

static ls_act_status_t a_map_draw_done(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    const int i = ls_sketch_finish();
    if(i==-3) {
        out->kind=LS_VAL_TEXT;out->s="A fence needs three points enclosing an area";
        say(out->s);return LS_ACT_OK;
    }
    out->kind = LS_VAL_TEXT;
    if (i < 0) { out->s = i==-2 ? "line list is full; drawing kept" : "a line needs two points"; say(out->s); return LS_ACT_OK; }
    select_mark(SEL_LINE, i);
    out->s = save_or_say();
    return LS_ACT_OK;
}

static ls_act_status_t a_map_draw_cancel(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_sketch_cancel();
    say("line discarded");
    out->kind = LS_VAL_TEXT;
    out->s = "line discarded";
    return LS_ACT_OK;
}

/* FOLLOW keeps the selected aircraft or node in view; with nothing
   selected it follows this receiver's GPS, as it always did. */
static ls_act_status_t a_map_track(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    out->kind = LS_VAL_TEXT;
    if (s_sel == SEL_AIR || s_sel == SEL_NODE || (s_sel == SEL_KIT && s_sel_ref.kind != MK_PLACE)) {
        s_track = !s_track;
        if (s_track) ls_map_follow_set(false);
        out->s = s_track ? "following the selection" : "follow off";
        say(out->s);
        return LS_ACT_OK;
    }
    s_track = false;
    const bool enable = !ls_map_following();
    if (enable && ls_gps_start() != ESP_OK) {
        out->s = "GPS receiver unavailable";
        return LS_ACT_UNAVAILABLE;
    }
    ls_map_follow_set(enable);
    out->s = enable ? "following GPS; waiting for a fresh fix" : "GPS follow off";
    say(out->s);
    return LS_ACT_OK;
}

/* GOTO GPS: the map to where the board is, once (FOLLOW keeps it there). The
   live fix; else the last fix, saying how old it is; else nothing to go to.
   Zoomed far out it comes in to streets. */
static ls_act_status_t a_map_gps(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    static char said[64];
    out->kind = LS_VAL_TEXT; out->s = said;
    (void)ls_gps_start();
    const int64_t now = esp_timer_get_time();
    refresh_receiver(now);
    double lat, lon;
    float flat, flon;
    if (s_receiver_fresh) {
        lat = s_receiver.lat_deg; lon = s_receiver.lon_deg;
        snprintf(said, sizeof(said), "on the GPS fix, %u sats", (unsigned)s_receiver.sats_used);
    } else if (s_receiver.last_fix_us > 0 && now > s_receiver.last_fix_us &&
               isfinite(s_receiver.lat_deg) && fabs(s_receiver.lat_deg) <= 85 &&
               isfinite(s_receiver.lon_deg) && fabs(s_receiver.lon_deg) <= 180) {
        char age[16];
        age_words(age, sizeof(age), (uint32_t)((now - s_receiver.last_fix_us) / 1000000));
        lat = s_receiver.lat_deg; lon = s_receiver.lon_deg;
        snprintf(said, sizeof(said), "no fix now: last GPS fix, %s old", age);
    } else if (settings_get_last_fix(&flat, &flon) && fabs(flat) <= 85 && fabs(flon) <= 180) {
        lat = flat; lon = flon;
        snprintf(said, sizeof(said), "no fix now: last GPS fix, from before restart");
    } else {
        snprintf(said, sizeof(said), "no GPS fix yet");
        say(said);
        return LS_ACT_UNAVAILABLE;
    }
    jump_to(lat, lon);
    if (ls_map_zoom() < 11) ls_map_zoom_by(15 - ls_map_zoom());
    say(said);
    return LS_ACT_OK;
}

/* ROUTE keeps file names in PSRAM; the picker lends their labels to the UI. */
#define ROUTE_DIR "/sdcard/lakeshark/routes"
EXT_RAM_BSS_ATTR static char s_routes[LS_PICKER_MAX-1][128];
static int s_route_n;
static void route_pick(int i)
{
    if (i<0 || i>s_route_n) return;
    bool ok=ls_route_live_load(i ? s_routes[i-1] : NULL,i==0);
    if (!ok) { say(LS_TEXT(t_scr_map_route_unavailable_invalid_or, "route unavailable, invalid, or too large")); return; }
    layers_set(s_layers|L_ROUTE);
    const ls_route_t *r=ls_route_live();
    s_track=false;
    ls_map_center(r->point[0].lat,r->point[0].lon);
    ls_map_follow_set(true);
    say(i ? "route loaded; waiting for GPS" : "backtracking saved walk; waiting for GPS");
}
static ls_act_status_t a_map_route(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    s_route_n=0;
    DIR *d=opendir(ROUTE_DIR);
    const struct dirent *e;
    if (d) {
        while ((e=readdir(d)) && s_route_n<LS_PICKER_MAX-1) {
            size_t n=strlen(e->d_name);
            if (n<5 || strcasecmp(e->d_name+n-4,".gpx") ||
                n+sizeof(ROUTE_DIR)+1>sizeof(s_routes[0])) continue;
            snprintf(s_routes[s_route_n++],sizeof(s_routes[0]),"%s/%.*s",ROUTE_DIR,(int)n,e->d_name);
        }
        closedir(d);
    }
    qsort(s_routes,s_route_n,sizeof(s_routes[0]),archive_order);
    ls_picker_open("ROUTE",route_pick);list_back();
    ls_picker_add("BACKTRACK",NULL);
    for (int i=0;i<s_route_n;i++) ls_picker_add(s_routes[i]+sizeof(ROUTE_DIR),"follow GPX");
    out->kind=LS_VAL_TEXT;out->s="GPX: SD /lakeshark/routes; or BACKTRACK";
    return LS_ACT_OK;
}
static void open_style(void) { ls_val_t out;a_map_style(NULL,&out); }
static void mark_pick(int i) { if(ls_marks_at(i)) { select_mark(SEL_MARK,i);open_edit(); } }
static void line_pick(int i) { if(ls_sketch_at(i)) { select_mark(SEL_LINE,i);open_edit(); } }
static void marks_nav(int i,int dir) { if(dir<0) options_again();else mark_pick(i); }
static void lines_nav(int i,int dir) { if(dir<0) options_again();else line_pick(i); }
static void open_marks(void) {
    ls_picker_open("MARKERS",mark_pick);ls_picker_back(options_again);ls_picker_navigation(marks_nav);
    for(int i=0;i<ls_marks_count();i++) {
        const ls_mark_t *m=ls_marks_at(i);
        ls_picker_add(m->name,m->origin.received ? "received" : NULL);
    }
    ls_picker_empty_reason(LS_TEXT(t_scr_map_k_places_a_marker, "K places a marker at the crosshair"));
}
static void open_lines(void) {
    ls_picker_open("LINES / ROUTES",line_pick);ls_picker_back(options_again);ls_picker_navigation(lines_nav);
    for(int i=0;i<ls_sketch_count();i++) {
        const ls_sketch_t *l=ls_sketch_at(i);
        ls_picker_add(l->name,l->origin.received ? "received" : NULL);
    }
    ls_picker_empty_reason(LS_KEYS(LS_TEXT(t_scr_map_d_draws_a_line, "D draws a line; ENTER adds points; O finishes"), "DRAW starts a line; a tap adds a point"));
}
/* SOURCE: where the map comes from, and keeping an area for offline use. */
static const char *const SOURCE_NAME[SRC__COUNT] = { "Auto", "Local only", "Online only" };
static const char *const SOURCE_WHAT[SRC__COUNT] = {
    "local maps, else world tiles", "only maps on the card", "world tiles, saved or Wi-Fi" };
static void open_source(void);
/* The ground the last frame showed. */
static void view_bbox(double *w, double *s, double *e, double *n)
{
    double lat, lon;
    ls_map_get_center(&lat, &lon);
    *w = lon - 0.05; *e = lon + 0.05; *s = lat - 0.05; *n = lat + 0.05;
    if (s_pw > 0 && s_ph > 0) {
        frame_ll(0, 0, s_pw, s_ph, n, w);
        frame_ll(s_pw, s_ph, s_pw, s_ph, s, e);
    }
}
/* TILES asks for the same thing from its own menu. */
bool ls_scr_map_download_view(void)
{
    double w, s, e, n;
    view_bbox(&w, &s, &e, &n);
    return ls_maptiles_download_area(w, s, e, n, 0, LS_MAPTILES_AREA_MAXZ);
}
static void source_pick(int i)
{
    ls_val_t out;
    ls_maptiles_stats_t st;
    if (i >= 0 && i < SRC__COUNT) {
        s_source = (map_source_t)i; s_use_archive = false; s_opened = false;
        layers_set(s_layers);
        engine_update();
        say(SOURCE_WHAT[i]);
        open_source();
    } else if (i == SRC__COUNT) {
        ls_maptiles_stats(&st);
        if (st.job) ls_maptiles_cancel();
        else {
            double w, s, e, n;
            view_bbox(&w, &s, &e, &n);
            ls_maptiles_download_area(w, s, e, n, 0, LS_MAPTILES_AREA_MAXZ);
        }
        ls_maptiles_stats(&st);
        say(st.job ? "stopping the download" : st.note);
        ls_picker_close();
    } else if (i == SRC__COUNT + 1) { a_map_files(NULL, &out); ls_picker_back(open_source); }
    else if (i == SRC__COUNT + 2) { ls_picker_close(); open_app("tiles"); }
}
static void open_source(void)
{
    char d[LS_PICKER_DETAIL];
    ls_picker_open("MAP SOURCE", source_pick);
    ls_picker_back(options_again);
    for (int i = 0; i < SRC__COUNT; i++) ls_picker_add(SOURCE_NAME[i], NULL);
    ls_picker_select(s_source);
    ls_maptiles_stats_t st;
    ls_maptiles_stats(&st);
    if (st.job) snprintf(d, sizeof(d), "%u%%", (unsigned)(st.job_total ? 100ULL * st.job_done / st.job_total : 0));
    else {
        double w, s, e, n;
        view_bbox(&w, &s, &e, &n);
        const uint32_t tiles = ls_maptiles_area_tiles(w, s, e, n, 0, LS_MAPTILES_AREA_MAXZ);
        if (tiles > LS_MAPTILES_AREA_MAX) snprintf(d, sizeof(d), "zoom in");
        else snprintf(d, sizeof(d), "%u tiles", (unsigned)tiles);
    }
    ls_picker_add(st.job ? "Stop download" : "Download this area", d); ls_picker_as(LS_PICK_DO);
    const char *arch = ls_map_archive();
    const char *leaf = arch ? strrchr(arch, '/') : NULL;
    ls_picker_add(LS_TEXT(t_scr_map_map_file_on_the, "Map file on the card"), leaf ? "selected" : NULL); ls_picker_as(LS_PICK_OPEN);
    ls_picker_add("Tile manager", NULL); ls_picker_as(LS_PICK_DO);
}
static void go_home_set(void)
{
    ls_val_t out;
    ls_action_call("map.home",&(ls_args_t){0},&out,LS_CAP_TUNE|LS_CAP_POWER);
}
static void open_guidance(void) { ls_opt_open(ls_route_options());ls_opt_back("MAP", options_again); }
static void clear_marks(void) { confirm_delete(true); }
static void save_marks(void) { save_or_say(); }
static void cover_again(void) { s_cover_lat=999;cover_update();options_again(); }
/* Going somewhere first, then what is drawn, then what is kept. */
static void draw_fence(void)
{
    if(!ls_kit()) { say("Fence needs the MAPKIT module"); return; }
    ls_fence_begin();
    if(!ls_sketch_drawing()) { say("Marks still loading");return; }
    if(!layer(L_MARKS)) layers_set(s_layers|L_MARKS);
    say("FENCE   0 POINTS");
}

static const char *const PHOTOS[]={"Off","Street","Satellite","Topo"};
static void photo_pick(int i)
{
    if(i<0 || i>3) return;
    if(i && !ls_kit()) { say("Pictures need the MAPKIT module");return; }
    layers_set((s_layers & ~L_PHOTO)|((unsigned)i<<19));
    if(!i) mix_drop();
    else if(s_look==LOOK_BLOCKS || s_look==LOOK_DOTS) say("Choose LINES, FILLED or DETAILED for pictures");
    else say("Card JPEGs over vectors where available");
    options_again();
}
static void photo_open(void)
{
    ls_picker_open("CARD PICTURES",photo_pick);
    ls_picker_back(options_again);
    for(int i=0;i<4;i++) ls_picker_add(PHOTOS[i],NULL);
    ls_picker_select((s_layers&L_PHOTO)>>19);
}

static void layout_toggle(void)
{
    layers_set(s_layers ^ L_CLASSIC);
    panel_set(false);
    s_controls_hidden=false;
    ls_tui_invalidate();
}

static void context_command(char cmd)
{
    char text[2]={cmd,0};
    ls_args_t args = {.n=1,.v={{.kind=LS_VAL_TEXT,.s=text}}};
    ls_val_t out;
    a_map_context(&args,&out);
}
static void measure_start(void) { context_command('y'); }
static void replay_start(void)
{
    /* W on a received mark means SAVE. Replay is always the time control. */
    if (ls_kit()) {
        const mk_ref none = {0};
        ls_kit()->key('w', &none);
    }
}

/* key: the map's own key for it, where the map shows that key. */
static const struct { char key; uint8_t kind; const char *name; void (*go)(void); ls_act_fn act; } OPTIONS[]={
    {'v', LS_PICK_SET,  "Look",open_look,NULL},
    {'s', LS_PICK_SET,  "Style",open_style,NULL},
    {0,   LS_PICK_SET,  "Edges",edges_flip,NULL},
    {0,   LS_PICK_SET,  "Card pictures",photo_open,NULL},
    {0,   LS_PICK_SET,  "Layout",layout_toggle,NULL},
    {'f', LS_PICK_OPEN, "Go to",NULL,a_map_find},
    {'l', LS_PICK_OPEN, "Layers",NULL,a_map_layers},
    {0,   LS_PICK_OPEN, "Source",open_source,NULL},
    {0,   LS_PICK_OPEN, "Markers",open_marks,NULL},
    {0,   LS_PICK_OPEN, "Lines",open_lines,NULL},
    {'u', LS_PICK_OPEN, "Route",NULL,a_map_route},
    {0,   LS_PICK_OPEN, "Guidance",open_guidance,NULL},
    {'h', LS_PICK_OPEN, "Set home",go_home_set,NULL},
    {'p', LS_PICK_DO,   "My GPS",NULL,a_map_gps},
    {'d', LS_PICK_DO,   "Draw line",NULL,a_map_draw},
    {0,   LS_PICK_DO,   "Fence",draw_fence,NULL},
    {'y', LS_PICK_DO,   "MEASURE",measure_start,NULL},
    {'w', LS_PICK_DO,   "REPLAY",replay_start,NULL},
    {0,   LS_PICK_DO,   "Save markers",save_marks,NULL},
    {0,   LS_PICK_ERASE,"Clear range",cover_again,NULL},
    {0,   LS_PICK_ERASE,"Clear all markers",clear_marks,NULL},
};
#define N_OPTIONS ((int)(sizeof OPTIONS/sizeof *OPTIONS))

static const char *option_value(unsigned i, char *buf, size_t size)
{
    const ls_act_fn act = OPTIONS[i].act;
    void (*go)(void) = OPTIONS[i].go;
    if (act == a_map_layers) {
        int count = 0;
        for (int j = 0; j < N_LAYER_ROWS; ++j) count += layer_shown(LAYER_ROWS[j].bit);
        const ls_overlay *heat = ls_heat(), *wx = ls_wx_layer();
        count += heat && heat->active();
        count += wx && wx->active();
        snprintf(buf, size, "%d on", count);
        return buf;
    }
    if (go == open_look) return look_word(s_look);
    if (go == edges_flip) return s_crisp ? "crisp" : "smooth";
    if (go == open_style) {
        const int pal = style_palette(s_palette);
        return pal < 0 ? "theme" : PALETTES[pal].name;
    }
    if (go == open_source) return s_source == SRC_LOCAL ? "card" : s_source == SRC_ONLINE ? "online" : "auto";
    if (go == open_marks || go == clear_marks || go == open_lines) {
        snprintf(buf, size, "%d", go == open_lines ? ls_sketch_count() : ls_marks_count());
        return buf;
    }
    if (go == go_home_set) {
        float lat, lon;
        return settings_get_home(&lat, &lon) ? "set" : "none";
    }
    if (act == a_map_route) return ls_route_live()->valid ? "active" : "none";
    if (go == cover_again) {
        /* Show the age of the current outline in whole minutes. */
        const int64_t minutes = (esp_timer_get_time() - s_cover_epoch) / 60000000;
        if (minutes < 1) return "from now";
        snprintf(buf, size, "%ld min", (long)minutes);
        return buf;
    }
    if (go == save_marks) {
        const char *status = ls_marks_save_status();
        if (!status) return NULL;
        return !strcmp(status, "MAP SAVED") ? "saved" : !strcmp(status, "MAP SAVING") ? "saving" : "unsaved";
    }
    if (go == layout_toggle) return layer(L_CLASSIC) ? "classic" : "pull up";
    if (go == photo_open) return PHOTOS[(s_layers & L_PHOTO) >> 19];
    return NULL;
}

static uint8_t option_rows[N_OPTIONS];
static void options_pick(int i)
{
    if(i<0 || i>=N_OPTIONS) return;
    s_opt_at=option_rows[i];
    ls_val_t out;
    if(OPTIONS[s_opt_at].go) OPTIONS[s_opt_at].go();
    else OPTIONS[s_opt_at].act(NULL,&out);
    if (OPTIONS[s_opt_at].act == a_map_draw || OPTIONS[s_opt_at].go == draw_fence) panel_set(false);
}
static void options_nav(int i,int dir) { if(dir>0) options_pick(i);else ls_picker_close(); }
/* The panel has these keys; without it, the row under the map. */
static bool option_on_page(char key)
{
    if (!key) return false;
    if (panel.enabled) return strchr("vsflpudh",key)!=NULL;
    int n;
    const ls_quick_t *q=quick_table(&n);
    if (s_controls_hidden || s_sel!=SEL_NONE || ls_sketch_drawing()) return false;
    for (int i=0;i<n;i++) if (q[i].key==key) return true;
    return false;
}
static void map_options(void)
{
    ls_picker_open("MAP OPTIONS",options_pick);
    ls_picker_options(0,true);
    int n=0;
    for(int i=0;i<N_OPTIONS;i++) {
        if (!ls_kit() && (OPTIONS[i].go==measure_start || OPTIONS[i].go==replay_start)) continue;
        if (option_on_page(OPTIONS[i].key)) continue;
        char value[16];
        ls_picker_add(OPTIONS[i].name, option_value(i, value, sizeof(value)));
        ls_picker_as((ls_pick_kind_t)OPTIONS[i].kind);
        option_rows[n++]=(uint8_t)i;
    }
    ls_picker_navigation(options_nav);
}

/* A line being drawn, a thing picked or a ruler has its own keys here: the
   panel shows only the map's. */
static char item_keys[16];
static int item_count;
static void item_pick(int i)
{
    if (i==item_count) { map_options();ls_picker_back(open_options);return; }
    if (i<0 || i>item_count) return;
    if (ls_sketch_drawing()) {
        ls_val_t out;
        switch (item_keys[i]) {
        case 'a': a_map_draw_add(NULL,&out); break;
        case 'u': a_map_draw_undo(NULL,&out); break;
        case 'o': a_map_draw_done(NULL,&out); break;
        case 'c': a_map_draw_cancel(NULL,&out); break;
        }
    } else context_command(item_keys[i]);
}
static void item_nav(int i,int dir) { if(dir>0) item_pick(i);else ls_picker_close(); }
static void open_options(void)
{
    if (!panel.enabled || !square_keys()) { map_options();return; }
    int n;
    const ls_quick_t *q=quick_table(&n);
    ls_picker_open(ls_sketch_drawing() ? "DRAW LINE" : "MAP ITEM",item_pick);
    ls_picker_options(0,true);
    item_count=0;
    for (int i=0;i<n && item_count<16;i++) {
        if (strchr("=-gy",q[i].key)) continue;
        ls_picker_add(q[i].label,NULL);
        ls_picker_as(q[i].key==(ls_sketch_drawing() ? 'c' : 'v') ? LS_PICK_ERASE : q[i].key=='e' ? LS_PICK_SET : LS_PICK_DO);
        item_keys[item_count++]=q[i].key;
    }
    ls_picker_add("MAP OPTIONS",NULL);
    ls_picker_as(LS_PICK_OPEN);
    ls_picker_navigation(item_nav);
}
static void options_again(void)
{
    const int at=s_opt_at;
    map_options();
    if (panel.enabled && square_keys()) ls_picker_back(open_options);
    for (int i=0;i<N_OPTIONS;i++) if (at>=0 && option_rows[i]==at) { ls_picker_select(i);break; }
}
static ls_act_status_t a_route_options(const ls_args_t *in, ls_val_t *out)
{
    (void)in;open_options();
    out->kind=LS_VAL_TEXT;out->s="map options";return LS_ACT_OK;
}

static ls_act_status_t a_map_context(const ls_args_t *in,ls_val_t *out);

static void register_view_action(void)
{
    static bool done;
    if (done) return;
    done = ls_action_register("map.view", "", LS_CAP_UI, a_map_view, "look: detailed, dots or simple");
    ls_action_register("map.gps", "", LS_CAP_UI, a_map_gps, "centre once on the GPS fix");
    ls_action_register("map.context", "s", LS_CAP_UI, a_map_context, LS_TEXT(t_scr_map_selected_map_item_controls, "selected map item controls"));
    ls_action_register("map.route", "", LS_CAP_UI, a_map_route, LS_TEXT(t_scr_map_follow_gpx_or_backtrack, "follow GPX or backtrack a walk"));
    ls_action_register("map.route_options", "", LS_CAP_UI, a_route_options, LS_TEXT(t_scr_map_route_guidance_settings, "route guidance settings"));
    ls_action_register("map.files", "", LS_CAP_UI, a_map_files, "choose an SD map");
    ls_action_register("map.find", "", LS_CAP_UI, a_map_find,
                       LS_TEXT(t_scr_map_aircraft_nodes_markers_and, "aircraft, nodes, markers and places to go to"));
    ls_action_register("map.layers", "", LS_CAP_UI, a_map_layers, LS_TEXT(t_scr_map_what_is_drawn_over, "what is drawn over the map"));
    ls_action_register("map.style", "", LS_CAP_UI, a_map_style, LS_TEXT(t_scr_map_map_colours_tui_theme, "map colours (TUI theme or a palette) and fill"));
    ls_action_register("map.mark", "", LS_CAP_UI, a_map_mark, LS_TEXT(t_scr_map_drop_a_marker_at, "drop a marker at the centre"));
    ls_action_register("map.draw", "", LS_CAP_UI, a_map_draw, LS_TEXT(t_scr_map_draw_a_line_point, "draw a line point by point"));
    ls_action_register("map.draw_add", "", LS_CAP_UI, a_map_draw_add, LS_TEXT(t_scr_map_add_the_centre_to, "add the centre to the line"));
    ls_action_register("map.draw_undo", "", LS_CAP_UI, a_map_draw_undo, LS_TEXT(t_scr_map_remove_the_last_point, "remove the last point"));
    ls_action_register("map.draw_done", "", LS_CAP_UI, a_map_draw_done, "keep the line");
    ls_action_register("map.draw_cancel", "", LS_CAP_UI, a_map_draw_cancel, "discard the line");
    ls_action_register("map.track", "", LS_CAP_UI, a_map_track,
                       LS_TEXT(t_scr_map_follow_the_selection_or, "follow the selection, or GPS with nothing selected"));
}

LS_COLD_END

static bool prepare_ground(int pw, int ph, bool outline)
{
    static bool outline_was;
    if (outline && !outline_was && cartocore_view()) ls_carto_map_leave();
    outline_was = outline;
    if (!outline && !cartocore_view()) {
        if (!s_opened) { rescan(); s_opened = true; }
        return ls_map_begin(pw, ph);
    }
    /* Both outlines and CartoCore borrow the view with world-sized limits.
       Reopen the previous source when the user returns to local detail. */
    ls_map_external_view(pw, ph);
    s_have_archive = s_opened = false;
    if (outline) return true;
    s_file_error = NULL;
    cells_free();
    double lat, lon;
    ls_map_get_center(&lat, &lon);
    unsigned z = ls_map_zoom();
    if (!ls_carto_map_prepare(&lat, &lon, &z)) return false;
    ls_map_center(lat, lon);
    ls_map_zoom_by((int)z - ls_map_zoom());
    return true;
}

/* Use the same frame geometry for terrain and overlays, even in a pane.
   A picture projected at six samples per cell cannot be replaced by a
   two-dot text frame: it changes the scale and loses the ink under a pulse. */
static bool carto_ground(tui_surface *sf, tui_rect a, int pw, int ph)
{
    double lat, lon;
    ls_map_get_center(&lat, &lon);
    const unsigned z = ls_map_zoom();
    if (z <= 11) {
        double dx = 0, dy = 0;
        if (s_receiver_fresh) frame_px(s_receiver.lat_deg, s_receiver.lon_deg, 0, 0, &dx, &dy);
        if (abs((int)dx) > pw/2 || abs((int)dy) > ph/2) dx = dy = 0;
        ls_carto_map_receiver((int)dx, (int)dy);
    }
    const bool names = layer(L_PLACES) && !layer(L_NOLABEL);
    const bool picture = cc_picture();
    if (picture) {
        picture_style();
        if (picture_prepare(lat, lon, z, pw, ph, a.w, a.h, names)) return true;
    }
    ls_tui_image((tui_rect){0}, NULL, 0, 0, 0);
    if (picture) return false;
    ls_carto_map_style(palette()->tint, palette_own() == PAL_PAPER ? 2 : 1);
    view_dot(lat, lon, z);
    return ls_carto_map_draw(sf, a, lat, lon, z, s_view == MAP_VIEW_CC_BRAILLE, names);
}

static void present_ground(tui_surface *sf, tui_rect a, const uint16_t *px, int pw, int ph, bool outline)
{
    if (outline) {
        ls_tui_release_layers();
        if (map_flat(sf, a, false)) {
            s_mf_fill = a.w * a.h;
            ls_tui_basemap(sf, a, ls_tui_active_theme()->palette);
        }
        return;
    }
    if (!cartocore_view()) draw_cells(sf, a, px, pw, ph);
    if (cc_picture()) {
        picture_present(sf, a, pw, ph);
        ls_tui_basemap(NULL, (tui_rect){0}, NULL);
    } else ls_tui_basemap(sf, a, cartocore_view() ? s_cc_colours : s_map_colours);
}

/* --------------------------------------------------------- the preview -- */

static tui_rect s_pv_loading;
static bool s_pv_names;

void ls_map_preview_frame(tui_rect area, int *pw, int *ph, int *tile_px)
{
    int cw=10;
    style_load();
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (pw) *pw=area.w*sub_x();
    if (ph) *ph=area.h*sub_y();
    if (tile_px) *tile_px=cartocore_view()?256:256*sub_x()/(cw>0?cw:10);
}

static void preview_draw(tui_surface *sf, tui_rect area, double lat, double lon);
static bool s_pv_drawn;
static void preview_live(void)
{
    if (!s_pv_live) {
        s_pv_live = true;
#if MAP_NYC
        ny_scene = 0; /* the full MAP replay must not replace ADS-B's tracker */
#endif
        if (s_pv_back && s_pv_zoom >= 0) ls_map_zoom_by(s_pv_zoom - ls_map_zoom());
        s_pv_back = false;
    }
}
void ls_map_preview(tui_surface *sf, tui_rect area, double lat, double lon)
{
    if (area.w<1 || area.h<1) return;
    ls_ink_keep(area);                   /* the mini map stays on the map's ground in a desk window */
    preview_live();
    preview_draw(sf, area, lat, lon);
    s_pv_serial = ls_map_center_serial();
}
int ls_map_preview_app(tui_surface *sf, tui_rect area, double lat, double lon, int zoom, unsigned flags, const char **why)
{
    preview_live();
    if (zoom > 0) ls_map_zoom_by(zoom - ls_map_zoom());
    if(!(flags>>1) && mixed) mix_drop();
    photo_layer=(flags>>1)&3;
    ls_map_preview(sf, area, lat, lon);
    photo_layer=0;
    const bool cc = cartocore_view();
    *why = s_pv_drawn ? NULL : cc ? ls_carto_map_status() : ls_map_status();
    if (flags&1) ls_map_preview_labels(sf, area);
    ls_ink_begin(area);
    ls_ink_set_tint(palette()->tint);
    if (!s_pv_drawn && *why) return 0;
    ls_map_stats_t st = {0};
    if (!cc) ls_map_stats(&st);
    return s_pv_drawn && (cc ? ls_carto_map_fresh() : !ls_map_render_busy() && !st.tiles_waiting) ? 2 : 1;
}
static void preview_draw(tui_surface *sf, tui_rect area, double lat, double lon)
{
    s_pv_drawn = false;
    engine_update();
    /* The room the labels over this take starts empty every frame, picture
       or not: with no archive there is nothing to draw, but the aircraft and
       their callsigns still come, and the last frame's list would leave them
       nowhere to go after a few frames. */
    overlay_reset(area, (tui_rect){0}, (tui_rect){0});
    ls_map_center(lat, lon);
    int pw, ph, tile;
    ls_map_preview_frame(area, &pw, &ph, &tile);
    ls_map_set_tile_px(tile);
    ls_map_set_thin(look_lines());
    s_probe_labels = 0;
    s_pv_names = false;
    s_pv_loading = (tui_rect){0};
    s_basemap_busy = true;
    refresh_receiver(esp_timer_get_time());
    const bool outline = outline_zoom();
    const bool ready = prepare_ground(pw, ph, outline);
    const uint16_t *px = NULL;
    ls_map_hold(true);
    const bool ground = outline || (cartocore_view() ? carto_ground(sf, area, pw, ph)
                                                     : ready && (px = ls_map_render(&pw, &ph)));
    ls_map_hold(false);
    if (ground) {
        s_pv_drawn = outline || cartocore_view() || !ls_map_status();
        s_pv_names = !outline && layer(L_PLACES) && !layer(L_NOLABEL);
        present_ground(sf, area, px, pw, ph, outline);
        return;
    }
    ls_tui_release_layers();
    if (cartocore_view() ? !strncmp(ls_carto_map_status(), "opening", 7) : ls_map_render_busy()) {
        s_pv_loading = ls_map_loading(sf, area, ready);
        box_take_rect(area, s_pv_loading);
    }
}

void ls_map_preview_reserve(tui_rect area,int x,int y,int width)
{
    box_take(x-area.x,x-area.x+width-1,y-area.y);
}

void ls_map_preview_labels(tui_surface *sf,tui_rect area)
{
    if (!s_pv_names) return;
    if (cartocore_view()) {
        /* ADS-B already placed regional names after its priority plates. */
        if (!s_ink_claimed) prepare_carto_labels(sf, area);
        draw_carto_labels(sf, area);
    } else
        draw_labels(sf, area, sub_x(), sub_y(), (tui_rect){0});
}

bool ls_map_preview_point(double lat,double lon,tui_rect area,int *x,int *y)
{
    int cx,cy;
    if (s_pv_loading.w || !map_cell_of(lat,lon,area,area.w*sub_x(),area.h*sub_y(),&cx,&cy)) return false;
    *x=area.x+cx;*y=area.y+cy;
    return true;
}

/* The ADS-B screen's mini map: the same aircraft, trails and labels as the
   full map, over the preview ls_map_preview just drew. Returns the plotted
   aircraft so the screen can hit-test them. */
int ls_map_preview_air(tui_surface *sf, tui_rect area, ls_map_plot_t *plots, int max)
{
    const int pw = area.w * sub_x(), ph = area.h * sub_y();
    const int64_t now = esp_timer_get_time();
    const uint32_t keep_icao = s_sel_icao;
    const sel_kind_t keep_sel = s_sel;
    const uint32_t keep_layers = s_layers;
    const uint32_t adsb_sel = adsb_select_get_icao();
    s_sel = adsb_sel ? SEL_AIR : SEL_NONE;
    s_sel_icao = adsb_sel;
    s_layers = (s_layers | L_AIR) & ~(uint32_t)L_BLOCKS;
    s_vector_s = vector_seconds();
    s_nhits = 0;
    ls_ink_begin(area);
    ls_ink_protect_symbols();
    ls_ink_set_tint(palette()->tint);
    s_nplaced = 0;
    receiver_canvas(area, pw, ph);
    s_air_shows = ls_map_preview_shows;
    air_prepare(area, pw, ph, now);
    s_air_shows = NULL;
    s_map_crowded = s_air_inside > area.w * area.h / 160 + 1;
    air_canvas(area, pw, ph, now);
    s_npeers = 0;
    edges_collect(pw, ph);
    if (s_nedges > 1) s_nedges = 1;      /* the selection only: the pane is small */
    edges_canvas(area, pw, ph);
    brackets_canvas();
    ls_ink_flush(sf, s_pv_loading);
    claim_ink(area);
    s_live_history=&s_preview_labels;live_labels_begin(true);
    air_text(sf, area, true);
    edges_text(sf, area, pw, ph, true);
    if (s_pv_names && cartocore_view()) prepare_carto_labels(sf, area);
    receiver_text(sf, area, pw, ph);
    air_text(sf, area, false);
    edges_text(sf, area, pw, ph, false);
    map_sticky_end(s_live_history);s_live_history=&s_live_labels;
    int n = 0;
    for (int i = 0; i < s_nhits && n < max; i++)
        if (s_hits[i].kind == HIT_AIR) plots[n++] = (ls_map_plot_t){ s_hits[i].x, s_hits[i].y, s_hits[i].id };
    s_sel = keep_sel;
    s_sel_icao = keep_icao;
    s_layers = keep_layers;
    return n;
}

void ls_map_preview_leave(void)
{
    if (s_pv_live) { s_pv_live = false; s_pv_zoom = ls_map_zoom(); }
    s_pv_leaving = true; leave(); s_pv_leaving = false;
}

/* ---------------------------------------------------------------- pad -- */

/* A pad, because a drag is not reachable here. */

/* + over -, or beside it where the map is low. */
#define ZOOM_W 9
#define ZOOM_H 5
static tui_rect pad_rect_for(tui_rect body)
{
    /* The square board's own two keys, above a line's or a thing's keys. */
    if (ls_tui_is_square() && !s_desk_window && body.w >= 16 && body.h >= 8)
        return tui_rect_make(body.x + body.w - 7, body.y + body.h - (square_keys() ? 13 : 9), 6, 8);
    /* The desk has zoom on its toolbar and a wheel. */
    if (s_desk_window || body.w < 26 || body.h < 14) return tui_rect_make(0, -1, 0, 0);
    const int w = ls_tui_is_wide() ? 2 * ZOOM_W : ZOOM_W, h = ls_tui_is_wide() ? ZOOM_H : 2 * ZOOM_H;
    /* Clear of the round corner, which would cut the key that sits in it. */
    int cols = 0, rows, cw, ch, cut = 0;
    ls_tui_geometry(&cols, &rows, &cw, &ch);
    for (int y = body.y + body.h - h; y < body.y + body.h; y++) {
        const int in = ls_tui_corner_pad(y) - (cols - body.x - body.w);
        if (in > cut) cut = in;
    }
    if (cut > body.w - w) cut = body.w - w;
    return tui_rect_make(body.x + body.w - w - cut, body.y + body.h - h, w, h);
}

static void draw_zoom(tui_surface *sf, tui_rect r)
{
    if (r.h <= 0) return;
    const bool across=r.w>ZOOM_W;
    for (int k=0;k<2;k++) {
        tui_rect key=across ? ls_key_slot(r,2,1-k) : tui_rect_make(r.x,r.y+k*r.h/2,r.w,r.h/2);
        ls_key_paint(sf,key,k ? "-" : "+",NULL,TUI_CYAN,false,"zoom",across ? ls_key_split(r.w,2,1-k) : 0);
    }
}
static bool zoom_in_at(int col, int row)
{
    if (s_pad_rect.w == 6) return row < s_pad_rect.y + 4;
    return s_pad_rect.w > ZOOM_W ? col >= s_pad_rect.x + ZOOM_W : row < s_pad_rect.y + ZOOM_H;
}

/* ---------------------------------------------------------------- draw -- */

/* Keep the followed target in view: recentre only when it leaves the middle
   third, so a render is not thrown away every frame. */
/* What is selected, as the kit says it. */
static mk_ref sel_ref(void)
{
    mk_ref r = { 0 };
    if (s_sel == SEL_KIT) return s_sel_ref;
    if (s_sel == SEL_AIR) { r.kind = MK_AIR; r.id = s_sel_icao; }
    else if (s_sel == SEL_NODE) {
        for (int i = 0; i < s_npeers; i++) if (!strcmp(s_map_peers[i].id, s_sel_node)) { r.kind = MK_PEER; r.index = (uint16_t)i; }
    } else if (s_sel == SEL_MARK || s_sel == SEL_LINE) { r.kind = s_sel == SEL_MARK ? MK_MARK : MK_LINE; r.index = (uint16_t)s_sel_index; }
    return r;
}
static bool sel_where(double *lat, double *lon)
{
    const ls_mapkit *kit = ls_kit();
    const mk_ref r = sel_ref();
    return kit && r.kind != MK_NONE && kit->where(&r, lat, lon);
}

/* What the kit borrows. */
static const void *kit_air(int slot) { return map_air(slot); }
static int kit_air_max(void) { return MAP_AIR_COUNT; }
static bool kit_air_at(int slot, double *lat, double *lon)
{
    const adsb_aircraft_t *a = map_air(slot);
    if (s_air[slot].on) { *lat = s_air[slot].lat; *lon = s_air[slot].lon; return true; }
    if (!a || !a->active || !a->pos_valid) return false;
    *lat = a->lat; *lon = a->lon;
    return true;
}
static const void *kit_list(int kind, int *n)
{
    switch (kind) {
    case MK_PEER: *n = s_npeers; return s_map_peers;
    case MK_NODE: *n = s_nmapn; return s_mapn;
    case MK_HEARD: *n = s_nmarks; return s_marks;
    case MK_SHIP: *n = s_ais_count; return s_ais_points;
    case MK_APRS: *n = s_aprs_count; return s_aprs_points;
    case MK_DRONE: *n = s_map_rid_n; return s_map_rid;
    default: *n = 0; return NULL;
    }
}
static bool kit_dot(double lat, double lon, int *dx, int *dy)
{
    double fx, fy;
    if (!frame_px(lat, lon, s_pw, s_ph, &fx, &fy)) { *dx = *dy = -9999; return false; }
    px_dot(fx, fy, dx, dy);
    return fx >= 0 && fy >= 0 && fx < s_pw && fy < s_ph;
}
static bool kit_view(double *lat, double *lon, float *kx, float *ky)
{
    ls_map_get_center(lat, lon);
    const double deg = world_px() / 360;
    *kx = (float)(deg * 2 / sub_x()); *ky = (float)(deg * 3 / sub_y());
    return ls_map_zoom() >= 8;
}
static void kit_place(int col, int row, double *lat, double *lon)
{
    frame_ll((col - s_map_cells.x + 0.5) * sub_x(), (row - s_map_cells.y + 0.5) * sub_y(), s_pw, s_ph, lat, lon);
}
static void kit_mark(double lat, double lon, const char *name)
{
    const int i = ls_marks_add(lat, lon, LS_MARK_STAR, name);
    if (i < 0) { say("marker list is full"); return; }
    select_mark(SEL_MARK, i);
    if (!layer(L_MARKS)) layers_set(s_layers | L_MARKS);
    save_or_say();
}
/* All of it on the map, with room at the edges for names. */
static void kit_fit(double south, double west, double north, double east)
{
    jump_to((south + north) / 2, (west + east) / 2);
    const double deg = world_px() / 360, c = cos((south + north) * M_PI / 360);
    const double w = (east - west) * deg, h = (north - south) * deg / (c < .1 ? .1 : c);
    const double k = fmin(s_pw * .75 / (w > 1 ? w : 1), s_ph * .6 / (h > 1 ? h : 1));
    int by = (int)floor(log2(k)), lo, hi;
    ls_map_zoom_limits(&lo, &hi);
    if (ls_map_zoom() + by > 12) by = 12 - ls_map_zoom();       /* one thing alone: its neighbourhood */
    if (ls_map_zoom() + by > hi) by = hi - ls_map_zoom();
    if (ls_map_zoom() + by < lo) by = lo - ls_map_zoom();
    if (by) ls_map_zoom_by(by);
}
static void kit_home(double lat, double lon)
{
    settings_set_home((float)lat, (float)lon);
    say("Home is here now");
}
static const mk_host KIT_HOST = {
    kit_air, map_squawk, kit_air_max, kit_air_at, kit_list, receiver_at, kit_dot, kit_view, kit_place,
    place_label_key, say, jump_to, kit_mark, kit_home, kit_fit,
};
/* The hit of a drawn thing, or the spot itself. */
static bool hit_ref(const hit_t *h, mk_ref *r)
{
    *r = (mk_ref){ .lat = h->lat, .lon = h->lon };
    const unsigned i = h->id;
    switch (h->kind & 0x7F) {
    case HIT_AIR: r->kind = MK_AIR; r->id = h->id; return true;
    case HIT_NODE: r->kind = MK_PEER; r->index = (uint16_t)i; return (int)i < s_npeers;
    case HIT_MARK: r->kind = MK_MARK; r->index = (uint16_t)i; return true;
    case HIT_LINE: r->kind = MK_LINE; r->index = (uint16_t)i; return true;
    case HIT_KIT | MK_NODE:
        if ((int)i >= s_nmapn) return false;
        r->kind = MK_NODE; r->sub = s_mapn[i].net; r->id = s_mapn[i].id; return true;
    case HIT_KIT | MK_HEARD:
        if ((int)i >= s_nmarks) return false;
        r->kind = MK_HEARD; r->sub = (uint8_t)s_marks[i].src[0]; r->id = s_marks[i].id; return true;
    case HIT_KIT | MK_SHIP:
        if ((int)i >= s_ais_count) return false;
        r->kind = MK_SHIP; r->id = s_ais_points[i].mmsi; return true;
    case HIT_KIT | MK_APRS: case HIT_KIT | MK_SONDE: {
        const bool sonde = (h->kind & 0x7F) == (HIT_KIT | MK_SONDE);
        if ((int)i >= (sonde ? s_sonde_labels_n : s_aprs_count)) return false;
        uint32_t k = 2166136261u;
        for (const char *p = sonde ? s_sonde_labels[i].serial : s_aprs_points[i].call; *p; p++) k = (k ^ (uint8_t)*p) * 16777619u;
        r->kind = sonde ? MK_SONDE : MK_APRS; r->id = k; return true;
    }
    case HIT_KIT | MK_DRONE:
        if ((int)i >= s_map_rid_n) return false;
        r->kind = MK_DRONE; r->id = s_map_rid[i].serial; return true;
    default: return false;
    }
}

static void track_selection(int pw, int ph)
{
    if (!s_track || ls_map_render_busy() || pw<=0 || ph<=0) return;
    double lat = 0, lon = 0, fx, fy;
    bool have = false;
    if (s_sel == SEL_AIR) {
        for (int s = 0; s < MAP_AIR_COUNT; s++)
            {
                const adsb_aircraft_t *ac=map_air(s);
                if(ac && ac->active && ac->pos_valid && adsb_state_key(ac)==s_sel_icao &&
                    esp_timer_get_time()-ac->pos_ts_us<=AIRCRAFT_SHOW_US) {
                    lat=ac->lat;lon=ac->lon;have=true;
                }
            }
    } else if (s_sel == SEL_NODE) {
        for (int i = 0; i < s_npeers; i++)
            if (s_map_peers[i].has_loc && !strcmp(s_map_peers[i].id, s_sel_node)) {
                lat = s_map_peers[i].lat_e6 / 1e6; lon = s_map_peers[i].lon_e6 / 1e6; have = true;
            }
    } else if (s_sel == SEL_KIT) have = sel_where(&lat, &lon);
    if (!have || !frame_px(lat, lon, pw, ph, &fx, &fy)) return;
    if (fabs(fx - pw / 2.0) > pw / 6.0 || fabs(fy - ph / 2.0) > ph / 6.0) ls_map_center(lat, lon);
}

/* The selection can disappear under the screen: an aircraft ages out, a
   marker is deleted. */
static void check_selection(void)
{
    if (s_sel == SEL_AIR) {
        /* Slots can be recycled between polls. Revalidate by key. */
        static int hint;
        bool found=false;
        for(int i=0;i<MAP_AIR_COUNT;i++) {
            int slot=(hint+i)%MAP_AIR_COUNT;
            const adsb_aircraft_t *ac=map_air(slot);
            if(ac && ac->active && adsb_state_key(ac)==s_sel_icao) {
                hint=slot;
                found=true;
                break;
            }
        }
        if (!found) select_none();
    } else if (s_sel == SEL_MARK && !ls_marks_at(s_sel_index)) select_none();
    else if (s_sel == SEL_LINE && !ls_sketch_at(s_sel_index)) select_none();
    else if (s_sel == SEL_KIT && s_sel_ref.kind != MK_SONDE && s_sel_ref.kind != MK_WX) {
        double lat, lon;
        if (!sel_where(&lat, &lon) && !(ls_kit() && ls_kit()->past())) select_none();
    }
}

/* A cell a symbol or a name holds this frame, in body cells. */
static bool cell_taken(int x, int y)
{
    if (s_ink_claimed && ls_ink_reserved(x, x, y)) return true;
    for (int i = 0; i < s_ntaken; i++)
        if (s_taken[i].y == y && x >= s_taken[i].x0 && x <= s_taken[i].x1) return true;
    return false;
}

static void centre_reticle(tui_surface *sf, tui_rect body)
{
    const int x=body.x+body.w/2,y=body.y+body.h/2;
    /* Glass strokes, like the names: the map shows through around them.
       Painted with a black backing, the cross sat in a black box that hid a
       5x3 patch of the map (the corners were blanks). It steps around
       symbols and names: a followed or GO TO target sits right here, and
       painting over it hid the thing being followed. A symbol on the centre
       is the target itself, so then none is drawn. */
    if(cell_taken(x-body.x,y-body.y)) return;
    for(int dy=-1;dy<=1;dy++) for(int dx=-2;dx<=2;dx++) {
        if((dy && dx) || cell_taken(x+dx-body.x,y+dy-body.y)) continue;
        const char c=dy ? '|' : dx ? '-' : '+';
        ls_ink_text(sf,body,x+dx,y+dy,&c,1,TUI_ATTR((dx||dy ? TUI_WHITE : TUI_YELLOW)|TUI_BRIGHT,TUI_BLACK));
    }
}

/* Clip in floating point before converting map pixels to ink dots. A long,
   decimated leg may cross the pane with both endpoints outside it. */
static void route_line(double x0,double y0,double x1,double y1,int pw,int ph,uint8_t attr)
{
    double dx=x1-x0,dy=y1-y0,lo=0,hi=1;
    const double p[]={-dx,dx,-dy,dy}, q[]={x0,pw-1-x0,y0,ph-1-y0};
    for (int k=0;k<4;k++) {
        if (fabs(p[k])<1e-9) { if (q[k]<0) return; continue; }
        double t=q[k]/p[k];
        if (p[k]<0) lo=fmax(lo,t); else hi=fmin(hi,t);
    }
    if (lo>hi) return;
    int ax,ay,bx,by;
    px_dot(x0+lo*dx,y0+lo*dy,&ax,&ay);
    px_dot(x0+hi*dx,y0+hi*dy,&bx,&by);
    ls_ink_line(ax,ay,bx,by,attr,4,0);
}
/* RF SURVEY heat and FOX HUNT bearings (ls_rfmap.h), placed by this
   frame's projection. */
static int s_rf_pw, s_rf_ph;
static tui_rect s_rf_legend;
/* MAKE ROOM: the map was short of memory. Give back what MAP holds that the
   CartoCore view does not draw from (the world tile store, megabytes on a
   busy view), ask the closed apps for theirs, from the second try on TIME
   MACHINE too, and have the worker try again now. Nobody is waited for: what
   they give is there for the next try. Automatic every few seconds while it
   stays short; a tap on the notice does it at once. */
extern void ls_psram_ask(bool radio_too) __attribute__((weak));     /* ls_psram_room.h; not in every host build */
#define ROOM_TRIES 4        /* so many without success, about ten seconds: say that there is not enough */
static tui_rect s_room_rect;
static int64_t s_room_us;
static unsigned s_room_tries;
static void make_room(bool now_please)
{
    const int64_t t = esp_timer_get_time();
    if (!now_please && s_room_us && t - s_room_us < 3000000) return;
    s_room_us = t;
    s_room_tries++;
#ifdef ESP_PLATFORM
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    ls_map_trim();
    cells_free();
#ifdef ESP_PLATFORM
    printf("map: make room %u: psram %zu -> %zu, largest %zu\n", s_room_tries, before,
           heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
           heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#endif
    if (ls_psram_ask) ls_psram_ask(s_room_tries > 1);
    ls_carto_map_retry();
}
/* What the map says while it is short, on the row at y; a tap on it tries at once. */
static void room_note(tui_surface *sf, tui_rect body, int x, int y)
{
    char note[56];
    if (s_room_tries > ROOM_TRIES) snprintf(note, sizeof(note), " NOT ENOUGH MEMORY FOR THE MAP  TAP TO RETRY ");
    else snprintf(note, sizeof(note), " MAKING ROOM FOR THE MAP (%u)  TAP TO TRY NOW ", s_room_tries);
    tui_put_str(sf, body, x, y, note, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    s_room_rect = tui_rect_make(x, y, (int)strlen(note), 1);
}
static bool rf_dot(double lat, double lon, int *x, int *y)
{
    double fx, fy;
    if (!frame_px(lat, lon, s_rf_pw, s_rf_ph, &fx, &fy)) return false;
    px_dot(fx, fy, x, y);
    return true;
}

static void rf_canvas(tui_rect a, int pw, int ph, int64_t now)
{
    s_rf_pw = pw; s_rf_ph = ph;
    const ls_rfmap_frame_t f = { .dot = rf_dot, .w = a.w * 2, .h = a.h * 3, .now_us = now };
    ls_rfmap_extra(&f);     /* an app's own layer (WARDRIVE's drive): asked for, so always drawn */
    if (!layer(L_RF_HIDE)) ls_rfmap_heat(&f);
    if (!layer(L_FOX_HIDE)) ls_rfmap_fox(&f);
}

/* Choose the nearest copy of a crossing. A route straddling 180 degrees
   behind the viewer must not draw a chord through Greenwich. */
static void route_unwrap(double *x0,double *x1,int pw,double period)
{
    if (fabs(*x1-*x0)<=period/2) return;
    const double shift=*x0<*x1?period:-period;
    if (fabs(*x0-pw/2.0)>fabs(*x1-pw/2.0)) *x0+=shift;
    else *x1-=shift;
}

#if defined(LS_MAP_AUDIT) && defined(LS_CARTOCORE_HOST)
/* Supply production coordinates and FIELD output to the host seam oracle. */
void ls_map_audit_span(double centre,double west,double east,int w,double *a,double *b,double *world)
{
    ls_map_center(0,centre);
    double y;
    frame_px(0,west,w,40,a,&y);
    frame_px(0,east,w,40,b,&y);
    *world=world_px();
    route_unwrap(a,b,w,*world);
}
void ls_map_audit_field(const uint16_t *src,uint16_t *dst,int w,int h)
{
    map_palette_t pal=PALETTES[0];
    pal.fill |= PF_WATER | PF_EDGE_WATER | PF_PARK | PF_EDGE_PARK;
    field_paint(&pal,src,dst,w,h);
}
#endif

static void route_canvas(int pw,int ph)
{
    const ls_route_t *r=ls_route_live();
    if (!r->valid || !layer(L_ROUTE) || pw<1 || ph<1) return;
    const uint8_t bright=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK),dim=LS_ATTR_DIM;
    const double period=world_px();
    for (size_t i=1;i<r->n;i++) {
        const ls_route_point_t *a=&r->point[i-1],*b=&r->point[i];
        double x0,y0,x1,y1;
        if (b->start || !frame_px(a->lat,a->lon,pw,ph,&x0,&y0) ||
            !frame_px(b->lat,b->lon,pw,ph,&x1,&y1)) continue;
        route_unwrap(&x0,&x1,pw,period);
        if (r->arrived || b->along_m<=r->walked_m) route_line(x0,y0,x1,y1,pw,ph,dim);
        else if (a->along_m<r->walked_m && b->along_m>a->along_m) {
            double f=(r->walked_m-a->along_m)/(b->along_m-a->along_m);
            double x=x0+f*(x1-x0),y=y0+f*(y1-y0);
            route_line(x0,y0,x,y,pw,ph,dim);route_line(x,y,x1,y1,pw,ph,bright);
        } else route_line(x0,y0,x1,y1,pw,ph,bright);
    }
    if (r->located && !r->arrived) {
        double fx,fy;
        if (frame_px(r->point[r->next].lat,r->point[r->next].lon,pw,ph,&fx,&fy) &&
            fx>=0 && fx<pw && fy>=0 && fy<ph) {
            int x,y;px_dot(fx,fy,&x,&y);
            int radius=2+ls_motion_phase(2,600);
            ls_ink_ellipse(x,y,radius,radius,bright,6,0);
        }
    }
}

/* A finger dragged on the map carries the map with it. Once it has moved a
   couple of cells it is a drag, never a tap: the release that ends it
   selects nothing, however close to a marker it went down. */
static void pan(double dx, double dy);
static bool s_dragging;
static int s_drag_x, s_drag_y;
static int64_t s_drag_since;
static uint32_t s_drag_seen;

static void drag_reset(void)
{
    s_dragging=false;
    s_drag_seen=ls_tui_touch_drags(NULL,NULL,NULL,NULL);
}

/* Anchor the coordinate between the two contacts, even while the midpoint
   moves. Never integrate deltas or let the remaining contact start a pan. */
static int panel_top(void);
static bool pinch(int cw,int ch)
{
    static double anchor_lat,anchor_lon,span,dx,dy;
    static int z0;
    int p[4];
    unsigned n=ls_tui_touch_pair(p);
    if(!pinching && n!=2) return false;
    if(n==2) {
        int lo,hi;ls_map_zoom_limits(&lo,&hi);
        lap_map_pinch_t v;
        if(!s_map_cells.w || !lap_map_pinch(p[0],p[1],p[2],p[3],pinching?span:0,
                                           pinching?z0:ls_map_zoom(),lo,hi,&v)) return true;
        double d=v.span;
        double x=(double)v.x/cw-s_map_cells.x;
        double y=(double)v.y/ch-s_map_cells.y;
        if(!pinching) {
            if (panel.enabled && (p[1]/ch >= panel_top() || p[3]/ch >= panel_top())) return true;
            if(x<0 || x>=s_map_cells.w || y<0 || y>=s_map_cells.h) return false;
            frame_ll(x*sub_x(),y*sub_y(),s_map_cells.w*sub_x(),s_map_cells.h*sub_y(),&anchor_lat,&anchor_lon);
            span=d;z0=ls_map_zoom();pinching=true;
            ls_map_follow_set(false);s_track=false;
        }
        dx=(x-s_map_cells.w*.5)*sub_x();
        dy=(y-s_map_cells.h*.5)*sub_y();
        ls_carto_zoom_hint(d>span ? 1 : d<span ? -1 : 0);
        ls_map_zoom_by(v.zoom-ls_map_zoom());
        pinch_scale=1;
        if(!outline_zoom() && (cc_picture() || s_view==MAP_VIEW_FIELD)) {
            /* Match the SRM's four fractional bits against the initial
               view. A newly published source cannot change the scale. */
            double factor=ldexp(1.0,ls_map_zoom()-z0);
            pinch_scale=factor<.25 ? v.scale : round(16*factor*v.scale)/(16*factor);
        }
    } else {
        if(n) return true;
        pinch_scale=1;pinching=false;ls_carto_zoom_hint(0);
    }
    const double lat=atan(sinh(M_PI*(1-2*(merc_y(anchor_lat)-dy/world_px()))))*180/M_PI;
    const double lon=anchor_lon-360*dx/world_px();
    double la,lo;ls_map_get_center(&la,&lo);
    if(la!=lat || lo!=lon) ls_map_center(lat,lon);
#ifdef LS_MAP_AUDIT
    if(getenv("LSSIM_MAP_FRAMES")) printf("pinch n=%u scale=%.4f z=%d at=%.8f,%.8f\n",n,pinch_scale,ls_map_zoom(),lat,lon);
#endif
    return true;
}

/* The panel's keys use the same palette indices as the symbols on the map. */
static uint8_t panel_ink(char action)
{
    switch (action) {
    case '=': case '-': case 'f': return TUI_BLUE | TUI_BRIGHT;
    case 'g': case 'p': case 'h': return TUI_CYAN | TUI_BRIGHT;
    case 'd': case 'k': case 'y': return TUI_YELLOW | TUI_BRIGHT;
    case 'u': return TUI_GREEN | TUI_BRIGHT;
    case 'l': case 's': case 'v': return TUI_MAGENTA | TUI_BRIGHT;
    case 'j': return TUI_WHITE | TUI_BRIGHT;
    default: return TUI_WHITE;
    }
}

static int panel_top(void)
{
    return panel.area.y + panel.area.h - 1 - panel.depth;
}

enum { PANEL_SELECT = 13, PANEL_HIDE, PANEL_COUNT };

static void panel_layout(tui_rect a, bool enabled)
{
    if (memcmp(&a, &panel.area, sizeof a) || enabled != panel.enabled) {
        panel.moving = panel.settling = false;
        panel.area = a;
        panel.enabled = enabled;
        drag_reset();
    }
    if (!enabled) return;
    /* Reserve the bottom edge for MAP alone. The system sheet is empty
       because these keys never enter the shell's hidden button deck. */
    panel.list = ls_picker_active() && !ls_picker_is(destination_pick) &&
                 !ls_picker_is(edit_done) && !ls_picker_is(delete_confirm);
    ls_tui_touch_tray(true);
    if (panel.list && !panel.open) panel_set(true);
    const int limit=ls_tui_is_square()?12: a.h>=42?21:12;
    panel.grid=ls_tray_grid(a.w,limit);
    const int rows=(PANEL_COUNT+panel.grid.cols-1)/panel.grid.cols;
    if (panel.grid.rows>rows) panel.grid.rows=rows;
    panel.height=ls_tray_height(panel.grid);
    if (panel.settling) {
        int ch;
        ls_tui_geometry(NULL,NULL,NULL,&ch);
        const int target=panel.open?panel.height*ch:0;
        const int progress=ls_pull_progress(esp_timer_get_time()-panel.released);
        if (ch>0) {
            panel.pixels=ls_pull_step(panel.release_pixels,target,progress);
            panel.travel=ls_pull_step(panel.release_travel,0,progress);
            panel.depth=panel.pixels/ch;
            panel.shift=panel.pixels%ch;
        }
        panel.settling=ch>0 && progress<256;
    }
    if (!panel.moving && !panel.settling) {
        panel.depth=panel.open?panel.height:0;
        panel.shift=panel.travel=0;
    }
}

/* Decide ownership by where the finger landed, even if the entire stroke
   came in between frames. A map pan may cross the grip in either direction. */
static bool panel_drag(int x0, int y0, int x, int y, int ch, bool lift)
{
    if (!panel.enabled) return false;
    const int bottom = panel.area.y + panel.area.h;
    const int top = bottom - 1 - (panel.open ? panel.height : 0);
    if (panel.list) return true;
    if (panel.open ? y0 < (top+1)*ch-34 : !ls_pull_closed_landing(y0,bottom,ch)) return false;
    const int dx=x-x0, dy=y-y0;
    if (panel.turning || (!panel.moving && panel.open && abs(dx)>=14 && abs(dx)>abs(dy))) {
        ls_tui_touch_claim();
        panel.turning=!lift;
        if (lift) {
            const int size=panel.grid.cols*panel.grid.rows;
            const int next=panel.page+(dx<0?1:-1);
            if (next>=0 && next*size<PANEL_COUNT) panel.page=next;
            else if (dx<0) open_options();
            panel.focus=-1;
        }
        return true;
    }
    if (panel.moving || ((panel.open?dy:-dy)>=10 && abs(dy)>abs(dx))) {
        ls_tui_touch_claim();
        const int height=panel.height*ch;
        const bool commit=ls_pull_commit(panel.open,dy,height);
        panel.pixels=ls_pull_depth(panel.open,dy,height);
        panel.finger=x;
        if (!panel.moving) panel.lit=panel.open;
        const int distance=abs(dy);
        if (!panel.moving) panel.travel=0;
        if (distance>panel.travel) panel.travel=distance<LS_PULL_TRAVEL?distance:LS_PULL_TRAVEL;
        panel.lit=ls_pull_lit(panel.lit,panel.open,dy,height);
        if (lift) {
            panel.release_pixels=panel.pixels;
            panel.release_travel=panel.travel;
            panel.released=esp_timer_get_time();
            if (commit) {
                if (panel.list) ls_picker_close();
                panel.list=false;
                panel_set(!panel.open);
            } else panel_set(panel.open);
            panel.settling=!panel.list;
            if (panel.settling) {
                panel.depth=panel.pixels/ch;
                panel.shift=panel.pixels%ch;
                panel.travel=panel.release_travel;
            }
        } else {
            panel.depth=panel.pixels/ch;
            panel.shift=panel.pixels%ch;
            panel.settling=false;
            panel.moving=true;
        }
    }
    return true;
}

/* The first thirteen actions are in glass order. SELECT and HIDE are
   local commands, MEASURE and REPLAY follow STYLE in the shortcut table. */
static char panel_key(int i)
{
    return i == PANEL_HIDE ? 'x' : i == PANEL_SELECT ? 'j' : QUICK[i].key;
}

static tui_rect panel_box(int i, int *split)
{
    tui_rect body=panel.area;
    body.y=panel_top()+1;
    const int size=panel.grid.cols*panel.grid.rows;
    return ls_tray_slot(body,panel.grid,i-panel.page*size,1,split);
}

static void panel_draw(tui_surface *sf)
{
    const int top=panel_top();
    tui_rect r=tui_rect_make(panel.area.x,top,panel.area.w,panel.depth+1);
    if (panel.list) {
        ls_picker_dock(r);
        return;
    }
    const int64_t at = esp_timer_get_time();
    const ls_tray_grid_t g=panel.grid;
    const int size=g.rows*g.cols, pages=(PANEL_COUNT+size-1)/size;
    ls_tui_slide_rows(r,panel.shift,panel.moving||panel.settling?panel.finger:-1,
                      panel.travel,panel.lit,panel.page,pages);
    r.y++;
    r.h--;
    if (!r.h) { ls_tui_tray_note(esp_timer_get_time() - at); return; }
    ls_ink_unkeep(r);
    tui_fill(sf,r,' ',TUI_DEFAULT_ATTR);
    const int first=panel.page*size;
    if (r.h>=g.head) ls_tray_heading(sf,r,g.head,"MAP",panel.page,(PANEL_COUNT+size-1)/size);
    if (panel.depth==panel.height) ls_tray_trace(r,g,panel.page,(PANEL_COUNT+size-1)/size);
    for (int i=first;i<PANEL_COUNT && i<first+size;i++) {
        const char k=panel_key(i);
        const char *label=i==PANEL_HIDE?"HIDE":i==PANEL_SELECT?"SELECT":QUICK[i].label;
        const bool on=k=='g' ? s_track || ls_map_following() :
                      k=='d' ? ls_sketch_drawing() : k=='j' && s_sel!=SEL_NONE;
        int split;
        tui_rect b=panel_box(i,&split);
        if (b.y>=r.y+r.h) break;
        const char *value=k=='v'?look_word(s_look):NULL;
        const int room=ls_key_room(b,split);
        if (k=='p' && room<8) { label="GOTO"; value="GPS"; }
        else if (k=='h' && room<8) { label="SET"; value="HOME"; }
        else if (value && (int)strlen(value)>room) value="DETAIL";
#ifdef LSSIM_AIR
        if (panel.depth==panel.height && k=='v') ls_tray_value(label,look_word(s_look),value,room);
#endif
        ls_key_paint(sf,b,label,value,panel_ink(k),on||panel.focus==i,"tray",split);
    }
    ls_tui_tray_note(esp_timer_get_time() - at);
}

static void panel_press(int i)
{
    char k = panel_key(i);
    s_opt_at = -1;
    if (k == 'x') panel_set(false);
    else if (k == 'j') {
        context_command('j');
        panel_set(false);
    } else if (k == 'd' && ls_sketch_drawing()) open_options();
    else {
        /* A selected mark also binds S and V. Use the map actions here,
           independent of the selected object's shortcut table. */
        ls_quick_key(k, QUICK, N_QUICK, ls_quick_grant_builtin(), NULL);
        if (k == 'd') panel_set(false);
    }
}

static void drag_pan(void)
{
    int sc, sr, c, r, x, y, x0, y0;
    int64_t since;
    int cw=10,ch=17;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    if (cw<1) cw=10;
    if (ch<1) ch=17;
    const uint32_t finished=ls_tui_touch_drags(&x0,&y0,&x,&y);
    if (panel.list) return;
    if (pinch(cw,ch)) { s_drag_seen=finished;s_dragging=false;panel_set(panel.open);return; }
    if (!ls_tui_touch_px(&x,&y,&x0,&y0,&since)) {
        /* The last move and release can arrive in one input drain. Apply the
           endpoint once, including a whole drag between rendered frames. */
        if (finished!=s_drag_seen && panel_drag(x0,y0,x,y,ch,true)) {
            s_drag_seen=finished; s_dragging=false; return;
        }
        if (panel.moving) panel_set(panel.open);
        if (finished!=s_drag_seen) {
            if (!s_dragging && in_rect(s_map_cells,x0/cw,y0/ch) &&
                (abs(x/cw-x0/cw)>=2 || abs(y/ch-y0/ch)>=2)) {
                s_dragging=true; s_drag_x=x0; s_drag_y=y0;
            }
            if (s_dragging) pan((s_drag_x-x)*(double)sub_x()/cw,
                                (s_drag_y-y)*(double)sub_y()/ch);
        }
        s_drag_seen=finished; s_dragging=false;
        return;
    }
    s_drag_seen=finished;
    if (panel_drag(x0,y0,x,y,ch,false)) { s_dragging=false;return; }
    if (!ls_tui_touch_held(&sc, &sr, &c, &r)) { s_dragging=false;return; }
    if (s_dragging && since != s_drag_since) s_dragging=false;
    if (!s_dragging) {
        if (!in_rect(s_map_cells, sc, sr) || (abs(c - sc) < 2 && abs(r - sr) < 2)) return;
        s_dragging = true;
        s_drag_x = x0;
        s_drag_y = y0;
        s_drag_since = since;
    }
    if (x == s_drag_x && y == s_drag_y) return;
    pan((s_drag_x-x)*(double)sub_x()/cw, (s_drag_y-y)*(double)sub_y()/ch);
    s_drag_x=x;
    s_drag_y=y;
}

/* 'carto cost': where a MAP frame's draw goes, per stage: average (1/8)
   and the worst since the last read. */
enum { MC_PREP, MC_RENDER, MC_NODES, MC_HEAD, MC_PICTURE, MC_RINGS, MC_COVER, MC_RF, MC_ROUTE_SONDE, MC_AIR,
       MC_INK, MC_LIVE, MC_CLABELS, MC_TEXT, MC_TAIL, MC_PROBES, MC_N };
static const char *const MC_NAME[MC_N] = { "prepare", "render/picture", "air+nodes", "header",
                                           "present+under", "rings", "cover", "rf", "route..sonde", "receiver+air",
                                           "edges+flush", "live labels", "carto labels", "rings2+card", "tail", "probes" };
static uint32_t s_mc_avg[MC_N], s_mc_max[MC_N];
static int64_t s_mc_t;
static void mc_mark(int k)
{
    const int64_t t = esp_timer_get_time();
    const uint32_t u = (uint32_t)(t - s_mc_t);
    s_mc_avg[k] = s_mc_avg[k] ? (s_mc_avg[k] * 7 + u) / 8 : u;
    if (u > s_mc_max[k]) s_mc_max[k] = u;
    /* 'carto trace': a stage of a MAP frame long enough to be seen */
    if (u > 15000) ls_map_trace(MC_NAME[k], (int32_t)(u / 1000), k);
    s_mc_t = t;
}
void ls_map_cost_print(void)
{
    if(ls_heat()) ls_heat()->cost();
    if(ls_wx_layer()) ls_wx_layer()->cost();
#if CONFIG_LS_DEV_CONSOLE
    unsigned total=0,prior=0;
    for(int i=0;i<=80;i++) total+=report_cost[i];
    for(int i=0;total && i<=80;i++) {
        prior+=report_cost[i];
        if(prior*100>=total*95) {
            printf("reports mean snapshot=%u canvas=%u label=%u us\n",report_parts[0]/total,
                   (report_parts[1]-report_parts[0])/total,(report_parts[2]-report_parts[1])/total);
            printf("reports latest view=%u ms\n",latest_report_ms);
            printf("report draw n=%u first=%u ms p95 bin=%d us\n",total,first_report_ms,i*25);
            break;
        }
    }
#endif
    for (int k = 0; k < MC_N; k++) {
        printf("map cost %-15s avg %6lu us  max %6lu us\n", MC_NAME[k], (unsigned long)s_mc_avg[k], (unsigned long)s_mc_max[k]);
        s_mc_max[k] = 0;
    }
}

/* What is under the overlays this frame (see s_probe_err), after they are drawn. */
static double s_fresh_lat, s_fresh_lon;
static int s_fresh_z = -1;
static void probe_view(bool cc, bool cc_ok, const uint16_t *px, int pw, int ph)
{
    double lat, lon; ls_map_get_center(&lat, &lon);
    const int z = ls_map_zoom();
    s_probe_err = 0; s_probe_blank = 0; s_probe_fresh = false;
    if (cc && cc_picture()) {
        if (!cc_ok || !s_pic_have) { s_probe_blank = 1000; return; }
        s_probe_err = (s_pic_built_z == z && s_pic_built_lat == lat && s_pic_built_lon == lon) ? 0 : 999;
        s_probe_blank = s_pic_blank;
        s_probe_fresh = s_pic_z == (unsigned)z && s_pic_lat == lat && s_pic_lon == lon;
    } else if (cc) {
        double ax, ay, k;
        if (ls_carto_map_fresh()) { s_probe_fresh = true; s_fresh_lat = lat; s_fresh_lon = lon; s_fresh_z = z; return; }
        if (!cc_ok) { s_probe_blank = 1000; return; }
        if (ls_carto_map_held_warp(&ax, &ay, &k)) {
            const double x0 = fmax(0.0, -ax / k), x1 = fmin((double)pw, (pw - ax) / k);
            const double y0 = fmax(0.0, -ay / k), y1 = fmin((double)ph, (ph - ay) / k);
            const double seen = (x1 > x0 && y1 > y0) ? (x1 - x0) * (y1 - y0) : 0.0;
            s_probe_blank = (int)(1000.0 - seen * 1000.0 / ((double)pw * ph) + 0.5);
            return;
        }
        if (s_fresh_z != z) { s_probe_err = 999; return; }
        const double world = 256.0 * ldexp(1.0, z);
        s_probe_err = (int)(fabs((lon - s_fresh_lon) / 360.0 * world) + fabs((merc_y(lat) - merc_y(s_fresh_lat)) * world));
    } else {
        if (!px) { s_probe_blank = 1000; return; }
        double flat, flon; int fz;
        const bool own = ls_map_render_view(&flat, &flon, &fz) && flat == lat && flon == lon && fz == z;
        if (s_wv_on) { s_probe_blank = s_wv_blank; return; }
        s_probe_err = own ? 0 : 999;
        s_probe_blank = ls_map_render_unfinished();
        s_probe_fresh = own && !s_probe_blank;
    }
}
static int64_t s_tr_us;
static int s_tr_frames, s_tr_off, s_tr_blank, s_tr_z = -1;
static double s_tr_lat, s_tr_lon;
static void probe_frame(int64_t now)
{
    double lat, lon; ls_map_get_center(&lat, &lon);
    const int z = ls_map_zoom();
    if (lat != s_tr_lat || lon != s_tr_lon || z != s_tr_z) {
        if (s_tr_z >= 0) {
            if (!s_tr_us) s_tr_frames = s_tr_off = s_tr_blank = 0;
            s_tr_us = now;
        }
        s_tr_lat = lat; s_tr_lon = lon; s_tr_z = z;
    }
    if (!s_tr_us) return;
    s_tr_frames++;
    if (s_probe_err) s_tr_off++;
    if (s_probe_blank) s_tr_blank++;
    ls_map_trace("frame", (int32_t)s_view * 10000 + (s_probe_err > 9999 ? 9999 : s_probe_err),
                 (int32_t)s_probe_labels * 10000 + s_probe_blank);
    if ((s_probe_fresh && !s_probe_err && !s_probe_blank) || now - s_tr_us > 8000000) {
        ls_map_trace(s_probe_fresh ? "settled" : "unsettled", (int32_t)((now - s_tr_us) / 1000), s_tr_frames);
        ls_map_trace("bad frames", s_tr_off, s_tr_blank);
        s_tr_us = 0;
    }
}

/* ---------------------------------------------------------- frame trace -- */

/* 'carto frames on', then 'carto frames' prints (and empties) one line per
   frame MAP committed, that is a frame where anything on the map changed:
     mf <ms> v=<engine> lk=<look> z x y pic off pend fill lost lab wait under sw fl lc
   x y: the view's middle in world pixels (256 a tile) at z. pic: the serial
   of the picture under the overlays. off: world pixels between the view that
   picture was drawn for and this one (9999 another zoom). pend: per mille of
   the view the picture does not reach yet. fill: map cells the outlines
   stood in for. lost: per mille of the blocks of ground shown in the last
   committed frame that kept less than half their map (detail went back).
   wait/under: world tiles still coming, and drawn from a coarser tile (on
   cells: tiles of the picture drawn coarser, 1000 all). sw: the engine
   changed this frame, and why (engine_update). fl: 1 a pan, 2 a finger down,
   4 CartoCore repeated the frame on show (its worker was publishing).
   lc: place names the engine handed over (lab of them were drawn).
   PSRAM; nothing is measured while it is off. */
typedef struct {
    uint32_t ms, pic;
    int32_t x, y;
    int16_t off, pend, fill, lost, lab, wait, under, lc;
    uint8_t view, look, z, flags;
    char sw;
} mf_rec;
#define MF_N 1024
EXT_RAM_BSS_ATTR static mf_rec s_mf[MF_N];
LS_PLAIN_STATIC(s_mf);
static unsigned s_mf_n, s_mf_shown;   /* written, and printed so far */
static bool s_mf_force;               /* keep the next frame whatever it shows */

/* Map per block of 4 x 4 cells, anchored in the world so a frame can be held
   against the last one wherever the view has moved: 0..250 of the block is
   map, 255 not measured (the picture does not reach it yet). */
#define MF_B 4
#define MF_BX (LS_INK_COLS / MF_B)
#define MF_BY (LS_INK_ROWS / MF_B)
EXT_RAM_BSS_ATTR static uint8_t s_mfd[2][MF_BY][MF_BX];
static double s_mfd_x[2], s_mfd_y[2], s_mfd_w[2], s_mfd_h[2];
static int s_mfd_nx[2], s_mfd_ny[2], s_mfd_z[2] = { -1, -1 }, s_mfd_at;
static int s_mf_lost;


/* This frame's blocks, then held against the last measured frame's. pix:
   the picture under the overlays, its pixel (0,0) at world pixel origin[]
   in the picture's own pixels, unit world pixels (256 a tile) each; its
   blocks are cut on the world's grid, so a picture that only moved counts
   the same in every block. NULL: the cells drawn on the surface, in blocks
   of the view (pw < 0: no map at all). */
static void mf_measure(tui_surface *sf, tui_rect body, const uint16_t *pix, int pw, int ph, uint16_t ground,
                       const double reach[4], const double origin[2], double unit)
{
    s_mf_lost = -1;
    /* a picture scaled for a zoom is not held against anything */
    if (pix && !origin) { s_mfd_z[s_mfd_at] = -1; return; }
    const int at = s_mfd_at ^ 1;
    double lat, lon, ppx, ppy; ls_map_get_center(&lat, &lon); flat_scale(&ppx, &ppy);
    const int z = ls_map_zoom();
    const double world = 256.0 * ldexp(1.0, z);
    int nx, ny;
    if (pix && origin) {
        const int bw = MF_B * pw / body.w, bh = MF_B * ph / body.h;
        if (bw < 2 || bh < 2) return;
        const int64_t L = llround(origin[0]), T = llround(origin[1]);
        const int64_t gx0 = L >= 0 ? (L + bw - 1) / bw : -((-L) / bw), gy0 = T >= 0 ? (T + bh - 1) / bh : -((-T) / bh);
        nx = (int)((L + pw - gx0 * bw) / bw); ny = (int)((T + ph - gy0 * bh) / bh);
        if (nx > MF_BX) nx = MF_BX;
        if (ny > MF_BY) ny = MF_BY;
        if (nx < 2 || ny < 2) return;
        s_mfd_w[at] = bw * unit; s_mfd_h[at] = bh * unit;
        s_mfd_x[at] = (double)(gx0 * bw) * unit; s_mfd_y[at] = (double)(gy0 * bh) * unit;
        int step = 2;                       /* every second point, for time */
#ifndef ESP_PLATFORM
        if (getenv("LSSIM_MF_ALL")) step = 1;
#endif
        for (int by = 0; by < ny; by++)
            for (int bx = 0; bx < nx; bx++) {
                const int x0 = (int)((gx0 + bx) * bw - L), y0 = (int)((gy0 + by) * bh - T);
                if (x0 < reach[0] * pw || x0 + bw > reach[1] * pw + 0.5 || y0 < reach[2] * ph || y0 + bh > reach[3] * ph + 0.5) {
                    s_mfd[at][by][bx] = 255; continue;
                }
                int ink = 0, all = 0;
                for (int y = y0; y < y0 + bh; y += step)
                    for (int x = x0; x < x0 + bw; x += step, all++) ink += pix[(size_t)y * pw + x] != ground;
                s_mfd[at][by][bx] = (uint8_t)(all ? ink * 250 / all : 0);
            }
    } else {
        nx = body.w / MF_B; ny = body.h / MF_B;
        if (nx < 2 || ny < 2 || nx > MF_BX || ny > MF_BY) return;
        s_mfd_w[at] = MF_B * ppx; s_mfd_h[at] = MF_B * ppy;
        s_mfd_x[at] = (lon + 180.0) / 360.0 * world - body.w * ppx / 2.0;
        s_mfd_y[at] = merc_y(lat) * world - body.h * ppy / 2.0;
        for (int by = 0; by < ny; by++)
            for (int bx = 0; bx < nx; bx++) {
                const double fx0 = (double)(bx * MF_B) / body.w, fx1 = (double)((bx + 1) * MF_B) / body.w;
                const double fy0 = (double)(by * MF_B) / body.h, fy1 = (double)((by + 1) * MF_B) / body.h;
                if (fx0 < reach[0] || fx1 > reach[1] || fy0 < reach[2] || fy1 > reach[3]) { s_mfd[at][by][bx] = 255; continue; }
                int ink = 0, all = 0;
                if (pw < 0) all = 1;
                else
                    for (int r = by * MF_B; r < (by + 1) * MF_B; r++)
                        for (int c = bx * MF_B; c < (bx + 1) * MF_B; c++, all++) {
                            const int16_t ch = sf->back[(body.y + r) * sf->w + body.x + c].ch;
                            ink += ch != ' ' && ch != 0 && ch != (int16_t)(uint8_t)LS_TUI_IMAGE_CELL;
                        }
                s_mfd[at][by][bx] = (uint8_t)(all ? ink * 250 / all : 0);
            }
    }
    s_mfd_nx[at] = nx; s_mfd_ny[at] = ny; s_mfd_z[at] = z;
    s_mfd_at = at;
    const int was = at ^ 1;
    if (s_mfd_z[was] != z) return;
    int compared = 0, lost = 0;
    for (int by = 0; by < ny; by++)
        for (int bx = 0; bx < nx; bx++) {
            const int now = s_mfd[at][by][bx];
            if (now == 255) continue;
            /* the last frame's map at this block's middle: its own block on
               the same grid, else between its four nearest blocks */
            const double ox = (s_mfd_x[at] + (bx + 0.5) * s_mfd_w[at] - s_mfd_x[was]) / s_mfd_w[was] - 0.5;
            const double oy = (s_mfd_y[at] + (by + 0.5) * s_mfd_h[at] - s_mfd_y[was]) / s_mfd_h[was] - 0.5;
            double old;
            const int rx = (int)lround(ox), ry = (int)lround(oy);
            if (fabs(ox - rx) < 1e-6 && fabs(oy - ry) < 1e-6 && s_mfd_w[at] == s_mfd_w[was] && s_mfd_h[at] == s_mfd_h[was]) {
                if (rx < 0 || ry < 0 || rx >= s_mfd_nx[was] || ry >= s_mfd_ny[was] || s_mfd[was][ry][rx] == 255) continue;
                old = s_mfd[was][ry][rx];
            } else {
                const int ix = (int)floor(ox), iy = (int)floor(oy);
                if (ix < 0 || iy < 0 || ix + 1 >= s_mfd_nx[was] || iy + 1 >= s_mfd_ny[was]) continue;
                const int a = s_mfd[was][iy][ix], b = s_mfd[was][iy][ix + 1], c = s_mfd[was][iy + 1][ix], d = s_mfd[was][iy + 1][ix + 1];
                if (a == 255 || b == 255 || c == 255 || d == 255) continue;
                const double tx = ox - ix, ty = oy - iy;
                old = (a * (1 - tx) + b * tx) * (1 - ty) + (c * (1 - tx) + d * tx) * ty;
            }
            compared++;
            if (old >= 12 && now * 2 < old && old - now >= 8) lost++;
        }
    s_mf_lost = compared ? lost * 1000 / compared : -1;
}

/* Measure what is under the overlays, once each time it changes. key: the
   shown picture's serial; flat: no map, only outlines or a notice. */
static void mf_shown(tui_surface *sf, tui_rect body, int pw, int ph, bool cc, uint32_t key, bool flat, const uint16_t *px)
{
    static uint32_t was_key = UINT32_MAX; static double was_lat, was_lon; static int was_z = -1, was_view = -1;
    double lat, lon; ls_map_get_center(&lat, &lon);
    const int z = ls_map_zoom();
    if (flat) key = 0xF1A70000u;
    if (key == was_key && lat == was_lat && lon == was_lon && z == was_z && (int)s_view == was_view) return;
    was_key = key; was_lat = lat; was_lon = lon; was_z = z; was_view = (int)s_view;
    double reach[4] = { 0, 1, 0, 1 }, origin[2];
    map_warp_t w;
    if (flat) mf_measure(sf, body, NULL, -1, 0, 0, reach, NULL, 1);
    else if (cc && cc_picture()) {
        if (!s_pic_view || !s_pic_have || s_pic_w!=pw || s_pic_h!=ph) return;
        mf_reach(s_pic_warp, pw, ph, reach);
        /* the picture's own corner, moved as it is shown */
        const double world = 256.0 * ldexp(1.0, (int)s_pic_z);
        origin[0] = floor((s_pic_lon + 180.0) / 360.0 * world - pw / 2.0 + 0.5) + s_pic_warp.ax;
        origin[1] = floor(merc_y(s_pic_lat) * world - ph / 2.0 + 0.5) + s_pic_warp.ay;
        mf_measure(sf, body, s_pic_view, pw, ph, s_pic_built_ground, reach, s_pic_warp.k == 1.0 ? origin : NULL, 1.0);
    } else if (cc) {
        if (ls_carto_map_held_warp(&w.ax, &w.ay, &w.k)) mf_reach(w, body.w * 2, body.h * 4, reach);
        mf_measure(sf, body, NULL, 0, 0, 0, reach, NULL, 1);
    } else {
        if (s_wv_on) mf_reach(s_world_warp, pw, ph, reach);
        /* blocks and dots are laid out from the renderer's own picture: held as that */
        static uint16_t raw_ground;
        if (!raw_ground) { carto_style st; carto_style_default(&st); raw_ground = carto_rgb565(st.bg); }
        const bool field = s_view == MAP_VIEW_FIELD;
        if (field && (pw != s_field_w || ph != s_field_h)) return;
        const uint16_t *p = s_wv_on ? s_world_view : field ? s_field_pixels : px;
        double flat_, flon; int fz;
        if (!p || !ls_map_render_view(&flat_, &flon, &fz)) return;
        const double tile = (double)(ls_map_tile_px() > 0 ? ls_map_tile_px() : 256), wf = tile * ldexp(1.0, fz);
        origin[0] = floor((flon + 180.0) / 360.0 * wf - pw / 2.0 + 0.5) + (s_wv_on ? s_world_warp.ax : 0);
        origin[1] = floor(merc_y(flat_) * wf - ph / 2.0 + 0.5) + (s_wv_on ? s_world_warp.ay : 0);
        mf_measure(sf, body, p, pw, ph, field ? carto_rgb565(palette()->ground) : raw_ground, reach,
                   s_world_warp.k == 1.0 && fz == z ? origin : NULL, 256.0 / tile);
    }
}

void ls_map_frames_command(const char *what)
{
    if (!strcmp(what, "on")) { s_mf_on = true; s_mf_force = true; s_mf_shown = s_mf_n; s_mfd_z[0] = s_mfd_z[1] = -1; puts("frames: on"); return; }
    if (!strcmp(what, "off")) { s_mf_on = false; puts("frames: off"); return; }
    const unsigned total = __atomic_load_n(&s_mf_n, __ATOMIC_ACQUIRE);
    unsigned from = s_mf_shown;
    if (total - from > MF_N) { printf("frames: %u not kept\n", total - from - MF_N); from = total - MF_N; }
    static const char *const VIEW[MAP_VIEW__COUNT] = { "FLD", "COL", "MON", "CCS", "CCB", "CCP" };
    static const char LOOK[LOOK__COUNT] = { 'S', 'F', 'B', 'O', 'D' };
    for (unsigned k = from; k < total; k++) {
        const mf_rec *m = &s_mf[k % MF_N];
        printf("mf %lu v=%s lk=%c z=%u x=%ld y=%ld pic=%lu off=%d pend=%d fill=%d lost=%d lab=%d wait=%d under=%d sw=%c fl=%u lc=%d\n",
               (unsigned long)m->ms, m->view < MAP_VIEW__COUNT ? VIEW[m->view] : "?", m->look < LOOK__COUNT ? LOOK[m->look] : '?',
               m->z, (long)m->x, (long)m->y, (unsigned long)m->pic, m->off, m->pend, m->fill, m->lost, m->lab, m->wait,
               m->under, m->sw ? m->sw : '-', m->flags, m->lc);
    }
    s_mf_shown = total;
    printf("frames: %u%s, now %lu ms\n", total - from, s_mf_on ? "" : " (off: 'carto frames on')",
           (unsigned long)(esp_timer_get_time() / 1000));
}

/* The picture under the overlays: its serial, and how far (world pixels at
   256 a tile) the view it was drawn for is from this one; 9999 another zoom. */
static int mf_pic(bool cc, uint32_t *pic)
{
    double lat, lon, plat, plon; int pz;
    ls_map_get_center(&lat, &lon);
    const int z = ls_map_zoom();
    if (cc && cc_picture()) {
        *pic = s_pic_serial;
        if (!s_pic_have) return 9999;
        plat = s_pic_lat; plon = s_pic_lon; pz = (int)s_pic_z;
    } else if (cc) {
        *pic = ls_carto_map_frame_serial();
        double ax, ay, k;
        static double was_x, was_y; static int was_z = -1;
        const double world = 256.0 * ldexp(1.0, z), vx = (lon + 180.0) / 360.0 * world, vy = merc_y(lat) * world;
        int off;
        /* a repeated frame: the last one, as far off as it was plus the move since */
        if (s_mf_held) off = was_z != z || s_mf_off >= 9999 ? 9999 : s_mf_off + (int)(fabs(vx - was_x) + fabs(vy - was_y) + 0.5);
        else if (ls_carto_map_fresh()) off = 0;
        else if (!ls_carto_map_held_warp(&ax, &ay, &k) || k != 1.0) off = 9999;
        else off = (int)(fabs(ax) + fabs(ay));
        if (!s_mf_held) { s_mf_off = off; was_x = vx; was_y = vy; was_z = z; }
        return off;
    } else {
        *pic = ls_map_render_serial();
        if (!ls_map_render_view(&plat, &plon, &pz)) return 9999;
    }
    if (pz != z) return 9999;
    const double world = 256.0 * ldexp(1.0, z);
    double dl = (lon - plon) / 360.0;
    if (dl > 0.5) dl -= 1;
    if (dl < -0.5) dl += 1;
    return (int)(fabs(dl * world) + fabs((merc_y(lat) - merc_y(plat)) * world) + 0.5);
}

/* The frame just drawn, when anything on it differs from the last one kept. */
static void mf_frame(int64_t now, bool cc, uint32_t pic, int off)
{
    double lat, lon; ls_map_get_center(&lat, &lon);
    const int z = ls_map_zoom();
    const double world = 256.0 * ldexp(1.0, z);
    mf_rec m;
    memset(&m, 0, sizeof(m));
    m.ms = (uint32_t)(now / 1000); m.pic = pic;
    m.x = (int32_t)floor((lon + 180.0) / 360.0 * world); m.y = (int32_t)floor(merc_y(lat) * world);
    m.off = (int16_t)(off > 9999 ? 9999 : off); m.pend = (int16_t)s_probe_blank; m.fill = (int16_t)s_mf_fill;
    m.lost = (int16_t)s_mf_lost; m.lab = (int16_t)s_probe_labels; m.lc = (int16_t)s_mf_lc;
    if (cc) m.under = (int16_t)(cc_picture() ? ls_carto_map_picture_degraded() : 0);
    else { ls_map_stats_t ms; ls_map_stats(&ms); m.wait = (int16_t)ms.tiles_waiting; m.under = (int16_t)ms.tiles_under; }
    m.view = (uint8_t)s_view; m.look = (uint8_t)s_look; m.z = (uint8_t)z; m.sw = s_mf_sw;
    int sc, sr, c, r;
    m.flags = (uint8_t)((s_mf_pan ? 1 : 0) | (ls_tui_touch_held(&sc, &sr, &c, &r) ? 2 : 0) | (s_mf_held ? 4 : 0));
    s_mf_sw = 0; s_mf_pan = false; s_mf_lost = -1;
    static mf_rec last;
    mf_rec cmp = m; cmp.ms = last.ms; cmp.flags = last.flags; cmp.lost = last.lost;
    if (s_mf_n && !s_mf_force && !memcmp(&cmp, &last, sizeof(cmp)) && !m.flags && m.lost < 0) return;
    s_mf_force = false;
    last = m;
    s_mf[s_mf_n % MF_N] = m;
    __atomic_store_n(&s_mf_n, s_mf_n + 1, __ATOMIC_RELEASE);
}

static void draw(tui_surface *sf, tui_rect area)
{
    if(ls_place_search_active()) { ls_place_search_draw(sf,area);return; }
    const bool desk = ls_tui_compact() && area.h >= 12;
    s_desk_window = desk;
    const bool pull = !layer(L_CLASSIC) && !desk && area.h > 14;
    panel_layout(area, pull);
    drag_pan();
#ifdef LSSIM_AIR
    extern void lssim_map_tray(int,int,int,int);
    lssim_map_tray(panel.open,panel.depth,panel.height,area.y+area.h);
#endif
    if (pull && !ls_picker_active() &&
        ls_tui_tray_freeze(sf, area, &panel, panel.moving || panel.settling)) {
        panel_draw(sf);
        return;
    }
    if (s_rid_rx) {
#ifndef ESP_PLATFORM
        if (ls_rid_wifi_step)
#endif
            ls_rid_wifi_step(esp_timer_get_time(), NULL);
    }
    s_mc_t = esp_timer_get_time();
    s_probe_labels = 0;
    LIVE_COUNT(live_placed=live_wanted=0);
    s_mf_fill = 0; s_mf_lc = 0; s_mf_held = false;
    static const char *previous_save;
    const char *save_status=ls_marks_save_status();
    if(save_status && (save_status!=previous_save || strstr(save_status,"NOT SAVED"))) say(save_status);
    previous_save=save_status;
    engine_update();
    photo_layer=(s_layers&L_PHOTO)>>19;
    view_keep(false);
    const int64_t now = esp_timer_get_time();
    refresh_receiver(now);
    ls_map_follow_fix(s_receiver_fresh, s_receiver.lat_deg, s_receiver.lon_deg,
                      s_receiver.last_fix_us, now);
    check_selection();

    int nq = 0;
    const ls_quick_t *quick = quick_table(&nq);
    const int want = ls_quick_rows(quick, nq, area.w, ls_tui_is_wide());
    const int ctl_h = pull ? 0 : desk ? 1 : ls_tui_is_square() ? 0
                    : (!s_controls_hidden && area.h > want + 10) ? want : 0;
    const bool guidance=ls_route_live()->valid;
    /* What is downloading, from TILES or a search: said here too, so a
       half-drawn map is explained and the download can be found. */
    char dl[1][64]; float dl_frac = -1.0f;
    const bool downloading = ls_maps_activity(dl, &dl_frac, 1) > 0;
    /* The download strip lies over the map's top row rather than taking a
       header row of its own: a row coming and going resized the map, which
       threw the picture away and blinked it. */
    const bool square = !desk && ls_tui_is_square();
    s_header_h = (desk || square || ls_tui_is_wide() ? 1 : 2)+(guidance ? 1 : 0);
    tui_rect body = tui_rect_make(area.x, area.y + s_header_h, area.w, area.h - (desk ? 0 : ctl_h) - s_header_h);

    s_quick_rect = ctl_h
        ? desk ? tui_rect_make(area.x, area.y, area.w, 1)
               : tui_rect_make(area.x, body.y + body.h, area.w, ctl_h)
        : tui_rect_make(0, -1, 0, 0);

    /* The tile shrinks with the buffer, or the same rectangle covers
       a fifth of the ground and the map is silently five zoom steps in. */
    int tile;
    ls_map_preview_frame(body, NULL, NULL, &tile);
    ls_map_set_tile_px(tile);
    ls_map_set_thin(look_lines());
    const bool outline = outline_zoom();
    const bool cc_ready = prepare_ground(body.w * sub_x(), body.h * sub_y(), outline);
    mc_mark(MC_PREP);

    nodes_prepare();
    track_selection(body.w*sub_x(),body.h*sub_y());
    /* All consumers, including the busy palette, use this frame's snapshot. */
    const bool cc=cartocore_view();
    air_prepare(body,body.w*sub_x(),body.h*sub_y(),now);
    s_basemap_busy=(layer(L_AIR) && s_air_count>0) ||
        (layer(L_MESH) && s_npeers>0) || (layer(L_MARKS) && ls_marks_count()>0) ||
        s_receiver_fresh || ls_route_live()->valid;
    palette();
    /* Render FIRST, then ask what is wrong. The other order asks a map that
       has not been started why it is not drawable. */
    int pw = 0, ph = 0;
    const uint16_t *px = cc || outline?NULL:ls_map_render(&pw, &ph);
    bool cc_ok=false;
#ifdef LS_MAP_AUDIT
    s_carto_audit_count=0;s_carto_audit_bad=0;s_carto_low_masked=0;
#endif
    if (outline || cc) {
        pw = body.w * sub_x();
        ph = body.h * sub_y();
        ls_tui_reserve((tui_rect){0});
        if (!outline) cc_ok = carto_ground(sf, body, pw, ph);
    }
    const char *why = outline?NULL:cc?(cc_ok?NULL:ls_carto_map_status()):ls_map_status();
    if (cc ? ls_carto_map_short() : ls_map_buffers_short()) make_room(false);
    else if (cc && cc_ok) s_room_tries = 0;
    s_room_rect = tui_rect_make(0, -1, 0, 0);
    double held_ax, held_ay, held_k;
    const bool cc_moved = cc && !cc_picture() && cc_ok && ls_carto_map_held_warp(&held_ax, &held_ay, &held_k);
    if(!why && (cc ? cc_ok && ls_carto_map_fresh() : px && !ls_map_render_busy())) {
        ls_map_get_center(&s_covered_lat,&s_covered_lon);s_have_covered_view=true;
    }
    s_pw = pw; s_ph = ph;
    mc_mark(MC_RENDER);

    s_vector_s = vector_seconds();
    int demand=1;
    if(layer(L_AIR)) demand+=s_air_inside;
    if(layer(L_MESH)) {
        demand+=s_nmapn+reports.count;
        for(int i=0;i<s_npeers;i++) demand+=s_map_peers[i].has_loc; /* the rest are not on the map */
    }
    if(layer(L_MARKS)) demand+=ls_marks_count();
    int capacity=body.w*body.h/160;
    s_reports_few=reports.count<=8;
    if(demand>capacity+2 || (layer(L_AIR) && s_air_count>capacity*3)) s_map_crowded=true;
    else if(demand<capacity-2) s_map_crowded=false;
    cover_update();
    mc_mark(MC_NODES);

    /* A camera hole over the map keeps labels off it, and splits the
       header's second row. */
    tui_rect hole={0};
    if(!desk) ls_tui_cutout(&hole);
    const int split=hole.h && hole.y<area.y+2 && hole.y+hole.h>area.y+1 ? hole.x+hole.w+1 : 0;
    /* The header: what is on the map and what the marks mean. */
    const uint8_t head = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    /* The button's own rows only: the download and route strips under it
       take their own taps. */
    s_controls_hit = pull || desk || square ? tui_rect_make(0, -1, 0, 0) : tui_rect_make(area.x + area.w - 13, area.y, 13, ls_tui_is_wide() ? 3 : 4);
    const char *gps = s_track ? "TRACK" : !s_receiver_fresh ? "WAIT" : ls_map_following() ? "FOLLOW" : "LIVE";
    int nmesh = s_nmapn;
    for (int i = 0; i < s_npeers; i++) if (s_map_peers[i].has_loc) nmesh++;
    const char *air = adsb_state_replay() ? "AIR REPLAY" : "AIR";
    /* The answer to a key has the header for a moment, not the map. */
    const bool toast = s_toast[0] && now-s_toast_us<4000000;
    if (square) {
        /* One row: what is on the map, then where its middle is; the answer to
           a key has it for a moment. */
        const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        const ls_mapkit *kit = ls_kit();
        const struct { const char *name; int n; uint8_t hue; } COUNT[] = {
            { air, s_air_count, TUI_YELLOW }, { "MESH", nmesh, TUI_MAGENTA }, { "SHIP", s_ais_count, TUI_CYAN },
            { "APRS", s_aprs_count, TUI_GREEN }, { "DRONE", s_map_rid_n, TUI_RED }, { "MARK", ls_marks_count(), TUI_WHITE } };
        char t[48], at[24];
        double clat = 0, clon = 0;
        ls_map_get_center(&clat, &clon);
        const ls_sketch_t *line = ls_sketch_drawing() ? ls_sketch_at(ls_sketch_count() - 1) : NULL;
        if (line) snprintf(at, sizeof at, "%d POINTS  z%d", line->n, ls_map_zoom());
        else snprintf(at, sizeof at, "%.4f,%.4f", clat, clon);
        const int right = area.x + area.w - 1 - (int)strlen(at);
        int x = area.x + 1;
        if (toast) {
            snprintf(t, sizeof t, "%.*s", ls_fit_words(s_toast, area.w - 2), s_toast);
            tui_put_str(sf, area, x, area.y, t, good);
        } else {
            tui_put_str(sf, area, right, area.y, at, ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
            if (line) { tui_put_str(sf, area, x, area.y, "DRAWING", ls_ink_hue(TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK))); x += 8; }
            else if (kit && kit->past()) { tui_put_str(sf, area, x, area.y, "REPLAY", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)); x += 7; }
            else for (unsigned i = 0; i < sizeof COUNT / sizeof *COUNT; i++) {
                if (!COUNT[i].n) continue;
                const int n = snprintf(t, sizeof t, "%s %d", COUNT[i].name, COUNT[i].n);
                if (x + n >= right) break;
                tui_put_str(sf, area, x, area.y, t, ls_ink_hue(TUI_ATTR(COUNT[i].hue | TUI_BRIGHT, TUI_BLACK)));
                x += n + 1;
            }
            snprintf(t, sizeof t, "GPS %s", s_receiver_fresh ? gps : "no fix");
            if (x + (int)strlen(t) < right) tui_put_str(sf, area, x, area.y, t, head);
        }
    } else if (!desk && toast) {
        const uint8_t good = ls_ink(LS_INK_ACCEL, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        const int room = area.w - 15, n = ls_fit_words(s_toast, room);
        const char *rest = s_toast + n;
        char line[64];
        snprintf(line, sizeof line, "%.*s", n, s_toast);
        tui_put_str(sf, area, area.x + 1, area.y, line, good);
        while (*rest == ' ') rest++;
        snprintf(line, sizeof line, "%.*s", ls_fit_words(rest, room), rest);
        if (!ls_tui_is_wide()) tui_put_str(sf, area, area.x + 1, area.y + 1, line, good);
    } else if (!desk) {
        /* What is on the map, each count in the colour of its kind; a kind
           with nothing to show takes no room. */
        const struct { const char *name; int n; uint8_t hue; } HAVE[] = {
            { air, s_air_count, TUI_YELLOW | TUI_BRIGHT }, { "MESH", nmesh, TUI_MAGENTA | TUI_BRIGHT },
            { "SHIP", s_ais_count, TUI_CYAN | TUI_BRIGHT }, { "APRS", s_aprs_count, TUI_GREEN | TUI_BRIGHT },
            { "DRONE", s_map_rid_n, TUI_RED | TUI_BRIGHT }, { "MARK", ls_marks_count(), TUI_WHITE | TUI_BRIGHT },
        };
        char b[24];
        const ls_mapkit *kit = ls_kit();
        const bool past = kit && kit->past();
        int x = area.x + 1;
        const int right = area.x + area.w - 14;
        const bool wide = ls_tui_is_wide();
        for (unsigned i = 0; i < sizeof HAVE / sizeof *HAVE && !past; i++) {
            if (!HAVE[i].n && i > 1) continue;
            const int n = snprintf(b, sizeof b, "%s %d", HAVE[i].name, HAVE[i].n);
            if (x + n > right - (wide ? 12 : 0)) break;
            tui_put_str(sf, area, x, area.y, HAVE[i].name, LS_ATTR_DIM);
            tui_put_str(sf, area, x + (int)strlen(HAVE[i].name) + 1, area.y, b + strlen(HAVE[i].name) + 1, ls_ink_hue(TUI_ATTR(HAVE[i].hue, TUI_BLACK)));
            x += n + 2;
        }
        if (past) tui_put_str(sf, area, area.x + 1, area.y, area.w < 50 ? "REPLAY" : "WHAT WAS HEARD BEFORE", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        snprintf(b, sizeof b, "GPS %s", gps);
        const uint8_t gps_ink = TUI_ATTR(s_receiver_fresh ? TUI_GREEN | TUI_BRIGHT : TUI_YELLOW, TUI_BLACK);
        if (wide) tui_put_str(sf, area, right - (int)strlen(b) - 1, area.y, b, gps_ink);
        else {
            tui_put_str(sf, area, area.x + 1, area.y + 1, b, gps_ink);
            /* How far it is across the glass. */
            double lat = 0, lon = 0;
            ls_map_get_center(&lat, &lon);
            const double far = 40075016.7 * cos(lat * M_PI / 180) * pw / world_px() / (ls_units_imperial() ? LS_GEO_M_PER_MILE : 1000);
            snprintf(b, sizeof b, far < 10 ? "%.1f %s wide" : "%.0f %s wide", far, ls_units_imperial() ? "mi" : "km");
            if (!ls_sketch_drawing()) tui_put_str(sf, area, split ? split : area.x + 13, area.y + 1, b, LS_ATTR_DIM);
            else tui_put_str(sf, area, split ? split : area.x + 13, area.y + 1, ls_sketch_open()->fence ? "DRAWING A FENCE" : "DRAWING A LINE", head);
        }
    }
    if (!desk && !square && !pull) {
        const bool wide = ls_tui_is_wide();
        const char *word = ls_btn_bar_height(1) ? s_controls_hidden ? "SHOW KEYS" : "HIDE KEYS" : s_controls_hidden ? "SHOW BARS" : "FULL MAP";
        const uint8_t face = ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_CYAN));
        tui_fill(sf, tui_rect_make(s_controls_hit.x, area.y, 13, wide ? 1 : 2), ' ', face);
        tui_put_str(sf, area, s_controls_hit.x + (13 - (int)strlen(word)) / 2, area.y, word, face);
    }

    mc_mark(MC_HEAD);
    s_nhits = 0;
    s_ntaken = 0;
    s_ink_claimed = false;
    s_show_rect = tui_rect_make(0,-1,0,0);
    s_near_rect = tui_rect_make(0, -1, 0, 0);
    s_rf_legend = tui_rect_make(0, -1, 0, 0);
    /* No frame, or a frame with nothing in it: the outlines, with the pan
       pad, instead of a notice that leaves nowhere to go. */
    bool noted = false;                 /* the map's top row carries a notice */
    bool outlined = false;              /* outlines and their key: nobody's tiles on the glass */
    bool over = false;                  /* the symbols, names and the picked thing's card go on top */
    const bool opening = outline ? false : cc ? why && !strncmp(why, "opening", 7) : ls_map_render_busy();
    if (!outline && ((!px && !cc_ok) || (why && !ls_map_render_busy())) && map_flat(sf, body, opening)) {
        outlined = true;
        over = !opening;                 /* a place without a map still has what was put or heard there */
        ls_ink_keep(body);               /* the map stays on its own ground in a desk window */
        ls_tui_basemap(NULL,tui_rect_make(0,0,0,0),NULL);
        ls_tui_image(tui_rect_make(0,0,0,0),NULL,0,0,0);
        s_pad_rect = pull || s_controls_hidden ? tui_rect_make(0, -1, 0, 0) : pad_rect_for(body);
        s_card_rect = tui_rect_make(0, -1, 0, 0);
        s_map_cells = body;
        if (s_mf_on) { s_mf_fill = body.w * body.h; mf_shown(sf, body, pw, ph, cc, 0, true, px); }
        draw_zoom(sf, s_pad_rect);
        /* Say it: outlines in place of the map read as the map having changed
           its look, when it is a map that could not be drawn. */
        if (why && !opening && body.w >= 20) {
            noted = true;
            char note[80];
            const bool short_of_memory = cc && ls_carto_map_short();
            /* The way to a map: a tap on the note opens TILES. */
            snprintf(note, sizeof(note), " OUTLINES ONLY: %.*s  TILES >", body.w > 87 ? 60 : body.w > 26 ? body.w - 26 : 0, why);
            if (short_of_memory) room_note(sf, body, body.x + 1, body.y);
            else if (square && sq_no_wifi_module()) {
                /* No way to fetch any here. The outlines are drawn from far
                   out, so the first look is from there. */
                static bool stepped;
                if (!stepped && ls_map_zoom() >= MAP_DETAIL_Z) ls_map_zoom_by(MAP_DETAIL_Z - 1 - ls_map_zoom());
                stepped = true;
            } else if (square && !ls_sketch_drawing() && s_sel == SEL_NONE) {
                /* a thumb's key for the one thing that fixes it */
                const int width=16+(body.w&1);
                s_room_rect = tui_rect_make(body.x+(body.w-width)/2,
                                            body.y+body.h-5-panel_foot(),width,4);
            } else if (!square) {
            tui_put_str(sf, body, body.x + 1, body.y, note, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
            s_room_rect = tui_rect_make(body.x + 1, body.y, (int)strlen(note), 1);
            }
        }
    } else if (!outline && !px && !cc_ok) {
        ls_tui_basemap(NULL,tui_rect_make(0,0,0,0),NULL);
        if(!opening) draw_placeholder(sf, body, why ? why : "the map has not been started");
        if (s_mf_on) mf_shown(sf, body, pw, ph, cc, 0, true, px);
        s_pad_rect = tui_rect_make(0, -1, 0, 0);
        s_card_rect = tui_rect_make(0, -1, 0, 0);
    } else if (why && !ls_map_render_busy()) {
        /* A part drawn frame is not an empty one: while tiles are still
           arriving the picture is worth showing, gaps and all, and "nothing
           here" waits until there is nothing left to arrive. */
        draw_placeholder(sf, body, why);
        if (s_mf_on) mf_shown(sf, body, pw, ph, cc, 0, true, px);
        s_pad_rect = tui_rect_make(0, -1, 0, 0);
        s_card_rect = tui_rect_make(0, -1, 0, 0);
    } else if(outline || !cc || cc_picture() || ls_carto_map_fresh() || cc_moved) {
        over = true;
    } else if (cc && cc_ok) {
        /* The worker was publishing: CartoCore repeated what is on show, the
           last frame with its markers and names. In a desk window it keeps
           the map's own colours too; the scheme's remap of those cells was a
           second look of the map for that frame. Measured like any frame. */
        ls_ink_keep(body);
        s_map_cells = body;
        s_mf_held = true;
        if (s_mf_on) mf_shown(sf, body, pw, ph, cc, 0xE1D00000u ^ ls_carto_map_frame_serial(), false, px);
    }
    if (over) {
        /* cc_moved: the last text frame moved to this view (held_moved) is a
           map the markers and names belong on, not a frame to skip them in. */
        /* In a desk window the map, and the rings, names and symbols over it,
           keep the map's ground: the scheme's face behind them turned every
           ring dot and name into a block of the face over the picture. */
        ls_ink_keep(body);
        s_pad_rect = pull || s_controls_hidden ? tui_rect_make(0, -1, 0, 0) : pad_rect_for(body);
        const int foot = pull ? panel_foot()
                              : square && square_keys() ? 4 : 0;
        tui_rect visible = body;
        visible.h -= foot;
        s_card_rect = card_rect_for(visible);
        const ls_mapkit *kit = ls_kit();
        const mk_ref chosen = sel_ref();
        tui_rect strip = tui_rect_make(0, -1, 0, 0);
        if (kit) {
            tui_rect c;
            kit->bind(&KIT_HOST);
            kit->begin(sf, body, foot, &chosen, s_card_hidden, &c, &strip);
            if (c.h > 0) s_card_rect = c;
            /* the card lies on the notice: what sticks out goes, and so does its tap */
            const tui_rect under = tui_rect_intersect(s_card_rect, s_room_rect);
            if (outlined && s_card_rect.h > 0 && s_room_rect.h > 0 && under.w > 0 && under.h > 0) {
                tui_fill(sf, tui_rect_intersect(body, s_room_rect), ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
                s_room_rect = tui_rect_make(0, -1, 0, 0);
                noted = false;
            }
            const int low = strip.h > 0 ? strip.h : 0;
            if (s_pad_rect.h > 0) {
                s_pad_rect.y -= low;
                if (c.h > 0 && c.x + c.w > s_pad_rect.x && c.y + c.h > s_pad_rect.y) s_pad_rect.y = c.y - s_pad_rect.h;
                /* Little map left: it is worth more than the keys on it. */
                if (s_pad_rect.y + s_pad_rect.h - body.y < (square ? 8 : 14)) s_pad_rect = tui_rect_make(0, -1, 0, 0);
            }
        }
        if (outlined) plates(sf, body, s_card_rect, strip, true);
        const bool past = kit && kit->past();
        if (!outlined) present_ground(sf, body, px, pw, ph, outline);
        int64_t t_under = esp_timer_get_time();
        sub_mark("cells+picture", s_mc_t);
        if(outlined) ;                      /* no picture under them */
        else if(!outline && cc_picture() && s_pic_view && pw == s_pic_w && ph == s_pic_h) {
            double reach[4], vlat, vlon; mf_reach(s_pic_warp, pw, ph, reach); ls_map_get_center(&vlat, &vlon);
            const bool fresh = s_pic_have && s_pic_z == (unsigned)ls_map_zoom() && s_pic_lat == vlat && s_pic_lon == vlon;
            flat_under(sf, body, pw, ph, s_pic_view, s_pic_shown, reach, fresh);
        } else if(!outline && s_view == MAP_VIEW_FIELD && s_field_pixels && s_field_valid && pw == s_field_w && ph == s_field_h) {
            /* A first render still filling in reaches nothing it can vouch for. */
            double reach[4] = { 0, 1, 0, 1 };
            const bool unfinished = ls_map_render_unfinished() > 0;
            if (s_wv_on) mf_reach(s_world_warp, pw, ph, reach);
            if (unfinished) reach[1] = reach[3] = 0;
            flat_under(sf, body, pw, ph, s_wv_on ? s_world_view : s_field_pixels,
                       s_wv_on ? 0x5EED0000u ^ s_wv_shown : s_field_serial ^ 0x80000000u ^ ((uint32_t)s_field_pal << 20),
                       reach, !s_wv_on && !unfinished);
        }
        sub_mark("flat under", t_under); t_under = esp_timer_get_time();
        if (s_mf_on && !outlined)
            mf_shown(sf, body, pw, ph, cc, cc_picture() ? s_pic_shown : cc ? ls_carto_map_frame_serial() ^ (uint32_t)cc_moved << 31
                     : s_wv_on ? 0x5EED0000u ^ s_wv_shown : ls_map_render_serial(), false, px);
        sub_mark("mf shown", t_under);
        mc_mark(MC_PICTURE);
        overlay_reset(body, s_pad_rect, s_card_rect);
        box_take_rect(body,tui_rect_intersect(body,hole));
        /* The SHOW key is glass, but its lettering and border still
           occupy eight cells. Reserve it before any label is placed. */
        s_show_rect = s_controls_hidden && body.w >= 10 && body.h >= 4
            ? tui_rect_make(body.x + body.w - 9,body.y + body.h - 4,8,3)
            : tui_rect_make(0,-1,0,0);
        box_take_rect(body,s_show_rect);
        box_take_rect(body,strip);
        if (outlined) box_take_rect(body,s_room_rect);     /* the way to a map */
        const ls_overlay *cover=ls_active_overlay();
        const ls_weather *weather=cover && cover==ls_wx_layer()?(const ls_weather *)cover:NULL;
        bool weather_ranges=weather && weather->ranges();
        if(cover && cover->active()) {
            static EXT_RAM_BSS_ATTR ls_overlay_frame frame;
            double lat,lon;
            ls_map_get_center(&lat,&lon);
            frame.sf=sf; frame.body=body; frame.pad=s_pad_rect; frame.card=s_card_rect;
            frame.cx=(lon+180.)/360.; frame.cy=merc_y(lat);
            frame.world=world_px(); frame.pw=pw; frame.ph=ph;
            frame.dx=sub_x(); frame.dy=sub_y(); frame.z=ls_map_zoom();
            tui_rect taken[2];
            ls_overlay_paint(&frame,taken);
            box_take_rect(body,taken[0]);box_take_rect(body,taken[1]);
        }

        /* Underneath to on top: rings and coverage, lines and trails, then
           symbols, then every label stepping around every symbol. */
        ls_ink_begin(body);
        ls_ink_protect_symbols();
        ls_ink_set_tint(palette()->tint);
        s_nplaced = 0;
        if(!weather_ranges) rings_canvas(sf, body, pw, ph, false);
        mc_mark(MC_RINGS);
        cover_canvas(pw, ph);
        mc_mark(MC_COVER);
        rf_canvas(body, pw, ph, now);
        mc_mark(MC_RF);
        route_canvas(pw,ph);
        marks_canvas(body, pw, ph, now);
        if (!past) REPORT_TIME(report_canvas(body,pw,ph));
#if CONFIG_LS_DEV_CONSOLE
        if(reports.count) report_parts[1]+=report_draw_us;
#endif
        if (!past) {
            nodes_canvas(body, pw, ph);
            aprs_canvas(body, pw, ph, now);
            ais_canvas(body, pw, ph, now);
            sonde_canvas(body, pw, ph, now);
            drone_canvas(body, pw, ph, now);
        }
        mc_mark(MC_ROUTE_SONDE);
        receiver_canvas(body, pw, ph);
        if (!past) {
            air_canvas(body, pw, ph, now);
            mc_mark(MC_AIR);
            edges_collect(pw, ph);
            edges_canvas(body, pw, ph);
            brackets_canvas();
        }
        if (kit) kit->canvas();
        ls_ink_flush(sf, s_card_rect);
        claim_ink(body);
        mc_mark(MC_INK);

        s_live_history=&s_live_labels;live_labels_begin(false);
        static int names_w, names_h;
        if (body.w != names_w || body.h != names_h) {
            names_w = body.w; names_h = body.h;
            map_sticky_loosen(s_live_history, esp_timer_get_time());
        }
        if (kit) kit->text();
        if (!past) {
            air_text(sf, body, true);
            edges_text(sf, body, pw, ph, true);
        }
        if (s_sel==SEL_NODE && !past) nodes_text(sf,body,pw,ph,true);
        if (s_sel==SEL_MARK || s_sel==SEL_LINE) marks_text(sf,body,pw,ph,true);
        if (s_sel==SEL_REPORT) REPORT_TIME(report_text(sf,body,true,NULL));
        const bool names=!outline && !outlined && cc && layer(L_PLACES) && !layer(L_NOLABEL);
        if(names) prepare_carto_labels(sf,body);
        receiver_text(sf, body, pw, ph);
        if(weather)weather->labels(sf,body,place_label_key,MAP_LABEL_RIGHT);
        if (reports.count && !past) {
            REPORT_TIME(report_text(sf,body,false,weather));
#if CONFIG_LS_DEV_CONSOLE
            if(reports.revision!=report_revision && reports.pin[0].members) {
                report_revision=reports.revision;
                latest_report_ms=(uint32_t)(esp_timer_get_time()/1000)-reports.point[0].received_ms;
                if(!first_report_ms) first_report_ms=latest_report_ms;
            }
            report_parts[2]+=report_draw_us;
            unsigned bin=report_draw_us/25;
            report_cost[bin<80?bin:80]++;
#endif
        }
        if (!past) {
            air_text(sf, body, false);
            nodes_text(sf, body, pw, ph, false);
            aprs_text(sf, body, pw, ph, now);
            ais_text(sf, body, pw, ph, now);
            sonde_text(sf, body, pw, ph, now);
            drone_text(sf, body, pw, ph, now);
        }
        marks_text(sf, body, pw, ph, false);
        if (!past) edges_text(sf, body, pw, ph, false);
        map_sticky_end(s_live_history);
        mc_mark(MC_LIVE);
        if(names) draw_carto_labels(sf,body);
        /* The view could not be drawn and an older picture stands in for it:
           say so, where it used to sit frozen with nothing on the screen. */
        if(cc && cc_ok && !ls_carto_map_fresh() && ls_carto_map_short()) room_note(sf,body,body.x,body.y);
        else if((!cc || outline) && ls_map_buffers_short()) room_note(sf,body,body.x,body.y);
        else if(cc && cc_ok && !ls_carto_map_fresh() && ls_carto_map_failed())
            tui_put_str(sf,body,body.x,body.y," TOO MUCH MAP TO DRAW AT THIS ZOOM: ZOOM IN ",TUI_ATTR(TUI_BLACK,TUI_YELLOW|TUI_BRIGHT));
        /* the text styles have no outline view to fall back on */
        if(cc && !outlined && !cc_picture() && cc_ok && ls_map_zoom()>7) near_chip(sf,body,body.y+body.h-1-foot);
        mc_mark(MC_CLABELS);
        if(!weather_ranges) rings_canvas(sf, body, pw, ph, true);
        if (!outline && !outlined && !cc && layer(L_PLACES) && !layer(L_NOLABEL)) draw_labels(sf, body, sub_x(), sub_y(), s_pad_rect);
        ls_overlay_legends(sf,visible);
        if (s_sel == SEL_REPORT) draw_card(sf, s_card_rect);
        if (outlined) plates(sf, body, s_card_rect, strip, false);
        if (kit) kit->finish();
        s_rf_legend = ls_rfmap_legend(sf, visible, !layer(L_RF_HIDE) && ls_rfmap_has_heat(),
                                      !layer(L_FOX_HIDE) && ls_rfmap_has_fox());

        s_map_cells = body;


        draw_zoom(sf, s_pad_rect);
        mc_mark(MC_TEXT);
    }

    /* The place is reserved before labels are laid out. Paint it once
       when the overlay and any selection card have been resolved. */
    if (square && s_room_rect.h==4) ls_sq_key(sf,s_room_rect,"GET MAPS",NULL,TUI_YELLOW,false);
#ifdef LSSIM_AIR
    if (getenv("LSSIM_LAYOUT") && body.h > panel_foot()) {
        int dx,dy,ox,oy;
        ls_tui_geometry(NULL,NULL,&dx,&dy);
        ls_tui_inset(&ox,&oy);
        printf("layout-live %d,%d,%d,%d\n",ox+body.x*dx,oy+body.y*dy,
               body.w*dx,(body.h-panel_foot())*dy);
    }
#endif
    /* Show progress on the first draw, even before a flat outline is
       ready. A held picture remains unobscured during a pan or resize. */
    if (opening && !cc_ok && !px) ls_map_loading(sf, body, cc_ready);

    /* World tiles: who the map is by, or how many tiles are still coming. */
    if (!outline && !cc && ls_map_world() && body.h > 6 && body.w > 34) {
        ls_map_stats_t ms;
        ls_map_stats(&ms);
        char w[40];
        if (ms.tiles_waiting) snprintf(w, sizeof(w), " GETTING %d TILES ", ms.tiles_waiting);
        else snprintf(w, sizeof(w), "%s", outlined ? "" : LS_MAPTILES_ATTRIBUTION);     /* no tiles of theirs on the glass */
        tui_put_str(sf, body, body.x + body.w - (int)strlen(w), body.y + body.h - 1 - panel_foot(), w, LS_ATTR_DIM);
    }
    s_detail_rect = tui_rect_make(0, -1, 0, 0);
    if (s_detail_missing && !cc && body.h > 6 && body.w >= 30) {
        const char *chip = body.w >= 50 ? " NO DETAILED MAP HERE: WORLD LINES SHOWN  GET IT > " : " NO DETAILED MAP HERE  GET IT > ";
        s_detail_rect = tui_rect_make(body.x, body.y + (noted ? 1 : 0), (int)strlen(chip), 1);
        tui_put_str(sf, body, body.x, s_detail_rect.y, chip, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
    }
    if(!opening || cc_ok || px) centre_reticle(sf,body);
    double lat = 0, lon = 0;
    ls_map_get_center(&lat, &lon);
    const ls_sketch_t *open = ls_sketch_open();
    /* P4 formats doubles in software. The coordinates and counts usually
       survive many desk frames, even with a live receiver underneath. */
    static double note_lat, note_lon;
    static int points = -2, air_count, mesh_count;
    static char line[64];
    const int npt = open ? open->n : -1;
    if (lat != note_lat || lon != note_lon || npt != points) {
        note_lat = lat; note_lon = lon; points = npt;
        if (open) snprintf(s_note, sizeof(s_note), "LINE: %d POINTS  %.2f %s", open->n, ls_sketch_length_m(open) / (ls_units_imperial() ? LS_GEO_M_PER_MILE : 1000), ls_units_imperial() ? "mi" : "km");
        else snprintf(s_note, sizeof(s_note), "%.5f, %.5f", lat, lon);
        line[0] = 0;
    }
    if (desk) {
        int nm = nmesh;
        const int planes = adsb_state_replay() ? -1 - s_air_count : s_air_count;
        if (!line[0] || planes != air_count || nm != mesh_count) {
            air_count = planes; mesh_count = nm;
            snprintf(line, sizeof(line), "%s  %s %d  MESH %d", s_note, air, s_air_count, nm);
        }
        ls_tui_status_set(toast ? s_toast : line, NULL);
    } else ls_tui_status_set(square && !open ? "" : s_note, NULL);   /* the square has the place in its own row */
#ifdef LS_MAP_AUDIT
    s_carto_audit_bad=carto_audit_cells(sf); /* before a word over the map or a modal */
#endif
    s_dl_row = -1;
    if (downloading) {
        /* The percent and the way to TILES are placed first, from the right;
           the name gets what is left. */
        char tail[24], strip[96];
        if (dl_frac >= 0) snprintf(tail, sizeof(tail), "  %d%%  TILES >", (int)(dl_frac * 100.0f + 0.5f));
        else snprintf(tail, sizeof(tail), "  TILES >");
        const int room = area.w - (int)strlen(tail) - 4;
        snprintf(strip, sizeof(strip), "GET %.*s", room > 0 ? room : 0, dl[0]);
        s_dl_row = body.y;
        for (int x = area.x; x < area.x + area.w; x++) tui_put_char(sf, area, x, s_dl_row, ' ', ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
        tui_put_str(sf, area, area.x, s_dl_row, strip, ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
        tui_put_str(sf, area, area.x + area.w - (int)strlen(tail), s_dl_row, tail, ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
    }
    if (guidance) {
        char strip[96];ls_route_guidance(strip,sizeof(strip));
        tui_put_str(sf,area,area.x,area.y+s_header_h-1,strip,
            ls_ink_hue(TUI_ATTR(ls_route_live()->off_route ? TUI_YELLOW|TUI_BRIGHT : TUI_CYAN|TUI_BRIGHT,TUI_BLACK)));
    }
    if (pull) {
        ls_tui_tray_save();
        panel_draw(sf);
    } else if (!desk) {
        ls_btn_t keys[16];
        int n = 0;
        if (!ctl_h) {
            for (int i = 0; i < nq && n < 16; i++)
                if (quick[i].key != 'x') keys[n++] = (ls_btn_t){ .label = quick[i].label, .key = quick[i].key, .on = quick[i].danger };
        }
        if (s_sel == SEL_NONE && !ls_sketch_drawing() && !(ls_kit() && ls_kit()->title())) {
            if (n < 16) keys[n++] = (ls_btn_t){.label = "MAP FILES", .key = 'm'};
            if (ls_tui_is_square() && !s_controls_hidden && n < 16)
                keys[n++] = (ls_btn_t){.label = "FULL MAP", .key = 'x'};
        }
        for (int i = 0; i < n; i++) s_sheet_keys[i] = keys[i].key;
#if LS_HAS_SLIDES
        /* A line being drawn or a thing picked has its keys in sight. */
        if (n && square && square_keys() && !s_controls_hidden) {
            tui_fill(sf, tui_rect_make(area.x, area.y + area.h - 4, area.w, 4), ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
            ls_btn_bar_grid_slot(sf,tui_rect_make(area.x,area.y+area.h-4,area.w,4),keys,n,-1,LS_BTN_SLOT_SCREEN,1,NULL);
        } else
#endif
        ls_btn_bar_raised(sf, tui_rect_make(area.x, area.y, area.w, 0), keys, n, -1);
    }
    if (ctl_h) ls_quick_draw_posture(sf, s_quick_rect, ls_tui_is_wide(), quick, nq);
    /* The tab strip follows the controls (a selection can bring the controls
       back without going through the toggle). */
    ls_tui_screen_set_bare(pull || s_controls_hidden);
    if (s_controls_hidden && body.w >= 10 && body.h >= 4) {
        /* Glass: the map shows through everything but the outline and word. */
        static const char *const CHIP[3] = { "+------+", "| SHOW |", "+------+" };
        const int x = body.x + body.w - 9, y = body.y + body.h - 4;
        const uint8_t at = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
        for (int r = 0; r < 3; r++)
            for (int c = 0; CHIP[r][c]; c++)
                if (CHIP[r][c] != ' ') ls_tui_put_glass(sf, area, x + c, y + r, CHIP[r][c], at);
        s_show_rect = tui_rect_make(x, y, 8, 3);
    }
    mc_mark(MC_TAIL);
    probe_view(cc, cc_ok, px, pw, ph);
    probe_frame(now);
    if (s_mf_on) { uint32_t pic = 0; const int off = mf_pic(cc, &pic); mf_frame(now, cc, pic, off); }
    mc_mark(MC_PROBES);
}

/* Input handlers: one call per key or tap. */
LS_COLD_BEGIN
/* --------------------------------------------------------------- input -- */

static int pan_step(void)
{
    const int px = (s_map_cells.w * sub_x()) / PAN_FRACTION;
    return px > 0 ? px : 32;
}

static void pan(double dx, double dy)
{
    s_delete_armed=false;
    s_track = false;
    s_mf_pan = true;
    /* CartoCore owns its raster scale; ls_map owns only centre and zoom.
       Do not depend on the last draw/preview having set its tile size. */
    const double k=cartocore_view() ? ls_map_tile_px()/256.0 : 1.0;
    ls_map_pan(dx*k, dy*k);
}

static bool wheel_zoom(ls_tk_t k)
{
    if (k!=LS_TK_WHEEL_UP && k!=LS_TK_WHEEL_DOWN) return false;
    int col,row;
    double lat=0,lon=0;
    const bool anchored=ls_tui_pointer_cell(&col,&row) && in_rect(s_map_cells,col,row);
    const double fx=anchored ? (col-s_map_cells.x+0.5)*sub_x() : 0;
    const double fy=anchored ? (row-s_map_cells.y+0.5)*sub_y() : 0;
    if (anchored) frame_ll(fx,fy,s_pw,s_ph,&lat,&lon);
    const int before=ls_map_zoom();
    ls_map_zoom_by(k==LS_TK_WHEEL_UP ? 1 : -1);
    if (anchored && before!=ls_map_zoom()) {
        double x,y;
        frame_px(lat,lon,s_pw,s_ph,&x,&y);
        pan(x-fx,y-fy);
    }
    return true;
}

/* Step through the aircraft with a position, nearest the centre first, and
   go to each one. */
static void cycle_air(int dir)
{
    static EXT_RAM_BSS_ATTR int order[MAP_AIR_CAP];
    static EXT_RAM_BSS_ATTR double dist[MAP_AIR_CAP];
    int m = 0;
    double clat, clon;
    ls_map_get_center(&clat, &clon);
    double rlat = clat, rlon = clon;
    receiver_at(&rlat, &rlon, NULL);
    for (int s = 0; s < MAP_AIR_COUNT; s++) {
        if (!s_air[s].on) continue;
        double b, d;
        ls_geo_bearing_range(rlat, rlon, s_air[s].lat, s_air[s].lon, &b, &d);
        int j = m++;
        while (j > 0 && dist[j - 1] > d) { dist[j] = dist[j - 1]; order[j] = order[j - 1]; j--; }
        dist[j] = d; order[j] = s;
    }
    if (!m) { say(LS_TEXT(t_scr_map_no_aircraft_with_a, "no aircraft with a position")); return; }
    int at = -1;
    for (int k = 0; k < m; k++) if (s_sel == SEL_AIR && adsb_state_key(map_air(order[k])) == s_sel_icao) at = k;
    const int next = at < 0 ? (dir > 0 ? 0 : m - 1) : (at + dir + m) % m;
    const int s = order[next];
    select_air(adsb_state_key(map_air(s)));
    jump_to(s_air[s].lat, s_air[s].lon);
}

/* ENTER: go to what is selected. */
static bool go_selected(void)
{
    if (s_sel == SEL_KIT) {
        double lat, lon;
        if (!sel_where(&lat, &lon)) return false;
        jump_to(lat, lon);
        return true;
    }
    if (s_sel == SEL_AIR) {
        for (int s = 0; s < MAP_AIR_COUNT; s++)
            if (s_air[s].on && adsb_state_key(map_air(s)) == s_sel_icao) { jump_to(s_air[s].lat, s_air[s].lon); return true; }
    } else if (s_sel == SEL_NODE) {
        for (int i = 0; i < s_npeers; i++)
            if (s_map_peers[i].has_loc && !strcmp(s_map_peers[i].id, s_sel_node)) {
                jump_to(s_map_peers[i].lat_e6 / 1e6, s_map_peers[i].lon_e6 / 1e6);
                return true;
            }
    } else if (s_sel == SEL_MARK) {
        const ls_mark_t *m = ls_marks_at(s_sel_index);
        if (m) { jump_to(m->lat, m->lon); return true; }
    } else if (s_sel == SEL_LINE) {
        const ls_sketch_t *l = ls_sketch_at(s_sel_index);
        if (l) { jump_to(l->lat[0], l->lon[0]); return true; }
    }
    return false;
}

static ls_act_status_t a_map_context(const ls_args_t *in,ls_val_t *out)
{
    (void)out;
    const char cmd=in->v[0].s[0];
    const bool confirmed=s_delete_armed;
    s_delete_armed=false;
    const ls_mapkit *kit=ls_kit();
    if(kit) {
        const mk_ref r=sel_ref();
        if(kit->key(cmd,&r)) { ls_tui_invalidate();return LS_ACT_OK; }
    }
    if(cmd=='g') { ls_val_t v;return a_map_track(NULL,&v); }
    if(cmd=='x') { controls_toggle();return LS_ACT_OK; }
    if(cmd=='q') { select_none();return LS_ACT_OK; }
    if(cmd=='z') { go_selected();return LS_ACT_OK; }
    if(cmd=='c') { dm_selected();return LS_ACT_OK; }
    if(cmd=='j' || cmd=='p') {
        int count=ls_marks_count()+ls_sketch_count();
        if(!count) { say(LS_TEXT(t_scr_map_no_items_mark_places, "no items; MARK places one"));return LS_ACT_OK; }
        int at=s_sel==SEL_MARK ? s_sel_index : s_sel==SEL_LINE ? ls_marks_count()+s_sel_index : -1;
        at=at<0 ? 0 : (at+(cmd=='p' ? count-1 : 1))%count;
        select_mark(at<ls_marks_count() ? SEL_MARK : SEL_LINE,
                    at<ls_marks_count() ? at : at-ls_marks_count());
        s_card_hidden=false;layers_set(s_layers|L_MARKS);return LS_ACT_OK;
    }
    if(s_sel!=SEL_MARK && s_sel!=SEL_LINE) return LS_ACT_UNAVAILABLE;
    s_edit_kind=s_sel;s_edit_index=s_sel_index;
    if(cmd=='v') {
        if(!confirmed) s_delete_armed=true;
        else {
            if(s_sel==SEL_MARK) ls_marks_delete(s_sel_index);else ls_sketch_delete(s_sel_index);
            select_none();save_or_say();
        }
    } else if(cmd=='e') {
        const char *name=s_sel==SEL_MARK ? ls_marks_at(s_sel_index)->name : ls_sketch_at(s_sel_index)->name;
        ls_keyboard_open("RENAME",name,LS_MARK_NAME-1,rename_done);
    } else if(cmd=='m' && s_sel==SEL_MARK) {
        double lat,lon;ls_map_get_center(&lat,&lon);
        if(ls_marks_move(s_sel_index,lat,lon)) save_or_say();
    } else if(cmd=='w') {
        if(ls_marks_accept(s_sel==SEL_LINE,s_sel_index)) save_or_say();
    } else if(cmd=='s') send_selected();
    ls_tui_invalidate();return LS_ACT_OK;
}

static bool key(ls_tk_t k, char ch)
{
    if(k==LS_TK_CHAR && ch=='Z' && !ls_sketch_drawing()) { draw_fence(); return true; }
    if (k == LS_TK_CHAR && ch == '+') ch = '=';     /* the glass says + */
    if(ls_place_search_active())return ls_place_search_key(k,ch);
    if (wheel_zoom(k)) return true;
    if (panel.enabled) {
        if (k == LS_TK_MENU || (k == LS_TK_ENTER && panel.focus < 0)) {
            if (panel.list) ls_picker_close();
            panel_set(!panel.open);
            return true;
        }
        if (panel.open) {
            if (k == LS_TK_ESC) { panel_set(false);return true; }
            if (k == LS_TK_ENTER) { panel_press(panel.focus);return true; }
            if (k == LS_TK_LEFT || k == LS_TK_RIGHT || k == LS_TK_UP || k == LS_TK_DOWN) {
                int step=k==LS_TK_LEFT?-1:k==LS_TK_RIGHT?1:k==LS_TK_UP?-panel.grid.cols:panel.grid.cols;
                panel.focus=panel.focus<0?0:(panel.focus+step+PANEL_COUNT)%PANEL_COUNT;
                panel.page=panel.focus/(panel.grid.cols*panel.grid.rows);
                return true;
            }
        }
    }
    if (k == LS_TK_CHAR && (ch == 'x' || ch == 'X')) {
        if(panel.enabled) {
            if(panel.list) ls_picker_close();
            panel_set(!panel.open);
        }
        else controls_toggle();
        return true;
    }
    s_opt_at = -1;
    int nq = 0;
    const ls_quick_t *quick = quick_table(&nq);
    if (k == LS_TK_CHAR && ls_quick_key(ch, quick, nq, ls_quick_grant_builtin(), NULL))
        return true;

    if(!ls_sketch_drawing() && k==LS_TK_CHAR &&
       ls_quick_key(ch,QUICK,N_QUICK,ls_quick_grant_builtin(),NULL)) return true;
    if (ls_sketch_drawing()) {
        ls_val_t out;
        if (k == LS_TK_ENTER) { a_map_draw_add(NULL, &out); return true; }
        if (k == LS_TK_ESC) { a_map_draw_cancel(NULL, &out); return true; }
    }

    if(k==LS_TK_CHAR && (ch=='j' || ch=='J')) {
        const ls_mark_t *m=s_sel==SEL_MARK ? ls_marks_at(s_sel_index) : NULL;
        int i=ls_marks_next(m ? m->id : 0);
        if(i<0) say(LS_TEXT(t_scr_map_no_markers_k_places, "no markers; K places one"));
        else { select_mark(SEL_MARK,i);s_card_hidden=false;layers_set(s_layers|L_MARKS); }
        return true;
    }
    if(k==LS_TK_CHAR && (ch=='b' || ch=='B')) {
        int at=-1;
        for(int i=0;i<s_npeers;i++) if(s_sel==SEL_NODE && !strcmp(s_sel_node,s_map_peers[i].id)) at=i;
        for(int k=1;k<=s_npeers;k++) {
            int i=(at+k)%s_npeers;if(!s_map_peers[i].has_loc) continue;
            select_node(s_map_peers[i].id);jump_to(s_map_peers[i].lat_e6/1e6,s_map_peers[i].lon_e6/1e6);
            layers_set(s_layers|L_MESH);s_card_hidden=false;return true;
        }
        say(LS_TEXT(t_scr_map_no_mesh_peers_advertising, "no mesh peers advertising a location"));return true;
    }
    if(k==LS_TK_CHAR && (ch=='c' || ch=='C')) { dm_selected();return true; }
    if (k == LS_TK_CHAR && (ch == 'n'  || ch == 'N')) {
        layers_set(s_layers ^ L_MESH);
        say(layer(L_MESH) ? "mesh nodes shown" : "mesh nodes hidden");
        return true;
    }
    if (k == LS_TK_CHAR && (ch == 't' || ch == 'T')) {
        layers_set(s_layers ^ L_TRAILS);
        say(layer(L_TRAILS) ? "trails shown" : "trails hidden");
        return true;
    }
    if (k == LS_TK_CHAR && (ch == 'r' || ch == 'R')) {
        layers_set(s_layers ^ L_RINGS);
        say(layer(L_RINGS) ? "range rings shown" : "range rings hidden");
        return true;
    }
    if (k == LS_TK_CHAR && (ch == 'i' || ch == 'I')) { s_card_hidden = !s_card_hidden; return true; }
    if (k == LS_TK_CHAR && (ch == 'e' || ch == 'E')) { open_edit(); return true; }
    if (k == LS_TK_CHAR && (ch == 'm' || ch == 'M')) { ls_val_t out; a_map_files(NULL, &out); return true; }
    if (k == LS_TK_CHAR && (ch == 'v' || ch == 'V')) {
        ls_val_t out;
        a_map_view(NULL, &out);
        return true;
    }
    if (k == LS_TK_TAB || (k == LS_TK_CHAR && ch == ']')) { cycle_air(+1); return true; }
    if (k == LS_TK_CHAR && ch == '[') { cycle_air(-1); return true; }
    if (k == LS_TK_ENTER) return go_selected();
    if (k == LS_TK_CHAR && ls_kit()) {
        const mk_ref r = sel_ref();
        if (ls_kit()->key(ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch, &r)) return true;
    }
    if (k == LS_TK_ESC && ls_kit()) {
        const mk_ref r = sel_ref();
        if (ls_kit()->title() && ls_kit()->key('q', &r)) return true;
    }
    switch (k) {
    case LS_TK_LEFT:  pan(-pan_step(), 0); return true;
    case LS_TK_RIGHT: pan( pan_step(), 0); return true;
    case LS_TK_UP:    pan(0, -pan_step()); return true;
    case LS_TK_DOWN:  pan(0,  pan_step()); return true;
    default: return false;
    }
}

/* The nearest thing drawn within reach of a tap, or -1. */
static int nearest_hit(int col, int row)
{
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw < 1) cw = 10;
    if (ch < 1) ch = 17;
    int best = -1;
    long best_d = 0;
    /* About a fingertip: the symbol drawn round the hit cell and a little
       air. Six cells across swallowed most of the map, so a tap meant to
       recentre selected whatever was nearby. A tap on a label or a shape is
       distance zero and always wins. */
    const long reach = (long)(7 * cw / 2) * (long)(7 * cw / 2);
    for (int i = 0; i < s_nhits; i++) {
        const hit_t *h = &s_hits[i];
        const long gx = col < h->x ? h->x - col : col > h->x1 ? col - h->x1 : 0;
        const long gy = row < h->y ? h->y - row : row > h->y1 ? row - h->y1 : 0;
        const long dx = gx * cw, dy = gy * ch;
        const long d = dx * dx + dy * dy;
        if (d > reach) continue;
        if (best < 0 || d < best_d) { best = i; best_d = d; }
    }
    return best;
}

static bool hit_is_selected(const hit_t *h)
{
    mk_ref r;
    if (h->kind & HIT_KIT) return s_sel == SEL_KIT && hit_ref(h, &r) && r.kind == s_sel_ref.kind && r.sub == s_sel_ref.sub && r.id == s_sel_ref.id;
    switch (h->kind & 0x7F) {
    case HIT_AIR:  return s_sel == SEL_AIR && s_sel_icao == h->id;
    case HIT_NODE: return s_sel == SEL_NODE && (int)h->id < s_npeers && !strcmp(s_map_peers[h->id].id, s_sel_node);
    case HIT_MARK: return s_sel == SEL_MARK && s_sel_index == (int)h->id;
    case HIT_LINE: return s_sel == SEL_LINE && s_sel_index == (int)h->id;
    default: return false;
    }
}

static void select_report(int i)
{
    select_mark(SEL_REPORT,i);
    s_card_hidden=false;
    selected_report=reports.point[i].sample.reporter;
    selected_source=reports.point[i].sample.source;
}

static void select_hit(const hit_t *h)
{
    s_card_hidden = false;
    mk_ref r;
    if (h->kind & HIT_KIT) { if (hit_ref(h, &r)) select_ref(&r); return; }
    switch (h->kind & 0x7F) {
    case HIT_REPORT: {
        int i=h->id;
        if(s_sel==SEL_REPORT) {
            int j=i;
            do {
                if(j==s_sel_index) { i=reports.pin[j].next; break; }
                j=reports.pin[j].next;
            } while(j!=i);
        }
        select_report(i);
        break;
    }
    case HIT_AIR:  select_air(h->id); break;
    case HIT_NODE: if ((int)h->id < s_npeers) select_node(s_map_peers[h->id].id); break;
    case HIT_MARK: select_mark(SEL_MARK, (int)h->id); break;
    case HIT_LINE: select_mark(SEL_LINE, (int)h->id); break;
    default: break;
    }
}

/* A tap on something selects it, a second tap goes to it, a tap on an edge
   arrow goes straight there, and a tap on bare map recentres on that spot -
   or, while drawing, adds it to the line. */
static bool touch(int col, int row)
{
    if(ls_place_search_active())return ls_place_search_touch(col,row);
    if(pinching) return true;
    if (s_dragging) { drag_pan(); s_dragging = false; return true; }
    if (panel.enabled && !panel.list) {
        int cw,ch;
        ls_tui_geometry(NULL,NULL,&cw,&ch);
        int x=col*cw+cw/2,y=row*ch+ch/2,x0=x,y0=y;
        ls_tui_touch_tap_px(&x0,&y0,&x,&y);
        int center=(panel.area.x+panel.area.w/2)*cw,top=panel_top()*ch;
        bool start=ls_pull_handle(x0,y0,center,12*cw,top,ch);
        bool end=ls_pull_handle(x,y,center,12*cw,top,ch);
        if (start || end) {
            if (start && end) panel_set(!panel.open);
            return true;
        }
        if (panel.open && (row<panel_top()+1+panel.grid.head ||
                           y>=(panel.area.y+panel.area.h)*ch-8)) {
            panel_set(false);
            return true;
        }
        if (row>=panel_top()) {
            const int size=panel.grid.cols*panel.grid.rows, first=panel.page*size;
            if (panel.open && !panel.moving) {
                for (int i=first;i<PANEL_COUNT && i<first+size;i++) {
                    int split;
                    tui_rect r=panel_box(i,&split);
                    if (ls_tray_face_hit(r,split,x0,y0,cw,ch) &&
                        ls_tray_face_hit(r,split,x,y,cw,ch)) {
                        panel_press(i);
                        break;
                    }
                }
            }
            return true;
        }
    }
    if (panel.enabled && row>=panel_top()) return true;
    if (row >= LS_DECK_ROW || (!panel.enabled && ls_tui_is_square() && square_keys() && ls_btn_hit(col, row) >= 0)) {
        const int i = ls_btn_hit(col, row);
        return i >= 0 && i < (int)sizeof(s_sheet_keys) && key(LS_TK_CHAR, s_sheet_keys[i]);
    }
    /* Before the keys' own key, whose reach goes below what is drawn of it. */
    if (s_room_rect.h > 0 && in_rect(s_room_rect, col, row)) {
        if (cartocore_view() ? ls_carto_map_short() : ls_map_buffers_short()) make_room(true);
        else open_app("tiles");
        return true;
    }
    if (in_rect(s_controls_hit, col, row) || in_rect(s_show_rect, col, row)) return key(LS_TK_CHAR, 'x');
    if (in_rect(s_detail_rect, col, row)) { open_app("tiles"); return true; }
    if (in_rect(s_near_rect, col, row)) {
        jump_to(s_near_lat, s_near_lon);
        if (ls_map_zoom() > 8) ls_map_zoom_by(8 - (int)ls_map_zoom());
        return true;
    }
    if (s_dl_row >= 0 && row == s_dl_row) {
        const ls_app_t *t = ls_app_by_id("tiles");
        if (t) ls_tui_screen_show(ls_tui_screen_index_of(t->screen));
        return true;
    }
    if (s_rf_legend.h > 0 && in_rect(s_rf_legend, col, row)) { ls_rfmap_pick(); return true; }
    if (panel.enabled && !in_rect(s_map_cells,col,row)) return true;
    if (!panel.enabled && s_map_cells.h > 0 && row >= s_map_cells.y - s_header_h && row < s_map_cells.y &&
        col >= s_map_cells.x && col < s_map_cells.x + 24) {
        ls_val_t out;
        a_map_layers(NULL, &out);
        return true;
    }
    int nq = 0;
    const ls_quick_t *quick = quick_table(&nq);
    if (s_quick_rect.h > 0 && row >= s_quick_rect.y &&
        row < s_quick_rect.y + s_quick_rect.h &&
        ls_quick_touch(col, row, quick, nq, ls_quick_grant_builtin(), NULL))
        return true;

    if (in_rect(s_pad_rect, col, row)) {
        ls_map_zoom_by(zoom_in_at(col, row) ? 1 : -1);
        return true;
    }
    /* The card: tapping it edits a marker or line, shows the next of several
       reports in one place, and goes to anything else. */
    if (in_rect(s_card_rect, col, row)) {
        if (s_sel == SEL_MARK || s_sel == SEL_LINE) open_edit();
        else if (s_sel == SEL_REPORT && reports.pin[s_sel_index].next != s_sel_index) select_report(reports.pin[s_sel_index].next);
        else if (!(ls_kit() && ls_kit()->title())) go_selected();
        return true;
    }

    if (!in_rect(s_map_cells, col, row)) return false;

    s_delete_armed=false;
    const double fx = (col - s_map_cells.x + 0.5) * sub_x();
    const double fy = (row - s_map_cells.y + 0.5) * sub_y();
    if (ls_sketch_drawing()) {
        double lat, lon;
        frame_ll(fx, fy, s_pw, s_ph, &lat, &lon);
        if (!ls_sketch_add_point(lat, lon)) say(LS_TEXT(t_scr_map_no_room_for_another, "no room for another point"));
        return true;
    }

    const int h = nearest_hit(col, row);
    const ls_mapkit *kit = ls_kit();
    if (kit) {
        mk_ref spot = { .kind = MK_PLACE }, r = sel_ref();
        const mk_ref was = r;
        kit_place(col, row, &spot.lat, &spot.lon);
        if (h >= 0) { mk_ref on; if (hit_ref(&s_hits[h], &on)) spot = on; }
        if (kit->tap(col, row, &spot, &r)) {
            if (memcmp(&was, &r, sizeof r)) select_ref(&r);
            return true;
        }
    }
    if (h >= 0) {
        const hit_t *hit = &s_hits[h];
        if (hit->kind & HIT_EDGE) {
            select_hit(hit);
            jump_to(hit->lat, hit->lon);
        } else if (hit_is_selected(hit)) {
            jump_to(hit->lat, hit->lon);
        } else {
            select_hit(hit);
        }
        return true;
    }

    if(ls_overlay_tap(col,row)) {
        const ls_overlay *o = ls_wx_layer();
        mk_ref r = { .kind = MK_WX };
        if (kit && o && (r.id = ((const ls_weather *)o)->picked(&r.lat, &r.lon))) select_ref(&r);
        return true;
    }
    if (kit) {
        /* A bare spot: what is known of it. The same spot again goes there. */
        mk_ref r = { .kind = MK_PLACE };
        kit_place(col, row, &r.lat, &r.lon);
        int px, py;
        if (s_sel == SEL_KIT && s_sel_ref.kind == MK_PLACE && map_cell_of(s_sel_ref.lat, s_sel_ref.lon, s_map_cells, s_pw, s_ph, &px, &py) &&
            abs(px - (col - s_map_cells.x)) <= 3 && abs(py - (row - s_map_cells.y)) <= 2) jump_to(s_sel_ref.lat, s_sel_ref.lon);
        else select_ref(&r);
        return true;
    }
    const int dx = (col - s_map_cells.x - s_map_cells.w / 2) * sub_x();
    const int dy = (row - s_map_cells.y - s_map_cells.h / 2) * sub_y();
    pan(dx, dy);
    return true;
}

/* Called by the map.reload action, which is how the console and a card app
   reach the same rescan the button does. */
const char *ls_scr_map_reload(void) { rescan(); return s_file_error; }

LS_COLD_END

const ls_tui_screen_t ls_scr_map = {
    .name = "MAP",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .wheel = true,
};
