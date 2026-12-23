/* PINS: the user pin map. Which header GPIO each add-on role is on (an I2C
   bus, a UART, an extra radio's SPI lines, buttons, LEDs, a buzzer, PWM,
   ADC), for apps that ask by role (lap_pin_get). Edits a staged copy; SAVE
   checks it and writes /sdcard/lakeshark/pins.txt, and apps see it at once.
   TEST works the selected role's pin for real: drives an output, traces an
   input, reads the ADC, scans an I2C bus. Nothing here moves on its own.
   On boards with runtime wiring (the Nano) the board's own add-on wiring
   (scr_pins.c) is the second page, W. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_options.h"
#include "../../ls_lap_pins.h"
#include "../../../../app-sdk/include/lakeshark_app.h"
#include "ls_board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"

#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
#define WIRING 1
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
        say(LS_KEYS("Output test: SPACE toggles the pin, T stops.", "Output test running."), TUI_GREEN | TUI_BRIGHT);
    } else if (k == LS_UPK_SDA || k == LS_UPK_SCL) {
        const int sda = s_stage.g[LS_UP_I2C_SDA], scl = s_stage.g[LS_UP_I2C_SCL];
        if (sda < 0 || scl < 0) { s_test_g = -1; say("Map both i2c2.sda and i2c2.scl to scan.", TUI_YELLOW | TUI_BRIGHT); return; }
        rc = s_nfound = ls_upin_test_i2c_scan(sda, scl, s_found, (int)sizeof(s_found));
        say(LS_KEYS("I2C scan done: SPACE scans again.", "I2C scan done."), TUI_CYAN | TUI_BRIGHT);
    } else if (k == LS_UPK_ADC && ls_upin_test_adc(g) == LAP_PIN_ENOTSUP) {
        s_test_g = -1;
        say("This image has no ADC driver (no room): adc roles can be mapped, not read.", TUI_YELLOW | TUI_BRIGHT);
        return;
    } else
        say(k == LS_UPK_ADC ? LS_KEYS("Reading the ADC: T stops.", "Reading the ADC.") : LS_KEYS("Reading the pin: SPACE changes the pull, T stops.", "Reading the pin."),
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

/* One reading every 50 ms while it is on: the trace is what the pin did. */
static void test_sample(void)
{
    if (s_test_g < 0 || s_test_out >= 0) return;
    const ls_upin_kind_t k = ls_upin_kind(s_sel);
    if (k == LS_UPK_SDA || k == LS_UPK_SCL) return;
    const int64_t now = esp_timer_get_time();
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
static const ls_opt_ctx_t CTX_TEST = { .name = "TEST", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TEST) };
static const ls_opt_t OPT_ROOT[] = {
    { .label = "TEST", .kind = LS_OPT_MENU, .sub = &CTX_TEST },
    { .label = "UNDO EDITS", .kind = LS_OPT_ACTION, .act = opt_undo },
    { .label = "RELOAD CARD", .kind = LS_OPT_ACTION, .act = opt_reload },
    { .label = "CLEAR ALL", .kind = LS_OPT_ACTION, .act = opt_clear },
};
static const ls_opt_ctx_t CTX = { .name = "PINS", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ROOT),
                                  .tag = "MAP", .menu_arrows = true };

static ls_btn_t s_btn[4];
static void buttons(void)
{
    s_btn[0] = (ls_btn_t){ .label = "BACK", .value = "HOME", .key = 'b' };
    s_btn[1] = (ls_btn_t){ .label = "SAVE", .value = dirty() ? "CHANGED" : "ON CARD", .key = 's', .on = dirty() };
    s_btn[2] = (ls_btn_t){ .label = "TEST", .value = s_test_g >= 0 ? "STOP" : "THIS PIN", .key = 't', .on = s_test_g >= 0 };
    s_btn[3] = ls_opt_button(&CTX);
}

