#include "fm_aprs_view.h"
#include "../../ls_key_face.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/fm_state.h"
#include "lakeshark_backend.h"
#include "ls_gps.h"
#include "../../ls_motion.h"
#include "../../ls_geo.h"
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
static EXT_RAM_BSS_ATTR aprs_packet_t opened;
static EXT_RAM_BSS_ATTR aprs_packet_t stations[APRS_STATIONS];
static EXT_RAM_BSS_ATTR ls_gps_state_t gps;
static int selected, row_count, start;
static EXT_RAM_BSS_ATTR int rows[APRS_STATIONS];
static bool detail;
static bool words;                  /* the messages page instead of the stations */
static tui_rect list, buttons, chart_at;
static int zoom;                    /* steps closer than "all of them" */
static fm_chart_t chart;
static EXT_RAM_BSS_ATTR double places[APRS_STATIONS][2];
#define ROW_H 2
static int option_get(const ls_opt_t *o)
{
    aprs_options_t v; aprs_options_get(&v);
    return o->arg == 0 ? v.preset : o->arg == 1 ? v.messages : v.map;
}
static uint32_t frequency(const aprs_options_t *v)
{ return v->preset == 0 ? 144390000 : v->preset == 1 ? 144800000 :
           v->preset == 3 ? 144930000 : v->custom_hz; }
static void option_apply(aprs_options_t *v, bool tune)
{
    /* A frequency lock refuses the change before the preference is saved. */
    if (tune && FM.mode == FM_MODE_APRS && !lakeshark_fm_set_freq(frequency(v))) return;
    aprs_options_set(v);
}
static void option_set(const ls_opt_t *o, int value)
{
    aprs_options_t v; aprs_options_get(&v);
    if (o->arg == 0) v.preset = value;
    else if (o->arg == 1) v.messages = value;
    else v.map = value;
    option_apply(&v, o->arg == 0);
}
static double number_get(const ls_opt_t *o)
{
    aprs_options_t v; aprs_options_get(&v);
    return o->arg == 0 ? v.custom_hz/1e6 : o->arg == 1 ? v.keep_minutes :
           ls_units_imperial() ? round(v.max_km / 1.609344) : v.max_km;
}
static void number_set(const ls_opt_t *o, double value)
{
    aprs_options_t v; aprs_options_get(&v);
    if (o->arg == 0) { v.custom_hz = (uint32_t)(value*1e6+0.5); v.preset = 2; }
    else if (o->arg == 1) v.keep_minutes = value;
    else v.max_km = (uint16_t)fmin(20000, ls_units_imperial() ? round(value * 1.609344) : value);
    option_apply(&v, o->arg == 0);
}
/* Index 3 came later: CUSTOM stays 2 so a saved choice keeps its meaning.
   144.930 is the APRS frequency in Argentina. */
