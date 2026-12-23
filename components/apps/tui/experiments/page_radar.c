/* DOPPLER RADAR and FREQ OFFSET: one tone between two boards, read twice.
 * The radar shows what moves in front of it, toward or away, and how fast;
 * the offset page is a dial of how far the two clocks disagree, and saves
 * the correction. */
#include "exp_page.h"
#include "exp_views.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static EXT_RAM_BSS_ATTR exp_rad_view_t V;
#define MPH(mps) ((float)xk_speed(mps))

/* The tone's side of it: the same for both. */
XP_PART sender(tui_surface *sf, tui_rect r, bool running)
{
    char t[16];
    const bool on = running && V.tone_on;
    const tui_rect in = xk_plate(sf, r, TUI_RED, "THIS BOARD SENDS THE TONE", on ? "ON THE AIR" : "OFF", on ? TUI_RED : TUI_WHITE);
    if (in.h < 4) return;
    const int64_t left = on ? 600000000LL - (esp_timer_get_time() - V.since_us) : 600000000LL;
    xk_clock(t, sizeof(t), left);
    const int x = xk_big(sf, in, in.x, in.y, t, "left", TUI_RED) + 3;
    xk_kv(sf, in, x, in.y, "ON", TUI_WHITE, "%.3f MHz", V.hz / 1e6);
    xk_kv(sf, in, x, in.y + 1, "POWER", TUI_WHITE, "%d dBm", V.dbm);
    if (in.h > 4) {
        const int bar = in.w - 2, fill = on ? (int)((int64_t)bar * left / 600000000LL) : 0;
        for (int i = 0; i < bar; i++) tui_put_char(sf, in, in.x + 1 + i, in.y + 4, i < fill ? '=' : '.', i < fill ? XB(TUI_RED) : LS_ATTR_FAINT);
        tui_put_char(sf, in, in.x, in.y + 4, '[', XA(TUI_RED)); tui_put_char(sf, in, in.x + bar + 1, in.y + 4, ']', XA(TUI_RED));
    }
    if (in.h > 5) xk_put(sf, in, in.x, in.y + 5, V.refused ? XA(TUI_YELLOW) : LS_ATTR_DIM, "%s", on ? "A plain carrier; it stops by itself" : V.timed_out ? "Ten minutes are up" :
                         V.refused ? "The transmitter protection stopped it" : "START sends a plain carrier, low power");
}

/* The two boards and what is between them, this one bright. */
XP_PART setup(tui_surface *sf, tui_rect r, bool running, bool cal)
{
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "TWO BOARDS", V.role ? NULL : "NO LORA RADIO", TUI_RED);
    if (in.h < 6) return;
    const bool rx = V.role == 2, heard = running && rx && V.locked;
    const int y = in.y + (in.h - 6) / 2, bx = in.x + in.w - 15, mid = (in.x + 14 + bx) / 2;
    const uint8_t a = rx || !V.role ? XA(TUI_RED) : XB(TUI_RED), b = rx ? XB(TUI_CYAN) : XA(TUI_CYAN);
    static const char *const BOX[4] = {"+-----------+", "|           |", "|           |", "+-----------+"};
    for (int i = 0; i < 4; i++) { tui_put_str(sf, in, in.x, y + i, BOX[i], a); tui_put_str(sf, in, bx, y + i, BOX[i], b); }
    tui_put_str(sf, in, in.x + 2, y + 1, "SX1262", a); tui_put_str(sf, in, in.x + 2, y + 2, "sends", a);
    tui_put_str(sf, in, bx + 2, y + 1, "LR2021", b); tui_put_str(sf, in, bx + 2, y + 2, "listens", b);
    for (int x = in.x + 14; x < bx - 1; x++) tui_put_char(sf, in, x, y + 1, (x - in.x) % 3 ? '-' : ')', heard ? XB(TUI_GREEN) : LS_ATTR_FAINT);
    if (!cal) {
        tui_put_str(sf, in, mid - 1, y + 3, "\\o/", XB(TUI_YELLOW));
        tui_put_str(sf, in, mid - 1, y + 4, " | ", XB(TUI_YELLOW));
        tui_put_str(sf, in, mid - 1, y + 5, "/ \\", XB(TUI_YELLOW));
        for (int k = 0; k < 2 && mid - 4 - 3 * k > in.x + 13; k++) {
            tui_put_char(sf, in, mid - 4 - 3 * k, y + 3 - k, '\\', LS_ATTR_DIM);
            tui_put_char(sf, in, mid + 4 + 3 * k, y + 3 - k, '/', LS_ATTR_DIM);
        }
    } else xk_put(sf, in, mid - 5, y + 3, LS_ATTR_DIM, "%.3f MHz", V.hz / 1e6);
    tui_put_str(sf, in, rx ? bx + 1 : in.x + 1, y + 4, V.role ? "THIS BOARD" : "", XB(TUI_WHITE));
}

