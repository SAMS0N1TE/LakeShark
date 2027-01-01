#include "fm_same_view.h"
#include "apps/fm/same_store.h"
#include "../../ls_notify.h"
#include "../../ls_motion.h"
#include "../../ls_tui_ui.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "apps/fm/fm_bcast.h"
#include "apps/fm/fm_state.h"
#include "lakeshark_backend.h"
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#include "../../ls_fieldkit.h"
#include "../../ls_braille.h"
#include <time.h>
#include "../../ls_square_tune.h"
#include "../../ls_slide.h"
extern const ls_tui_screen_t ls_scr_fm;
static EXT_RAM_BSS_ATTR same_alert_t shown, notice;
static int selected;
static bool detail;
static tui_rect list, buttons, masts;
static int start;
#ifdef ESP_PLATFORM
#include "audio/speech.h"
static int minutes_left(const same_alert_t *a);
#endif
static bool probe(ls_notice_t *out)
{
    if (!same_store_notice(&notice)) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->title, sizeof(out->title), "SAME %s", notice.test ? "TEST" : notice.event);
    snprintf(out->body, sizeof(out->body), "%s / %s", same_event_name(notice.event), notice.sender);
    out->accent = notice.test ? TUI_CYAN : TUI_RED;
    out->screen = ls_tui_screen_index_of(&ls_scr_fm);
    out->quiet = notice.test; out->haptic_only = true;
    out->notify_visible = true;
#ifdef ESP_PLATFORM
    if (!notice.test && speech_alert_enabled(SPEAK_WEATHER)) {
        const int left = minutes_left(&notice);
        if (left > 0) {
            char text[144];
            snprintf(text, sizeof(text), "Weather alert. %s. %d minutes left.",
                     same_event_name(notice.event), left);
            speech_alert(SPEAK_WEATHER, SPEAK_URGENT, text);
        }
    }
#endif
    return true;
}
void fm_same_enter(void) { ls_notify_add_probe(probe); }
static int option_get(const ls_opt_t *o)
{
    same_options_t v; same_options_get(&v);
    return o->arg == 0 ? v.only_mine : o->arg == 1 ? v.include_tests : v.log_sd;
}
static void option_set(const ls_opt_t *o, int value)
{
    same_options_t v; same_options_get(&v);
    if (o->arg == 0) v.only_mine = value;
    else if (o->arg == 1) v.include_tests = value;
    else v.log_sd = value;
    same_options_set(&v);
}
static double fips_get(const ls_opt_t *o)
{ same_options_t v; same_options_get(&v); return v.fips[o->arg]; }
static void fips_set(const ls_opt_t *o, double value)
{
    if (value < 0 || value > 99999 || value != (uint32_t)value) return;
    same_options_t v; same_options_get(&v); v.fips[o->arg] = (uint32_t)value;
    same_options_set(&v);
}
static void fips_show(const ls_opt_t *o, char *out, size_t n)
{
    unsigned f = (unsigned)fips_get(o);
    if (f) snprintf(out, n, "%05u", f); else snprintf(out, n, "unset");
}
#define FIPS_ROW(n) { .label = "LOCATION " #n, .kind = LS_OPT_NUMBER, .arg = n-1, \
    .num = fips_get, .set_num = fips_set, .lo = 0, .hi = 99999, \
    .unit = "SSCCC FIPS; 0 clears", .show = fips_show }
static const ls_opt_t locations[] = { FIPS_ROW(1), FIPS_ROW(2), FIPS_ROW(3),
    FIPS_ROW(4), FIPS_ROW(5), FIPS_ROW(6) };
static const ls_opt_ctx_t location_options = {
    .name = "MY LOCATIONS", .job = -1, LS_OPT_ROWS(locations)
};
/* NOAA Weather Radio: which of the seven, the strongest in one look, and
   the speaker (fm_wx.c). */
