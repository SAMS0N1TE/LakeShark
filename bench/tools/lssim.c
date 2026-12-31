#include "ls_lap.h"
#include "ls_input_ev.h"
#include "ls_map_share_ui.h"
#include "apps/example_app.h"
#include "ls_sweep_ui.h"
#include "ls_meters.h"
extern const ls_tui_screen_t ls_scr_meters;
#include "ls_sweep_app.h"
#include "ls_rid_ui.h"
#include "ls_rid.h"
#include "ls_splash.h"
#include "ls_tui_ui.h"
#include "ls_rec_replay.h"
#include "ls_calls.h"
#include "call_archive.h"
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#define _mkdir(p) mkdir((p), 0755)
#endif
#include "ls_tui_density.h"
#include "ls_i18n.h"
/* The panel, on this machine. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <dirent.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ls_shim_time_live: see below. */
#include "esp_timer.h"
#include "ls_vitals.h"

#include "ls_tui.h"
#include "ls_tui_idle.h"
#include "ls_tui_touch.h"
#include "ls_touch.h"
#include "esp_heap_caps.h"
#include "ls_slide_ui.h"
#include "ls_slide_big.h"
#include "ls_tui_screen.h"
#include "ls_gauge.h"
#include "ls_gauge_soc.h"
#include "ls_lock.h"
#include "ls_vt.h"
#include "ls_box.h"
#include "desk/ls_desk.h"
#include "ble_hid.h"

/* Feed a keyboard advertisement into the production desktop view. */
size_t hid_list_desktop_devices(hid_device_t *out, size_t capacity)
{
    const char *name = getenv("LSSIM_HID_KEYBOARD");
    const char *mouse = getenv("LSSIM_HID_MOUSE");
    size_t n = 0;
    if (name && n < capacity) {
        out[n] = (hid_device_t){.id = 1, .appearance = 0x03c1, .connectable = true, .rssi = -62};
        snprintf(out[n].name, sizeof(out[n].name), "%s", name);
        n++;
    }
    if (mouse && n < capacity) {
        out[n] = (hid_device_t){.id = 2, .appearance = 0x03c2, .connectable = true, .rssi = -74};
        snprintf(out[n].name, sizeof(out[n].name), "%s", mouse);
        n++;
    }
    return n;
}

bool ls_rterm_phone_url(char *url, size_t cap)
{
    if (!getenv("LSSIM_PHONE_QR")) return false;
    snprintf(url, cap, "http://192.168.4.1:8081/?pad=1");
    return true;
}

/* LSSIM_BT_OFF=1: a board with Bluetooth whose switch in RADIOS is off. */
int dk_sys_bt(int *connected)
{
    if (connected) *connected = 0;
    return getenv("LSSIM_BT_OFF") ? 0 : -1;
}

/* An injected display event exercises the same desktop drawing code as the board. */
uint32_t hid_pairing_passkey(uint32_t *passkey)
{
    const char *sample = getenv("LSSIM_HID_PASSKEY");
    if (!sample || strlen(sample) != 6 || strspn(sample, "0123456789") != 6) return 0;
    *passkey = (uint32_t)strtoul(sample, NULL, 10);
    return 1;
}

#include "ls_app.h"
#include "ls_app_docs.h"
#include "ls_notify.h"
#include "ls_route_live.h"
#include "ls_icons.h"
#include "ls_theme.h"
#include "ls_value.h"
#include "ls_action.h"
#include "ls_panel.h"
#include "ls_waterfall.h"
#include "ls_wf_source.h"
#include "lssim_wf_tone.h"
#include "lr_iq_spectrum.h"
#include "ls_map.h"
#include "settings.h"
#include "ls_map_marks.h"
#include "ls_extnodes.h"
#include "ls_nodes.h"
#include "ls_inbox.h"
#include "ls_inbox_mesh.h"
#include "bridge/ls_bridge_run.h"
#include <math.h>
#include "ls_notes.h"
#include "lssim_exp_air.h"
#include "ls_experiments.h"
#include "apps/adsb/adsb_state.h"
#include "apps/adsb/uat_stream.h"
#include "apps/adsb/uat_weather.h"
#include "apps/fm/fm_state.h"
#include "../../components/apps/tui/ls_falls_range.h"
#include "apps/p25/p25_state.h"
#include "ls_radio_select.h"
#include "apps/acars/acars_app.h"
#include "apps/fm/same_store.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/ais_store.h"
#include "dmr_watch.h"
#include "scan_channels.h"
#include "scan_engine.h"
#include "dmr_gen.h"
#include "ls_level.h"
#include "ls_tmach.h"
#include "ls_decoded.h"

/* ---------------------------------------------------------- the panel -- */

/* The real one. Landscape is the blitter's transpose of this, not a second
   buffer, exactly as on the board. */
/* Read TFT geometry from the firmware variant. The default remains AMOLED. */
#define CONFIG_LS_TDP4_PANEL_HI8561 1
#include "variants/t_display_p4.h"
#undef CONFIG_LS_TDP4_PANEL_HI8561

static int NATIVE_W = 568, NATIVE_H = 1232, CORNER_R = 72;
static bool s_tft;
/* --tab5: M5Stack Tab5 720x1280, landscape; -p for portrait. */
static bool s_tab5;
/* --corep4x: M5Stack CoreP4X 480x480. */
static bool s_corep4x;
extern bool lssim_rsel_m5;
/* LSSIM_CLIPPED=1: every string that ran out of its box or off the grid. */
void __real_tui_put_str(tui_surface *sf, tui_rect clip, int x, int y, const char *str, uint8_t attr);
void __wrap_tui_put_str(tui_surface *sf, tui_rect clip, int x, int y, const char *str, uint8_t attr)
{
    static int on = -1;
    if (on < 0) on = getenv("LSSIM_CLIPPED") != NULL;
    if (on && str && y >= clip.y && y < clip.y + clip.h) {
        int len = (int)strlen(str);
        while (len && str[len - 1] == ' ') len--;
        int cols, rows, cw, ch;
        ls_tui_geometry(&cols, &rows, &cw, &ch);
        const int end = clip.x + clip.w < cols ? clip.x + clip.w : cols, from = clip.x > 0 ? clip.x : 0;
        if (len && x < end && (x + len > end || x < from))
            fprintf(stderr, "clipped %d of %d at %d,%d: %s\n", x + len > end ? x + len - end : from - x, len, x, y, str);
    }
    __real_tui_put_str(sf, clip, x, y, str, attr);
}

static bool s_slide_held;      /* a finger rests half way: no more frames */
static int s_finger_x, s_finger_y;
static bool s_finger_down;
static bool finger_sample(int *x, int *y, bool *down)
{
    *x = s_finger_x;
    *y = s_finger_y;
    *down = s_finger_down;
    return true;
}
static int s_slide_steps;      /* `=N: the next slide a frame starts is caught after N moves */
static uint16_t g_fb[384 * 15 * 112 * 26];     /* the biggest LSSIM_GRID, 384x112; the T-Display is 568 x 1232 */

bool ls_panel_fb(ls_panel_fb_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->pixels = g_fb;
    out->width = NATIVE_W;
    out->height = NATIVE_H;
    return true;
}
static unsigned s_panel_sample;

/* Capture what a panel transfer would publish, including transfers before
   the router returns. A bitmap taken at end of draw cannot see those. */
static void panel_trace(const uint16_t *pixels, int y0, int y1)
{
    static FILE *trace;
    static bool asked;
    if (!asked) {
        asked=true;
        const char *path=getenv("LSSIM_PANEL_TRACE");
        if (path) trace=fopen(path,"wb");
    }
    if (!trace || y1<=y0 || y0<0 || y1>NATIVE_H) return;
    const uint32_t record[]={s_panel_sample,NATIVE_W,NATIVE_H,y0,y1};
    fwrite(record,sizeof(record),1,trace);
    fwrite(pixels+(size_t)y0*NATIVE_W,sizeof(*pixels),(size_t)(y1-y0)*NATIVE_W,trace);
}

void ls_panel_fb_present(void) { panel_trace(g_fb,0,NATIVE_H); }
void ls_panel_fb_present_rows(int y0, int y1) { panel_trace(g_fb,y0,y1); }
#if defined(LS_SWIPE_TRIAL)
/* The board has two frames and scans the one it was last shown. */
static uint16_t g_spare[568 * 1232];
static const uint16_t *s_scan = g_fb;
uint16_t *ls_panel_fb_spare(void) { return (size_t)NATIVE_W * NATIVE_H <= sizeof(g_spare) / 2 ? g_spare : NULL; }
void ls_panel_fb_show(int which)
{
    s_scan=which?g_fb:g_spare;
    panel_trace(s_scan,0,NATIVE_H);
}
#else
#define s_scan g_fb
#endif

/* ------------------------------------------------------------ writing -- */

static void put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static bool off_glass(int x, int y)
{
    const int r = CORNER_R;
    int cx, cy;
    if (x < r && y < r)                       { cx = r; cy = r; }
    else if (x >= NATIVE_W - r && y < r)      { cx = NATIVE_W - r - 1; cy = r; }
    else if (x < r && y >= NATIVE_H - r)      { cx = r; cy = NATIVE_H - r - 1; }
    else if (x >= NATIVE_W - r && y >= NATIVE_H - r)
                                              { cx = NATIVE_W - r - 1; cy = NATIVE_H - r - 1; }
    else return false;

    const int dx = x - cx, dy = y - cy;
    return (dx * dx + dy * dy) > (r * r);
}

static void capture_frame(void);
static int write_bmp(const char *path)
{
    const int w = NATIVE_W, h = NATIVE_H;
    const int stride = w * 3 + ((4 - (w * 3 & 3)) & 3);
    const uint32_t data = (uint32_t)stride * (uint32_t)h;

    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    put_u32(hdr + 2, 54u + data);
    put_u32(hdr + 10, 54);
    put_u32(hdr + 14, 40);
    put_u32(hdr + 18, (uint32_t)w);
    put_u32(hdr + 22, (uint32_t)h);
    put_u16(hdr + 26, 1);
    put_u16(hdr + 28, 24);
    put_u32(hdr + 34, data);
    fwrite(hdr, 1, 54, f);

    uint8_t *row = calloc(1, (size_t)stride);
    if (!row) { fclose(f); return -1; }

    /* BMP rows run bottom to top. */
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint8_t r, g, b;
            const int dx = x - LS_PANEL_CUTOUT_CX, dy = y - LS_PANEL_CUTOUT_CY;
            const int rr = LS_PANEL_CUTOUT_R * LS_PANEL_CUTOUT_R;
            if (s_tft && dx * dx + dy * dy <= rr) {
                /* Black, with a grey rim so the hole shows on black too. */
                r = g = b = dx * dx + dy * dy > rr - 2 * LS_PANEL_CUTOUT_R ? 110 : 0;
            } else if (off_glass(x, y)) {
                /* Bright magenta, which nothing in any theme draws. It was
                   dim at first and that was useless: on an image whose
                   background is black, a dark corner is exactly what an
                   unlit corner looks like, and telling those two apart is
                   the reason the mask is here. */
                r = 200; g = 0; b = 160;
            } else {
                const uint16_t p = s_scan[(size_t)y * w + x];
                r = (uint8_t)(((p >> 11) & 0x1F) * 255 / 31);
                g = (uint8_t)(((p >> 5) & 0x3F) * 255 / 63);
                b = (uint8_t)((p & 0x1F) * 255 / 31);
            }
            row[x * 3 + 0] = b;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
        fwrite(row, 1, (size_t)stride, f);
    }
    free(row);
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------- the grid -- */

static FILE *s_i18n_misses;
static void i18n_miss(const char *en)
{
    fputs(en, s_i18n_misses);
    fputc(0, s_i18n_misses);
}

/* LSSIM_LEVELS=1: what a finger can hit of every level on the last frame, in
   micrometres of the emulated glass, one line a part:
   LEVEL <name>;<down|up|bar>;x;y;w;h */
static int s_glass_dpi = 331;
static struct { char name[24]; tui_rect r[3]; bool px; } s_levels_seen[24];
static int s_levels_n;
static void level_seen(const char *name, tui_rect down, tui_rect up, tui_rect bar, bool px)
{
    if (s_levels_n >= 24) return;
    snprintf(s_levels_seen[s_levels_n].name, sizeof(s_levels_seen[0].name), "%s", name ? name : "?");
    s_levels_seen[s_levels_n].r[0] = down;
    s_levels_seen[s_levels_n].r[1] = up;
    s_levels_seen[s_levels_n].r[2] = bar;
    s_levels_seen[s_levels_n++].px = px;
}
static void dump_levels(FILE *f)
{
    static const char *const PART[3] = { "down", "up", "bar" };
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    /* The drop-down lays its parts out when it opens, a page every frame. */
    if (!s_levels_n || !s_levels_seen[s_levels_n - 1].px) {
        s_levels_n = 0;
        ls_tui_router_draw(ls_tui_surface());
    }
    const bool px = s_levels_n && s_levels_seen[s_levels_n - 1].px;
    for (int i = 0; i < s_levels_n; i++) {
        bool again = s_levels_seen[i].px != px;
        for (int k = i + 1; k < s_levels_n; k++) again |= !strcmp(s_levels_seen[k].name, s_levels_seen[i].name) && px;
        if (again) continue;
        const int w = px ? 1 : cw, h = px ? 1 : ch;
        for (int p = 0; p < 3; p++) {
            const tui_rect r = s_levels_seen[i].r[p];
            if (r.w < 1 || r.h < 1) continue;
            fprintf(f, "LEVEL %s;%s;%d;%d;%d;%d\n", s_levels_seen[i].name, PART[p], r.x * w * 25400 / s_glass_dpi,
                    r.y * h * 25400 / s_glass_dpi, r.w * w * 25400 / s_glass_dpi, r.h * h * 25400 / s_glass_dpi);
        }
    }
}

static void dump_grid(FILE *f)
{
    const tui_surface *sf = ls_tui_surface();
    if (!sf) return;

    fprintf(f, "    ");
    for (int x = 0; x < sf->w; x++) fprintf(f, "%d", (x / 10) % 10);
    fprintf(f, "\n    ");
    for (int x = 0; x < sf->w; x++) fprintf(f, "%d", x % 10);
    fprintf(f, "\n");

    for (int y = 0; y < sf->h; y++) {
        fprintf(f, "%3d ", y);
        for (int x = 0; x < sf->w; x++) {
            const int16_t cp=ls_tui_caption_byte(sf->back[y*sf->w+x].ch);
            const char c=cp>=0x2800 && cp<=0x28ff ? '#' : cp>=0x2000 && ls_box_is(cp) ? ls_box_ascii(cp) : (char)cp;
            /* The shade and block characters are outside ASCII and print as
               mojibake; they are the ones a layout question is usually
               about, so they get names a reader can count. */
            unsigned char u = (unsigned char)c;
            /* A Cyrillic letter (tui_cyr.h) as its UTF-8, one column. */
            const uint32_t cy = tui_cyr_slot_codepoint(tui_cyr_slot(cp));
            if (cy) { fputc(0xC0 | (int)(cy >> 6), f); fputc(0x80 | (int)(cy & 0x3F), f); }
            else if (u == (unsigned char)LS_TUI_SHADE_25)  fputc('.', f);
            else if (u == (unsigned char)LS_TUI_SHADE_50)  fputc(':', f);
            else if (u == (unsigned char)LS_TUI_SHADE_75)  fputc('*', f);
            else if (u == (unsigned char)LS_TUI_SHADE_FULL) fputc('#', f);
            else if (u < 32 || u > 126)                    fputc('?', f);
            else                                           fputc(c, f);
        }
        fprintf(f, "\n");
    }
}

/* ------------------------------------------------------------ the apps -- */

extern const ls_tui_screen_t ls_scr_home, ls_scr_p25, ls_scr_fm, ls_scr_adsb,
                             ls_scr_rec, ls_scr_diag, ls_scr_settings,
                             ls_scr_gps, ls_scr_map, ls_scr_falls,
                             ls_scr_mesh, ls_scr_radios, ls_scr_labs, ls_scr_lorasniff, ls_scr_zigbee, ls_scr_dect, ls_scr_subghz, ls_scr_mixrf, ls_scr_upins,
                             ls_scr_notes, ls_scr_compass, ls_scr_music, ls_scr_experiments,
                             ls_scr_terminal, ls_scr_update, ls_scr_packs, ls_scr_tiles, ls_scr_rfsurvey, ls_scr_fox,
                             ls_scr_store, ls_scr_files, ls_scr_chat;
extern const ls_app_doc_t ls_doc_tiles;
void lssim_seed_pages(void);
void lssim_seed_vdl2(void);
extern const ls_tui_screen_t ls_scr_digi;
extern const ls_app_doc_t ls_doc_digi;
extern const ls_tui_screen_t ls_scr_radio;
extern const ls_app_doc_t ls_doc_radio;

/* The same table compact_ui.cpp registers, minus the ones whose screens pull
   a radio stack this tool has no use for. Kept in the same order so a screen
   index here means what it means on the board. */
extern const ls_tui_screen_t lssim_p25_preview, lssim_fm_preview, ls_scr_wireless;
extern const ls_tui_screen_t ls_lap_screen;
extern const ls_tui_screen_t ls_scr_tmach;
extern const ls_tui_screen_t ls_scr_freqs;
extern const ls_tui_screen_t ls_scr_wardrive;
bool ls_wardrive_running(void);
extern const ls_tui_screen_t ls_scr_party;
bool ls_party_running(void);
extern const ls_tui_screen_t ls_scr_rtltcp;
bool ls_rtltcp_running(void);
extern const ls_tui_screen_t ls_scr_learn;
extern const ls_tui_screen_t ls_scr_routines;
extern const ls_tui_screen_t ls_scr_bridge;
extern const ls_tui_screen_t ls_scr_xlate;
extern bool ls_bridge_running(void);
bool ls_routines_running(void);
extern const ls_tui_screen_t ls_scr_tv;
bool ls_tv_running(void);
#include "ls_freqs.h"
/* The two design previews exist only in the simulator, so they carry a
   simulator doc rather than one of the real ones. */
