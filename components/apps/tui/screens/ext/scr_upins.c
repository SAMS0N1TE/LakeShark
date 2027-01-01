/* PINS: the user pin map. Which header GPIO each add-on role is on (an I2C
   bus, a UART, an extra radio's SPI lines, buttons, LEDs, a buzzer, PWM,
   ADC), for apps that ask by role (lap_pin_get). Edits a staged copy; SAVE
   checks it and writes /sdcard/lakeshark/pins.txt, and apps see it at once.
   TEST works the selected role's pin for real: drives an output, traces an
   input, reads the ADC, scans an I2C bus. Nothing here moves on its own.
   On boards with runtime wiring (the Nano) the board's own add-on wiring
   (scr_pins.c) is the second page, W. */
#include "../../ls_tui_screen.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_options.h"
#include "../../ls_lap_pins.h"
#include "../../../../app-sdk/include/lakeshark_app.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"
#include "ls_board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_attr.h"
#include "../../ls_calls.h"

#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
#define WIRING 1
#include "ls_pins.h"
extern const ls_tui_screen_t ls_scr_pins;
#else
#define WIRING 0
#endif

static ls_upin_map_t s_stage;
static int s_sel;
static int __attribute__((unused)) s_page;
static char s_typed[4];
static char s_msg[96];
static uint8_t s_msg_attr;
static tui_rect __attribute__((unused)) s_tabs;
static int __attribute__((unused)) s_tab_x;     /* a square face: where the second tab begins */
static tui_rect s_cards, s_minus, s_plus;
/* what was drawn where, for taps: the role cards and the header's pins */
static struct { int16_t y, h; int8_t role; } s_card[4];
static int s_ncard;
static struct { int16_t x, y, w, h; int8_t g; } s_pin[LS_UPIN_GPIO_MAX + 1];
static int s_npin;
/* the live test: the pin under test, what it read, newest last */
static int s_test_g = -1, s_test_out = -1, s_pad = -1, s_pull = 1;
static uint64_t s_hist;
static int s_nhist, s_mv, s_mv_lo, s_mv_hi;
static int64_t s_next_us;
static uint8_t s_found[16];
static int s_nfound;
static bool s_blink;
/* WATCH: every pin the board leaves free, read at once. A bit a sample,
   newest last: was it seen high, was it seen low; both is a line at work. */
static bool s_watch;
EXT_RAM_BSS_ATTR static struct { uint64_t hi, lo; uint32_t edges; int64_t us; uint8_t v; } s_w[LS_UPIN_GPIO_MAX + 1];
static int s_moved = -1;
static int64_t s_watch_next;

enum { G_I2C, G_UART, G_SPI, G_BTN, G_OUT, G_PWM, G_ADC };
static int group_of(int r)
{
    if (r <= LS_UP_I2C_SCL) return G_I2C;
    if (r <= LS_UP_UART_TX) return G_UART;
    if (r <= LS_UP_SPI_RST) return G_SPI;
    if (r <= LS_UP_BTN4) return G_BTN;
    if (r <= LS_UP_LED2) return G_OUT;
    if (r <= LS_UP_PWM2) return G_PWM;
    return G_ADC;
}
static const char *const GROUP[] = { "I2C", "UART", "SPI", "BTN", "OUT", "PWM", "ADC" };
static const uint8_t GHUE[] = { TUI_CYAN, TUI_YELLOW, TUI_GREEN, TUI_MAGENTA, TUI_RED, TUI_BLUE, TUI_WHITE };
static uint8_t hue_of(int r) { return GHUE[group_of(r)] | TUI_BRIGHT; }

static void say(const char *text, uint8_t hue)
{
    snprintf(s_msg, sizeof(s_msg), "%s", text);
    s_msg_attr = ls_ink_hue(TUI_ATTR(hue, TUI_BLACK));
}

static int owner_of(int g)
{
    for (int r = 0; r < LS_UPIN_ROLES; r++) if (s_stage.g[r] == g) return r;
    return -1;
}

static bool dirty(void) { return memcmp(&s_stage, ls_upin_live(), sizeof(s_stage)) != 0; }

static void test_stop(void)
{
    if (s_test_g >= 0) ls_upin_test_end();
    if (s_watch) ls_upin_test_end();
    s_watch = s_blink = false;
    s_test_g = -1;
    s_test_out = -1;
    s_pad = -1;
    s_nhist = 0;
    s_hist = 0;
}

static void enter(void)
{
    s_stage = *ls_upin_live();
    s_typed[0] = 0;
    const char *e = ls_upin_errors();
    if (e[0]) {
        char t[96];
        /* "line 8: btn2 GPIO36: boot strap, blocks flashing" fits the compact
           status row; a "pins.txt left out:" prefix pushed the reason off it */
        snprintf(t, sizeof(t), "%.*s", (int)strcspn(e, "\n"), e);
        say(t, TUI_RED | TUI_BRIGHT);
    } else if (ls_tui_is_square()) {
        s_msg[0] = 0;
    } else {
        char t[48];
        int n = 0;
        for (int r = 0; r < LS_UPIN_ROLES; r++) n += s_stage.g[r] >= 0;
        snprintf(t, sizeof(t), "%d of %d roles have a pin", n, (int)LS_UPIN_ROLES);
        say(t, n ? TUI_GREEN | TUI_BRIGHT : LS_DIM_FG);
    }
#if WIRING
    if (s_page && ls_scr_pins.enter) ls_scr_pins.enter();
#endif
}

static void leave(void) { test_stop(); }

/* The next pin the role may have, in `dir`, wrapping through none. */
static void step(int dir)
{
    test_stop();
    char why[8];
    int g = s_stage.g[s_sel];
    for (int tries = 0; tries < LS_UPIN_GPIO_MAX + 3; tries++) {
        g += dir;
        if (g > LS_UPIN_GPIO_MAX) g = LS_UPIN_NONE;
        if (g < LS_UPIN_NONE) g = LS_UPIN_GPIO_MAX;
        if (g == LS_UPIN_NONE || ls_upin_check(&s_stage, s_sel, g, why, sizeof(why))) break;
    }
    s_stage.g[s_sel] = (int8_t)g;
}

static void commit_typed(void)
{
    if (!s_typed[0]) return;
    const int g = atoi(s_typed);
    s_typed[0] = 0;
    if (g > LS_UPIN_GPIO_MAX) { say("GPIO 0-54.", TUI_RED | TUI_BRIGHT); return; }
    test_stop();
    s_stage.g[s_sel] = (int8_t)g;
}

static void save(void)
{
    char why[64], t[96];
    commit_typed();
    if (!dirty()) { say("Nothing changed.", LS_DIM_FG); return; }
    if (!ls_upin_save(&s_stage, why, sizeof(why))) {
        snprintf(t, sizeof(t), "Not saved: %s", why);
        say(t, TUI_RED | TUI_BRIGHT);
        return;
    }
    say("Saved to /sdcard/lakeshark/pins.txt: apps use it now.", TUI_GREEN | TUI_BRIGHT);
}

/* -------------------------------------------------------------- the test */

static void test_start(void)
{
    commit_typed();
    char why[64], t[96];
    const int g = s_stage.g[s_sel];
    if (g < 0) { say("Map a pin to this role first.", TUI_YELLOW | TUI_BRIGHT); return; }
    if (!ls_upin_check(&s_stage, s_sel, g, why, sizeof(why))) {
        snprintf(t, sizeof(t), "Cannot test: %s", why);
        say(t, TUI_RED | TUI_BRIGHT);
        return;
    }
    test_stop();
    s_test_g = g;
    s_mv_lo = 1 << 30; s_mv_hi = -1;
    s_next_us = 0;
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    int rc = 0;
    if (k == LS_UPK_OUT || k == LS_UPK_TX || k == LS_UPK_PWM) {
        rc = s_pad = ls_upin_test_level(g, 0, 0);
        s_test_out = 0;
        say("Driving the pin.", TUI_GREEN | TUI_BRIGHT);
    } else if (k == LS_UPK_SDA || k == LS_UPK_SCL) {
        const int sda = s_stage.g[LS_UP_I2C_SDA], scl = s_stage.g[LS_UP_I2C_SCL];
        if (sda < 0 || scl < 0) { s_test_g = -1; say("Map both i2c2.sda and i2c2.scl to scan.", TUI_YELLOW | TUI_BRIGHT); return; }
        rc = s_nfound = ls_upin_test_i2c_scan(sda, scl, s_found, (int)sizeof(s_found));
        say("Scanned the bus.", TUI_CYAN | TUI_BRIGHT);
    } else if (k == LS_UPK_ADC && ls_upin_test_adc(g) == LAP_PIN_ENOTSUP) {
        s_test_g = -1;
        say("This image has no ADC driver (no room): adc roles can be mapped, not read.", TUI_YELLOW | TUI_BRIGHT);
        return;
    } else
        say(k == LS_UPK_ADC ? "Reading the ADC." : "Reading the pin.",
            TUI_GREEN | TUI_BRIGHT);
    if (rc < 0) {
        s_test_g = -1;
        snprintf(t, sizeof(t), "Test refused (%s).", rc == LAP_PIN_EBUSY ? "an app holds the pins" : "the pin said no");
        say(t, TUI_RED | TUI_BRIGHT);
    }
}