static const char *const WX_NAMES[] = {
    "WX1 162.550", "WX2 162.400", "WX3 162.475", "WX4 162.425",
    "WX5 162.450", "WX6 162.500", "WX7 162.525",
};
static const char *const WX_SPEAKER[] = { "OFF", "ON", "ALERTS ONLY" };
static int wx_channel_get(const ls_opt_t *o)
{ (void)o; return air_channel_find(air_preset(AIR_PRESET_WX), FM.freq_hz); }
static void wx_channel_set(const ls_opt_t *o, int v)
{
    (void)o;
    const uint32_t hz = air_channel_hz(air_preset(AIR_PRESET_WX), v);
    if (!hz) return;
    lakeshark_fm_frequency_lock(false);
    lakeshark_fm_set_freq(hz);
}
static void wx_find(const ls_opt_t *o) { (void)o; fm_air_request(FM_AIR_REQ_WX_FIND, 0); }
static int wx_speaker_get(const ls_opt_t *o) { (void)o; return fm_bcast_wx_audio(); }
static void wx_speaker_set(const ls_opt_t *o, int v) { (void)o; fm_bcast_set_wx_audio(v); }
static const ls_opt_t options[] = {
    { .label = "MY LOCATIONS", .kind = LS_OPT_MENU, .sub = &location_options },
    { .label = "ONLY MINE", .kind = LS_OPT_TOGGLE, .arg = 0, .get = option_get, .set = option_set },
    { .label = "TESTS", .kind = LS_OPT_TOGGLE, .arg = 1, .get = option_get, .set = option_set },
    { .label = "LOG TO SD", .kind = LS_OPT_TOGGLE, .arg = 2, .get = option_get, .set = option_set },
    { .label = "CHANNEL", .kind = LS_OPT_CYCLE, .names = WX_NAMES, .n = 7, .step = 1,
      .get = wx_channel_get, .set = wx_channel_set },
    { .label = "FIND STRONGEST", .kind = LS_OPT_ACTION, .radios = LS_OPT_SDR, .act = wx_find },
    { .label = "SPEAKER", .kind = LS_OPT_CYCLE, .names = WX_SPEAKER, .n = 3,
      .get = wx_speaker_get, .set = wx_speaker_set },
};
/* The square face has these three as keys. */
static tui_rect s_wx_bar;
static bool on_page(const ls_opt_t *o)
{
    return ls_tui_is_square() && s_wx_bar.h > 0 &&
           (o->act == wx_find || o->get == wx_channel_get || o->get == wx_speaker_get);
}
static const ls_opt_ctx_t fm_same_options = {
    .page_has = on_page, .name = "SAME", .job = LS_RSEL_FM, LS_OPT_ROWS(options)
};
const ls_opt_ctx_t *fm_same_settings(void) { return &fm_same_options; }
static void move(int step)
{
    selected += step;
    const int n = same_store_count();
    if (selected >= n) selected = n - 1;
    if (selected < 0) selected = 0;
}
/* When it was issued, on the clock `now` answers (uptime without one). */
static time_t issued(const same_alert_t *p, time_t *now)
{
    *now = time(NULL);
    return (time_t)same_issued(p, *now, esp_timer_get_time());
}
/* Minutes it still has to run. The end of the message on the air is not the
   end of the alert: that is the time its header gives. */
static int minutes_left(const same_alert_t *a)
{
    const int64_t s = same_seconds_left(a, time(NULL), esp_timer_get_time());
    return s <= 0 ? 0 : (int)((s + 59) / 60);
}
/* A warning and an emergency are red, a watch yellow, the rest blue-green;
   a test, and one whose time is up, stay quiet. */
static uint8_t hue(const same_alert_t *a)
{
    if (a->test || minutes_left(a) <= 0) return TUI_CYAN;
    /* These are warnings and emergencies whose codes do not end in W or E. */
    static const char *const RED[] = { "TOR", "SVR", "EVI", "EAN", "CEM" };
    for (unsigned i = 0; i < sizeof(RED) / sizeof(RED[0]); ++i) if (!strcmp(a->event, RED[i])) return TUI_RED;
    const char last = a->event[0] && a->event[1] ? a->event[2] : 0;
    return last == 'W' || last == 'E' ? TUI_RED : last == 'A' ? TUI_YELLOW : TUI_CYAN;
}
static void state_text(const same_alert_t *a, char *out, size_t n)
{
    const int left = minutes_left(a);
    if (left <= 0) snprintf(out, n, a->test ? "over" : "expired");
    else snprintf(out, n, "%d:%02d left", left / 60, left % 60);
}
/* PSSCCC as a person reads it: the part of the county, the state, the
   county's number. */