static const ls_app_doc_t sim_preview_doc = {
    .purpose = "A layout preview that exists only in the simulator, for "
               "looking at a design without a board.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

static const ls_app_t APPS[] = {
    { "home", "HOME", "directory", LS_ICON_SHARK, TUI_CYAN,
      LS_APP_MAIN, &ls_scr_home, NULL, &ls_doc_home },
    { "p25",  "P25",  "trunking",  LS_ICON_TOWER, TUI_GREEN,
      LS_APP_MAIN, &ls_scr_p25, NULL, &ls_doc_p25 },
    { "fm",   "RECEIVER", "AM FM SSB CW", LS_ICON_WAVE, TUI_YELLOW,
      LS_APP_MAIN, &ls_scr_fm, NULL, &ls_doc_fm },
    { "adsb", "ADSB", "aircraft",  LS_ICON_PLANE, TUI_MAGENTA,
      LS_APP_MAIN, &ls_scr_adsb, NULL, &ls_doc_adsb },
    { "freqs", "FREQS", "frequency library", LS_ICON_FREQS, TUI_YELLOW,
      LS_APP_EXTRA, &ls_scr_freqs, NULL, &ls_doc_freqs },
    { "diag", "DIAG", "health",    LS_ICON_CHIP,  TUI_WHITE,
      LS_APP_EXTRA, &ls_scr_diag, NULL, &ls_doc_diag },
    { "terminal", "TERMINAL", "console", LS_ICON_TERMINAL, TUI_GREEN,
      LS_APP_EXTRA, &ls_scr_terminal, NULL, &ls_doc_terminal },
    { "store", "STORE", "apps", LS_ICON_STORE, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_store, NULL, &ls_doc_store },
    { "files", "FILES", "the SD card", LS_ICON_FILES, TUI_YELLOW,
      LS_APP_EXTRA, &ls_scr_files, NULL, &ls_doc_files },
    { "chat", "CHAT", "talk", LS_ICON_CHAT, TUI_MAGENTA,
      LS_APP_EXTRA, &ls_scr_chat, NULL, &ls_doc_chat },
    { "update", "UPDATE", "firmware", LS_ICON_UPDATE, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_update, NULL, &ls_doc_update },
    { "packs", "PACKS", "frequency data", LS_ICON_PACKS, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_packs, NULL, &ls_doc_packs },
    { "set",  "SET",  "display",   LS_ICON_GEAR,  TUI_BLUE,
      LS_APP_EXTRA, &ls_scr_settings, NULL, &ls_doc_settings },
    { "gps",  "GPS",  "position",  LS_ICON_SAT,   TUI_YELLOW,
      LS_APP_EXTRA, &ls_scr_gps, NULL, &ls_doc_gps },

    { "map",  "MAP",  "charts",    LS_ICON_MAP,   TUI_GREEN,
      LS_APP_EXTRA, &ls_scr_map, NULL, &ls_doc_map },
    { "tiles", "TILES", "map regions", LS_ICON_TILES, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_tiles, NULL, &ls_doc_tiles },
    { "falls","FALLS","spectrum",  LS_ICON_FALLS, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_falls, NULL, &ls_doc_falls },
    { "mesh", "MESH", "lora",      LS_ICON_MESH,  TUI_MAGENTA,
      LS_APP_EXTRA, &ls_scr_mesh, NULL, &ls_doc_mesh },
    /* what is powered, and how to stop it. */
    { "radios", "RADIOS", "power",  LS_ICON_POWER, TUI_RED,
      LS_APP_EXTRA, &ls_scr_radios, NULL, &ls_doc_radios },
    { "labs", "LORA LABS", "experiments", LS_ICON_LABS, TUI_CYAN, LS_APP_EXTRA, &ls_scr_labs, NULL, &ls_doc_labs },
    { "lorasniff", "LORA SNIFF", "packets", LS_ICON_MESH, TUI_MAGENTA, LS_APP_EXTRA, &ls_scr_lorasniff, NULL, &ls_doc_lorasniff },
    { "zigbee", "ZIGBEE", "802.15.4", LS_ICON_WIRELESS, TUI_GREEN, LS_APP_EXTRA, &ls_scr_zigbee, NULL, &ls_doc_zigbee },
    { "dect", "DECT", "cordless phones", LS_ICON_DECT, TUI_GREEN, LS_APP_EXTRA, &ls_scr_dect, NULL, &ls_doc_dect },
    { "experiments", "EXPERIMENTS", "LR2021 and friends", LS_ICON_EXPERIMENT, TUI_MAGENTA, LS_APP_EXTRA, &ls_scr_experiments, NULL, &ls_doc_experiments },
    { "notes", "NOTES", "field notes", LS_ICON_JOURNAL, TUI_GREEN, LS_APP_EXTRA, &ls_scr_notes, NULL, &ls_doc_notes },
    { "compass", "COMPASS", "bearings", LS_ICON_COMPASS, TUI_YELLOW, LS_APP_EXTRA, &ls_scr_compass, NULL, &ls_doc_compass },
    { "rfsurvey", "RF SURVEY", "heat map", LS_ICON_HEAT, TUI_MAGENTA, LS_APP_EXTRA, &ls_scr_rfsurvey, NULL, &ls_doc_rfsurvey },
    { "fox", "FOX HUNT", "find a TX", LS_ICON_FOX, TUI_YELLOW, LS_APP_EXTRA, &ls_scr_fox, NULL, &ls_doc_fox },
    { "subghz", "SUB-GHZ", "rec + replay", LS_ICON_SUBGHZ, TUI_GREEN, LS_APP_EXTRA, &ls_scr_subghz, NULL, &ls_doc_subghz },
    { "music", "MUSIC", "player", LS_ICON_MUSIC, TUI_CYAN, LS_APP_EXTRA, &ls_scr_music, NULL, &ls_doc_music },
    { "mixrf", "MIX-RF", "keyboard radios", LS_ICON_CHIP, TUI_CYAN, LS_APP_EXTRA, &ls_scr_mixrf, NULL, &ls_doc_mixrf },
    { "pins", "PINS", "add-ons by role", LS_ICON_PINS, TUI_GREEN, LS_APP_EXTRA, &ls_scr_upins, NULL, &ls_doc_pins },
    { "p25-design", "P25 DESIGN", "preview", LS_ICON_TOWER, TUI_CYAN, LS_APP_EXTRA, &lssim_p25_preview, NULL, &sim_preview_doc },
    { "fm-design", "FM DESIGN", "preview", LS_ICON_WAVE, TUI_CYAN, LS_APP_EXTRA, &lssim_fm_preview, NULL, &sim_preview_doc },
    { "link", "LINK", "wireless", LS_ICON_WIRELESS, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_wireless, NULL, &ls_doc_link },

    { "drones", "DRONES", "BLE Remote ID", LS_ICON_DRONE, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_drones, NULL, &ls_doc_drones },
    { "wardrive", "WARDRIVE", "wifi bt cell gps", LS_ICON_WARDRIVE, TUI_YELLOW,
      LS_APP_EXTRA, &ls_scr_wardrive, ls_wardrive_running, &ls_doc_wardrive, NULL, 0, 88, 0 },   /* its toolbar spelled out */
    { "party", "PARTY", "sync finds + map", LS_ICON_PARTY, TUI_MAGENTA,
      LS_APP_EXTRA, &ls_scr_party, ls_party_running, &ls_doc_party },
    { "rtltcp", "RTL_TCP", "network SDR", LS_ICON_RTLTCP, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_rtltcp, ls_rtltcp_running, &ls_doc_rtltcp },
    { "learn", "LEARN", "found by the 1W", LS_ICON_LEARN, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_learn, NULL, &ls_doc_learn },
    { "routines", "ROUTINES", "when this, do that", LS_ICON_ROUTINES, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_routines, ls_routines_running, &ls_doc_routines },
    { "bridge", "BRIDGE", "two meshes, one talk", LS_ICON_BRIDGE, TUI_MAGENTA,
      LS_APP_EXTRA, &ls_scr_bridge, ls_bridge_running, &ls_doc_bridge },
    { "xlate", "XLATE", "other languages", LS_ICON_XLATE, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_xlate, NULL, &ls_doc_xlate },
    { "tv", "LAKE TV", "FLRC television", LS_ICON_TV, TUI_CYAN,
      LS_APP_EXTRA, &ls_scr_tv, ls_tv_running, &ls_doc_tv },
    { "meters", "METERS", "utility meters", LS_ICON_METER, TUI_YELLOW,
      LS_APP_EXTRA, &ls_scr_meters, NULL, &ls_doc_meters },
    { "sweep", "SWEEP", "passive nearby signals", LS_ICON_SWEEP, TUI_GREEN,
      LS_APP_EXTRA, &ls_scr_sweep, NULL, &ls_doc_sweep },
    { "digi", "DIGI", "FT8 FT4 WSPR", LS_ICON_DIGI, TUI_GREEN,
      LS_APP_EXTRA, &ls_scr_digi, NULL, &ls_doc_digi },
    { "tmach", "TIME MACHINE", "rewind the air", LS_ICON_TMACH, TUI_MAGENTA,
      LS_APP_EXTRA, &ls_scr_tmach, NULL, &ls_doc_tmach, NULL, 0, 84, 0 },   /* its toolbar spelled out */
#if defined(CONFIG_LS_RX_HEAD) && CONFIG_LS_RX_HEAD
    { "radio", "RADIO", "receiver + decoders", LS_ICON_WAVE, TUI_GREEN,
      LS_APP_EXTRA, &ls_scr_radio, NULL, &ls_doc_radio },
#endif
#if defined(CONFIG_LS_EXAMPLE_APP) && CONFIG_LS_EXAMPLE_APP
    LS_EXAMPLE_APP_ENTRY,
#endif
    { "lap", "APP", "native backend", LS_ICON_CHIP, TUI_GREEN,
      LS_APP_USER, &ls_lap_screen, NULL, &sim_preview_doc },
};
#define N_APPS ((int)(sizeof(APPS) / sizeof(APPS[0])))

/* ------------------------------------------------------------- feeding -- */

/* TIME MACHINE: 30 s of a pager channel at FM's 256k CU8 through the real
   taps, stage, ring and tape - a noise floor, three bursts (two decoded,
   one not), a retune - then what the decoders said, and one clip saved
   into TEMP the way WHAT WAS THAT? saves it. LSSIM_TMACH=saving stops the
   clip half written; =quiet keeps the air and leaves out the decoders and the
   clip, =start the same with the receiver on for nine seconds, =idle before
   any receiver ran, =off the same with recording off. */
static int64_t s_tmach_now;     /* the worker goes on at this time, frame by frame */
static void seed_tmach(void)
{
    const char *how = getenv("LSSIM_TMACH");
    const bool start = !strcmp(how, "start"), quiet = start || !strcmp(how, "quiet");
    char dir[200];
    snprintf(dir, sizeof(dir), "%s/lssim_tmach", getenv("TEMP") ? getenv("TEMP") : ".");
    _mkdir(dir);
    for (int n = 1; n < 100; n++) {            /* the same clip number every run */
        static const char *const EXT[] = { "cs8", "cs16", "json" };
        for (int e = 0; e < 3; e++) {
            char p[240];
            snprintf(p, sizeof(p), "%s/tm%04d.%s", dir, n, EXT[e]);
            remove(p);
        }
    }
    char cfg[240];
    snprintf(cfg, sizeof(cfg), "%s/config.json", dir);      /* an earlier run's choices */
    remove(cfg);
    ls_tm_set_clip_dir(dir);
    ls_tm_init();
    const int64_t now = esp_timer_get_time();
    ls_tm_service(now);
    if (!strcmp(how, "idle") || !strcmp(how, "off")) {
        ls_tm_config_t c;
        ls_tm_config_get(&c);
        c.enabled = strcmp(how, "off") != 0;
        ls_tm_config_set(&c);
        s_tmach_now = now;
        return;
    }
    static uint8_t buf[16384];
    const uint32_t rate = 256000;
    const int pairs = (int)sizeof(buf) / 2;
    const struct { double from, to, amp; } burst[] = { {-25.9, -25.1, 70}, {-18.6, -18.1, 40}, {-7.8, -6.9, 90} };
    uint32_t noise = 12345;
    double phase = 0;
    int64_t t = now - (start ? 9000000 : 30000000);
    while (t < now) {
        const double ts = (t - now) / 1e6;
        const ls_tm_src_t src = { .center_hz = ts < -12.0 ? 444333000 : 444444000, .rate_hz = rate,
                                  .gain_tenths = 400, .fmt = LS_TM_FMT_CU8, .radio = LS_TM_RADIO_RTL };
        for (int k = 0; k < pairs; k++) {
            const double tk = ts + (double)k / rate;
            double amp = 2.5;
            for (unsigned b = 0; b < sizeof(burst) / sizeof(burst[0]); b++)
                if (tk >= burst[b].from && tk < burst[b].to) amp = burst[b].amp * (0.8 + 0.2 * sin(tk * 9));
            phase += 6.283185307 * (((k / 213) & 1) ? 4500.0 : -4500.0) / rate;
            noise = noise * 1664525u + 1013904223u;
            const double ni = ((int)(noise >> 24) - 128) / 32.0, nq = ((int)((noise >> 16) & 255) - 128) / 32.0;
            buf[2 * k] = (uint8_t)lround(128 + amp * cos(phase) + ni);
            buf[2 * k + 1] = (uint8_t)lround(128 + amp * sin(phase) + nq);
        }
        t += (int64_t)pairs * 1000000 / rate;
        ls_tm_tap(LS_TM_Q_SDR, &src, buf, sizeof(buf), t);
        ls_tm_service(t);
    }
    struct { uint16_t kind; double ago; uint32_t address, hz; uint8_t radio; const char *from, *text; } ev[] = {
        { LS_DECODED_DETECT, 610, 0, 0, 0, "BLE", "tracker moving with you, 6 min" },
        { LS_DECODED_ADSB, 190, 0xA1B2C3, 1090000000, LS_TM_RADIO_RTL, "UAL442", "" },
        { LS_DECODED_AIS, 125, 366123456, 162025000, LS_TM_RADIO_LR2021, "SEA TEST", "under way, 7.5 kn" },
        { LS_DECODED_REC, 52, 0, 433920000, LS_TM_RADIO_LR2021, "LR2021", "OOK24 A1B2C3, 5 frames" },
        { LS_DECODED_APRS, 41, 0, 144390000, LS_TM_RADIO_LR2021, "N0CALL-9", "wx 12C 4 kt NW" },
        { LS_DECODED_PAGE, 25.4, 1234568, 0, 0, "POCSAG 1200", "UNIT 4 RESPOND STATION 2" },
        { LS_DECODED_P25, 15, 4512, 851012500, LS_TM_RADIO_HACKRF, "TG 4512", "unit 1704" },
        { LS_DECODED_PAGE, 7.3, 1234568, 0, 0, "POCSAG 1200", "CALL 555 0142 RE TEST" },
    };
    for (unsigned i = 0; !quiet && i < sizeof(ev) / sizeof(ev[0]); i++) {
        ls_decoded_t d;
        memset(&d, 0, sizeof(d));
        d.kind = ev[i].kind; d.address = ev[i].address; d.freq_hz = ev[i].hz; d.radio = ev[i].radio;
        d.at_us = now - (int64_t)(ev[i].ago * 1e6);
        snprintf(d.from, sizeof(d.from), "%s", ev[i].from);
        snprintf(d.text, sizeof(d.text), "%s", ev[i].text);
        ls_decoded_publish(&d);
        if (d.kind == LS_DECODED_ADSB) for (int k = 1; k < 14; k++) { d.at_us += 10000000; ls_decoded_publish(&d); }
    }
    /* LSSIM_TMACH=many: a timeline longer than the page, to scroll. */
    if (!strcmp(getenv("LSSIM_TMACH"), "many"))
        for (int i = 0; i < 30; i++) {
            ls_decoded_t d;
            memset(&d, 0, sizeof(d));
            d.kind = LS_DECODED_APRS; d.freq_hz = 144390000; d.radio = LS_TM_RADIO_LR2021;
            d.at_us = now - (int64_t)(700 + 60 * i) * 1000000;
            snprintf(d.from, sizeof(d.from), "N%dTST-%d", i % 10, i);
            snprintf(d.text, sizeof(d.text), "beacon %d", i);
            ls_decoded_publish(&d);
        }
    ls_tm_service(now);
    /* WHAT WAS THAT?, as the key does it. */
    const bool half = !strcmp(getenv("LSSIM_TMACH"), "saving");
    if (!half) s_tmach_now = now;
    if (!quiet && ls_tm_what_was_that())
        for (int k = 0; k < (half ? 2 : 200); k++) ls_tm_service(now);
    ls_tm_status_t st;
    if (ls_tm_status(&st)) printf("lssim: tmach %.1f s held, %lu ticks, %lu rows, %s\n", st.held_s,
                                  (unsigned long)st.tick_count, (unsigned long)st.tl_count, st.note);
}

/* LSSIM_LR_CHIP supplies rows only. FALLS still owns the session and the
   source pump has to restart it to move the simulated receiver. */

/* LSSIM_FALLS_HOPS: every switch from one view to another, through the real
   source and waterfall. Two seconds later the middle of the noise has to be
   in the lowest quarter of the trace and dark under it, row after row. */
extern void ls_wf_noise_at(int *percent, int *level);
static uint32_t s_hop_lo, s_hop_hi;
static bool hop_c6_start(ls_wf_view_t v, uint32_t lo, uint32_t hi, const char **why) { (void)v; (void)why; s_hop_lo = lo; s_hop_hi = hi; return true; }
static bool hop_c6_pump(void)
{
    static uint32_t noise = 1; static int64_t at;
    static float bins[512];
    ls_wf_claim(LS_WF_OWNER_C6, "C6");
    if (esp_timer_get_time() - at < 60000) return true;
    at = esp_timer_get_time();
    for (int i = 0; i < 512; i++) { noise = noise * 1664525u + 1013904223u; bins[i] = 0.12f + (float)(noise >> 24) / 4096 + (i > 200 && i < 260 && (noise & 0x100000) ? 0.4f : 0); }
    const ls_wf_feed_t f = { .center_hz = s_hop_lo + (s_hop_hi - s_hop_lo) / 2, .span_hz = s_hop_hi - s_hop_lo, .floor_db = -110, .top_db = 0, .live = true, .period_ms = 60 };
    ls_wf_push(LS_WF_OWNER_C6, bins, 512, &f);
    return true;
}
static void hop_c6_stop(void) { }
static void falls_hops(void)
{
    static const ls_wf_c6_ops_t c6 = { .start = hop_c6_start, .pump = hop_c6_pump, .stop = hop_c6_stop };
    static const struct { const char *name; ls_rsel_radio_t radio; ls_wf_src_t src; ls_wf_view_t view; uint32_t lo, hi; int ms; } V[] = {
        { "live 250k",   LS_RSEL_LORA, LS_WF_SRC_LORA, LS_WF_VIEW_LIVE,  433795000, 434045000, 2000 },
        { "live 2M",     LS_RSEL_LORA, LS_WF_SRC_LORA, LS_WF_VIEW_LIVE,  914000000, 916000000, 2000 },
        { "sweep 433",   LS_RSEL_LORA, LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 433050000, 434790000, 2000 },
        { "sweep 902",   LS_RSEL_LORA, LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 902000000, 928000000, 2000 },
        { "custom 860",  LS_RSEL_LORA, LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 860000000, 886000000, 2000 },
        { "sweep 150",   LS_RSEL_LORA, LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 150000000, 960000000, 3000 },
        { "C6",          LS_RSEL_LORA, LS_WF_SRC_C6,   LS_WF_VIEW_SWEEP, 2400000000u, 2483500000u, 2000 },
        { "SDR",         LS_RSEL_SDR_RTL, LS_WF_SRC_P25,  LS_WF_VIEW_LIVE,  0, 0, 2000 },
    };
    enum { N = sizeof(V) / sizeof(V[0]) };
    ls_wf_source_c6_register(&c6);
    int bad = 0, pairs = 0;
    /* LSSIM_HOP_MS: how long the screen takes between two looks at the radio. */
    const int slow = getenv("LSSIM_HOP_MS") ? atoi(getenv("LSSIM_HOP_MS")) : 2;
    for (int from = 0; from < N; from++) for (int to = 0; to < N; to++) {
        if (from == to) continue;
        int high = -1, level = -1, low = 999, seen = 0, over = 0;
        for (int leg = 0; leg < 2; leg++) {
            const int k = leg ? to : from;
            /* The sim steps the radio once a look: 2 s of the board's rows take that much longer. */
            const int grace = slow > 10 && V[k].src == LS_WF_SRC_LORA ? 8 : 1;
            const char *why = NULL;
            ls_rsel_set(LS_RSEL_WATERFALL, V[k].radio);
            ls_rsel_set(LS_RSEL_P25, LS_RSEL_SDR_RTL);
            ls_wf_source_select(V[k].src);
            if (V[k].hi && !ls_wf_source_set_view(V[k].src, V[k].view, V[k].lo, V[k].hi, &why)) printf("hop: %s refused: %s\n", V[k].name, why);
            const int64_t t0 = esp_timer_get_time();
            for (int64_t t = 0; t < (leg ? V[k].ms * grace + 2500 : 1300) * 1000LL; t = esp_timer_get_time() - t0) {
                ls_wf_source_pump();
                ls_shim_time_advance(slow * 1000);
                int p, l;
                ls_wf_noise_at(&p, &l);
                if (!leg || t < V[k].ms * grace * 1000LL) continue;
                seen += p >= 0;
                if (p > high) high = p;
                if (p < low) low = p;
                if (l > level) level = l;
                over += p > 25 || l > 2;
            }
        }
        /* A burst half as wide as the picture lifts the middle of its own rows. */
        const bool ok = seen && over * 10 <= seen && low >= 0;
        if (!ok) bad++;
        pairs++;
        printf("hop: %-10s -> %-10s noise at %d to %d %%, level %d%s%s\n", V[from].name, V[to].name, low, high, level, ok ? "" : "  BAD ",
               seen ? "" : ls_wf_source_idle_reason());
    }
    printf("hops: %d of %d good\n", pairs - bad, pairs);
}

static int lrf_rows(void) { ls_wf_stats_t st; ls_wf_stats(&st); return (int)st.pushes; }
static void feed_waterfall(void)
{
    if (getenv("LSSIM_FALLS_HOPS")) { falls_hops(); return; }
    /* LSSIM_LR_FALLS=live|sweep:LO:HI in Hz: that view of the made-up band. */
    if (getenv("LSSIM_LR_FALLS")) {
        char how[8]; unsigned lo, hi; const char *why = NULL;
        ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_LORA);
        ls_wf_source_select(LS_WF_SRC_LORA);
        if (sscanf(getenv("LSSIM_LR_FALLS"), "%7[a-z]:%u:%u", how, &lo, &hi) == 3 &&
            !ls_wf_source_set_view(LS_WF_SRC_LORA, how[0] == 'l' ? LS_WF_VIEW_LIVE : LS_WF_VIEW_SWEEP, lo, hi, &why))
            printf("lssim: view refused: %s\n", why);
        for (int i = 0; i < 20000 && lrf_rows() < 124; i++) { ls_wf_source_pump(); ls_shim_time_advance(16000); }
        uint32_t pts = 0, per = 0;
        (void)ls_wf_source_detail(&pts, &per);
        printf("lssim: LR view %u points, %u Hz each\n", pts, per);
        return;
    }
    if (getenv("LSSIM_W16_SWEEP") && ls_wf_source_w16()) {
        ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_LORA);
        ls_wf_source_select(LS_WF_SRC_LORA);
    }
    if (getenv("LSSIM_LR_CHIP")) {
        ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_LORA);
        ls_wf_source_select(LS_WF_SRC_LORA);
        ls_wf_source_view(433920000);
    }
    /* LSSIM_WF_FM=HZ: the receiver live on that channel, FM's own spectrum.
       =0: a dongle is fitted and nothing runs on it. */
    if (getenv("LSSIM_WF_FM") && !atoi(getenv("LSSIM_WF_FM"))) {
        P25.iq_bytes_sec = FM.iq_bytes_sec = 0;
        ls_wf_source_select(LS_WF_SRC_AUTO);
    } else if (getenv("LSSIM_WF_FM")) {
        FM.mode = FM_MODE_LISTEN; FM.freq_hz = (uint32_t)strtoul(getenv("LSSIM_WF_FM"), NULL, 10);
        P25.iq_bytes_sec = 0; FM.iq_bytes_sec = 2400000;
        ls_wf_source_select(LS_WF_SRC_FM);
    }
    if (getenv("LSSIM_LR_IQ")) {
        /* Synthetic IQ passes through the real FFT and source, including a gap. */
        uint8_t raw[1280]; uint64_t pair = 0; uint32_t noise = 1;
        uint32_t center = 433920000;
        if (getenv("LSSIM_FM_LR")) {
            static bool again;                    /* the second time the radio is where it was put */
            center = again && lssim_tone_on() ? FM.freq_hz : 162550000;
            again = true;
            FM.mode = FM_MODE_LISTEN; FM.freq_hz = center;
            FM.lr_iq_active = true; FM.lr_channel_hz = 25000;
            FM.lr_lost_pairs = 2000; FM.lr_gaps = 1; FM.lr_audio_drops = 3;
            FM.squelch_open = true;
            ls_rsel_set(LS_RSEL_FM, LS_RSEL_LORA);
            ls_wf_source_select(LS_WF_SRC_FM);
        }
        lr_spec_enable(true); lr_spec_begin(center);
        /* LSSIM_LR_SPAN: the wide route as well, 576k around an LO 144 kHz
           under the channel: the LO's leak in the middle, the channel's
           carrier wandering at +144k, a steady neighbour at +60k and a
           pager-like burst at -190k every few rows. */
        const bool span = getenv("LSSIM_LR_SPAN") != NULL;
        static int16_t wide[2 * 512];
        uint64_t wide_n = 0;
        if (span) {
            if (!getenv("LSSIM_FM_LR")) {
                ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_LORA);
                ls_wf_source_select(LS_WF_SRC_LORA);
            }
            ls_wf_source_lr_span(true); lr_span_enable(true);
        }
        const char *path=getenv("LSSIM_TRAY_IQ");
        FILE *recording=path && !span ? fopen(path,"rb") : NULL;
        if (path && !recording && !span) {
            fprintf(stderr,"Cannot open the tray IQ fixture\n");
            exit(2);
        }
        if (lssim_tone_on()) {
            for (int k = 0; k < 13000; k++) { lssim_tone_feed(); if (k % 16 == 0) ls_wf_source_pump(); ls_shim_time_advance(5120); }
            return;
        }
        for (int row = 0; row < 100; ++row) {
            if (span) {
                for (int block = 0; block < 45; ++block) {
                    for (int k = 0; k < 512; ++k, ++wide_n) {
                        noise = noise * 1664525u + 1013904223u;
                        const double t = (double)wide_n / 576000;
                        double i = 900 + (int)(noise & 511) - 256, q = -500 + (int)((noise >> 9) & 511) - 256;
                        const double ch = 6.283185307179586 * (144000 + 2500 * sin(6.283185307179586 * 0.7 * row / 10)) * t;
                        i += 6000 * cos(ch); q += 6000 * sin(ch);
                        const double nb = 6.283185307179586 * 60000 * t;
                        i += 1500 * cos(nb); q += 1500 * sin(nb);
                        if (row % 12 < 4) {
                            const double pg = 6.283185307179586 * (-190000 + ((wide_n >> 8) & 1 ? 4500 : -4500)) * t;
                            i += 9000 * cos(pg); q += 9000 * sin(pg);
                        }
                        wide[2 * k] = (int16_t)i; wide[2 * k + 1] = (int16_t)q;
                    }
                    lr_span_feed(wide, 512, center - 144000, center, 576000,
                                 (uint32_t)(esp_timer_get_time() / 1000), true);
                    ls_shim_time_advance(3000);
                }
                ls_wf_source_pump();
                continue;
            }
            if (row == 75) pair += 2000;
            for (int block = 0; block < 45; ++block) {
                if (recording) {
                    if (fread(raw,1,sizeof(raw),recording)!=sizeof(raw)) {
                        rewind(recording);
                        if (fread(raw,1,sizeof(raw),recording)!=sizeof(raw)) {
                            fclose(recording);
                            fprintf(stderr,"Tray IQ fixture is shorter than one block\n");
                            exit(2);
                        }
                    }
                } else for (int k = 0; k < 320; ++k) {
                    noise = noise * 1664525u + 1013904223u;
                    double a = 6.283185307179586 * (40 + row/5) * (double)(pair+k)/512;
                    int16_t i = (int16_t)(12000*cos(a) + (int)(noise & 255)-128);
                    int16_t q = (int16_t)(12000*sin(a) + (int)((noise>>8)&255)-128);
                    raw[4*k]=i; raw[4*k+1]=(uint16_t)i>>8;
                    raw[4*k+2]=q; raw[4*k+3]=(uint16_t)q>>8;
                }
                lr_spec_feed(raw, sizeof(raw), pair, 1,
                             (uint32_t)(esp_timer_get_time()/1000), true);
                pair += 320; ls_shim_time_advance(3000);
            }
            ls_wf_source_pump();
        }
        if (recording) {
            fclose(recording);
            puts("tray IQ: 100 rows from the recorded fixture");
        }
        return;
    }
    for (int i = 0; i < LS_WF_ROWS_MAX + 8; i++)
        ls_wf_source_pump();
}

/* The archive the host tests use. A small town at z12 - the same
   place lssim_state.c puts the GPS fix, so the two screens agree about where
   this imaginary radio is standing. */
#ifndef LSSIM_PMTILES
#define LSSIM_PMTILES "fixtures/carto/sample_z12.pmtiles"
#endif

static void seed_node(uint8_t net, uint64_t id, const char *name, const char *sn, double dlat, double dlon,
                      int rssi, int snr, uint8_t role, uint8_t hops)
{
    double lat0, lon0;
    ls_map_get_center(&lat0, &lon0);
    ls_node_t n;
    ls_node_init(&n, net, id);
    snprintf(n.name, sizeof(n.name), "%s", name);
    snprintf(n.short_name, sizeof(n.short_name), "%s", sn);
    n.lat_e7 = (int32_t)lround((lat0 + dlat) * 1e7);
    n.lon_e7 = (int32_t)lround((lon0 + dlon) * 1e7);
    n.flags |= LS_NODE_F_POS;
    n.rssi_tenths = (int16_t)(rssi * 10);
    n.snr_tenths = (int16_t)(snr * 10);
    n.role = role;
    n.hops = hops;
    n.via = 0;
    n.src = LS_NODE_SRC_MESH;
    ls_nodes_heard(&n);
}

static void seed_nodes(void)
{
    seed_node(LS_NODE_NET_MESHCORE, 0x8F3A11C2D4E5F607ull, "Ridge Repeater", "", 0.011, -0.013, -97, 6, LS_NODE_ROLE_REPEATER, 0);
    seed_node(LS_NODE_NET_MESHCORE, 0x1B2C3D4E5F607182ull, "Ana", "", -0.006, 0.008, -84, 9, LS_NODE_ROLE_CLIENT, 1);
    seed_node(LS_NODE_NET_MESHTASTIC, 0xA1B2C3D4ull, "Ana handheld", "ANA", -0.0075, 0.0105, -88, 7, LS_NODE_ROLE_CLIENT, 0);
    seed_node(LS_NODE_NET_MESHTASTIC, 0x433B9F10ull, "Lake Base", "LAKE", 0.005, 0.016, -101, -2, LS_NODE_ROLE_REPEATER, 2);
    seed_node(LS_NODE_NET_PARTY, ls_node_id_from_name("BEN"), "BEN", "", 0.002, -0.005, -79, 10, LS_NODE_ROLE_CLIENT, 0);
    ls_nodes_link(LS_NODE_NET_MESHCORE, 0x1B2C3D4E5F607182ull, LS_NODE_NET_MESHTASTIC, 0xA1B2C3D4ull);
}

static void seed_line(uint8_t net, uint64_t peer, uint8_t chan, const char *chan_name, const char *name,
                      const char *text, uint32_t ago, uint8_t flags, uint8_t state)
{
    static uint32_t id = 900;
    ls_inbox_msg_t m;
    memset(&m, 0, sizeof(m));
    m.net = net;
    m.peer = peer;
    m.from = (flags & LS_INBOX_MINE) ? 0 : peer;
    m.chan = chan;
    m.flags = flags;
    m.state = state;
    m.id = ++id;
    m.unix = ls_mesh_now() - ago;
    snprintf(m.name, sizeof(m.name), "%s", name);
    snprintf(m.chan_name, sizeof(m.chan_name), "%s", chan_name);
    snprintf(m.text, sizeof(m.text), "%s", text);
    ls_inbox_put(&m);
}

static void seed_inbox(void)
{
    seed_nodes();
    ls_inbox_mesh_poll();
    seed_line(LS_NODE_NET_MESHCORE, 0x1B2C3D4E5F607182ull, 0, "", "Ana", "at the north ramp, bring the spare battery",
              600, LS_INBOX_DM | LS_INBOX_SEEN, LS_INBOX_IN);
    seed_line(LS_NODE_NET_MESHTASTIC, 0xA1B2C3D4ull, 0, "", "ANA", "estoy en la plaza", 240, LS_INBOX_DM, LS_INBOX_IN);
    seed_line(LS_NODE_NET_MESHTASTIC, 0xA1B2C3D4ull, 0, "", "TBAY", "on my way, 10 minutes", 200,
              LS_INBOX_DM | LS_INBOX_MINE | LS_INBOX_SEEN, LS_INBOX_ACKED);
    seed_line(LS_NODE_NET_MESHTASTIC, 0x433B9F10ull, 0, "LongFast", "LAKE", "hay mucho viento en el lago hoy", 90, 0,
              LS_INBOX_IN);
    seed_line(LS_NODE_NET_MESHTASTIC, 0x433B9F10ull, 0, "LongFast", "LAKE", "relay is back up on the hill", 30, 0,
              LS_INBOX_IN);
}

static uint32_t bridge_clock(void) { return 50000u; }
static void seed_bridge(void)
{
    ls_inbox_out_t o;
    ls_inbox_clock(bridge_clock);
    ls_mesh_set_tx(true);
    ls_inbox_tx_note(LS_NODE_NET_MESHTASTIC, true);
    ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o);
    ls_bridge_pair(0, 0, true);
    const char *why = ls_bridge_arm(true);
    if (why) { fprintf(stderr, "bridge: %s\n", why); return; }
    static const struct { uint8_t net; const char *name, *text; } L[] = {
        { LS_NODE_NET_MESHTASTIC, "LAKE", "anyone on the MeshCore side?" },
        { LS_NODE_NET_MESHCORE, "Ana", "yes, reading you through the bridge" },
        { LS_NODE_NET_MESHTASTIC, "BRB", "[MC Ana] yes, reading you through the bridge" },
    };
    for (int i = 0; i < 3; i++) {
        ls_inbox_msg_t m;
        memset(&m, 0, sizeof(m));
        m.net = L[i].net;
        m.id = 7000u + (uint32_t)i;
        m.unix = ls_inbox_now() - 3u + (uint32_t)i;
        snprintf(m.chan_name, sizeof(m.chan_name), "%s", m.net == LS_NODE_NET_MESHCORE ? "PUBLIC" : "LongFast");
        snprintf(m.name, sizeof(m.name), "%s", L[i].name);
        snprintf(m.text, sizeof(m.text), "%s", L[i].text);
        ls_inbox_put(&m);
    }
    ls_bridge_tick();
    while (ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o)) fprintf(stderr, "bridge to MT ch %u: %s\n", o.chan, o.text);
}

/* LSSIM_BRIDGE=busy: an hour of two paired channels, some lines held back. */
static uint32_t s_busy_ms;
static uint32_t busy_clock(void) { return s_busy_ms; }
static void seed_bridge_busy(void)
{
    static const struct { uint8_t net, chan; const char *name, *text; } L[] = {
        { LS_NODE_NET_MESHTASTIC, 0, "LAKE", "net starts in ten minutes" },
        { LS_NODE_NET_MESHCORE, 0, "Ana", "copy, at the north ramp" },
        { LS_NODE_NET_MESHTASTIC, 1, "BEN", "truck is loaded" },
        { LS_NODE_NET_MESHCORE, 1, "Ridge Repeater", "battery 81 percent, sun on the panel" },
        { LS_NODE_NET_MESHTASTIC, 0, "LAKE", "wind is up on the water, keep off the point" },
        { LS_NODE_NET_MESHTASTIC, 0, "BRB", "[MC Ana] copy, at the north ramp" },
        { LS_NODE_NET_MESHTASTIC, 3, "KLO", "test test" },
        { LS_NODE_NET_MESHCORE, 0, "Ana", "bring the spare battery" },
    };
    ls_inbox_out_t o;
    s_busy_ms = 4000000u;
    ls_inbox_clock(busy_clock);
    ls_mesh_set_tx(true);
    ls_inbox_tx_note(LS_NODE_NET_MESHTASTIC, true);
    ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o);
    ls_bridge_pair(0, 0, true);
    ls_bridge_pair(1, 1, true);
    const char *why = ls_bridge_arm(true);
    if (why) { fprintf(stderr, "bridge: %s\n", why); return; }
    unsigned r = 7;
    for (int i = 0; i < 70; i++) {
        r = r * 1103515245u + 12345u;
        s_busy_ms += i % 9 < 3 ? 1500u : 20000u + (r >> 16) % 70000u;
        const int k = i % 8;
        ls_inbox_msg_t m;
        memset(&m, 0, sizeof(m));
        m.net = L[k].net; m.chan = L[k].chan; m.id = 7100u + (uint32_t)i; m.unix = ls_inbox_now();
        snprintf(m.chan_name, sizeof(m.chan_name), "%s", m.net == LS_NODE_NET_MESHCORE ? "PUBLIC" : m.chan == 1 ? "Lake Crew" : "LongFast");
        snprintf(m.name, sizeof(m.name), "%s", L[k].name);
        if (k == 5 || i < 8) snprintf(m.text, sizeof(m.text), "%s", L[k].text);
        else snprintf(m.text, sizeof(m.text), "%s (%d)", L[k].text, i / 8 + 1);
        ls_inbox_put(&m);
        ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o);
        ls_bridge_tick();
        while (ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o)) {}
    }
    s_busy_ms += 1200;
}

/* LSSIM_XLATE: a mesh with five languages on it. */
static void seed_xlate(void)
{
    static const struct { uint8_t net, chan; const char *cn, *name, *text; uint16_t ago; uint8_t dm; } L[] = {
        { LS_NODE_NET_MESHTASTIC, 0, "LongFast", "LAKE", "relay is back up on the hill", 5400, 0 },
        { LS_NODE_NET_MESHTASTIC, 0, "LongFast", "PEPE", "buenos dias a todos, hace mucho viento en el lago hoy", 4100, 0 },
        { LS_NODE_NET_MESHCORE, 0, "PUBLIC", "Joana", "Bom dia, alguem me ouve? Estou na estrada perto da ponte", 3000, 0 },
        { LS_NODE_NET_MESHTASTIC, 1, "Lake Crew", "KLO", "Guten Morgen, wir sind auf dem Weg zum Treffpunkt", 2200, 0 },
        { LS_NODE_NET_MESHTASTIC, 0, "LongFast", "MARC", "Bonjour, est-ce que quelqu'un a de l'eau pour nous ?", 1500, 0 },
        { LS_NODE_NET_MESHCORE, 0, "PUBLIC", "Oksana", "\xD0\x94\xD0\xBE\xD0\xB1\xD1\x80\xD0\xB8\xD0\xB9 \xD0\xB4\xD0\xB5\xD0\xBD\xD1\x8C, \xD0\xBC\xD0\xB5\xD0\xBD\xD0\xB5 \xD1\x87\xD1\x83\xD1\x82\xD0\xBD\xD0\xBE?", 900, 0 },
        { LS_NODE_NET_MESHTASTIC, 0, "LongFast", "PEPE", "necesito ayuda con la antena, no tengo agua", 420, 0 },
        { LS_NODE_NET_MESHTASTIC, 0, "", "ANA", "estoy en la plaza, donde estas?", 60, 1 },
    };
    for (unsigned i = 0; i < sizeof(L) / sizeof(L[0]); i++)
        seed_line(L[i].net, 0xA1B2C300ull + i, L[i].chan, L[i].cn, L[i].name, L[i].text, L[i].ago, L[i].dm ? LS_INBOX_DM : 0, LS_INBOX_IN);
}

