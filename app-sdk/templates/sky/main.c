/* @NAME@: @SUB@. From lsdk's sky template.
 *
 * The rim is the horizon, the middle is straight up. Stars, sun and moon are worked out from the
 * clock and the place, the planes are those the receiver hears. The picture turns as you turn. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_plot.h"               /* a picture in line dots with your own axes */
#include "lap_stars.h"              /* sun, moon and stars for any place and time */
#include <math.h>
#include <stdio.h>

LAP_ICON_PX("....................", ".......444444.......", ".....44......44.....", "....4..f.......4....", "...4........7...4...", "..4....7.........4..",
            "..4..........ee..4..", ".4...f......eeee..4.", ".4..........eeee..4.", ".4....7......ee...4.", ".4................4.", "..4......b.......4..",
            "..4...bbbbbbb....4..", "...4.....b......4...", "....4...bbb....4....", ".....44......44.....", ".......444444.......", "....................");
#define INK(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)
enum { PLANES = 16, THINGS = LAP_STARS_MAX + PLANES + 2 };
static lap_plot_t P;
static lap_star_t star[LAP_STARS_MAX];
static lap_aircraft_t plane[PLANES];
static struct { float x, y, el; char name[20]; uint8_t ink; bool label; } thing[THINGS];
static struct { double lat, lon; bool known; } place;               /* kept on the board, for indoors */
static struct { int n; float turn, side; } s;

static bool at(float az, float el, float *x, float *y)              /* where on the picture; false below the horizon */
{
    const float a = (az - s.turn) * 0.0174533f, r = 1 - el / 90;
    *x = s.side * r * sinf(a); *y = r * cosf(a);
    return el > 0;
}
static void put(float az, float el, const char *name, uint8_t ink, bool label)
{
    if (s.n == THINGS || !at(az, el, &thing[s.n].x, &thing[s.n].y)) return;
    snprintf(thing[s.n].name, sizeof(thing[0].name), "%s", name);
    thing[s.n].el = el; thing[s.n].ink = ink; thing[s.n++].label = label;
}
static void picture(int64_t utc)
{
    float x, y, x1, y1;
    uint8_t a, b;                                                   /* the stars at the ends of a line */
    for (int d = 0; d < 360; d += 2) { at(d, 0, &x, &y); lap_plot_dot(&P, x, y, INK(LAP_BLUE)); }
    const int n = lap_stars_up(utc, place.lat, place.lon, star, LAP_STARS_MAX), np = lap_aircraft(plane, PLANES);
    for (int i = 0; lap_stars_line(i, &a, &b); i++) {               /* the Dipper, Orion, ... */
        const lap_star_t *p = NULL, *q = NULL;
        for (int k = 0; k < n; k++) { if (star[k].index == a) p = &star[k]; if (star[k].index == b) q = &star[k]; }
        if (p && q && at(p->az, p->el, &x, &y) && at(q->az, q->el, &x1, &y1)) lap_plot_line(&P, x, y, x1, y1, 1, LAP_ATTR(LAP_BLUE, LAP_BLACK));
    }
    for (int i = 0; i < n; i++)
        put(star[i].az, star[i].el, star[i].name, INK(star[i].warm == 1 ? LAP_RED : star[i].warm == 2 ? LAP_CYAN : LAP_WHITE), star[i].mag < 0.6f);
    const lap_stars_pos_t sun = lap_stars_sun(utc, place.lat, place.lon);
    const lap_stars_moon_t moon = lap_stars_moon(utc, place.lat, place.lon);
    put(sun.az, sun.el, "SUN", INK(LAP_YELLOW), true);
    put(moon.az, moon.el, "MOON", INK(LAP_YELLOW), true);
    for (int i = 0; i < np; i++)                                    /* its height over the ground it is above, near enough */
        if (plane[i].range_km > 0 && plane[i].has_alt)
            put(plane[i].bearing_deg, atan2f(plane[i].alt_ft * 0.0003048f, plane[i].range_km) * 57.29578f,
                plane[i].callsign[0] ? plane[i].callsign : "PLANE", INK(LAP_GREEN), true);
    for (int i = 0; i < s.n; i++) (thing[i].label ? lap_plot_mark : lap_plot_dot)(&P, thing[i].x, thing[i].y, thing[i].ink);
    lap_plot_flush(&P);
    for (int i = 0; i < s.n; i++) if (thing[i].label) lap_plot_word(&P, thing[i].x, thing[i].y, thing[i].name, thing[i].ink);
    for (int i = 0; i < 4; i++) { at(i * 90, 2, &x, &y); lap_plot_word(&P, x, y, (const char *[]){ "N", "E", "S", "W" }[i], INK(LAP_MAGENTA)); }
}
static void list(int x, int y, int w, int h)                        /* the same in words, beside or under the picture */
{
    for (int i = 0, row = 0, col = 0; i < s.n; i++) {
        if (!thing[i].label && s.n > h * (w / 20)) continue;        /* no room for all: the bright ones */
        lap_printf(x + col, y + row, thing[i].ink, "%-12.12s%3.0f up", thing[i].name, (double)thing[i].el);
        if (++row == h) { row = 0; col += 20; }
        if (col + 18 > w) return;
    }
}
static void draw(void)
{
    lap_gps_t g = { 0 }; lap_motion_t m; lap_time_t t;
    int cw = 1, ch = 2;
    lap_time(&t); lap_cell_px(&cw, &ch); lap_clear(LAP_UI_DIM);
    if (lap_gps(&g) && g.fix && (!place.known || fabs(g.lat - place.lat) + fabs(g.lon - place.lon) > 0.1)) {
        place.lat = g.lat; place.lon = g.lon; place.known = true;
        lap_save("place", &place, sizeof(place));
    }
    if (!place.known || !t.synced) {
        lap_put_str(1, 1, place.known ? "The clock is not set yet" : "Waiting for a first position", LAP_UI_TEXT);
        lap_printf(1, 3, LAP_UI_DIM, "%d satellites in view, %d in use", g.sats_visible, g.sats_used);
        return;
    }
    const bool turns = lap_motion(&m) && m.true_heading >= 0;
    s.turn = turns ? m.true_heading : 0; s.side = turns && m.az < 0 ? -1 : 1;      /* over your head, glass down, east is left */
    s.n = 0;
    const int w = lap_cols(), h = lap_rows() - 1, pw = h * ch * 21 / 20 / cw < w ? h * ch * 21 / 20 / cw : w, ph = w * cw / ch < h ? w * cw / ch : h;
    const float wide = pw * (float)cw, high = ph * (float)ch, k = (wide < high ? wide : high) / 1.05f;
    if (!lap_plot_begin(&P, 0, 1, pw, ph, -wide / k, wide / k, -high / k, high / k)) return;
    picture(t.unix);
    lap_printf(1, 0, LAP_UI_DIM, "%02d:%02d  %d over the horizon  %s", t.hour, t.minute, s.n, turns ? "TURNS WITH YOU" : "NORTH IS UP");
    if (h - ph > 3) list(1, ph + 2, w - 1, h - ph - 1);
    else if (w - pw > 20) list(pw + 2, 2, w - pw - 2, h - 2);
}
static void enter(void) { lap_load("place", &place, sizeof(place)); }

LAP_APP(.id = "@ID@", .name = "@NAME@", .sub = "@SUB@", .version = "0.1", .author = "@AUTHOR@", .color = LAP_BLUE,
        .icon_art = { " .  *   . ", "   __     ", " _/  \\__  ", "/       \\ ", "          ", "@ART@" }, .enter = enter, .draw = draw);