static void place_text(uint32_t v, char *out, size_t n)
{
    static const char ST[] = "--ALAK--AZARCA--COCTDEDCFLGA--HIIDILINIAKSKYLAMEMDMAMIMNMSMOMTNENVNHNJNMNYNCNDOHOKORPA--RISCSDTNTXUTVTVA--WAWVWIWY";
    static const char *const PART[] = { "", "NW ", "N ", "NE ", "W ", "mid ", "E ", "SW ", "S ", "SE " };
    const unsigned part = v / 100000 % 10, st = v / 1000 % 100, co = v % 1000;
    char s[3] = { '-', '-', 0 };
    if (st * 2 + 1 < sizeof(ST) - 1) { s[0] = ST[st * 2]; s[1] = ST[st * 2 + 1]; }
    if (s[0] == '-') snprintf(s, sizeof(s), "%02u", st);
    if (co) snprintf(out, n, "%s%s %03u", PART[part], s, co); else snprintf(out, n, "all of %s", s);
}
static bool mine(uint32_t v)
{
    same_options_t o; same_options_get(&o);
    for (int i = 0; i < 6; i++) if (o.fips[i] && (o.fips[i] == v % 100000 || (v % 1000 == 0 && o.fips[i] / 1000 == v / 1000 % 100))) return true;
    return false;
}
static int tuned(void) { return air_channel_find(air_preset(AIR_PRESET_WX), FM.freq_hz); }

/* The seven weather transmitters side by side, each as tall as it was heard
   the last time all seven were measured. */
static void draw_masts(tui_surface *sf, tui_rect r)
{
    fm_wx_status_t w;
    fm_wx_status(&w);
    const tui_rect in = fk_glass(sf, r, "WEATHER RADIO");
    masts = in;
    const int ch = tuned(), cw = in.w / 7, foot = in.h >= 9 ? 3 : 2, bars = in.h - foot - 1;
    int any = 0;
    for (int i = 0; i < 7; ++i) any |= w.level[i];
    for (int i = 0; i < 7 && cw >= 5; ++i) {
        const int x = in.x + i * cw + (in.w - cw * 7) / 2, mid = x + cw / 2;
        const bool on = i == ch;
        const int dots = bars * 4, up = w.level[i] * dots / 40 > dots ? dots : w.level[i] * dots / 40;
        for (int y = 0; y < bars; y++) {
            const int base = (bars - 1 - y) * 4, k = up - base;
            if (k > 0) for (int c = -1; c <= 1; c++)
                ls_braille_put(sf, in, mid + c, in.y + 1 + y, (int16_t)(0x2800 | ls_braille_column((unsigned)(k > 4 ? 4 : k), 0) | ls_braille_column((unsigned)(k > 4 ? 4 : k), 1)), fk_heat((base + 2.0f) / dots));
            else tui_put_char(sf, in, mid, in.y + 1 + y, y == bars - 1 ? '^' : '|', LS_ATTR_FAINT);
        }
        const int top = in.y + 1 + bars - (up + 3) / 4 - 1;
        if (w.level[i]) fk_put(sf, in, mid - 1, top < in.y ? in.y : top, FK_B(TUI_WHITE), "%2d", w.level[i]);
        if (on) tui_fill(sf, tui_rect_make(x, in.y + 1 + bars, cw, foot), ' ', TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT));
        const uint8_t at = on ? TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT) : FK_A(TUI_WHITE);
        fk_put(sf, in, mid - 1, in.y + 1 + bars, at, "WX%d", i + 1);
        fk_put(sf, in, cw >= 8 ? mid - 3 : mid - 2, in.y + 2 + bars, on ? at : LS_ATTR_DIM, "%s", WX_NAMES[i] + (cw >= 8 ? 4 : 7));
    }
    if (w.alert_open) fk_right(sf, in, in.x + in.w, in.y, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED), " ALERT ON AIR ");
    else if (w.finding) fk_right(sf, in, in.x + in.w, in.y, FK_B(TUI_CYAN), "measuring all seven");
    else if (!any) fk_mid(sf, in, in.y, w.found_none ? FK_B(TUI_YELLOW) : FK_A(TUI_WHITE), w.found_none ? "nothing above the noise on any of them" :
                          FM.lr_iq_active ? "not measured: that needs an SDR" : "not measured yet");
    else fk_right(sf, in, in.x + in.w, in.y, FK_A(TUI_WHITE), "dB over the noise");
}

