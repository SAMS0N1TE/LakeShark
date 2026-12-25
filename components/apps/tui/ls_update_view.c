/* UPDATE, in SYSTEM; Settings > DEVICE > Update opens it too.

   The whole page moves with the update. Behind everything a field that says
   what is happening: rings going out while the board joins WiFi, packets
   circling the server while it reads the manifest, the image itself while it
   streams in (a cell for each piece of the file, filled from the bottom as
   its bytes arrive, and left as far as it got when a download fails), scan
   bands while it is checked, confetti when the new build is up. In front of it the
   server, the pipe and the board (stacked in portrait, side by side in
   landscape), the percentage in figures as tall as a thumb, the steps, the
   bar, and what is being installed. When there is something to do, a big
   button under the word says what: INSTALL, RETRY, CHECK, or
   RESTART once the new build is written and counting down to its restart.

   When a native app (a game, an lsmod_ module) is in the slot the update
   needs, INSTALL turns the page into one question: the app on its slot, the
   SD card it would go to, and two buttons, PARK and KEEP. PARK saves it and
   the install carries on by itself.

   Download motion follows received bytes. Idle, available and success
   treatments stay still; pending network operations keep their feedback.
   Non-transfer scenes remain still until their stage changes.
   Everything about the update itself comes from the ota.* values
   main/ls_ota.c publishes, and ENTER steps it with ota.step. */

#include "ls_update_view.h"
#include "ls_c6_view.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "ls_action.h"
#include "ls_box.h"
#include "ls_glyph.h"
#include "ls_tui_ui.h"
#include "ls_slide.h"
#include "ls_deskui.h"
#include "ls_value.h"
#include "ls_ota_core.h"
#include "ls_sdcard.h"
#include "ls_textpack.h"

#define A(fg, bg) TUI_ATTR(fg, bg)
#define BR(c)     ((uint8_t)((c) | TUI_BRIGHT))

static long    s_got_prev = -1;
static int64_t s_got_us;
static float   s_rate;                  /* bytes a second, smoothed */
static uint32_t s_frame;                /* received-byte steps for rain and pipe */
static long    s_motion_got;
static int64_t s_motion_us;

/* Where a tap does the same as the button, as last drawn: the big button,
   and READY itself. */
static tui_rect s_cta, s_hero;
static bool     s_cta_on, s_hero_on;
static tui_rect s_keep;                 /* KEEP, beside PARK while it asks */
static bool     s_keep_on;
static int64_t  s_ask_us;               /* when the question came up, 0: none */
static char     s_guest[16];            /* the app it is about */
static bool     s_guest_bad;            /* it fails its own check: nothing to save, so CLEAR */
static bool     s_c6_page;
static char     s_home_chan[12];        /* the channel this board checks by itself */

/* --------------------------------------------------------------- values -- */

static bool get_int(const char *path, long *v)
{
    ls_val_t x;
    if (!ls_value_read(path, &x, NULL) || x.kind != LS_VAL_INT) return false;
    *v = x.i;
    return true;
}

static void get_text(const char *path, char *out, size_t cap)
{
    ls_val_t x;
    out[0] = 0;
    if (ls_value_read(path, &x, NULL) && x.kind == LS_VAL_TEXT && x.s)
        snprintf(out, cap, "%s", x.s);
}

/* The channel, and the one last read while the store is busy. */
static void channel_text(char *out, size_t cap)
{
    static char last[12];
    get_text("ota.channel", out, cap);
    if (out[0]) snprintf(last, sizeof(last), "%s", out);
    else snprintf(out, cap, "%s", last);
}

/* "2.8.4-rc1-g47096733100f" -> "2.8.4-rc1" */
static void release_of(const char *build, char *out, size_t cap)
{
    snprintf(out, cap, "%s", build);
    char *g = strstr(out, "-g");
    if (g) *g = 0;
}

/* Seconds the written build still waits to be restarted: 0 when it is not
   waiting, or the restart has begun. */
static long restart_left(void)
{
    long v = 0;
    return get_int("ota.restart", &v) && v > 0 ? v : 0;
}

/* Written, and waiting for RESTART or the countdown. */
static bool ready_to_restart(long st)
{
    return st == LS_OTA_ST_RESTARTING && restart_left() > 0;
}

static bool working(long st)
{
    return st == LS_OTA_ST_WIFI || st == LS_OTA_ST_CHECKING || st == LS_OTA_ST_DOWNLOADING ||
           st == LS_OTA_ST_VERIFYING || st == LS_OTA_ST_PARKING || (st == LS_OTA_ST_RESTARTING && !ready_to_restart(st));
}

static uint8_t hue_of(long st)
{
    switch (st) {
    case LS_OTA_ST_CURRENT:   return TUI_GREEN;
    case LS_OTA_ST_UPDATED:   return BR(TUI_GREEN);
    case LS_OTA_ST_AVAILABLE: return BR(TUI_MAGENTA);
    case LS_OTA_ST_FAILED:    return BR(TUI_RED);
    case LS_OTA_ST_IDLE:      return TUI_CYAN;
    case LS_OTA_ST_VERIFYING: return BR(TUI_CYAN);
    case LS_OTA_ST_PARKING:   return BR(TUI_CYAN);
    case LS_OTA_ST_RESTARTING: return ready_to_restart(st) ? BR(TUI_GREEN) : BR(TUI_YELLOW);
    default:                  return BR(TUI_YELLOW);
    }
}

/* The same number every frame for the same place and step, so things move
   rather than flicker. */
static uint32_t noise(int i, int step)
{
    uint32_t h = (uint32_t)i * 2654435761u ^ (uint32_t)step * 40503u ^ 0x9e3779b9u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h;
}

static void put(tui_surface *sf, tui_rect clip, int x, int y, char ch, uint8_t at)
{
    if (x >= clip.x && y >= clip.y && x < clip.x + clip.w && y < clip.y + clip.h)
        tui_put_char(sf, clip, x, y, ch, at);
}

/* tui_fill, kept inside `clip` the way put() is. */
static void fill(tui_surface *sf, tui_rect clip, tui_rect r, char ch, uint8_t at)
{
    const int x0 = r.x > clip.x ? r.x : clip.x, y0 = r.y > clip.y ? r.y : clip.y;
    const int x1 = r.x + r.w < clip.x + clip.w ? r.x + r.w : clip.x + clip.w;
    const int y1 = r.y + r.h < clip.y + clip.h ? r.y + r.h : clip.y + clip.h;
    if (x1 > x0 && y1 > y0) tui_fill(sf, tui_rect_make(x0, y0, x1 - x0, y1 - y0), ch, at);
}

static void centre(tui_surface *sf, tui_rect clip, int y, const char *s, uint8_t at)
{
    char l[128];
    snprintf(l, sizeof(l), "%.*s", clip.w > 0 ? clip.w : 0, s);
    tui_put_str(sf, clip, clip.x + (clip.w - (int)strlen(l)) / 2, y, l, at);
}

/* ----------------------------------------------------------- background -- */

/* Stars drifting left: the page at rest. */
static void bg_stars(tui_surface *sf, tui_rect r, int64_t t)
{
    const int n = r.w * r.h / 28;
    for (int i = 0; i < n; i++) {
        const int speed = 220 + (int)(noise(i, 2) % 500);
        int64_t drift = ((int64_t)(noise(i, 1) % (uint32_t)r.w) - t / speed) % r.w;
        if (drift < 0) drift += r.w;
        const int x = (int)drift;
        const int y = (int)(noise(i, 3) % (uint32_t)r.h);
        const bool twinkle = (t / 260 + i) % 11 == 0;
        put(sf, r, r.x + x, r.y + y, twinkle ? '+' : '.', twinkle ? A(BR(TUI_WHITE), TUI_BLACK)
                                                                   : A(TUI_BLUE, TUI_BLACK));
    }
}

/* Rings going out from (cx, cy): the board calling for its network. */
static void bg_rings(tui_surface *sf, tui_rect r, int cx, int cy, int64_t t)
{
    const float spread = (float)(t % 1600) / 1600.0f;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) {
            const float dx = (float)(x - cx), dy = (float)(y - cy) * 2.0f;
            const float d = sqrtf(dx * dx + dy * dy);
            const float ring = fmodf(d - spread * 9.0f + 90.0f, 9.0f);
            if (ring < 0.8f && d < 60.0f) {
                const bool near = d < 20.0f;
                put(sf, r, x, y, near ? 'o' : '.', near ? A(BR(TUI_YELLOW), TUI_BLACK)
                                                        : A(TUI_YELLOW, TUI_BLACK));
            }
        }
}

/* Packets going round (cx, cy): the manifest being asked for. */
static void bg_orbit(tui_surface *sf, tui_rect r, int cx, int cy, int64_t t)
{
    for (int k = 0; k < 8; k++) {
        const float a = (float)t / 520.0f + (float)k * 0.785398f;
        const float rx = 13.0f + 3.0f * (float)(k % 2), ry = 4.0f + (float)(k % 2);
        for (int tail = 0; tail < 3; tail++) {
            const float b = a - (float)tail * 0.12f;
            const int x = cx + (int)lroundf(cosf(b) * rx), y = cy + (int)lroundf(sinf(b) * ry);
            put(sf, r, x, y, tail ? '.' : 'o', tail ? A(TUI_YELLOW, TUI_BLACK)
                                                    : A(BR(TUI_YELLOW), TUI_BLACK));
        }
    }
}

/* Sparkle around (cx, cy): something new is waiting. */
static void bg_sparkle(tui_surface *sf, tui_rect r, int cx, int cy, int64_t t)
{
    const int slice = (int)(t / 180);
    for (int i = 0; i < 46; i++) {
        const uint32_t h = noise(i, slice / 3);
        const int x = cx - 22 + (int)(h % 45), y = cy - 6 + (int)((h >> 8) % 13);
        const int life = (slice + i) % 6;
        if (life > 3) continue;
        static const char STAR[] = ".+*+";
        put(sf, r, x, y, STAR[life], life == 2 ? A(BR(TUI_WHITE), TUI_BLACK)
                                               : A(BR(TUI_MAGENTA), TUI_BLACK));
    }
}

/* The file as cells, one for each equal piece of it, filled from the bottom
   as the bytes arrive; `at` colours what is in, the last row of it bright. */
static void bg_image(tui_surface *sf, tui_rect r, long got, long size, uint8_t in, uint8_t edge)
{
    const int cells = r.w * r.h, have = size > 0 ? (int)((int64_t)got * cells / size) : 0;
    for (int i = 0; i < cells; i++) {
        const int y = r.y + r.h - 1 - i / r.w, x = r.x + i % r.w;
        put(sf, r, x, y, i < have ? ':' : '.', i >= have ? LS_ATTR_FAINT : i >= have - r.w ? edge : in);
    }
}