/* ----------------------------------------------------------------- radar -- */

XP_PART speed_head(tui_surface *sf, tui_rect r, bool running)
{
    char t[16];
    const bool now = running && V.locked && !V.learning, moves = now && V.mps != 0;
    const uint8_t hue = !moves ? TUI_CYAN : V.mps > 0 ? TUI_GREEN : TUI_MAGENTA;
    const char *chip = !running ? "OFF" : !V.locked ? "SEARCHING" : V.learning ? "LEARNING THE ROOM" : moves ? V.mps > 0 ? "COMING CLOSER" : "GOING AWAY" : "STILL";
    const tui_rect in = xk_plate(sf, r, hue, "HOW FAST IT MOVES", chip, moves ? hue : running ? TUI_YELLOW : TUI_WHITE);
    if (in.h < 4) return;
    snprintf(t, sizeof(t), "%.1f", (double)fabsf(MPH(moves ? V.mps : 0)));
    const int x = xk_big(sf, in, in.x, in.y, now ? t : "0.0", xk_speed_u(), now ? hue : TUI_BLUE) + 3;
    if (V.hold_mps != 0) xk_kv(sf, in, x, in.y, "FASTEST", TUI_YELLOW, "%.1f %s %s", (double)fabsf(MPH(V.hold_mps)), xk_speed_u(), V.hold_mps > 0 ? "in" : "out");
    if (moves) xk_kv(sf, in, x, in.y + 1, "ECHO", TUI_WHITE, "%.0f dB over the still room", (double)V.echo_db);
    if (V.locked && V.hz) xk_kv(sf, in, x, in.y + 2, "TONE", TUI_WHITE, "%.0f dBFS", (double)V.carrier_dbfs);
    if (in.h > 4) {
        /* How much of the tone comes back changed. */
        float f = now && V.motion_db > -100 ? (V.motion_db + 80) / 60 : 0;
        int k = xk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, "MOTION ");
        const int bar = in.x + in.w - k - 2;
        tui_put_char(sf, in, k, in.y + 4, '[', XA(hue));
        ls_plate_meter(sf, in, k + 1, in.y + 4, bar, f < 0 ? 0 : f > 1 ? 1 : f, hue);
        tui_put_char(sf, in, k + 1 + bar, in.y + 4, ']', XA(hue));
    }
    if (in.h > 5) xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", !running ? "Start it here and on the SX1262 board" : !V.locked ? "Looking for the other board's tone" :
                         V.learning ? "Keep still a moment" : V.everything ? "Showing everything, still things too" : "Showing only what changes");
}