static void draw_list(tui_surface *sf, tui_rect r)
{
    char b[96];
    const int n = same_store_count();
    snprintf(b, sizeof(b), "ALERTS  %d", n);
    const tui_rect in = fk_glass(sf, r, b);
    list = in;
    if (!n) {
        const int y = in.y + (in.h > 8 ? (in.h - 8) / 2 : 0), ch = tuned();
        static const char *const ART[] = { " .--------------.", " | o  ||||||||| |", " | o  ||||||||| |", " '--------------'" };
        for (int i = 0; i < 4 && in.h >= 8; i++) fk_mid(sf, in, y + i, FK_A(TUI_CYAN), ART[i]);
        snprintf(b, sizeof(b), ch >= 0 ? "no alert heard on WX%d" : "off the weather channels", ch + 1);
        fk_mid(sf, in, in.h >= 8 ? y + 5 : in.y, ch >= 0 ? FK_B(TUI_GREEN) : FK_B(TUI_YELLOW), b);
        return;
    }
    const int capacity = in.h / 3;
    if (capacity < 1) return;
    start = selected >= capacity ? selected - capacity + 1 : 0;
    for (int i = start; i < n && i - start < capacity; ++i) {
        if (!same_store_get(i, &shown)) break;
        const int y = in.y + 3 * (i - start);
        const bool on = i == selected;
        const uint8_t bg = on ? TUI_BLUE : TUI_BLACK;
        if (on) tui_fill(sf, tui_rect_make(in.x, y, in.w, 2), ' ', TUI_ATTR(TUI_WHITE, TUI_BLUE));
        fk_put(sf, in, in.x, y, TUI_ATTR(TUI_BLACK, hue(&shown) | TUI_BRIGHT), " %s ", shown.event);
        fk_put(sf, in, in.x + 6, y, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg), "%s", same_event_name(shown.event));
        state_text(&shown, b, sizeof(b));
        fk_right(sf, in, in.x + in.w, y, TUI_ATTR(hue(&shown) | TUI_BRIGHT, bg), b);
        int x = in.x + 6;
        x += fk_put(sf, in, x, y + 1, TUI_ATTR(TUI_CYAN | (on ? TUI_BRIGHT : 0), bg), "%s", shown.sender) + 2;
        for (int k = 0; k < shown.location_count; k++) {
            place_text(shown.locations[k], b, sizeof(b));
            if (x + (int)strlen(b) + 5 > in.x + in.w) { fk_put(sf, in, x, y + 1, TUI_ATTR(TUI_WHITE, bg), "+%d", shown.location_count - k); break; }
            x += fk_put(sf, in, x, y + 1, mine(shown.locations[k]) ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, bg) : TUI_ATTR(TUI_WHITE, bg), "%s", b) + 2;
        }
    }
}

