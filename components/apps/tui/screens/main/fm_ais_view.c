#include "fm_ais_view.h"
#include "../../ls_key_face.h"
#include "apps/fm/ais_store.h"
#include "ls_gps.h"
#include "../../ls_motion.h"
#include "../../ls_geo.h"
#include "../../ls_radio_select.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#include "../../ls_text.h"
#include "../../ls_fieldkit.h"
#include "../../ls_map_ink.h"
#include "fm_chart.h"
#include "ls_tz.h"
#include <math.h>
#include "../../ls_square_tune.h"
#include "../../ls_slide.h"
static EXT_RAM_BSS_ATTR ais_vessel_t opened, vessels[AIS_VESSELS];
static EXT_RAM_BSS_ATTR ls_gps_state_t gps;
static EXT_RAM_BSS_ATTR int rows[AIS_VESSELS];
static int selected, row_count, start;
static bool detail;
static tui_rect list, buttons, chart_at;
static ls_slide_pick_t s_drag;
static int zoom;                    /* steps closer than "all of them" */
static fm_chart_t chart;
/* Where each vessel said it was, the last few times: its wake. */
#define WAKE 12
typedef struct { uint32_t mmsi; uint8_t n, at; int64_t us; float pos[WAKE][2]; } wake_t;
static EXT_RAM_BSS_ATTR wake_t wakes[AIS_VESSELS];
static EXT_RAM_BSS_ATTR double places[AIS_VESSELS][2];
static EXT_RAM_BSS_ATTR double range_km[AIS_VESSELS];
static int option_get(const ls_opt_t *o)
{
    ais_options_t v; ais_options_get(&v); return o->arg ? v.map : v.names;
}
static void option_set(const ls_opt_t *o, int value)
{
    ais_options_t v; ais_options_get(&v);
    if (o->arg) v.map = value; else v.names = value;
    ais_options_set(&v);
}
static double number_get(const ls_opt_t *o)
{
    ais_options_t v; ais_options_get(&v);
    if (!o->arg) return v.keep_minutes;
    return ls_units_imperial() ? round(v.max_km / 1.609344) : v.max_km;
}
static void number_set(const ls_opt_t *o, double value)
{
    ais_options_t v; ais_options_get(&v);
    if (o->arg) v.max_km = (uint16_t)fmin(20000, ls_units_imperial() ? round(value * 1.609344) : value); else v.keep_minutes = value;
    ais_options_set(&v);
}
static void number_show(const ls_opt_t *o, char *out, size_t n)
{
    double value = number_get(o);
    if (!o->arg) snprintf(out, n, "%.0f min", value);
    else if (!value) snprintf(out, n, "all");
    else snprintf(out, n, "%.0f %s", value, ls_units_imperial() ? "mi" : "km");
}
static const ls_opt_t tracking_rows[] = {
    { .label = "KEEP FOR", .kind = LS_OPT_LEVEL, .arg = 0, .num = number_get, .set_num = number_set,
      .lo = 1, .hi = 1440, .step = 5, .unit = "minutes", .show = number_show },
    { .label = "MAX DISTANCE", .kind = LS_OPT_LEVEL, .arg = 1, .num = number_get, .set_num = number_set,
      .lo = 0, .hi = 20000, .step = 10, .unit = "0 shows all / fresh GPS", .show = number_show }
};
static const ls_opt_t display_rows[] = {
    { .label = "SHOW NAMES", .kind = LS_OPT_TOGGLE, .arg = 0, .get = option_get, .set = option_set },
    { .label = "ON MAP", .kind = LS_OPT_TOGGLE, .arg = 1, .get = option_get, .set = option_set }
};
static const ls_opt_ctx_t tracking = { .name = "TRACKING", .job = LS_RSEL_FM, LS_OPT_ROWS(tracking_rows) };
static const ls_opt_ctx_t display = { .name = "DISPLAY", .job = LS_RSEL_FM, LS_OPT_ROWS(display_rows) };
static const ls_opt_t options_rows[] = {
    { .label = "TRACKING", .kind = LS_OPT_MENU, .sub = &tracking },
    { .label = "DISPLAY", .kind = LS_OPT_MENU, .sub = &display }
};
const ls_opt_ctx_t fm_ais_options = { .name = "AIS", .job = LS_RSEL_FM, LS_OPT_ROWS(options_rows) };
const ls_opt_ctx_t *fm_ais_settings(void) { return &fm_ais_options; }
static void move(int step)
{
    if (detail && step) for (int i = 0; i < row_count; ++i)
        if (vessels[rows[i]].mmsi == opened.mmsi) { selected = i; break; }
    selected += step;
    if (selected >= row_count) selected = row_count-1;
    if (selected < 0) selected = 0;
    if (detail && step && row_count) opened = vessels[rows[selected]];
}
static bool visible(const ais_vessel_t *p, const ais_options_t *o, int64_t now, double *km, double *brg)
{ return ais_visible(p, o, now, gps.fix, gps.lat_deg, gps.lon_deg, gps.last_fix_us, km, brg); }
static const char *type_name(unsigned type)
{
    if (type >= 70 && type <= 79) return "CARGO";
    if (type >= 80 && type <= 89) return "TANKER";
    if (type >= 60 && type <= 69) return "PASSENGER";
    if (type >= 40 && type <= 49) return "HSC";
    switch (type) {
    case 30: return "FISHING"; case 31: case 32: return "TOWING";
    case 36: return "SAILING"; case 37: return "PLEASURE";
    case 50: return "PILOT"; case 51: return "SAR"; case 52: return "TUG";
    default: return "VESSEL";
    }
}
/* What a vessel is, in one colour everywhere on the page. */
static uint8_t hue(const ais_vessel_t *p)
{
    if (p->message == 4) return TUI_WHITE;
    const unsigned t = p->ship_type;
    return t >= 70 && t <= 79 ? TUI_GREEN : t >= 80 && t <= 89 ? TUI_RED : t >= 60 && t <= 69 ? TUI_CYAN :
           t == 30 ? TUI_YELLOW : t == 36 || t == 37 ? TUI_MAGENTA : t >= 50 && t <= 59 ? TUI_YELLOW : TUI_BLUE;
}
static bool under_way(const ais_vessel_t *p)
{ return p->sog < 1023 && p->sog >= 5 && p->nav_status != 1 && p->nav_status != 5; }
static double pointing(const ais_vessel_t *p)
{ return p->heading < 360 ? p->heading : p->cog < 3600 ? p->cog / 10.0 : -1; }

