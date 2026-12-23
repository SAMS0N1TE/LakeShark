/* @NAME@: @SUB@.
 *
 * Made by `lsdk new` from the map template: the board's own offline map, a
 * mark wherever you tap, how far and which way it is, and the marks kept for
 * next time. docs/MAPS.md has the calls.
 *
 * Drag to move, - and + zoom, tap to mark, a mark to take it away.
 *   lsdk sim        run it on the PC (--script "5:gps=42.36,-71.06")
 *   lsdk install    put it on the board */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define INK(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)
#define MARKS 32

static struct { int32_t n, zoom; lap_geo_t at, mark[MARKS]; } s;       /* what is kept */
static lap_map_view_t view;
static int map_h;
static bool dragging, follow;
static lap_geo_t from;

static void drag(void)
{
    lap_touch_t t;
    int cw, ch;
    lap_cell_px(&cw, &ch);
    if (!lap_touch(&t) || !t.down || t.y0 >= map_h * ch || view.m_per_col <= 0) { dragging = false; return; }
    const int dx = t.x - t.x0, dy = t.y - t.y0;
    if (!dragging && dx * dx + dy * dy < cw * cw) return;
    if (!dragging) from = s.at;
    dragging = true;
    follow = false;
    s.at.lat = from.lat + dy * view.m_per_row / ch / 110540;
    s.at.lon = from.lon - dx * view.m_per_col / cw / (111320 * cosf((float)from.lat * 0.01745329f));
}
static void draw(void)
{
    const int w = lap_cols(), kh = lap_ui_keys_rows(3);
    lap_gps_t g;
    const bool fix = lap_gps(&g) && g.fix;
    char t[48];
    int x, y;
    drag();
    if (fix && follow) s.at = (lap_geo_t){ g.lat, g.lon };
    map_h = lap_rows() - kh;
    lap_clear(LAP_UI_DIM);
    view.size = sizeof(view);
    lap_map_draw(0, 0, w, map_h, s.at.lat, s.at.lon, s.zoom, LAP_MAP_NAMES, &view);
    s.zoom = view.zoom;
    if (view.state == LAP_MAP_EMPTY) lap_put_str(1, 1, view.text, INK(LAP_YELLOW));

    /* lines first, then letters: letters let the map show between them */
    if (fix) for (int i = 0; i < s.n; i++) {
        const lap_geo_t line[2] = { { g.lat, g.lon }, s.mark[i] };
        lap_map_path(line, 2, LAP_ATTR(LAP_CYAN, LAP_BLACK), LAP_MAP_DASHED);
    }
    for (int i = 0; i < s.n; i++) if (lap_map_cell(s.mark[i].lat, s.mark[i].lon, &x, &y)) {
        double deg = 0;
        const double m = fix ? lap_geo_range(g.lat, g.lon, s.mark[i].lat, s.mark[i].lon, &deg) : 0;
        if (fix) snprintf(t, sizeof(t), "X %.2f mi %03.0f", m / 1609.344, deg); else strcpy(t, "X");
        lap_put_glass(x, y, t, INK(LAP_YELLOW));
    }
    if (fix && lap_map_cell(g.lat, g.lon, &x, &y)) lap_put_glass(x, y, "@", INK(LAP_GREEN));

    snprintf(t, sizeof(t), "z%d", (int)s.zoom);
    const lap_btn_t keys[] = {
        { fix ? "FOLLOW" : "NO FIX", NULL, 'f', follow && fix, !fix, false },
        { "-", t, '-', false, s.zoom <= view.zoom_min, false }, { "+", t, '+', false, s.zoom >= view.zoom_max, false },
    };
    lap_ui_keys(0, map_h, w, kh, keys, 3, LAP_KEYS_FILL);
}
static bool press(char ch)
{
    if (ch == 'f') { follow = !follow; return true; }
    if (ch == '-' && s.zoom > view.zoom_min) { s.zoom--; return true; }
    if ((ch == '+' || ch == '=') && s.zoom < view.zoom_max) { s.zoom++; return true; }
    return false;
}
static bool key(lap_key_t k, char ch) { return k == LAP_KEY_CHAR && press(ch); }
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    int x, y;
    if (k >= 0) return press("f-+"[k]);
    for (int i = 0; i < s.n; i++)
        if (lap_map_cell(s.mark[i].lat, s.mark[i].lon, &x, &y) && y == row && col >= x - 1 && col <= x + 1) {
            s.mark[i] = s.mark[--s.n];
            return true;
        }
    if (s.n < MARKS && lap_map_at(col, row, &s.mark[s.n])) { s.n++; return true; }
    return false;
}
static void enter(void)
{
    int z = 4;
    if (lap_load("marks", &s, sizeof(s)) == (int)sizeof(s) && s.n >= 0 && s.n <= MARKS) return;
    memset(&s, 0, sizeof(s));
    s.at = (lap_geo_t){ 39.5, -98.35 };
    lap_map_last(&s.at, &z);                /* where MAP was, when it was open before */
    s.zoom = z;
    follow = true;
}
static void leave(void) { lap_save("marks", &s, sizeof(s)); }

LAP_APP(.id = "@ID@", .name = "@NAME@", .sub = "@SUB@", .version = "0.1",
        .author = "@AUTHOR@", .color = LAP_GREEN,
        .icon_art = { " __/\\__/| ", "|  X    | ", "| / \\__ | ", "|/     X| ", "|__/\\__/  ", "@ART@" },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