static void draw_one(tui_surface *sf, tui_rect r)
{
    char b[96];
    const tui_rect in = fk_glass(sf, r, shown.test ? "TEST" : "ALERT");
    const uint8_t c = hue(&shown);
    const int left = minutes_left(&shown);
    int y = in.y;
    const uint8_t band = TUI_ATTR(c == TUI_RED ? TUI_WHITE | TUI_BRIGHT : TUI_BLACK, c == TUI_RED ? TUI_RED : c | TUI_BRIGHT);
    tui_fill(sf, tui_rect_make(in.x, y, in.w, 3), ' ', band);
    fk_mid(sf, in, y + 1, band, same_event_name(shown.event));
    y += 4;
    /* The time it runs, and how much of it is gone. */
    state_text(&shown, b, sizeof(b));
    fk_put(sf, in, in.x, y, FK_B(c), "%s", b);
    snprintf(b, sizeof(b), "issued day %03u %02u:%02u UTC for %u:%02u", shown.day, shown.hour, shown.minute, shown.valid_minutes / 60, shown.valid_minutes % 60);
    fk_right(sf, in, in.x + in.w, y++, FK_A(TUI_WHITE), b);
    if (shown.valid_minutes) {
        const int lit = left > shown.valid_minutes ? in.w : (int)((int64_t)left * in.w / shown.valid_minutes);
        for (int x = 0; x < in.w; x++) tui_put_char(sf, in, in.x + x, y, x < lit ? '=' : '.', x < lit ? FK_B(c) : LS_ATTR_FAINT);
    }
    y += 2;
    fk_put(sf, in, in.x, y++, FK_B(TUI_CYAN), in.w < 48 ? "%s, %s" : "FROM %s, sent by %s", shown.sender, !strcmp(shown.originator, "WXR") ? "the weather service" :
           !strcmp(shown.originator, "CIV") ? "civil authorities" : !strcmp(shown.originator, "EAS") ? "a broadcaster" : !strcmp(shown.originator, "PEP") ? "the national system" : shown.originator);
    y++;
    fk_put(sf, in, in.x, y++, FK_B(TUI_CYAN), "WHERE  state and county number");
    int x = in.x;
    for (int i = 0; i < shown.location_count; ++i) {
        place_text(shown.locations[i], b, sizeof(b));
        if (x + (int)strlen(b) > in.x + in.w) { x = in.x; y++; }
        if (y >= in.y + in.h) break;
        const bool here = mine(shown.locations[i]);
        x += fk_put(sf, in, x, y, here ? TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT) : FK_B(TUI_WHITE), "%s", b) + 3;
    }
}

/* The square glass: the seven weather transmitters by level, the keys that
   go with them, then the alerts heard. */