static void remember(const ais_vessel_t *p)
{
    if (!p->position) return;
    wake_t *w = NULL, *old = &wakes[0];
    for (int i = 0; i < AIS_VESSELS && !w; i++) {
        if (wakes[i].mmsi == p->mmsi) w = &wakes[i];
        else if (wakes[i].us < old->us) old = &wakes[i];
    }
    if (!w) { w = old; memset(w, 0, sizeof(*w)); w->mmsi = p->mmsi; }
    if (w->us == p->position_us) return;
    w->us = p->position_us;
    w->pos[w->at][0] = (float)p->lat; w->pos[w->at][1] = (float)p->lon;
    w->at = (uint8_t)((w->at + 1) % WAKE);
    if (w->n < WAKE) w->n++;
}

/* Nearest first where the distance is known, then the latest heard. */
static void order(void)
{
    for (int i = 1; i < row_count; ++i)
        for (int j = i; j > 0; --j) {
            const int a = rows[j - 1], b = rows[j];
            const double da = range_km[a] < 0 ? 1e9 : range_km[a], db = range_km[b] < 0 ? 1e9 : range_km[b];
            if (da < db || (da == db && vessels[a].heard_us >= vessels[b].heard_us)) break;
            rows[j - 1] = b; rows[j] = a;
        }
}

/* How close it comes to here on the course both are on now. */
static bool passing(const ais_vessel_t *p, int64_t now, double *m, double *s)
{
    double km, brg;
    ais_options_t o; ais_options_get(&o);
    visible(p, &o, now, &km, &brg);
    if (km < 0 || p->sog >= 1023 || p->cog >= 3600) return false;
    const double r = 0.017453292519943295, kn = 0.514444, v = p->sog / 10.0 * kn, me = gps.speed_kts > 0.5f ? gps.speed_kts * kn : 0;
    const double ve = sin(p->cog / 10.0 * r) * v, vn = cos(p->cog / 10.0 * r) * v, age = (now - p->position_us) / 1e6;
    return fm_chart_pass(sin(brg * r) * km * 1000 + ve * age, cos(brg * r) * km * 1000 + vn * age,
                         ve - sin(gps.course_deg * r) * me, vn - cos(gps.course_deg * r) * me, m, s);
}