static void test_space(void)
{
    if (s_test_g < 0) return;
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    if (s_test_out >= 0) {
        s_test_out = !s_test_out;
        s_pad = ls_upin_test_level(s_test_g, s_test_out, 0);
    } else if (k == LS_UPK_SDA || k == LS_UPK_SCL) {
        s_nfound = ls_upin_test_i2c_scan(s_stage.g[LS_UP_I2C_SDA], s_stage.g[LS_UP_I2C_SCL], s_found, (int)sizeof(s_found));
    } else if (k != LS_UPK_ADC) {
        s_pull = (s_pull + 1) % 3;
        s_nhist = 0;
    }
}

/* Every free pin with its pull-up on, 16 quick looks each 50 ms: a wire
   touched to ground, a button, a line with data on it all show themselves,
   and the pin they are on says so. Never an output, never a pin the board
   keeps. */
static void watch_start(void)
{
    test_stop();
    memset(s_w, 0, sizeof(s_w));
    s_moved = -1;
    s_watch_next = 0;
    s_watch = true;
}

static void watch_sample(void)
{
    const int64_t now = esp_timer_get_time();
    if (!s_watch || now < s_watch_next) return;
    s_watch_next = now + 50000;
    int8_t pins[LS_UPIN_GPIO_MAX + 1];
    const int n = ls_upin_header_pins(pins, (int)sizeof(pins));
    for (int i = 0; i < n; i++) {
        const int g = pins[i];
        if (ls_upin_blocked(g, LS_UP_BTN1)) continue;
        bool hi = false, lo = false;
        const bool first = !(s_w[g].hi | s_w[g].lo);
        for (int k = 0; k < 16; k++) {
            const int v = ls_upin_test_level(g, -1, LAP_PIN_PULLUP);
            if (v < 0) {
                test_stop();
                say(v == LAP_PIN_EBUSY ? "An app holds the pins." : "The pins said no.", TUI_RED | TUI_BRIGHT);
                return;
            }
            if (!first || k) if (v != s_w[g].v) { s_w[g].edges++; s_w[g].us = now; s_moved = g; }
            s_w[g].v = (uint8_t)v;
            if (v) hi = true; else lo = true;
        }
        s_w[g].hi = s_w[g].hi << 1 | hi;
        s_w[g].lo = s_w[g].lo << 1 | lo;
    }
}

/* One reading every 50 ms while it is on: the trace is what the pin did. */
static void test_sample(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_blink && s_test_out >= 0 && now >= s_next_us) {
        s_next_us = now + 500000;
        s_test_out = !s_test_out;
        s_pad = ls_upin_test_level(s_test_g, s_test_out, 0);
    }
    if (s_test_g < 0 || s_test_out >= 0) return;
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    if (k == LS_UPK_SDA || k == LS_UPK_SCL) return;
    if (now < s_next_us) return;
    s_next_us = now + 50000;
    if (k == LS_UPK_ADC) {
        const int mv = ls_upin_test_adc(s_test_g);
        if (mv < 0) return;
        s_mv = mv;
        if (mv < s_mv_lo) s_mv_lo = mv;
        if (mv > s_mv_hi) s_mv_hi = mv;
        return;
    }
    static const int PULL[] = { LAP_PIN_INPUT, LAP_PIN_PULLUP, LAP_PIN_PULLDOWN };
    const int v = ls_upin_test_level(s_test_g, -1, PULL[s_pull]);
    if (v < 0) return;
    s_hist = s_hist << 1 | (uint64_t)(v & 1);
    if (s_nhist < 64) s_nhist++;
}

/* ------------------------------------------------------------- options -- */

static void opt_undo(const ls_opt_t *o) { (void)o; test_stop(); s_stage = *ls_upin_live(); say("Back to the card's map.", LS_DIM_FG); }
static void opt_clear(const ls_opt_t *o) { (void)o; test_stop(); ls_upin_clear(&s_stage); say(LS_KEYS("Every role unmapped: S to save.", "Every role unmapped: SAVE keeps it."), TUI_YELLOW | TUI_BRIGHT); }
static void opt_reload(const ls_opt_t *o) { (void)o; test_stop(); ls_upin_load(); enter(); }
static int pull_get(const ls_opt_t *o) { (void)o; return s_pull; }
static void pull_set(const ls_opt_t *o, int v) { (void)o; s_pull = v; s_nhist = 0; }
static void opt_release(const ls_opt_t *o) { (void)o; test_stop(); say("Test pins put back.", LS_DIM_FG); }
static const char *const PULLS[] = { "NONE", "UP", "DOWN" };
static const ls_opt_t OPT_TEST[] = {
    { .label = "INPUT PULL", .kind = LS_OPT_CYCLE, .names = PULLS, .n = 3, .get = pull_get, .set = pull_set, .step = 1 },
    { .label = "PUT PINS BACK", .kind = LS_OPT_ACTION, .act = opt_release },
};
static const ls_opt_ctx_t CTX_TEST = { .name = "PIN SETUP", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TEST) };
static const ls_opt_t OPT_ROOT[] = {
    { .label = "PIN SETUP", .kind = LS_OPT_MENU, .sub = &CTX_TEST },
    { .label = "UNDO EDITS", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = opt_undo },
    { .label = "RELOAD CARD", .kind = LS_OPT_ACTION, .act = opt_reload },
    { .label = "CLEAR ALL", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = opt_clear },
};
static const ls_opt_ctx_t CTX = { .name = "PINS", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ROOT),
                                  .tag = "MAP", .menu_arrows = true };

static ls_btn_t s_btn[4];
static void buttons(void)
{
    s_btn[0] = (ls_btn_t){ .label = "WATCH", .value = s_watch ? "STOP" : "ALL PINS", .key = 'v', .on = s_watch };
    s_btn[1] = (ls_btn_t){ .label = "SAVE", .value = dirty() ? "CHANGED" : "ON CARD", .key = 's', .on = dirty() };
    s_btn[2] = (ls_btn_t){ .label = "TEST", .value = s_test_g >= 0 ? "STOP" : "THIS PIN", .key = 't', .on = s_test_g >= 0 };
    s_btn[3] = ls_opt_button(&CTX);
}

static bool activate(int i)
{
    switch (i) {
    case 0: if (s_watch) test_stop(); else watch_start(); return true;
    case 1: save(); return true;
    case 2: if (s_test_g >= 0) { test_stop(); say("Test stopped, pin put back.", LS_DIM_FG); } else test_start(); return true;
    case 3: ls_opt_open(&CTX); return true;
    default: return false;
    }
}

/* ------------------------------------------------------------- drawing -- */

static tui_rect panel(tui_surface *sf, tui_rect r, const char *title, uint8_t hue)
{
    ls_panel_box(sf, r, title, hue);
    return tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
}

static int first_of(int grp)
{
    for (int r = 0; r < LS_UPIN_ROLES; r++) if (group_of(r) == grp) return r;
    return 0;
}

/* One key per part, each with how many of its roles have a pin. The part
   the selected role is in is lit; tapping one opens its roles below. */
static const char PART_KEY[] = { 'i', 'u', 'p', 'k', 'l', 'm', 'a' };
static void draw_parts(tui_surface *sf, tui_rect r)
{
    ls_btn_t b[7];
    uint8_t hues[7];
    static char val[7][6];
    const int cur = group_of(s_sel);
    for (int p = 0; p < 7; p++) {
        int n = 0, m = 0;
        for (int i = 0; i < LS_UPIN_ROLES; i++)
            if (group_of(i) == p) { n++; m += s_stage.g[i] >= 0; }
        snprintf(val[p], sizeof(val[p]), "%d/%d", m, n);
        b[p] = (ls_btn_t){ GROUP[p], val[p], PART_KEY[p], p == cur, false, false };
        hues[p] = GHUE[p];
    }
    ls_btn_bar_grid_slot(sf, r, b, 7, -1, LS_BTN_SLOT_QUICK, 1, hues);
}