/* Bands sweeping down: every byte being looked at. */
static void bg_bands(tui_surface *sf, tui_rect r, int64_t t)
{
    const int at = (int)(t / 45);
    for (int y = 0; y < r.h; y++) {
        const int band = (y * 3 + at) % 24;
        if (band > 2) continue;
        for (int x = 0; x < r.w; x++)
            put(sf, r, r.x + x, r.y + y, band == 1 ? LS_TUI_SHADE_50 : LS_TUI_SHADE_25,
                band == 1 ? A(BR(TUI_CYAN), TUI_BLACK) : A(TUI_CYAN, TUI_BLACK));
    }
}

/* The page coming apart and back: the board going down for the restart. */
static void bg_dissolve(tui_surface *sf, tui_rect r, int64_t t)
{
    const int level = (int)((t % 1400) * 256 / 1400);
    for (int y = 0; y < r.h; y++)
        for (int x = 0; x < r.w; x++)
            if ((int)(noise(y * 977 + x, 0) & 255) < level)
                put(sf, r, r.x + x, r.y + y, (noise(x, y) & 1) ? LS_TUI_SHADE_25 : LS_TUI_SHADE_50,
                    A(TUI_BLUE, TUI_BLACK));
}

/* Bursts of colour: the new build is up. */
static void bg_confetti(tui_surface *sf, tui_rect r, int64_t t)
{
    static const uint8_t PAL[] = { BR(TUI_RED), BR(TUI_YELLOW), BR(TUI_GREEN),
                                   BR(TUI_CYAN), BR(TUI_MAGENTA), BR(TUI_BLUE) };
    static const char BIT[] = "*+o.x*";
    for (int burst = 0; burst < 2; burst++) {
        const int64_t bt = t + burst * 1300;
        const int b = (int)(bt / 2600);
        const float lt = (float)(bt % 2600) / 1000.0f;
        const int ox = r.x + 6 + (int)(noise(b, 11 + burst) % (uint32_t)(r.w > 12 ? r.w - 12 : 1));
        const int oy = r.y + 3 + (int)(noise(b, 13 + burst) % (uint32_t)(r.h > 8 ? r.h / 2 : 1));
        for (int i = 0; i < 30; i++) {
            const float a = (float)(noise(i, b * 7 + burst) % 628) / 100.0f;
            const float v = 5.0f + (float)(noise(i, b * 3 + burst) % 9);
            const int x = ox + (int)lroundf(cosf(a) * v * lt * 2.0f);
            const int y = oy + (int)lroundf(sinf(a) * v * lt + 5.0f * lt * lt);
            const uint8_t at = lt > 1.8f ? A(PAL[i % 6] & 7, TUI_BLACK) : A(PAL[i % 6], TUI_BLACK);
            put(sf, r, x, y, BIT[i % 6], at);
        }
    }
}

static void background(tui_surface *sf, tui_rect r, long st, int bx, int by, int cx, int cy, int64_t t,
                       long got, long size)
{
    switch (st) {
    case LS_OTA_ST_WIFI:        bg_stars(sf, r, t); bg_rings(sf, r, bx, by, t); break;
    case LS_OTA_ST_CHECKING:    bg_stars(sf, r, t); bg_orbit(sf, r, cx, cy, t); break;
    case LS_OTA_ST_AVAILABLE:   bg_stars(sf, r, t); bg_sparkle(sf, r, cx, cy, t); break;
    case LS_OTA_ST_DOWNLOADING: bg_image(sf, r, got, size, A(TUI_GREEN, TUI_BLACK), A(BR(TUI_WHITE), TUI_BLACK)); break;
    case LS_OTA_ST_VERIFYING:   bg_bands(sf, r, t); break;
    case LS_OTA_ST_RESTARTING:  bg_dissolve(sf, r, t); break;
    case LS_OTA_ST_ASK:
    case LS_OTA_ST_PARKING:     bg_stars(sf, r, 0); break;
    case LS_OTA_ST_UPDATED:     bg_stars(sf, r, t); bg_confetti(sf, r, t); break;
    case LS_OTA_ST_FAILED:      bg_image(sf, r, got > size ? 0 : got, size, A(TUI_RED, TUI_BLACK), A(BR(TUI_RED), TUI_BLACK)); break;
    default:                    bg_stars(sf, r, t); break;
    }
}

/* ---------------------------------------------------------------- board -- */

enum { BOARD_W = 18, BOARD_H = 7 };

/* The board's own screen, sixteen cells by four, saying what the update is
   doing to it. */
static void board_screen(tui_surface *sf, tui_rect clip, int x, int y, long st, int pct, int64_t t)
{
    const int W = BOARD_W - 2, H = BOARD_H - 3;
    for (int r = 0; r < H; r++)
        for (int c = 0; c < W; c++)
            put(sf, clip, x + c, y + r, LS_TUI_SHADE_25, A(TUI_BLUE, TUI_BLACK));

    if (st == LS_OTA_ST_DOWNLOADING) {
        /* Filling from the bottom in half rows, warmer as it fills, with a
           ripple running along the top. */
        const int level = pct * H * 2 / 100;
        const int wave = (int)(t / 90) % W;
        for (int r = 0; r < H; r++) {
            const int lo = (H - 1 - r) * 2, hi = lo + 1;
            const uint8_t at = r == H - 1 ? A(TUI_RED, TUI_BLACK) : r == H - 2 ? A(BR(TUI_RED), TUI_BLACK)
                             : r == 1 ? A(TUI_YELLOW, TUI_BLACK) : A(BR(TUI_YELLOW), TUI_BLACK);
            for (int c = 0; c < W; c++) {
                const bool crest = (c + wave) % 5 == 0;
                char ch = 0;
                if (level > hi) ch = LS_TUI_BLOCK_FULL;
                else if (level > lo) ch = crest ? LS_TUI_QUAD(0, 1, 1, 1) : LS_TUI_BLOCK_LOWER;
                if (ch) put(sf, clip, x + c, y + r, ch, at);
            }
        }
    } else if (st == LS_OTA_ST_VERIFYING) {
        const int sub = (int)(t / 70) % (H * 3);
        for (int c = 0; c < W; c++) {
            for (int r = 0; r < H; r++)
                put(sf, clip, x + c, y + r, ':', A(TUI_CYAN, TUI_BLACK));
            put(sf, clip, x + c, y + sub / 3, LS_TUI_SEXT(3 << ((sub % 3) * 2)), A(BR(TUI_CYAN), TUI_BLACK));
        }
    } else if (st == LS_OTA_ST_RESTARTING) {
        /* the old picture collapsing to a line, then gone */
        const int p = (int)(t % 1000) / 250;
        for (int r = 0; r < H; r++)
            for (int c = 0; c < W; c++) {
                const bool lit = p == 0 || (p == 1 && (r == 1 || r == 2)) || (p == 2 && r == 2 && c > 3 && c < W - 4);
                if (lit) put(sf, clip, x + c, y + r, LS_TUI_BLOCK_FULL, A(BR(TUI_WHITE), TUI_BLACK));
            }
    } else if (st == LS_OTA_ST_UPDATED || st == LS_OTA_ST_CURRENT) {
        const int sweep = (int)(t / 60) % (W + H);
        for (int r = 0; r < H; r++)
            for (int c = 0; c < W; c++)
                put(sf, clip, x + c, y + r, LS_TUI_SHADE_50,
                    st == LS_OTA_ST_UPDATED && c + r == sweep ? A(BR(TUI_WHITE), TUI_BLACK)
                                                              : A(st == LS_OTA_ST_UPDATED ? BR(TUI_GREEN) : TUI_GREEN, TUI_BLACK));
        tui_put_str(sf, clip, x + W / 2 - 2, y + H / 2, " OK ", A(TUI_BLACK, BR(TUI_GREEN)));
    } else if (st == LS_OTA_ST_ASK || st == LS_OTA_ST_PARKING) {
        const int left = st == LS_OTA_ST_ASK ? W * H : W * H - pct * W * H / 100;
        for (int i = 0; i < W * H; i++) {
            const bool held = i >= W * H - left;
            put(sf, clip, x + i % W, y + i / W, held ? '#' : '.',
                held ? A(noise(i, 22) & 3 ? TUI_YELLOW : BR(TUI_YELLOW), TUI_BLACK) : LS_ATTR_FAINT);
        }
        char name[20];
        snprintf(name, sizeof(name), " %.14s ", s_guest);
        tui_put_str(sf, clip, x + (W - (int)strlen(name)) / 2, y + H / 2 - 1, name, A(BR(TUI_WHITE), TUI_BLACK));
    } else if (st == LS_OTA_ST_FAILED) {
        for (int r = 0; r < H; r++)
            for (int c = 0; c < W; c++)
                put(sf, clip, x + c, y + r, (noise(c + r * W, (int)(t / 150)) & 7) ? LS_TUI_SHADE_50 : 'x',
                    A(TUI_RED, TUI_BLACK));
        tui_put_str(sf, clip, x + W / 2 - 2, y + H / 2, " !! ", A(BR(TUI_WHITE), TUI_RED));
    } else if (st == LS_OTA_ST_CHECKING || st == LS_OTA_ST_WIFI || st == LS_OTA_ST_AVAILABLE) {
        /* a prompt, as if the board were typing */
        const char *line = st == LS_OTA_ST_WIFI ? "> wifi" : st == LS_OTA_ST_CHECKING ? "> fetch" : "> new!";
        const int shown = (int)((t / 120) % 16);
        char part[16];
        snprintf(part, sizeof(part), "%.*s", shown < (int)strlen(line) ? shown : (int)strlen(line), line);
        tui_put_str(sf, clip, x + 1, y + 1, part, A(st == LS_OTA_ST_AVAILABLE ? BR(TUI_MAGENTA) : BR(TUI_YELLOW), TUI_BLACK));
        if ((t / 400) & 1)
            put(sf, clip, x + 1 + (int)strlen(part), y + 1, LS_TUI_BLOCK_FULL, A(BR(TUI_YELLOW), TUI_BLACK));
    } else {
        tui_put_str(sf, clip, x + W / 2 - 1, y + H / 2, "P4", A(BR(TUI_CYAN), TUI_BLACK));
    }
}

static void board(tui_surface *sf, tui_rect clip, int x, int y, long st, int pct, const char *ver, int64_t t)
{
    const uint8_t hue = hue_of(st);
    fill(sf, clip, tui_rect_make(x, y, BOARD_W, BOARD_H + 2), ' ', A(TUI_WHITE, TUI_BLACK));
    if (y + BOARD_H - 1 <= clip.y + clip.h && x + BOARD_W <= clip.x + clip.w)
        ls_panel_box(sf, tui_rect_make(x, y, BOARD_W, BOARD_H - 1), NULL, hue);
    board_screen(sf, clip, x + 1, y + 1, st, pct, t);
    tui_put_str(sf, clip, x + 3, y + BOARD_H - 1, "o          o", A(hue, TUI_BLACK));
    char v[32], line[48];
    release_of(ver, v, sizeof(v));
    snprintf(line, sizeof(line), "THIS BOARD %s", v);
    if (st == LS_OTA_ST_ASK || st == LS_OTA_ST_PARKING) snprintf(line, sizeof(line), "SLOT 2");
    tui_put_str(sf, clip, x + (BOARD_W - (int)strlen(line)) / 2, y + BOARD_H + 1, line, A(BR(TUI_WHITE), TUI_BLACK));
}

