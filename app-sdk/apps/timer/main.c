/* TIMER: a countdown that goes on when you leave it, and an app that rules
   can use (lib/lap_rules.h):

       WHEN app says timer/done        the time is up
       WHEN app says timer/started     it began, by hand or by a rule
       DO app do timer/start           start it again with the time set
       DO app do timer/stop

   The sand in the glass is the time left. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_rules.h"

#define A(ink) LAP_ATTR(ink, LAP_BLACK)
#define HI(ink) A((ink) | LAP_BRIGHT)

static struct { int32_t set_s, runs; } saved = { 300, 0 };
static uint32_t end_ms, rung_ms;
static bool running, rung;
static char asked[LAP_RULE_WORD], heard[40];

static void dot(int x, int y, char c, uint8_t attr) { lap_fill(x, y, 1, 1, c, attr); }
static int32_t left_ms(void)
{
    if (!running) return rung ? 0 : saved.set_s * 1000;
    const int32_t d = (int32_t)(end_ms - lap_millis());
    return d > 0 ? d : 0;
}
static void words(char *out, size_t cap, int32_t s)
{
    if (s % 60) snprintf(out, cap, "%ld:%02ld", (long)(s / 60), (long)(s % 60));
    else snprintf(out, cap, "%ld min", (long)(s / 60));
}
static void tell(const char *word, const char *text)
{
    const int n = lap_rule_says(word, text);
    snprintf(heard, sizeof(heard), n > 0 ? "%s: told ROUTINES" : "%s: ROUTINES is not loaded", word);
}
static void start(void)
{
    char t[24], b[48];
    end_ms = lap_millis() + (uint32_t)saved.set_s * 1000u;
    running = true;
    rung = false;
    saved.runs++;
    lap_save("timer", &saved, sizeof(saved));
    words(t, sizeof(t), saved.set_s);
    snprintf(b, sizeof(b), "%s timer started", t);
    tell("started", b);
}
static void stop(void) { running = rung = false; }

static void tick(void)
{
    char word[LAP_RULE_WORD];
    while (lap_rule_next(word)) {
        snprintf(asked, sizeof(asked), "%s", word);
        if (!strcmp(word, "start")) start();
        else if (!strcmp(word, "stop")) stop();
    }
    if (running && !left_ms()) {
        char t[24];
        lap_notification_t n = { .size = sizeof(n), .version = 1 };
        running = false;
        rung = true;
        rung_ms = lap_millis();
        words(t, sizeof(t), saved.set_s);
        snprintf(n.title, sizeof(n.title), "TIMER");
        snprintf(n.body, sizeof(n.body), "The %s timer is up", t);
        lap_notify_post(&n);
        lap_tone(880, 400, 60, 0);
        tell("done", n.body);
    }
}

static void enter(void)
{
    const lap_service_t svc = { .tick = tick, .period_ms = 200 };
    if (!lap_service_running()) {
        lap_load("timer", &saved, sizeof(saved));
        if (saved.set_s < 10 || saved.set_s > 5999) saved.set_s = 300;
    }
    lap_service_start(&svc);
    lap_rule_offer("done", "The timer is up", LAP_RULE_SAYS);
    lap_rule_offer("started", "The timer was started", LAP_RULE_SAYS);
    lap_rule_offer("start", "Start the timer", LAP_RULE_DOES);
    lap_rule_offer("stop", "Stop the timer", LAP_RULE_DOES);
    lap_rule_listen();
}

/* The glass: the top half empties, the bottom one fills, a grain falls while
   it runs. */
static void glass(int x, int y, int half, float left)
{
    const int w = half * 2 + 3;
    const uint8_t rim = HI(LAP_YELLOW), wall = A(LAP_CYAN), sand = HI(rung ? LAP_RED : LAP_YELLOW);
    /* Cells of sand in each half: a row i from the waist is 2i + 1 wide. */
    const int all = half * half, top = (int)(left * all + .5f);
    int t = top, b = all - top;
    lap_fill(x, y, w, 1, '=', rim);
    lap_fill(x, y + half * 2 + 1, w, 1, '=', rim);
    for (int i = 0; i < half; i++) {
        const int cx = x + half + 1, up = y + half - i, dn = y + half * 2 - i, ww = 2 * i + 1, base = 2 * (half - 1 - i) + 1;
        dot(cx - i - 1, up, '\\', wall); dot(cx + i + 1, up, '/', wall);
        const int a = t < ww ? t : ww;
        lap_fill(cx - a / 2, up, a, 1, ':', sand);
        t -= a;
        dot(cx - (half - 1 - i) - 1, dn, '/', wall); dot(cx + (half - 1 - i) + 1, dn, '\\', wall);
        const int c = b < base ? b : base;
        lap_fill(cx - c / 2, dn, c, 1, ':', sand);
        b -= c;
    }
    if (running) dot(x + half + 1, y + half + 1 + (int)(lap_millis() / 250u % (unsigned)(half > 1 ? half : 1)), '.', sand);
}

/* The clock in # signs, 3 x 5 for a digit, k times as big. */
static int digits(int x, int y, int k, const char *t, uint8_t at)
{
    static const uint16_t FONT[11] = { 075557, 026227, 071747, 071717, 055711, 074717, 074757, 071111, 075757, 075717, 002020 };
    for (; *t; t++) {
        const uint16_t f = FONT[*t == ':' ? 10 : *t - '0'];
        for (int i = 0; i < 15; i++) if (f >> (14 - i) & 1) lap_fill(x + i % 3 * k, y + i / 3 * k, k, k, '#', at);
        x += (*t == ':' ? 3 : 4) * k;
    }
    return x;
}