/* A hull with its bow where it points; a ring for one that is made fast,
   a square for a station ashore. */
static void hull(const fm_chart_t *c, const ais_vessel_t *p, bool on)
{
    int x, y;
    fm_chart_xy(c, p->lat, p->lon, &x, &y);
    const uint8_t at = on ? FK_B(TUI_WHITE) : FK_B(hue(p));
    const double deg = pointing(p);
    if (p->message == 4) {
        ls_ink_line(x - 3, y - 3, x + 3, y - 3, at, 5, 0); ls_ink_line(x + 3, y - 3, x + 3, y + 3, at, 5, 0);
        ls_ink_line(x + 3, y + 3, x - 3, y + 3, at, 5, 0); ls_ink_line(x - 3, y + 3, x - 3, y - 3, at, 5, 0);
        return;
    }
    if (under_way(p) && p->cog < 3600) {
        /* Where it will be in six minutes: a tenth of its knots. */
        int x1, y1;
        fm_chart_go(c, x, y, p->cog / 10.0, p->sog / 10.0 * 185.2, &x1, &y1);
        ls_ink_line(x, y, x1, y1, FK_A(hue(p)), 3, -2);
    }
    if (deg < 0) { ls_ink_ellipse(x, y, 3, 3, at, 5, 0); return; }
    /* The bow, the shoulders and the stern, nine dots long. */
    const double r = 0.017453292519943295, sn = sin(deg * r), cs = cos(deg * r);
    static const signed char HULL[][2] = { {0, 7}, {2, 2}, {2, -5}, {-2, -5}, {-2, 2}, {0, 7} };
    int px = 0, py = 0;
    for (unsigned i = 0; i < sizeof(HULL) / sizeof(HULL[0]); i++) {
        const double sx = HULL[i][0], sy = HULL[i][1];
        const int qx = x + (int)lround((sx * cs + sy * sn) / c->asp), qy = y - (int)lround(sy * cs - sx * sn);
        if (i) ls_ink_line(px, py, qx, qy, at, 5, 0);
        px = qx; py = qy;
    }
    if (!under_way(p)) ls_ink_ellipse(x, y, (int)lround(9 / c->asp), 9, FK_A(hue(p)), 2, -2);
}

static void draw_chart(tui_surface *sf, tui_rect r, int64_t now)
{
    const tui_rect in = fk_glass(sf, r, "HARBOUR");
    chart_at = in;
    int n = 0;
    for (int i = 0; i < row_count; ++i) {
        const ais_vessel_t *p = &vessels[rows[i]];
        if (p->position) { places[n][0] = p->lat; places[n][1] = p->lon; n++; }
    }
    const bool here = gps.fix && now - gps.last_fix_us < 10000000;
    if (!fm_chart_fit(&chart, in, here, gps.lat_deg, gps.lon_deg, (const double (*)[2])places, n, zoom, fk_dot_aspect()) ||
        !ls_ink_begin_braille(in)) {
        chart.w = 0;
        static const char *const ART[] = { "        |    |        ", "       _|____|_       ", "  ____|________|____  ", "  \\                /  ",
                                           "~~~\\~~~~~~~~~~~~~~/~~~" };
        const int y = in.y + (in.h - 7) / 2;
        for (int i = 0; i < 5; i++) fk_mid(sf, in, y + i, i == 4 ? FK_B(TUI_BLUE) : FK_A(TUI_CYAN), ART[i]);
        fk_mid(sf, in, y + 6, FK_A(TUI_WHITE), "no vessel heard, no position of your own");
        return;
    }
    ls_ink_set_tint(0);
    fm_chart_ground(&chart);
    for (int i = 0; i < row_count; ++i) {
        const ais_vessel_t *p = &vessels[rows[i]];
        if (!p->position) continue;
        for (int k = 0; k < AIS_VESSELS; k++) if (wakes[k].mmsi == p->mmsi) {
            for (int q = 0; q < wakes[k].n; q++) {
                int x, y;
                fm_chart_xy(&chart, (double)wakes[k].pos[q][0], (double)wakes[k].pos[q][1], &x, &y);
                ls_ink_dot(x, y, FK_A(hue(p)), 2);
            }
            break;
        }
        hull(&chart, p, i == selected);
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    ais_options_t o; ais_options_get(&o);
    fk_label_begin();
    fm_chart_middle(sf, &chart);
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < row_count; ++i) {
            const ais_vessel_t *p = &vessels[rows[i]];
            if (!p->position || (pass && (i == selected) != (pass == 1))) continue;
            int x, y;
            fm_chart_xy(&chart, p->lat, p->lon, &x, &y);
            if (!pass) fk_label_keep(in.x + x / 2 - 1, in.y + y / 4 - 1, 3, 3);
            else if (o.names && p->name[0]) fk_label(sf, in, in.x + x / 2, in.y + y / 4, 3, pass == 1 ? FK_B(TUI_WHITE) : FK_A(hue(p)), p->name, pass == 1);
        }
    fm_chart_words(sf, &chart);
    if (!here) fk_right(sf, in, in.x + in.w, in.y + in.h - 1, FK_A(TUI_YELLOW), "no GPS fix: chart is centred on them");
}