/* ---------------------------------------------------------------- cloud -- */

enum { CLOUD_W = 22, CLOUD_H = 5 };

static void cloud(tui_surface *sf, tui_rect clip, int x, int y, long st, const char *offer, int64_t t)
{
    static const char *const SHAPE[CLOUD_H - 1] = {
        "        .-~~~-.       ",
        "   .- (         ) -.  ",
        "  (       OTA       ) ",
        "   `-.___________.-'  ",
    };
    fill(sf, clip, tui_rect_make(x, y, CLOUD_W, CLOUD_H + 1), ' ', A(TUI_WHITE, TUI_BLACK));
    /* the outline shimmers: one band of brighter colour going round */
    const int band = (int)(t / 80) % (CLOUD_W + 8);
    for (int r = 0; r < CLOUD_H - 1; r++)
        for (int c = 0; SHAPE[r][c]; c++) {
            const char ch = SHAPE[r][c];
            if (ch == ' ') continue;
            uint8_t at = st == LS_OTA_ST_FAILED ? A(TUI_RED, TUI_BLACK)
                       : st == LS_OTA_ST_AVAILABLE ? A(BR(TUI_MAGENTA), TUI_BLACK) : A(TUI_CYAN, TUI_BLACK);
            if (abs(c - band) <= 1 && st != LS_OTA_ST_FAILED) at = A(BR(TUI_WHITE), TUI_BLACK);
            if (ch >= 'A' && ch <= 'Z') at = A(BR(TUI_WHITE), TUI_BLACK);
            put(sf, clip, x + c, y + r, ch, at);
        }
    char v[32], line[48];
    if (offer[0]) release_of(offer, v, sizeof(v));
    else snprintf(v, sizeof(v), "%s", st == LS_OTA_ST_FAILED ? "?" : "...");
    snprintf(line, sizeof(line), "SERVER %s", v);
    tui_put_str(sf, clip, x + (CLOUD_W - (int)strlen(line)) / 2, y + CLOUD_H - 1, line,
                st == LS_OTA_ST_AVAILABLE ? A(BR(TUI_MAGENTA), TUI_BLACK) : A(BR(TUI_WHITE), TUI_BLACK));
}

/* The SD card the app would go to, in the server's place: its label fills as
   the copy grows. */
static void card(tui_surface *sf, tui_rect clip, int x, int y, long st, int pct)
{
    static const char *const SHAPE[CLOUD_H - 1] = {
        "  .________________   ",
        "  | | | | | | | |  \\  ",
        "  |                |  ",
        "  '----------------'  ",
    };
    const bool in = ls_sdcard_mounted();
    fill(sf, clip, tui_rect_make(x, y, CLOUD_W, CLOUD_H + 1), ' ', A(TUI_WHITE, TUI_BLACK));
    for (int r = 0; r < CLOUD_H - 1; r++)
        for (int c = 0; SHAPE[r][c]; c++) {
            if (SHAPE[r][c] == ' ') continue;
            const bool pin = r == 1 && c > 2 && c < 18;
            put(sf, clip, x + c, y + r, SHAPE[r][c], !in ? A(TUI_RED, TUI_BLACK) : pin ? A(BR(TUI_YELLOW), TUI_BLACK)
                                                                                 : A(BR(TUI_CYAN), TUI_BLACK));
        }
    enum { LABEL = 16 };
    const int lit = st == LS_OTA_ST_PARKING ? pct * LABEL / 100 : 0;
    for (int i = 0; i < LABEL; i++)
        put(sf, clip, x + 3 + i, y + 2, i < lit ? '#' : in ? '.' : '/',
            i < lit ? A(BR(TUI_GREEN), TUI_BLACK) : in ? A(TUI_CYAN, TUI_BLACK) : A(TUI_RED, TUI_BLACK));
    const char *line = in ? "SD CARD /modules" : "NO SD CARD";
    tui_put_str(sf, clip, x + (CLOUD_W - (int)strlen(line)) / 2, y + CLOUD_H - 1, line,
                in ? A(BR(TUI_WHITE), TUI_BLACK) : A(BR(TUI_RED), TUI_BLACK));
}

/* ----------------------------------------------------------------- pipe -- */

/* The connection, `len` cells from (x, y) going `dx`, `dy` (one of them 0):
   three lanes wide, the bytes going toward the board. */
static void pipe(tui_surface *sf, tui_rect clip, int x, int y, int dx, int dy, int len, long st, int64_t t,
                 uint32_t frame)
{
    if (len < 2) return;
    const int px = dy ? 1 : 0, py = dx ? 1 : 0;           /* across the pipe */
    for (int i = 0; i < len; i++)
        for (int lane = -2; lane <= 2; lane++) {
            const int cx = x + dx * i + px * lane, cy = y + dy * i + py * lane;
            if (lane == -2 || lane == 2) {                   /* the walls */
                const uint8_t wall = st == LS_OTA_ST_FAILED ? A(TUI_RED, TUI_BLACK) : A(TUI_BLUE, TUI_BLACK);
                put(sf, clip, cx, cy, dy ? '|' : '-', wall);
                continue;
            }
            char ch = ' ';
            uint8_t at = A(TUI_WHITE, TUI_BLACK);
            /* flows from the server end, one cell a frame while downloading */
            const int k = i - (st == LS_OTA_ST_DOWNLOADING ? (int)frame : 0) + (st == LS_OTA_ST_PARKING ? (int)frame : 0) + lane * 3;
            switch (st) {
            case LS_OTA_ST_ASK:                               /* the other way: slot to card */
                if (lane == 0 && (i & 1)) { ch = dy ? '^' : '>'; at = A(BR(TUI_YELLOW), TUI_BLACK); }
                break;
            case LS_OTA_ST_PARKING:
            case LS_OTA_ST_DOWNLOADING:
                ch = (k & 3) == 3 ? ' ' : dy ? ':' : '=';
                at = (k & 7) == 0 ? A(BR(TUI_WHITE), TUI_BLACK) : A(BR(TUI_YELLOW), TUI_BLACK);
                break;
            case LS_OTA_ST_CHECKING: {
                const int span = len * 2 - 2, p = (int)(t / 60) % (span > 0 ? span : 1);
                const int at_i = p < len ? p : span - p;
                if (lane == 0 && i == at_i) { ch = 'o'; at = A(BR(TUI_YELLOW), TUI_BLACK); }
                else if (lane == 0) { ch = '.'; at = LS_ATTR_FAINT; }
                break;
            }
            case LS_OTA_ST_AVAILABLE:
                if (lane == 0 && ((i + (int)(t / 200)) % 4) == 0) {
                    ch = dy ? 'v' : '<';
                    at = A(BR(TUI_MAGENTA), TUI_BLACK);
                }
                break;
            case LS_OTA_ST_VERIFYING:
            case LS_OTA_ST_RESTARTING:
                ch = LS_TUI_SHADE_50;
                at = A(TUI_CYAN, TUI_BLACK);
                break;
            case LS_OTA_ST_CURRENT:
            case LS_OTA_ST_UPDATED:
                ch = LS_TUI_SHADE_50;
                at = (i == (int)(t / 50) % (len + 6)) ? A(BR(TUI_WHITE), TUI_BLACK) : A(BR(TUI_GREEN), TUI_BLACK);
                break;
            case LS_OTA_ST_FAILED:
                if (abs(i - len / 2) > 1) { ch = LS_TUI_SHADE_25; at = A(TUI_RED, TUI_BLACK); }
                else if (lane == 0) { ch = 'x'; at = A(BR(TUI_RED), TUI_BLACK); }
                break;
            default:
                if (lane == 0 && (i & 1)) { ch = '.'; at = LS_ATTR_FAINT; }
            }
            if (ch != ' ') put(sf, clip, cx, cy, ch, at);
        }
}

/* ---------------------------------------------------------------- steps -- */

static void steps(tui_surface *sf, tui_rect clip, int y, long st, long got, long size, int64_t t)
{
    static const char *const LONG_[] = { "CHECK", "DOWNLOAD", "VERIFY", "INSTALL", "RESTART" };
    static const char *const MID_[] = { "CHECK", "GET", "VERIFY", "INSTALL", "BOOT" };
    static const char *const SHORT_[] = { "CHK", "GET", "VER", "INS", "RST" };
    const char *const *name = clip.w >= 55 ? LONG_ : clip.w >= 47 ? MID_ : SHORT_;

    int active = -1, done = 0, failed = -1;
    switch (st) {
    case LS_OTA_ST_WIFI: case LS_OTA_ST_CHECKING: active = 0; break;
    case LS_OTA_ST_CURRENT:     done = 1; break;
    case LS_OTA_ST_AVAILABLE: case LS_OTA_ST_ASK: case LS_OTA_ST_PARKING: done = 1; break;
    case LS_OTA_ST_DOWNLOADING: done = 1; active = 1; break;
    case LS_OTA_ST_VERIFYING:   done = 2; active = 2; break;
    case LS_OTA_ST_RESTARTING:  done = 4; active = 4; break;
    case LS_OTA_ST_UPDATED:     done = 5; break;
    case LS_OTA_ST_FAILED:
        failed = got <= 0 ? 0 : got < size ? 1 : 2;
        done = failed;
        break;
    default: break;
    }
    int width = 0;
    for (int i = 0; i < 5; i++) width += (int)strlen(name[i]) + 2 + (i ? 3 : 0);
    fill(sf, clip, tui_rect_make(clip.x, y, clip.w, 1), ' ', A(TUI_WHITE, TUI_BLACK));
    int x = clip.x + (clip.w - width) / 2;
    static const char SPIN[] = "|/-\\";
    for (int i = 0; i < 5; i++) {
        if (i) {
            /* the arrows between steps light up as the work passes them */
            const bool lit = i <= done;
            const bool moving = i == active && ((t / 150) & 1);
            tui_put_str(sf, clip, x, y, moving ? "=> " : " > ", lit || moving ? A(BR(TUI_GREEN), TUI_BLACK) : LS_ATTR_FAINT);
            x += 3;
        }
        char chip[16];
        snprintf(chip, sizeof(chip), " %s ", name[i]);
        uint8_t at = LS_ATTR_FAINT;
        if (i == failed)      at = A(BR(TUI_WHITE), TUI_RED);
        else if (i == active) at = A(TUI_BLACK, (t / 300) & 1 ? BR(TUI_YELLOW) : TUI_YELLOW);
        else if (i < done)    at = A(TUI_BLACK, TUI_GREEN);
        tui_put_str(sf, clip, x, y, chip, at);
        if (i == active)
            put(sf, clip, x + (int)strlen(chip) - 1, y, SPIN[(t / 120) % 4], A(TUI_BLACK, BR(TUI_YELLOW)));
        x += (int)strlen(chip);
    }
}