static ls_sq_list_t s_sq;
static ls_sq_key_t s_wx_key[3];
static void sq_issued(const same_alert_t *p, char *out, size_t n)
{
    time_t now;
    const time_t at = issued(p, &now);
    if (now > 1700000000) ls_sq_when(out, n, at);
    else snprintf(out, n, "%02u:%02uZ", p->hour, p->minute);
}
static void sq_row(int i, ls_sq_row_t *w)
{
    same_alert_t *p = &shown;
    w->km = -1; w->brg = 0; w->kind = "";
    w->name[0] = w->right[0] = w->line[0] = 0;
    if (!same_store_get(i, p)) return;
    w->hue = hue(p);
    w->kind = p->test ? "test" : minutes_left(p) <= 0 ? "expired" : "alert";
    snprintf(w->name, sizeof(w->name), "%.23s", same_event_name(p->event));
    sq_issued(p, w->right, sizeof(w->right));
    snprintf(w->line, sizeof(w->line), "%s  %.10s  %d %s  %u h %02u", w->kind, p->sender, p->location_count, p->location_count == 1 ? "area" : "areas",
             p->valid_minutes / 60, p->valid_minutes % 60);
}
static void sq_transmitters(tui_surface *sf, tui_rect r)
{
    fm_wx_status_t w;
    fm_wx_status(&w);
    const int ch = air_channel_find(air_preset(AIR_PRESET_WX), FM.freq_hz);
    int best = 0;
    for (int i = 0; i < 7; ++i) if (w.level[i] > w.level[best]) best = i;
    const int bw = r.w - 2 - 19;
    for (int i = 0; i < 7; ++i) {
        const int y = r.y + i, lit = w.level[i] * bw * 2 / 40;
        const uint8_t hue = i == best && w.level[i] ? TUI_GREEN : TUI_YELLOW;
        tui_put_str(sf, r, r.x + 1, y, WX_NAMES[i], TUI_ATTR(i == ch ? TUI_BLACK : TUI_WHITE, i == ch ? TUI_CYAN | TUI_BRIGHT : TUI_BLACK));
        for (int k = 0; k < bw; ++k) {
            uint8_t b = 0;
            for (int h = 0; h < 2; h++) if (2 * k + h < lit) b |= ls_braille_dot(1, h) | ls_braille_dot(2, h);
            if (b) ls_braille_put(sf, r, r.x + 13 + k, y, (int16_t)(0x2800 | b), TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        }
        char db[12];
        if (w.level[i]) snprintf(db, sizeof(db), "%d dB", w.level[i]);
        else snprintf(db, sizeof(db), w.found_none ? "none" : "--");
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(db), y, db, TUI_ATTR(w.level[i] ? hue | TUI_BRIGHT : TUI_WHITE, TUI_BLACK));
    }
}
static void draw_square(tui_surface *sf, tui_rect a)
{
    char b[40];
    const int n = same_store_count();
    s_wx_bar = tui_rect_make(0, -1, 0, 0);
    if (detail && same_store_get(selected, &shown)) {
        ls_sq_kv_t kv[4] = { { "STATE", hue(&shown), "" }, { "ISSUED", TUI_WHITE, "" }, { "LASTS", TUI_WHITE, "" }, { "FROM", TUI_YELLOW, "" } };
        state_text(&shown, kv[0].v, sizeof(kv[0].v));
        sq_issued(&shown, kv[1].v, sizeof(kv[1].v));
        snprintf(kv[2].v, sizeof(kv[2].v), "%u h %02u min", shown.valid_minutes / 60, shown.valid_minutes % 60);
        snprintf(kv[3].v, sizeof(kv[3].v), "%.8s  %.12s", shown.originator, shown.sender);
        static EXT_RAM_BSS_ATTR char where[256];
        int k = snprintf(where, sizeof(where), "Counties ");
        for (int i = 0; i < shown.location_count && k < (int)sizeof(where) - 8; ++i) k += snprintf(where + k, sizeof(where) - k, "%06lu ", (unsigned long)shown.locations[i]);
        ls_sq_open_draw(&s_sq, sf, a, same_event_name(shown.event), hue(&shown), kv, 4, where, selected, n);
        return;
    }
    fm_wx_status_t w;
    fm_wx_status(&w);
    sq_transmitters(sf, a);
    static const char *const SPEAKER[] = { "off", "on", "on alerts" };
    static char chan[8];
    const int ch = air_channel_find(air_preset(AIR_PRESET_WX), FM.freq_hz);
    snprintf(chan, sizeof(chan), ch >= 0 ? "WX%d" : "none", ch + 1);
    s_wx_key[0] = (ls_sq_key_t){ "STRONGEST", TUI_GREEN, w.finding, 0, FM.lr_iq_active ? "needs an SDR" : w.finding ? "looking" : "find it" };
    s_wx_key[1] = (ls_sq_key_t){ "CHANNEL", TUI_CYAN, false, 1, chan };
    s_wx_key[2] = (ls_sq_key_t){ "SPEAKER", TUI_YELLOW, fm_bcast_wx_audio() == 1, 2, SPEAKER[fm_bcast_wx_audio()] };
    s_wx_bar = tui_rect_make(a.x, a.y + 7, a.w, LS_SQ_KEY_H);
    ls_sq_keys_draw(sf, s_wx_bar, s_wx_key, 3);
    snprintf(b, sizeof(b), "%d %s", n, n == 1 ? "alert" : "alerts");
    ls_sq_list_draw(&s_sq, sf, tui_rect_make(a.x, a.y + 11, a.w, a.h - 11), b, w.alert_open ? "ALERT ON AIR" : NULL,
                    w.alert_open ? TUI_RED : TUI_YELLOW, n, sq_row, "none heard", &selected);
}
tui_rect fm_same_free(void) { return s_sq.free; }
bool fm_same_swipe(int dx)
{
    if (detail) { move(dx < 0 ? 1 : -1); return true; }
    const int ch = air_channel_find(air_preset(AIR_PRESET_WX), FM.freq_hz);
    wx_channel_set(NULL, ch < 0 ? 0 : (ch + (dx < 0 ? 1 : 6)) % 7);
    return true;
}
static bool sq_touch(int col, int row)
{
    if (detail) {
        const int hit = ls_sq_open_hit(&s_sq, col, row);
        if (!hit) detail = false;
        else if (hit < 2) move(hit);
        return true;
    }
    const int k = tui_rect_contains(s_wx_bar, col, row) ? ls_sq_keys_hit(s_wx_bar, s_wx_key, 3, col, row) : -1;
    if (k == 0 && !FM.lr_iq_active) wx_find(NULL);
    else if (k == 1) (void)fm_same_swipe(-1);
    else if (k == 2) wx_speaker_set(NULL, (fm_bcast_wx_audio() + 1) % 3);
    const int hit = ls_sq_list_hit(&s_sq, col, row);
    if (hit >= 0) { selected = hit; detail = true; }
    return true;
}