/* LSSIM_MAP_STRESS=N: MAP with every store full around the view, then N
   frames of zooming through every level, panning, style and layer changes.
   Run under the sanitizer build; a clean exit prints "map stress: ok". */
static void frame(int n);
static void map_stress(int frames)
{
    double lat0, lon0;
    ls_map_get_center(&lat0, &lon0);
    const int64_t now = esp_timer_get_time();
    unsigned seed = 12345;
#define RND() (seed = seed * 1103515245u + 12345u, (seed >> 16) & 0x7fff)
#define JIT(span) (((double)RND() / 16383.5 - 1.0) * (span))
    for (int i = 0; i < ADSB_MAX_TRACKED + 4; i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(0xC00000u + (uint32_t)i);
        if (!a) break;
        snprintf(a->callsign, sizeof(a->callsign), "STR%03d", i);
        a->altitude = 1000 + i * 2500; a->velocity = 120 + i * 20; a->heading = (i * 47) % 360;
        a->altitude_valid = a->velocity_valid = a->heading_valid = a->pos_valid = true;
        a->msg_count = 50; a->last_seen_us = now; a->first_seen_us = now - 300 * 1000000LL;
        a->altitude_ts_us = a->velocity_ts_us = a->heading_ts_us = now;
        for (int k = ADSB_TRAIL_N + 8; k >= 0; k--) {
            a->lat = (float)(lat0 + JIT(0.2)); a->lon = (float)(lon0 + JIT(0.2));
            a->pos_ts_us = now - (int64_t)k * 5000000LL;
            adsb_state_push_position(a);
        }
        if (i == 3) { adsb_state_set_squawk(a, 7700); adsb_state_set_squawk(a, 7700); }
    }
    for (int i = 0; i < LS_MARKS_MAX + 4; i++) {
        char name[24];
        snprintf(name, sizeof(name), "STRESS MARK %d", i);
        ls_marks_add(lat0 + JIT(0.15), lon0 + JIT(0.15), i % 6, name);
    }
    for (int s = 0; s < LS_SKETCH_MAX + 2; s++) {
        ls_sketch_begin();
        for (int k = 0; k < LS_SKETCH_PTS + 6; k++) ls_sketch_add_point(lat0 + JIT(0.3), lon0 + JIT(0.3));
        ls_sketch_finish();
    }
    static ais_vessel_t v;
    for (int i = 0; i < AIS_VESSELS + 8; i++) {
        memset(&v, 0, sizeof(v)); v.mmsi = 366000000u + (unsigned)i;
        v.fields = AIS_POSITION | AIS_MOTION | AIS_NAME; v.message = 1; v.position = true;
        v.lat = lat0 + JIT(0.2); v.lon = lon0 + JIT(0.2); v.sog = 50 + i; v.cog = (i * 370) % 3600; v.heading = v.cog / 10;
        snprintf(v.name, sizeof(v.name), "STRESS VESSEL %d", i);
        ais_store_receive(&v, NULL);
    }
    static aprs_packet_t p;
    for (int i = 0; i < APRS_STATIONS + 8; i++) {
        char call[12], pkt[64];
        const double la = lat0 + JIT(0.2), lo = lon0 + JIT(0.2);
        const double ala = fabs(la), alo = fabs(lo);
        snprintf(call, sizeof(call), "S%dTR-%d", i % 10, i % 15);
        snprintf(pkt, sizeof(pkt), "!%02d%05.2f%c/%03d%05.2f%c>stress %d", (int)ala, (ala - (int)ala) * 60.0, la < 0 ? 'S' : 'N',
                 (int)alo, (alo - (int)alo) * 60.0, lo < 0 ? 'W' : 'E', i);
        call[1] = (char)('0' + i % 10); call[0] = (char)('A' + i % 26);
        aprs_parse(call, "APRS", (const uint8_t *)pkt, strlen(pkt), &p);
        aprs_store_receive(&p, NULL);
    }
    for (int i = 0; i < LS_NODES_MAX + 6; i++) {
        ls_extnode_t n; memset(&n, 0, sizeof(n));
        memcpy(n.src, i & 1 ? "MC" : "MT", 3); n.id = 0x1000u + (unsigned)i;
        snprintf(n.name, sizeof(n.name), "Stress node %d", i); snprintf(n.short_name, sizeof(n.short_name), "S%03d", i);
        n.lat = lat0 + JIT(0.2); n.lon = lon0 + JIT(0.2); n.heard_us = now; n.has_pos = true;
        ls_extnode_put(&n);
    }
    frame(3);
    static const char keys[] = "++--+-vtnrix[]jb";
    for (int f = 0; f < frames; f++) {
        const unsigned r = RND();
        if (f % 97 == 0) {                      /* every zoom, both ways, with and without a frame between */
            for (int z = 0; z < 26; z++) { ls_tui_router_key(LS_TK_WHEEL_UP, 0); if (f & 1) frame(1); }
            for (int z = 0; z < 26; z++) { ls_tui_router_key(LS_TK_WHEEL_DOWN, 0); if (f & 1) frame(1); }
            ls_map_zoom_by(12 - ls_map_zoom());
        } else if (f % 211 == 0) {              /* off to an edge of the world and back */
            ls_map_center(r & 1 ? 84.9 : -84.9, r & 2 ? 179.99 : -179.99);
            frame(2);
            ls_map_zoom_by((int)(r % 23) - ls_map_zoom());
            frame(2);
            ls_map_center(lat0, lon0);
        } else if (r % 5 == 0) ls_tui_router_key((ls_tk_t)(LS_TK_UP + r % 4), 0);
        else if (r % 5 == 1) ls_tui_router_key(r & 8 ? LS_TK_WHEEL_UP : LS_TK_WHEEL_DOWN, 0);
        else if (r % 5 == 2) ls_tui_router_key(LS_TK_CHAR, keys[r % (sizeof(keys) - 1)]);
        else if (r % 5 == 3) ls_map_center(lat0 + JIT(0.1), lon0 + JIT(0.1));
        if (f % 40 == 39) ls_tui_router_key(LS_TK_ESC, 0);
        frame(1);
    }
#undef RND
#undef JIT
    printf("map stress: ok, %d frames\n", frames);
}

#ifdef LS_CARTOCORE_HOST
void lssim_cartocore_pump(void);
void lssim_carto_faults(unsigned per_thousand);
unsigned lssim_carto_fault_count(void);
unsigned lssim_carto_picture(unsigned *z, uint32_t *raster_us, uint32_t *paint_us, uint32_t *reads, uint32_t *read_bytes);
unsigned lssim_carto_frame_serial(void);
bool lssim_carto_idle(void);
extern void ls_scr_map_force_view(int);
extern void ls_carto_map_leave(void);
static void carto_look(int look)
{
    extern uint32_t settings_get_map_layers(uint32_t);
    extern void settings_set_map_layers(uint32_t);
    const uint32_t bits = settings_get_map_layers(0x7ff7) & 0x0fffffffU;
    settings_set_map_layers(bits | (1u << 23) | ((uint32_t)look << 28));
}
/* LSSIM_CARTO_STRESS=N: the CartoCore views over real cells (LSSIM_CELLS)
   for N frames: every zoom both ways, pans along and across z8 cell edges
   and a four-cell corner, off the downloaded cells and back, every look,
   the keys strip hidden and shown (a new picture size), MAP left and
   entered again, and for the middle third a card that fails reads and
   opens. Run under the sanitizer build; a clean exit prints
   "carto stress: ok". */
static void carto_stress(int frames)
{
    double lat0, lon0;
    ls_map_get_center(&lat0, &lon0);
    const double pi = 3.14159265358979323846;
    /* the corner of four z8 cells nearest the start, and the middle of an edge */
    const double cx = floor((lon0 + 180.0) / 360.0 * 256.0 + 0.5), my = (1.0 - asinh(tan(lat0 * pi / 180.0)) / pi) / 2.0 * 256.0;
    const double cy = floor(my + 0.5);
    const double corner_lon = cx / 256.0 * 360.0 - 180.0, corner_lat = atan(sinh(pi * (1.0 - 2.0 * cy / 256.0))) * 180.0 / pi;
    unsigned seed = 4321;
#define RND() (seed = seed * 1103515245u + 12345u, (seed >> 16) & 0x7fff)
#define JIT(span) (((double)RND() / 16383.5 - 1.0) * (span))
    static const int looks[] = { 4, 0, 1, 2, 3 };
    static const char keys[] = "+-+-x";
    extern bool lssim_carto_frame_info(tui_rect *, unsigned *, unsigned *, bool *);
    frame(4);
    for (int f = 0; f < frames; f++) {
        const unsigned r = RND();
        lssim_carto_faults(f >= frames / 3 && f < 2 * frames / 3 ? 25 + (unsigned)(f % 4) * 25 : 0);
        if (f % 67 == 0) {                       /* every zoom, both ways */
            for (int z = 0; z < 24; z++) { ls_tui_router_key(LS_TK_WHEEL_UP, 0); if (f & 1) frame(1 + (int)(r % 3)); }
            for (int z = 0; z < 24; z++) { ls_tui_router_key(LS_TK_WHEEL_DOWN, 0); if (f & 1) frame(1 + (int)(r % 3)); }
            ls_map_zoom_by(8 + (int)(r % 9) - ls_map_zoom());
        } else if (f % 83 == 0) {                /* the corner four cells share, then around it */
            ls_map_center(corner_lat, corner_lon);
            for (int k = 0; k < 12; k++) { ls_tui_router_key((ls_tk_t)(LS_TK_UP + (k * 5 + (int)r) % 4), 0); frame(1 + k % 2); }
        } else if (f % 101 == 0) {               /* along an edge between two cells */
            ls_map_center(lat0 + JIT(0.2), corner_lon + JIT(0.0005));
            for (int k = 0; k < 10; k++) { ls_tui_router_key(k & 1 ? LS_TK_UP : LS_TK_DOWN, 0); frame(1); }
        } else if (f % 127 == 0) {               /* off the cells: nothing under the view, then back */
            ls_map_center(lat0 + 6.0 + JIT(2.0), lon0 + 9.0 + JIT(2.0));
            frame(3);
            ls_map_zoom_by((int)(r % 19) - ls_map_zoom());
            frame(3);
            ls_map_center(lat0, lon0);
        } else if (f % 149 == 0) {               /* an edge of the world */
            ls_map_center(r & 1 ? 84.9 : -84.9, r & 2 ? 179.99 : -179.99);
            frame(2);
            ls_map_center(lat0, lon0);
        } else if (f % 43 == 0) carto_look(looks[(f / 43) % 5]);
        else if (f % 181 == 0) { ls_carto_map_leave(); frame(1 + (int)(r % 4)); }
        else if (f % 59 == 0 && !getenv("LSSIM_MAP_LOOK")) ls_scr_map_force_view((f / 59) % 2 ? 3 + (int)(r % 3) : -1);
        else if (r % 6 == 0) ls_tui_router_key((ls_tk_t)(LS_TK_UP + r % 4), 0);
        else if (r % 6 == 1) ls_tui_router_key(r & 8 ? LS_TK_WHEEL_UP : LS_TK_WHEEL_DOWN, 0);
        else if (r % 6 == 2) ls_tui_router_key(LS_TK_CHAR, keys[r % (sizeof(keys) - 1)]);
        else if (r % 6 == 3) ls_map_center(lat0 + JIT(0.6), lon0 + JIT(0.6));
        /* the retry timers (5 s, 60 s) run out now and then */
        ls_shim_time_advance(f % 37 == 0 ? 6000000 : f % 331 == 0 ? 61000000 : 40000);
        frame(1);
    }
    /* The card is good again: within 30 s the map has to be back, fresh, at
       the place and zoom asked for. Anything else is a hang. */
    lssim_carto_faults(0);
    if (!getenv("LSSIM_MAP_LOOK")) ls_scr_map_force_view(-1);
    carto_look(4);
    ls_map_center(lat0, lon0);
    ls_map_zoom_by(13 - ls_map_zoom());
    bool fresh = false;
    for (int i = 0; i < 600 && !fresh; i++) {
        tui_rect area; unsigned z, gen;
        ls_shim_time_advance(50000);
        frame(1);
        fresh = lssim_carto_frame_info(&area, &z, &gen, &fresh) && fresh;
    }
    if (!fresh) { printf("carto stress: STUCK, no fresh map 30 s after the card recovered\n"); fflush(stdout); exit(3); }
#undef RND
#undef JIT
    printf("carto stress: ok, %d frames, %u card faults\n", frames, lssim_carto_fault_count());
}

/* LSSIM_CARTO_PERF=1: what a CartoCore picture costs, per zoom, in host
   microseconds: the worker (decode + raster, then paint + publish), the UI
   frame that takes a new picture and an idle UI frame; cold (a zoom just
   arrived at) and after a one-step pan. */
static int64_t perf_now_us(void);
static int cmp_u32(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return (x > y) - (x < y); }
static uint32_t median(uint32_t *v, int n) { if (n < 1) return 0; qsort(v, (size_t)n, sizeof(*v), cmp_u32); return v[n / 2]; }
static uint32_t s_cp_ui_us;
void lssim_tick_state(void);
static int64_t s_step_us;
static bool carto_perf_wait(unsigned *serial, uint32_t *worker_us)
{
    tui_surface *sf = ls_tui_surface();
    unsigned z; uint32_t a, b, c, d;
    *worker_us = 0;
    for (int i = 0; i < 400; i++) {
        if (s_step_us) ls_shim_time_advance(s_step_us);
        const int64_t t0 = perf_now_us();
        lssim_cartocore_pump();
        const int64_t t1 = perf_now_us();
        lssim_tick_state(); lssim_tone_tick();
        ls_input_drain();
        const unsigned now = lssim_carto_picture(&z, &a, &b, &c, &d) + lssim_carto_frame_serial();
        const int64_t t2 = perf_now_us();
        tui_frame_begin(sf);
        ls_tui_router_draw(sf);
        ls_tui_present();
        s_cp_ui_us = (uint32_t)(perf_now_us() - t2);
        if (now != *serial) { *serial = now; *worker_us = (uint32_t)(t1 - t0); return true; }
    }
    return false;
}
static void carto_perf(void)
{
    static const int zooms[] = { 6, 8, 10, 11, 12, 13, 14, 15, 16 };
    const bool picture = !getenv("LSSIM_CARTOCORE") || !strcmp(getenv("LSSIM_CARTOCORE"), "picture");
    unsigned serial = 0, z; uint32_t raster, paint, reads, bytes, worker;
    frame(6);
    serial = lssim_carto_picture(&z, &raster, &paint, &reads, &bytes) + lssim_carto_frame_serial();
    printf("carto perf (%s): host us\n zoom | cold worker raster paint reads kB  ui_take | pan worker raster paint reads  ui_take ui_idle\n", picture ? "picture" : "cells");
    for (size_t k = 0; k < sizeof(zooms) / sizeof(zooms[0]); k++) {
        if(getenv("LSSIM_NYC")) {
            if(zooms[k]!=15 && !getenv("LSSIM_CARTO_PERF_ALL")) continue;
            ls_map_center(40.7549,-73.984);
        }
        ls_map_zoom_by(zooms[k] - ls_map_zoom());
        if (!carto_perf_wait(&serial, &worker)) { printf(" z%-3d | no picture\n", zooms[k]); continue; }
        lssim_carto_picture(&z, &raster, &paint, &reads, &bytes);
        const uint32_t cold_worker = worker, cold_raster = raster, cold_paint = paint, cold_reads = reads, cold_kb = bytes / 1024u, cold_ui = s_cp_ui_us;
        for (int i = 0; i < 80 && !lssim_carto_idle(); i++) frame(1);  /* let prefetch settle */
        serial = lssim_carto_picture(&z, &raster, &paint, &reads, &bytes) + lssim_carto_frame_serial();
        uint32_t w[16], ra[16], pa[16], ui[16], idle[16], rd = 0; int n = 0;
        for (int i = 0; i < 16; i++) {
            if(getenv("LSSIM_NYC")) ls_tui_router_key(i & 1 ? LS_TK_LEFT : LS_TK_RIGHT,0);
            else ls_tui_router_key(i & 1 ? LS_TK_DOWN : LS_TK_RIGHT, 0);
            if (!carto_perf_wait(&serial, &worker)) break;
            lssim_carto_picture(&z, &raster, &paint, &reads, &bytes);
            w[n] = worker; ra[n] = raster; pa[n] = paint; ui[n] = s_cp_ui_us; rd += reads;
            uint32_t dummy; unsigned same = serial;
            (void)dummy;
            /* an idle frame: nothing asked, nothing new */
            { tui_surface *sf = ls_tui_surface(); const int64_t t = perf_now_us(); tui_frame_begin(sf); ls_tui_router_draw(sf); ls_tui_present(); idle[n] = (uint32_t)(perf_now_us() - t); }
            (void)same;
            n++;
            for (int j = 0; j < 30 && !lssim_carto_idle(); j++) frame(1);
            serial = lssim_carto_picture(&z, &raster, &paint, &reads, &bytes) + lssim_carto_frame_serial();
        }
        printf(" z%-3d | %6u %6u %6u %4u %5u %6u | %6u %6u %6u %4u %6u %6u  (n=%d)\n", zooms[k], cold_worker, cold_raster, cold_paint,
               cold_reads, cold_kb, cold_ui, median(w, n), median(ra, n), median(pa, n), n ? rd / (unsigned)n : 0, median(ui, n), median(idle, n), n);
    }
}
#endif

/* The archive is an argument now, so a freshly extracted one can be
   opened with the board's own reader before it is written to a card. That
   reader refuses compressed directories, oversized roots and fat leaves, and
   finding any of that out on the board costs a card swap. */
static const char *s_map_archive = LSSIM_PMTILES;

/* Fixed synthetic fixture, scaled only for the requested still-image scene. */
double lssim_map_scene_coord(double v,bool latitude) {
    const char *z=getenv("LSSIM_MAP_ZOOM"),*here=getenv("LSSIM_HERE");
    double centre=latitude?40.9047:-73.7567;
    /* The whole scene stands somewhere else: LSSIM_HERE=lat,lon. */
    double lat,lon;
    if(here && sscanf(here,"%lf,%lf",&lat,&lon)==2) return v-centre+(latitude?lat:lon);
    if(!z || !getenv("LSSIM_MAP_BUSY")) return v;
    double scale=ldexp(1.0,(getenv("LSSIM_CARTOCORE")?11:12)-atoi(z));
    return centre+(v-centre)*scale;
}
static void feed_map(void)
{
    if(getenv("LSSIM_NYC")) {
        if(!getenv("LSSIM_MAP_SOURCE") && !getenv("LSSIM_CARTOCORE") && !ls_map_open(s_map_archive)) exit(85);
        ls_map_center(40.7549,-73.984);
        return;
    }
    /* LSSIM_MAP_START: leave the map unplaced, as after a boot */
    const bool placed = !getenv("LSSIM_MAP_START");
    if (getenv("LSSIM_CARTOCORE")) { if (placed) ls_map_center(lssim_map_scene_coord(40.9047,true),lssim_map_scene_coord(-73.7567,false)); }
    else if (getenv("LSSIM_FIELD_GUARD") && !strcmp(getenv("LSSIM_FIELD_GUARD"),"missing"))
        ls_map_open("missing-archive.pmtiles");
    else if (ls_map_open(s_map_archive))
        { if (placed) ls_map_center(lssim_map_scene_coord(40.9047,true), lssim_map_scene_coord(-73.7567,false)); }
    else
        printf("lssim: no map archive at %s\n", s_map_archive);
    /* Markers and a drawn line, in a scratch file so a render never writes
       into the fixtures. */
    char marks[512];
    const char *tmp = getenv("TEMP");
    snprintf(marks, sizeof(marks), "%s/lssim_marks.txt", tmp ? tmp : ".");
    remove(marks);
    { char bak[520]; snprintf(bak, sizeof(bak), "%s.bak", marks); remove(bak); }     /* or the last simulator's marks come back */
    ls_marks_use_file(marks);
    ls_marks_add(lssim_map_scene_coord(40.9126,true), lssim_map_scene_coord(-73.7714,false), LS_MARK_CAMP, "BASE CAMP");
    ls_marks_add(lssim_map_scene_coord(40.8980,true), lssim_map_scene_coord(-73.7394,false), LS_MARK_HAZARD, "WASHOUT");
    ls_marks_add(lssim_map_scene_coord(40.8897,true), lssim_map_scene_coord(-73.7844,false), LS_MARK_WATER, NULL);
    ls_sketch_begin();
    ls_sketch_add_point(lssim_map_scene_coord(40.9126,true), lssim_map_scene_coord(-73.7714,false));
    ls_sketch_add_point(lssim_map_scene_coord(40.9074,true), lssim_map_scene_coord(-73.7594,false));
    ls_sketch_add_point(lssim_map_scene_coord(40.9011,true), lssim_map_scene_coord(-73.7514,false));
    ls_sketch_add_point(lssim_map_scene_coord(40.8980,true), lssim_map_scene_coord(-73.7394,false));
    ls_sketch_finish();
}

static void feed_pages(void)
{
    static const struct {
        uint32_t ric; uint8_t func; char type; uint16_t baud; const char *text;
    } SEED[] = {
        { 1234568, 0, 'A', 1200, "From: kitchen Re: table 9 the order is ready at the pass, please send someone over" },
        { 1180224, 3, 'A', 1200, "ORDER 208 READY AT THE PASS" },
        {  921604, 1, 'N', 1200, "5551234" },
        { 1234568, 0, '?',  512, "649(UU-*301(6  )4UU3-3)478--)3094U" },
        { 2201100, 2, 'T', 2400, "(tone)" },
        { 1180224, 3, 'A', 1200, "NET CONTROL 1900 LOCAL USUAL CHANNEL BRING A HANDHELD" },
    };
    const int64_t now = esp_timer_get_time();
    const int n = (int)(sizeof(SEED) / sizeof(SEED[0]));
    for (int i = 0; i < n; i++) {
        fm_page_t *pg = &FM.pages[FM.page_head];
        memset(pg, 0, sizeof(*pg));
        pg->ts_us    = now - (int64_t)(n - i) * 30 * 1000000LL;
        pg->address  = SEED[i].ric;
        pg->function = SEED[i].func;
        pg->type     = SEED[i].type;
        pg->baud     = SEED[i].baud;
        pg->protocol = FM_PAGE_PROTOCOL_POCSAG;
        snprintf(pg->text, sizeof(pg->text), "%s", SEED[i].text);
        FM.page_head = (FM.page_head + 1) % FM_PAGE_LOG_MAX;
        if (FM.page_count < FM_PAGE_LOG_MAX) FM.page_count++;
    }
}

/* Read the same wire IQ as the standalone replay, so weather screenshots
   exercise CPFSK, sync, RS and APDU parsing before they reach the screen. */
static uat_stream_t s_uat_replay;
static void replay_uat_down(const uat_fix_t *fix, void *user)
{
    (void)user;
    adsb_state_update_uat(fix, esp_timer_get_time());
}
static void replay_uat_up(const uint8_t *p, void *user)
{
    (void)user;
    uat_weather_uplink(p, esp_timer_get_time());
}
static void replay_uat(void)
{
    const char *path = getenv("LSSIM_UAT_IQ");
    if (!path || !path[0]) return;
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); exit(1); }
    uint8_t buffer[8192];
    uat_weather_reset();
    uat_stream_init(&s_uat_replay, replay_uat_down, replay_uat_up, NULL);
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), fp))) uat_stream_feed(&s_uat_replay, buffer, n);
    bool failed = ferror(fp) || s_uat_replay.have_i;
    fclose(fp);
    if (failed) { fprintf(stderr, "UAT IQ replay truncated or unreadable\n"); exit(1); }
    fprintf(stderr, "UAT replay: %lu down %lu up\n",
        (unsigned long)(s_uat_replay.stats.short_frames + s_uat_replay.stats.long_frames),
        (unsigned long)s_uat_replay.stats.uplink_frames);
}

/* MAP's 150-aircraft replay is private to that screen. Exercise the real
   ADS-B tracker with the same NYC traffic, including both priority tracks. */
static void feed_nyc_adsb(void)
{
    static const struct { char name[9]; int32_t lat, lon; int track, alt, kt, heli; } flights[] = {
#include "../nyc_air.inc"
    };
    adsb_state_init();
    const int64_t now = esp_timer_get_time();
    const int count = sizeof(flights) / sizeof(*flights);
    for (int i = count > ADSB_MAX_TRACKED ? count - ADSB_MAX_TRACKED : 0; i < count; i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(0xc00100u + i);
        assert(a);
        snprintf(a->callsign, sizeof(a->callsign), "%s", flights[i].name);
        a->altitude = flights[i].alt;
        a->velocity = flights[i].kt;
        a->heading = flights[i].track;
        a->emitter_tc = 4;
        a->emitter_ca = flights[i].heli ? 7 : 3;
        a->altitude_valid = a->heading_valid = a->velocity_valid = a->heading_is_track = a->pos_valid = true;
        a->sources = 1;
        a->source_seen_us[0] = a->last_seen_us = now;
        const double angle = a->heading * M_PI / 180., lat = flights[i].lat / 1e7;
        for (int k = 12; k >= 0; k--) {
            const double degrees = a->velocity * (k * 5.) / (3600 * 60);
            a->lat = lat - degrees * cos(angle);
            a->lon = flights[i].lon / 1e7 - degrees * sin(angle) / cos(lat * M_PI / 180.);
            a->pos_ts_us = now - k * 5000000LL;
            adsb_state_push_position(a);
        }
        const int sq = i == count - 2 ? 7700 : 1200;
        adsb_state_set_squawk(a, sq);
        adsb_state_set_squawk(a, sq);
        if (i == count - 1) adsb_select_set_icao(a->icao);
    }
}