/* What the role is for, under its name. */
static const char *const BRIEF[] = {
    [LS_UPK_SDA] = "bus 2, data", [LS_UPK_SCL] = "bus 2, clock", [LS_UPK_RX] = "serial in", [LS_UPK_TX] = "serial out",
    [LS_UPK_OUT] = "output", [LS_UPK_IN] = "to ground", [LS_UPK_PWM] = "servo, dim", [LS_UPK_ADC] = "0-3.3 V in",
};
static const char *const KIND[] = {
    [LS_UPK_SDA] = "I2C bus 2, data", [LS_UPK_SCL] = "I2C bus 2, clock",
    [LS_UPK_RX] = "serial in (their TX)", [LS_UPK_TX] = "serial out (their RX)",
    [LS_UPK_OUT] = "output", [LS_UPK_IN] = "input, to ground",
    [LS_UPK_PWM] = "PWM, servo or dimmer", [LS_UPK_ADC] = "analog in, 0-3.3 V",
};

/* The selected part's roles as cards a thumb can hit: name, what it is
   for, whether its pin is good; the pin in a filled chip on the right
   with - and + keys either side of the selected one. */
static ls_slide_pick_t s_slide;
static void draw_cards(tui_surface *sf, tui_rect r)
{
    const int grp = group_of(s_sel), first = first_of(grp);
    int n = 0;
    while (first + n < LS_UPIN_ROLES && group_of(first + n) == grp) n++;
    int ch = n ? r.h / n : 1;
    if (ch > 3) ch = 3;
    if (ch < 1) ch = 1;
    int top = 0, at = s_sel - first;
    if (ch < 3 && n * ch <= r.h && ls_slide_view(&s_slide, tui_rect_make(r.x, r.y, r.w, n * ch), ch, &top, n, n, &at) && first + at != s_sel) {
        commit_typed();
        test_stop();
        s_sel = first + at;
    }
    s_ncard = 0;
    s_minus = s_plus = tui_rect_make(0, 0, 0, 0);
    const bool full_keys = !ls_tui_compact() && r.w >= 40;
    const int kw = full_keys ? 8 : 5, vw = 6, keys_w = kw + 1 + vw + 1 + kw;
    const int kx = r.x + r.w - keys_w - 1;
    for (int k = 0; k < n; k++) {
        const int i = first + k, y = r.y + k * ch;
        if (y + ch > r.y + r.h) break;
        s_card[s_ncard].y = (int16_t)y; s_card[s_ncard].h = (int16_t)ch; s_card[s_ncard].role = (int8_t)i;
        s_ncard++;
        const bool sel = i == s_sel;
        const uint8_t hue = hue_of(i), bg = sel ? TUI_BLUE : TUI_BLACK;
        if (sel) tui_fill(sf, tui_rect_make(r.x, y, r.w, ch), ' ', TUI_ATTR(TUI_WHITE, bg));
        const int g = s_stage.g[i];
        char why[64], st[72], v[8];
        const bool bad = g >= 0 && !ls_upin_check(&s_stage, i, g, why, sizeof(why));
        const bool changed = g != ls_upin_live()->g[i];
        uint8_t sa;
        if (g < 0) { snprintf(st, sizeof(st), "not mapped"); sa = TUI_YELLOW; }
        else if (bad) { snprintf(st, sizeof(st), "%s", why); sa = TUI_RED | TUI_BRIGHT; }
        else if (sel && s_test_g >= 0) { snprintf(st, sizeof(st), "~ under test"); sa = TUI_GREEN | TUI_BRIGHT; }
        else {
            snprintf(st, sizeof(st), "GPIO%d%s%s", g, ls_upin_ldo4(g) ? " LDO4 3.3V" : " ok",
                     changed ? "  * not saved" : "");
            sa = changed ? TUI_YELLOW | TUI_BRIGHT : TUI_GREEN;
        }
        if (sel) sa = (sa & 7) == TUI_YELLOW ? TUI_YELLOW | TUI_BRIGHT : TUI_WHITE | TUI_BRIGHT;   /* on the blue band */
        const tui_rect text = tui_rect_make(r.x, y, kx - r.x - 1, ch);
        const int mid = y + (ch >= 3 ? ch - 2 : ch - 1) / 2;
        tui_put_str(sf, text, r.x + 1, y, sel ? ">" : " ", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg));
        tui_put_str(sf, text, r.x + 3, y, ls_upin_name(i), TUI_ATTR(sel ? TUI_WHITE | TUI_BRIGHT : hue, bg));
        if (ch >= 3) tui_put_str(sf, text, r.x + 3, y + 1, ls_fit(text.w - 3, KIND[ls_upin_kind(i)], BRIEF[ls_upin_kind(i)]), TUI_ATTR(sel ? TUI_WHITE : LS_DIM_FG, bg));
        tui_put_str(sf, text, ch >= 2 ? r.x + 3 : r.x + 13, ch >= 2 ? y + ch - 1 : y, st, ls_ink_hue(TUI_ATTR(sa, bg)));
        /* the pin, in a chip the role's colour; red when it cannot be */
        if (sel && s_typed[0]) snprintf(v, sizeof(v), "%s_", s_typed);
        else if (g < 0) snprintf(v, sizeof(v), "--");
        else snprintf(v, sizeof(v), "%d", g);
        const uint8_t chip = bad ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED)
                           : g < 0 ? TUI_ATTR(TUI_WHITE, LS_FAINT_FG)
                           : sel ? TUI_ATTR(TUI_BLACK, hue)
                           : TUI_ATTR((hue & 7) == TUI_WHITE ? TUI_BLACK : TUI_WHITE | TUI_BRIGHT, hue & 7);
        const int kh = ch >= 3 ? ch - 1 : ch;   /* a row between cards' chips */
        const tui_rect vr = tui_rect_make(kx + kw + 1, y, vw, kh);
        tui_fill(sf, vr, ' ', chip);
        tui_put_str(sf, vr, vr.x + (vw - (int)strlen(v)) / 2, mid, v, chip);
        if (!sel) continue;
        const int step_h = full_keys ? ch : kh;
        s_minus = tui_rect_make(kx, y, kw, step_h);
        s_plus = tui_rect_make(vr.x + vw + 1, y, kw, step_h);
        const uint8_t key = ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_WHITE));
        tui_fill(sf, s_minus, ' ', key);
        tui_fill(sf, s_plus, ' ', key);
        tui_put_str(sf, s_minus, kx + (kw - 1) / 2, mid, "-", key);
        tui_put_str(sf, s_plus, s_plus.x + (kw - 1) / 2, mid, "+", key);
    }
}

/* The board's header as it sits on the board: each connector a housing,
   each pin a pad with a lead to its GPIO number and what is on it. A
   mapped pin wears its role's chip in the role's colour, a pin the board
   keeps wears a red chip with the reason, a free one says so. The
   selected role's pin is marked, the pin under test has a live lead. */
/* A pin's last seconds along its row: '-' high, '_' low, '|' where it
   changed, 'X' while it was both. */