static const char *const presets[] = { "US 144.390", "EU 144.800", "CUSTOM", "AR 144.930" };
static double preset_get(const ls_opt_t *o)
{ return option_get(o); }
static void preset_set(const ls_opt_t *o, double value)
{ if (value >= 0 && value <= 3 && value == (int)value) option_set(o, (int)value); }
static void preset_show(const ls_opt_t *o, char *out, size_t n)
{ snprintf(out, n, "%s", presets[option_get(o)]); }
static void number_show(const ls_opt_t *o, char *out, size_t n)
{
    double value = number_get(o);
    if (o->arg == 0) snprintf(out, n, "%.3f", value);
    else if (o->arg == 1) snprintf(out, n, "%.0f min", value);
    else if (value == 0) snprintf(out, n, "all");
    else snprintf(out, n, "%.0f %s", value, ls_units_imperial() ? "mi" : "km");
}
static const ls_opt_t frequency_rows[] = {
    { .label = "PRESET", .kind = LS_OPT_LEVEL, .arg = 0, .num = preset_get, .set_num = preset_set,
      .lo = 0, .hi = 3, .step = 1, .unit = "0 US / 1 EU / 2 custom / 3 AR", .show = preset_show },
    { .label = "CUSTOM MHz", .kind = LS_OPT_LEVEL, .arg = 0, .num = number_get, .set_num = number_set,
      .lo = 24, .hi = 1766, .step = 0.005, .unit = "MHz / NFM receive only", .show = number_show }
};
static const ls_opt_ctx_t frequency_options = { .name = "FREQUENCY", .job = LS_RSEL_FM, LS_OPT_ROWS(frequency_rows) };
static const ls_opt_t rows_options[] = {
    { .label = "FREQUENCY", .kind = LS_OPT_MENU, .sub = &frequency_options },
    { .label = "KEEP STATIONS", .kind = LS_OPT_LEVEL, .arg = 1, .num = number_get, .set_num = number_set,
      .lo = 1, .hi = 1440, .step = 5, .unit = "minutes", .show = number_show },
    { .label = "MAX DISTANCE", .kind = LS_OPT_LEVEL, .arg = 2, .num = number_get, .set_num = number_set,
      .lo = 0, .hi = 20000, .step = 10, .unit = "0 shows all / fresh GPS", .show = number_show },
    { .label = "SHOW MESSAGES", .kind = LS_OPT_TOGGLE, .arg = 1, .get = option_get, .set = option_set },
    { .label = "SHOW ON MAP", .kind = LS_OPT_TOGGLE, .arg = 2, .get = option_get, .set = option_set }
};
const ls_opt_ctx_t fm_aprs_options = { .name = "APRS", .job = LS_RSEL_FM, LS_OPT_ROWS(rows_options) };
const ls_opt_ctx_t *fm_aprs_settings(void) { return &fm_aprs_options; }
static void move(int step)
{
    if (detail && step) {
        for (int i = 0; i < row_count; ++i) {
            const aprs_packet_t *p = &stations[rows[i]];
            if (!strcmp(p->call, opened.call) && !strcmp(p->name, opened.name)) { selected = i; break; }
        }
    }
    selected += step;
    if (selected >= row_count) selected = row_count-1;
    if (selected < 0) selected = 0;
    if (detail && step && row_count) opened = stations[rows[selected]];
}
static bool visible(const aprs_packet_t *p, const aprs_options_t *o, int64_t now, double *km, double *brg)
{ return aprs_visible(p, o, now, gps.fix, gps.lat_deg, gps.lon_deg, gps.last_fix_us, km, brg); }

/* What a station is, from the symbol it chose: its colour and three
   characters that look like it. */
static uint8_t hue(const aprs_packet_t *p)
{ return p->weather ? TUI_CYAN : p->kind == APRS_OBJECT || p->kind == APRS_ITEM ? TUI_MAGENTA : p->kind == APRS_MESSAGE ? TUI_YELLOW : TUI_GREEN; }
static const char *look(const aprs_packet_t *p)
{
    if (p->weather) return "=O=";
    switch (p->symbol) {
    case '-': return "/^\\"; case '>': case 'v': case 'U': case 'k': case 'u': return "o-o"; case '#': case '&': return "*#*";
    case '[': case 'b': return " i "; case 's': case 'Y': return "\\_/"; case '\'': case '^': case 'X': return "-+-"; case 'j': return "O_O";
    default: return p->kind == APRS_MESSAGE ? "[\"]" : p->kind == APRS_OBJECT || p->kind == APRS_ITEM ? "<*>" : "(.)";
    }
}
static const char *kind(const aprs_packet_t *p)
{
    if (p->weather) return "WEATHER";
    static const char *const names[] = { "POSITION", "OBJECT", "ITEM", "WEATHER", "MESSAGE", "STATUS" };
    return names[p->kind];
}
static const char *who(const aprs_packet_t *p) { return p->name[0] ? p->name : p->call; }