/* Speed over the last minute: up is closer, down is away. */
XP_PART over_time(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "THE LAST MINUTE", "UP: CLOSER", TUI_GREEN);
    if (in.h < 5) return;
    float top = 1;
    for (int i = 0; i < V.n_hist; i++) if (fabsf(V.speed[i] / 100.0f) > top) top = fabsf(V.speed[i] / 100.0f);
    static const int ROUND[] = {3, 5, 10, 20, 40, 80, 160, 320};
    for (unsigned i = 0; i < 8; i++) if (MPH(top) <= ROUND[i] || i == 7) { top = ROUND[i] / MPH(1); break; }
    const tui_rect g = tui_rect_make(in.x + 4, in.y, in.w - 4, in.h - 1);
    const int mid = g.h * 2, w = g.w * 2;
    xk_ink_begin(g);
    xk_ink_line(0, mid, w - 1, mid, XA(TUI_BLUE), 3);
    for (int x = 0; x < w; x++) {
        const int at = V.n_hist - 1 - (w - 1 - x) * EXP_RAD_HIST / w;
        if (at < 0 || !V.speed[at]) continue;
        int h = (int)lroundf(V.speed[at] / 100.0f / top * (mid - 1));
        if (!h) h = V.speed[at] > 0 ? 1 : -1;
        for (int d = 1; d <= abs(h); d++) xk_ink_dot(x, h > 0 ? mid - d : mid + d, h > 0 ? XB(TUI_GREEN) : XB(TUI_MAGENTA));
    }
    xk_ink_end(sf);
    xk_put_r(sf, in, in.x + 3, g.y, XA(TUI_GREEN), "%.0f", (double)MPH(top));
    xk_put_r(sf, in, in.x + 3, g.y + g.h / 2, LS_ATTR_DIM, "0");
    xk_put_r(sf, in, in.x + 3, g.y + g.h - 1, XA(TUI_MAGENTA), "%.0f", (double)MPH(top));
    tui_hline(sf, in, in.x, in.y + in.h - 1, in.w, '-', LS_ATTR_FAINT);
    xk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%s, a minute ago ", xk_speed_u());
    xk_put_r(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, " now");
}

/* The spectrum either side of the tone, newest on top. */
XP_PART falls(tui_surface *sf, tui_rect r)
{
    char t[24];
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "EVERY SPEED AT ONCE", "NEWEST ON TOP", TUI_BLUE);
    if (in.h < 4) return;
    const int cols = in.w < EXP_RAD_COLS ? in.w : in.w >= 2 * EXP_RAD_COLS ? 2 * EXP_RAD_COLS : EXP_RAD_COLS, x0 = in.x + (in.w - cols) / 2, mid = x0 + cols / 2;
    static const char RAMP[] = " .:-=+*#%@";
    static const uint8_t H[10] = {XA(TUI_BLUE), XA(TUI_BLUE), XA(TUI_CYAN), XA(TUI_CYAN), XB(TUI_CYAN), XB(TUI_GREEN), XB(TUI_YELLOW), XB(TUI_YELLOW), XB(TUI_RED), XB(TUI_WHITE)};
    for (int y = 0; y < in.h - 1; y++) {
        for (int x = 0; x < cols && y < V.n_wf; x++) {
            const int c = cols == EXP_RAD_COLS ? x : cols > EXP_RAD_COLS ? x / 2 : EXP_RAD_COLS / 2 + x - cols / 2;
            const char *p = c >= 0 && c < EXP_RAD_COLS ? strchr(RAMP, V.wf[y][c]) : NULL;
            const int k = p && *p ? (int)(p - RAMP) : 0;
            if (k) tui_put_char(sf, in, x0 + x, in.y + y, RAMP[k], H[k]);
        }
        tui_put_char(sf, in, mid, in.y + y, '|', XA(TUI_WHITE));
    }
    const int foot = in.y + in.h - 1;
    const float edge = V.span_mps * (cols < EXP_RAD_COLS ? (float)cols / EXP_RAD_COLS : 1);
    snprintf(t, sizeof(t), "%.0f %s away", (double)MPH(edge), xk_speed_u());
    xk_put(sf, in, x0, foot, XA(TUI_MAGENTA), "%s", t);
    xk_put_r(sf, in, x0 + cols, foot, XA(TUI_GREEN), "%.0f %s closer", (double)MPH(edge), xk_speed_u());
    xk_put(sf, in, mid, foot, LS_ATTR_DIM, "0");
    if (!V.n_wf) xk_put_c(sf, in, in.y + (in.h - 1) / 2, LS_ATTR_DIM, " Fills once the tone is heard ");
}