static const char *who(const ais_vessel_t *p, const ais_options_t *o, char *out, size_t n)
{
    if (o->names && p->name[0]) snprintf(out, n, "%s", p->name);
    else snprintf(out, n, "%09lu", (unsigned long)p->mmsi);
    return out;
}
static void bearing_text(double km, double brg, char *out, size_t n)
{
    char d[24];
    if (km < 0) snprintf(out, n, "range needs GPS");
    else snprintf(out, n, "%s %03.0f %s", fk_dist(km * 1000, d, sizeof(d)), brg, ls_geo_compass(brg));
}
static void pass_text(const ais_vessel_t *p, int64_t now, bool tight, char *out, size_t n)
{
    double m, s; char d[24];
    if (!under_way(p)) snprintf(out, n, "%s", p->message == 4 ? "ashore" : p->nav_status == 1 ? "at anchor" : p->nav_status == 5 ? "moored" : "not moving");
    else if (range_km[p - vessels] < 0) out[0] = 0;
    else if (!passing(p, now, &m, &s)) snprintf(out, n, "going away");
    else if (s > 7200) snprintf(out, n, "far off");
    else snprintf(out, n, tight ? "%s in %.0fm" : "passes %s in %.0f min", fk_dist(m, d, sizeof(d)), s / 60);
}

static void draw_list(tui_surface *sf, tui_rect r, const ais_options_t *o, int64_t now, bool absent)
{
    char title[48], b[96], w[24];
    snprintf(title, sizeof(title), "VESSELS  %d heard", row_count);
    const tui_rect in = fk_glass(sf, r, title);
    list = in;
    if (!row_count) {
        const int64_t last = ais_store_last_heard();
        fk_put(sf, in, in.x, in.y, absent ? FK_B(TUI_YELLOW) : FK_B(TUI_CYAN), "%s", absent ? "NO RECEIVER: AIS needs an SDR" : "LISTENING on 87B and 88B, 162 MHz");
        if (last > 0) fk_put(sf, in, in.x, in.y + 2, FK_A(TUI_WHITE), "last vessel %s ago", fk_span((uint32_t)((now - last) / 1000000), b, sizeof(b)));
        return;
    }
    const int capacity = in.h / 2;
    if (capacity < 1) return;
    (void)ls_slide_view(&s_drag, in, 2, &start, row_count, capacity, &selected);
    for (int i = start; i < row_count && i - start < capacity; ++i) {
        const ais_vessel_t *p = &vessels[rows[i]];
        const int y = in.y + 2 * (i - start);
        const bool on = i == selected;
        double km, brg; visible(p, o, now, &km, &brg);
        if (on) for (int k = 0; k < 2; k++) tui_fill(sf, tui_rect_make(in.x, y + k, in.w, 1), ' ', TUI_ATTR(TUI_WHITE, TUI_BLUE));
        #define AT(c) (on ? TUI_ATTR((c) | TUI_BRIGHT, TUI_BLUE) : FK_B(c))
        fk_put(sf, in, in.x, y, AT(hue(p)), "%s", p->message == 4 ? "[#]" : under_way(p) ? "==>" : "(o)");
        bearing_text(km, brg, b, sizeof(b));
        /* All 20 letters of a name, unless the bearing needs the room. */
        const int room = in.w - 5 - (int)strlen(b);
        fk_put(sf, in, in.x + 4, y, AT(TUI_WHITE), "%.*s", room > 0 ? room : 0, who(p, o, w, sizeof(w)));
        fk_right(sf, in, in.x + in.w, y, AT(TUI_CYAN), b);
        fk_put(sf, in, in.x + 4, y + 1, on ? TUI_ATTR(TUI_WHITE, TUI_BLUE) : FK_A(hue(p)), "%s", p->message == 4 ? "BASE STATION" : type_name(p->ship_type));
        if (p->sog < 1023 && p->message != 4) fk_put(sf, in, in.x + 15, y + 1, on ? TUI_ATTR(TUI_WHITE, TUI_BLUE) : FK_A(TUI_WHITE), "%.1f kn", p->sog / 10.0);
        pass_text(p, now, in.w < 48, b, sizeof(b));
        fk_right(sf, in, in.x + in.w, y + 1, on ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLUE) : FK_A(TUI_YELLOW), b);
        #undef AT
    }
}