/* ----------------------------------------------------------------- hero -- */

/* Where there is room: the percentage in figures as tall as a thumb while it
   downloads, otherwise one word in block letters with colour running down.
   Returns where the word went, so a tap on READY can install; the figures
   are not a button and come back empty. */
enum { HERO_H = 12 };

static tui_rect hero(tui_surface *sf, tui_rect clip, int y, long st, long got, long size,
                     bool retry, int64_t t)
{
    static const uint8_t HOT[] = { BR(TUI_YELLOW), BR(TUI_WHITE), BR(TUI_YELLOW), TUI_YELLOW, BR(TUI_RED), TUI_YELLOW };
    fill(sf, clip, tui_rect_make(clip.x, y, clip.w, HERO_H), ' ', A(TUI_WHITE, TUI_BLACK));
    if ((st == LS_OTA_ST_DOWNLOADING || st == LS_OTA_ST_PARKING) && size > 0) {
        char num[8];
        snprintf(num, sizeof(num), "%d", (int)((int64_t)got * 100 / size));
        const int n = (int)strlen(num), cw = 10, total = n * cw + 3;
        const int x = clip.x + (clip.w - total) / 2;
        for (int i = 0; i < n; i++)
            ls_glyph_draw(sf, tui_rect_make(x + i * cw, y, cw, HERO_H), num[i],
                          A(HOT[((int)(t / 140) + i) % 6], TUI_BLACK));
        tui_put_str(sf, clip, x + n * cw, y + HERO_H - 3, "%", A(BR(TUI_YELLOW), TUI_BLACK));
        return tui_rect_make(0, 0, 0, 0);
    }
    const char *word = st == LS_OTA_ST_ASK ? ((int)strlen(s_guest) * 4 - 1 <= clip.w ? s_guest : "SLOT 2")
                     : st == LS_OTA_ST_AVAILABLE ? (retry ? "RETRY" : "READY") : st == LS_OTA_ST_CURRENT ? "LATEST"
                     : st == LS_OTA_ST_UPDATED ? "UPDATED" : st == LS_OTA_ST_FAILED ? "FAILED"
                     : st == LS_OTA_ST_VERIFYING ? "VERIFY" : st == LS_OTA_ST_RESTARTING ? (ready_to_restart(st) ? "DONE" : "REBOOT")
                     : st == LS_OTA_ST_CHECKING ? "CHECK" : st == LS_OTA_ST_WIFI ? "WIFI" : "UPDATE";
    /* The same figures as the percentage: six cells wide where the word
       fits at that, three where it does not, ten rows tall either way. */
    const int n = (int)strlen(word);
    int pitch = 7, rw = 10, inset = 2;
    if (n * pitch - 1 > clip.w) { pitch = 4; rw = 5; inset = 1; }
    if (n * pitch - 1 > clip.w) return tui_rect_make(0, 0, 0, 0);
    const int x0 = clip.x + (clip.w - (n * pitch - 1)) / 2;
    const uint8_t base = hue_of(st);
    const int shine = (int)(t / 130) % (n + 5);
    static const uint8_t RAIN[] = { BR(TUI_RED), BR(TUI_YELLOW), BR(TUI_GREEN), BR(TUI_CYAN), BR(TUI_BLUE), BR(TUI_MAGENTA) };
    for (int i = 0; i < n; i++) {
        uint8_t fg = i == shine ? BR(TUI_WHITE) : (i == shine - 1 || i == shine + 1) ? BR(base & 7) : base;
        if (st == LS_OTA_ST_UPDATED) fg = RAIN[(i + (int)(t / 160)) % 6];
        if (st == LS_OTA_ST_FAILED && (noise(i, (int)(t / 90)) & 7) == 0) fg = BR(TUI_WHITE);
        if (word[i] == '-') fill(sf, clip, tui_rect_make(x0 + i * pitch, y + HERO_H / 2 - 1, pitch - 1, 2), LS_TUI_BLOCK_FULL, A(fg, TUI_BLACK));
        else if (ls_glyph_has(word[i]))
            ls_glyph_draw(sf, tui_rect_make(x0 + i * pitch - inset, y, rw, HERO_H), word[i], A(fg, TUI_BLACK));
    }
    return tui_rect_make(x0 - 1, y, n * pitch + 1, HERO_H);
}

/* --------------------------------------------------------------- button -- */

/* The one thing to press now, as big as the room allows. Eight rows or more
   get a pill in the state's colour with the word on it in block letters and
   a line under it; fewer get one row of text. Either way it breathes (the
   edges swell from half rows to whole ones and the colour brightens), a
   glare crosses it, and chevrons march in from both sides when they fit.
   Returns the rect a tap counts in. */
static tui_rect cta(tui_surface *sf, tui_rect clip, int y, int room, const char *label,
                    const char *sub, uint8_t hue, int64_t t, bool march)
{
    const bool big = room >= 8;
    const int h = big ? 8 : 3, n = (int)strlen(label), ns = (int)strlen(sub);
    const int text_w = big ? n * 4 - 1 : n + 3 + ns;
    int w = text_w + 4;
    if (big && ns + 4 > w) w = ns + 4;
    const int chevrons = !march ? 0 : w + 14 <= clip.w ? 2 : w + 8 <= clip.w ? 1 : 0;      /* a side */
    if (w > clip.w) w = clip.w;
    const int x = clip.x + (clip.w - w) / 2;

    /* the breath: half rows and the plain colour, then whole rows and the
       bright one, a little over once a second */
    const int breath = (int)(t / 350) % 4;
    const bool swell = breath == 1 || breath == 2;
    const uint8_t body = swell ? BR(hue & 7) : (uint8_t)(hue & 7);
    const int glare = (int)(t / 28) % (w + h * 2 + 24) - h * 2;

    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {
            const int cx = x + c, cy = y + r;
            const bool top = r == 0, bottom = r == h - 1, left = c == 0, right = c == w - 1;
            if (top || bottom) {
                /* the rim: the inner half row, or all of it while it swells,
                   with the outside corner left off so the ends stay round */
                char ch;
                if (top && left)          ch = swell ? LS_TUI_QUAD(0, 1, 1, 1) : LS_TUI_QUAD(0, 0, 0, 1);
                else if (top && right)    ch = swell ? LS_TUI_QUAD(1, 0, 1, 1) : LS_TUI_QUAD(0, 0, 1, 0);
                else if (left)            ch = swell ? LS_TUI_QUAD(1, 1, 0, 1) : LS_TUI_QUAD(0, 1, 0, 0);
                else if (right)           ch = swell ? LS_TUI_QUAD(1, 1, 1, 0) : LS_TUI_QUAD(1, 0, 0, 0);
                else                      ch = swell ? LS_TUI_BLOCK_FULL : top ? LS_TUI_BLOCK_LOWER : LS_TUI_BLOCK_UPPER;
                put(sf, clip, cx, cy, ch, A(body, TUI_BLACK));
                continue;
            }
            const bool lit = c - r * 2 >= glare && c - r * 2 < glare + 3;
            put(sf, clip, cx, cy, lit ? LS_TUI_SHADE_50 : ' ', A(BR(TUI_WHITE), body));
        }

    char l[64];
    if (big) {
        const int x0 = x + (w - text_w) / 2;
        for (int i = 0; i < n; i++)
            ls_glyph_draw(sf, tui_rect_make(x0 + i * 4 - 1, y + 1, 5, 6), label[i], A(BR(TUI_WHITE), body));
        snprintf(l, sizeof(l), "%.*s", w - 2, sub);
        tui_put_str(sf, clip, x + (w - (int)strlen(l)) / 2, y + h - 2, l, A(TUI_BLACK, body));
    } else {
        char full[64];
        snprintf(full, sizeof(full), "%s   %s", label, sub);
        snprintf(l, sizeof(l), "%.*s", w - 2 > 0 ? w - 2 : 0, full);
        const int lx = x + (w - (int)strlen(l)) / 2;
        tui_put_str(sf, clip, lx, y + 1, l, A(TUI_BLACK, body));
        snprintf(full, sizeof(full), "%.*s", (int)strlen(l), label);
        tui_put_str(sf, clip, lx, y + 1, full, A(BR(TUI_WHITE), body));
    }

    if (chevrons) {
        /* the lit chevron moving in toward the button; a lone one blinks */
        const int mid = y + h / 2 - (big ? 1 : 0), tall = big ? 1 : 0;
        const int lit = chevrons - 1 - (int)(t / 250) % 2;
        for (int k = 0; k < chevrons; k++) {
            const uint8_t at = k == lit ? A(BR(TUI_WHITE), TUI_BLACK) : A(hue, TUI_BLACK);
            const int lx = x - 3 - k * 3, rx = x + w + 1 + k * 3;
            if (tall) {
                put(sf, clip, lx, mid - 1, '\\', at);
                put(sf, clip, lx + 1, mid, '>', at);
                put(sf, clip, lx, mid + 1, '/', at);
                put(sf, clip, rx + 1, mid - 1, '/', at);
                put(sf, clip, rx, mid, '<', at);
                put(sf, clip, rx + 1, mid + 1, '\\', at);
            } else {
                put(sf, clip, lx + 1, mid, '>', at);
                put(sf, clip, rx, mid, '<', at);
            }
        }
    }
    return tui_rect_make(x, y, w, h);
}

/* A copy needs the card; clearing a damaged app does not. */
static bool can_yes(void) { return s_guest_bad || ls_sdcard_mounted(); }

/* PARK and KEEP side by side, the same size: the answers to the question. */
static void two(tui_surface *sf, tui_rect clip, int y, int room, const char *sub)
{
    const int half = clip.w / 2;
    s_cta = cta(sf, tui_rect_make(clip.x, clip.y, half, clip.h), y, room, s_guest_bad ? "CLEAR" : "PARK", sub,
                can_yes() ? TUI_GREEN : TUI_RED, 0, false);
    s_keep = cta(sf, tui_rect_make(clip.x + half, clip.y, clip.w - half, clip.h), y, room, "KEEP", "no update",
                 TUI_BLUE, 0, false);
    s_cta_on = s_keep_on = true;
}

/* ------------------------------------------------------------- progress -- */