/* How far each kind of mover shifts the tone, there and back. */
XP_PART shifts(tui_surface *sf, tui_rect r)
{
    static const struct { float mps; const char *n; } M[] = {{1.34f, "walking"}, {3.6f, "running"}, {6.7f, "a bicycle"}, {13.4f, "a car in town"}, {29, "on the highway"}, {38, "the fastest it reads"}};
    char t[24];
    snprintf(t, sizeof(t), "Hz AT %.0f MHz", V.hz / 1e6);
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "WHAT MOVING DOES", t, TUI_GREEN);
    const int each = in.h >= 12 ? 2 : 1;
    for (int i = 0; i < 6 && i * each < in.h; i++) {
        static const uint8_t H[] = {TUI_CYAN, TUI_GREEN, TUI_GREEN, TUI_YELLOW, TUI_RED, TUI_MAGENTA};
        const float hz = 2 * M[i].mps * (float)V.hz / 299792458.0f;
        const int y = in.y + i * each, bx = in.x + 30, bw = in.w - 35;
        xk_put_r(sf, in, in.x + 8, y, XB(TUI_WHITE), "%.0f %s", (double)MPH(M[i].mps), xk_speed_u());
        xk_put(sf, in, in.x + 9, y, LS_ATTR_DIM, "%s", M[i].n);
        for (int x = 0; x < bw; x++) { const bool on = x <= (int)(hz / 240 * bw); tui_put_char(sf, in, bx + x, y, on ? '=' : '.', on ? XB(H[i]) : LS_ATTR_FAINT); }
        xk_put_r(sf, in, in.x + in.w, y, XB(TUI_WHITE), "%.0f", (double)hz);
    }
}

static void draw_radar(tui_surface *sf, tui_rect a, bool running)
{
    exp_rad_view(&V, false);
    tui_rect r[4];
    if (V.role != 2 || !V.rows) {
        static const xk_sec_t SEC[] = {{8, 0, 0}, {8, 1, 1}, {8, 1, 0}};
        xk_layout(a, SEC, 3, r);
        if (r[0].h) { if (V.role == 1) sender(sf, r[0], running); else speed_head(sf, r[0], running); }
        if (r[1].h) setup(sf, r[1], running, false);
        if (r[2].h) { if (V.role == 2 && running) falls(sf, r[2]); else shifts(sf, r[2]); }
        return;
    }
    static const xk_sec_t SEC[] = {{8, 0, 0}, {9, 2, 0}, {10, 3, 1}, {8, 0, 1}};
    xk_layout(a, SEC, xk_wide(a) ? 3 : 4, r);
    speed_head(sf, r[0], running);
    if (r[1].h) over_time(sf, r[1]);
    if (r[2].h) falls(sf, r[2]);
    if (!xk_wide(a) && r[3].h) setup(sf, r[3], running, false);
}
static uint32_t finds_radar(char *name, size_t n)
{
    /* Something started to move after five still seconds. */
    static uint32_t met;
    static int64_t last;
    static bool moving;
    exp_rad_view(&V, false);
    const int64_t now = esp_timer_get_time();
    const bool m = V.running && V.locked && !V.learning && V.hold_mps != 0 && V.mps != 0;
    if (m) { if (!moving) { met++; moving = true; } last = now; snprintf(name, n, "Something moves, %.1f %s", (double)fabsf(MPH(V.mps)), xk_speed_u()); }
    else if (moving && now - last > 5000000) moving = false;
    if (!V.running) { moving = false; }
    return met;
}
static int csv_radar(FILE *f)
{
    exp_rad_view(&V, false);
    fprintf(f, "seconds_ago,m_s_closer\n");
    for (int i = 0; i < V.n_hist; i++) fprintf(f, "%.2f,%.2f\n", (V.n_hist - 1 - i) * 0.256, V.speed[i] / 100.0);
    return V.n_hist;
}