/* One vessel: its side view, how it moves, where it is bound. */
static void draw_one(tui_surface *sf, tui_rect r, const ais_options_t *o, int64_t now, bool found)
{
    static const char *const CARGO[]  = { "              __    ", "  _  _  _  _ |##|_  ", " |_||_||_||_||____| ", "\\__________________/", "~~~~~~~~~~~~~~~~~~~~" };
    static const char *const TANKER[] = { "               __   ", "              |##|_ ", " __o__o__o__o_|____|", "\\__________________/", "~~~~~~~~~~~~~~~~~~~~" };
    static const char *const FERRY[]  = { "      ___||___      ", "   __|o o o o |__   ", "  |o o o o o o o |  ", "\\__________________/", "~~~~~~~~~~~~~~~~~~~~" };
    static const char *const SAIL[]   = { "         /|\\        ", "        / | \\       ", "       /__|__\\      ", "     \\_______/      ", "~~~~~~~~~~~~~~~~~~~~" };
    static const char *const BOAT[]   = { "                    ", "       ____         ", "    __/__|_\\____    ", "    \\__________/    ", "~~~~~~~~~~~~~~~~~~~~" };
    static const char *const MAST[]   = { "        ((|))       ", "          |         ", "         /|\\        ", "      __/_|_\\__     ", "____________________" };
    static const char *const nav[] = { "under way", "at anchor", "not under command", "restricted manoeuvre", "constrained by draught",
        "moored", "aground", "fishing", "under sail", "--", "--", "towing astern", "pushing or towing", "--", "AIS SART", "not said" };
    const ais_vessel_t *p = &opened;
    char b[96], v[96];
    const tui_rect in = fk_glass(sf, r, "VESSEL");
    if (!found) { fk_put(sf, in, in.x, in.y, FK_B(TUI_YELLOW), "%s", "Vessel expired: not heard for the time it is kept"); return; }
    const unsigned t = p->ship_type;
    const char *const *art = p->message == 4 ? MAST : t >= 80 && t <= 89 ? TANKER : t >= 70 && t <= 79 ? CARGO : t >= 60 && t <= 69 ? FERRY : t == 36 ? SAIL : BOAT;
    int y = in.y;
    fk_put(sf, in, in.x, y, FK_B(TUI_WHITE), "%s", p->name[0] ? p->name : "NO NAME SENT YET");
    snprintf(b, sizeof(b), "%09lu", (unsigned long)p->mmsi);
    fk_right(sf, in, in.x + in.w, y++, FK_B(TUI_CYAN), b);
    fk_put(sf, in, in.x, y, FK_B(hue(p)), "%s %u", p->message == 4 ? "BASE STATION" : type_name(t), t);
    snprintf(b, sizeof(b), "call %s", p->callsign[0] ? p->callsign : "--");
    fk_right(sf, in, in.x + in.w, y++, FK_A(TUI_WHITE), b);
    if (in.h >= 16) for (int i = 0; i < 5; i++) fk_mid(sf, in, y++, i == 4 ? FK_B(TUI_BLUE) : FK_B(hue(p)), art[i]);
    y++;
    double km, brg, m, s; visible(p, o, now, &km, &brg);
    /* Speed large, since that is what a person looks for. */
    if (p->sog < 1023 && in.h >= 14) {
        snprintf(b, sizeof(b), "%.1f", p->sog / 10.0);
        const int x = fk_big(sf, in, in.x, y, b, FK_B(TUI_GREEN));
        fk_put(sf, in, x + 1, y + 2, FK_A(TUI_WHITE), "knots");
    }
    const int x1 = in.h >= 14 && p->sog < 1023 ? in.x + 22 : in.x;
    if (p->cog < 3600) fk_put(sf, in, x1, y, FK_B(TUI_CYAN), "COG %03.0f %s", p->cog / 10.0, ls_geo_compass(p->cog / 10.0));
    if (p->heading < 360) fk_put(sf, in, x1, y + 1, FK_B(TUI_CYAN), "HDG %03u", p->heading);
    else fk_put(sf, in, x1, y + 1, LS_ATTR_DIM, "HDG not sent");
    fk_put(sf, in, x1, y + 2, FK_B(TUI_YELLOW), "%s", nav[p->nav_status & 15]);
    y += 4;
    bearing_text(km, brg, v, sizeof(v));
    fk_put(sf, in, in.x, y++, FK_B(TUI_WHITE), "%s", v);
    if (km >= 0 && under_way(p)) {
        if (passing(p, now, &m, &s) && s < 7200) fk_put(sf, in, in.x, y, FK_B(TUI_YELLOW), "passes %s from here in %.0f min", fk_dist(m, v, sizeof(v)), s / 60);
        else fk_put(sf, in, in.x, y, FK_A(TUI_WHITE), "going away");
        y++;
    }
    if (p->position) fk_put(sf, in, in.x, y++, FK_A(TUI_WHITE), "%.5f  %.5f", p->lat, p->lon);
    else fk_put(sf, in, in.x, y++, LS_ATTR_DIM, "position not sent");
    fk_put(sf, in, in.x, y++, FK_A(TUI_WHITE), "DEST %s", p->destination[0] ? p->destination : "--");
    fk_put(sf, in, in.x, y++, LS_ATTR_DIM, "heard %s ago on %s, message %u", fk_span((uint32_t)ls_age_q((long)((now - p->heard_us) / 1000000)), v, sizeof(v)),
           p->channel ? "88B" : "87B", p->message);
}