static void progress(tui_surface *sf, tui_rect clip, int y, int rows, long st, long got, long size, int64_t t)
{
    const int w = clip.w;
    int halves = 0;
    if ((st == LS_OTA_ST_DOWNLOADING || st == LS_OTA_ST_PARKING) && size > 0) halves = (int)((int64_t)got * w * 2 / size);
    else if (st == LS_OTA_ST_VERIFYING || st == LS_OTA_ST_RESTARTING || st == LS_OTA_ST_UPDATED) halves = w * 2;
    else if (st == LS_OTA_ST_FAILED && size > 0 && got > 0) halves = (int)((int64_t)got * w * 2 / size);

    fill(sf, clip, tui_rect_make(clip.x, y, w, rows + 1), ' ', A(TUI_WHITE, TUI_BLACK));
    const int shine = halves > 4 ? (int)(t / 25) % (halves / 2 + 8) : -1;
    for (int r = 0; r < rows; r++)
        for (int i = 0; i < w; i++) {
            /* red through yellow to green along the bar; one colour for the
               stages after the download */
            uint8_t fill = i < w / 3 ? BR(TUI_RED) : i < w * 2 / 3 ? BR(TUI_YELLOW) : BR(TUI_GREEN);
            if (st == LS_OTA_ST_VERIFYING || st == LS_OTA_ST_RESTARTING || st == LS_OTA_ST_PARKING) fill = BR(TUI_CYAN);
            if (st == LS_OTA_ST_UPDATED) fill = BR(TUI_GREEN);
            if (st == LS_OTA_ST_FAILED) fill = TUI_RED;
            char ch = LS_TUI_SHADE_25;
            uint8_t at = LS_ATTR_FAINT;
            if (halves >= (i + 1) * 2) {
                ch = LS_TUI_BLOCK_FULL;
                at = abs(i - (shine - r)) <= 1 ? A(BR(TUI_WHITE), TUI_BLACK) : A(fill, TUI_BLACK);
            } else if (halves == i * 2 + 1) {
                ch = LS_TUI_BLOCK_LEFT;
                at = A(fill, TUI_BLACK);
            }
            put(sf, clip, clip.x + i, y + r, ch, at);
        }
    /* sparks off the leading edge while it moves */
    if (st == LS_OTA_ST_DOWNLOADING && halves > 0 && halves < w * 2) {
        const int ex = clip.x + halves / 2;
        for (int s = 0; s < 4; s++) {
            const uint32_t h = noise(s, (int)(t / 90));
            put(sf, clip, ex + (int)(h % 3), y - 1 + (int)((h >> 4) % (unsigned)(rows + 2)),
                (h >> 8) & 1 ? '*' : '.', A(BR((h >> 9) & 1 ? TUI_WHITE : TUI_YELLOW), TUI_BLACK));
        }
    }

    char line[96] = "";
    if (st == LS_OTA_ST_DOWNLOADING && size > 0) {
        const int pct = (int)((int64_t)got * 100 / size);
        if (s_rate > 1)
            LS_SNPRINTF(t_ls_update_view_2f_2f_mb_d, line, sizeof(line), "%.2f / %.2f MB   %d%%   %.0f KB/s   %d s left",
                     got / 1048576.0, size / 1048576.0, pct, s_rate / 1024.0, (int)((size - got) / s_rate));
        else
            LS_SNPRINTF(t_ls_update_view_2f_2f_mb_d_2, line, sizeof(line), "%.2f / %.2f MB   %d%%", got / 1048576.0, size / 1048576.0, pct);
    } else if (st == LS_OTA_ST_PARKING) {
        snprintf(line, sizeof(line), "%s, then the update", s_guest);
    } else if (st == LS_OTA_ST_VERIFYING) {
        LS_SNPRINTF(t_ls_update_view_2f_mb_in_sha, line, sizeof(line), "%.2f MB in: SHA-256 and the image check", size / 1048576.0);
    } else if (st == LS_OTA_ST_RESTARTING) {
        LS_SNPUTS(t_ls_update_view_written_to_the_other, line, sizeof(line), "written to the other slot; restarting into it");
    } else if (st == LS_OTA_ST_UPDATED) {
        LS_SNPUTS(t_ls_update_view_running_the_new_build, line, sizeof(line), "running the new build");
    }
    if (line[0]) centre(sf, clip, y + rows, line, A(BR(TUI_WHITE), TUI_BLACK));
}

/* -------------------------------------------------------------- details -- */

typedef struct { const char *p; int n; } span_t;

/* `s` broken into lines of at most `room` columns, at spaces where one is
   near enough. Returns how many, up to `cap`. */
static int wrap(const char *s, int room, span_t *out, int cap)
{
    int k = 0;
    while (*s && k < cap) {
        int n = (int)strlen(s);
        if (n > room) {
            n = room;
            while (n > room / 2 && s[n] != ' ') n--;
            if (s[n] != ' ') n = room;
        }
        out[k].p = s;
        out[k].n = n;
        k++;
        s += n;
        while (*s == ' ') s++;
    }
    return k;
}

enum { KEY_W = 12 };                        /* "running", "server" and the rest */

static int detail(tui_surface *sf, tui_rect clip, int y, const char *key, const char *val, uint8_t at)
{
    if (y >= clip.y + clip.h) return y;
    tui_put_str(sf, clip, clip.x, y, key, LS_ATTR_DIM);
    const int room = clip.w - KEY_W;
    if (room < 4) return y + 1;
    span_t line[8];
    const int n = wrap(val, room, line, 8);
    for (int i = 0; i < n && y < clip.y + clip.h; i++, y++) {
        char row[160];
        snprintf(row, sizeof(row), "%.*s", line[i].n, line[i].p);
        tui_put_str(sf, clip, clip.x + KEY_W, y, row, at);
    }
    return n ? y : y + 1;
}

static void details(tui_surface *sf, tui_rect r, long st, long trial, const char *run,
                    const char *offer, const char *failed, int64_t t)
{
    if (r.h <= 0) return;
    fill(sf, r, r, ' ', A(TUI_WHITE, TUI_BLACK));
    int y = r.y;
    y = detail(sf, r, y, "running", run[0] ? run : "?", A(BR(TUI_WHITE), TUI_BLACK));
    y = detail(sf, r, y, "server", offer[0] ? offer : st == LS_OTA_ST_CURRENT ? "nothing published yet" : "not checked yet",
               st == LS_OTA_ST_AVAILABLE ? A(BR(TUI_MAGENTA), TUI_BLACK) : A(TUI_WHITE, TUI_BLACK));
    if (st == LS_OTA_ST_ASK) {
        if (s_guest_bad) {
            y = detail(sf, r, y, "slot 2", "the app is damaged and cannot start", A(BR(TUI_YELLOW), TUI_BLACK));
            detail(sf, r, y, "CLEAR", "no copy, then installs", A(BR(TUI_GREEN), TUI_BLACK));
            return;
        }
        y = detail(sf, r, y, "slot 2", "the update goes here", A(BR(TUI_YELLOW), TUI_BLACK));
        const bool in = ls_sdcard_mounted();
        y = detail(sf, r, y, "PARK", in ? "checked copy on SD, then installs" : "needs an SD card in the board",
                   in ? A(BR(TUI_GREEN), TUI_BLACK) : A(BR(TUI_RED), TUI_BLACK));
        y = detail(sf, r, y, "load again", "MODULES", A(BR(TUI_CYAN), TUI_BLACK));
        return;
    }
    if (s_home_chan[0]) {
        char chan[12], line[48];
        channel_text(chan, sizeof(chan));
        if (strcmp(chan, s_home_chan)) snprintf(line, sizeof(line), "%s for this check, then %s", chan, s_home_chan);
        else snprintf(line, sizeof(line), "%s", chan);
        y = detail(sf, r, y, "channel", line, A(BR(!strcmp(chan, "STABLE") ? TUI_GREEN : TUI_YELLOW), TUI_BLACK));
    }
    if (failed[0]) {
        /* the bootloader put this build back after the last one would not
           start */
        char v[32], line[80];
        release_of(failed, v, sizeof(v));
        LS_SNPRINTF(t_ls_update_view_s_did_not_start, line, sizeof(line), "%s did not start, so this build came back", v);
        y = detail(sf, r, y, "last try", line, A(BR(TUI_RED), TUI_BLACK));
    }
    if (st == LS_OTA_ST_UPDATED) {
        char line[48];
        if (trial > 0) {
            /* a fuse burning down to "kept" */
            char fuse[24];
            const int n = trial > 20 ? 20 : (int)trial;
            for (int i = 0; i < n; i++) fuse[i] = i == n - 1 && ((t / 200) & 1) ? '*' : '=';
            fuse[n] = 0;
            snprintf(line, sizeof(line), "%s %ld s", fuse, trial);
        } else if (trial < 0) {
            snprintf(line, sizeof(line), trial == -2 ? "validation failed; still pending" : "waiting for health checks");
        } else {
            snprintf(line, sizeof(line), "kept");
        }
        detail(sf, r, y, "trial", line, A(BR(TUI_GREEN), TUI_BLACK));
    }
}

/* ----------------------------------------------------------------- page -- */

/* Whether a press does anything: not while a job runs, and not while a new
   build is proving itself, where a check would hide the trial. */
static bool pressable(long st, long trial)
{
    return !working(st) && !(st == LS_OTA_ST_UPDATED && trial != 0);
}

/* The question is answered with ota.park: 1 saves the app and installs, 0
   leaves everything as it is. The press that opened it does not count: a
   double tap on INSTALL would otherwise answer it unread. */
static bool answer(bool park)
{
    long st = -1;
    if (!get_int("ota.stage", &st) || st != LS_OTA_ST_ASK) return false;
    if (!s_ask_us || esp_timer_get_time() - s_ask_us < 600000) return true;
    if (park && !can_yes()) return true;
    ls_args_t in = { 0 };
    ls_val_t out;
    in.n = 1;
    in.v[0].kind = LS_VAL_INT;
    in.v[0].i = park;
    ls_action_call("ota.park", &in, &out, LS_CAP_STORE | LS_CAP_POWER);
    return true;
}

/* A press: check, or install what the check found. */
static void step(void)
{
    if (answer(true)) return;
    long st = -1, trial = 0;
    if (!get_int("ota.stage", &st)) return;
    get_int("ota.trial", &trial);
    if (!pressable(st, trial)) return;
    ls_args_t in = { 0 };
    ls_val_t out;
    ls_action_call("ota.step", &in, &out, LS_CAP_STORE | LS_CAP_POWER);
}

/* CHANNEL: the next check reads the public stable build once (and may go
   back to it), or this board's own channel again. */
static void channel(void)
{
    if (answer(false)) return;                 /* KEEP has its place while it asks */
    ls_args_t in = { 0 };
    ls_val_t out;
    ls_action_call("ota.channel", &in, &out, LS_CAP_STORE);
}

/* ------------------------------------------------------------- the desk -- */

#if LS_TUI_HAS_COMPACT
/* In a desk window UPDATE is an updater dialog: a menu bar, the versions as
   form rows, the steps with a progress bar and the percent on a VFD, a log
   well of what happened, and the buttons at the bottom right. The scene,
   the block-letter word and the big button are the handheld's. */
#include "esp_attr.h"

enum { UC_C6 = 1, UC_CHANNEL, UC_STEP };   /* the buttons' order, left to right */
enum { LOG_N = 16, LOG_W = 80 };