static int keys_radar(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 1 || V.role == 1) return 0;
    out[0] = (ls_btn_t){"SPEEDS", V.wide ? "TO CARS" : "WALKING", 'w', V.wide, false};
    hues[0] = TUI_GREEN;
    return 1;
}
static void act_radar(char k) { if (k == 'w') exp_rad_wide(!V.wide); }

const exp_page_t exp_page_radar = { .id = "radar", .hue = TUI_GREEN, .draw = draw_radar, .keys = keys_radar, .act = act_radar, .finds = finds_radar, .csv = csv_radar };

/* ---------------------------------------------------------------- offset -- */

static bool have(void) { return V.locked && V.n_ppm > 0; }
static float now_ppm(void) { return V.n_ppm ? V.ppm[V.n_ppm - 1] : 0; }

XP_PART offset_head(tui_surface *sf, tui_rect r, bool running)
{
    char t[16];
    const bool any = have();
    const float v = V.mean_ready ? V.mean : now_ppm(), size = fabsf(v);
    const uint8_t hue = !any ? TUI_BLUE : size < 1 ? TUI_GREEN : size < 5 ? TUI_YELLOW : TUI_RED;
    const tui_rect in = xk_plate(sf, r, hue, "THIS CLOCK IS OFF BY", !running ? "OFF" : !V.locked ? "SEARCHING" : V.mean_ready ? "MEASURED" : "MEASURING",
                                 !running ? TUI_WHITE : V.mean_ready ? TUI_GREEN : TUI_YELLOW);
    if (in.h < 4) return;
    snprintf(t, sizeof(t), "%+.2f", (double)v);
    const int x = xk_big(sf, in, in.x, in.y, any ? t : "0.00", "ppm", hue) + 3;
    if (any) xk_kv(sf, in, x, in.y, "NOW", TUI_WHITE, "%+.0f Hz", (double)V.offset_hz);
    if (V.mean_n > 1) xk_kv(sf, in, x, in.y + 1, "SPREAD", TUI_WHITE, "%.3f ppm", (double)V.sd);
    if (any) xk_kv(sf, in, x, in.y + 2, "TONE", TUI_WHITE, "%.0f dBFS", (double)V.carrier_dbfs);
    if (in.h > 4) {
        int k = xk_kv(sf, in, in.x, in.y + 4, "CLOCK", TUI_CYAN, "%s", V.tcxo ? "TCXO" : "crystal") + 3;
        k = xk_kv(sf, in, k, in.y + 4, "SAVED", TUI_CYAN, "%+.3f ppm", (double)V.saved) + 3;
        xk_kv(sf, in, k, in.y + 4, "AT", TUI_WHITE, "%.1f MHz", V.hz / 1e6);
    }
    const char *no = exp_rad_why_not();
    if (in.h > 5) xk_put(sf, in, in.x, in.y + 5, no ? LS_ATTR_DIM : XB(TUI_GREEN), "%s", !running ? "Start it here and on the SX1262 board" : !V.locked ? "Looking 62 kHz either way for the tone" :
                         no ? no : "Steady: ready to apply");
}

static float dial_span(void)
{
    static const float S[] = {1, 2, 5, 10, 20, 50, 100};
    float m = fabsf(V.mean_ready ? V.mean : now_ppm());
    if (fabsf(now_ppm()) > m) m = fabsf(now_ppm());
    for (unsigned i = 0; i < 7; i++) if (m <= S[i] * 0.9f) return S[i];
    return 100;
}

XP_PART dial(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "SLOW OR FAST", NULL, 0);
    if (in.h < 6) return;
    const float span = have() ? dial_span() : 10;
    const int cx = in.w;
    int rad = in.w - 12, cy = in.h * 4 - 7;
    if (rad > cy - 5) rad = cy - 5;
    if (rad < 10) return;
    cy -= (cy - 5 - rad) / 2;