/* The square glass: who is where, then each with where it is going. */
static ls_sq_list_t s_sq;
static ais_options_t s_sq_opt;
static uint8_t sq_hue(const ais_vessel_t *p)
{
    const unsigned t = p->ship_type;
    return p->message == 4 ? TUI_WHITE : t >= 80 && t <= 89 ? TUI_RED : t >= 70 && t <= 79 ? TUI_YELLOW :
           t >= 40 && t <= 69 && t != 52 ? TUI_CYAN : t == 36 || t == 37 ? TUI_GREEN : t == 30 ? TUI_BLUE : TUI_MAGENTA;
}
static const char *sq_kind(const ais_vessel_t *p) { return p->message == 4 ? "BASE" : p->ship_type >= 40 && p->ship_type <= 49 ? "FAST FERRY" : type_name(p->ship_type); }
static void sq_motion(const ais_vessel_t *p, char *out, size_t n)
{
    int k = 0;
    if (p->sog < 5) k = snprintf(out, n, "stopped");
    else if (p->sog < 1023) { ls_sq_speed(out, n, p->sog * 0.1852); k = (int)strlen(out); }
    else k = snprintf(out, n, "speed not sent");
    if (p->cog < 3600 && p->sog >= 5 && p->sog < 1023) snprintf(out + k, n - k, " going %s", ls_geo_compass(p->cog / 10.0));
}
static void sq_row(int i, ls_sq_row_t *w)
{
    const ais_vessel_t *p = &vessels[rows[i]];
    char go[32];
    visible(p, &s_sq_opt, esp_timer_get_time(), &w->km, &w->brg);
    w->hue = sq_hue(p);
    w->kind = sq_kind(p);
    if (s_sq_opt.names && p->name[0]) snprintf(w->name, sizeof(w->name), "%.20s", p->name);
    else snprintf(w->name, sizeof(w->name), "%09lu", (unsigned long)p->mmsi);
    ls_sq_where(w->right, sizeof(w->right), w->km, w->brg, p->heard_us);
    sq_motion(p, go, sizeof(go));
    snprintf(w->line, sizeof(w->line), "%s  %s%s%.20s", w->kind, go, p->destination[0] ? "  to " : "", p->destination);
}
static void draw_square(tui_surface *sf, tui_rect a, int count, int64_t now)
{
    char b[48];
    ais_options_get(&s_sq_opt);
    if (detail) {
        int at = 0;
        for (int i = 0; i < count; ++i) if (vessels[i].mmsi == opened.mmsi) { opened = vessels[i]; break; }
        for (int i = 0; i < row_count; ++i) if (vessels[rows[i]].mmsi == opened.mmsi) at = i;
        static const char *const NAV[] = { "under way", "at anchor", "not under command", "restricted", "deep draught", "moored", "aground",
            "fishing", "sailing", "", "", "towing", "pushing", "", "AIS SART", "" };
        double km, brg;
        visible(&opened, &s_sq_opt, now, &km, &brg);
        ls_sq_kv_t kv[8] = { { "HEARD", TUI_WHITE, "" }, { "KIND", sq_hue(&opened), "" }, { "MOVING", TUI_GREEN, "" }, { "STATUS", TUI_YELLOW, "" },
                             { "TO", TUI_YELLOW, "" }, { "PLACE", TUI_GREEN, "" }, { "CALL", TUI_WHITE, "" }, { "MMSI", TUI_BLUE, "" } };
        ls_sq_where(kv[0].v, sizeof(kv[0].v), km, brg, opened.heard_us);
        snprintf(kv[1].v, sizeof(kv[1].v), "%s", sq_kind(&opened));
        sq_motion(&opened, kv[2].v, sizeof(kv[2].v));
        snprintf(kv[3].v, sizeof(kv[3].v), "%s", NAV[opened.nav_status & 15]);
        snprintf(kv[4].v, sizeof(kv[4].v), "%.30s", opened.destination);
        if (opened.position) snprintf(kv[5].v, sizeof(kv[5].v), "%.5f %.5f", opened.lat, opened.lon);
        snprintf(kv[6].v, sizeof(kv[6].v), "%.20s", opened.callsign);
        snprintf(kv[7].v, sizeof(kv[7].v), "%09lu  %s", (unsigned long)opened.mmsi, opened.channel ? "88B" : "87B");
        snprintf(b, sizeof(b), "%.30s", opened.name[0] ? opened.name : "VESSEL");
        ls_sq_open_draw(&s_sq, sf, a, b, sq_hue(&opened), kv, 8, NULL, at, row_count);
        return;
    }
    char ago[16] = "listening";
    const int64_t last = ais_store_last_heard();
    if (last > 0) ls_sq_ago(last, ago, sizeof(ago));
    snprintf(b, sizeof(b), "%d %s", row_count, row_count == 1 ? "vessel" : "vessels");
    ls_sq_list_draw(&s_sq, sf, a, b, ago, TUI_CYAN, row_count, sq_row, "no ship yet", &selected);
}