static EXT_RAM_BSS_ATTR ls_dui_hits_t s_hits;
static EXT_RAM_BSS_ATTR ls_dui_appbar_t s_bar;
static EXT_RAM_BSS_ATTR char s_log[LOG_N][LOG_W];
static EXT_RAM_BSS_ATTR uint8_t s_log_hue[LOG_N];
static EXT_RAM_BSS_ATTR char s_log_last[LOG_W];
static int s_log_n;
static bool s_desk_drawn;
static const char *s_press;                 /* what the default button does now, NULL: nothing */

/* A line in the log each time the state line changes; nothing on a timer. */
static void log_note(const char *state, uint8_t hue)
{
    if (!state[0] || !strcmp(state, s_log_last)) return;
    snprintf(s_log_last, sizeof(s_log_last), "%s", state);
    const long s = (long)(esp_timer_get_time() / 1000000);
    char *line = s_log[s_log_n % LOG_N];
    snprintf(line, LOG_W, "%02ld:%02ld:%02ld  %s", s / 3600, s / 60 % 60, s % 60, state);
    s_log_hue[s_log_n % LOG_N] = hue;
    s_log_n++;
}

static void desk_menu(ls_dui_menu_t *m, int which)
{
    (void)which;
    char chan[12], label[44];
    channel_text(chan, sizeof(chan));
    snprintf(label, sizeof(label), "%s", s_press ? s_press : "Check for updates");
    ls_dui_menu_item(m, label, "Enter", UC_STEP, s_press ? 0 : LS_DUI_OFF);
    ls_dui_menu_rule(m);
    if (s_ask_us) snprintf(label, sizeof(label), "Keep %s", s_guest);
    else snprintf(label, sizeof(label), "Channel: %s", chan[0] ? chan : "...");
    ls_dui_menu_item(m, label, s_ask_us ? "N" : "H", UC_CHANNEL, 0);
    ls_dui_menu_item(m, "C6 radio firmware...", "C", UC_C6, 0);
}

/* The five steps on one row: done ticked, the one under way pointed at,
   the failed one crossed, the rest quiet. */
static void desk_steps(tui_surface *sf, tui_rect clip, int x, int y, long st, long got, long size)
{
    static const char *const NAME[] = { "Check", "Download", "Verify", "Install", "Restart" };
    int active = -1, done = 0, failed = -1;
    switch (st) {
    case LS_OTA_ST_WIFI: case LS_OTA_ST_CHECKING: active = 0; break;
    case LS_OTA_ST_CURRENT: case LS_OTA_ST_AVAILABLE:
    case LS_OTA_ST_ASK: case LS_OTA_ST_PARKING: done = 1; break;
    case LS_OTA_ST_DOWNLOADING: done = 1; active = 1; break;
    case LS_OTA_ST_VERIFYING:   done = 2; active = 2; break;
    case LS_OTA_ST_RESTARTING:  done = 4; active = ready_to_restart(st) ? -1 : 4; break;
    case LS_OTA_ST_UPDATED:     done = 5; break;
    case LS_OTA_ST_FAILED:      failed = got <= 0 ? 0 : got < size ? 1 : 2; done = failed; break;
    default: break;
    }
    const uint8_t dim = ls_ink(LS_INK_DIM, LS_ATTR_DIM);
    for (int i = 0; i < 5; i++) {
        if (i) { tui_put_str(sf, clip, x, y, " > ", dim); x += 3; }
        int cp = LS_SHAPE_DOT;
        uint8_t mark = dim, word = dim;
        if (i == failed) { cp = LS_SHAPE_TIMES; mark = word = ls_ink(LS_INK_BAD, A(BR(TUI_RED), TUI_BLACK)); }
        else if (i == active) { cp = LS_SHAPE_RIGHT; mark = word = ls_ink(LS_INK_ACCENT, A(BR(TUI_CYAN), TUI_BLACK)); }
        else if (i < done) { cp = LS_SHAPE_CHECK; mark = ls_ink(LS_INK_GOOD, A(BR(TUI_GREEN), TUI_BLACK));
                             word = ls_ink(LS_INK_TEXT, A(TUI_WHITE, TUI_BLACK)); }
        ls_box_put(sf, clip, x, y, cp, mark);
        tui_put_str(sf, clip, x + 2, y, NAME[i], word);
        x += 2 + (int)strlen(NAME[i]);
    }
}

static void desk_dialog(tui_surface *sf, tui_rect a, long st, long got, long size, long trial,
                        const char *run, const char *offer, const char *failed, const char *state,
                        const char *chan, bool ready, long left)
{
    s_desk_drawn = true;
    s_hits.n = 0;
    static const char *const TITLES[] = { "Update" };
    ls_dui_appbar_draw(sf, tui_rect_make(a.x, a.y, a.w, 1), &s_bar, TITLES, 1, TUI_CYAN, desk_menu);
    const uint8_t text = ls_ink(LS_INK_TEXT, A(TUI_WHITE, TUI_BLACK));
    const uint8_t strong = ls_ink(LS_INK_STRONG, A(BR(TUI_WHITE), TUI_BLACK));
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 1);
    int y = in.y;

    /* The versions: what runs here, what the server has, the channel. */
    const bool extra = failed[0] || st == LS_OTA_ST_UPDATED;
    const int vh = extra ? 6 : 5;
    const tui_rect vg = ls_dui_group(sf, tui_rect_make(in.x, y, in.w, vh), "LakeShark firmware");
    const bool two = vg.w >= 70;
    const int lw = 15, fw = two ? vg.w - 2 - lw - 30 : vg.w - 2 - lw;
    char v[64], sz[24];
    ls_dui_prop(sf, vg, vg.x + 1, vg.y, lw, "This board", run[0] ? run : "?", fw, strong);
    snprintf(v, sizeof(v), "%s", offer[0] ? offer : st == LS_OTA_ST_CURRENT ? "nothing newer published" : "not checked yet");
    ls_dui_prop(sf, vg, vg.x + 1, vg.y + 1, lw, "On the server", v, fw,
                st == LS_OTA_ST_AVAILABLE ? ls_ink(LS_INK_ACCENT, A(BR(TUI_MAGENTA), TUI_BLACK)) : text);
    static const char *const WORD[] = {
        [LS_OTA_ST_IDLE] = "Not checked", [LS_OTA_ST_WIFI] = "Joining WiFi", [LS_OTA_ST_CHECKING] = "Asking",
        [LS_OTA_ST_CURRENT] = "Up to date", [LS_OTA_ST_AVAILABLE] = "Update ready", [LS_OTA_ST_DOWNLOADING] = "Downloading",
        [LS_OTA_ST_VERIFYING] = "Checking", [LS_OTA_ST_RESTARTING] = "Restarting", [LS_OTA_ST_UPDATED] = "Updated",
        [LS_OTA_ST_FAILED] = "Failed", [LS_OTA_ST_ASK] = "Slot 2 is taken", [LS_OTA_ST_PARKING] = "Parking the app",
    };
    const char *word = st >= 0 && st < (long)(sizeof(WORD) / sizeof(WORD[0])) && WORD[st] ? WORD[st] : "?";
    if (ready) word = "Ready to restart";
    const uint8_t whue = st == LS_OTA_ST_FAILED ? ls_ink(LS_INK_BAD, A(BR(TUI_RED), TUI_BLACK))
                       : st == LS_OTA_ST_CURRENT || st == LS_OTA_ST_UPDATED || ready ? ls_ink(LS_INK_GOOD, A(BR(TUI_GREEN), TUI_BLACK))
                       : st == LS_OTA_ST_AVAILABLE ? ls_ink(LS_INK_ACCENT, A(BR(TUI_MAGENTA), TUI_BLACK)) : strong;
    if (size > 0) snprintf(sz, sizeof(sz), "%.2f MB", size / 1048576.0);
    else snprintf(sz, sizeof(sz), "-");
    if (two) {
        const int rx = vg.x + 1 + lw + fw + 2;
        ls_dui_prop(sf, vg, rx, vg.y, 10, "Channel", chan[0] ? chan : "...", 0, strong);
        ls_dui_prop(sf, vg, rx, vg.y + 1, 10, "Size", sz, 0, text);
        if (size > 0) snprintf(v, sizeof(v), "%.2f MB", got / 1048576.0);
        else snprintf(v, sizeof(v), "-");
        ls_dui_prop(sf, vg, rx, vg.y + 2, 10, "Received", v, 0, text);
        ls_dui_prop(sf, vg, vg.x + 1, vg.y + 2, lw, "State", word, fw, whue);
    } else {
        snprintf(v, sizeof(v), "%s   channel %s", word, chan[0] ? chan : "...");
        ls_dui_prop(sf, vg, vg.x + 1, vg.y + 2, lw, "State", v, fw, whue);
    }
    if (failed[0]) {
        char rel[32];
        release_of(failed, rel, sizeof(rel));
        LS_SNPRINTF(t_ls_update_view_s_did_not_start, v, sizeof(v), "%s did not start, so this build came back", rel);
        ls_dui_prop(sf, vg, vg.x + 1, vg.y + 3, lw, "Last try", v, 0, ls_ink(LS_INK_BAD, A(BR(TUI_RED), TUI_BLACK)));
    } else if (st == LS_OTA_ST_UPDATED) {
        if (trial > 0) snprintf(v, sizeof(v), "proving itself: kept in %ld s", trial);
        else if (trial < 0) snprintf(v, sizeof(v), trial == -2 ? "validation failed; still pending" : "waiting for health checks");
        else snprintf(v, sizeof(v), "kept");
        ls_dui_prop(sf, vg, vg.x + 1, vg.y + 3, lw, "Trial", v, 0, ls_ink(LS_INK_GOOD, A(BR(TUI_GREEN), TUI_BLACK)));
    }
    y += vh;

    /* The steps, the bar and the figures. */
    const int ph = 5;
    const tui_rect pg = ls_dui_group(sf, tui_rect_make(in.x, y, in.w, ph), "Progress");
    const int vfd_w = pg.w >= 60 ? 14 : 0;
    const int bw = pg.w - 2 - (vfd_w ? vfd_w + 2 : 0);
    desk_steps(sf, pg, pg.x + 1, pg.y, st, got, size);
    int pm = -1;
    if ((st == LS_OTA_ST_DOWNLOADING || st == LS_OTA_ST_FAILED || st == LS_OTA_ST_PARKING) && size > 0 && got > 0) pm = (int)((int64_t)got * 1000 / size);
    else if (st == LS_OTA_ST_VERIFYING || st == LS_OTA_ST_RESTARTING || st == LS_OTA_ST_UPDATED) pm = 1000;
    ls_dui_progress(sf, pg, pg.x + 1, pg.y + 1, bw, pm, NULL);
    char line[96] = "";
    if (st == LS_OTA_ST_DOWNLOADING && size > 0) {
        if (s_rate > 1)
            snprintf(line, sizeof(line), "%.2f of %.2f MB   %.0f KB/s   %d s left", got / 1048576.0, size / 1048576.0,
                     s_rate / 1024.0, (int)((size - got) / s_rate));
        else
            snprintf(line, sizeof(line), "%.2f of %.2f MB", got / 1048576.0, size / 1048576.0);
    } else if (ready) {
        LS_SNPRINTF(t_ls_update_view_restarts_by_itself_in, line, sizeof(line), "restarts by itself in %ld s", left);
    } else {
        snprintf(line, sizeof(line), "%s", state);
    }
    ls_safe_line(sf, tui_rect_make(pg.x + 1, pg.y + 2, bw, 1), pg.y + 2, line, text);
    if (vfd_w) {
        char fig[16] = "";
        if (pm >= 0) snprintf(fig, sizeof(fig), "%3d", pm / 10);
        ls_dui_vfd(sf, tui_rect_make(pg.x + pg.w - vfd_w - 1, pg.y, vfd_w, 3), fig, LS_DUI_VFD_GREEN);
    }
    y += ph;

    /* The log, newest last, down to the buttons. */
    const int by = in.y + in.h - 2;
    const tui_rect lw_r = ls_dui_well(sf, tui_rect_make(in.x, y, in.w, by - 1 - y), "Log");
    if (lw_r.h > 0) {
        const int n = s_log_n < LOG_N ? s_log_n : LOG_N;
        if (!n) ls_dui_empty(sf, lw_r, "Nothing has happened yet.", NULL);
        const int shown = n < lw_r.h ? n : lw_r.h;
        for (int i = 0; i < shown; i++) {
            const int k = (s_log_n - shown + i) % LOG_N;
            ls_safe_line(sf, tui_rect_make(lw_r.x + 1, lw_r.y + i, lw_r.w - 2, 1), lw_r.y + i, s_log[k],
                         i == shown - 1 ? ls_ink_hue(s_log_hue[k]) : text);
        }
    }

    /* The buttons: the radio's firmware, the channel, and the one thing a
       press does now, the default. */
    char cb[24], pb[24];
    if (st == LS_OTA_ST_ASK) snprintf(cb, sizeof(cb), "Keep, &no update");
    else snprintf(cb, sizeof(cb), "C&hannel: %s", chan[0] ? chan : "...");
    snprintf(pb, sizeof(pb), "&%s", s_press ? s_press : "Check now");
    const char *const labels[] = { "&C6 radio firmware...", cb, pb };
    const uint32_t off = (working(st) || ready ? 2u : 0u) | (s_press ? 0u : 4u);
    ls_dui_buttons(sf, tui_rect_make(in.x, by, in.w, 1), labels, 3, 2, off, 12, LS_DUI_B_FRAME, UC_C6, &s_hits);
    ls_dui_appbar_popup(sf, a, &s_bar);
}

