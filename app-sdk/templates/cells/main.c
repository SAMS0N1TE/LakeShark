/* @NAME@: @SUB@.
 *
 * Made by `lsdk new` from the cells template (API 2.16). The board searches for
 * LTE towers with an RTL-SDR on its USB port and keeps the list; this app copies
 * the list when it moves and draws it, strongest first. Tap a tower and the
 * board stays on its channel, so the big number follows the antenna. Receive only.
 *
 * Keys: up and down pick, enter follows, b goes back.
 *   lsdk sim        a made-up walk past eight towers
 *   lsdk sim --script "20:cellrx=0"        and the dongle pulled out */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

/* The tile's colour icon: 20 x 18 dots, '0'-'f' are theme colours. */
LAP_ICON_PX("....................",
            "..a...a......a...a..",
            ".a...a...99...a...a.",
            ".a..a....99....a..a.",
            ".a...a...ff...a...a.",
            "..a...a..ff..a...a..",
            ".........ff.........",
            "........f..f........",
            "........ffff........",
            ".......f....f.......",
            ".......ff..ff.......",
            "......f..ff..f......",
            "......f.f..f.f......",
            ".....fff....fff.....",
            ".....f........f.....",
            "....f..........f....",
            "2222222222222222222.",
            "....................");

#define INK(c) LAP_ATTR((c), LAP_BLACK)
#define LIT(c) INK((c) | LAP_BRIGHT)
#define MAX_CELLS 32
#define MAX_LEVELS 128
#define UNHEARD INT16_MIN

/* Kept here and not on the stack: an app runs on 12 KB of it. */
static struct {
    lap_cell_t cell[MAX_CELLS];
    lap_cell_level_t level[MAX_LEVELS];
    float line[MAX_LEVELS];
    lap_cell_status_t st;
    lap_btn_t keys[2];
    int n, levels, pick, top, rows;     /* rows: how many towers fit; top: the first one shown */
    int problem;                        /* a LAP_RX_E* from the last search */
    uint32_t serial, follow;            /* the list we copied; the id of the tower we stay on, 0 for the list */
} s;

/* ---- the data ------------------------------------------------------------ */

static float strength(int16_t tenths)              /* -115 to -60 dB as 0 to 1 */
{
    const float f = tenths == UNHEARD ? 0 : (tenths / 10.0f + 115) / 55;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}
static uint8_t hue(int16_t tenths)
{
    const float f = strength(tenths);
    return (f > 0.6f ? LAP_GREEN : f > 0.3f ? LAP_YELLOW : LAP_RED) | LAP_BRIGHT;
}
static void search(void) { s.problem = lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING); }

static void refresh(void)
{
    if (lap_cell_status(&s.st) < 0) return;
    if (s.problem == LAP_RX_ENODEV && s.st.receiver) search();          /* plugged in since */
    if (s.st.serial == s.serial) return;
    s.serial = s.st.serial;
    const int got = lap_cells(s.cell, MAX_CELLS, sizeof(s.cell[0]), LAP_CELLS_BY_LEVEL);
    s.n = got > 0 ? got : 0;
    if (s.pick >= s.n) s.pick = s.n ? s.n - 1 : 0;
    if (!s.follow) return;
    s.levels = lap_cell_levels(s.follow, s.level, MAX_LEVELS);
    if (s.levels < 0) s.levels = 0;
    for (int i = 0; i < s.levels; i++) s.line[i] = s.level[i].level_tenths / 10.0f;
}
static void follow(int i)
{
    if (i < 0 || i >= s.n) return;
    s.pick = i; s.levels = 0; s.serial = 0;
    s.follow = s.cell[i].id;
    s.problem = lap_cell_start(0, s.cell[i].hz, 0);
}
static void back(void) { s.follow = 0; search(); }

/* ---- the screen ---------------------------------------------------------- */