static bool activate(int i)
{
    switch (i) {
    case 0: test_stop(); ls_tui_screen_show(0); return true;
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
static void draw_cards(tui_surface *sf, tui_rect r)
{
    const int grp = group_of(s_sel), first = first_of(grp);
    int n = 0;
    while (first + n < LS_UPIN_ROLES && group_of(first + n) == grp) n++;
    int ch = n ? r.h / n : 1;
    if (ch > 3) ch = 3;
    if (ch < 1) ch = 1;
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
            const size_t head = strcspn(own, ",:");
            snprintf(t, sizeof(t), " %.*s ", (int)(head < 12 ? head : 12), own);
            tui_put_str(sf, cell, cx, y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
            if (body && own[head]) tui_put_str(sf, cell, cx + (int)strlen(t) + 1, y, own + head + 2, TUI_ATTR(TUI_RED, TUI_BLACK));
        } else
            tui_put_str(sf, cell, cx, y, "free", LS_ATTR_DIM);
        y += per;
        in_col++;
    }
    if (body && y < r.y + r.h) tui_put_str(sf, r, r.x + 2, y++, "'----'", housing);
    /* what the marks mean, where there is room for it */
    if (body && y + 3 <= r.y + r.h) {
        y = r.y + r.h - 2;
        tui_put_str(sf, r, r.x + 1, y, "()", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, r.x + 4, y, "free", LS_ATTR_DIM);
        tui_put_str(sf, r, r.x + 10, y, "><", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, r.x + 13, y, "kept by board", LS_ATTR_DIM);
        tui_put_str(sf, r, r.x + 28, y, "~~~", TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, r.x + 32, y, "under test", LS_ATTR_DIM);
        tui_put_str(sf, r, r.x + 1, y + 1, ">", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, r.x + 3, y + 1, "the selected role's pin; tap a pin to give it", LS_ATTR_DIM);
    }
}

static void draw_test(tui_surface *sf, tui_rect r)
{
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
        ls_kv(sf, r, y, "TEST", g >= 0 ? "T works this pin for real" : "map a pin first", TUI_ATTR(LS_DIM_FG, TUI_BLACK));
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
        if (y < r.h && ls_tui_keys_shown()) ls_kv(sf, r, y, "KEY", "SPACE toggles", TUI_ATTR(LS_DIM_FG, TUI_BLACK));
    } else if (k == LS_UPK_SDA || k == LS_UPK_SCL) {
        int n = 0;
        n += snprintf(t, sizeof(t), s_nfound < 0 ? "scan failed" : s_nfound ? "" : "nothing answered");
        for (int i = 0; i < s_nfound && n < (int)sizeof(t) - 6; i++) n += snprintf(t + n, sizeof(t) - n, "%02X ", s_found[i]);
        ls_kv(sf, r, y, "ANSWERED", t, ls_ink_hue(TUI_ATTR(s_nfound > 0 ? TUI_GREEN | TUI_BRIGHT : TUI_YELLOW, TUI_BLACK)));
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
    /* Portrait: roles, the header drawing, the test, top to bottom.
       Landscape: roles over the test on the left, the header on the right. */
    const bool wide = body.w >= 90;
    tui_rect left = body, right = body;
    if (wide) {
        left.w = body.w * 46 / 100;
        right.x += left.w; right.w -= left.w;
    }
    const int want = wide ? 18 : 20;        /* parts, and four 3-row cards in portrait */
    const int roles_h = left.h < want + 6 ? left.h - 6 : want;
    const tui_rect roles = tui_rect_make(left.x, left.y, left.w, roles_h);
    const tui_rect in = panel(sf, roles, "01 / ROLES", TUI_CYAN | TUI_BRIGHT);
    const int parts_h = 4;
    draw_parts(sf, tui_rect_make(in.x, in.y, in.w, parts_h));
    s_cards = tui_rect_make(in.x, in.y + parts_h + 1, in.w, in.h - parts_h - 1);
    draw_cards(sf, s_cards);
    tui_rect test, map;
    if (wide) {
        test = tui_rect_make(left.x, roles.y + roles.h, left.w, left.h - roles.h);
        map = right;
    } else {
        const int test_h = body.h - roles_h >= 30 ? 8 : 6;
        test = tui_rect_make(body.x, body.y + body.h - test_h, body.w, test_h);
        map = tui_rect_make(body.x, roles.y + roles.h, body.w, test.y - roles.y - roles.h);
    }
    draw_header(sf, panel(sf, map, "02 / HEADER", TUI_BLUE | TUI_BRIGHT));
    draw_test(sf, panel(sf, test, "03 / LIVE TEST", TUI_GREEN | TUI_BRIGHT));
    if (!desk) {
        tui_fill(sf, msg, ' ', LS_ATTR_DIM);
        ls_safe_line(sf, msg, msg.y, s_msg, s_msg_attr ? s_msg_attr : LS_ATTR_DIM);
    }
    ls_btn_bar_raised_row(sf, bar, s_btn, nb, -1);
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
    area.y++; area.h--;
    if (s_page) { ls_scr_pins.draw(sf, area); return; }
#endif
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
    if (row == s_tabs.y && col >= s_tabs.x && col < s_tabs.x + 22) {
        if ((col >= s_tabs.x + 12) != (s_page != 0)) page_flip();
        return true;
    }
    if (s_page) return ls_scr_pins.touch(col, row);
#endif
    const int b = ls_btn_hit(col, row);
    if (b >= 0) return activate(b);
    const int p = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
    if (p >= 0) { part(p); return true; }
    if (col >= s_cards.x && col < s_cards.x + s_cards.w)
        for (int c = 0; c < s_ncard; c++) {
            if (row < s_card[c].y || row >= s_card[c].y + s_card[c].h) continue;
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

const ls_tui_screen_t ls_scr_upins = {
    .name = "PINS", .hint = "arrows role/pin  tab part  0-9 GPIO  n none  s save  t test  o options",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch,
    .diff_switch = true,
};