static void desk_run(int cmd)
{
    if (cmd == UC_STEP) step();
    else if (cmd == UC_CHANNEL) channel();
    else if (cmd == UC_C6) { s_c6_page = true; ls_c6_view_enter(); }
}
#endif /* LS_TUI_HAS_COMPACT */

void ls_update_view_enter(void)
{
    s_c6_page = false;
    s_motion_got = -1;
    s_motion_us = esp_timer_get_time();
    s_got_prev = -1;
    s_rate = 0;
    s_cta_on = s_hero_on = false;
    long st = LS_OTA_ST_IDLE;
    if (!get_int("ota.stage", &st)) return;
    /* Opening the page is asking whether there is an update, unless one is
       already found or under way, or this boot is a new build proving
       itself. */
    s_ask_us = 0;
    if (st != LS_OTA_ST_AVAILABLE && st != LS_OTA_ST_RESTARTING && st != LS_OTA_ST_ASK) step();
}

void ls_update_view_draw(tui_surface *sf, tui_rect a)
{
#if LS_TUI_HAS_COMPACT
    s_desk_drawn = false;
#endif
    if (s_c6_page) { ls_c6_view_draw(sf, a); return; }
    long st = -1;
    if (!get_int("ota.stage", &st)) {
        ls_panel_notice(sf, a, NULL, LS_TEXT(t_ls_update_view_updates_over_wifi_are, "Updates over WiFi are not in this build"), LS_KEYS("ESC goes back", "BACK returns"));
        return;
    }
    if (a.w < 30 || a.h < 18) {
        ls_panel_notice(sf, a, NULL, "Enlarge the pane", LS_KEYS("ESC goes back", "BACK returns"));
        return;
    }
    int64_t t = 0; /* Only byte acknowledgements advance scene motion. */
    long got = 0, size = 0, trial = 0;
    get_int("ota.got", &got);
    get_int("ota.size", &size);
    get_int("ota.trial", &trial);
    char run[48], offer[48], failed[48], state[64];
    get_text("ota.running", run, sizeof(run));
    get_text("ota.build", offer, sizeof(offer));
    get_text("ota.failed", failed, sizeof(failed));
    get_text("ota.state", state, sizeof(state));
    /* "join WiFi first" and the like: say where WiFi is joined */
    if (st == LS_OTA_ST_FAILED && strstr(state, "WiFi") && strlen(state) < sizeof(state) - 16)
        strcat(state, ": LINK > Wi-Fi");
    s_cta_on = s_hero_on = s_keep_on = false;
    const bool ask = st == LS_OTA_ST_ASK, parking = st == LS_OTA_ST_PARKING;
    if (!ask) s_ask_us = 0;
    else if (!s_ask_us) s_ask_us = esp_timer_get_time() + 1;
    if (ask || parking) get_text("ota.guest", s_guest, sizeof(s_guest));
    long bad = 0;
    s_guest_bad = ask && get_int("ota.guest_bad", &bad) && bad;
    /* The save is measured on its own, and moves the scene as it goes. */
    if (parking) {
        got = 0;
        get_int("ota.saved", &got);
        size = 100;
        s_frame = (uint32_t)got;
        t = (int64_t)got * 90;
    }
    /* The app could not be saved: the check was fine, the download did not begin. */
    if (st == LS_OTA_ST_FAILED && !strncmp(state, "park:", 5)) got = 1;

    if (st == LS_OTA_ST_DOWNLOADING) {
        const int64_t now = esp_timer_get_time();
        if (s_got_prev < 0 || got < s_got_prev) { s_got_prev = got; s_got_us = now; s_rate = 0; }
        else if (now - s_got_us >= 500000) {
            const float inst = (float)(got - s_got_prev) * 1e6f / (float)(now - s_got_us);
            s_rate = s_rate > 0 ? s_rate * 0.7f + inst * 0.3f : inst;
            s_got_prev = got;
            s_got_us = now;
        }
        if (got != s_motion_got) { s_motion_got = got; s_motion_us = now; }
        s_frame = (uint32_t)got / 512;
        t = (int64_t)s_frame * 90;
        if (now - s_motion_us >= 2000000) {
            s_rate = 0;
            LS_SNPUTS(t_ls_update_view_waiting_for_update_data, state, sizeof(state), "waiting for update data");
        }
    }

    if (st == LS_OTA_ST_IDLE || st == LS_OTA_ST_CURRENT || st == LS_OTA_ST_AVAILABLE
        || st == LS_OTA_ST_UPDATED || ask || ready_to_restart(st)) t = 0;
    const bool busy = working(st);
    const bool ready = ready_to_restart(st);
    const long left = ready ? restart_left() : 0;
    /* what the scene shows: a build that is written and waiting looks like
       one that is up, and only the restart itself dissolves it */
    const long vis = ready ? LS_OTA_ST_UPDATED : st;
    const bool tappable = st == LS_OTA_ST_AVAILABLE || ready;
    const bool retry = st == LS_OTA_ST_AVAILABLE && failed[0] && !strcmp(failed, offer);
    char sub[24], csub[48], bsub[16];
    release_of(offer, sub, sizeof(sub));
    static const char *const DOING[LS_OTA_ST_PARKING + 1] = {
        [LS_OTA_ST_WIFI] = "wifi", [LS_OTA_ST_CHECKING] = "asking",
        [LS_OTA_ST_DOWNLOADING] = "loading", [LS_OTA_ST_VERIFYING] = "checks",
        [LS_OTA_ST_RESTARTING] = "reboot", [LS_OTA_ST_PARKING] = "to SD",
    };
    /* the one thing a press does now, if anything */
    const char *press = !pressable(st, trial) ? NULL
                      : ready ? "RESTART" : ask ? (s_guest_bad ? "CLEAR" : "PARK")
                      : st == LS_OTA_ST_AVAILABLE ? "INSTALL" : st == LS_OTA_ST_FAILED ? "RETRY" : "CHECK";
    snprintf(bsub, sizeof(bsub), "%ld s", left);
    if (ready)
        LS_SNPRINTF(t_ls_update_view_restarts_by_itself_in, csub, sizeof(csub), "restarts by itself in %ld s", left);
    else if (ask)
        snprintf(csub, sizeof(csub), can_yes() ? "then install" : "no SD card");
    else if (retry)
        snprintf(csub, sizeof(csub), "%s again", sub);
    else if (st == LS_OTA_ST_AVAILABLE)
        snprintf(csub, sizeof(csub), "%s  %.1f MB", sub, size / 1048576.0);
    else
        LS_SNPUTS(t_ls_update_view_ask_the_server_again, csub, sizeof(csub), "ask the server again");
    char chan[12];
    channel_text(chan, sizeof(chan));
    if (!s_home_chan[0]) snprintf(s_home_chan, sizeof(s_home_chan), "%s", chan);
    const bool once = strcmp(chan, s_home_chan) != 0, stable = !strcmp(s_home_chan, "STABLE");
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        s_press = !press ? NULL : ready ? "Restart now" : ask ? (s_guest_bad ? "Clear and install" : can_yes() ? "Park and install" : NULL) : retry || st == LS_OTA_ST_FAILED ? "Retry"
                : st == LS_OTA_ST_AVAILABLE ? "Install" : "Check now";
        ls_tui_status_set(state, NULL);
        log_note(state, hue_of(st));
        desk_dialog(sf, a, st, got, size, trial, run, offer, failed, state, chan, ready, left);
        return;
    }
#endif
#if LS_HAS_SLIDES
    if (ls_tui_is_square()) {
        /* What runs and what there is, the word, the steps, the bar; the
           three keys a thumb high at the foot. HOME is on the drop-down. */
        const ls_btn_t k[] = {
            { press ? press : "WAIT", busy ? DOING[st] : !press ? "trial" : ready ? bsub : st == LS_OTA_ST_AVAILABLE ? sub : "again", 0, tappable, !press, false },
            { "CHANNEL", chan[0] ? chan : "?", 'h', false, busy || ready, false },
            { "C6", "RADIO FW", 'c', false, false, false },
        };
        const tui_rect in = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 5);
        details(sf, tui_rect_make(in.x, in.y, in.w, 4), st, trial, run, offer, failed, t);
        s_hero = hero(sf, in, in.y + 4, st, got, size, retry, t);
        s_hero_on = tappable && s_hero.w > 0;
        steps(sf, in, in.y + 5 + HERO_H, st, got, size, t);
        progress(sf, in, in.y + 7 + HERO_H, 1, st, got, size, t);
        ls_safe_line(sf, a, in.y + in.h - 1, state, A(hue_of(st), TUI_BLACK));
        ls_btn_bar_square(sf, tui_rect_make(a.x + 1, a.y + a.h - 4, a.w - 2, 4), k, 3, -1, LS_BTN_SLOT_SCREEN);
        return;
    }