static void feed_adsb(void)
{
    static const struct {
        uint32_t icao;
        const char *callsign;
        int alt, vel, hdg, vs;
        float lat, lon;
        bool pos_valid;
        int age_s;
    } SEED[] = {
        { 0xA1B2C3u, "UAL442",  34000, 460,  270,   0,  40.9521f, -73.7794f, true,   0 },
        { 0xA4C5D6u, "N914QT",   5500, 140,  185, -600,  40.8688f, -73.7994f, true,  12 },
        { 0xAABBCCu, "DAL118",  28000, 480,   95, 1200,  40.8584f, -73.7094f, true,  40 },
        { 0xA00777u, "",        1800,  90,   30,    0,   0.0f,    0.0f, false,   3 },
        { 0xA7E001u, "LIFE1",   1200, 110,  320,    0,  40.9157f, -73.8144f, true,  1 },
        { 0xA5FD03u, "FDX903",  21000, 390,  40, 1800,  40.8844f, -73.6944f, true,  2 },
        { 0xA77000u, "N55EM",   3500, 120,  140, -900,  40.9261f, -73.7344f, true,  1 },
    };
    /* Emitter categories, for the symbols: rotorcraft, heavy, light. */
    static const struct { uint32_t icao; uint8_t tc, ca; } CAT[] = {
        { 0xA1B2C3u, 4, 3 }, { 0xA7E001u, 4, 7 }, { 0xA5FD03u, 4, 5 }, { 0xA77000u, 4, 1 },
        { 0xA4C5D6u, 4, 1 },
    };
    adsb_state_init();
    float home_lat, home_lon;
    if (settings_get_home(&home_lat, &home_lon)) adsb_state_set_here(true, home_lat, home_lon);   /* the receive task's part */
    const int64_t now = esp_timer_get_time();
    for (unsigned i = 0; i < sizeof(SEED) / sizeof(SEED[0]); i++) {
        if (getenv("LSSIM_AIR_PICTURE") && i >= 2) break;
        adsb_aircraft_t *a = adsb_state_find_or_create(SEED[i].icao);
        if (!a) continue;
        snprintf(a->callsign, sizeof(a->callsign), "%s", SEED[i].callsign);
        a->altitude   = SEED[i].alt;
        a->velocity   = SEED[i].vel;
        a->heading    = SEED[i].hdg;
        a->vert_rate  = SEED[i].vs;
        a->lat        = lssim_map_scene_coord(SEED[i].lat,true);
        a->lon        = lssim_map_scene_coord(SEED[i].lon,false);
        a->pos_valid  = SEED[i].pos_valid;
        a->msg_count  = 40 + (int)i * 7;
        a->good_msg_count = a->msg_count - (int)i;
        a->crc_err_count  = (int)i;
        a->last_seen_us   = now - (int64_t)SEED[i].age_s * 1000000LL;
        a->sources        = 1;                 /* heard on 1090, like a real track */
        a->source_seen_us[0] = a->last_seen_us;
        a->pos_ts_us      = a->pos_valid ? a->last_seen_us : 0;
        if (getenv("LSSIM_AIR_PICTURE")) {
            a->lat = 1.017; a->lon = i ? 2.027 : 1.973;
            a->pos_valid = true; a->sources = 1u << i; a->pos_from = i;
            a->last_seen_us = a->pos_ts_us = now - (i+1)*3000000;
            a->source_seen_us[0] = 0; a->source_seen_us[i] = a->pos_ts_us;
            snprintf(a->callsign,sizeof(a->callsign),"TEST%u",(unsigned)i+1);
        }
        a->first_seen_us  = a->last_seen_us - 120 * 1000000LL;
        a->altitude_valid = a->velocity_valid = a->heading_valid = a->vert_rate_valid = true;
        a->heading_is_track = true;
        a->altitude_ts_us = a->velocity_ts_us = a->heading_ts_us =
            a->vert_rate_ts_us = a->last_seen_us;
        for (int k = 0; k < 32; k++)
            a->alt_history[k] = SEED[i].alt - 400 + k * 25;
        for (unsigned c = 0; c < sizeof(CAT) / sizeof(CAT[0]); c++)
            if (CAT[c].icao == a->icao) { a->emitter_tc = CAT[c].tc; a->emitter_ca = CAT[c].ca; }
        /* Where it has been: back along a gently turning track, a report
           every five seconds for the last hundred. */
        if (a->pos_valid) {
            const float lat = a->lat, lon = a->lon;
            const int64_t ts = a->pos_ts_us;
            for (int k = 20; k >= 1; k--) {
                const double hdg = (SEED[i].hdg + k * 2.5) * M_PI / 180.0;
                const double nm = SEED[i].vel * (k * 5.0) / 3600.0;
                a->lat = lat - (float)(nm * cos(hdg) / 60.0);
                a->lon = lon - (float)(nm * sin(hdg) / 60.0 / cos(lat * M_PI / 180.0));
                a->pos_ts_us = ts - (int64_t)k * 5000000LL;
                a->altitude = SEED[i].alt - SEED[i].vs * k * 5 / 60;
                adsb_state_push_position(a);
            }
            a->altitude = SEED[i].alt;
            a->lat = lat; a->lon = lon; a->pos_ts_us = ts;
            adsb_state_push_position(a);
        }
        if (a->icao == 0xA77000u) {
            const char *code = getenv("LSSIM_SQUAWK");
            int sq = code ? atoi(code) : 7700;
            adsb_state_set_squawk(a, sq);
            adsb_state_set_squawk(a, sq);
        }
        else if (a->pos_valid) { adsb_state_set_squawk(a, 1200 + (int)i); adsb_state_set_squawk(a, 1200 + (int)i); }
    }
    /* LSSIM_ADSB_FILL: every slot tracked, for a list that has to scroll. */
    if (getenv("LSSIM_ADSB_FILL")) {
        for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
            adsb_aircraft_t *a = adsb_state_find_or_create(0xB00000u + (uint32_t)i);
            if (!a) break;
            if (a->callsign[0]) continue;
            snprintf(a->callsign, sizeof(a->callsign), "FILL%02d", i);
            a->altitude = 2000 + i * 1500; a->altitude_valid = true;
            a->msg_count = 10 + i;
            a->last_seen_us = now - (int64_t)i * 1000000LL;
            a->first_seen_us = a->last_seen_us - 60 * 1000000LL;
            a->altitude_ts_us = a->last_seen_us;
        }
    }
    adsb_select_set_icao(SEED[0].icao);
    /* LSSIM_ADSB_RATE: a minute of a receiver that hears and decodes. */
    if (getenv("LSSIM_ADSB_RATE")) {
        extern const uint16_t *perf_history_bursts(void), *perf_history_good(void);
        uint16_t *b = (uint16_t *)perf_history_bursts(), *g = (uint16_t *)perf_history_good();
        for (int i = 0; i < 60; i++) {
            g[i] = (uint16_t)(20 + 14 * sin(i * 0.21) + (i * 7919) % 11);
            b[i] = (uint16_t)(300 + 90 * sin(i * 0.09) + (i * 104729) % 80);
        }
    }
}

/* Receive metadata fixtures reach the same symbol observer as firmware. */
static void seed_dmr(void)
{
    static const uint8_t sync[6] = {0xDF,0xF5,0x7D,0x75,0xDF,0x5D};
    static const uint8_t cach[2][3] = {{0x80,0x02,0x02},{0x88,0x00,0x20}};
    dmr_watch_reset();
    for (unsigned slot = 0; slot < 2; ++slot) {
        uint8_t frame[36];
        memcpy(frame, cach[slot], 3);
        dmr_lc_t lc = {.source = 1234567 + slot, .destination = slot ? 16777215 : 2051,
                       .service_options = slot ? 0x40 : 0};
        dmr_gen_burst(frame + 3, sync, 7, 1, &lc);
        for (unsigned i = 0; i < 288; i += 2) {
            unsigned hi = (frame[i/8] >> (7-i%8)) & 1;
            unsigned lo = (frame[i/8] >> (6-i%8)) & 1;
            dmr_watch_symbol(hi ? (lo ? -3600 : -1200) : (lo ? 3600 : 1200), 0, 2400, -2400);
        }
    }
}

/* -------------------------------------------------------------- driving -- */

/* State advances between frames, not only at seed time.

   Several things on this interface are only meaningful as a rate or a
   delta - the capture charts, the POCSAG tape - and a fixture that sets a
   counter once and leaves it draws them all as "nothing has happened
   since". That is a real layout, but it is the empty one, and -e already
   exists for looking at those. */
void lssim_tick_state(void);
#ifdef LS_CARTOCORE_HOST
void lssim_cartocore_pump(void);
#else
static void lssim_cartocore_pump(void) {}
#endif

/* How far the frozen clock moves between frames, in microseconds.

   Zero keeps the old behaviour exactly: the clock sits at 120 s and never
   moves, so every screenshot is reproducible.  That is also why anything
   driven by ls_motion_phase(), ls_fresh() or ls_map_motion renders as a
   single static instant here - those read esp_timer_get_time() rather than
   counting frames, so without this they cannot be seen at all except under
   -T, whose live clock is not reproducible.  Frame-counted animation
   (ls_anim, ls_notify, the keyboard cursor) never needed it. */
static int64_t s_step_us;

/* Reproducible 1 Hz moving-label regression, using the production ADS-B
 * store, projection, symbol/trail renderer and both map screens. */
static void label_track_tick(void) {
    /* LSSIM_ADSB_LEFT=1: five seconds in, every aircraft has flown out of range. */
    static bool left;
    if(getenv("LSSIM_ADSB_LEFT") && !left && esp_timer_get_time()>125000000) { left=true;adsb_state_init(); }
    if(!getenv("LSSIM_LABEL_TRACK")) return;
    static int64_t last;
    int64_t now=esp_timer_get_time();
    if(last && now-last<1000000) return;
    static unsigned step;
    if(!last) { adsb_state_init();adsb_select_set_icao(0); }
    last=now;
    adsb_aircraft_t *a=adsb_state_find_or_create(0xABC123);
    snprintf(a->callsign,sizeof(a->callsign),"STICKY1");
    a->lat=40.9094f;a->lon=-73.7474f-step*0.0005f;
    a->heading=260+(step%21);a->velocity=80;a->altitude=3000;
    a->pos_valid=true;a->pos_ts_us=a->last_seen_us=now;
    adsb_state_push_position(a);
    step++;
}

/* NOTES and FREQS work on scratch copies of their fixtures, so whatever a
   run types, imports, saves or trashes never reaches the fixtures themselves. */
static void sim_copy_file(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"), *b = a ? fopen(to, "wb") : NULL;
    char buf[4096]; size_t n;
    while (a && b && (n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
    if (a) fclose(a);
    if (b) fclose(b);
}

static const char *sim_copy(const char *from_dir, const char *dir)
{
#ifdef _WIN32
    mkdir("build"); mkdir("build/lssim_sdcard"); mkdir(dir);
#else
    mkdir("build", 0775); mkdir("build/lssim_sdcard", 0775); mkdir(dir, 0775);
#endif
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' && (!e->d_name[1] || e->d_name[1] == '.')) continue;
            char path[512]; snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            remove(path);
        }
        closedir(d);
    }
    d = opendir(from_dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' && (!e->d_name[1] || e->d_name[1] == '.')) continue;
            char from[512], to[512];
            snprintf(from, sizeof(from), "%s/%s", from_dir, e->d_name);
            snprintf(to, sizeof(to), "%s/%s", dir, e->d_name);
            sim_copy_file(from, to);
        }
        closedir(d);
    }
    return dir;
}

/* Each run has its notes to itself: two at the same time used to empty the
   folder under each other. LSSIM_NOTES_DIR names a folder that stays. */
static char s_notes_own[64];
static void sim_rmdir(const char *dir, int deep)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char path[512]; snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (remove(path) && deep) sim_rmdir(path, deep - 1);
    }
    closedir(d);
    rmdir(dir);
}
static void sim_notes_end(void) { sim_rmdir(s_notes_own, 2); }
static const char *sim_notes_dir(void)
{
    const char *named = getenv("LSSIM_NOTES_DIR");
    if (named && *named) return named;
    snprintf(s_notes_own, sizeof(s_notes_own), "build/lssim_notes_%ld", (long)getpid());
    atexit(sim_notes_end);
    return s_notes_own;
}

/* The FREQS card and the recordings are a run's own as well. LSSIM_FREQS_DIR
   names a folder that stays, for a test that reads the banks afterwards. */
static char s_freqs_own[64], s_calls_own[64];
static void sim_freqs_end(void) { sim_rmdir(s_freqs_own, 2); }
static void sim_calls_end(void) { sim_rmdir(s_calls_own, 2); }
static const char *sim_freqs_dir(void)
{
    const char *named = getenv("LSSIM_FREQS_DIR");
    if (named && *named) return named;
    snprintf(s_freqs_own, sizeof(s_freqs_own), "build/lssim_freqs_%ld", (long)getpid());
    atexit(sim_freqs_end);
    return s_freqs_own;
}

static bool calls_fixture, calls_only;
static int calls_spread=1;      /* FREQS spreads them over the day */
bool call_archive_card_space(uint64_t *total,uint64_t *free) {
    *total=8000000000ULL;*free=getenv("LSSIM_CALLS_LOW")?100000000ULL:3900000000ULL;return true;
}
static void seed_calls(bool empty) {
    /* Optional fixed epoch for reproducible before/after pixel comparisons. */
    const char *epoch=getenv("LSSIM_CALLS_TIME");
    const time_t fixture_time=epoch?(time_t)strtoll(epoch,NULL,10):time(NULL);
    if(!*s_calls_own) { snprintf(s_calls_own,sizeof(s_calls_own),"build/lssim_calls_%ld",(long)getpid());atexit(sim_calls_end); }
    const char *calls_root=s_calls_own;
    _mkdir("build");_mkdir(calls_root);char dir[256];snprintf(dir,sizeof(dir),"%s/20261008",calls_root);_mkdir(dir);
    call_archive_init();call_archive_set_option(CALL_OPT_DAYS,0);
    /* A small trunked system's last hour and a half, newest first, with one
       NOAA weather recording from FM among them. */
    static const struct { unsigned tg, unit, ms, ago_s; } CALLS[] = {
        {2104,3301118, 9400,  64}, {1041, 220158,14200, 190}, {1041, 220311, 6100, 251},
        {   0,      0,30000, 540}, {3301,4410027,21500, 731}, {2110,3302240, 4800, 905},
        {1043, 220158,33000,1322}, {2104,3301118, 7700,1861}, {4005,6602001,12300,2655},
        {1041, 220402,18900,3480}, {2110,3302240, 3200,4511}, {5120,9900120,41000,5790},
    };
    for(int i=0;i<(empty?0:12);i++) {
        char path[320];snprintf(path,sizeof(path),"%s/1200%02d_%d.wav",dir,i,i+42);
        FILE *f=fopen(path,"wb");if(!f)continue;
        const bool fm=!CALLS[i].tg;
        uint8_t h[44];unsigned rate=fm?16000:8000;unsigned bytes=rate*2*CALLS[i].ms/1000;call_wav_header(h,rate,bytes);fwrite(h,1,44,f);
        for(unsigned n=0;n<bytes;n++)fputc(0,f);
        fclose(f);
        char meta[328];snprintf(meta,sizeof(meta),"%s.meta",path);f=fopen(meta,"w");
        if(f){fprintf(f,"%lld,%u,%u,%u,%u,%u,0,0,0",(long long)fixture_time-(long long)CALLS[i].ago_s*calls_spread,CALLS[i].ms,fm?162550000:851262500,CALLS[i].tg,CALLS[i].unit,rate);fclose(f);}
    }
    for(int i=0;i<3;i++)call_archive_test_pump(calls_root);
    if(calls_only)return;
    void lssim_seed_p25_calls(void);
    if(!empty)lssim_seed_p25_calls();
    ls_calls_open("P25");calls_fixture=true;
}
/* The recordings on the card, with no page open on them. */
void lssim_seed_saved(void) { calls_only=true; seed_calls(false); }
/* Capture every presented frame, including worker stalls and failed renders. */
static void capture_frame(void) {
    if (getenv("LSSIM_LAYER_TRACE")) {
        tui_rect r = {0};
        bool pixels = ls_tui_image_now(&r, NULL, NULL, NULL, NULL);
        printf("layer %s %s %d %d %d %d\n", ls_tui_screen_name(ls_tui_screen_current()),
               ls_tui_image_ring_state(NULL, NULL, NULL) ? "ring" : pixels ? "image" : "cells",
               r.x, r.y, r.w, r.h);
    }
    /* Every presented frame as a picture, for looking at animation. */
    {
        const char *d = getenv("LSSIM_FRAMES");
        static unsigned n;
        char p[1024];
        if (d) { snprintf(p, sizeof(p), "%s/%04u.bmp", d, n++); write_bmp(p); }
    }
    /* Opt-in invariant for every presented frame, including app openings and
       OPTIONS. Spaces are painted cells too: check background, not text. */
    if (getenv("LSSIM_STATUS_AUDIT")) {
        tui_surface *sf = ls_tui_surface();
        const int pad = ls_tui_corner_pad(0);
        for (int x = pad; x < sf->w - pad; x++) {
            if (!sf->front[x].ch || TUI_ATTR_BG(sf->front[x].attr) != TUI_CYAN) {
                fprintf(stderr, "unpainted status cell %d on %s\n", x,
                        ls_tui_screen_name(ls_tui_screen_current()));
                exit(2);
            }
        }
    }
#ifdef LS_CARTOCORE_HOST
    const char *dir=getenv("LSSIM_CAPTURE_FRAMES");if(!dir) return;
    const char *every=getenv("LSSIM_CAPTURE_EVERY");
    static unsigned presented;
    unsigned period=every?(unsigned)atoi(every):1;
    if(period<1) period=1;
    if(++presented%period) return;
    extern bool lssim_carto_frame_info(tui_rect *,unsigned *,unsigned *,bool *);
    static unsigned number;char path[1024];tui_rect area;unsigned z,generation;bool fresh;
    bool ready=lssim_carto_frame_info(&area,&z,&generation,&fresh);
    if(getenv("LSSIM_LABEL_TRACK")) {
        extern bool ls_map_air_label_trace(uint32_t,int [6]);
        int trace[6];
        if(ls_map_air_label_trace(0xABC123,trace)) {
            snprintf(path,sizeof(path),"%s/%04u.track",dir,number);
            FILE *t=fopen(path,"w");assert(t);
            fprintf(t,"%d %d %d %d %d %d\n",trace[0],trace[1],trace[2],trace[3],trace[4],trace[5]);
            fclose(t);
        }
    }
    snprintf(path,sizeof(path),"%s/%04u.bmp",dir,number);if(write_bmp(path)) { fprintf(stderr,"cannot write %s\n",path); exit(1); }
    snprintf(path,sizeof(path),"%s/%04u.cells",dir,number++);
    FILE *f=fopen(path,"wb");assert(f);
    fprintf(f,"%d %d %u %u %d %d %d %d\n",ready,fresh,z,generation,area.x,area.y,area.w,area.h);
    tui_surface *sf=ls_tui_surface();
    if(ready) for(int y=area.y;y<area.y+area.h;y++) for(int x=area.x;x<area.x+area.w;x++) {
        tui_cell c=sf->front[y*sf->w+x];
        fputc(c.ch&255,f);fputc((c.ch>>8)&255,f);fputc(c.attr,f);
    }
    fclose(f);
#endif
}
/* LSSIM_PERF=FILE: every frame's cost and its shown cells, for the desktop
   feed benchmark (what a frame costs to build, how much of it changed, what
   the board's encoder then sends). A '#name' token in -x labels what follows.
   Records: "LSPF", u16 cols, u16 rows, u32 draw us, u32 present us, u8 the
   changed rows are known, 64 bytes of them (ls_tui_front_rows_take), the
   picture's rect (4 x i16) and serial (u32), then the cells; "LSPL" + 32
   bytes of label. LSSIM_ROWS_AUDIT=1 alone only checks, on every frame, that
   no row changed without ls_tui saying so, and exits 2 when one did. */