#define PT(v, R, X, Y) do { const double q_ = (v) / span * 1.25; X = cx + (int)lround(sin(q_) * (R)); Y = cy - (int)lround(cos(q_) * (R)); } while (0)
    xk_ink_begin(in);
    int x0, y0, x1, y1;
    for (int i = -200; i <= 200; i++) {
        const float v = span * i / 200, m = fabsf(v);
        PT(v, rad, x0, y0);
        xk_ink_dot(x0, y0, m < 1 ? XB(TUI_GREEN) : m < 5 ? XB(TUI_YELLOW) : XB(TUI_RED));
    }
    for (int i = -10; i <= 10; i++) {
        PT(span * i / 10, rad - 2, x0, y0); PT(span * i / 10, rad - (i % 5 ? 4 : 9), x1, y1);
        xk_ink_line(x0, y0, x1, y1, i % 5 ? XA(TUI_WHITE) : XB(TUI_WHITE), 1);
    }
    if (have()) {
        PT(now_ppm(), rad - 12, x1, y1); xk_ink_line(cx, cy, x1, y1, XA(TUI_CYAN), 3);
        if (V.mean_n) { PT(V.mean, rad - 8, x1, y1); xk_ink_line(cx, cy, x1, y1, XB(TUI_WHITE), 1); xk_ink_line(cx + 1, cy, x1, y1, XB(TUI_WHITE), 1); }
    }
    xk_ink_ring(cx, cy, 2, XB(TUI_WHITE), 1);
    xk_ink_end(sf);
    for (int i = -10; i <= 10; i += 5) {
        PT(span * i / 10, rad - 15, x0, y0);
        char t[12];
        snprintf(t, sizeof(t), i ? "%+g" : "%g", (double)(span * i / 10));
        xk_put(sf, in, in.x + x0 / 2 - (int)strlen(t) / 2, in.y + y0 / 4, XB(TUI_WHITE), "%s", t);
    }
#undef PT
    xk_put(sf, in, in.x, in.y + in.h - 1, XA(TUI_CYAN), "slow");
    xk_put_r(sf, in, in.x + in.w, in.y + in.h - 1, XA(TUI_CYAN), "fast");
    xk_put_c(sf, in, in.y + in.h - 1, LS_ATTR_DIM, have() ? "parts per million" : "No reading yet");
}

XP_PART history(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "HOW IT DRIFTS", V.n_ppm ? "LAST MINUTE" : NULL, TUI_CYAN);
    if (in.h < 4) return;
    if (V.n_ppm < 2) { xk_put_c(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "Fills as it measures"); return; }
    float lo = V.ppm[0], hi = lo;
    for (int i = 0; i < V.n_ppm; i++) { if (V.ppm[i] < lo) lo = V.ppm[i]; if (V.ppm[i] > hi) hi = V.ppm[i]; }
    if (hi - lo < 0.02f) { const float m = (hi + lo) / 2; lo = m - 0.01f; hi = m + 0.01f; }
    const tui_rect g = tui_rect_make(in.x + 8, in.y, in.w - 8, in.h);
    xk_ink_begin(g);
    int px = -1, py = 0;
    for (int i = 0; i < V.n_ppm; i++) {
        const int x = (int)((int64_t)i * (g.w * 2 - 1) / (V.n_ppm - 1)), y = (int)((hi - V.ppm[i]) / (hi - lo) * (g.h * 4 - 1));
        if (px >= 0) xk_ink_line(px, py, x, y, XB(TUI_CYAN), 1);
        px = x; py = y;
    }
    xk_ink_end(sf);
    xk_put_r(sf, in, in.x + 7, g.y, LS_ATTR_DIM, "%+.2f", (double)hi);
    xk_put_r(sf, in, in.x + 7, g.y + g.h - 1, LS_ATTR_DIM, "%+.2f", (double)lo);
}

/* What the error does to the bands people tune; before there is one, what
   a single part per million does. */