static const struct { char key; int s; const char *label; } SET[] = {
    { '1', 60, "1:00" }, { '3', 180, "3:00" }, { '5', 300, "5:00" }, { '0', 600, "10:00" }, { 'h', 1800, "30:00" } };
#define SETS (int)(sizeof(SET) / sizeof(SET[0]))
static int row_y, row_h, row_w;             /* the row of times, on glass too narrow for one row */

static void draw(void)
{
    const int w = lap_cols();
    const bool wide = w >= 80;
    const int kr = lap_ui_keys_rows(3), rows = wide ? 1 : 2, h = lap_rows() - rows * kr;
    char b[64];
    lap_clear(A(LAP_WHITE));
    const int32_t ms = left_ms(), s = (ms + 999) / 1000;
    const float left = saved.set_s ? ms / (saved.set_s * 1000.0f) : 0;
    const int k = wide || h > 44 ? 2 : 1, text = 5 * k + 6;
    int half = (wide ? h - 3 : h - text - 4) / 2;
    if (half > 17) half = 17;
    if (half < 3) half = 3;
    const int gw = half * 2 + 3, tw = 18 * k, tx = wide ? gw + 8 + (w - gw - 8 - tw) / 2 : (w - tw) / 2;
    int y = wide ? 1 : (h - text - half * 2 - 3) / 2 + 1;
    glass(wide ? 6 : (w - gw) / 2, y, half, left);
    y = wide ? (h - text) / 2 : y + half * 2 + 3;
    const uint8_t ink = rung ? HI(LAP_RED) : running ? HI(LAP_GREEN) : HI(LAP_WHITE);
    snprintf(b, sizeof(b), "%02ld:%02ld", (long)(s / 60), (long)(s % 60));
    digits(tx, y, k, b, ink);
    y += 5 * k + 1;
    char set[24];
    words(set, sizeof(set), saved.set_s);
    snprintf(b, sizeof(b), "%s  of %s", rung ? "TIME IS UP" : running ? "RUNNING" : "STOPPED", set);
    lap_put_str(tx, y, b, ink);
    y += 2;
    if (heard[0]) lap_put_str(tx, y++, heard, A(LAP_CYAN));
    if (asked[0]) { snprintf(b, sizeof(b), "a rule asked: %s", asked); lap_put_str(tx, y, b, HI(LAP_MAGENTA)); }
    lap_btn_t key[SETS + 3];
    for (int i = 0; i < SETS; i++) key[i] = (lap_btn_t){ SET[i].label, NULL, SET[i].key, saved.set_s == SET[i].s, false, false };
    key[SETS] = (lap_btn_t){ "LESS", "A MINUTE", '-', false, running || saved.set_s <= 60, false };
    key[SETS + 1] = (lap_btn_t){ "MORE", "A MINUTE", '+', false, running || saved.set_s >= 5940, false };
    key[SETS + 2] = (lap_btn_t){ running ? "STOP" : rung ? "AGAIN" : "START", NULL, 's', running, false, false };
    row_h = wide ? 0 : kr;
    row_y = h;
    row_w = w;
    /* The board keeps the places of the last keys drawn: the times first. */
    if (row_h) lap_ui_keys(0, h, w, kr, key, SETS, LAP_KEYS_FILL);
    lap_ui_keys(0, h + row_h, w, kr, key + (row_h ? SETS : 0), row_h ? 3 : SETS + 3, LAP_KEYS_FILL);
}

static bool press(char c)
{
    for (int i = 0; i < SETS; i++) if (c == SET[i].key) { stop(); saved.set_s = SET[i].s; return true; }
    if ((c == '-' && saved.set_s > 60) || (c == '+' && saved.set_s < 5940)) { if (!running) { rung = false; saved.set_s += c == '+' ? 60 : -60; } return true; }
    if (c == 's' || c == ' ') { if (running) stop(); else start(); return true; }
    return false;
}
static bool key(lap_key_t k, char ch)
{
    if (k == LAP_KEY_ENTER) return press('s');
    return k == LAP_KEY_CHAR && press(ch);
}
static bool touch(int col, int row)
{
    static const char ALL[] = { '1', '3', '5', '0', 'h', '-', '+', 's' };
    if (row_h && row >= row_y && row < row_y + row_h) return press(ALL[col < row_w ? col * SETS / row_w : SETS - 1]);
    const int b = lap_ui_key_hit(col, row) + (row_h ? SETS : 0);
    if (b >= (row_h ? SETS : 0) && b < SETS + 3) press(ALL[b]);
    return true;                            /* beside the keys: a tap left over would come back as ENTER */
}

LAP_ICON_PX("..ffffffffffffffff..", "..ffffffffffffffff..", "...b............b...", "...b............b...",
            "...bb3333333333bb...", "....b3333333333b....", "....bb33333333bb....", ".....bb333333bb.....",
            "......bb3333bb......", ".......bb33bb.......", "......bb.33.bb......", ".....bb..33..bb.....",
            "....bb...33...bb....", "....b..333333..b....", "...bb3333333333bb...", "...b333333333333b...",
            "..ffffffffffffffff..", "..ffffffffffffffff..");

LAP_APP(.id = "timer", .name = "TIMER", .sub = "A countdown your rules can use", .version = "1.0.0", .author = "LakeShark",
        .icon = LAP_ICON_STAR, .color = LAP_YELLOW, .flags = LAP_CAP_SERVICE, .enter = enter, .draw = draw, .key = key, .touch = touch);