static FILE *s_perf_file;
static bool s_perf_input;
static bool s_perf_on, s_rows_audit;
static int64_t perf_now_us(void)
{
    struct timespec ts;
#ifdef TIME_UTC
    timespec_get(&ts, TIME_UTC);
#else
    /* MinGW's C library has no C11 timespec_get: without this lssim did not
       build on Windows, and every SDK test that runs an app in it failed. */
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
static void perf_label(const char *name)
{
    char label[32] = {0};
    if (!s_perf_file) return;
    snprintf(label, sizeof(label), "%s", name);
    fwrite("LSPL", 1, 4, s_perf_file);
    fwrite(label, 1, sizeof(label), s_perf_file);
}
/* "LSPI", before a frame's LSPF: what the picture layer of the feed reads.
   u32 flags (1 a picture, 2 ring, 4 pan, 8 its pixels follow, 16 the frame
   answers input), i32 w, h, x0,
   y0, u32 serial, ring epoch, columns, rows, pan epoch, i32 pan left, top,
   u32 ground, u32 cell w, h, u32 glass bytes + the bits, u32 n + n x (u16
   glyph, u8 halo, w*h coverage) for glass glyphs not written before, then
   the pixels when they differ from the last ones written. */
static void perf_picture(const tui_surface *sf)
{
    static uint16_t *last;
    static size_t last_n;
    static uint8_t seen[8192];
    tui_rect ir = {0};
    const uint16_t *src = NULL;
    int32_t g[4] = {0};
    uint32_t u[8] = {0}, flags = s_perf_input ? 16 : 0, cell[2];
    int w = 0, h = 0, x0 = 0, y0 = 0, cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    cell[0] = (uint32_t)cw; cell[1] = (uint32_t)ch;
    if (ls_tui_image_now(&ir, &src, &w, &h, &u[0]) && src) {
        flags |= 1;
        ls_tui_image_ring_offset(&x0, &y0);
        if (ls_tui_image_ring_state(&u[1], &u[2], &u[3])) flags |= 2;
        uint16_t ground = 0;
        int32_t pl = 0, pt = 0;
        if (ls_tui_image_pan_state(&u[4], &pl, &pt, &ground)) flags |= 4;
        u[5] = (uint32_t)pl; u[6] = (uint32_t)pt; u[7] = ground;
        g[0] = w; g[1] = h; g[2] = x0; g[3] = y0;
        const size_t n = (size_t)w * h;
        if (n != last_n || !last || memcmp(last, src, n * 2)) {
            free(last); last = malloc(n * 2); last_n = n;
            memcpy(last, src, n * 2);
            flags |= 8;
        }
    }
    fwrite("LSPI", 1, 4, s_perf_file);
    fwrite(&flags, 4, 1, s_perf_file);
    fwrite(g, 4, 4, s_perf_file);
    fwrite(u, 4, 8, s_perf_file);
    fwrite(cell, 4, 2, s_perf_file);
    size_t gn = 0;
    const uint8_t *glass = ls_tui_glass_now(&gn);
    if (!glass) gn = 0;
    const uint32_t gn32 = (uint32_t)gn;
    fwrite(&gn32, 4, 1, s_perf_file);
    if (gn) fwrite(glass, 1, gn, s_perf_file);
    uint32_t fresh = 0;
    const long at = ftell(s_perf_file);
    fwrite(&fresh, 4, 1, s_perf_file);
    for (size_t i = 0; gn && i < (size_t)sf->w * sf->h; i++) {
        const uint16_t glyph = (uint16_t)sf->front[i].ch;
        if (!(glass[i >> 3] >> (i & 7) & 1) || (seen[glyph >> 3] >> (glyph & 7) & 1)) continue;
        seen[glyph >> 3] |= (uint8_t)(1 << (glyph & 7));
        uint8_t mask[1024] = {0};
        bool halo = false;
        ls_tui_glass_mask(glyph, mask, &halo);
        fwrite(&glyph, 2, 1, s_perf_file); fputc(halo, s_perf_file);
        fwrite(mask, 1, (size_t)cw * ch, s_perf_file);
        fresh++;
    }
    if (fresh) {
        fseek(s_perf_file, at, SEEK_SET);
        fwrite(&fresh, 4, 1, s_perf_file);
        fseek(s_perf_file, 0, SEEK_END);
    }
    if (flags & 8) fwrite(src, 2, (size_t)w * h, s_perf_file);
}
static void perf_frame(int64_t draw_us, int64_t present_us)
{
    static tui_cell *prev;
    static int pw, ph;
    tui_surface *sf = ls_tui_surface();
    uint8_t rows[64];
    const bool known = ls_tui_front_rows_take(rows, sizeof(rows));
    const size_t n = (size_t)sf->w * sf->h;
    if (known && prev && pw == sf->w && ph == sf->h) {
        for (int r = 0; r < sf->h; r++)
            if (!(rows[r >> 3] >> (r & 7) & 1) &&
                memcmp(prev + (size_t)r * sf->w, sf->front + (size_t)r * sf->w, (size_t)sf->w * sizeof(tui_cell))) {
                fprintf(stderr, "lssim: row %d changed and ls_tui_front_rows_take did not say so\n", r);
                exit(2);
            }
    }
    if (!prev || pw != sf->w || ph != sf->h) {
        free(prev);
        prev = malloc(n * sizeof(tui_cell));
        pw = sf->w; ph = sf->h;
    }
    const bool rows_ok = known && prev != NULL;
    if (prev) memcpy(prev, sf->front, n * sizeof(tui_cell));
    if (!s_perf_file) return;
    tui_rect ir = {0};
    const uint16_t *isrc = NULL;
    int iw = 0, ih = 0;
    uint32_t iser = 0;
    if (!ls_tui_image_now(&ir, &isrc, &iw, &ih, &iser)) { ir = (tui_rect){0}; iser = 0; }
    perf_picture(sf);
    const uint16_t dim[2] = {(uint16_t)sf->w, (uint16_t)sf->h};
    const uint32_t us[2] = {(uint32_t)draw_us, (uint32_t)present_us};
    const uint8_t k = rows_ok;
    const int16_t rect[4] = {(int16_t)ir.x, (int16_t)ir.y, (int16_t)ir.w, (int16_t)ir.h};
    fwrite("LSPF", 1, 4, s_perf_file);
    fwrite(dim, 2, 2, s_perf_file);
    fwrite(us, 4, 2, s_perf_file);
    fwrite(&k, 1, 1, s_perf_file);
    fwrite(rows, 1, sizeof(rows), s_perf_file);
    fwrite(rect, 2, 4, s_perf_file);
    fwrite(&iser, 4, 1, s_perf_file);
    fwrite(sf->front, sizeof(tui_cell), n, s_perf_file);
}
/* LSSIM_HEAP: a start's record of what each step took, then the sampler. */
static void lssim_heap_tick(void)
{
    static const char *const STEP[] = { "reset", "nvs", "display", "storage", "radio", "usb", "wireless", "ui" };
    if (!ls_vitals_mark_count()) for (unsigned i = 0; i < sizeof(STEP) / sizeof(STEP[0]); i++) ls_vitals_mark(STEP[i]);
    ls_vitals_tick(esp_timer_get_time());
    /* LSSIM_PACK="percent,mA,left mAh,full mAh": a battery to draw. */
    extern void ls_shim_gauge(const ls_gauge_t *g);
    int pc, ma, left, full;
    const char *pack = getenv("LSSIM_PACK");
    if (pack && sscanf(pack, "%d,%d,%d,%d", &pc, &ma, &left, &full) == 4) {
        const ls_gauge_t g = { .present = true, .millivolts = 3960, .milliamps = (int16_t)ma, .percent = (uint8_t)pc,
                               .remaining_mah = (uint16_t)left, .full_mah = (uint16_t)full, .charging = ma > 0, .plugged = ma > 0 };
        ls_shim_gauge(&g);
    }
}
static void frame(int n)
{
    if (s_slide_held) return;
    tui_surface *sf = ls_tui_surface();
    static bool perf_asked;
    if (!perf_asked) {
        perf_asked = true;
        s_rows_audit = getenv("LSSIM_ROWS_AUDIT") != NULL;
        if (getenv("LSSIM_PERF")) s_perf_file = fopen(getenv("LSSIM_PERF"), "wb");
        s_perf_on = s_rows_audit || s_perf_file;
    }
    if (s_perf_on) {
        for (int i = 0; i < n; i++) {
        if (getenv("LSSIM_HEAP")) lssim_heap_tick();
            if (s_step_us) ls_shim_time_advance(s_step_us);
            lssim_cartocore_pump();
            lssim_tick_state(); lssim_tone_tick();
            if (s_tmach_now) ls_tm_service(s_tmach_now);
            label_track_tick();
            for (int k = 0; k < 4; k++) ls_notes_io_step();
            ls_exp_service();
            ls_lap_poll();
            ls_input_drain();
            const int64_t t0 = perf_now_us();
            tui_frame_begin(sf);
            if (ls_desk_enabled()) ls_desk_draw(sf);
            else ls_tui_router_draw(sf);
            const int64_t t1 = perf_now_us();
            ls_tui_present();
            const int64_t t2 = perf_now_us();
            capture_frame();
            perf_frame(t1 - t0, t2 - t1);
        }
        return;
    }
    for (int i = 0; i < n; i++) {
        if (s_step_us) ls_shim_time_advance(s_step_us);
        if (getenv("LSSIM_HEAP")) lssim_heap_tick();
        lssim_cartocore_pump();
        lssim_tick_state(); lssim_tone_tick();
        if (s_tmach_now) ls_tm_service(s_tmach_now);
        label_track_tick();
        /* The notes store's worker, which on the board is the field I/O task. */
        for (int k = 0; k < 4; k++) ls_notes_io_step();
        /* The experiments worker, which on the board is its own task. */
        ls_exp_service();
        air_skip();
        { void lssim_rfs_tick(void); lssim_rfs_tick(); }
        ls_lap_poll();
        ls_input_drain();
        tui_frame_begin(sf);
        if (ls_desk_enabled()) ls_desk_draw(sf);
        else ls_tui_router_draw(sf);
        ls_tui_present();
        ls_slide_tick();
        while (ls_slide_step()) if (s_slide_steps && !--s_slide_steps) { s_slide_held = true; break; }
        capture_frame();
    }
}



#include "ls_rf_panel.h"
#include "ls_picker.h"
static const ls_rf_panel_t *receiver_panel;
void lssim_tray(const ls_rf_panel_t *p) { receiver_panel=p; }
static int map_open,map_depth,map_height,map_bottom;
void lssim_map_tray(int open,int depth,int height,int bottom)
{
    map_open=open; map_depth=depth; map_height=height; map_bottom=bottom;
}

static bool sample_lost;
bool ls_touch_cancel_take(void) { bool lost=sample_lost; sample_lost=false; return lost; }

static int poll_sample(int x,int y,int down)
{
    ls_tui_touch_t tap;
    s_finger_x=x; s_finger_y=y; s_finger_down=down;
    uint32_t before=ls_tui_touch_drags(NULL,NULL,NULL,NULL);
    if (ls_tui_touch_poll(&tap)) {
        ls_tui_router_touch(tap.col,tap.row);
        return 1;
    }
    int a,b,c,d;
    if (before!=ls_tui_touch_drags(&a,&b,&c,&d)) ls_tui_router_drag(a,b,c,d);
    return 0;
}

#include "ls_back_path.h"

/* A replay can keep the screen stopped while the independent recognizer
   continues to receive samples. This deliberately skips frame-side touch. */
static void replay_back(FILE *in, int width, int height, int block_ms)
{
    ls_back_path_t path = {0};
    const bool repeat = getenv("LSSIM_BACK_REPEAT") != NULL;
    const int app = ls_tui_screen_current();
    bool held = false;
    int64_t until = 0, pending = 0;
    int dt, x, y, n;
    while (fscanf(in, "%d%d%d%d", &dt, &x, &y, &n) == 4) {
        ls_shim_time_advance(dt);
        const int64_t now = esp_timer_get_time();
        const bool down = n > 0, first = down && !held;
        if (first) until = now + (int64_t)block_ms * 1000;
        const bool eligible = ls_tui_screen_direct_back() &&
            (!first || (y >= LS_BACK_EDGE && y < height - LS_BACK_EDGE));
        const ls_back_result_t result = ls_back_path_sample(&path, first, down,
            eligible, n < 0 || n > 1, x, y, now);
        if (result == LS_BACK_ACCEPT && !pending) pending = now;
        held = down;
        if (now >= until && pending) {
            const char *before = ls_tui_screen_name(ls_tui_screen_current());
            const bool handled = ls_tui_router_key(LS_TK_ESC, 0);
            const char *after = ls_tui_screen_name(ls_tui_screen_current());
            printf("back replay %dx%d %s -> %s handled=%d dispatch_us=%lld\n",
                   width, height, before, after, handled, (long long)(now - pending));
            pending = 0;
            if (repeat && ls_tui_screen_current() != app) ls_tui_screen_show(app);
            frame(1);
        }
    }
}

/* Each record is elapsed us, position on the upright glass and number of
   contacts. -1 drops the source. Read one record per simulated UI frame. */
static void replay_fingers(const char *file)
{
    extern void ls_touch_frame(const ls_touch_contact_t *,unsigned);
    FILE *in=fopen(file,"r");
    if (!in || (!ls_slide_on() && !ls_slide_start())) {
        fprintf(stderr,"need sample file and slides\n");
        exit(2);
    }
    int w,h,cw,ch,ox,oy,dt,x,y,n,sx=0,sy=0,i=0;
    int turn=ls_tui_turned(&w,&h);
    const char *back_block = getenv("LSSIM_BACK_BLOCK_MS");
    if (back_block) {
        replay_back(in, w, h, atoi(back_block));
        fclose(in);
        return;
    }
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    ls_tui_pixel_to_grid(0,0,&ox,&oy);
    ox=(turn==1?w-1:0)-ox; oy=(turn==2?h-1:0)-oy;
    printf("glass %d %d %d %d %d %d\n",w,h,cw,ch,ox,oy);
    bool sheet=false,held=false,settling=false;
    int64_t step=s_step_us;
    s_step_us=0;
    ls_tui_touch_set_source(finger_sample);
    const bool live=getenv("LSSIM_TRAY_LIVE")!=NULL;
    const bool tray_probe=getenv("LSSIM_TRAY_PROBE")!=NULL;
    if (getenv("LSSIM_TRAY_UNCACHED")) ls_tui_tray_fast(false);
    while (fscanf(in,"%d%d%d%d",&dt,&x,&y,&n)==4) {
        s_panel_sample=i+1;
        const int64_t started=perf_now_us();
        ls_shim_time_advance(dt);
        int64_t now=esp_timer_get_time();
        int tapped=0;
        int a=turn==1?y:turn==2?h-1-y:x, b=turn==1?w-1-x:turn==2?x:y;
        ls_touch_contact_t pts[2]={{.id=0,.x=a,.y=b},{.id=1,.x=a+10,.y=b-40}};
        ls_touch_frame(pts,n>0?n:0);
        if (n<0) {
            sample_lost=true;
            poll_sample(a,b,0);
        } else {
            ls_tui_touch_set_source(finger_sample);
            if (n && !held) { sx=a; sy=b; sheet=ls_slide_down(a,b,now); }
            else if (sheet) {
                ls_sg_t res=n?ls_slide_move(a,b,now):ls_slide_up(now);
                if (res==LS_SG_APP) { sheet=false; poll_sample(sx,sy,1); }
            }
            if (!sheet) tapped=poll_sample(a,b,n>0);
            else if (!n) { settling=ls_slide_step(); sheet=false; }
        }
        const bool moving=sheet || settling;
        if (settling && !n && !held) settling=ls_slide_step();
        held=n>0;
        if (live) ls_wf_source_pump();
        if (moving) {
            if (s_perf_on) perf_frame(0,perf_now_us()-started);
            capture_frame();
        } else {
            frame(1);
            if (tray_probe) {
                const ls_tui_tray_cost_t cost=ls_tui_tray_cost();
                printf("tray-frame %d %u %u %u\n",i,cost.moving,cost.frozen,cost.rows);
            }
        }
        const ls_rf_panel_t *p=receiver_panel;
        printf("sample %d %d %d %d %d %d %d %d %d %d %d %d %d\n",i,tapped,
            sheet || ls_slide_side()>=0,p?p->open:map_open,p?p->depth:map_depth,
            p?p->height:map_height,p?p->bottom:map_bottom,p?p->first:0,p?p->pages:1,
            p?p->gain.setting:0,p?p->adjusting:0,p?p->boundary:0,ls_picker_active());
        if (p && !n && p->open) for (int k=0;k<p->count;k++) {
            const ls_rf_key_t *key=p->keys+k;
            tui_rect r=key->box;
            if (r.h) printf("box %d %d %d %d %d %s %s\n",k,r.x,r.y,r.w,r.h,key->label,key->value);
        }
        if (getenv("LSSIM_PULL")) {
            char path[512];
            snprintf(path,sizeof path,"%s/%03d.bmp",getenv("LSSIM_PULL"),i);
            if (write_bmp(path)) exit(2);
        }
        i++;
    }
    fclose(in);
    ls_tui_touch_set_source(NULL);
    s_step_us=step;
}

#ifdef LSSIM_PROF
/* Build with -DLSSIM_PROF -finstrument-functions (bench/build-pg): per
   function self time over the timed frames, by address; resolve with nm.
   LSSIM_PROF=FILE names the dump. */
#define NIF __attribute__((no_instrument_function))
typedef struct { void *fn; double self; double incl; unsigned calls; } prof_ent;
static prof_ent s_pe[8192];
static struct { void *fn, *site; unsigned n; } s_pc[16384];
static struct { void *fn; double t0, child; } s_ps[512];
static int s_pd;
static bool s_prof_on;
int main(int, char **);
static double s_tsc_us;
static double prof_now(void) NIF;
static double prof_now(void) { return (double)__builtin_ia32_rdtsc(); }
void __cyg_profile_func_enter(void *fn, void *site) NIF;
void __cyg_profile_func_enter(void *fn, void *site)
{
    if (s_prof_on) {
        unsigned h = (unsigned)((((size_t)fn >> 2) ^ ((size_t)site * 40503u)) * 2654435761u) & 16383;
        while (s_pc[h].fn && (s_pc[h].fn != fn || s_pc[h].site != site)) h = (h + 1) & 16383;
        s_pc[h].fn = fn; s_pc[h].site = site; s_pc[h].n++;
    }
    if (!s_prof_on || s_pd >= 511) { if (s_prof_on) s_pd++; return; }
    s_ps[s_pd].fn = fn; s_ps[s_pd].child = 0; s_ps[s_pd].t0 = prof_now();
    s_pd++;
}
void __cyg_profile_func_exit(void *fn, void *site) NIF;
void __cyg_profile_func_exit(void *fn, void *site)
{
    (void)site; (void)fn;
    if (!s_prof_on) return;
    if (s_pd > 511) { s_pd--; return; }
    if (s_pd <= 0) return;
    s_pd--;
    const double dt = prof_now() - s_ps[s_pd].t0;
    void *f = s_ps[s_pd].fn;
    unsigned h = (unsigned)(((size_t)f >> 2) * 2654435761u) & 8191;
    while (s_pe[h].fn && s_pe[h].fn != f) h = (h + 1) & 8191;
    s_pe[h].fn = f; s_pe[h].calls++; s_pe[h].incl += dt; s_pe[h].self += dt - s_ps[s_pd].child;
    if (s_pd > 0) s_ps[s_pd - 1].child += dt;
}
static double s_c0, s_u0, s_cal;
static void prof_toggle(bool on) NIF;
static void prof_toggle(bool on)
{
    if (on && !s_c0) { s_c0 = prof_now(); s_u0 = (double)perf_now_us(); }
    s_prof_on = on;
}
static void prof_dump(int frames)
{
    s_cal = (prof_now() - s_c0) / ((double)perf_now_us() - s_u0);   /* ticks per us, wall incl. everything */
    const char *p = getenv("LSSIM_PROF");
    FILE *f = fopen(p ? p : "prof.txt", "w");
    if (!f) return;
    fprintf(f, "main %p frames %d\n", (void *)&main, frames);
    for (int i = 0; i < 8192; i++)
        if (s_pe[i].fn) fprintf(f, "%p %.3f %.3f %u\n", s_pe[i].fn, s_pe[i].self / frames / s_cal, s_pe[i].incl / frames / s_cal, s_pe[i].calls);
    for (int i = 0; i < 16384; i++)
        if (s_pc[i].fn) fprintf(f, "C %p %p %u\n", s_pc[i].fn, s_pc[i].site, s_pc[i].n);
    fclose(f);
}
#define PROF_ON(b) prof_toggle(b)
#else
#define PROF_ON(b) ((void)0)
#define prof_dump(n) ((void)0)
#endif

uint64_t lssim_wd_wall_us(void) { return (uint64_t)perf_now_us(); }
void lssim_wd_measure_begin(void);
void lssim_wd_measure_frame(bool drawing);
void lssim_wd_measure_end(void);

static void time_frames(int n, bool moving)
{
    tui_surface *sf = ls_tui_surface();

    /* One outside the timing: the first draw of a screen fills caches that
       every later frame hits, and averaging it in reports a steady state
       nobody is ever in. */
    lssim_tick_state(); lssim_tone_tick();
    ls_input_drain();
    tui_frame_begin(sf);
    ls_tui_router_draw(sf);
    ls_tui_present();capture_frame();

    /* The whole batch, not each frame. clock() on Windows advances in steps
       of about sixteen milliseconds, so a per-frame reading of anything
       under that is either zero or one tick - which reports a frame as free
       or as forty times its cost, and never as what it is. */
    /* LSSIM_COSTROW=name: per-frame timing, one line "COST name ..." with the
       median and p95 of draw and present (us), cells changed per frame, and
       how many frames changed nothing at all (work the screen could skip). */
    const char *costrow = getenv("LSSIM_COSTROW");
    const bool wd_timing = getenv("LSSIM_WD_TIMING") != NULL;
    /* Exercise the entire travel of the grip during a timed batch.
       Keep the RF fixture and clock identical to the stationary run. */
    int travel = getenv("LSSIM_TRAY_TRAVEL") ? atoi(getenv("LSSIM_TRAY_TRAVEL")) : 0;
    int grid_w, grid_h, cell_w, cell_h;
    ls_tui_geometry(&grid_w, &grid_h, &cell_w, &cell_h);
    if (travel >= grid_h || travel < 0) travel = 0;
    int64_t wd_frame_max = 0, wd_worker_max = 0;
#ifdef LS_CARTOCORE_HOST
    unsigned wd_picture = 0;
    uint32_t wd_raster_max = 0, wd_paint_max = 0, wd_read_max = 0, wd_bytes_max = 0;
#endif
    if (wd_timing) lssim_wd_measure_begin();
    double *cd = costrow ? calloc((size_t)n, sizeof(double)) : NULL;
    double *cp = costrow ? calloc((size_t)n, sizeof(double)) : NULL;
    double *cc = costrow ? calloc((size_t)n, sizeof(double)) : NULL;
    tui_cell *cprev = costrow ? malloc((size_t)sf->w * sf->h * sizeof(tui_cell)) : NULL;
    if (cprev) memcpy(cprev, sf->front, (size_t)sf->w * sf->h * sizeof(tui_cell));
    int c_same = 0;
    double c_same_us = 0, c_all_us = 0;
    const clock_t t0 = clock();
    for (int i = 0; i < n; i++) {

        if (s_step_us) ls_shim_time_advance(s_step_us);
        if (travel) {
            const int phase = i % (travel*2);
            const int row = grid_h - 1 - (phase <= travel ? phase : travel*2-phase);
            ls_tui_touch_remote(grid_w/2,row,grid_w/2*cell_w+cell_w/2,row*cell_h+cell_h/2,true);
        }
        if (moving) ls_tui_router_key((i & 1) ? LS_TK_RIGHT : LS_TK_LEFT, 0);
        const int64_t worker_start = wd_timing ? perf_now_us() : 0;
        lssim_cartocore_pump();
        if (wd_timing) {
            const int64_t elapsed = perf_now_us() - worker_start;
            if (elapsed > wd_worker_max) wd_worker_max = elapsed;
#ifdef LS_CARTOCORE_HOST
            unsigned z;
            uint32_t raster, paint, reads, bytes;
            const unsigned picture = lssim_carto_picture(&z, &raster, &paint, &reads, &bytes);
            if (picture && picture != wd_picture) {
                wd_picture = picture;
                if (raster > wd_raster_max) wd_raster_max = raster;
                if (paint > wd_paint_max) wd_paint_max = paint;
                if (reads > wd_read_max) wd_read_max = reads;
                if (bytes > wd_bytes_max) wd_bytes_max = bytes;
            }
#endif
        }
        lssim_tick_state(); lssim_tone_tick();
        ls_lap_poll();
        ls_input_drain();
        const int64_t q0 = costrow || wd_timing ? perf_now_us() : 0;
        if (wd_timing) lssim_wd_measure_frame(true);
        PROF_ON(true);
        tui_frame_begin(sf);
        ls_tui_router_draw(sf);
        PROF_ON(false);
        if (wd_timing) lssim_wd_measure_frame(false);
        const int64_t q1 = costrow ? perf_now_us() : 0;
        ls_tui_present();
        const int64_t q2 = costrow || wd_timing ? perf_now_us() : 0;
        if (wd_timing && q2 - q0 > wd_frame_max) wd_frame_max = q2 - q0;
        capture_frame();
        if (cprev) {
            const size_t nc = (size_t)sf->w * sf->h;
            int ch = 0;
            for (size_t k = 0; k < nc; k++) if (memcmp(&cprev[k], &sf->front[k], sizeof(tui_cell))) ch++;
            memcpy(cprev, sf->front, nc * sizeof(tui_cell));
            cd[i] = (double)(q1 - q0); cp[i] = (double)(q2 - q1); cc[i] = ch;
            c_all_us += cd[i] + cp[i];
            if (!ch) { c_same++; c_same_us += cd[i] + cp[i]; }
        }
    }
    if (wd_timing) {
        printf("WD frame_max_us=%lld map_worker_turn_max_us=%lld\n", (long long)wd_frame_max, (long long)wd_worker_max);
#ifdef LS_CARTOCORE_HOST
        printf("WD map_picture=%u raster_max_us=%u paint_max_us=%u reads_max=%u read_bytes_max=%u\n",
               wd_picture, wd_raster_max, wd_paint_max, wd_read_max, wd_bytes_max);
#endif
        lssim_wd_measure_end();
    }
    prof_dump(n);
    /* LSSIM_IDLE=0|1: the UI loop's pacing over 30 simulated seconds, with the
       idle gate (1) or the plain 40 ms period (0). One line "IDLE name ..." with
       loops, presents that changed the glass, identical frames and the host cpu
       time of draw + present per simulated second. */
    if (getenv("LSSIM_IDLE")) {
        const int gate = atoi(getenv("LSSIM_IDLE"));
        ls_idle_t g; memset(&g, 0, sizeof(g));
        int64_t simt = 0, period = 40000;
        double cpu = 0; long loops = 0, changed = 0;
        while (simt < 30000000) {
            ls_shim_time_advance(period);
            simt += period;
            lssim_cartocore_pump(); lssim_tick_state(); ls_lap_poll(); ls_input_drain();
            const int64_t q0 = perf_now_us();
            tui_frame_begin(sf); ls_tui_router_draw(sf); ls_tui_present();
            cpu += (double)(perf_now_us() - q0);
            loops++;
            const bool clean = ls_tui_present_clean();
            if (!clean) changed++;
            period = (gate ? ls_idle_period(&g, clean, false, 40) : 40) * 1000;
        }
        printf("IDLE %s gate %d loops/s %.1f changed/s %.1f identical_pct %.0f cpu_us_per_s %.0f\n",
               getenv("LSSIM_COSTROW") ? getenv("LSSIM_COSTROW") : "?", gate, loops / 30.0,
               changed / 30.0, 100.0 * (loops - changed) / loops, cpu / 30.0);
        if (getenv("LSSIM_WHY")) ls_tui_changes_print();
    }
    if (cprev) {
        double *a[3] = {cd, cp, cc};
        double med[3], p95[3];
        for (int j = 0; j < 3; j++) {
            for (int x = 1; x < n; x++) { double v = a[j][x]; int y = x - 1; while (y >= 0 && a[j][y] > v) { a[j][y + 1] = a[j][y]; y--; } a[j][y + 1] = v; }
            med[j] = a[j][n / 2]; p95[j] = a[j][(int)(n * 0.95)];
        }
        uint32_t h = 2166136261u;
        for (size_t k = 0; k < (size_t)sf->w * sf->h; k++) { h = (h ^ sf->front[k].ch) * 16777619u; h = (h ^ sf->front[k].attr) * 16777619u; }
#ifdef LS_CARTOCORE_HOST
        if(getenv("LSSIM_NYC")) {
            extern void ls_map_nyc_stats(void);
            extern size_t lssim_peak_psram(void);
            ls_map_nyc_stats();
            printf("NYC carto PSRAM peak %zu\n",lssim_peak_psram());
        }
#endif
        printf("COST %s grid %dx%d draw_med %.0f draw_p95 %.0f pres_med %.0f pres_p95 %.0f chg_med %.0f chg_p95 %.0f same_pct %.0f wasted_pct %.0f hash %08x\n",
               costrow, sf->w, sf->h, med[0], p95[0], med[1], p95[1], med[2], p95[2],
               100.0 * c_same / n, c_all_us > 0 ? 100.0 * c_same_us / c_all_us : 0.0, h);
    }
    const double us = (double)(clock() - t0) * 1e6 / CLOCKS_PER_SEC;
    printf("lssim: %d %s frames  %.0f us/frame  (%.1f ms total)\n",
           n, moving ? "moving" : "still", us / (n > 0 ? n : 1), us / 1000.0);

    /* And where the map's share of it went, when there is a map. */
    ls_map_stats_t ms;
    ls_map_stats(&ms);
    if (ms.tiles_wanted > 0)
        printf("lssim: last map render  %d/%d tiles  fetch %lu us  "
               "raster %lu us  total %lu us\n",
               ms.tiles_drawn, ms.tiles_wanted,
               (unsigned long)ms.fetch_us, (unsigned long)ms.raster_us,
               (unsigned long)ms.render_us);
    if (ms.tiles_wanted > 0)
        printf("lssim: geometry scratch peak %d points of 65536\n",
               ms.scratch_peak);
}

static int app_by_id(const char *id)
{
    id = ls_app_canonical_id(id);
    for (int i = 0; i < N_APPS; i++)
        if (strcmp(APPS[i].id, id) == 0) return i;
    return -1;
}

/* Named keys, because half this interface is not reachable without them. */

static bool named_key(const char *name, ls_tk_t *out)
{
    static const struct { const char *name; ls_tk_t key; } NAMES[] = {
        { "left",  LS_TK_LEFT  }, { "right", LS_TK_RIGHT },
        { "up",    LS_TK_UP    }, { "down",  LS_TK_DOWN  },
        { "enter", LS_TK_ENTER }, { "esc",   LS_TK_ESC   },
        { "tab",   LS_TK_TAB   }, { "mic",   LS_TK_MIC   },
        { "backspace", LS_TK_BACKSPACE },
        { "f1", LS_TK_F1 }, { "f2", LS_TK_F2 }, { "f3", LS_TK_F3 }, { "f4", LS_TK_F4 }, { "f5", LS_TK_F5 },
        { "f8", LS_TK_F8 }, { "f9", LS_TK_F9 }, { "f10", LS_TK_F10 }, { "f11", LS_TK_F11 },
        { "home", LS_TK_HOME }, { "end", LS_TK_END }, { "pgup", LS_TK_PGUP }, { "pgdn", LS_TK_PGDN },
        { "ins", LS_TK_INSERT }, { "del", LS_TK_DELETE },
    };
    for (unsigned i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++)
        if (!strcmp(name, NAMES[i].name)) { *out = NAMES[i].key; return true; }
    return false;
}

/* The desk's input as the board gets it: queued and drained, so a screen can
   ask what is being delivered (ls_input_current). M<n> in a -x script holds
   modifiers down for what follows (1 Shift, 2 Alt, 4 Ctrl). */
static uint8_t s_sim_mods;
static void desk_in(const ls_input_ev_t *ev)
{
    ls_input_ev_t e = *ev;
    e.mods = s_sim_mods;
    ls_input_post(&e);
    ls_input_drain();
}
static void desk_key_in(ls_tk_t k, char ch)
{
    const ls_input_ev_t e = {.kind = LS_IEV_KEY_DOWN, .source = LS_ISRC_LOCAL, .clicks = 1, .key = (uint16_t)k, .ch = ch};
    desk_in(&e);
}

static void usage(void)
{
    printf("lssim - render the real TUI to an image\n\n");
    printf("  lssim <app> [options]\n\n");
    printf("  calls     embedded CALLS with sample recordings (LSSIM_CALLS_LOW=1 for guard)\n");
    printf("  apps      ");
    for (int i = 0; i < N_APPS; i++) printf("%s ", APPS[i].id);
    printf("\n");
    printf("  -o FILE   output BMP (default sim.bmp)\n");
    printf("  -r FILE   load a .sub into RECORD replay without transmitting\n");
    printf("  -l        clockwise landscape (default portrait)\n");
    printf("  --ccw     counter-clockwise landscape\n");
    printf("  --tft     HI8561 panel with camera hole\n");
    printf("  --tab5    M5Stack Tab5 720x1280, landscape (add -p for portrait)\n");
    printf("  --no-tabs the old top tabs hidden, as the board ships\n");
    printf("  --corep4x M5Stack CoreP4X 480x480 with slide controls (-x `t `b `l `r `t120 `pX:Y `-)\n");
    printf("  -t NAME   theme by name\n");
    printf("  -D        Daylight: black on white over the theme\n");
    printf("  --ev HEX one term ev batch (24-byte records), delivered before -k\n");
    printf("  -k KEYS   feed characters to the screen, one per frame\n");
    printf("  -K NAMES  feed named keys, comma separated, one per frame:\n");
    printf("            left,right,up,down,enter,esc,tab,mic  (before -k)\n");
    printf("  -x SCRIPT comma separated, in order, after -K and -k:\n");
    printf("            COL:ROW taps a cell, +text types it (_ is space),\n");
    printf("            @name presses a named key, ~N waits N frames\n");
    printf("  -f N      frames to settle (default 3)\n");
    printf("  -d        also print the cell grid as text\n");
    printf("  --term    live in this terminal (VT); --feed: the cell feed on stdout,\n");
    printf("            console words on stdin (LakeShark Studio's run panel)\n");
    printf("  -e        empty: no radio, no map - the idle branches\n");
    printf("  -n TEXT   post a notification banner, to look at it;\n");
    printf("            -f then counts frames into the banner's own life\n");
    printf("  -F N      font index: 0=10x17, 1=9x16, 2=15x26, 3=8x14, 4=7x13\n");
    printf("  -m FILE   a .pmtiles archive instead of the fixture\n");
    printf("  -g FILE   load a GPX route into MAP and COMPASS\n");
    printf("  -T N      time N frames of this screen and print us/frame\n");
    printf("  -P N      the same, panning between frames\n");
    printf("  -A MS     advance the clock MS per frame, so time-based\n");
    printf("            animation moves (default 0: one frozen instant)\n");
    printf("  -a ACTION call one board action as an SD app would, e.g. \"store.open dice\"\n");
    printf("  -C        census: enter every screen, count the value and\n");
    printf("            action tables, exit 1 on a refusal or too little room\n");
    printf("  LSSIM_LANG=uk draws the interface in Ukrainian\n");
    printf("  LSSIM_ACARS=1 seeds FM with decoded ACARS messages\n");
    printf("  LSSIM_SAME=1 seeds FM with a quiet test and a tornado warning\n");
    printf("  LSSIM_NXDN=1|enc a call on NXDN48 (P25 key 6, n)  LSSIM_CHANNELS=1 a saved scan list\n");
    printf("  LSSIM_DMR=1 seeds clear/encrypted repeater calls (P25 key 6)\n");
    printf("  LSSIM_JOURNAL=N seeds JOURNAL with N entries\n");
    printf("  LSSIM_TONE=1..258 seeds a detected receive tone in FM\n");
    printf("  LSSIM_HF=usb|lsb|am|sam|cw seeds shortwave in FM (AM mode on the HF chain)\n");
    printf("  LSSIM_UAT_IQ=FILE.cu8 decodes recorded/synthetic 978 IQ before rendering\n");
    printf("  LSSIM_RS41=1 seeds EXPERIMENTS and MAP with sonde flight tracks\n");
    printf("  LSSIM_AIR=<seconds> gives the experiments made-up signals to decode, and runs that long before the shot\n");
    printf("  LSSIM_AIS=1 seeds FM and MAP with receive-only vessels\n");
    printf("  LSSIM_APRS=1 seeds FM and MAP with stations, weather and messages\n");
}

/* lssim play REC OUT: a recording from the board ('tui rec', gathered by
   tools/ls_record.py) drawn frame by frame through this same renderer, as
   raw RGB24 at the panel's native size, for ffmpeg. The file is a text
   line "LSREC1 cols rows landscape font theme daylight", then each frame as
   cols*rows pairs of (character, attribute) bytes; LSREC3 follows them with
   the upper half of every character code; LSREC2 (see
   tools/ls_record.py) adds the map pictures and each frame's glass bits.
   Off the glass is black. */
static int play(const char *in, const char *out)
{
    FILE *f = fopen(in, "rb");
    if (!f) { printf("lssim: cannot read %s\n", in); return 1; }
    char head[160];
    if (!fgets(head, sizeof(head), f)) { fclose(f); return 1; }
    int cols, rows, landscape, font, daylight, version = 0, nimages = 0;
    char theme[40];
    if (sscanf(head, "LSREC%d %d %d %d %d %39s %d", &version, &cols, &rows, &landscape, &font, theme,
               &daylight) != 7 || version < 1 || version > 3) {
        printf("lssim: %s is not a recording\n", in);
        fclose(f);
        return 1;
    }
    /* LSREC2 adds the pictures behind image cells (the map), then each
       frame's glass bits and which picture it shows. */
    typedef struct { tui_rect r; int w, h; uint16_t *px; } rec_image_t;
    rec_image_t *images = NULL;
    const char *ni = strstr(head, " images ");
    if (version >= 2 && ni) nimages = atoi(ni + 8);
    if (nimages > 0) images = calloc((size_t)nimages, sizeof(*images));
    for (int i = 0; i < nimages && images; i++) {
        int16_t d[6];
        if (fread(d, sizeof(d), 1, f) != 1) { nimages = i; break; }
        images[i].r = tui_rect_make(d[0], d[1], d[2], d[3]);
        images[i].w = d[4]; images[i].h = d[5];
        images[i].px = malloc((size_t)d[4] * d[5] * 2);
        if (!images[i].px || fread(images[i].px, 2, (size_t)d[4] * d[5], f) != (size_t)d[4] * d[5]) {
            nimages = i; break;
        }
    }
    ls_shim_time_set(120000000);
    ls_tui_set_font_index(font);
    ls_tui_set_corner_radius(CORNER_R);
    if (!ls_tui_begin(landscape ? NATIVE_H : NATIVE_W, landscape ? NATIVE_W : NATIVE_H)) {
        fclose(f);
        return 1;
    }
    ls_tui_set_rotation_cw(true);
    for (char *c = theme; *c; c++) if (*c == '_') *c = ' ';     /* names with spaces travel with underscores */
    const ls_tui_theme_t *t = ls_tui_theme_by_name(theme);
    if (t) ls_tui_set_theme(t);
    if (daylight) ls_tui_set_daylight(true);
    int gc, gr;
    ls_tui_geometry(&gc, &gr, NULL, NULL);
    if (gc != cols || gr != rows) {
        printf("lssim: the board's grid is %dx%d, this one %dx%d\n", cols, rows, gc, gr);
        fclose(f);
        return 1;
    }
    FILE *o = fopen(out, "wb");
    if (!o) { fclose(f); return 1; }
    const size_t cells = (size_t)cols * rows;
    uint8_t *raw = malloc(cells * 2);
    uint8_t *rgb = malloc((size_t)NATIVE_W * NATIVE_H * 3);
    tui_surface *sf = ls_tui_surface();
    const size_t gbytes = (cells + 7) / 8;
    uint8_t *glass = malloc(gbytes);
    int frames = 0;
    while (raw && rgb && glass && fread(raw, 1, cells * 2, f) == cells * 2) {
        for (size_t i = 0; i < cells; i++) { sf->back[i].ch = (char)raw[2 * i]; sf->back[i].attr = raw[2 * i + 1]; }
        if (version >= 3) {                 /* the codes' upper halves: dots and box lines */
            if (fread(raw, 1, cells, f) != cells) break;
            for (size_t i = 0; i < cells; i++) sf->back[i].ch = (int16_t)((sf->back[i].ch & 0xFF) | raw[i] << 8);
        }
        if (version >= 2) {
            int32_t pic = -1;
            if (fread(glass, 1, gbytes, f) != gbytes || fread(&pic, sizeof(pic), 1, f) != 1) break;
            if (pic >= 0 && pic < nimages) {
                ls_tui_image(images[pic].r, images[pic].px, images[pic].w, images[pic].h, (uint32_t)pic + 1);
                for (size_t i = 0; i < cells; i++)
                    if (glass[i >> 3] >> (i & 7) & 1) ls_tui_glass((int)(i % (size_t)cols), (int)(i / (size_t)cols));
            } else {
                ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
            }
        }
        ls_tui_present();capture_frame();
        for (int y = 0; y < NATIVE_H; y++)
            for (int x = 0; x < NATIVE_W; x++) {
                uint8_t *px = rgb + ((size_t)y * NATIVE_W + x) * 3;
                if (off_glass(x, y)) { px[0] = px[1] = px[2] = 0; continue; }
                const uint16_t p = g_fb[(size_t)y * NATIVE_W + x];
                px[0] = (uint8_t)(((p >> 11) & 0x1F) * 255 / 31);
                px[1] = (uint8_t)(((p >> 5) & 0x3F) * 255 / 63);
                px[2] = (uint8_t)((p & 0x1F) * 255 / 31);
            }
        fwrite(rgb, 1, (size_t)NATIVE_W * NATIVE_H * 3, o);
        frames++;
    }
    free(raw); free(rgb); free(glass);
    for (int i = 0; i < nimages && images; i++) free(images[i].px);
    free(images);
    fclose(o); fclose(f);
    printf("lssim: %d frames, %dx%d, %s\n", frames, NATIVE_W, NATIVE_H, landscape ? "landscape" : "portrait");
    return frames ? 0 : 1;
}

/* LSSIM_FEED_OUT=FILE: the screen as one full update of the cell feed, the
   records ls_rterm.c's cells_render sends ('G', 'P', then 'C' and 'X' runs),
   raw and unframed, for driving web/screen.js headless
   (bench/tools/desk_font_shots.py). Cells are keyed as cell_key does. */
typedef struct { uint8_t *b; size_t n, cap; } feed_buf;
static void feed_put(feed_buf *k, int c)
{
    if (k->n == k->cap) {
        const size_t cap = k->cap ? k->cap * 2 : 65536;
        uint8_t *nb = realloc(k->b, cap);
        if (!nb) return;
        k->b = nb;
        k->cap = cap;
    }
    k->b[k->n++] = (uint8_t)c;
}
static void feed_u16(feed_buf *k, unsigned v) { feed_put(k, (int)(v & 0xFF)); feed_put(k, (int)(v >> 8 & 0xFF)); }
static unsigned feed_565(uint32_t c) { return (c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F); }
static bool feed_records(feed_buf *k)
{
    tui_surface *sf = ls_tui_surface();
    const int cols = sf->w, n = sf->w * sf->h;
    uint32_t *top = calloc((size_t)n, sizeof(uint32_t)), *bot = calloc((size_t)n, sizeof(uint32_t));
    uint8_t *kind = calloc((size_t)n, 1);
    if (!top || !bot || !kind) { free(top); free(bot); free(kind); return false; }
    size_t gn = 0;
    const uint8_t *glass = ls_tui_glass_now(&gn);
    tui_rect r = {0};
    const uint16_t *src = NULL;
    int w = 0, h = 0, x0 = 0, y0 = 0;
    uint32_t serial = 0;
    const bool img = ls_tui_image_now(&r, &src, &w, &h, &serial) && src && r.x >= 0 && r.y >= 0 &&
                     r.x + r.w <= cols && r.y + r.h <= sf->h;
    if (img) { ls_tui_image_ring_offset(&x0, &y0); ls_vt_sample_image(r, cols, src, w, h, x0, y0, top, bot); }
    for (int i = 0; i < n; i++) {
        const int ch = sf->front[i].ch < 0 ? sf->front[i].ch & 0xFF : sf->front[i].ch;
        if (!img || !tui_rect_contains(r, i % cols, i / cols)) continue;
        if (ch == 0xB0) kind[i] = 1;
        else if (glass && (size_t)(i >> 3) < gn && (glass[i >> 3] >> (i & 7) & 1)) kind[i] = 2;
    }
    const ls_tui_theme_t *th = ls_tui_theme_effective(ls_tui_get_theme(), ls_tui_daylight());
    int fi = 0, cw = 0, chh = 0;
    for (; fi < ls_tui_font_count() - 1; fi++) if (ls_tui_font_at(fi) == ls_tui_font()) break;
    ls_tui_geometry(NULL, NULL, &cw, &chh);
    feed_put(k, 'G'); feed_u16(k, (unsigned)cols); feed_u16(k, (unsigned)sf->h);
    feed_put(k, fi); feed_put(k, cw); feed_put(k, chh);
    feed_put(k, 'P');
    for (int i = 0; i < 16; i++) feed_u16(k, th->palette[i]);
    for (int i = 0; i < n;) {
        const bool special = kind[i] != 0;
        int j = i;
        while (j < n && (kind[j] != 0) == special && j - i < 4096) j++;
        feed_put(k, special ? 'X' : 'C'); feed_u16(k, (unsigned)i); feed_u16(k, (unsigned)(j - i));
        for (int t = i; t < j; t++) {
            const int ch = sf->front[t].ch < 0 ? sf->front[t].ch & 0xFF : sf->front[t].ch;
            feed_u16(k, (unsigned)(uint16_t)ch); feed_put(k, sf->front[t].attr);
            if (!special) continue;
            feed_put(k, kind[t]);
            if (kind[t] == 1) { feed_u16(k, feed_565(top[t])); feed_u16(k, feed_565(bot[t])); }
            else {
                const uint32_t a = top[t], b = bot[t];
                const uint32_t m = ((a >> 16 & 255) + (b >> 16 & 255)) / 2 << 16 |
                                   ((a >> 8 & 255) + (b >> 8 & 255)) / 2 << 8 | ((a & 255) + (b & 255)) / 2;
                feed_u16(k, feed_565(m)); feed_u16(k, 0);
            }
        }
        i = j;
    }
    free(top); free(bot); free(kind);
    return true;
}
static int write_feed(const char *path)
{
    feed_buf k = {0};
    FILE *f = fopen(path, "wb");
    if (!f || !feed_records(&k)) { printf("lssim: cannot write %s\n", path); if (f) fclose(f); free(k.b); return 1; }
    fwrite(k.b, 1, k.n, f);
    fclose(f);
    free(k.b);
    tui_surface *sf = ls_tui_surface();
    int fi = 0;
    for (; fi < ls_tui_font_count() - 1; fi++) if (ls_tui_font_at(fi) == ls_tui_font()) break;
    printf("lssim: feed %dx%d font %d -> %s\n", sf->w, sf->h, fi, path);
    return 0;
}
/* lssim --feed: the same records for every frame, for lssim_feed_run. */
static size_t feed_now(const uint8_t **out)
{
    static feed_buf k;
    k.n = 0;
    if (!feed_records(&k)) return 0;
    *out = k.b;
    return k.n;
}

/* `lssim atlas -o lsfont.bin`: every glyph of every font, drawn by the
   board's own renderer and read back as coverage, for a viewer that draws
   cells itself (the cell feed, web/screen.js). Layout: "LSF2", a font count,
   a u16 glyph count, then per font its cell width and height and the glyphs
   of w*h bytes (0 = background, 255 = ink): codes 0-255, braille
   U+2800-28FF, box lines U+2500-257F, then the shapes (ls_box.h). */
static int font_atlas(const char *out)
{
    FILE *f = fopen(out, "wb");
    if (!f) { printf("lssim: cannot write %s\n", out); return 1; }
    const int nf = ls_tui_font_count();
    const int NG = LS_BOX_ATLAS_GLYPHS;
    fwrite("LSF2", 1, 4, f);
    fputc(nf, f);
    fputc(NG & 0xFF, f);
    fputc(NG >> 8, f);
    for (int fi = 0; fi < nf; fi++) {
        ls_tui_set_font_index(fi);
        NATIVE_W = 2000;           /* 129 columns of the widest font; g_fb holds 2000 x 1020 */
        NATIVE_H = 1000;
        CORNER_R = 0;
        ls_tui_set_corner_radius(0);
        if (!ls_tui_begin(NATIVE_W, NATIVE_H)) { printf("lssim: begin failed\n"); fclose(f); return 1; }
        int cols = 0, rows = 0, cw = 0, ch = 0;
        ls_tui_geometry(&cols, &rows, &cw, &ch);
        const ls_tui_theme_t *th = ls_tui_theme_effective(ls_tui_get_theme(), ls_tui_daylight());
        int ink = 15, ground = 0;                         /* the most and least green: the widest ramp */
        for (int i = 0; i < 16; i++) {
            if (((th->palette[i] >> 5) & 63) > ((th->palette[ink] >> 5) & 63)) ink = i;
            if (((th->palette[i] >> 5) & 63) < ((th->palette[ground] >> 5) & 63)) ground = i;
        }
        const int gi = (th->palette[ink] >> 5) & 63, gb = (th->palette[ground] >> 5) & 63;
        tui_surface *sf = ls_tui_surface();
        for (int i = 0; i < cols * rows; i++) sf->back[i] = (tui_cell){' ', (uint8_t)(ground << 4 | ground)};
        if (cols < 130 || rows < 2 + (NG / 64 + 1) * 2) { printf("lssim: grid %dx%d too small\n", cols, rows); fclose(f); return 1; }
        for (int g = 0; g < NG; g++) {
            const int code = g < 256 ? g : g < 512 ? 0x2800 + g - 256 : g < 640 ? 0x2500 + g - 512
                           : g - 640 < LS_BOX_SHAPE_N ? LS_BOX_SHAPES[g - 640] : ' ';
            sf->back[(2 + (g / 64) * 2) * cols + 1 + (g % 64) * 2] = (tui_cell){(int16_t)code, (uint8_t)(ground << 4 | ink)};
        }
        ls_tui_invalidate();
        ls_tui_present();
        fputc(cw, f);
        fputc(ch, f);
        uint8_t *cov = malloc((size_t)cw * ch);
        for (int g = 0; g < NG; g++) {
            const int col = 1 + (g % 64) * 2, row = 2 + (g / 64) * 2;
            int x0 = -1, y0 = -1, c = 0, r = 0;      /* the cell's first pixel, found the way a tap is */
            for (int y = 0; y < NATIVE_H && y0 < 0; y++)
                if (ls_tui_pixel_to_cell(col * cw + cw / 2, y, &c, &r) && r == row) y0 = y;
            for (int x = 0; x < NATIVE_W && x0 < 0; x++)
                if (ls_tui_pixel_to_cell(x, y0 + 1, &c, &r) && c == col) x0 = x;
            for (int y = 0; y < ch; y++)
                for (int x = 0; x < cw; x++) {
                    const int gp = (g_fb[(size_t)(y0 + y) * NATIVE_W + x0 + x] >> 5) & 63;
                    int a = gi != gb ? (gp - gb) * 255 / (gi - gb) : 0;
                    cov[y * cw + x] = (uint8_t)(a < 0 ? 0 : a > 255 ? 255 : a);
                }
            fwrite(cov, 1, (size_t)cw * ch, f);
        }
        free(cov);
        printf("lssim: font %d %dx%d, ink %d ground %d\n", fi, cw, ch, ink, ground);
    }
    fclose(f);
    printf("lssim: atlas -> %s\n", out);
    return 0;
}

#if defined(LS_SWIPE_TRIAL)
/* What the board's `slide` says of a menu on its way out. */
static void say_stray(void)
{
    if (ls_big_looked) printf("stray %lu of %lu\n", (unsigned long)ls_big_stray, (unsigned long)ls_big_looked);
}
#endif

/* lssim_unload.c: every app module out of memory and back. */
void lssim_unload_begin(void);
int lssim_unload_run(void (*frame)(int));
int main(int argc, char **argv)
{
    void ls_lap_sim_loader_check(void);
    ls_lap_sim_loader_check();
    lssim_unload_begin();
    if (argc < 2) { usage(); return 1; }
#ifdef LS_CARTOCORE_HOST
    if (argc == 3 && !strcmp(argv[1], "atlas-check")) {
        extern int lssim_atlas_checks(const char *);
        return lssim_atlas_checks(argv[2]);
    }
#endif
    if (!strcmp(argv[1], "play")) {
        if (argc < 4) { printf("lssim play REC OUT.rgb\n"); return 1; }
        return play(argv[2], argv[3]);
    }

    const char *want = argv[1];
    const char *out = "sim.bmp";
    const char *theme = NULL;
    const char *keys = NULL;
    const char *events = NULL;
    const char *navkeys = NULL;
    const char *taps = NULL;
    const char *notice = NULL;
    const char *replay_path = NULL;
    bool landscape = false;
    bool clockwise = true;
    bool portrait_forced = false;
    bool dump = false;
    bool term = false;
    bool feed = false;
    bool empty = false;
    bool daylight = false;              /* */
    int font = 0;
    const char *maparc = NULL, *route_path = NULL;
    int settle = 3;
    int timed = 0;
    bool moving = false;
    bool census = false;
    const char *act_line = NULL;        /* -a "NAME [ARG]": one board action, as an app calls it */

    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) theme = argv[++i];
        else if (!strcmp(argv[i], "--ev") && i + 1 < argc) events = argv[++i];
        else if (!strcmp(argv[i], "-k") && i + 1 < argc) keys = argv[++i];
        else if (!strcmp(argv[i], "-K") && i + 1 < argc) navkeys = argv[++i];
        else if (!strcmp(argv[i], "-x") && i + 1 < argc) taps = argv[++i];
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) notice = argv[++i];
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) replay_path = argv[++i];
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) settle = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-l")) landscape = true;
        else if (!strcmp(argv[i], "--ccw")) { landscape = true; clockwise = false; }
        else if (!strcmp(argv[i], "--tft")) s_tft = true;
        else if (!strcmp(argv[i], "--tab5")) { s_tab5 = true; landscape = true; }
        else if (!strcmp(argv[i], "--corep4x")) s_corep4x = lssim_rsel_m5 = true;
        else if (!strcmp(argv[i], "--no-tabs")) ls_tui_screen_hide_tabs(true);
        else if (!strcmp(argv[i], "-p")) portrait_forced = true;
        else if (!strcmp(argv[i], "-d")) dump = true;
        else if (!strcmp(argv[i], "--term")) term = true;
        else if (!strcmp(argv[i], "--feed")) feed = true;
        else if (!strcmp(argv[i], "-e")) empty = true;
        else if (!strcmp(argv[i], "-C")) census = true;
        else if (!strcmp(argv[i], "-a") && i + 1 < argc) act_line = argv[++i];
        else if (!strcmp(argv[i], "-D")) daylight = true;
        else if (!strcmp(argv[i], "-F") && i + 1 < argc)
            font = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) maparc = argv[++i];
        else if (!strcmp(argv[i], "-g") && i + 1 < argc) route_path = argv[++i];
        else if (!strcmp(argv[i], "-A") && i + 1 < argc)
            s_step_us = (int64_t)atoi(argv[++i]) * 1000;
        else if (!strcmp(argv[i], "-T") && i + 1 < argc) timed = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-P") && i + 1 < argc) {
            timed = atoi(argv[++i]);
            moving = true;
        }
        else { usage(); return 1; }
    }

    if (!strcmp(want, "atlas")) return font_atlas(strcmp(out, "sim.bmp") ? out : "lsfont.bin");
    const bool splash = !strcmp(want, "splash");
    /* lssim desk: the desktop shell over every app, as a Nano's 'desk on'. */
    const bool desk = !strcmp(want, "desk");
    const int idx = app_by_id(splash || desk || (!strncmp(want, "lock", 4) && strcmp(want, "locker")) ? "home" : !strcmp(want,"calls")?"p25":want);
    if (idx < 0) { printf("lssim: no app '%s'\n", want); usage(); return 1; }

    /* Before begin, which is where the cell size becomes the grid.

       Every layout in this program sizes itself from the rect it is handed,
       so a smaller cell should mean more of them and nothing else. "Should"
       is why this option exists: a font change moves every column count in
       the interface at once, and the cheapest place to find out what that
       breaks is here. */

    if ((timed > 0 || term || feed) && !s_step_us) ls_shim_time_live(1);
    else           ls_shim_time_set(120000000);

    const bool desk_touch = desk && getenv("LSSIM_DESK_TOUCH");
    ls_tui_set_font_index(desk_touch ? 2 : ls_tui_font_for_view(font, APPS[idx].screen->name, false));

    /* The grid the board has, either way round. */
    if (s_tft) {
        NATIVE_W = LS_BOARD_LCD_H_RES;
        NATIVE_H = LS_BOARD_LCD_V_RES;
        CORNER_R = LS_BOARD_LCD_CORNER_R;
        ls_tui_set_cutout(LS_PANEL_CUTOUT_CX, LS_PANEL_CUTOUT_CY, LS_PANEL_CUTOUT_R);
    }
    if (desk_touch) {
        NATIVE_W = 720;
        NATIVE_H = 1560;
        CORNER_R = 0;
    }
    s_glass_dpi = s_corep4x ? 257 : s_tab5 ? 294 : desk_touch ? 275 : s_tft ? 318 : 331;
    ls_tui_set_dpi(s_glass_dpi);
    if (getenv("LSSIM_LEVELS")) ls_level_probe = level_seen;
    if (s_corep4x) {
        NATIVE_W = NATIVE_H = 480;
        CORNER_R = 0;
        landscape = false;
    }
    if (s_tab5) {
        NATIVE_W = 720;
        NATIVE_H = 1280;
        CORNER_R = 0;
        if (portrait_forced) landscape = false;
    }
    /* LSSIM_GLASS=1024x600: a square glass that size, the way it stands. */
    const char *glass = getenv("LSSIM_GLASS");
    if (glass && sscanf(glass, "%dx%d", &NATIVE_W, &NATIVE_H) == 2) { CORNER_R = 0; landscape = false; }
    /* LSSIM_GRID=160x45: a grid like a Nano's terminal panel ('panel term',
       40-384 x 12-112), for a desktop window. */
    const char *grid = getenv("LSSIM_GRID");
    int gc = 0, gr = 0;
    if (grid && sscanf(grid, "%dx%d", &gc, &gr) == 2 && gc >= 40 && gr >= 12 && gc <= 384 && gr <= 112) {
        NATIVE_W = gc * ls_tui_font_at(font)->cell_w;
        NATIVE_H = gr * ls_tui_font_at(font)->cell_h;
        CORNER_R = 0;
        landscape = false;
    }
    ls_tui_set_rotation_cw(clockwise);
    ls_tui_set_corner_radius(CORNER_R);
    if ((s_corep4x || s_tab5 || glass) && !gc) ls_tui_set_edge(LS_TUI_EDGE_X, LS_TUI_EDGE_Y);
    if (!ls_tui_begin(landscape ? NATIVE_H : NATIVE_W,
                      landscape ? NATIVE_W : NATIVE_H)) {
        printf("lssim: ls_tui_begin failed\n");
        return 1;
    }