#endif
    const ls_btn_t btn[] = {
        { press ? press : "WAIT", busy ? DOING[st] : !press ? "trial" : ready ? bsub : ask ? "+ INSTALL" : st == LS_OTA_ST_AVAILABLE ? sub : "again",
          0, tappable, !press || (ask && !can_yes()), false },
        { ask ? "KEEP" : "CHANNEL", ask ? "NO UPDATE" : chan[0] ? chan : "...", ask ? 'n' : 'h', !ask && once, busy || ready || (!ask && stable), false },
        { "C6", "RADIO FW", 'c', false, false, false },
    };
    const bool desk = ls_tui_compact();
    if (desk) ls_btn_bar_raised_row(sf, tui_rect_make(a.x, a.y, a.w, 1), btn, 3, -1);
    else ls_btn_bar_raised_row(sf, tui_rect_make(a.x, a.y, a.w, 5), btn, 3, -1);

    const int top = desk ? 1 : 5;
    const tui_rect body = tui_rect_make(a.x, a.y + top, a.w, a.h - top);
    const uint8_t hue = hue_of(st);
    if (desk) tui_fill(sf, body, ' ', A(TUI_WHITE, TUI_BLACK));
    ls_panel_box(sf, body, "SYSTEM UPDATE", hue);
    /* No synthetic busy sweep; stage and received bytes are the feedback. */
    tui_rect in = tui_rect_make(body.x + 1, body.y + 1, body.w - 2, body.h - 2);
    const int pct = size > 0 ? (int)((int64_t)got * 100 / size) : 0;
    /* On the desk the state line is the window's status bar. */
    if (desk) {
        ls_tui_status_set(state, NULL);
        in = tui_rect_make(in.x + 1, in.y, in.w - 2, in.h + 1);
    }

    if (in.w >= 90 && in.h >= 17) {
        /* Landscape: the scene, steps and bar on the left; the figures and
           the details on the right. */
        const int lw = in.w * 55 / 100;
        tui_rect L = tui_rect_make(in.x + 1, in.y, lw - 2, in.h - 1);
        tui_rect R = tui_rect_make(in.x + lw + 1, in.y, in.w - lw - 2, in.h - 1);
        tui_rect scene_r = in;
        tui_rect detail_r = tui_rect_make(R.x, R.y + HERO_H + 1, R.w, R.h - HERO_H - 1);
        if (desk) {
            /* the scene and the big word on black glass, the details in a white well */
            scene_r = ls_dui_glass(sf, tui_rect_make(in.x, in.y, lw, in.h - 1));
            L = tui_rect_make(scene_r.x + 1, scene_r.y, scene_r.w - 2, scene_r.h);
            const tui_rect hg = ls_dui_glass(sf, tui_rect_make(in.x + lw + 1, in.y, in.w - lw - 1, HERO_H + 2));
            R = tui_rect_make(hg.x + 1, hg.y, hg.w - 2, hg.h);
            const tui_rect dw = ls_dui_well(sf, tui_rect_make(in.x + lw + 1, in.y + HERO_H + 2, in.w - lw - 1, in.h - HERO_H - 3), NULL);
            detail_r = tui_rect_make(dw.x + 1, dw.y, dw.w - 2, dw.h);
        }
        tui_rect hole;
        if (ls_tui_cutout(&hole) && hole.x > R.x && hole.x < R.x + R.w)
            R.w = hole.x - R.x - 2; /* Only this pane skirts the camera. */
        const int bx = L.x + 1, by = L.y + 1, cx = L.x + L.w - CLOUD_W - 1, cy = L.y + 1;
        background(sf, scene_r, vis, bx + BOARD_W / 2, by + 3, cx + CLOUD_W / 2, cy + 2, t, got, size);
        board(sf, L, bx, by, vis, pct, run, t);
        if (ask || parking) card(sf, L, cx, cy, vis, pct);
        else cloud(sf, L, cx, cy, vis, offer, t);
        pipe(sf, L, cx - 1, by + 3, -1, 0, cx - 1 - (bx + BOARD_W), vis, t, s_frame);
        int y = L.y + BOARD_H + 3;
        steps(sf, L, y, st, got, size, t);
        if (ask) {
            two(sf, L, y + 2, L.y + L.h - (y + 2), csub);
        } else if (press) {
            s_cta = cta(sf, L, y + 2, L.y + L.h - (y + 2), press, csub, hue, t, true);
            s_cta_on = true;
        } else {
            progress(sf, L, y + 2, 2, st, got, size, t);
        }
        s_hero = hero(sf, R, R.y, st, got, size, retry, t);
        s_hero_on = tappable && s_hero.w > 0;
        details(sf, detail_r, st, trial, run, offer, failed, t);
    } else {
        if (desk) in = ls_dui_glass(sf, tui_rect_make(in.x, in.y, in.w, in.h - 1));
        /* Portrait: the server on top, the pipe pouring down into the board,
           then the figures, the steps and the bar. A shorter pane drops the
           figures, then the scene, and keeps the bar and the words. */
        const bool roomy = in.h >= 50, scene = in.h >= 26 && in.w >= CLOUD_W + 2;
        const int cx = in.x + (in.w - CLOUD_W) / 2, bx = in.x + (in.w - BOARD_W) / 2;
        const int cy = in.y + (roomy ? 1 : 0);
        /* the pipe takes whatever height the rest leaves: more to watch */
        int pipe_len = roomy ? in.h - 46 : 3;
        if (pipe_len < 4) pipe_len = roomy ? 4 : 3;
        if (pipe_len > 14) pipe_len = 14;
        const int by = cy + CLOUD_H + pipe_len;
        background(sf, in, vis, bx + BOARD_W / 2, scene ? by + 3 : in.y + in.h / 2,
                   cx + CLOUD_W / 2, scene ? cy + 2 : in.y + 2, t, got, size);
        int y = in.y + 1;
        if (scene) {
            if (ask || parking) card(sf, in, cx, cy, vis, pct);
            else cloud(sf, in, cx, cy, vis, offer, t);
            pipe(sf, in, in.x + in.w / 2, cy + CLOUD_H, 0, 1, pipe_len, vis, t, s_frame);
            board(sf, in, bx, by, vis, pct, run, t);
            y = by + BOARD_H + 3;
        }
        const int last = in.y + in.h - 1;                  /* the state line's row */
        if (y < last) steps(sf, in, y, st, got, size, t);
        y += 2;
        if (roomy) {
            s_hero = hero(sf, in, y, st, got, size, retry, t);
            s_hero_on = tappable && s_hero.w > 0;
            y += HERO_H + 1;
        }
        if (press) {
            /* the button where the bar would be: big when the details can
               still have a few rows under it */
            const int room = last - y;
            if (room >= 3) {
                if (ask) two(sf, in, y, room >= 8 + 4 ? 8 : 3, csub);
                else s_cta = cta(sf, in, y, room >= 8 + 4 ? 8 : 3, press, csub, hue, t, true);
                s_cta_on = true;
                y += s_cta.h + 1;
            }
        } else {
            const int rows = roomy ? 3 : 1;
            if (y + rows < last)
                progress(sf, tui_rect_make(in.x + 2, in.y, in.w - 4, last - in.y), y, rows, st, got, size, t);
            y += rows + 2;
        }
        if (y < last && desk) {
            const tui_rect dw = ls_dui_well(sf, tui_rect_make(in.x + 1, y - 1, in.w - 2, last - y + 2), NULL);
            details(sf, tui_rect_make(dw.x + 1, dw.y, dw.w - 2, dw.h), st, trial, run, offer, failed, t);
        } else if (y < last)
            details(sf, tui_rect_make(in.x + 2, y, in.w - 4, last - y), st, trial, run, offer, failed, t);
    }

    if (desk) return;
    /* the one line that says it all, at the bottom, on its own black */
    fill(sf, in, tui_rect_make(in.x, in.y + in.h - 1, in.w, 1), ' ', A(TUI_WHITE, TUI_BLACK));
    ls_safe_line(sf, in, in.y + in.h - 1, state, A(hue, TUI_BLACK));
}

static bool inside(bool on, tui_rect r, int col, int row)
{
    return on && col >= r.x && col < r.x + r.w && row >= r.y && row < r.y + r.h;
}

bool ls_update_view_key(ls_tk_t k, char ch)
{
    if (s_c6_page) {
        if (k == LS_TK_ESC) {
            if (ls_c6_view_key(k, ch)) return true;
            ls_c6_view_leave(); s_c6_page = false; return true;
        }
        const bool used = ls_c6_view_key(k, ch);
        if (ls_c6_view_wants_back()) { ls_c6_view_leave(); s_c6_page = false; }
        return used;
    }
#if LS_TUI_HAS_COMPACT
    if (s_desk_drawn) {
        const int r = ls_dui_appbar_key(&s_bar, k, ch);
        if (r >= 0) { desk_run(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    if (ch == 'c' || ch == 'C') { s_c6_page = true; ls_c6_view_enter(); return true; }
    if (s_ask_us && (ch == 'n' || ch == 'N' || k == LS_TK_ESC)) { answer(false); return true; }
    if (s_ask_us && (ch == 'y' || ch == 'Y')) { answer(true); return true; }
    if (!s_ask_us && (ch == 'h' || ch == 'H')) { channel(); return true; }
    if (k != LS_TK_ENTER) return false;      /* ESC home, F-keys switch apps: the router's */
    step();
    return true;
}

bool ls_update_view_touch(int col, int row)
{
    if (s_c6_page) {
        if (ls_c6_view_touch(col, row)) s_c6_page = false;
        return false;
    }
#if LS_TUI_HAS_COMPACT
    if (s_desk_drawn) {
        int r = ls_dui_appbar_tap(&s_bar, col, row);
        if (r == LS_DUI_PASS) r = ls_dui_hits_at(&s_hits, col, row);
        if (r >= 0) desk_run(r);
        return false;
    }
#endif
    const int i = ls_btn_hit(col, row);
    if (i == 2) { s_c6_page = true; ls_c6_view_enter(); return false; }
    if (i == 1) { channel(); return false; }
    if (inside(s_keep_on, s_keep, col, row)) { answer(false); return false; }
    if (i == 0 || inside(s_cta_on, s_cta, col, row) || inside(s_hero_on, s_hero, col, row)) step();
    return false;
}

const char *ls_update_view_hint(void)
{
    return s_c6_page ? ls_c6_view_hint() : s_ask_us ? s_guest_bad ? "Y clear and install  N keep  C C6 firmware" : "Y park and install  N keep  C C6 firmware" : "ENTER action  H channel  C C6 firmware  ESC home";
}