static void draw_chart(tui_surface *sf, tui_rect r, int64_t now)
{
    const tui_rect in = fk_glass(sf, r, "STATIONS");
    chart_at = in;
    int n = 0;
    for (int i = 0; i < row_count; ++i) {
        const aprs_packet_t *p = &stations[rows[i]];
        if (p->position && !p->killed) { places[n][0] = p->lat; places[n][1] = p->lon; n++; }
    }
    const bool here = gps.fix && now - gps.last_fix_us < 10000000;
    if (!fm_chart_fit(&chart, in, here, gps.lat_deg, gps.lon_deg, (const double (*)[2])places, n, zoom, fk_dot_aspect()) ||
        !ls_ink_begin_braille(in)) {
        chart.w = 0;
        static const char *const ART[] = { "      \\|/      ", "       |       ", "   ____|____   ", "  | _     _ |  ", "__|(_)___(_)|__" };
        const int y = in.y + (in.h - 7) / 2;
        for (int i = 0; i < 5; i++) fk_mid(sf, in, y + i, i ? FK_A(TUI_GREEN) : FK_B(TUI_YELLOW), ART[i]);
        fk_mid(sf, in, y + 6, FK_A(TUI_WHITE), "no station heard, no position of your own");
        return;
    }
    ls_ink_set_tint(0);
    fm_chart_ground(&chart);
    for (int i = 0; i < row_count; ++i) {
        const aprs_packet_t *p = &stations[rows[i]];
        if (!p->position || !p->weather || !p->wind_valid) continue;
        /* The wind as it was sent: a shaft into the wind, a feather for each
           ten miles an hour and half of one for five. */
        int x, y, x1, y1;
        fm_chart_xy(&chart, p->lat, p->lon, &x, &y);
        const double r0 = 0.017453292519943295, len = 15;
        x1 = x + (int)lround(sin(p->wind_deg * r0) * len / chart.asp); y1 = y - (int)lround(cos(p->wind_deg * r0) * len);
        ls_ink_line(x, y, x1, y1, FK_B(TUI_CYAN), 4, 0);
        int left = p->wind_mph;
        for (int k = 0; k < 5 && left >= 3; k++) {
            const double f = 1.0 - k * 0.18, sz = left >= 8 ? 6 : 3;
            const int bx = x + (int)lround((x1 - x) * f), by = y + (int)lround((y1 - y) * f);
            ls_ink_line(bx, by, bx + (int)lround(sin((p->wind_deg + 120) * r0) * sz / chart.asp), by - (int)lround(cos((p->wind_deg + 120) * r0) * sz), FK_B(TUI_CYAN), 4, 0);
            left -= left >= 8 ? 10 : 5;
        }
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    fk_label_begin();
    fm_chart_middle(sf, &chart);
    for (int i = 0; i < row_count; ++i) {
        const aprs_packet_t *p = &stations[rows[i]];
        int x, y;
        if (!p->position || p->killed) continue;
        fm_chart_xy(&chart, p->lat, p->lon, &x, &y);
        fk_label_keep(in.x + x / 2 - 1, in.y + y / 4, 3, 1);
    }
    for (int pass = 1; pass >= 0; pass--)
        for (int i = row_count - 1; i >= 0; --i) {
            if ((i == selected) != (pass == 1)) continue;
            const aprs_packet_t *p = &stations[rows[i]];
            if (!p->position || p->killed) continue;
            int x, y;
            fm_chart_xy(&chart, p->lat, p->lon, &x, &y);
            const int cx = in.x + x / 2, cy = in.y + y / 4;
            fk_put(sf, in, cx - 1, cy, pass ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : FK_B(hue(p)), "%s", look(p));
            char t[40];
            if (!p->temperature_valid) snprintf(t, sizeof(t), "%s", who(p));
            else if (ls_units_imperial()) snprintf(t, sizeof(t), "%s %dF", who(p), p->temperature_f);
            else snprintf(t, sizeof(t), "%s %.0fC", who(p), (p->temperature_f - 32) / 1.8);
            fk_label(sf, in, cx, cy, 3, pass ? FK_B(TUI_WHITE) : FK_A(hue(p)), t, pass == 1);
        }
    fm_chart_words(sf, &chart);
    if (!here) fk_right(sf, in, in.x + in.w, in.y + in.h - 1, FK_A(TUI_YELLOW), "no GPS fix: centred on them");
}

/* When each station was last heard, over the time they are kept: a tick a
   station, in its own colour, now at the right. */
static void draw_tape(tui_surface *sf, tui_rect r, const aprs_options_t *o, int64_t now)
{
    const int64_t keep = (int64_t)o->keep_minutes * 60000000;
    tui_hline(sf, r, r.x, r.y + 1, r.w, '-', FK_A(TUI_BLUE));
    for (int i = row_count - 1; i >= 0; --i) {
        const aprs_packet_t *p = &stations[rows[i]];
        const int64_t age = now - p->heard_us;
        if (age < 0 || age > keep) continue;
        const int x = r.x + r.w - 1 - (int)(age * (r.w - 1) / keep);
        for (int k = 0; k < 2; k++) tui_put_char(sf, r, x, r.y + k, '|', i == selected ? FK_B(TUI_WHITE) : FK_B(hue(p)));
    }
    if (r.h < 3) return;
    fk_put(sf, r, r.x, r.y + 2, FK_A(TUI_BLUE), "%u min ago", o->keep_minutes);
    fk_right(sf, r, r.x + r.w, r.y + 2, FK_A(TUI_BLUE), "now");
}

static void draw_list(tui_surface *sf, tui_rect r, const aprs_options_t *o, int64_t now)
{
    char title[48], b[176], d[32];
    snprintf(title, sizeof(title), words ? "MESSAGES  %d" : "HEARD  %d", row_count);
    tui_rect in = fk_glass(sf, r, title);
    if (in.h >= 10 && !words) { draw_tape(sf, tui_rect_make(in.x, in.y + in.h - 3, in.w, 3), o, now); in.h -= 3; }
    list = in;
    if (!row_count) {
        const int64_t last = aprs_store_last_heard();
        fk_put(sf, in, in.x, in.y, FK_B(TUI_CYAN), "LISTENING on %.3f MHz", FM.freq_hz / 1e6);
        if (words) fk_put(sf, in, in.x, in.y + 1, FK_A(TUI_WHITE), "%s", o->messages ? "no message in what was heard" : "messages are switched off in OPTIONS");
        if (last > 0) fk_put(sf, in, in.x, in.y + 2, FK_A(TUI_WHITE), "last packet %s ago", fk_span((uint32_t)((now - last) / 1000000), b, sizeof(b)));
        return;
    }
    const int capacity = in.h / ROW_H;
    if (capacity < 1) return;
    start = selected >= capacity ? selected - capacity + 1 : 0;
    for (int i = start; i < row_count && i - start < capacity; ++i) {
        const aprs_packet_t *p = &stations[rows[i]];
        const int y = in.y + ROW_H * (i - start);
        const bool on = i == selected;
        double km, brg; visible(p, o, now, &km, &brg);
        if (on) for (int k = 0; k < ROW_H; k++) tui_fill(sf, tui_rect_make(in.x, y + k, in.w, 1), ' ', TUI_ATTR(TUI_WHITE, TUI_BLUE));
        #define AT(c) (on ? TUI_ATTR((c) | TUI_BRIGHT, TUI_BLUE) : FK_B(c))
        fk_put(sf, in, in.x, y, AT(hue(p)), "%s", look(p));
        if (p->kind == APRS_MESSAGE) snprintf(b, sizeof(b), "%s > %s", p->call, p->recipient);
        else snprintf(b, sizeof(b), "%s", who(p));
        fk_put(sf, in, in.x + 4, y, AT(TUI_WHITE), "%s", b);
        if (km >= 0) snprintf(b, sizeof(b), "%s %s", fk_dist(km * 1000, d, sizeof(d)), ls_geo_compass(brg));
        else snprintf(b, sizeof(b), "%s", kind(p));
        fk_right(sf, in, in.x + in.w - 7, y, AT(TUI_CYAN), b);
        fk_right(sf, in, in.x + in.w, y, on ? TUI_ATTR(TUI_WHITE, TUI_BLUE) : LS_ATTR_DIM, fk_span((uint32_t)ls_age_q((long)((now - p->heard_us) / 1000000)), d, sizeof(d)));
        /* What it said, in its own words, or the weather it sent. */
        int k = 0; b[0] = 0;
        if (p->weather) {
            const bool imp = ls_units_imperial();
            if (p->temperature_valid) k += snprintf(b + k, sizeof(b) - k, "%.0f %s  ", imp ? p->temperature_f : (p->temperature_f - 32) / 1.8, imp ? "F" : "C");
            if (p->wind_valid) k += snprintf(b + k, sizeof(b) - k, "%s %.0f %s  ", ls_geo_compass(p->wind_deg), imp ? p->wind_mph : p->wind_mph * 1.609344, imp ? "mph" : "km/h");
            if (p->humidity_valid) k += snprintf(b + k, sizeof(b) - k, "%d%%  ", p->humidity);
            if (p->pressure_valid) snprintf(b + k, sizeof(b) - k, imp ? "%.2f in" : "%.1f hPa", p->pressure_tenths_hpa / (imp ? 338.639 : 10.0));
        } else snprintf(b, sizeof(b), "%s", p->text[0] ? p->text : p->killed ? "taken off the air" : kind(p));
        b[in.w - 4 < (int)sizeof(b) - 1 ? in.w - 4 : (int)sizeof(b) - 1] = 0;
        fk_put(sf, in, in.x + 4, y + 1, on ? TUI_ATTR(TUI_WHITE, TUI_BLUE) : FK_A(p->weather ? TUI_CYAN : TUI_WHITE), "%s", b);
        #undef AT
    }
}

/* One station: a weather one as its instruments, any other as its words. */
static void draw_one(tui_surface *sf, tui_rect r, const aprs_options_t *o, int64_t now, bool found)
{
    const aprs_packet_t *p = &opened;
    const tui_rect in = fk_glass(sf, r, p->weather ? "WEATHER STATION" : kind(p));
    char b[192], d[32];
    if (!found) { fk_put(sf, in, in.x, in.y, FK_B(TUI_YELLOW), "%s", "Station expired: not heard for the time it is kept"); return; }
    const bool imp = ls_units_imperial();
    int y = in.y;
    fk_put(sf, in, in.x, y, FK_B(hue(p)), "%s", look(p));
    fk_put(sf, in, in.x + 4, y, FK_B(TUI_WHITE), "%s", who(p));
    snprintf(b, sizeof(b), "%s%s", p->name[0] ? "from " : "symbol ", p->name[0] ? p->call : (char[]){ p->table ? p->table : ' ', p->symbol ? p->symbol : '?', 0 });
    fk_right(sf, in, in.x + in.w, y++, FK_A(TUI_CYAN), b);
    double km, brg; visible(p, o, now, &km, &brg);
    if (km >= 0) snprintf(b, sizeof(b), "%s  %03.0f %s", fk_dist(km * 1000, d, sizeof(d)), brg, ls_geo_compass(brg));
    else snprintf(b, sizeof(b), "%s", p->position ? "range needs GPS" : "sent no position");
    fk_put(sf, in, in.x, y, FK_B(TUI_YELLOW), "%s", b);
    snprintf(b, sizeof(b), "heard %s ago", fk_span((uint32_t)ls_age_q((long)((now - p->heard_us) / 1000000)), d, sizeof(d)));
    fk_right(sf, in, in.x + in.w, y++, LS_ATTR_DIM, b);
    if (p->position) fk_put(sf, in, in.x, y++, FK_A(TUI_WHITE), "%s%.5f  %.5f", p->ambiguous ? "about " : "", p->lat, p->lon);
    if (p->kind == APRS_MESSAGE) fk_put(sf, in, in.x, y++, FK_B(TUI_YELLOW), "TO %s", p->recipient);
    y++;
    if (p->weather) {
        const int half = in.w / 2, base = y;
        if (p->temperature_valid) {
            snprintf(b, sizeof(b), "%.0f", imp ? p->temperature_f : (p->temperature_f - 32) / 1.8);
            const int x = fk_big(sf, in, in.x, y, b, FK_B(p->temperature_f <= 32 ? TUI_CYAN : p->temperature_f >= 86 ? TUI_RED : TUI_YELLOW));
            fk_put(sf, in, x + 1, y, FK_A(TUI_WHITE), "%s", imp ? "F" : "C");
        }
        y += 4;
        if (p->humidity_valid) {
            fk_put(sf, in, in.x, y, FK_A(TUI_WHITE), "HUMIDITY %d%%", p->humidity);
            for (int i = 0; i < half - 3; i++) tui_put_char(sf, in, in.x + i, y + 1, i * 100 < p->humidity * (half - 3) ? '|' : '.', i * 100 < p->humidity * (half - 3) ? FK_B(TUI_CYAN) : LS_ATTR_FAINT);
            y += 2;
        }
        if (p->pressure_valid) fk_put(sf, in, in.x, y++, FK_A(TUI_WHITE), imp ? "PRESSURE %.2f in" : "PRESSURE %.1f hPa", p->pressure_tenths_hpa / (imp ? 338.639 : 10.0));
        if (p->rain_valid) fk_put(sf, in, in.x, y++, FK_A(TUI_WHITE), imp ? "RAIN %.2f in an hour" : "RAIN %.1f mm an hour", p->rain_hour_hundredths * (imp ? 0.01 : 0.254));
        /* The wind on a compass of its own, from where it blows. */
        const tui_rect rose = tui_rect_make(in.x + half, base, in.w - half, in.y + in.h - base - 1 > 11 ? 11 : in.y + in.h - base - 1);
        if (p->wind_valid && rose.h >= 5 && ls_ink_begin_braille(rose)) {
            const double asp = fk_dot_aspect(), r0 = 0.017453292519943295;
            const int cx = rose.w, cy = rose.h * 2, R = (int)fmin(cy - 2, rose.w * asp - 2);
            ls_ink_set_tint(0);
            ls_ink_ellipse(cx, cy, (int)lround(R / asp), R, FK_B(TUI_BLUE), 1, 0);
            for (int a = 0; a < 360; a += 45)
                ls_ink_line(cx + (int)lround(sin(a * r0) * R * 0.84 / asp), cy - (int)lround(cos(a * r0) * R * 0.84), cx + (int)lround(sin(a * r0) * R / asp), cy - (int)lround(cos(a * r0) * R), FK_B(TUI_BLUE), 1, 0);
            const double sn = sin(p->wind_deg * r0), cs = cos(p->wind_deg * r0);
            for (int k = -1; k <= 1; k++) ls_ink_line(cx + (int)lround(sn * R * 0.95 / asp) + k, cy - (int)lround(cs * R * 0.95), cx - (int)lround(sn * R * 0.5 / asp), cy + (int)lround(cs * R * 0.5), FK_B(TUI_GREEN), 3, 0);
            ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
            tui_put_char(sf, in, rose.x + rose.w / 2, rose.y, 'N', FK_B(TUI_WHITE));
            int k = snprintf(b, sizeof(b), "%s %.0f %s", ls_geo_compass(p->wind_deg), imp ? p->wind_mph : p->wind_mph * 1.609344, imp ? "mph" : "km/h");
            if (p->gust_valid) snprintf(b + k, sizeof(b) - k, ", gusts %.0f", imp ? p->gust_mph : p->gust_mph * 1.609344);
            fk_mid(sf, tui_rect_make(rose.x, rose.y, rose.w, rose.h + 1), rose.y + rose.h, FK_B(TUI_GREEN), b);
            if (y < rose.y + rose.h + 1) y = rose.y + rose.h + 1;
        } else if (!p->wind_valid) fk_put(sf, in, rose.x, base, LS_ATTR_DIM, "wind not sent");
        y++;
    }
    const int width = in.w > 1 ? in.w : 1;
    for (int at = 0, n = (int)strlen(p->text); at < n && y < in.y + in.h; y++, at += width)
        fk_put(sf, in, in.x, y, FK_A(TUI_WHITE), "%.*s", width, p->text + at);
}

/* The square glass: who is where, then each with what it said. */
static ls_sq_list_t s_sq;
static aprs_options_t s_sq_opt;
static uint8_t sq_hue(const aprs_packet_t *p)
{
    static const uint8_t HUE[] = { TUI_GREEN, TUI_MAGENTA, TUI_MAGENTA, TUI_CYAN, TUI_YELLOW, TUI_BLUE };
    return p->weather ? TUI_CYAN : HUE[p->kind];
}
static void sq_pressure(const aprs_packet_t *p, char *out, size_t n)
{
    if (ls_sq_miles()) snprintf(out, n, "%.2f inHg", p->pressure_tenths_hpa * 0.0029530);
    else snprintf(out, n, "%.1f hPa", p->pressure_tenths_hpa * 0.1);
}
static void sq_weather(const aprs_packet_t *p, char *out, size_t n, bool all)
{
    int k = 0;
    out[0] = 0;
    const bool mi = ls_sq_miles();
    if (p->temperature_valid) k = snprintf(out, n, "%d %c  ", mi ? p->temperature_f : (int)lround((p->temperature_f - 32) / 1.8), mi ? 'F' : 'C');
    if (p->wind_valid && k < (int)n) k += snprintf(out + k, n - k, "wind %d %s %s  ", mi ? p->wind_mph : (int)lround(p->wind_mph * 1.609344), mi ? "mph" : "km/h", ls_geo_compass(p->wind_deg));
    if (p->humidity_valid && k < (int)n) k += snprintf(out + k, n - k, "%d%%  ", p->humidity);
    if (all && p->pressure_valid && k < (int)n) sq_pressure(p, out + k, n - k);
}
static void sq_row(int i, ls_sq_row_t *w)
{
    static const char *const KIND[] = { "position", "object", "item", "weather", "message", "status" };
    const aprs_packet_t *p = &stations[rows[i]];
    visible(p, &s_sq_opt, esp_timer_get_time(), &w->km, &w->brg);
    w->hue = sq_hue(p);
    w->kind = KIND[p->weather ? APRS_WEATHER : p->kind];
    snprintf(w->name, sizeof(w->name), "%s %s", p->call, p->name);
    ls_sq_where(w->right, sizeof(w->right), w->km, w->brg, p->heard_us);
    if (p->weather) sq_weather(p, w->line, sizeof(w->line), true);
    else if (p->kind == APRS_MESSAGE) snprintf(w->line, sizeof(w->line), "to %s: %.130s", p->recipient, p->text);
    else snprintf(w->line, sizeof(w->line), "%.150s", p->text[0] ? p->text : KIND[p->kind]);
}
static void draw_square(tui_surface *sf, tui_rect a, int count, int64_t now)
{
    char b[48];
    s_sq_opt = (aprs_options_t){0};
    aprs_options_get(&s_sq_opt);
    if (detail) {
        for (int i = 0; i < count; ++i)
            if (!strcmp(stations[i].call, opened.call) && !strcmp(stations[i].name, opened.name)) { opened = stations[i]; break; }
        int at = 0;
        for (int i = 0; i < row_count; ++i)
            if (!strcmp(stations[rows[i]].call, opened.call) && !strcmp(stations[rows[i]].name, opened.name)) at = i;
        double km, brg;
        visible(&opened, &s_sq_opt, now, &km, &brg);
        ls_sq_kv_t kv[6] = { { "HEARD", TUI_WHITE, "" }, { "PLACE", TUI_GREEN, "" }, { "WEATHER", TUI_CYAN, "" }, { "TO", TUI_YELLOW, "" }, { "KIND", TUI_WHITE, "" }, { "PRESSURE", TUI_CYAN, "" } };
        ls_sq_where(kv[0].v, sizeof(kv[0].v), km, brg, opened.heard_us);
        if (opened.position) snprintf(kv[1].v, sizeof(kv[1].v), "%s%.5f %.5f", opened.ambiguous ? "about " : "", opened.lat, opened.lon);
        if (opened.weather) sq_weather(&opened, kv[2].v, sizeof(kv[2].v), false);
        if (opened.pressure_valid) sq_pressure(&opened, kv[5].v, sizeof(kv[5].v));
        if (opened.kind == APRS_MESSAGE) snprintf(kv[3].v, sizeof(kv[3].v), "%s", opened.recipient);
        snprintf(kv[4].v, sizeof(kv[4].v), "%s", kind(&opened));
        snprintf(b, sizeof(b), "%s %s", opened.call, opened.name);
        ls_sq_open_draw(&s_sq, sf, a, b, sq_hue(&opened), kv, 6, opened.text, at, row_count);
        return;
    }
    char ago[16] = "listening";
    const int64_t last = aprs_store_last_heard();
    if (last > 0) ls_sq_ago(last, ago, sizeof(ago));
    snprintf(b, sizeof(b), "%d %s", row_count, row_count == 1 ? "station" : "stations");
    ls_sq_list_draw(&s_sq, sf, a, b, ago, TUI_GREEN, row_count, sq_row, "no packet yet");
}

void fm_aprs_draw(tui_surface *sf, tui_rect a)
{
    const int64_t now = esp_timer_get_time(); aprs_options_t o; aprs_options_get(&o); ls_gps_get(&gps);
    char keep[24] = "";
    if (row_count && selected < row_count) snprintf(keep, sizeof(keep), "%s/%s", stations[rows[selected]].call, stations[rows[selected]].name);
    const int count = aprs_store_snapshot(stations, APRS_STATIONS, now);
    row_count = 0;
    for (int i = 0; i < count; ++i)
        if (visible(&stations[i], &o, now, NULL, NULL) && (!words || stations[i].kind == APRS_MESSAGE)) rows[row_count++] = i;
    for (int i = 0; i < row_count && keep[0]; ++i) {
        char id[24];
        snprintf(id, sizeof(id), "%s/%s", stations[rows[i]].call, stations[rows[i]].name);
        if (!strcmp(id, keep)) selected = i;
    }
    move(0);
    bool found = false;
    /* Follow the opened identity as new arrivals reorder the live table. */
    if (detail) for (int i = 0; i < count; ++i)
        if (!strcmp(stations[i].call, opened.call) && !strcmp(stations[i].name, opened.name)) { opened = stations[i]; found = true; break; }
    const int64_t last = aprs_store_last_heard();
    const bool live = last > 0 && now >= last && now - last < 2500000;
    const ls_btn_t controls[] = {
        { .label = "CLOSER", .key = '+', .dim = zoom >= 8 }, { .label = "WIDER", .key = '-', .dim = zoom <= -4 },
        { .label = "MESSAGES", .key = 'v', .on = words },
        { .label = detail ? "BACK" : "OPEN", .key = 'a', .on = detail, .dim = !detail && !row_count },
    };
    if (ls_tui_is_square()) { draw_square(sf, a, count, now); return; }
    const int h = ls_btn_raised_height(a, 4);
    buttons = tui_rect_make(a.x, a.y + a.h - h, a.w, h);
    ls_btn_bar_raised_slot(sf, buttons, controls, 4, -1, LS_BTN_SLOT_WATERFALL);
    a = ls_clear_side_camera(a);
    const int room = a.h - h;
    const bool wide = a.w >= 76;
    const int cw = wide ? a.w * 11 / 20 : a.w, least = detail ? 24 : 6 + 2 * (row_count > 4 ? row_count : 4);
    int ch = wide ? room : room * 9 / 20;
    if (!wide && room >= 40 && room - least > ch) ch = room - least > room * 7 / 10 ? room * 7 / 10 : room - least;
    draw_chart(sf, tui_rect_make(a.x, a.y, cw, ch), now);
    const tui_rect rest = wide ? tui_rect_make(a.x + cw, a.y, a.w - cw, room) : tui_rect_make(a.x, a.y + ch, a.w, room - ch);
    list = tui_rect_make(0, -1, 0, 0);
    if (detail) draw_one(sf, rest, &o, now, found);
    else draw_list(sf, rest, &o, now);
    if (live) fk_put(sf, a, a.x + cw - (wide ? 10 : 19), a.y,     /* beside the busy mark, not under it */
                      FK_B(TUI_GREEN), " HEARD ");
    ls_motion_busy(sf, a, live);
}
static void open(void)
{
    if (detail) detail = false;
    else if (row_count) { opened = stations[rows[selected]]; detail = true; }
}
static void closer(int by) { zoom += by; if (zoom > 8) zoom = 8; if (zoom < -4) zoom = -4; }
static void turn(void) { words = !words; detail = false; selected = 0; }
bool fm_aprs_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_UP) { move(-1); return true; }
    if (k == LS_TK_DOWN) { move(1); return true; }
    if (k == LS_TK_ENTER) { open(); return true; }
    if (k == LS_TK_ESC && detail) { detail = false; return true; }
    if (k == LS_TK_ESC && words) { turn(); return true; }
    if (k == LS_TK_CHAR && (ch == '+' || ch == '=')) { closer(1); return true; }
    if (k == LS_TK_CHAR && ch == '-') { closer(-1); return true; }
    if (k == LS_TK_CHAR && (ch == 'v' || ch == 'V')) { turn(); return true; }
    if (k == LS_TK_CHAR && (ch == 'a' || ch == 'A')) { open(); return true; }
    return false;
}
tui_rect fm_aprs_free(void) { return s_sq.free; }
bool fm_aprs_swipe(int dx) { if (!detail) return false; move(dx < 0 ? 1 : -1); return true; }
bool fm_aprs_touch(int col, int row)
{
    if (ls_tui_is_square()) {
        const int hit = detail ? ls_sq_open_hit(&s_sq, col, row) : ls_sq_list_hit(&s_sq, col, row);
        if (detail) { if (!hit) detail = false; else if (hit < 2) move(hit); }
        else if (hit >= 0) { selected = hit; open(); }
        return true;
    }
    if (ls_btn_in_bar(buttons, LS_BTN_SLOT_WATERFALL, col, row)) {
        const int slot = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
        if (slot == 0) closer(1); else if (slot == 1) closer(-1); else if (slot == 2) turn(); else if (slot == 3) open();
        return true;
    }
    if (tui_rect_contains(chart_at, col, row) && chart.w) {
        int best = -1; double near = 9;
        for (int i = 0; i < row_count; ++i) {
            const aprs_packet_t *p = &stations[rows[i]];
            if (!p->position || p->killed) continue;
            int x, y;
            fm_chart_xy(&chart, p->lat, p->lon, &x, &y);
            const double d = hypot((x / 2.0 - (col - chart_at.x)), (y / 4.0 - (row - chart_at.y)) * 1.8);
            if (d < near) { near = d; best = i; }
        }
        if (best >= 0) { if (best == selected && !detail) open(); else { selected = best; if (detail) opened = stations[rows[best]]; } }
        return true;
    }
    if (!detail && tui_rect_contains(list, col, row)) {
        const int i = start + (row - list.y) / ROW_H;
        if (i >= 0 && i < row_count) { if (i == selected) open(); else selected = i; }
        return true;
    }
    return false;
}