#if defined(LS_SWIPE_TRIAL)
    ls_slide_wanted = !getenv("LSSIM_NO_SLIDES");
    if (ls_slide_wanted && !ls_slide_start()) { printf("lssim: no slide controls\n"); return 1; }
    atexit(say_stray);
#endif
    if (s_corep4x && !getenv("LSSIM_NO_SLIDES") && !ls_slide_start()) { printf("lssim: no slide controls\n"); return 1; }
    {
        tui_rect hole;
        if (ls_tui_cutout(&hole))
            printf("lssim: camera covers cells %d,%d %dx%d\n",
                   hole.x, hole.y, hole.w, hole.h);
    }

    if (theme) {
        char name[48];
        snprintf(name, sizeof(name), "%s", theme);
        for (char *c = name; *c; c++) if (*c == '_') *c = ' ';     /* names with spaces travel with underscores */
        const ls_tui_theme_t *t = ls_tui_theme_by_name(name);
        if (!t) { printf("lssim: no theme '%s'\n", theme); return 1; }
        ls_tui_set_theme(t);
    }
    /* Daylight laid over whichever theme -t chose, the way the SET
       row lays it over the chosen one on the board. */
    if (daylight) ls_tui_set_daylight(true);

    void lssim_seed_state(void);
    lssim_seed_state();
    { void lssim_rfs_seed(void); lssim_rfs_seed(); }
    /* WARDRIVE: five minutes of a drive before the first frame (LSSIM_WD=idle: none). */
    if (!strcmp(want, "wardrive") || (getenv("LSSIM_WD") && getenv("LSSIM_DESK_OPEN"))) { void lssim_wardrive_seed(void); lssim_wardrive_seed(); }
    /* PARTY: six minutes of a party with three others (LSSIM_PARTY=new|lobby: none). */
    if (!strcmp(want, "party")) { void lssim_party_seed(void); lssim_party_seed(); }
    if (!strcmp(want, "routines")) { void lssim_routines_seed(const char *mode); lssim_routines_seed(getenv("LSSIM_ROUTINES")); }
    if (!strcmp(want, "rtltcp")) { void lssim_rtltcp_seed(const char *mode); lssim_rtltcp_seed(getenv("LSSIM_RTLTCP")); }
    /* LEARN: a T-Beam 1W with its table on the link (LSSIM_LEARN=find|finds|none|empty|busy). */
    if (!strcmp(want, "learn") || getenv("LSSIM_LEARN")) { void lssim_learn_seed(const char *mode); lssim_learn_seed(getenv("LSSIM_LEARN")); }
    /* LAKE TV: LSSIM_TV=live|rough|nosignal|off, LSSIM_TV_CH=n, LSSIM_TV_FRAME=a raw 576x320 RGB565 picture. */
    if (!strcmp(want, "tv")) { void lssim_tv_seed(const char *mode); lssim_tv_seed(getenv("LSSIM_TV")); }
    /* LSSIM_LANG=uk draws the interface in Ukrainian, as Settings > Device
       > Language does on the board. */
    if (getenv("LSSIM_LANG") && !strcmp(getenv("LSSIM_LANG"), "uk")) ls_i18n_load(LS_LANG_UK);
    /* LSSIM_I18N_MISSES=FILE lists every string drawn with no translation. */
    if (getenv("LSSIM_I18N_MISSES")) {
        s_i18n_misses = fopen(getenv("LSSIM_I18N_MISSES"), "ab");
        if (s_i18n_misses) ls_i18n_set_miss_hook(i18n_miss);
    }
    if (getenv("LSSIM_DMR")) seed_dmr();
    if (getenv("LSSIM_TALK")) { void lssim_seed_talk(const char *); lssim_seed_talk(getenv("LSSIM_TALK")); }
    if (getenv("LSSIM_NXDN")) {
        void lssim_seed_nxdn(const char *how);
        lssim_seed_nxdn(getenv("LSSIM_NXDN"));
    }
    if (getenv("LSSIM_CHANNELS")) {
        /* A saved list for the scanner: six channels, one off, one skipped. */
        static const struct { const char *name; uint32_t hz; int p25, zone; } CH[] = {
            {"NOAA WEATHER", 162550000, 0, 0}, {"COUNTY FIRE", 154430000, 0, 1}, {"MARINE 16", 156800000, 0, 2},
            {"RAIL 1", 160920000, 0, 1}, {"STATE POLICE", 851012500, 1, 1}, {"PUBLIC WORKS", 852437500, 1, 1},
            {"SCHOOL BUSES", 453125000, 0, 3}, {"CITY DISPATCH", 853762500, 1, 0}, {"MEDIC NORTH", 154340000, 0, 1} };
        for (int i = 0; i < 9; i++) scan_channel_add(CH[i].name, CH[i].hz, CH[i].p25 ? SCAN_MODE_P25 : SCAN_MODE_NFM, (uint8_t)CH[i].zone);
        scan_channel_set_enabled(3, false);
        scan_channel_set_lockout(5, true);
    }
    /* LSSIM_SCAN_STOPS=1: a band scan that has stopped here and there, for the picture of it. */
    if (getenv("LSSIM_SCAN_STOPS")) {
        extern void lssim_scan_stops(const scan_stop_t *, int);
        static const struct { float mhz; int n; } AT[] = { {155.175f, 7}, {151.94f, 2}, {158.76f, 4}, {154.28f, 1}, {160.62f, 3}, {152.24f, 5}, {157.05f, 1}, {150.815f, 2} };
        static scan_stop_t st[SCAN_STOPS_MAX];
        int n = 0;
        for (int r = 0; r < 7; r++) for (int i = 0; i < 8; i++)
            if (AT[i].n > r && n < SCAN_STOPS_MAX) { st[n] = (scan_stop_t){ (uint32_t)(AT[i].mhz * 1000.0f + 0.5f) * 1000u, 0, (uint32_t)(1300 + 900 * ((i * 3 + r) % 7)), SCAN_MODE_NFM }; n++; }
        scan_engine_set_source(SCAN_SRC_BAND);
        lssim_scan_stops(st, n);
    }
    if (getenv("LSSIM_HF")) {
        /* A band with a voice in the passband, in the demod named. */
        void lssim_seed_hf(const char *demod);
        lssim_seed_hf(getenv("LSSIM_HF"));
    }
    if (getenv("LSSIM_TMACH")) seed_tmach();
    if (getenv("LSSIM_FM_HZ")) {
        FM.mode = FM_MODE_LISTEN;
        FM.freq_hz = (uint32_t)strtoul(getenv("LSSIM_FM_HZ"), NULL, 10);
    }
    if (getenv("LSSIM_TONE")) {
        unsigned tone = (unsigned)atoi(getenv("LSSIM_TONE"));
        FM.mode = FM_MODE_LISTEN;
        FM.tone_show = true;
        FM.tone_required = tone < FM_TONE_CHOICES ? tone : 0;
        FM.tone_detected = (fm_tone_result_t){FM.tone_required, 0.95f};
    }
    if (getenv("LSSIM_AIS")) {
        ais_store_clear(); FM.mode = FM_MODE_AIS; FM.freq_hz = AIS_CENTER_HZ;
        static ais_vessel_t v;
        static const char *const NAMES[4] = { "GREY HERON", "SEA TEST", "BULK MERIDIAN", "LITTLE TERN" };
        for (int i = 0; i < 4; ++i) {
            memset(&v, 0, sizeof(v)); v.mmsi = 366123450+i;
            v.fields = AIS_POSITION | AIS_MOTION | AIS_NAME | AIS_STATIC | AIS_VOYAGE;
            v.message = i&1 ? 18 : 1; v.channel = i&1; v.position = true;
            v.lat = lssim_map_scene_coord(40.9084+0.002*i,true); v.lon = lssim_map_scene_coord(-73.7654+0.004*i,false);
            v.sog = i ? 75+30*i : 0; v.cog = 450+700*i; v.heading = v.cog/10;
            v.ship_type = i&1 ? 37 : 70; v.nav_status = i ? 0 : 5;
            snprintf(v.name, sizeof(v.name), "%s", NAMES[i]);
            snprintf(v.callsign, sizeof(v.callsign), "WDC123%d", i);
            snprintf(v.destination, sizeof(v.destination), "BOSTON");
            ais_store_receive(&v, NULL);
        }
    }
    /* POCSAG with pages in the ring, and HEAR CHANNEL on: the RX HEAD's
       pager + voice preset. */
    if (getenv("LSSIM_PAGER")) {
        static const struct { uint32_t ric; char type; uint16_t baud; const char *text; } P[] = {
            { 1234560, 'A', 1200, "TABLE 14 READY AT THE FRONT DESK" },
            { 1847203, 'N', 1200, "555-0142" },
            { 1234567, 'A', 512,  "FORKLIFT 2 TO LOADING BAY 5" },
            { 2044161, 'T', 2400, "(tone)" },
            { 1500002, 'A', 1200, "DPW CREW 2 WATER MAIN BREAK RT 3 AND ELM" },
        };
        FM.mode = FM_MODE_POCSAG;
        FM.freq_hz = FM_FREQ_POCSAG;
        FM.pocsag_auto = true;
        FM.pager_voice = true;
        FM.pocsag_frames = 420; FM.pocsag_addr = 38; FM.pocsag_msg = 121;
        FM.pocsag_cw_errs = 7;
        FM.audio_level = 0.38f; FM.noise = 0.31f;
        for (int i = 0; i < (int)(sizeof(P) / sizeof(P[0])); i++) {
            fm_page_t *pg = &FM.pages[FM.page_head];
            memset(pg, 0, sizeof(*pg));
            pg->ts_us = 1000000LL * (i + 1); pg->address = P[i].ric; pg->type = P[i].type;
            pg->baud = P[i].baud; pg->function = P[i].type == 'N' ? 0 : 3;
            snprintf(pg->text, sizeof(pg->text), "%s", P[i].text);
            FM.page_head = (FM.page_head + 1) % FM_PAGE_LOG_MAX;
            if (FM.page_count < FM_PAGE_LOG_MAX) FM.page_count++;
        }
        FM.pocsag_pages = (uint32_t)FM.page_count;
        /* LSSIM_PAGER=2: a working day's channel behind them, made-up text. */
        if (atoi(getenv("LSSIM_PAGER")) == 2) { FM.page_head = FM.page_count = 0; lssim_seed_pages(); }
    }
    if (getenv("LSSIM_ACARS")) {
        FM.mode = FM_MODE_ACARS;
        FM.freq_hz = FM_FREQ_ACARS;
        acars_app_clear();
        acars_app_inject("N123ABC", "H1", "FIRST message from the ACARS decoder log");
        acars_app_inject("N456DEF", "Q0", "Flight AB1234 reports position and weather. This retained message exercises the full detail text beyond the pager's eighty character preview. The final words remain readable at both orientations: END OF MESSAGE.");
        acars_state_t *state = acars_app_state_mut();
        state->n_synced = 5;
        state->n_bad_crc = 3;
        /* LSSIM_ACARS=2: a VDL2 channel, made-up aircraft sent as bursts and
           read by the board's decoder. */
        if (atoi(getenv("LSSIM_ACARS")) == 2) { FM.freq_hz = 136975000; lssim_seed_vdl2(); }
    }
    if (getenv("LSSIM_APRS")) {
        static aprs_packet_t p;
        static const char *const packets[] = {
            "!4326.80N/07139.50W>Mobile / receive only",
            "!4327.10N/07139.80W_180/010g020t072h50b10132",
            ";TRAIL    *071234z4327.30N/07139.10W>Trailhead",
            ":ANYONE   :Meet at the trailhead{12",
            ">Listening on 144.390 MHz"
        };
        static const char *const calls[] = { "N0CALL-7", "WX0XYZ", "N1OBJ", "N2MSG", "N3STAT" };
        aprs_store_clear();
        FM.mode = FM_MODE_APRS; FM.freq_hz = 144390000;
        for (int i = 0; i < 5; ++i) {
            aprs_parse(calls[i], "APRS", (const uint8_t *)packets[i], strlen(packets[i]), &p);
            if (p.position) { p.lat = lssim_map_scene_coord(p.lat,true); p.lon = lssim_map_scene_coord(p.lon,false); }
            aprs_store_receive(&p, NULL);
        }
    }
    /* Exercise the production alert view, including quiet tests and EOM. */
    if (getenv("LSSIM_SAME")) {
        static same_alert_t a;
        FM.mode = FM_MODE_SAME;
        same_options_t o = {.include_tests = true};
        same_options_set(&o);
        /* Issued two hours and twelve minutes before the picture. */
        char head[80], when[2][8];
        for (int i = 0; i < 2; ++i) {
            const time_t at = time(NULL) - (i ? 12 * 60 : 2 * 3600);
            strftime(when[i], sizeof(when[i]), "%j%H%M", gmtime(&at));
        }
        snprintf(head, sizeof(head), "ZCZC-WXR-RWT-020901+0015-%s-KZZZ/NWS-", when[0]);
        same_parse(head, &a);
        same_store_receive(&a, NULL);
        a.ended = true; same_store_receive(&a, NULL);
        ls_shim_time_advance(108 * 60000000LL);
        snprintf(head, sizeof(head), "ZCZC-WXR-TOR-020901-020902+0030-%s-KZZZ/NWS-", when[1]);
        same_parse(head, &a);
        same_store_receive(&a, NULL);
        /* The message has long been read out; the alert still runs. */
        a.ended = true; same_store_receive(&a, NULL);
        ls_shim_time_advance(12 * 60000000LL);
        /* Fixtures start with the list visible, without a banner obscuring it. */
        same_store_notice(&a);
    }

    /* LSSIM_WFM, LSSIM_AIR, LSSIM_SSTV, LSSIM_WX: the broadcast extras. */
    extern void lssim_bcast_seed(void);
    lssim_bcast_seed();

    ls_value_publish_builtin();
    ls_action_register_builtin();
    if (getenv("LSSIM_WFM_ACTIONS")) {
        extern int lssim_wfm_actions(void);
        return lssim_wfm_actions();
    }
    ls_freqs_register();
    void lssim_ota_publish(void);
    if (getenv("LSSIM_AIR_PICTURE")) {
        for (int i=0;i<2;i++) {
            uint8_t mac[6]={2,0,0,0,0,(uint8_t)i}, ad[31]={30,0x16,0xfa,0xff,0x0d,0,2,0x12};
            snprintf((char *)ad+8,20,"DEMO%u",i+1);
            int64_t t=esp_timer_get_time()-(i+1)*4000000;
            ls_rid_advert(mac,i?LS_RID_WIFI:0,-60,ad,sizeof(ad),t);
            memset(ad+6,0,25);ad[6]=0x12;ad[7]=0x20;
            put_u32(ad+11,9830000);put_u32(ad+15,i?20270000:19730000);
            put_u16(ad+23,2050+20*i);
            ls_rid_advert(mac,i?LS_RID_WIFI:0,-60,ad,sizeof(ad),t);
        }
    }
    if (getenv("LSSIM_RID")) {
        for(int i=0;i<5;i++) {
            uint8_t mac[6]={1,2,3,4,5,(uint8_t)i};
            uint8_t ad[31]={30,0x16,0xfa,0xff,0x0d,0,0x02,0x12};
            snprintf((char *)ad+8,20,"LS-DEMO-%03d",i+1);
            ls_rid_advert(mac,0,-42-i*9,ad,sizeof(ad),esp_timer_get_time());
            memset(ad+6,0,25); ad[6]=0x12; ad[7]=0x20; ad[8]=40+i*20; ad[9]=20+i*10;
            put_u32(ad+11,(uint32_t)(406507518+i*9000));
            put_u32(ad+15,(uint32_t)(-737592750+i*13000));
            put_u16(ad+19,2200+i*30); put_u16(ad+21,2220+i*30); put_u16(ad+23,2100+i*30);
            ls_rid_advert(mac,0,-42-i*9,ad,sizeof(ad),esp_timer_get_time()-(getenv("LSSIM_RID_STALE")?61000000:0));
            memset(ad+6,0,25); ad[6]=getenv("LSSIM_RID_V0")?0x40:0x42; ad[7]=5;
            put_u32(ad+8,406502518); put_u32(ad+12,(uint32_t)-737593750);
            put_u16(ad+16,1); ad[18]=10; put_u16(ad+19,2400); put_u16(ad+21,2000); ad[23]=0x12;
            put_u16(ad+24,2050);
            ls_rid_advert(mac,0,-42-i*9,ad,sizeof(ad),esp_timer_get_time()-(getenv("LSSIM_RID_STALE")?61000000:0));
            if(getenv("LSSIM_RID_STALE")) {
                memset(ad+6,0,25);ad[6]=2;ad[7]=0x12;
                snprintf((char *)ad+8,20,"LS-DEMO-%03d",i+1);
                ls_rid_advert(mac,0,-42-i*9,ad,sizeof(ad),esp_timer_get_time()-11000000);
                ls_rid_advert(mac,0,-42-i*9,ad,sizeof(ad),esp_timer_get_time());
            }
        }
    }
    lssim_ota_publish();          /* what main/ls_ota.c publishes on the board */
    _Static_assert(N_APPS <= LS_TUI_MAX_SCREENS, "Simulator apps must fit the registry");
    void ls_lap_sim_tile(ls_app_t *tile);
    /* LSSIM_DESK_OPEN=detector (any SD app's id): the board registers a card
       app under its own id, the simulator has one card-app slot ("lap") that
       runs the app LAPSIM names. Name it, so the window below opens on it. */
    if (getenv("LSSIM_DESK_OPEN") && !getenv("LAPSIM")) {
        bool builtin = false;
        for (int i = 0; i < N_APPS; i++) if (!strcmp(APPS[i].id, getenv("LSSIM_DESK_OPEN"))) builtin = true;
        if (!builtin) {
            static char lapsim_env[64];
            snprintf(lapsim_env, sizeof(lapsim_env), "LAPSIM=%s", getenv("LSSIM_DESK_OPEN"));
            putenv(lapsim_env);
        }
    }
    for (int i = 0; i < N_APPS; i++) {
        ls_app_t app = APPS[i];
        if (!strcmp(app.id, "lap")) {
            ls_lap_sim_tile(&app);
            if (getenv("LSSIM_STORE_FRESH")) {
                extern void ls_store_host_fresh(const ls_app_t *);
                if (!strcmp(app.id, "lap")) {
                    fprintf(stderr, "LSSIM_STORE_FRESH needs a compiled LAPSIM app\n");
                    return 1;
                }
                ls_store_host_fresh(&app);
                continue;
            }
        }
        /* LSSIM_SD_GROUP=1..4: the card's app on that HOME tab (LS_APP_GROUP_*). */
        if (app.cat == LS_APP_USER && getenv("LSSIM_SD_GROUP")) app.group = (uint8_t)atoi(getenv("LSSIM_SD_GROUP"));
        int rc = ls_app_register(&app);
        if (rc < 0) { fprintf(stderr,"lssim: app %s refused: %s\n",APPS[i].id,ls_app_register_why(rc)); return 1; }
    }
    ls_notify_add_probe(ls_rid_notice);
    { bool ls_learn_poll(ls_notice_t *); bool lssim_learn_tick(ls_notice_t *); ls_notify_add_probe(ls_learn_poll); ls_notify_add_probe(lssim_learn_tick); }
    ls_sweep_init();
    void lssim_sweep_seed(void);
    lssim_sweep_seed();
    ls_meters_begin();
    void lssim_meters_seed(void);
    lssim_meters_seed();
    void lssim_digi_seed(void);
    lssim_digi_seed();

    /* The same four the firmware puts on the strip, by the same ids.
       A simulator whose navigation differs from the board's is a simulator
       that answers a different question than the one being asked of it. */
    {
        static const char *const TABS[] = { "home", "mesh", "radios", "set" };
        int idx[4], n = 0;
        for (unsigned t = 0; t < sizeof(TABS) / sizeof(TABS[0]); t++) {
            const ls_app_t *a = ls_app_by_id(TABS[t]);
            if (!a || !a->screen) continue;
            const int si = ls_tui_screen_index_of(a->screen);
            if (si >= 0) idx[n++] = si;
        }
        if (n) ls_tui_screen_set_tabs(idx, n);
    }

    {
        extern bool ls_scr_mesh_notice(ls_notice_t *out);
        ls_notify_add_probe(ls_scr_mesh_notice);
    }

    /* LSSIM_EMPTY=1: as -e, and no mesh nodes: a board that has heard nothing yet. */
    if (getenv("LSSIM_EMPTY")) { empty = true; putenv("LSSIM_MESH_EMPTY=1"); }
    void lssim_set_empty(bool on);
    lssim_set_empty(empty);
    if (maparc) s_map_archive = maparc;
    ls_notes_use_directory(sim_copy("fixtures/notes", sim_notes_dir()));
    { extern void ls_mesh_desk_export_dir(const char *dir); ls_mesh_desk_export_dir("build/lssim_mesh");
      extern void ls_adsb_desk_export_dir(const char *dir); ls_adsb_desk_export_dir("build/lssim_adsb");
      extern void ls_p25_desk_export_dir(const char *dir); ls_p25_desk_export_dir("build/lssim_p25");
      extern void ls_journal_desk_export_dir(const char *dir); ls_journal_desk_export_dir("build/lssim_journal"); }
    /* FREQS: a card with a mine.csv and a placed fixture bank, so NEAR and
       the distances have rows to show.
       LSSIM_FREQS_EMPTY: no card, so the built-in set. LSSIM_FREQS_FROM:
       the banks of another directory copied onto the card instead. */
    if (getenv("LSSIM_FREQS_EMPTY")) ls_freqs_set_root("build/lssim_no_card");
    else {
        const char *from = getenv("LSSIM_FREQS_FROM");
        const char *root = sim_copy(from && *from ? from : "fixtures/freqs", sim_freqs_dir());
        char bank[320]; snprintf(bank, sizeof(bank), "%s/cordoba.csv", root);
        ls_freqs_set_root(root);
        sim_copy_file("fixtures/freqs_test/cordoba.csv", bank);
    }
    if (empty && getenv("LSSIM_LR_CHIP")) {
        ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_LORA);
        ls_wf_source_view(433920000);
    }
    if (!empty) {
        feed_waterfall();
        feed_map();
        if(!getenv("LSSIM_NYC")) { feed_adsb(); replay_uat(); }
        else if (getenv("LSSIM_NYC_ADSB")) feed_nyc_adsb();
        if (!getenv("LSSIM_PAGER") || atoi(getenv("LSSIM_PAGER")) != 2) feed_pages();
    }