void fm_same_draw(tui_surface *sf, tui_rect a)
{
    move(0);
    if (ls_tui_is_square()) { draw_square(sf, a); return; }
    const bool have = same_store_get(selected, &shown);
    if (!have) detail = false;
    fm_wx_status_t w;
    fm_wx_status(&w);
    static const char *const SAY[] = { "SPEAKER OFF", "SPEAKER ON", "ALERTS ONLY" };
    const int say = fm_bcast_wx_audio();
    const ls_btn_t controls[] = {
        { .label = "FIND", .key = 'f', .on = w.finding, .dim = FM.lr_iq_active },
        { .label = SAY[say >= 0 && say < 3 ? say : 0], .key = 'v', .on = say == 1 },
        { .label = detail ? "BACK" : "OPEN", .key = 'a', .on = detail, .dim = !have },
    };
    const int h = ls_btn_raised_height(a, 3);
    buttons = tui_rect_make(a.x, a.y + a.h - h, a.w, h);
    ls_btn_bar_raised_slot(sf, buttons, controls, 3, -1, LS_BTN_SLOT_WATERFALL);
    const int room = a.h - h;
    const bool wide = a.w >= 76;
    const int mw = wide ? a.w / 2 : a.w, mh = wide ? room : room * 2 / 5;
    draw_masts(sf, tui_rect_make(a.x, a.y, mw, mh));
    const tui_rect rest = wide ? tui_rect_make(a.x + mw, a.y, a.w - mw, room) : tui_rect_make(a.x, a.y + mh, a.w, room - mh);
    list = tui_rect_make(0, -1, 0, 0);
    /* Upright a short list leaves room for the picked alert under it. */
    const int need = 2 + 3 * same_store_count();
    if (detail) draw_one(sf, rest);
    else if (!wide && have && rest.h - need >= 16) {
        draw_list(sf, tui_rect_make(rest.x, rest.y, rest.w, need));
        (void)same_store_get(selected, &shown);     /* the list went through them all */
        draw_one(sf, tui_rect_make(rest.x, rest.y + need, rest.w, rest.h - need));
    } else draw_list(sf, rest);
}
static void open(void) { if (detail || same_store_count()) detail = !detail; }
bool fm_same_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_UP) { move(-1); return true; }
    if (k == LS_TK_DOWN) { move(1); return true; }
    if (k == LS_TK_ENTER) { open(); return true; }
    if (k == LS_TK_ESC && detail) { detail = false; return true; }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { const int ch0 = tuned(); wx_channel_set(NULL, ch0 < 0 ? 0 : (ch0 + (k == LS_TK_LEFT ? 6 : 1)) % 7); return true; }
    if (k != LS_TK_CHAR) return false;
    if (ch == 'a' || ch == 'A') { open(); return true; }
    if (ch == 'v' || ch == 'V') { wx_speaker_set(NULL, (fm_bcast_wx_audio() + 1) % 3); return true; }
    if ((ch == 'f' || ch == 'F') && !FM.lr_iq_active) { wx_find(NULL); return true; }
    return false;
}
bool fm_same_touch(int col, int row)
{
    if (ls_tui_is_square()) return sq_touch(col, row);
    if (ls_btn_in_bar(buttons, LS_BTN_SLOT_WATERFALL, col, row)) {
        const int slot = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
        if (slot == 0 && !FM.lr_iq_active) wx_find(NULL);
        else if (slot == 1) wx_speaker_set(NULL, (fm_bcast_wx_audio() + 1) % 3);
        else if (slot == 2) open();
        return true;
    }
    if (tui_rect_contains(masts, col, row) && masts.w >= 35) {
        const int cw = masts.w / 7, i = (col - masts.x - (masts.w - cw * 7) / 2) / cw;
        if (i >= 0 && i < 7) wx_channel_set(NULL, i);
        return true;
    }
    if (!detail && tui_rect_contains(list, col, row)) {
        const int i = start + (row - list.y) / 3;
        if (i >= 0 && i < same_store_count()) { if (i == selected) detail = true; else selected = i; }
        return true;
    }
    return false;
}