XP_PART costs(tui_surface *sf, tui_rect r)
{
    static const struct { float mhz; const char *n; } B[] = {{137.1f, "weather satellites"}, {162.55f, "weather radio"}, {433.92f, "sensors"}, {854, "P25 voice"}, {1090, "aircraft"}, {2450, "2.4 GHz"}};
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, have() ? "WHAT THAT COSTS" : "ONE PART PER MILLION IS", "Hz OFF", TUI_MAGENTA);
    const float v = !have() ? 1 : V.mean_ready ? V.mean : now_ppm();
    const int each = in.h >= 12 ? 2 : 1;
    for (int i = 0; i < 6 && i * each < in.h; i++) {
        const int y = in.y + i * each;
        xk_put_r(sf, in, in.x + 8, y, XB(TUI_WHITE), "%.2f", (double)B[i].mhz);
        xk_put(sf, in, in.x + 10, y, LS_ATTR_DIM, "%s", B[i].n);
        const float hz = v * B[i].mhz;
        const int bx = in.x + 30, bw = in.w - 38;
        const float most = have() ? 6000 : 2450;
        for (int x = 0; x < bw; x++) tui_put_char(sf, in, bx + x, y, x < (int)(fabsf(hz) / most * bw + 0.5f) ? '=' : '.', x < (int)(fabsf(hz) / most * bw + 0.5f) ? XB(xk_heat(fabsf(hz) / most) & 7) : LS_ATTR_FAINT);
        xk_put_r(sf, in, in.x + in.w, y, XB(TUI_WHITE), have() ? "%+.0f" : "%.0f", (double)hz);
    }
}

static void draw_offset(tui_surface *sf, tui_rect a, bool running)
{
    exp_rad_view(&V, true);
    tui_rect r[5];
    if (V.role != 2) {
        static const xk_sec_t SEC[] = {{8, 0, 0}, {8, 1, 1}, {8, 1, 0}};
        xk_layout(a, SEC, 3, r);
        if (r[0].h) { if (V.role == 1) sender(sf, r[0], running); else offset_head(sf, r[0], running); }
        if (r[1].h) setup(sf, r[1], running, true);
        if (r[2].h) costs(sf, r[2]);
        return;
    }
    const bool tall = !xk_wide(a) && a.h > 45;
    const xk_sec_t sec[] = {{8, 0, 0}, {(uint8_t)(tall ? 15 : 11), (uint8_t)(tall ? 1 : 3), 1}, {6, 1, 0}, {(uint8_t)(tall ? 14 : 8), 0, 0}, {(uint8_t)(have() ? 0 : 8), 0, 1}};
    xk_layout(a, sec, 5, r);
    if (r[0].h) offset_head(sf, r[0], running);
    if (r[1].h) dial(sf, r[1]);
    if (r[2].h) history(sf, r[2]);
    if (r[3].h) costs(sf, r[3]);
    if (r[4].h) setup(sf, r[4], running, true);
}
static int keys_offset(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 1) return 0;
    const char *no = exp_rad_why_not();
    out[0] = (ls_btn_t){"APPLY", V.tcxo ? "NO NEED" : no ? "NOT YET" : "SAVE IT", 'a', false, no != NULL};
    hues[0] = TUI_GREEN;
    return 1;
}
static void act_offset(char k)
{
    char t[72];
    if (k != 'a') return;
    exp_rad_apply(t, sizeof(t));
    xp_say("%s", t);
}
static int csv_offset(FILE *f)
{
    exp_rad_view(&V, true);
    fprintf(f, "seconds_ago,ppm\n");
    for (int i = 0; i < V.n_ppm; i++) fprintf(f, "%.2f,%.4f\n", (V.n_ppm - 1 - i) * 0.256, (double)V.ppm[i]);
    return V.n_ppm;
}

const exp_page_t exp_page_offset = { .id = "offset", .hue = TUI_CYAN, .draw = draw_offset, .keys = keys_offset, .act = act_offset, .csv = csv_offset };