#ifdef LS_CARTOCORE_HOST
    const char *cc_fill=getenv("LSSIM_CARTOCORE");
    if(cc_fill) {
        extern uint32_t settings_get_map_layers(uint32_t);
        extern void settings_set_map_layers(uint32_t);
        extern void ls_scr_map_force_view(int);
        (void)settings_get_map_layers;(void)settings_set_map_layers;
        ls_scr_map_force_view(!strcmp(cc_fill,"braille")?4:!strcmp(cc_fill,"picture")?5:3);
        double lat=40.9047,lon=-73.7567;
        const char *center=getenv("LSSIM_CARTO_CENTER");if(center) sscanf(center,"%lf,%lf",&lat,&lon);
        if(center || !getenv("LSSIM_MAP_START")) ls_map_center(lat,lon);
        const char *zoom=getenv("LSSIM_CARTO_ZOOM");
        ls_map_zoom_by((zoom?atoi(zoom):14)-ls_map_zoom());
    }
#endif
    /* Explicit host visual matrix controls; no device settings are changed. */
    const char *mv=getenv("LSSIM_MAP_VIEW"), *mz=getenv("LSSIM_MAP_ZOOM");
    /* The product default (Auto) draws the world line map until the card has a map; the fixture
       archive is what these renders are of, so pin the file view unless a run picks its own. */
    if(!mv && !getenv("LSSIM_CARTOCORE") && !getenv("LSSIM_MAP_START") && !getenv("LSSIM_MAP_SOURCE") && !getenv("LSSIM_MAP_LOOK")) mv="0";
    if(mv) {
        extern uint32_t settings_get_map_layers(uint32_t);
        extern void settings_set_map_layers(uint32_t);
        extern void ls_scr_map_force_view(int);
        (void)settings_get_map_layers;(void)settings_set_map_layers;
        ls_scr_map_force_view(atoi(mv));
    }
    /* SOURCE (0 auto, 1 local, 2 online) and the look (0 lines, 1 filled,
       2 blocks, 3 dots, 4 detailed), as MAP saves them. */
    if(getenv("LSSIM_MAP_SOURCE") || getenv("LSSIM_MAP_LOOK")) {
        extern uint32_t settings_get_map_layers(uint32_t);
        extern void settings_set_map_layers(uint32_t);
        const char *src=getenv("LSSIM_MAP_SOURCE"), *look=getenv("LSSIM_MAP_LOOK");
        uint32_t bits=settings_get_map_layers(0x7ff7)&0x0f1fffffU;
        /* LSSIM_MAP_PALETTE: the STYLE colours as saved (0 theme, 8 NIGHT, 1..7 the others). */
        const char *pal=getenv("LSSIM_MAP_PALETTE");
        settings_set_map_layers(bits|(getenv("LSSIM_MAP_CRISP")?1u<<31:0)|(1u<<23)|((uint32_t)(src?atoi(src):0)<<21)|((uint32_t)(look?atoi(look):0)<<28)|
                                ((uint32_t)(pal?atoi(pal)&15:0)<<24));
    }
    if (getenv("LSSIM_MAP_CLASSIC")) {
        extern uint32_t settings_get_map_layers(uint32_t);
        extern void settings_set_map_layers(uint32_t);
        settings_set_map_layers(settings_get_map_layers(0x7f73) | (1u << 18));
    }
    { const char *at=getenv("LSSIM_MAP_AT"); double la,lo; if(at && sscanf(at,"%lf,%lf",&la,&lo)==2) ls_map_center(la,lo); }
    if(mz) ls_map_zoom_by(atoi(mz)-ls_map_zoom());
    if(getenv("LSSIM_MAP_FRAMES")) { extern void ls_map_frames_command(const char *); ls_map_frames_command("on"); }
    /* -C: what the board registers, counted. The built-in sets went in above;
       MAP and P25 add theirs when entered, so every screen is entered once.
       CELL is not linked here and adds 3 values and 2 actions on the board,
       so a table that only just fits here is one that overflows there. */
    if (census) {
        enum { SPARE = 8 };
        for (int i = 0; i < ls_tui_screen_count(); i++) ls_tui_screen_show(i);
        const int nv = ls_value_count(), na = ls_action_count();
        printf("lssim: values %d/%d, actions %d/%d, refused %d and %d\n",
               nv, LS_VALUE_MAX, na, LS_ACTION_MAX,
               ls_value_refused(), ls_action_refused());
        return (ls_value_refused() || ls_action_refused() ||
                LS_VALUE_MAX - nv < SPARE || LS_ACTION_MAX - na < SPARE) ? 1 : 0;
    }

    if (getenv("LSSIM_UNLOAD")) return lssim_unload_run(frame);

    /* -a: what an SD app's lap_action does (READ granted, one text argument),
       before the first frame, e.g. -a "store.open dice". */
    if (act_line) {
        char nm[48];
        const char *sp = strchr(act_line, ' ');
        snprintf(nm, sizeof(nm), "%.*s", sp ? (int)(sp - act_line) : (int)strlen(act_line), act_line);
        ls_args_t in;
        ls_val_t v;
        memset(&in, 0, sizeof(in));
        memset(&v, 0, sizeof(v));
        if (sp) { in.n = 1; in.v[0].kind = LS_VAL_TEXT; in.v[0].s = sp + 1; }
        const ls_cap_t grant = getenv("LSSIM_TUNE_GRANT") ? LS_CAP_READ|LS_CAP_TUNE : LS_CAP_READ;
        const ls_act_status_t st = ls_action_call(nm, &in, &v, grant);
        printf("lssim: action %s -> %d %s\n", nm, (int)st, v.kind == LS_VAL_TEXT && v.s ? v.s : "");
    }
    if (route_path && !ls_route_live_load(route_path,false)) {
        fprintf(stderr,"lssim: cannot load route %s\n",route_path);return 1;
    }
    /* A fixture route is drawn round 28.54, -81.38: set it down where the
       scene stands, on the map file, the same length and the same way round. */
    ls_route_t *fixture = route_path ? (ls_route_t *)ls_route_live() : NULL;
    if (fixture && fixture->n && fabs(fixture->point[0].lat - 28.54) < 0.05 && fabs(fixture->point[0].lon + 81.38) < 0.05) {
        const double lat = lssim_map_scene_coord(40.9047, true), lon = lssim_map_scene_coord(-73.7567, false);
        const double wide = cos(28.54 * M_PI / 180) / cos(lat * M_PI / 180);
        for (size_t i = 0; i < fixture->n; i++) {
            fixture->point[i].lat += lat - 28.54;
            fixture->point[i].lon = lon + (fixture->point[i].lon + 81.38) * wide;
        }
    }
    /* LSSIM_COMPASS_TARGET=lat,lon: a GO TO target, as SET leaves one. */
    if (getenv("LSSIM_COMPASS_TARGET")) {
        extern void ls_compass_set_target(double lat, double lon, const char *name);
        double lat = 0, lon = 0;
        if (sscanf(getenv("LSSIM_COMPASS_TARGET"), "%lf,%lf", &lat, &lon) == 2)
            ls_compass_set_target(lat, lon, "Sim target");
    }
    if (getenv("LSSIM_RS41")) {
        extern void lssim_seed_rs41(void);
        lssim_seed_rs41();
        if (!strcmp(want,"experiments")) {
            extern const ls_experiment_t exp_rs41;
            ls_exp_register_builtin(); ls_exp_start(&exp_rs41); ls_exp_service();
        }
    }
    lssim_cartocore_pump();
#ifdef LS_CARTOCORE_HOST
    if(getenv("LSSIM_NYC")) {
        extern void ls_map_nyc(unsigned);
        ls_map_nyc(atoi(getenv("LSSIM_NYC")));
    }
#endif
    ls_app_request_alias(want);
    ls_tui_screen_show(ls_tui_screen_index_of(APPS[idx].screen));
    /* MAP restores its saved camera on entry. For deterministic screenshots
       and timing traces apply an explicit fixture zoom after that restore. */
    if (!strcmp(want,"map") && getenv("LSSIM_MAP_ENTRY_ZOOM")) {
        int z = atoi(getenv("LSSIM_MAP_ENTRY_ZOOM"));
        ls_map_zoom_by(z - ls_map_zoom());
        printf("lssim: MAP entered z%d\n", ls_map_zoom());
    }
    /* LSSIM_BATT=<pct>[c|u|f]: a battery gauge, discharging, or charging,
       on USB idle, or on USB full. LSSIM_CLOCK=<text>: the status clock. */
    if (getenv("LSSIM_BATT")) {
        extern void ls_shim_gauge(const ls_gauge_t *g);
        const char *b = getenv("LSSIM_BATT");
        const char st = b[strspn(b, "0123456789")];
        ls_gauge_t g = { .present = true, .percent = (uint8_t)atoi(b), .millivolts = 3900 };
        g.charging = st == 'c';
        g.full = st == 'f';
        g.plugged = st == 'c' || st == 'u' || st == 'f';
        g.state = g.full ? LS_BATT_FULL : g.charging ? LS_BATT_CHARGING : g.plugged ? LS_BATT_PLUGGED : LS_BATT_DISCHARGING;
        g.milliamps = g.charging ? 450 : g.plugged ? 0 : -380;
        ls_shim_gauge(&g);
    }
    if (getenv("LSSIM_CLOCK")) ls_tui_status_set_clock(getenv("LSSIM_CLOCK"));
    /* lssim lock: the lock page with a PIN of 1234 set through its own pad;
       lock0: with no PIN; lockset: setting a new PIN. */
    if (!strncmp(want, "lock", 4) && strcmp(want, "locker")) {
        ls_tui_status_set_clock("14:07Z");
        ls_lock_init();
        if (!strcmp(want, "lock")) {
            ls_lock_pin_edit();
            for (int r = 0; r < 2; r++) {
                for (const char *p = "1234"; *p; p++) ls_tui_router_key(LS_TK_CHAR, *p);
                if (!r) ls_tui_router_key(LS_TK_ENTER, 0);
            }
            ls_tui_set_locked(true);
        } else if (!strcmp(want, "lockset")) ls_lock_pin_edit();
        else ls_tui_set_locked(true);
    }
#ifdef LS_OFFLINE_LAYERS
    if(getenv("LSSIM_WX")) {
        extern void wx_replay(int);
        wx_replay(atoi(getenv("LSSIM_WX")));
    }
    if(getenv("LSSIM_HEAT")) {
        extern void heat_replay(int);
        heat_replay(atoi(getenv("LSSIM_HEAT")));
    }
    if(getenv("LSSIM_MAPKIT")) {
        extern void mk_seed(int);
        mk_seed(atoi(getenv("LSSIM_MAPKIT")));
    }
#endif
    if(getenv("LSSIM_OBSERVATIONS")) {
        extern void ls_obs_replay(unsigned, uint32_t);
        ls_obs_replay(atoi(getenv("LSSIM_OBSERVATIONS")),(uint32_t)(esp_timer_get_time()/1000));
    }
    if(!strcmp(want,"map") && getenv("LSSIM_MAP_NODES")) seed_nodes();
    if(getenv("LSSIM_INBOX")) seed_inbox();
    if(getenv("LSSIM_BRIDGE")) { if (!strcmp(getenv("LSSIM_BRIDGE"), "busy")) seed_bridge_busy(); else seed_bridge(); }
    if(getenv("LSSIM_XLATE")) seed_xlate();
    if(getenv("LSSIM_MESH_TX")) ls_mesh_set_tx(true);
    if(getenv("LSSIM_MESH_EMPTY")) ls_mesh_stop();       /* radio off, nobody heard */
    if(!strcmp(want,"map") && getenv("LSSIM_MAP_RECEIVED")) {
        ls_mesh_msg_t msg={.direct=true};ls_notice_t notice={0};
        snprintf(msg.peer,sizeof(msg.peer),"1234567890abcdef");
        snprintf(msg.sender,sizeof(msg.sender),"N0CALL");
        snprintf(msg.text,sizeof(msg.text),"WPT RECEIVED CAMP [LS1 1234abcd 1/1] 40.76440,-73.97300");
        if(ls_scr_map_receive(&msg,&notice) && notice.open) notice.open(notice.item);
    }
    if(!strcmp(want,"calls"))seed_calls(empty);
    /* LSSIM_FREQS_HEARD: recordings on the card, so FREQS has channels heard. */
    if(!strcmp(want,"freqs") && getenv("LSSIM_FREQS_HEARD")) { calls_spread=9; seed_calls(false); ls_calls_leave(); }
    /* LSSIM_P25_TGS: the P25 page with heard talkgroups in ACTIVITY. */
    if((!strcmp(want,"p25") || desk) && getenv("LSSIM_P25_TGS")) {
        void lssim_seed_p25_calls(void);
        lssim_seed_p25_calls();
    }
    if (replay_path) {
        subghz_file_t file;
        int32_t edges[4096];
        char line[6144];
        if (!subghz_file_load(replay_path,&file,edges,4096,line,sizeof(line)) ||
            !ls_scr_rec_replay_file(replay_path,&file,edges)) {
            fprintf(stderr,"lssim: unsupported replay file %s\n",replay_path);
            return 1;
        }
    }
    if (desk) {
        /* The tray's clock: this computer's, in UTC, as the board's GPS would give it. */
        const time_t now = time(NULL);
        const struct tm *g = gmtime(&now);
        char clk[12];
        snprintf(clk, sizeof(clk), "%02d:%02dZ", g ? g->tm_hour : 0, g ? g->tm_min : 0);
        ls_tui_status_set_clock(clk);
        /* LSSIM_DESK_WALL=N: a built-in wallpaper, as if saved last run. */
        if (getenv("LSSIM_DESK_WALL")) {
            extern void settings_set_desk_wallpaper(uint32_t id);
            settings_set_desk_wallpaper((uint32_t)atoi(getenv("LSSIM_DESK_WALL")));
        }
        ls_desk_set_enabled(true);
        ls_desk_set_touch_layout(desk_touch);
        /* LSSIM_DESK_THEME=classic, or a scheme number (0 Bay 95 .. 5 Night). */
        if (getenv("LSSIM_DESK_THEME")) {
            const char *t = getenv("LSSIM_DESK_THEME");
            ls_desk_set_theme(!strcmp(t, "classic") ? LS_DESK_THEME_CLASSIC95 : atoi(t));
        }
        /* LSSIM_DESK_OPEN=id: that app in a window; LSSIM_DESK_MAX=1 maximizes it,
           LSSIM_DESK_SIZE=WxH sizes it instead (an app window: the smallest preset
           at least that big), LSSIM_DESK_PRESET=0..3 Small, Medium, Large, Maximized. */
        if (getenv("LSSIM_DESK_OPEN")) {
            const bool kb = !strcmp(getenv("LSSIM_DESK_OPEN"), "keyboard") && ls_desk_shell_open("keyboard", 0);
            int id = kb ? -1 : ls_desk_open_app(getenv("LSSIM_DESK_OPEN"));
            /* an SD app: the card-app slot it runs in (see LAPSIM above) */
            if (id < 0 && !kb && getenv("LAPSIM") && !strcmp(getenv("LAPSIM"), getenv("LSSIM_DESK_OPEN")))
                id = ls_desk_open_app("lap");
            int ww = 0, wh = 0;
            ls_shim_time_advance(1000000);              /* the opening zoom has ended by the shot */
            frame(8);
            if (id >= 0 && getenv("LSSIM_DESK_MAX")) ls_desk_maximize(id);
            else if (id >= 0 && getenv("LSSIM_DESK_PRESET")) ls_desk_set_size(id, atoi(getenv("LSSIM_DESK_PRESET")));
            else if (id >= 0 && getenv("LSSIM_DESK_SIZE") && sscanf(getenv("LSSIM_DESK_SIZE"), "%dx%d", &ww, &wh) == 2) {
                ls_desk_resize(id, ww, wh);
                ls_desk_move(id, 2, 1);
            }
            ls_shim_time_advance(1000000);              /* and so has the zoom of a size change */
            frame(1);
            ls_desk_win_info_t wi;
            for (int z = 0; z < ls_desk_window_count(); z++)
                if (ls_desk_window_at(z, &wi))
                    printf("lssim: window %d at %d,%d %dx%d client %d,%d %dx%d\n", wi.id, wi.x, wi.y, wi.w, wi.h,
                           wi.cx, wi.cy, wi.cw, wi.ch);
        }
        /* LSSIM_DESK_LAT=18,22,95,...: round trips as the page reports them
           ('term lat'), one a second, for the tray's latency line. */
        const char *lat = getenv("LSSIM_DESK_LAT");
        for (const char *p = lat; p && *p;) {
            const int ms = atoi(p);
            ls_input_latency_report(ms, ms + ms / 3);
            ls_shim_time_advance(1100000);
            frame(1);
            p = strchr(p, ',');
            if (p) p++;
        }
    }
    ls_tui_invalidate();
    frame(settle);
    /* --term: from here the person at the terminal drives it. */
    if (term) {
        int lssim_term_run(void (*frame)(int));
        return lssim_term_run(frame);
    }
    /* --feed: the board's cell feed on stdout and its console words on stdin,
       for LakeShark Studio's run panel (app-sdk/studio). */
    if (feed) {
        int lssim_feed_run(void (*frame)(int), size_t (*records)(const uint8_t **));
        return lssim_feed_run(frame, feed_now);
    }
    if (getenv("LSSIM_FM_LR") && getenv("LSSIM_LR_IQ")) {
        /* Feed after the real panel has allocated its pixel history too. */
        feed_waterfall(); frame(1);
    }

    /* Keys after the screen has settled, so a control's before and after are
       both reachable by rendering twice with different -k. */

    if (navkeys) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%s", navkeys);
        for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
            ls_tk_t k;
            if (!named_key(tok, &k)) {
                printf("lssim: no key '%s'\n", tok);
                return 1;
            }
            ls_tui_router_key(k, 0);
            frame(1);
        }
        frame(settle);
    }

    if (events) {
        if (!ls_input_decode_hex(events)) { fprintf(stderr, "lssim: invalid --ev hex\n"); return 1; }
        frame(1);
    }

    if (getenv("LSSIM_MAP_STRESS")) map_stress(atoi(getenv("LSSIM_MAP_STRESS")));