static void header(int w)
{
    static const char *const MAST[4] = { "(( o ))", "  /|\\  ", "  /_\\  ", " /_|_\\ " };
    const bool busy = s.st.state >= LAP_CELL_POWER;
    char t[64];
    for (int y = 0; y < 4; y++)                    /* its arcs are lit while the receiver listens */
        for (int x = 0; MAST[y][x]; x++)
            if (MAST[y][x] != ' ')
                lap_put_cell(2 + x, y, MAST[y][x], strchr("()", MAST[y][x]) ? (busy ? LIT(LAP_GREEN) : LAP_UI_FAINT) : MAST[y][x] == 'o' ? LIT(LAP_RED) : LIT(LAP_WHITE));
    lap_put_str(12, 0, "@NAME@", LIT(LAP_YELLOW));
    snprintf(t, sizeof(t), "%d towers", s.n);
    lap_put_str(12, 1, t, LIT(LAP_CYAN));
    if (s.problem < 0 || !s.st.receiver) lap_put_str(12, 2, s.problem == LAP_RX_EBUSY ? "Another app is searching" : "Plug in an RTL-SDR", LIT(LAP_RED));
    else if (s.st.hz) {
        snprintf(t, sizeof(t), "%.1f MHz", s.st.hz / 1e6);
        lap_put_str(12, 2, t, INK(LAP_WHITE));
        lap_ui_meter(12, 3, w - 14, s.st.percent / 100.0f, LAP_UI_VALUE);
    }
}
static void list(int y, int w, int h)
{
    char t[48];
    lap_box(0, y, w, h, "STRONGEST FIRST", INK(LAP_UI_FRAME));
    s.rows = (h - 2) / 2;
    if (s.pick < s.top) s.top = s.pick;
    if (s.pick >= s.top + s.rows) s.top = s.pick - s.rows + 1;
    if (!s.n) lap_put_str(3, y + 2, s.st.receiver ? "Listening. The first take a few seconds" : "Nothing heard yet", LAP_UI_TEXT);
    for (int i = 0; i < s.rows && s.top + i < s.n; i++) {
        const lap_cell_t *c = &s.cell[s.top + i];
        const int r = y + 1 + i * 2;
        const bool on = s.top + i == s.pick;
        if (on) lap_fill(1, r, w - 2, 2, ' ', LAP_ATTR(LAP_WHITE, LAP_BLUE));
        const uint8_t ground = on ? LAP_BLUE : LAP_BLACK;
        snprintf(t, sizeof(t), "%-12.12s B%-3u %5.1f MHz", c->name, c->band, c->hz / 1e6);
        lap_put_str(3, r, t, LAP_ATTR(LAP_WHITE | LAP_BRIGHT, ground));
        if (c->level_tenths == UNHEARD) continue;
        snprintf(t, sizeof(t), "%4d dB", c->level_tenths / 10);
        lap_put_str(w - 10, r, t, LAP_ATTR(hue(c->level_tenths), ground));
        const int bar = (int)(strength(c->level_tenths) * (w - 6));
        for (int k = 0; k < bar; k++) lap_put_cell(3 + k, r + 1, '=', LAP_ATTR(hue(c->level_tenths), ground));
    }
}
static void one(int y, int w, int h)               /* the tower we stay on */
{
    const lap_cell_t *c = NULL;
    char t[48];
    for (int i = 0; i < s.n; i++) if (s.cell[i].id == s.follow) c = &s.cell[i];
    lap_box(0, y, w, h, c ? c->name : "GONE", INK(LAP_UI_FRAME));
    if (!c) return;
    if (c->level_tenths != UNHEARD) {
        snprintf(t, sizeof(t), "%d", -c->level_tenths / 10);
        lap_fill(3, y + 4, 3, 1, ' ', LAP_ATTR(LAP_BLACK, hue(c->level_tenths) & 7));      /* the minus */
        for (int i = 0; t[i]; i++) lap_big_char(7 + i * 4, y + 2, t[i], INK(hue(c->level_tenths)));
        lap_ui_meter(3, y + 8, w - 6, strength(c->level_tenths), hue(c->level_tenths));
    }
    snprintf(t, sizeof(t), "best %d dB", c->best_tenths / 10);
    lap_put_str(22, y + 2, t, LIT(LAP_GREEN));
    snprintf(t, sizeof(t), "band %u, %.1f MHz", c->band, c->hz / 1e6);
    lap_put_str(22, y + 3, t, LAP_UI_TEXT);
    snprintf(t, sizeof(t), "looked at %lu times", (unsigned long)c->looks);
    lap_put_str(22, y + 4, t, LAP_UI_TEXT);
    if (h > 14 && s.levels > 1) lap_ui_history(3, y + 10, w - 6, h - 12, s.line, s.levels, -115, -60, LAP_CYAN | LAP_BRIGHT);
}
static void draw(void)
{
    const int w = lap_cols(), h = lap_rows(), kh = lap_ui_keys_rows(2);
    refresh();
    lap_clear(LAP_UI_DIM);
    header(w);
    if (s.follow) one(5, w, h - kh - 5); else list(5, w, h - kh - 5);
    s.keys[0] = s.follow ? (lap_btn_t){ "BACK", NULL, 'b', false, false, false } : (lap_btn_t){ "FOLLOW", s.n ? s.cell[s.pick].name : NULL, 'f', false, false, false };
    s.keys[1] = (lap_btn_t){ "SEARCH", s.st.mine ? "on" : "off", 's', s.st.mine, false, false };
    lap_ui_keys(0, h - kh, w, kh, s.keys, 2, -1);
}

/* ---- input --------------------------------------------------------------- */

static bool press(int k)
{
    if (k == 0) { if (s.follow) back(); else follow(s.pick); return true; }
    if (k == 1) { if (s.st.mine) lap_cell_stop(); else if (s.follow) follow(s.pick); else search(); return true; }
    return false;
}
static bool key(lap_key_t k, char ch)
{
    if (k == LAP_KEY_UP && s.pick > 0) { s.pick--; return true; }
    if (k == LAP_KEY_DOWN && s.pick + 1 < s.n) { s.pick++; return true; }
    if (k == LAP_KEY_ENTER) return press(0);
    if (k != LAP_KEY_CHAR) return false;
    return ch == 'f' || ch == 'b' ? press(0) : ch == 's' ? press(1) : false;
}
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return press(k);
    const int i = s.top + (row - 6) / 2;
    if (s.follow || row < 6 || row >= 6 + s.rows * 2 || i >= s.n) return false;
    if (i == s.pick) follow(i); else s.pick = i;
    return true;
}
static void enter(void)
{
    memset(&s, 0, sizeof(s));
    search();
}

LAP_APP(.id = "@ID@", .name = "@NAME@", .sub = "@SUB@", .version = "0.1",
        .author = "@AUTHOR@", .color = LAP_GREEN, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { " (( o )) ", "   /|\\   ", "   /_\\   ", "  /_|_\\  ", " /__|__\\ ", "@ART@" },
        .enter = enter, .draw = draw, .key = key, .touch = touch);