void fm_ais_draw(tui_surface *sf, tui_rect a)
{
    const int64_t now = esp_timer_get_time(); ais_options_t o; ais_options_get(&o); ls_gps_get(&gps);
    const uint32_t keep = row_count && selected < row_count ? vessels[rows[selected]].mmsi : 0;
    const int count = ais_store_snapshot(vessels, AIS_VESSELS, now);
    row_count = 0;
    for (int i = 0; i < count; ++i) {
        remember(&vessels[i]);
        if (visible(&vessels[i], &o, now, &range_km[i], NULL)) rows[row_count++] = i;
    }
    order();
    /* The one picked stays picked while the others change places. */
    for (int i = 0; i < row_count; ++i) if (keep && vessels[rows[i]].mmsi == keep) selected = i;
    move(0);
    bool found = false;
    if (detail) for (int i = 0; i < count; ++i) if (vessels[i].mmsi == opened.mmsi) { opened = vessels[i]; found = true; break; }
    const int64_t last = ais_store_last_heard();
    const bool live = last > 0 && now >= last && now - last < 2500000;
    const bool absent = ls_rsel_absent(ls_rsel_effective(LS_RSEL_FM)) != NULL && !live;

    const ls_btn_t controls[] = {
        { .label = "CLOSER", .key = '+', .dim = zoom >= 8 }, { .label = "WIDER", .key = '-', .dim = zoom <= -4 },
        { .label = detail ? "BACK" : "OPEN", .key = 'a', .on = detail, .dim = !detail && !row_count },
    };
    if (ls_tui_is_square()) { draw_square(sf, a, count, now); return; }
    const int h = ls_btn_raised_height(a, 3);
    buttons = tui_rect_make(a.x, a.y + a.h - h, a.w, h);
    ls_btn_bar_raised_slot(sf, buttons, controls, 3, -1, LS_BTN_SLOT_WATERFALL);
    a = ls_clear_side_camera(a);
    const int room = a.h - h;
    const bool wide = a.w >= 76;
    const int cw = wide ? a.w * 11 / 20 : a.w, least = detail ? 20 : 2 + 2 * (row_count > 3 ? row_count : 3);
    int ch = wide ? room : room * (room >= 40 ? 11 : 9) / 20;
    if (!wide && room >= 40 && room - least > ch) ch = room - least > room * 7 / 10 ? room * 7 / 10 : room - least;   /* few vessels: a bigger chart */
    draw_chart(sf, tui_rect_make(a.x, a.y, cw, ch), now);
    const tui_rect rest = wide ? tui_rect_make(a.x + cw, a.y, a.w - cw, room) : tui_rect_make(a.x, a.y + ch, a.w, room - ch);
    list = tui_rect_make(0, -1, 0, 0);
    if (detail) draw_one(sf, rest, &o, now, found);
    else draw_list(sf, rest, &o, now, absent);
    if (live) fk_put(sf, a, a.x + cw - (wide ? 10 : 19), a.y, FK_B(TUI_GREEN), " HEARD ");     /* beside the busy mark */
    ls_motion_busy(sf, a, live);
}
static void open(void)
{
    if (detail) detail = false;
    else if (row_count) { opened = vessels[rows[selected]]; detail = true; }
}
static void closer(int by) { zoom += by; if (zoom > 8) zoom = 8; if (zoom < -4) zoom = -4; }
bool fm_ais_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_UP) { move(-1); return true; }
    if (k == LS_TK_DOWN) { move(1); return true; }
    if (k == LS_TK_ENTER) { open(); return true; }
    if (k == LS_TK_ESC && detail) { detail = false; return true; }
    if (k == LS_TK_CHAR && (ch == '+' || ch == '=')) { closer(1); return true; }
    if (k == LS_TK_CHAR && ch == '-') { closer(-1); return true; }
    if (k == LS_TK_CHAR && (ch == 'a' || ch == 'A')) { open(); return true; }
    return false;
}
tui_rect fm_ais_free(void) { return s_sq.free; }
bool fm_ais_swipe(int dx) { if (!detail) return false; move(dx < 0 ? 1 : -1); return true; }
bool fm_ais_touch(int col, int row)
{
    if (ls_tui_is_square()) {
        const int hit = detail ? ls_sq_open_hit(&s_sq, col, row) : ls_sq_list_hit(&s_sq, col, row);
        if (detail) { if (!hit) detail = false; else if (hit < 2) move(hit); }
        else if (hit >= 0) { selected = hit; open(); }
        return true;
    }
    if (ls_btn_in_bar(buttons, LS_BTN_SLOT_WATERFALL, col, row)) {
        const int slot = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
        if (slot == 0) closer(1); else if (slot == 1) closer(-1); else if (slot == 2) open();
        return true;
    }
    if (tui_rect_contains(chart_at, col, row) && chart.w) {
        /* The nearest hull to the finger, within a finger's width. */
        int best = -1; double near = 9;
        for (int i = 0; i < row_count; ++i) {
            const ais_vessel_t *p = &vessels[rows[i]];
            if (!p->position) continue;
            int x, y;
            fm_chart_xy(&chart, p->lat, p->lon, &x, &y);
            const double d = hypot((x / 2.0 - (col - chart_at.x)), (y / 4.0 - (row - chart_at.y)) * 1.8);
            if (d < near) { near = d; best = i; }
        }
        if (best >= 0) { if (best == selected && !detail) open(); else { selected = best; if (detail) opened = vessels[rows[best]]; } }
        return true;
    }
    if (!detail && tui_rect_contains(list, col, row)) {
        if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
        const int i = start + (row - list.y) / 2;
        if (i >= 0 && i < row_count) { if (i == selected) open(); else selected = i; }
        return true;
    }
    return false;
}