#ifdef LS_CARTOCORE_HOST
    if (getenv("LSSIM_CARTO_STRESS")) carto_stress(atoi(getenv("LSSIM_CARTO_STRESS")));
    if (getenv("LSSIM_CARTO_PERF")) carto_perf();
#endif
    if (keys) {
        for (const char *k = keys; *k; k++) {
            ls_tui_router_key(LS_TK_CHAR, *k);
            frame(1);
        }
        frame(settle);
    }

    /* The signal page may have enabled the tap only after navigation. */
    if (!empty && getenv("LSSIM_LR_IQ")) {
        feed_waterfall();
        frame(1);
    }

    if (getenv("LSSIM_FINGERS")) replay_fingers(getenv("LSSIM_FINGERS"));

    /* An ordered script, because -K and -k each run as a block and the thing
       worth checking is usually a tap, then some typing, then another tap:
       open the keyboard, write a message, press OK. Two blocks cannot say
       that in either order. A token is a tap, `+text` to type, or `@name`
       for one of the named keys. */
    if (taps) {
        char buf[4096];
        snprintf(buf, sizeof(buf), "%s", taps);
        bool desk_clock_set = false;
        for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
            if (tok[0] == '+') {
                for (const char *c = tok + 1; *c; c++) {
                    if (desk) desk_key_in(LS_TK_CHAR, *c == '_' ? ' ' : *c);
                    else ls_tui_router_key(LS_TK_CHAR, *c == '_' ? ' ' : *c);
                    frame(1);
                }
                continue;
            }
            if (desk && tok[0] == 'M' && tok[1] >= '0' && tok[1] <= '9') { s_sim_mods = (uint8_t)atoi(tok + 1); continue; }
            /* W c:r:n turns the wheel n notches (negative: up) over a cell. */
            if (desk && tok[0] == 'W' && tok[1] >= '0' && tok[1] <= '9') {
                int a = -1, bb = -1, n = 1;
                if (sscanf(tok + 1, "%d:%d:%d", &a, &bb, &n) < 2) { printf("lssim: bad wheel '%s'\n", tok); return 1; }
                const ls_input_ev_t e = {.kind = LS_IEV_WHEEL, .source = LS_ISRC_LOCAL, .col = (int16_t)a, .row = (int16_t)bb,
                                         .wheel = (int16_t)n};
                desk_in(&e); frame(1);
                continue;
            }
            if (tok[0] == '@') {
                ls_tk_t k;
                if (!named_key(tok + 1, &k)) {
                    printf("lssim: no key '%s'\n", tok + 1);
                    return 1;
                }
                if (desk) desk_key_in(k, 0);
                else ls_tui_router_key(k, 0);
                frame(1);
                continue;
            }
            /* Fail allocations after the current frame, as when an app took
               the last large PSRAM block before the finger landed. */
            if (!strcmp(tok, "#nomem")) { ls_shim_heap_fail_from(ls_shim_heap_call_count() + 1); continue; }
            if (!strcmp(tok, "#mem")) { ls_shim_heap_fail_from(0); continue; }
            if (!strncmp(tok, "#psram=", 7)) { ls_shim_psram_largest(strtoul(tok + 7, NULL, 10)); continue; }
            if (!strcmp(tok, "#slide")) { printf("slide side: %d\n", ls_slide_side()); continue; }
            if (!strcmp(tok, "#rotate")) {
                landscape = !landscape;
                if (!ls_tui_begin(landscape ? NATIVE_H : NATIVE_W, landscape ? NATIVE_W : NATIVE_H)) return 1;
                frame(1);
                continue;
            }
            if (!strcmp(tok, "#dump")) { ls_tui_dump(); continue; }
            if (!strcmp(tok, "#layout")) {
                int cols, rows, cw, ch, ox, oy;
                ls_tui_geometry(&cols, &rows, &cw, &ch);
                ls_tui_inset(&ox, &oy);
                printf("layout: %d %d %d %d %d %d\n", cols, rows, cw, ch, ox, oy);
                continue;
            }
            if (tok[0] == '#') { perf_label(tok + 1); continue; }   /* LSSIM_PERF: names what follows */
            s_perf_input = tok[0] != '~' && tok[0] != '=';   /* frames this token draws answer input */
            if (tok[0] == '~') {                 /* let something finish: a map drawing */
                frame(atoi(tok + 1) > 0 ? atoi(tok + 1) : 1);
                continue;
            }
            /* The desk: !app opens an app's window, R c:r right-clicks,
               H c:r hovers, D c:r>c:r drags with the left button. */
            /* !display:N opens Display Properties on tab N, !shutdown the Shut Down dialog. */
            /* K[cas]:key a key with Ctrl/Alt/Shift held (a name, or one character);
               U[ca] lets the modifier go. */
            if (desk && tok[0] == 'K' && strchr(tok, ':')) {
                ls_input_ev_t e = {.source = LS_ISRC_LOCAL, .kind = LS_IEV_KEY_DOWN, .clicks = 1};
                const char *key = strchr(tok, ':') + 1;
                for (const char *m = tok + 1; *m != ':'; m++)
                    e.mods |= *m == 'c' ? LS_IMOD_CTRL : *m == 'a' ? LS_IMOD_ALT : *m == 's' ? LS_IMOD_SHIFT : 0;
                ls_tk_t k = LS_TK_CHAR;
                static const struct { const char *n; ls_tk_t k; } X[] = {
                    {"f1", LS_TK_F1}, {"f2", LS_TK_F2}, {"f4", LS_TK_F4}, {"f6", LS_TK_F6}, {"f10", LS_TK_F10},
                    {"f9", LS_TK_F9}, {"f11", LS_TK_F11},
                    {"del", LS_TK_DELETE}, {"home", LS_TK_HOME}, {"end", LS_TK_END}, {"bksp", LS_TK_BACKSPACE},
                    {"pgdn", LS_TK_PGDN}, {"pgup", LS_TK_PGUP},
                };
                bool found = false;
                for (unsigned i = 0; i < sizeof(X) / sizeof(X[0]) && !found; i++) if (!strcmp(key, X[i].n)) { k = X[i].k; found = true; }
                if (!found && key[1] && !named_key(key, &k)) { printf("lssim: no key '%s'\n", key); return 1; }
                e.key = (uint16_t)k;
                if (k == LS_TK_CHAR) e.ch = key[0] == '_' ? ' ' : key[0];
                ls_tui_input_now(e.mods, 1);                    /* as ls_input.c does on the board */
                ls_desk_input(&e);
                ls_tui_input_now(0, 0);
                frame(1);
                continue;
            }
            if (desk && tok[0] == 'U' && (tok[1] == 'c' || tok[1] == 'a') && !tok[2]) {
                ls_input_ev_t e = {.source = LS_ISRC_LOCAL, .kind = LS_IEV_KEY_UP, .key = tok[1] == 'c' ? LS_TK_CTRL : LS_TK_ALT};
                ls_desk_input(&e); frame(1);
                continue;
            }
            if (tok[0] == '!') {
                if (!desk) {
                    const ls_app_t *app = ls_app_by_id(tok + 1);
                    if (!app || !app->screen) return 1;
                    ls_app_request_alias(tok + 1);
                    ls_tui_screen_show(ls_tui_screen_index_of(app->screen));
                    frame(1);
                    continue;
                }
                if (!strcmp(tok + 1, "about")) ls_desk_open_about();
                else if (!strcmp(tok + 1, "run")) ls_desk_shell_open("run", -1);
                else if (!strcmp(tok + 1, "tasks")) ls_desk_shell_open("tasks", -1);
                else if (!strcmp(tok + 1, "bin")) ls_desk_shell_open("bin", -1);
                else if (!strcmp(tok + 1, "folder")) ls_desk_shell_open("folder", -1);
                else if (!strncmp(tok + 1, "control", 7)) ls_desk_shell_open("control", tok[8] == ':' ? atoi(tok + 9) : -1);
                else if (!strncmp(tok + 1, "display", 7)) ls_desk_open_display(tok[8] == ':' ? atoi(tok + 9) : 0);
                else if (!strcmp(tok + 1, "shutdown")) ls_desk_open_shutdown();
                else if (!strcmp(tok + 1, "welcome")) ls_desk_welcome();
                else ls_desk_open_app(tok + 1);
                frame(1);
                continue;
            }
            /* =MS moves the clock on by MS, one frame drawn: a mid-animation
               shot stops the clock there (the last frames do not move it). */
            if (tok[0] == '=') {
                ls_shim_time_advance((int64_t)atoi(tok + 1) * 1000);
                desk_clock_set = true;
                frame(1);
                continue;
            }
            /* ^ maximizes the front window (and ^ again restores it). */
            if (tok[0] == '^' && !tok[1]) { ls_desk_maximize(ls_desk_front()); frame(1); continue; }
            /* &volume, &clock...: a tray popup; &&volume its right-button menu. */
            if (tok[0] == '&') { ls_desk_tray_popup(tok + (tok[1] == '&' ? 2 : 1), tok[1] == '&'); frame(1); continue; }
            if (tok[0] == 'C' && tok[1] >= '0' && tok[1] <= '9') {      /* C c:r a left click */
                int a = -1, bb = -1;
                if (sscanf(tok + 1, "%d:%d", &a, &bb) != 2) { printf("lssim: bad click '%s'\n", tok); return 1; }
                ls_input_ev_t e = {.source = LS_ISRC_LOCAL, .clicks = 1, .col = (int16_t)a, .row = (int16_t)bb,
                                   .kind = LS_IEV_PTR_DOWN, .button = LS_IBTN_LEFT, .buttons = 1};
                desk_in(&e); frame(1);
                e.kind = LS_IEV_PTR_UP; e.buttons = 0; desk_in(&e); frame(1);
                continue;
            }
            /* `t `b `l `r: a finger slides that edge's sheet out; with a
               number it stops that many px in and stays. `-: shut it.
               `p x:y a tap at that pixel, through the slide layer; `=N
               before it: hold what it sets off after N moves. */
            /* `k names every key on the app's bottom sheet, one to a line. */
            if (tok[0] == '`' && tok[1] == 'j') { ls_slide_print_controls(); continue; }
            if (tok[0] == '`' && tok[1] == 'k') {
                const ls_deck_key_t *k;
                for (int i = 0; (k = ls_btn_deck_at(i)); i++) printf("sheet: %s\n", k->label);
                continue;
            }
            /* `dN presses the app's Nth deck key and says whether it answered. */
            if (tok[0] == '`' && tok[1] == 'd') {
                const ls_deck_key_t *k = ls_btn_deck_at(atoi(tok + 2));
                if (!k) { printf("deck: no key\n"); continue; }
                const ls_deck_key_t was = *k;
                const uint32_t hits = ls_btn_deck_hits();
                const bool took = ls_tui_router_deck(was.row);
                const char *say = was.dim ? "dim" : ls_btn_deck_hits() == hits ? "NEVER LOOKED UP" : took ? "answered" : "NOT ANSWERED";
                printf("deck: %s %s\n", was.label, say);
                frame(1);
                continue;
            }
            if (tok[0] == '`' && tok[1] && strchr("tblrp-=", tok[1])) {
                if (!ls_slide_on()) { printf("lssim: slides need --corep4x\n"); return 1; }
#if defined(LS_SWIPE_TRIAL)
                int W, H;
                (void)ls_tui_turned(&W, &H);
#define FINGER(x, y) ls_slide_raw(&(x), &(y))
#else
                const int W = NATIVE_W, H = NATIVE_H;
#define FINGER(x, y) ((void)0)
#endif
                if (tok[1] == '=') { s_slide_steps = atoi(tok + 2); continue; }
                if (tok[1] == '-') { ls_slide_go(LS_SLIDE_NONE); while (ls_slide_step()) { } frame(1); continue; }
                if (tok[1] == 'p') {
                    int tx = 0, ty = 0;
                    if (sscanf(tok + 2, "%d:%d", &tx, &ty) != 2) { printf("lssim: `p wants x:y\n"); return 1; }
                    int vx = tx, vy = ty, up = 0;     /* `pX:Y^N: and N px up before it lifts; `pX:Y>X:Y: over to there */
                    int ex = tx, ey = ty;
                    if (strchr(tok, '^')) { up = atoi(strchr(tok, '^') + 1); ey -= up; }
                    if (strchr(tok, '>') && sscanf(strchr(tok, '>') + 1, "%d:%d", &ex, &ey) == 2) up = 1;
                    FINGER(tx, ty);
                    bool to_app = !ls_slide_down(tx, ty, 1000);
                    if (!to_app) {
                        for (int k = 1; up && k <= 5; k++) { int mx = vx + (ex - vx) * k / 5, my = vy + (ey - vy) * k / 5; FINGER(mx, my); (void)ls_slide_move(mx, my, 1000 + k * 10000); }
                        to_app = ls_slide_up(60000) == LS_SG_APP;
                    }
                    if (to_app) {
                        ls_tui_touch_t tap;
                        ls_tui_touch_set_source(finger_sample);
                        s_finger_x = tx; s_finger_y = ty; s_finger_down = true;
                        (void)ls_tui_touch_poll(NULL);
                        FINGER(ex, ey);
                        s_finger_x = ex; s_finger_y = ey; s_finger_down = false;
                        if (ls_tui_touch_poll(&tap)) {
                            if (getenv("LSSIM_TOUCH_TRACE")) printf("app tap: %d:%d\n", tap.col, tap.row);
                            ls_tui_router_touch(tap.col, tap.row);
                        }
                        ls_tui_touch_set_source(NULL);
                    }
                    while (ls_slide_step()) { }
                    frame(1);
                    continue;
                }
                const int side = tok[1] == 't' ? LS_SLIDE_TOP : tok[1] == 'b' ? LS_SLIDE_BOTTOM : tok[1] == 'l' ? LS_SLIDE_LEFT : LS_SLIDE_RIGHT;
                const int far = tok[2] ? atoi(tok + 2) : ls_slide_extent(side);
                for (int k = 0; k <= 10; k++) {
                    const int d = 2 + (far - 2) * k / 10;
                    int x = side == LS_SLIDE_LEFT ? d : side == LS_SLIDE_RIGHT ? W - 1 - d : W / 2;
                    int y = side == LS_SLIDE_TOP ? d : side == LS_SLIDE_BOTTOM ? H - 1 - d : H / 2;
                    FINGER(x, y);
                    if (k) (void)ls_slide_move(x, y, 1000 + k * 10000);
                    else if (!ls_slide_down(x, y, 1000)) { printf("lssim: the slide layer did not take %d,%d\n", x, y); return 1; }
                    while (ls_slide_more()) { }           /* the UI task's, between a finger's moves */
                }
                if (tok[2] && !strchr(tok, '^')) { s_slide_held = true; continue; }      /* `l30^ lets go there */
                const int lift=tok[2] ? 600000 : 120000;
                /* Exercise the panel touch task's fast release, too. */
                if (!getenv("LSSIM_EDGE_LIFT") || !ls_slide_lift(lift)) (void)ls_slide_up(lift);
                while (ls_slide_step()) { }
                frame(1);
                continue;
            }
            /* Two native contacts, or an empty frame to lift them. */
            if (!strncmp(tok,"pair:",5)) {
                extern void ls_touch_frame(const ls_touch_contact_t *,unsigned);
                ls_touch_contact_t points[2]={{.id=0},{.id=1}};
                int x,y,x2,y2;
                unsigned n=0;
                if (strcmp(tok+5,"up")) {
                    if (sscanf(tok+5,"%d:%d:%d:%d",&x,&y,&x2,&y2)!=4) return 1;
                    points[0].x=x;points[0].y=y;points[1].x=x2;points[1].y=y2;n=2;
                }
                ls_touch_frame(points,n);
                frame(1);
                continue;
            }
            /* S c:r>c:r: a finger on an app screen goes down, moves in four
               frames and lifts (a trailing ? keeps it down). */
            if (tok[0] == 'S' && tok[1] >= '0' && tok[1] <= '9') {
                int a = -1, b = -1, c = -1, d = -1, cw = 10, chh = 17;
                if (sscanf(tok + 1, "%d:%d>%d:%d", &a, &b, &c, &d) != 4) { printf("lssim: a swipe wants S c:r>c:r\n"); return 1; }
                ls_tui_geometry(NULL, NULL, &cw, &chh);
                int steps = getenv("LSSIM_SWIPE_FRAMES") ? atoi(getenv("LSSIM_SWIPE_FRAMES")) : 4;
                if (steps < 1 || steps > 120) steps = 4;
                for (int k = 0; k <= steps; k++) {
                    const int col = a + (c - a) * k / steps, row = b + (d - b) * k / steps;
                    ls_tui_touch_remote(col, row, col * cw + cw / 2, row * chh + chh / 2, true);
                    frame(1);
                }
                if (tok[strlen(tok) - 1] != '?') {
                    ls_tui_touch_remote(c, d, c * cw + cw / 2, d * chh + chh / 2, false);
                    int x0, y0, x1, y1;
                    (void)ls_tui_touch_drags(&x0, &y0, &x1, &y1);
                    if (c != a || d != b) (void)ls_tui_router_drag(x0, y0, x1, y1);
                    frame(1);
                }
                continue;
            }
            if (tok[0] == 'R' || tok[0] == 'H' || tok[0] == 'D') {
                int a = -1, b = -1, c = -1, d = -1;
                const int got = sscanf(tok + 1, "%d:%d>%d:%d", &a, &b, &c, &d);
                if (got < 2) { printf("lssim: bad desk token '%s'\n", tok); return 1; }
                ls_input_ev_t e = {.source = LS_ISRC_LOCAL, .clicks = 1, .col = (int16_t)a, .row = (int16_t)b};
                if (tok[0] == 'H') { e.kind = LS_IEV_PTR_MOVE; desk_in(&e); frame(1); continue; }
                if (tok[0] == 'R') {
                    e.kind = LS_IEV_PTR_DOWN; e.button = LS_IBTN_RIGHT; e.buttons = 1 << LS_IBTN_RIGHT;
                    desk_in(&e); frame(1);
                    e.kind = LS_IEV_PTR_UP; e.buttons = 0; desk_in(&e); frame(1);
                    continue;
                }
                if (got < 4) { printf("lssim: a drag wants D c:r>c:r\n"); return 1; }
                /* grid pixels too, as the page sends them: a map follows the finger by its pixels */
                int dcw = 10, dch = 17;
                ls_tui_geometry(NULL, NULL, &dcw, &dch);
                e.px = (int16_t)(a * dcw + dcw / 2); e.py = (int16_t)(b * dch + dch / 2);
                e.kind = LS_IEV_PTR_DOWN; e.button = LS_IBTN_LEFT; e.buttons = 1;
                desk_in(&e); frame(1);
                for (int k = 1; k <= 4; k++) {
                    e.kind = LS_IEV_PTR_MOVE;
                    e.col = (int16_t)(a + (c - a) * k / 4); e.row = (int16_t)(b + (d - b) * k / 4);
                    e.px = (int16_t)(e.col * dcw + dcw / 2); e.py = (int16_t)(e.row * dch + dch / 2);
                    desk_in(&e); frame(1);
                }
                if (tok[strlen(tok) - 1] != '?') { e.kind = LS_IEV_PTR_UP; e.buttons = 0; desk_in(&e); frame(1); }
                continue;
            }
            int tc = -1, tr = -1;
            if (sscanf(tok, "%d:%d", &tc, &tr) != 2 || tc < 0 || tr < 0) {
                printf("lssim: bad tap '%s', want COL:ROW\n", tok);
                return 1;
            }
            ls_tui_router_touch(tc, tr);
            frame(1);
        }
        /* Without a =MS in the script, whatever the clicks started has finished
           by the shot. */
        if (desk && !desk_clock_set) ls_shim_time_advance(3000000);
        frame(settle);
    }

    {
        void lssim_ota_notice(void);
        lssim_ota_notice();
        if (getenv("LSSIM_OTA_NOTICE")) frame(settle);
    }

    if (notice) {
        ls_notice_t n;
        memset(&n, 0, sizeof(n));
        snprintf(n.title, sizeof(n.title), "%s", "DIRECT MESSAGE");
        snprintf(n.body, sizeof(n.body), "%s", notice);
        n.hue = TUI_CYAN;
        n.screen = -1;
        if (getenv("LSSIM_NOTICE_DETECTOR")) {
            /* A detector's notice, as lap_alert posts one. */
            snprintf(n.title, sizeof(n.title), "%s", "DETECTOR");
            n.hue = n.accent = TUI_BLUE | TUI_BRIGHT;
            n.quiet = n.steady = true;
        }
        ls_notify_post(&n);
        /* The banner's own frames, not one.

           This used to draw a single frame after posting, which pinned every
           -n render to slide age 1 - a two-row box that has not grown enough
           to draw its text yet (ls_notify.c only puts the words in once the
           box is tall enough). So the banner's slide, its flash and its
           expiry could not be looked at from here at all, which is awkward
           for the one piece of animation the code comments actually ask to
           improve. With -n, -f now means how many frames into the banner's
           life to render: 1 is the first sliver, 4 has it open, 150 is the
           last frame before it goes. */
        frame(settle);
    }

    if (timed > 0) time_frames(timed, moving);

    if (splash) {
        int cols, rows;
        ls_tui_geometry(&cols, &rows, NULL, NULL);
        /* LSSIM_SPLASH_MS is how long the globe has been turning.
           LSSIM_SPLASH_FRAME=N draws frame N of 93, the board's count;
           LSSIM_SPLASH_CAPTION is the version line under it. */
        const char *at = getenv("LSSIM_SPLASH_FRAME"), *caption = getenv("LSSIM_SPLASH_CAPTION");
        const char *ms = getenv("LSSIM_SPLASH_MS"), *said = getenv("LSSIM_SPLASH_STATUS");
        if (ms) ls_shim_time_advance((int64_t)atoi(ms) * 1000);
        ls_btn_clear_hits();
        ls_splash_set_status(said);
        ls_splash_set_caption(caption ? caption : "3.6.1-g0000000");
        ls_splash_draw(ls_tui_surface(), cols, rows, at ? atoi(at) : 93, 93);
        ls_tui_present();capture_frame();
    }
    /* A bench-only snapshot for measuring the production cells feed. */
    if (getenv("LSSIM_VISUAL_OUT")) {
        /* Host-only fixture: real image, ring origin, glass coverage and the
           rendered RGB565 reference. Requires LSSIM_GRID (no panel inset). */
        FILE *f=fopen(getenv("LSSIM_VISUAL_OUT"),"wb");assert(f);
        tui_surface *sf=ls_tui_surface();tui_rect rect={0};
        const uint16_t *src=NULL;int sw=0,sh=0,x0=0,y0=0,cw=0,ch=0;uint32_t serial=0;
        ls_tui_geometry(NULL,NULL,&cw,&ch);
        ls_tui_image_now(&rect,&src,&sw,&sh,&serial);ls_tui_image_ring_offset(&x0,&y0);
        size_t gn=0;const uint8_t *glass=ls_tui_glass_now(&gn);unsigned count=0;
        for(int i=0;i<sf->w*sf->h;i++) if(glass && (glass[i>>3]>>(i&7)&1)) count++;
        uint32_t meta[]={sf->w,sf->h,font,cw,ch,rect.x,rect.y,rect.w,rect.h,sw,sh,x0,y0,serial,count};
        fwrite("LSP2",1,4,f);fwrite(meta,sizeof(meta),1,f);
        const ls_tui_theme_t *th=ls_tui_theme_effective(ls_tui_get_theme(),ls_tui_daylight());
        fwrite(th->palette,2,16,f);fwrite(sf->front,sizeof(tui_cell),(size_t)sf->w*sf->h,f);
        fwrite(glass,1,gn,f);if(src) fwrite(src,2,(size_t)sw*sh,f);
        for(int i=0;i<sf->w*sf->h;i++) if(glass && (glass[i>>3]>>(i&7)&1)) {
            uint16_t head[]={i,(uint16_t)sf->front[i].ch};uint8_t mask[1024];bool halo=false;
            ls_tui_glass_mask(head[1],mask,&halo);fwrite(head,2,2,f);fputc(halo,f);fwrite(mask,1,(size_t)cw*ch,f);
        }
        uint32_t ring[4]={0};ring[0]=ls_tui_image_ring_state(&ring[1],&ring[2],&ring[3]);
        fwrite(ring,sizeof(ring),1,f);
        fwrite(g_fb,2,(size_t)sf->w*cw*sf->h*ch,f);fclose(f);
    }
    if (desk && getenv("LSSIM_DESK_COST")) { char *av[] = {"desk", "cost"}; ls_desk_console(2, av); }
    if (getenv("LSSIM_CELLS_OUT")) {
        FILE *f = fopen(getenv("LSSIM_CELLS_OUT"), "wb");
        tui_surface *sf = ls_tui_surface();
        if (!f || fwrite(sf->back, sizeof(tui_cell), (size_t)sf->w * sf->h, f) != (size_t)sf->w * sf->h) return 1;
        fclose(f);
    }
    if (getenv("LSSIM_FEED_OUT") && write_feed(getenv("LSSIM_FEED_OUT")) != 0) return 1;
    if (getenv("LSSIM_MAP_TRACE")) ls_map_trace_dump();
    /* LSSIM_MAP_FRAMES=1: MAP's frame trace ('carto frames'), printed at the end. */
    if (getenv("LSSIM_MAP_FRAMES")) { extern void ls_map_frames_command(const char *); ls_map_frames_command(""); }
    if (write_bmp(out) != 0) {
        printf("lssim: cannot write %s\n", out);
        return 1;
    }

    if (getenv("LSSIM_C6_AUDIT")) {
        for (int i = 0; i < ls_btn_count_slot(LS_BTN_SLOT_SCREEN); ++i) {
            int x, y, w, h;
            if (ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i, &x, &y, &w, &h)) {
                printf("C6 KEY %d %d %d %d %d\n", i, x, y, w, h);
                if (w < 8 || h < 3) return 2;
            }
        }
    }
    if (dump) {
        dump_grid(stdout);
        if (ls_level_probe) dump_levels(stdout);
#if defined(CONFIG_LS_EXAMPLE_APP) && CONFIG_LS_EXAMPLE_APP
        if (!strcmp(want, "example")) {
            for (int i = 0; i < ls_btn_count_slot(LS_BTN_SLOT_SCREEN); ++i) {
                int x, y, w, h;
                if (ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i, &x, &y, &w, &h))
                    printf("example-button %d %d %d %d %d\n", i, x, y, w, h);
            }
        }
#endif

#ifdef LS_MAP_AUDIT
        if (!strcmp(want, "map")) {
            extern int ls_map_label_audit(int *labels);
            int labels = 0;
            const int bad = ls_map_label_audit(&labels);
            printf("label audit: %d labels, %d overlaps\n", labels, bad);
            extern int ls_map_carto_label_audit(void);
            int broken=ls_map_carto_label_audit();
            printf("CartoCore label audit: %d broken cells/plates\n",broken);
            extern int ls_map_carto_low_masked(void);
            printf("CartoCore label priority: %d low-priority cells masked\n",ls_map_carto_low_masked());
            if(broken) return 1;
        }
#endif
        if (getenv("LSSIM_RS41")) {
            extern void lssim_report_rs41_target(void);
            lssim_report_rs41_target();
        }
    }

    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    if (getenv("LSSIM_RECEIVER")) {
        extern void lssim_print_receiver(void);
        lssim_print_receiver();
        ls_wf_stats_t wf;
        ls_wf_stats(&wf);
        printf("WF rows=%u history=%u pushes=%u pixels=%u mark=%u\n", wf.rows, wf.hist_rows,
               (unsigned)wf.pushes, (unsigned)wf.pix_lines, (unsigned)ls_wf_pending());
    }
    /* LSSIM_FALLS_LIST=1: every key of the page, its tray and OPTIONS, and the view. */
    if (getenv("LSSIM_FALLS_LIST")) {
        ls_falls_control_t c[96];
        const int n = ls_falls_controls(c, 96);
        for (int i = 0; i < n; i++) printf("control %d %c %s\n", c[i].where, c[i].id ? c[i].id < 32 ? '0' + c[i].id : c[i].id : '-', c[i].label);
        uint32_t lo = 0, hi = 0;
        ls_wf_view_t v = LS_WF_VIEW_LIVE;
        extern uint32_t lakeshark_p25_get_freq(void);
        ls_wf_source_get_view(ls_wf_source_get(), &v, &lo, &hi);
        printf("view %s %s %u %u on %s\n", ls_wf_source_label(ls_wf_source_get()), v == LS_WF_VIEW_SWEEP ? "SWEEP" : "LIVE",
               (unsigned)lo, (unsigned)hi, ls_tui_screen_name(ls_tui_screen_current()));
        printf("heard fm %u p25 %u\n", (unsigned)FM.freq_hz, (unsigned)lakeshark_p25_get_freq());
    }
    if (getenv("LSSIM_WF_PROBE")) lssim_wf_probe_print(want);
    if (s_corep4x) printf("on: %s\n", ls_tui_screen_name(ls_tui_screen_current()));
    printf("lssim: %s %s %dx%d cells -> %s\n", want,
           landscape ? "landscape" : "portrait", cols, rows, out);
    return 0;
}