static void draw_trace(tui_surface *sf, tui_rect cell, int x, int y, int w, int g)
{
    if (w > 64) { x += w - 64; w = 64; }
    for (int i = 0; i < w; i++) {
        const int age = w - 1 - i;
        const bool h = s_w[g].hi >> age & 1, l = s_w[g].lo >> age & 1;
        if (!h && !l) continue;
        const bool ph = age < 63 ? s_w[g].hi >> (age + 1) & 1 : h, pl = age < 63 ? s_w[g].lo >> (age + 1) & 1 : l;
        const bool turn = !(h && l) && (ph || pl) && (h != ph || l != pl) && !(ph && pl);
        tui_put_char(sf, cell, x + i, y, h && l ? 'X' : turn ? '|' : h ? '-' : '_',
                     ls_ink_hue(TUI_ATTR(h && l ? TUI_MAGENTA | TUI_BRIGHT : turn ? TUI_WHITE | TUI_BRIGHT : h ? TUI_GREEN : TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
    }
}

static void draw_header(tui_surface *sf, tui_rect r)
{
    int8_t pins[LS_UPIN_GPIO_MAX + 1];
    const int n = ls_upin_header_pins(pins, (int)sizeof(pins));
    int parts = 0;
    for (int i = 0; i < n; i++) parts += ls_upin_header_part(i) != NULL;
    int per = 2, cols = 1, body = parts ? 2 : 0;
    if (n * 2 + parts * body > r.h) per = 1;
    if (n + parts * body > r.h) { body = 0; cols = (n + r.h - 1) / (r.h > 0 ? r.h : 1); }
    if (cols < 1) cols = 1;
    const int cw = r.w / cols, rows = (n + cols - 1) / cols;
    const int sel_pin = s_stage.g[s_sel];
    s_npin = 0;
    int y = r.y, col = 0, in_col = 0;
    const uint8_t housing = TUI_ATTR(LS_DIM_FG, TUI_BLACK);
    for (int i = 0; i < n; i++) {
        const char *part = body ? ls_upin_header_part(i) : NULL;
        if (part) {
            if (i) { tui_put_str(sf, r, r.x + 2, y++, "'----'", housing); }
            const uint8_t cap = ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT));
            char t[40];
            snprintf(t, sizeof(t), " %s ", part);
            tui_put_str(sf, r, r.x + 1, y++, t, cap);
        }
        if (!body && in_col == rows) { col++; in_col = 0; y = r.y; }
        if (y >= r.y + r.h) break;
        const int g = pins[i], x = r.x + col * cw, who = owner_of(g);
        const char *own = ls_upin_blocked(g, LS_UP_LED1) && ls_upin_blocked(g, LS_UP_I2C_SDA)
                        ? ls_upin_blocked(g, LS_UP_LED1) : NULL;
        const bool mine = g == sel_pin, live = g == s_test_g;
        const tui_rect cell = tui_rect_make(x, y, cw, per);
        s_pin[s_npin].x = (int16_t)x; s_pin[s_npin].y = (int16_t)y;
        s_pin[s_npin].w = (int16_t)cw; s_pin[s_npin].h = (int16_t)per; s_pin[s_npin].g = (int8_t)g;
        s_npin++;
        const uint8_t pad = who >= 0 ? TUI_ATTR(hue_of(who), TUI_BLACK)
                          : own ? TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
        char t[16];
        int cx = x;
        if (body) {
            tui_put_str(sf, cell, cx, y, mine ? ">" : " ", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            tui_put_str(sf, cell, cx + 2, y, "|", housing);
            tui_put_str(sf, cell, cx + 3, y, own ? "><" : "()", pad);
            tui_put_str(sf, cell, cx + 6, y, "|", housing);
            if (per == 2) { tui_put_str(sf, cell, cx + 2, y + 1, "|", housing); tui_put_str(sf, cell, cx + 6, y + 1, "|", housing); }
            tui_put_str(sf, cell, cx + 7, y, live ? "~~~" : who >= 0 ? "---" : " . ",
                        live ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : who >= 0 ? pad : LS_ATTR_FAINT);
            cx += 10;
        } else {
            tui_put_str(sf, cell, cx, y, mine ? ">" : " ", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            tui_put_str(sf, cell, cx + 1, y, own ? "><" : "()", pad);
            cx += 3;
        }
        snprintf(t, sizeof(t), "%2d", g);
        tui_put_str(sf, cell, cx, y, t, TUI_ATTR(mine ? TUI_WHITE | TUI_BRIGHT : TUI_WHITE, TUI_BLACK));
        cx += 3;
        if (who >= 0) {
            const uint8_t chip = mine ? TUI_ATTR(TUI_BLACK, hue_of(who))
                               : TUI_ATTR((hue_of(who) & 7) == TUI_WHITE ? TUI_BLACK : TUI_WHITE | TUI_BRIGHT, hue_of(who) & 7);
            snprintf(t, sizeof(t), " %s ", ls_upin_name(who));
            tui_put_str(sf, cell, cx, y, t, chip);
            if (body) tui_put_str(sf, cell, cx + (int)strlen(t) + 1, y, GROUP[group_of(who)], TUI_ATTR(hue_of(who), TUI_BLACK));
        } else if (own) {
            /* "boot strap, blocks flashing": the chip says what, the rest why */
            size_t head = strcspn(own, ",:");
            if ((int)head + 2 > x + cw - cx) {       /* a narrow cell keeps a whole word */
                if (!strncmp(own, "keyboard", 8)) { own = "keys"; head = 4; }
                else head = strcspn(own, " ,:");
            }
            snprintf(t, sizeof(t), " %.*s ", (int)(head < 12 ? head : 12), own);
            tui_put_str(sf, cell, cx, y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
            if (body && own[head]) tui_put_str(sf, cell, cx + (int)strlen(t) + 1, y, own + head + 2, TUI_ATTR(TUI_RED, TUI_BLACK));
        } else if (!s_watch)
            tui_put_str(sf, cell, cx, y, "free", LS_ATTR_DIM);
        if (s_watch && !ls_upin_blocked(g, LS_UP_BTN1)) {
            const bool now = g == s_moved && esp_timer_get_time() - s_w[g].us < 1500000;
            if (now) { snprintf(t, sizeof(t), "%2d", g); tui_put_str(sf, cell, cx - 3, y, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)); }
            const int tx = cx + (who >= 0 ? (int)strlen(ls_upin_name(who)) + 3 : 0), tw = x + cw - tx - 7;
            if (tw > 4) draw_trace(sf, cell, tx, y, tw, g);
            snprintf(t, sizeof(t), s_w[g].edges < 100000 ? "%5u" : "%4uk", (unsigned)(s_w[g].edges < 100000 ? s_w[g].edges : s_w[g].edges / 1000));
            tui_put_str(sf, cell, x + cw - 6, y, t, s_w[g].edges ? ls_ink_hue(TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_FAINT);
        }
        y += per;
        in_col++;
    }
    if (body && y < r.y + r.h) tui_put_str(sf, r, r.x + 2, y++, "'----'", housing);
}

/* What usually answers at an I2C address, for a scan. */
static const char *i2c_name(int a)
{
    static const struct { uint8_t a; const char *n; } T[] = {
        { 0x0D, "QMC5883 compass" }, { 0x1E, "HMC5883 compass" }, { 0x20, "PCF8574 / MCP23017 pins" }, { 0x23, "BH1750 light" },
        { 0x27, "LCD backpack" }, { 0x29, "VL53L0X distance" }, { 0x38, "AHT20 humidity" }, { 0x39, "TSL2561 / APDS9960 light" },
        { 0x3C, "SSD1306 OLED" }, { 0x3D, "SSD1306 OLED" }, { 0x40, "INA219 current / HTU21" }, { 0x44, "SHT3x humidity" },
        { 0x48, "ADS1115 ADC / TMP102" }, { 0x50, "EEPROM" }, { 0x53, "ADXL345 motion" }, { 0x57, "MAX30102 pulse / EEPROM" },
        { 0x58, "SGP30 air" }, { 0x5A, "MLX90614 heat / CCS811" }, { 0x60, "Si5351 clock / ATECC" }, { 0x62, "SCD41 CO2" },
        { 0x68, "MPU6050 motion / DS3231 clock" }, { 0x69, "MPU6050 motion" }, { 0x6A, "LSM6DS motion" }, { 0x70, "TCA9548 switch" },
        { 0x76, "BME280 weather" }, { 0x77, "BME280 / BMP weather" } };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) if (T[i].a == a) return T[i].n;
    return "";
}

/* The keys a running test has, along the bottom of its panel. */
static const char *const TEST_OUT[] = { "HIGH", "LOW", "BLINK" };
static int test_keys(void)
{
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    return s_test_g < 0 || k == LS_UPK_ADC ? 0 : s_test_out >= 0 ? 3 : k == LS_UPK_SDA || k == LS_UPK_SCL ? 1 : 3;
}
static void test_key(int i)
{
    if (i < 0 || i >= test_keys()) return;
    if (s_test_out >= 0) {
        s_blink = i == 2;
        s_next_us = 0;
        if (!s_blink) s_pad = ls_upin_test_level(s_test_g, s_test_out = i == 0, 0);
    } else if (test_keys() == 1) test_space();
    else { s_pull = i; s_nhist = 0; }
}

/* WATCH's panel: the pin that moved last, big. */
static void draw_watch(tui_surface *sf, tui_rect r)
{
    char t[48];
    if (s_moved < 0) {
        tui_put_str(sf, r, r.x + 1, r.y, "nothing has moved", LS_ATTR_DIM);
        return;
    }
    const int64_t ago = esp_timer_get_time() - s_w[s_moved].us;
    const uint8_t hue = ago < 1500000 ? TUI_YELLOW : TUI_WHITE;
    int x = r.x + 2;
    snprintf(t, sizeof(t), "GPIO %d", s_moved);
    if (r.h >= 3) x = ls_calls_big_text(sf, r, x, r.y, t, ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK))) + 2;
    else { tui_put_str(sf, r, x, r.y, t, ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK))); x += (int)strlen(t) + 2; }
    const bool both = (s_w[s_moved].hi & 15) && (s_w[s_moved].lo & 15);
    tui_put_str(sf, r, x, r.y, both ? "at work" : s_w[s_moved].v ? "HIGH" : "LOW, to ground", ls_ink_hue(TUI_ATTR(both ? TUI_MAGENTA | TUI_BRIGHT : s_w[s_moved].v ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
    if (ago < 1500000) snprintf(t, sizeof(t), "%s%u edges", r.x + r.w - x < 16 ? "" : "now, ", (unsigned)s_w[s_moved].edges);
    else snprintf(t, sizeof(t), "%d s ago, %u edges", (int)(ago / 1000000), (unsigned)s_w[s_moved].edges);
    if (r.h > 1) tui_put_str(sf, r, x, r.y + 1, t, LS_ATTR_DIM);
    const int who = owner_of(s_moved);
    if (r.h > 2) tui_put_str(sf, r, x, r.y + 2, who >= 0 ? ls_upin_name(who) : "no role", who >= 0 ? TUI_ATTR(hue_of(who), TUI_BLACK) : LS_ATTR_FAINT);
}

static void draw_test(tui_surface *sf, tui_rect r)
{
    if (s_watch) { draw_watch(sf, r); return; }
    const int nk = test_keys();
    if (nk && r.h >= 4) {
        const int kh = r.h >= 6 ? 3 : 2;
        const bool out = s_test_out >= 0;
        ls_btn_t b[3];
        uint8_t hues[3] = { TUI_GREEN, TUI_CYAN, TUI_YELLOW };
        for (int i = 0; i < nk; i++) {
            static const char *const PK[] = { "NO PULL", "PULL UP", "PULL DOWN" };
            b[i] = (ls_btn_t){ .label = nk == 1 ? "SCAN AGAIN" : out ? TEST_OUT[i] : PK[i],
                               .on = nk > 1 && (out ? (s_blink ? i == 2 : i == !s_test_out) : i == s_pull) };
        }
        ls_btn_bar_grid_slot(sf, tui_rect_make(r.x, r.y + r.h - kh, r.w, kh), b, nk, -1, LS_BTN_SLOT_WATERFALL, 1, hues);
        r.h -= kh;
    }
    char t[96], why[64];
    const int g = s_stage.g[s_sel];
    const uint8_t hue = hue_of(s_sel);
    int y = 0;
    /* What the selected role's pin is, and why not when it cannot be. */
    if (g < 0) snprintf(t, sizeof(t), "not mapped");
    else if (!ls_upin_check(&s_stage, s_sel, g, why, sizeof(why))) snprintf(t, sizeof(t), "%s", why);
    else snprintf(t, sizeof(t), "GPIO%d%s", g, ls_upin_ldo4(g) ? " (LDO 4, 3.3 V)" : "");
    ls_kv(sf, r, y++, ls_upin_name(s_sel), t,
          ls_ink_hue(TUI_ATTR(g < 0 ? LS_DIM_FG : strncmp(t, "GPIO", 4) ? TUI_RED | TUI_BRIGHT : hue, TUI_BLACK)));
    if (y >= r.h) return;
    if (s_test_g < 0) {
        /* the pins this role could be on */
        int8_t pins[LS_UPIN_GPIO_MAX + 1];
        const int np = ls_upin_header_pins(pins, (int)sizeof(pins));
        int n = 0;
        t[0] = 0;
        for (int i = 0; i < np && n < (int)sizeof(t) - 4; i++)
            if (pins[i] != g && owner_of(pins[i]) < 0 && !ls_upin_blocked(pins[i], s_sel)) n += snprintf(t + n, sizeof(t) - n, "%d ", pins[i]);
        ls_kv(sf, r, y, "COULD USE", n ? t : "no pin left", TUI_ATTR(n ? TUI_WHITE | TUI_BRIGHT : TUI_YELLOW, TUI_BLACK));
        return;
    }
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    const int x = r.x + 1, w = r.w - 2 > 64 ? 64 : r.w - 2;
    if (s_test_out >= 0) {
        ls_kv(sf, r, y++, "DRIVING", s_test_out ? "HIGH  3.3 V" : "LOW   0 V",
              ls_ink_hue(TUI_ATTR(s_test_out ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN, TUI_BLACK)));
        /* the pad read back: not what was asked for means something on the
           line is fighting it (a short, a part driving it) */
        snprintf(t, sizeof(t), "%s%s", s_pad < 0 ? "?" : s_pad ? "HIGH" : "LOW",
                 s_pad >= 0 && s_pad != s_test_out ? "  ! held by the line" : "");
        if (y < r.h) ls_kv(sf, r, y++, "PAD READS", t,
                           ls_ink_hue(TUI_ATTR(s_pad >= 0 && s_pad != s_test_out ? TUI_RED | TUI_BRIGHT
                                                : s_pad ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN, TUI_BLACK)));
    } else if (k == LS_UPK_SDA || k == LS_UPK_SCL) {
        int n = 0;
        n += snprintf(t, sizeof(t), s_nfound < 0 ? "scan failed" : s_nfound ? "" : "nothing answered");
        for (int i = 0; i < s_nfound && n < (int)sizeof(t) - 6; i++) n += snprintf(t + n, sizeof(t) - n, "%02X ", s_found[i]);
        ls_kv(sf, r, y++, "ANSWERED", t, ls_ink_hue(TUI_ATTR(s_nfound > 0 ? TUI_GREEN | TUI_BRIGHT : TUI_YELLOW, TUI_BLACK)));
        for (int i = 0; i < s_nfound && y < r.h; i++) {
            if (!i2c_name(s_found[i])[0]) continue;
            snprintf(t, sizeof(t), "%02X", s_found[i]);
            tui_put_str(sf, r, r.x + 1, r.y + y, t, ls_ink_hue(TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
            tui_put_str(sf, r, r.x + 5, r.y + y++, i2c_name(s_found[i]), TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
    } else if (k == LS_UPK_ADC) {
        snprintf(t, sizeof(t), "%4d mV  lo %d  hi %d", s_mv, s_mv_lo > s_mv_hi ? 0 : s_mv_lo, s_mv_hi < 0 ? 0 : s_mv_hi);
        ls_kv(sf, r, y++, "ADC", t, ls_ink_hue(TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)));
        if (y < r.h) ls_meter_ascii(sf, r, x, r.y + y, w, (float)s_mv / 3300.0f, TUI_GREEN | TUI_BRIGHT);
    } else {
        const bool hi = s_nhist && (s_hist & 1);
        snprintf(t, sizeof(t), "%s  pull %s", !s_nhist ? "..." : hi ? "HIGH" : "LOW", PULLS[s_pull]);
        ls_kv(sf, r, y++, "READS", t, ls_ink_hue(TUI_ATTR(hi ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
        /* The trace as a logic analyser draws it: the top rail while high,
           the bottom one while low, a riser where it changed. Newest right. */
        if (y + 1 < r.h) {
            const int n = s_nhist < w ? s_nhist : w;
            for (int i = 0; i < n; i++) {
                const int age = n - 1 - i;
                const int v = (int)((s_hist >> age) & 1), prev = age + 1 < s_nhist ? (int)((s_hist >> (age + 1)) & 1) : v;
                const int cx = x + w - n + i;
                const char *top = v != prev ? "|" : v ? "_" : " ", *bot = v != prev ? "|" : v ? " " : "_";
                tui_put_str(sf, r, cx, r.y + y, top, ls_ink_hue(TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
                tui_put_str(sf, r, cx, r.y + y + 1, bot, ls_ink_hue(TUI_ATTR(TUI_CYAN, TUI_BLACK)));
            }
        }
    }
}

static void draw_roles(tui_surface *sf, tui_rect area)
{
    buttons();
    const int nb = ls_opt_count(&CTX) ? 4 : 3;
    const int bar_h = ls_btn_raised_height(area, nb);
    tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    tui_rect msg = tui_rect_make(area.x, bar.y - 1, area.w, 1);
    tui_rect body = tui_rect_make(area.x, area.y, area.w, area.h - bar_h - 1);
    const bool desk = ls_tui_compact();
    if (desk) {
        tui_fill(sf, area, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        bar = tui_rect_make(area.x, area.y, area.w, 1);
        body = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 1);
        ls_tui_status_set(s_msg[0] ? s_msg : "Add-on roles by header pin; SAVE writes pins.txt", NULL);
    }
    test_sample();
    watch_sample();
    /* Portrait: roles, the header drawing, the test, top to bottom.
       Landscape: roles over the test on the left, the header on the right. */
    const bool wide = body.w >= 90;
    tui_rect left = body, right = body;
    if (!desk) {
        draw_parts(sf,tui_rect_make(body.x,body.y,body.w,4));
        body.y += 4; body.h -= 4;
        left = right = body;
    }
    if (wide) {
        left.w = body.w * 46 / 100;
        right.x += left.w; right.w -= left.w;
    }
    int in_part = 0;
    for (int i = 0; i < LS_UPIN_ROLES; i++) in_part += group_of(i) == group_of(s_sel);
    const int parts_h = desk ? 4 : 0;
    const int all = wide ? 18 : 20, needed = 3 + parts_h + in_part * 3;
    const int want = needed < all ? needed : all;   /* the parts, and a card a role */
    const int roles_h = left.h < want + 6 ? left.h - 6 : want;
    const tui_rect roles = tui_rect_make(left.x, left.y, left.w, roles_h);
    const tui_rect in = panel(sf, roles, "01 / ROLES", TUI_CYAN | TUI_BRIGHT);
    if (parts_h) draw_parts(sf, tui_rect_make(in.x, in.y, in.w, parts_h));
    s_cards = tui_rect_make(in.x, in.y + parts_h + 1, in.w, in.h - parts_h - 1);
    draw_cards(sf, s_cards);
    tui_rect test, map;
    if (wide) {
        test = tui_rect_make(left.x, roles.y + roles.h, left.w, left.h - roles.h);
        map = right;
    } else {
        const int test_h = body.h - roles_h >= 30 ? 9 : 6;
        test = tui_rect_make(body.x, body.y + body.h - test_h, body.w, test_h);
        map = tui_rect_make(body.x, roles.y + roles.h, body.w, test.y - roles.y - roles.h);
    }
    draw_header(sf, panel(sf, map, "02 / HEADER", TUI_BLUE | TUI_BRIGHT));
    draw_test(sf, panel(sf, test, s_watch ? "03 / LAST TO MOVE" : "03 / LIVE TEST", TUI_GREEN | TUI_BRIGHT));
    if (!desk) {
        tui_fill(sf, msg, ' ', LS_ATTR_DIM);
        ls_safe_line(sf, msg, msg.y, s_msg, s_msg_attr ? s_msg_attr : LS_ATTR_DIM);
    }
    ls_btn_bar_raised_row(sf, bar, s_btn, nb, -1);
}

/* ------------------------------------------------------ a square face -- */

/* The parts with how many of their roles have a pin, the open part's roles
   as cards, and under them only the pins the chosen role may have. A test
   takes the pins' place while it runs. */
static tui_rect s_sq_part[7], s_sq_card[4], s_sq_foot[2];
static sq_grid_t s_sq_grid;
EXT_RAM_BSS_ATTR static sq_pin_t s_sq_pin[LS_UPIN_GPIO_MAX + 2];

static int part_len(int p)
{
    int n = 0;
    for (int i = 0; i < LS_UPIN_ROLES; i++) n += group_of(i) == p;
    return n;
}
static void sq_test(tui_surface *sf, tui_rect r)
{
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    char t[64];
    const int mid = r.y + r.h / 2;
    if (s_test_out >= 0) {
        const bool fought = s_pad >= 0 && s_pad != s_test_out;
        tui_put_str(sf, r, r.x + 1, mid - 2, "driving", SQ_INK(TUI_WHITE));
        tui_put_str(sf, r, r.x + 14, mid - 2, s_test_out ? "HIGH  3.3 V" : "LOW   0 V", SQ_BRIGHT(s_test_out ? TUI_GREEN : TUI_CYAN));
        tui_put_str(sf, r, r.x + 1, mid, "pin reads", SQ_INK(TUI_WHITE));
        snprintf(t, sizeof(t), "%s%s", s_pad < 0 ? "?" : s_pad ? "HIGH" : "LOW", fought ? "  something holds it" : "");
        tui_put_str(sf, r, r.x + 14, mid, t, SQ_BRIGHT(fought ? TUI_RED : s_pad ? TUI_GREEN : TUI_CYAN));
    } else if (k == LS_UPK_SDA || k == LS_UPK_SCL) {
        if (s_nfound <= 0) { tui_put_str(sf, r, r.x + 1, mid - 1, s_nfound < 0 ? "The scan failed" : "Nothing answered", SQ_BRIGHT(TUI_YELLOW)); return; }
        snprintf(t, sizeof(t), "%d answered", s_nfound);
        tui_put_str(sf, r, r.x + 1, r.y + 1, t, SQ_BRIGHT(TUI_GREEN));
        const int step = s_nfound * 2 <= r.h - 2 ? 2 : 1;
        for (int i = 0; i < s_nfound && i < 16 && 3 + i * step < r.h; i++) {
            snprintf(t, sizeof(t), "0x%02X", s_found[i]);
            tui_put_str(sf, r, r.x + 1, r.y + 3 + i * step, t, SQ_BRIGHT(TUI_CYAN));
            tui_put_str(sf, r, r.x + 7, r.y + 3 + i * step, i2c_name(s_found[i]), SQ_INK(TUI_WHITE));
        }
    } else if (k == LS_UPK_ADC) {
        snprintf(t, sizeof(t), "%d.%03d V", s_mv / 1000, s_mv % 1000);
        tui_put_str(sf, r, r.x + 1, mid - 2, t, SQ_BRIGHT(TUI_WHITE));
        if (s_mv_hi >= 0) {
            snprintf(t, sizeof(t), "low %d.%03d   high %d.%03d", s_mv_lo / 1000, s_mv_lo % 1000, s_mv_hi / 1000, s_mv_hi % 1000);
            tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), mid - 2, t, SQ_INK(TUI_CYAN));
        }
        ls_meter_ascii(sf, r, r.x + 1, mid, r.w - 2, (float)s_mv / 3300.0f, TUI_GREEN | TUI_BRIGHT);
    } else {
        /* what the pin did, one reading every 50 ms, newest right */
        const bool hi = s_nhist && (s_hist & 1);
        tui_put_str(sf, r, r.x + 1, r.y, !s_nhist ? "..." : hi ? "HIGH" : "LOW", SQ_BRIGHT(hi ? TUI_GREEN : TUI_CYAN));
        const tui_rect g = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
        const int w = g.w * 2, h = g.h * 4 - 1;
        int was = -1;
        for (int x = w - 1; x >= 0; x--) {
            const int age = (w - 1 - x) * 64 / w;
            if (age >= s_nhist) break;
            const int v = (int)((s_hist >> age) & 1), y = v ? 0 : h;
            if (was >= 0 && was != y) sq_stem(sf, g, x, was, y, SQ_INK(TUI_WHITE));
            sq_dot(sf, g, x, y, SQ_BRIGHT(v ? TUI_GREEN : TUI_CYAN));
            was = y;
        }
    }
}
/* Two columns, a pin a row: its number, its last seconds, how often it moved. */
static void sq_watch(tui_surface *sf, tui_rect r)
{
    int8_t pins[LS_UPIN_GPIO_MAX + 1], use[LS_UPIN_GPIO_MAX + 1];
    const int all = ls_upin_header_pins(pins, (int)sizeof(pins));
    int n = 0;
    for (int i = 0; i < all; i++) if (!ls_upin_blocked(pins[i], LS_UP_BTN1)) use[n++] = pins[i];
    const int cols = n > r.h ? 2 : 1, rows = (n + cols - 1) / cols, cw = r.w / cols, step = rows * 2 <= r.h ? 2 : 1;
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < n; i++) {
        const int g = use[i], x = r.x + i / rows * cw, y = r.y + i % rows * step, who = owner_of(g);
        const tui_rect cell = tui_rect_make(x, y, cw - 1, 1);
        const bool lit = g == s_moved && now - s_w[g].us < 1500000;
        char t[12];
        snprintf(t, sizeof(t), " %2d ", g);
        tui_put_str(sf, cell, x, y, t, lit ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : SQ_BRIGHT(who >= 0 ? hue_of(who) & 7 : TUI_WHITE));
        draw_trace(sf, cell, x + 5, y, cw - 11, g);
        snprintf(t, sizeof(t), s_w[g].edges < 10000 ? "%4u" : "%3uk", (unsigned)(s_w[g].edges < 10000 ? s_w[g].edges : s_w[g].edges / 1000));
        tui_put_str(sf, cell, x + cw - 5, y, t, s_w[g].edges ? SQ_BRIGHT(TUI_YELLOW) : SQ_INK(TUI_WHITE));
    }
}
static void draw_square(tui_surface *sf, tui_rect a)
{
    static const ls_btn_t DECK[] = {
        { .label = "UNDO", .value = "edits" }, { .label = "RELOAD", .value = "card" }, { .label = "CLEAR", .value = "all roles" },
        { .label = "WATCH", .value = "every pin" },
    };
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), DECK, 4, -1);
    test_sample();
    watch_sample();
    const int cur = group_of(s_sel), n = part_len(cur), first = first_of(cur);
    char t[64], v[12];

    const tui_rect tabs = tui_rect_make(a.x + 1, a.y, a.w - 2, 4);
    for (int p = 0; p < 7; p++) {
        int m = 0;
        for (int i = 0; i < LS_UPIN_ROLES; i++) m += group_of(i) == p && s_stage.g[i] >= 0;
        snprintf(v, sizeof(v), "%d/%d", m, part_len(p));
        sq_slot(sf, tabs, 7, p, &s_sq_part[p], GROUP[p], v, GHUE[p], p == cur);
    }

    int y = a.y + 4;
    for (int i = 0; i < 4; i++) {
        s_sq_card[i] = tui_rect_make(0, 0, 0, 0);
        if (i >= n) continue;
        const int r = first + i, g = s_stage.g[r];
        s_sq_card[i] = tui_rect_make(a.x + 1 + i % 2 * ((a.w - 1) / 2), y + i / 2 * 4, (a.w - 1) / 2 - 1, 4);
        const bool bad = g >= 0 && !ls_upin_check(&s_stage, r, g, NULL, 0), changed = g != ls_upin_live()->g[r];
        snprintf(v, sizeof(v), g < 0 ? "no pin" : changed ? "G%d *" : "G%d", g);
        sq_pin_card(sf, a, s_sq_card[i], ls_upin_name(r), v, BRIEF[ls_upin_kind(r)], hue_of(r) & 7,
                    bad ? TUI_RED : changed ? TUI_YELLOW : g < 0 ? TUI_WHITE : TUI_GREEN, r == s_sel);
    }
    y += (n + 1) / 2 * 4;

    const int foot = a.y + a.h - 4;
    const uint8_t hue = hue_of(s_sel) & 7;
    const tui_rect body = tui_rect_make(a.x + 1, y + 1, a.w - 2, foot - y - 1);
    int np = 0;
    if (s_test_g < 0) {
        s_sq_pin[np++] = (sq_pin_t){ LS_UPIN_NONE, TUI_WHITE, "none" };
        int8_t pins[LS_UPIN_GPIO_MAX + 1];
        const int all = ls_upin_header_pins(pins, (int)sizeof(pins));
        for (int i = 0; i < all; i++) {
            if (ls_upin_blocked(pins[i], s_sel)) continue;
#if WIRING
            /* the board's own lines, but for the I2C pair any part may share */
            if (ls_pin_board_own(pins[i]) && pins[i] != LS_BOARD_I2C_SDA_GPIO && pins[i] != LS_BOARD_I2C_SCL_GPIO) continue;
#endif
            const int who = owner_of(pins[i]);
            sq_pin_t *c = &s_sq_pin[np++];
            *c = (sq_pin_t){ pins[i], who >= 0 ? hue_of(who) & 7 : TUI_WHITE, "" };
            if (who >= 0) { const char *nm = ls_upin_name(who), *dot = strchr(nm, '.'); snprintf(c->mark, sizeof(c->mark), "%.4s", dot ? dot + 1 : nm); }
        }
    }
    tui_fill(sf, tui_rect_make(a.x, y, a.w, 1), ' ', SQ_INK(TUI_WHITE));
    if (s_msg[0]) tui_put_str(sf, a, a.x + 2, y, s_msg, s_msg_attr);
    else if (s_watch) { snprintf(t, sizeof(t), s_moved < 0 ? "none has moved" : "last GPIO%d", s_moved); sq_rule(sf, tui_rect_make(a.x + 1, y, a.w - 2, 1), y, "EVERY FREE PIN", t, TUI_YELLOW); }
    else if (s_test_g >= 0) { snprintf(t, sizeof(t), "GPIO%d now", s_test_g); sq_rule(sf, tui_rect_make(a.x + 1, y, a.w - 2, 1), y, t, KIND[ls_upin_kind(s_sel)], TUI_GREEN); }
    else { snprintf(t, sizeof(t), "Pins for %s", ls_upin_name(s_sel)); snprintf(v, sizeof(v), "%d", np - 1); sq_rule(sf, tui_rect_make(a.x + 1, y, a.w - 2, 1), y, t, v, hue); }
    if (s_watch) { sq_watch(sf, body); s_sq_grid.cw = 0; }
    else if (s_test_g >= 0) { s_sq_grid.cw = 0; sq_test(sf, body); }
    else s_sq_grid = sq_pins(sf, body, s_sq_pin, np, s_stage.g[s_sel], hue, false);

    const tui_rect keys = tui_rect_make(a.x + 1, foot, a.w - 2, 4);
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    if (s_watch) {
        sq_slot(sf, keys, 2, 0, &s_sq_foot[0], "STOP", "watching", TUI_YELLOW, true);
        sq_slot(sf, keys, 2, 1, &s_sq_foot[1], "FROM ZERO", "", TUI_CYAN, false);
        return;
    }
    if (s_test_g >= 0) {
        const bool bus = k == LS_UPK_SDA || k == LS_UPK_SCL;      /* a scan is over as soon as it ran */
        sq_slot(sf, keys, 2, 0, &s_sq_foot[0], bus ? "PINS" : "STOP", bus ? "choose again" : "test", bus ? TUI_GREEN : TUI_YELLOW, !bus);
        if (s_test_out >= 0) sq_slot(sf, keys, 2, 1, &s_sq_foot[1], "FLIP", s_test_out ? "to LOW" : "to HIGH", TUI_CYAN, false);
        else if (bus) sq_slot(sf, keys, 2, 1, &s_sq_foot[1], "SCAN", "again", TUI_CYAN, false);
        else if (k == LS_UPK_ADC) sq_slot(sf, keys, 2, 1, &s_sq_foot[1], "SAVE", dirty() ? "changed" : "saved", dirty() ? TUI_GREEN : TUI_WHITE, false);
        else sq_slot(sf, keys, 2, 1, &s_sq_foot[1], "PULL", PULLS[s_pull], TUI_CYAN, false);
        return;
    }
    if (s_stage.g[s_sel] >= 0) snprintf(t, sizeof(t), "GPIO%d", s_stage.g[s_sel]);
    else snprintf(t, sizeof(t), "no pin yet");
    sq_slot(sf, keys, 2, 0, &s_sq_foot[0], k == LS_UPK_SDA || k == LS_UPK_SCL ? "SCAN THE BUS" : "TEST", t, s_stage.g[s_sel] >= 0 ? TUI_CYAN : TUI_WHITE, false);
    sq_slot(sf, keys, 2, 1, &s_sq_foot[1], "SAVE", dirty() ? "changed" : "saved", dirty() ? TUI_GREEN : TUI_WHITE, dirty());
}
static void part(int p);
static void pick(int g);
static bool sq_touch(int x, int y)
{
    const int b = ls_btn_hit(x, y);
    if (b == 0) { opt_undo(NULL); return true; }
    if (b == 1) { opt_reload(NULL); return true; }
    if (b == 2) { opt_clear(NULL); return true; }
    if (b == 3) { watch_start(); if (s_watch) s_msg[0] = 0; return true; }
    const bool said = s_msg[0];
    s_msg[0] = 0;
    for (int p = 0; p < 7; p++) if (tui_rect_contains(s_sq_part[p], x, y)) { part(p); return true; }
    const int first = first_of(group_of(s_sel));
    for (int i = 0; i < 4; i++)
        if (tui_rect_contains(s_sq_card[i], x, y)) { if (first + i != s_sel) { test_stop(); s_sel = first + i; } return true; }
    const int c = sq_pins_hit(&s_sq_grid, x, y);
    if (c == 0) { test_stop(); s_stage.g[s_sel] = LS_UPIN_NONE; return true; }
    if (c > 0) { pick(s_sq_pin[c].g); if (s_stage.g[s_sel] == s_sq_pin[c].g) s_msg[0] = 0; return true; }
    if (s_watch && tui_rect_contains(s_sq_foot[0], x, y)) { test_stop(); return true; }
    if (s_watch && tui_rect_contains(s_sq_foot[1], x, y)) { watch_start(); return true; }
    if (tui_rect_contains(s_sq_foot[0], x, y)) {
        if (s_test_g >= 0) test_stop();
        else { test_start(); if (s_test_g >= 0) s_msg[0] = 0; }
        return true;
    }
    if (tui_rect_contains(s_sq_foot[1], x, y)) {
        if (s_test_g >= 0 && ls_upin_kind(s_sel) != LS_UPK_ADC) test_space();
        else if (dirty()) { save(); if ((s_msg_attr & 7) == TUI_GREEN) s_msg[0] = 0; }
        return true;
    }
    return said;
}

static void draw(tui_surface *sf, tui_rect area)
{
#if WIRING
    /* two pages: the roles, and the board's own add-on wiring */
    s_tabs = tui_rect_make(area.x, area.y, area.w, 1);
    tui_fill(sf, s_tabs, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    tui_put_str(sf, s_tabs, area.x + 1, area.y, s_page ? "  ROLES  " : "[ ROLES ]",
                ls_ink_hue(TUI_ATTR(s_page ? LS_DIM_FG : TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
    tui_put_str(sf, s_tabs, area.x + 12, area.y, s_page ? "[ WIRING ]" : "  WIRING  ",
                ls_ink_hue(TUI_ATTR(s_page ? TUI_GREEN | TUI_BRIGHT : LS_DIM_FG, TUI_BLACK)));
    tui_put_str(sf, s_tabs, area.x + 24, area.y, "W switches", LS_ATTR_FAINT);
    if (ls_tui_is_square()) {
        tui_fill(sf, s_tabs, ' ', SQ_INK(TUI_WHITE));
        tui_rect hit[2];
        sq_tabs(sf, area, (const char *const[2]){"ROLES", "WIRING"}, 2, s_page ? 1 : 0, NULL, hit);
        s_tab_x = hit[1].x;
        area.y += SQ_TAB_ROWS - 1; area.h -= SQ_TAB_ROWS - 1;
    }
    area.y++; area.h--;
    if (s_page) { ls_scr_pins.draw(sf, area); return; }
#endif
    if (ls_tui_is_square()) { draw_square(sf, area); return; }
    draw_roles(sf, area);
}

/* --------------------------------------------------------------- input -- */

static void __attribute__((unused)) page_flip(void)
{
#if WIRING
    test_stop();
    s_page = !s_page;
    if (s_page && ls_scr_pins.enter) ls_scr_pins.enter();
    if (!s_page) enter();
#endif
}

/* The part's first role, or the selected one when it is in that part. */
static void part(int p)
{
    commit_typed();
    if (group_of(s_sel) == p) return;
    test_stop();
    s_sel = first_of(p);
}

/* A pin tapped on the header: the selected role's, when it may be. */
static void pick(int g)
{
    char why[64], t[96];
    s_typed[0] = 0;
    if (s_stage.g[s_sel] == g) return;
    if (!ls_upin_check(&s_stage, s_sel, g, why, sizeof(why))) {
        snprintf(t, sizeof(t), "%s: %s", ls_upin_name(s_sel), why);
        say(t, TUI_RED | TUI_BRIGHT);
        return;
    }
    test_stop();
    s_stage.g[s_sel] = (int8_t)g;
    snprintf(t, sizeof(t), "%s on GPIO%d: SAVE keeps it.", ls_upin_name(s_sel), g);
    say(t, TUI_GREEN | TUI_BRIGHT);
}

static bool key(ls_tk_t k, char ch)
{
#if WIRING
    if (k == LS_TK_CHAR && (ch == 'w' || ch == 'W')) { page_flip(); return true; }
    if (s_page) return ls_scr_pins.key(k, ch);
#endif
    switch (k) {
    case LS_TK_UP:    commit_typed(); test_stop(); s_sel = (s_sel + LS_UPIN_ROLES - 1) % LS_UPIN_ROLES; return true;
    case LS_TK_DOWN:  commit_typed(); test_stop(); s_sel = (s_sel + 1) % LS_UPIN_ROLES; return true;
    case LS_TK_TAB:   part((group_of(s_sel) + 1) % 7); return true;
    case LS_TK_LEFT:  s_typed[0] = 0; step(-1); return true;
    case LS_TK_RIGHT: s_typed[0] = 0; step(+1); return true;
    case LS_TK_ENTER: if (s_typed[0]) commit_typed(); else test_space(); return true;
    case LS_TK_ESC:   test_stop(); ls_tui_screen_show(0); return true;
    case LS_TK_BACKSPACE: {
        const size_t n = strlen(s_typed);
        if (n) s_typed[n - 1] = 0;
        return true;
    }
    case LS_TK_CHAR:
        if (ch >= '0' && ch <= '9') {
            const size_t n = strlen(s_typed);
            if (n < 2) { s_typed[n] = ch; s_typed[n + 1] = 0; }
            if (strlen(s_typed) == 2) commit_typed();
            return true;
        }
        if (ch == 'n' || ch == 'N') { s_typed[0] = 0; test_stop(); s_stage.g[s_sel] = LS_UPIN_NONE; return true; }
        if (ch == ' ') { test_space(); return true; }
        if (ch == '-') { step(-1); return true; }
        if (ch == '+' || ch == '=') { step(+1); return true; }
        for (int p = 0; p < 7; p++)
            if (ch == PART_KEY[p] || ch == PART_KEY[p] - 32) { part(p); return true; }
        if (ls_opt_key(&CTX, ch)) return true;
        buttons();
        return activate(ls_btn_key(ch, s_btn, 4));
    default:
        return false;
    }
}

static bool touch(int col, int row)
{
#if WIRING
    if (ls_tui_is_square() && row >= s_tabs.y && row < s_tabs.y + SQ_TAB_ROWS) {
        if ((col >= s_tab_x) != (s_page != 0)) page_flip();
        return true;
    }
    if (row == s_tabs.y && col >= s_tabs.x && col < s_tabs.x + 22) {
        if ((col >= s_tabs.x + 12) != (s_page != 0)) page_flip();
        return true;
    }
    if (s_page) return ls_scr_pins.touch(col, row);
#endif
    if (ls_tui_is_square()) return sq_touch(col, row);
    const int b = ls_btn_hit(col, row);
    if (b >= 0) return activate(b);
    const int tk = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
    if (tk >= 0 && test_keys()) { test_key(tk); return true; }
    const int p = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
    if (p >= 0) { part(p); return true; }
    if (col >= s_cards.x && col < s_cards.x + s_cards.w)
        for (int c = 0; c < s_ncard; c++) {
            if (row < s_card[c].y || row >= s_card[c].y + s_card[c].h) continue;
            if (ls_slide_pick_tap_is_lift(&s_slide)) return true;
            commit_typed();
            if (s_card[c].role != s_sel) { test_stop(); s_sel = s_card[c].role; }
            else if (row < s_minus.y + s_minus.h && col >= s_minus.x && col < s_minus.x + s_minus.w) step(-1);
            else if (row < s_plus.y + s_plus.h && col >= s_plus.x && col < s_plus.x + s_plus.w) step(+1);
            return true;
        }
    /* a pin on the header drawing: give it to the selected role */
    for (int c = 0; c < s_npin; c++)
        if (row >= s_pin[c].y && row < s_pin[c].y + s_pin[c].h && col >= s_pin[c].x && col < s_pin[c].x + s_pin[c].w) {
            pick(s_pin[c].g);
            return true;
        }
    return false;
}

/* Sideways: the next part, and past the last one the board's own wiring. */
static bool swipe(int dx, int dy, int col, int row)
{
    if (!dx) return false;
#if WIRING
    if (s_page) {
        if (!ls_scr_pins.swipe(dx, dy, col, row) && dx > 0) page_flip();
        return true;
    }
#endif
    (void)dy; (void)col; (void)row;
    s_msg[0] = 0;
    const int p = group_of(s_sel) + (dx < 0 ? 1 : -1);
    if (p >= 0 && p < 7) part(p);
    else if (p == 7 && WIRING) page_flip();
    return true;
}

const ls_tui_screen_t ls_scr_upins = {
    .name = "PINS", .hint = "arrows role/pin  tab part  0-9 GPIO  n none  s save  t test  v watch  o options",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe,
    .diff_switch = true,
};
