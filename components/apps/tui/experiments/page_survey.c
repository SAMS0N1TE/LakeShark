/* BAND SURVEY: the whole spectrum this radio reaches in one picture, the
 * stretch picked from it close up, and everything found by strength. A tap
 * on a peak is a frequency: open it in the receiver, keep it, or sweep that
 * stretch and nothing else. */
#include "exp_page.h"
#include "exp_views.h"
#include "../ls_motion.h"
#include "esp_attr.h"
#include <math.h>
#include <string.h>

static EXT_RAM_BSS_ATTR exp_sv_view_t V;
static EXT_RAM_BSS_ATTR exp_sv_chunk_t C[EXP_SV_CHUNKS];
static int s_n;
static uint32_t s_hz;            /* the frequency picked, 0 none */
static int s_chunk = -1;         /* the stretch shown close, -1 the strongest's */
static xk_list_t s_list, s_plan;
static tui_rect s_whole, s_close;

static const struct { uint16_t lo, hi; uint8_t hue; const char *name; } B[] = {
    {150, 156, TUI_YELLOW, "VHF land mobile"}, {156, 162, TUI_YELLOW, "Marine VHF"}, {162, 163, TUI_WHITE, "NOAA weather"},
    {163, 174, TUI_YELLOW, "Federal VHF"}, {174, 216, TUI_BLUE, "TV 7 to 13"}, {216, 225, TUI_GREEN, "220 MHz ham"},
    {225, 400, TUI_CYAN, "Military air"}, {400, 406, TUI_WHITE, "Balloons"}, {406, 420, TUI_YELLOW, "Federal UHF"},
    {420, 450, TUI_GREEN, "70 cm, ISM"}, {450, 470, TUI_YELLOW, "Business UHF"}, {470, 608, TUI_BLUE, "TV"},
    {608, 614, TUI_WHITE, "Radio astronomy"}, {614, 698, TUI_MAGENTA, "600 MHz phones"}, {698, 806, TUI_MAGENTA, "700 MHz phones"},
    {806, 824, TUI_YELLOW, "Trunked radio"}, {824, 849, TUI_MAGENTA, "Phones, up"}, {849, 869, TUI_YELLOW, "Trunked radio"},
    {869, 894, TUI_MAGENTA, "Phones, down"}, {894, 902, TUI_YELLOW, "Business 900"}, {902, 928, TUI_GREEN, "ISM, LoRa"},
    {928, 932, TUI_RED, "Pagers"}, {932, 960, TUI_BLUE, "Links, studio"}, {960, 1100, TUI_CYAN, "Aviation"}, {1500, 1525, TUI_CYAN, "Telemetry"},
    {1525, 1560, TUI_CYAN, "L band satellites"}, {1560, 1610, TUI_CYAN, "GPS and kin"}, {1610, 1627, TUI_CYAN, "Iridium"},
    {1627, 1700, TUI_CYAN, "Weather satellites"}, {1700, 1980, TUI_MAGENTA, "Phones"}, {1980, 2200, TUI_MAGENTA, "Phones"},
    {2200, 2300, TUI_CYAN, "Space links"}, {2300, 2400, TUI_GREEN, "13 cm ham, radio"}, {2400, 2484, TUI_GREEN, "WiFi, Bluetooth"},
    {2484, 2700, TUI_MAGENTA, "Broadband"},
};
#define BANDS ((int)(sizeof(B) / sizeof(B[0])))
static const char *band_name(uint32_t hz)
{
    const uint32_t m = hz / 1000000;
    for (int i = 0; i < BANDS; i++) if (m >= B[i].lo && m < B[i].hi) return B[i].name;
    return "";
}
static uint32_t bin_hz(const exp_sv_chunk_t *c, int b) { return c->lo_hz + (uint32_t)((uint64_t)(c->hi_hz - c->lo_hz) * (uint32_t)b / (EXP_SV_BINS - 1)); }
static int chunk_of(uint32_t hz)
{
    for (int i = 0; i < s_n; i++) if (hz >= C[i].lo_hz && hz <= C[i].hi_hz) return i;
    return -1;
}
static int shown(void)
{
    if (s_chunk >= 0 && s_chunk < s_n) return s_chunk;
    const int c = s_hz ? chunk_of(s_hz) : V.n_top ? chunk_of(V.top[0].hz) : V.cur;
    return c < 0 ? 0 : c;
}
static uint32_t picked_hz(void) { return s_hz ? s_hz : V.n_top ? V.top[0].hz : 0; }

XP_PART headline(tui_surface *sf, tui_rect r)
{
    char t[32], k[16];
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "SIGNALS FOUND", V.running ? "SWEEPING" : V.started ? "STOPPED" : "OFF", V.running ? TUI_GREEN : TUI_WHITE);
    if (in.h < 4) return;
    snprintf(t, sizeof(t), "%d", V.n_top);
    const int x = xk_big(sf, in, in.x, in.y, t, V.n_top == EXP_SV_TOP ? "or more" : NULL, TUI_CYAN) + 3;
    if (V.started) {
        xk_num(k, sizeof(k), (long)V.rows);
        xk_kv(sf, in, x, in.y, "SWEEPS", TUI_WHITE, "%s", k);
        xk_kv(sf, in, x, in.y + 1, "ROUND", TUI_WHITE, "%lu", (unsigned long)V.cycles + 1);
        xk_clock(t, sizeof(t), (int64_t)V.secs * 1000000);
        xk_kv(sf, in, x, in.y + 2, "FOR", V.running ? TUI_GREEN : TUI_WHITE, "%s", t);
    } else {
        double mhz = 0;
        for (int i = 0; i < s_n; i++) mhz += (C[i].hi_hz - C[i].lo_hz) / 1e6;
        xk_num(k, sizeof(k), lround(mhz));
        xk_put(sf, in, x, in.y, XB(TUI_WHITE), "%s MHz to walk", k);
        xk_put(sf, in, x, in.y + 1, LS_ATTR_DIM, "in %d stretches", s_n);
    }
    if (in.h > 4 && V.cur < s_n) {
        const int y = in.y + 4;
        uint32_t lo, hi;
        if (V.running) xk_put(sf, in, in.x, y, LS_ATTR_DIM, "Now %.0f to %.0f MHz, %s", C[V.cur].lo_hz / 1e6, C[V.cur].hi_hz / 1e6, band_name((C[V.cur].lo_hz / 2 + C[V.cur].hi_hz / 2)));
        else if (exp_sv_custom(&lo, &hi)) xk_put(sf, in, in.x, y, LS_ATTR_DIM, "Only %.0f to %.0f MHz", lo / 1e6, hi / 1e6);
        else xk_put(sf, in, in.x, y, LS_ATTR_DIM, "Counts what rises %d dB over the quiet", V.thresh_db);
    }
}

/* Every stretch side by side, each as wide as the next: the picture is of
   what was swept, not a ruler. */
static float roof(float peak, float least) { const float r = (floorf(peak / 10) + 1) * 10; return r > least ? r : least; }
XP_PART whole(tui_surface *sf, tui_rect r, int show)
{
    static EXT_RAM_BSS_ATTR float v[512], top[512];
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "ALL OF IT", V.running ? "PEAK SO FAR" : NULL, TUI_BLUE);
    s_whole = tui_rect_make(0, 0, 0, 0);
    if (in.h < 4 || !s_n) return;
    const tui_rect g = tui_rect_make(in.x, in.y, in.w, in.h - 2);
    int n = in.w * 2;
    if (n > 512) n = 512;
    for (int i = 0; i < n; i++) {
        const int c0 = i * s_n * EXP_SV_BINS / n, c1 = (i + 1) * s_n * EXP_SV_BINS / n;
        v[i] = top[i] = NAN;
        for (int k = c0; k < c1 || k == c0; k++) {
            const exp_sv_chunk_t *c = &C[k / EXP_SV_BINS];
            if (!c->rows) continue;
            const float p = c->peak[k % EXP_SV_BINS], w = c->now[k % EXP_SV_BINS];
            if (!isfinite(top[i]) || p > top[i]) top[i] = p;
            if (!isfinite(v[i]) || w > v[i]) v[i] = w;
        }
    }
    float most = -200;
    for (int i = 0; i < n; i++) if (isfinite(top[i]) && top[i] > most) most = top[i];
    if (most <= -200) xk_put_c(sf, g, g.y + g.h / 2, LS_ATTR_DIM, "%s", V.running ? "The first sweep is on its way" : "Not swept yet");
    xk_hills(sf, g, top, NULL, n, -122, roof(most, -80), 0);
    s_whole = g;
    const int y = g.y + g.h;
    tui_hline(sf, in, in.x, y, in.w, '-', LS_ATTR_FAINT);
    int free_x = in.x;
    for (int i = 0; i < s_n; i++) {
        const int x = in.x + i * in.w / s_n;
        const bool jump = !i || C[i].lo_hz != C[i - 1].hi_hz;
        if (jump) for (int yy = g.y; i && yy < y; yy++) tui_put_char(sf, in, x, yy, ':', LS_ATTR_FAINT);
        tui_put_char(sf, in, x, y, jump ? '+' : '\'', XA(jump ? TUI_WHITE : TUI_BLUE));
        if (x >= free_x && x + 5 <= in.x + in.w) free_x = xk_put(sf, in, x, y + 1, LS_ATTR_DIM, "%.0f", C[i].lo_hz / 1e6) + 2;
    }
    const int a = in.x + show * in.w / s_n, b = in.x + (show + 1) * in.w / s_n;
    for (int x = a; x < b || x == a; x++) tui_put_char(sf, in, x, y, '=', XB(TUI_YELLOW));
    if (V.running) tui_put_char(sf, in, in.x + (2 * V.cur + 1) * in.w / (2 * s_n), y, '^', XB(TUI_GREEN));
}

XP_PART close_up(tui_surface *sf, tui_rect r, int show)
{
    char t[40];
    const exp_sv_chunk_t *c = &C[show];
    s_close = tui_rect_make(0, 0, 0, 0);
    snprintf(t, sizeof(t), "%.0f TO %.0f MHz", c->lo_hz / 1e6, c->hi_hz / 1e6);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, t, band_name(c->lo_hz / 2 + c->hi_hz / 2), TUI_YELLOW);
    if (in.h < 5) return;
    if (!c->rows) {
        xk_put_c(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "%s", V.running ? "Its turn is coming" : "Not swept yet");
        return;
    }
    static float now[EXP_SV_BINS], peak[EXP_SV_BINS];
    float most = -200;
    for (int i = 0; i < EXP_SV_BINS; i++) { now[i] = c->now[i]; peak[i] = c->peak[i]; if (peak[i] > most) most = peak[i]; }
    const float lo = c->floor - 6, hi = roof(most, c->floor + 30);
    const tui_rect g = tui_rect_make(in.x + 5, in.y, in.w - 5, in.h - 3);
    xk_put_r(sf, in, g.x - 1, g.y, LS_ATTR_DIM, "%.0f", (double)hi);
    xk_put_r(sf, in, g.x - 1, g.y + g.h - 1, LS_ATTR_DIM, "%.0f", (double)lo);
    const int fy = g.y + g.h - 1 - (int)((c->floor + V.thresh_db - lo) / (hi - lo) * (float)(g.h - 1));
    for (int x = g.x; x < g.x + g.w; x += 2) tui_put_char(sf, g, x, fy, '-', XA(TUI_BLUE));
    xk_hills(sf, g, now, peak, EXP_SV_BINS, lo, hi, 0);
    s_close = g;
    /* How much of the time each part was up. */
    int y = g.y + g.h;
    static const char DUTY[] = " .:-=+*#";
    for (int x = 0; x < g.w; x++) {
        int d = 0;
        for (int b = x * EXP_SV_BINS / g.w; b <= (x + 1) * EXP_SV_BINS / g.w && b < EXP_SV_BINS; b++) if (c->duty[b] > d) d = c->duty[b];
        tui_put_char(sf, in, g.x + x, y, DUTY[d ? 1 + d * 6 / 100 : 0], XB(d > 80 ? TUI_RED : d > 25 ? TUI_YELLOW : TUI_GREEN));
    }
    xk_put(sf, in, in.x, y, LS_ATTR_DIM, "TIME");
    y++;
    tui_hline(sf, in, g.x, y, g.w, '-', LS_ATTR_FAINT);
    for (int k = 0; k <= 4; k++) {
        const int x = g.x + k * (g.w - 1) / 4;
        tui_put_char(sf, in, x, y, '+', XA(TUI_WHITE));
        const double m = (c->lo_hz + (double)(c->hi_hz - c->lo_hz) * k / 4) / 1e6;
        if (k == 4) xk_put_r(sf, in, x + 1, y + 1, LS_ATTR_DIM, "%.1f", m);
        else if (g.w >= 45 || !(k & 1)) xk_put(sf, in, k ? x - 2 : x, y + 1, LS_ATTR_DIM, "%.1f", m);
    }
    const uint32_t hz = picked_hz();
    if (hz >= c->lo_hz && hz <= c->hi_hz) {
        const int x = g.x + (int)((double)(hz - c->lo_hz) * (g.w - 1) / (c->hi_hz - c->lo_hz) + 0.5);
        tui_put_char(sf, in, x, y, '^', XB(TUI_YELLOW));
        xk_put(sf, in, x + 10 < in.x + in.w ? x + 1 : x - 9, g.y, XB(TUI_YELLOW), "%.3f", hz / 1e6);
        for (int yy = g.y; yy < g.y + g.h; yy++) {
            tui_cell *q = &sf->back[yy * sf->w + x];
            if (q->ch == ' ') { q->ch = '|'; q->attr = XA(TUI_YELLOW); }
        }
    }
}

/* Before the first sweep: the stretches there are, to pick one from, and who
   is on each. */
XP_PART plan(tui_surface *sf, tui_rect r, int show)
{
    char t[16];
    snprintf(t, sizeof(t), "%d", s_n);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "THE BANDS, MHz", t, TUI_YELLOW);
    if (in.h < 1) return;
    s_plan.sel = show;
    if (xk_list_fit(sf, &s_plan, in, s_n, in.h >= 2 * s_n ? 2 : 1, TUI_YELLOW)) s_chunk = s_plan.sel;
    for (int i = 0; i < s_n; i++) {
        tui_rect row;
        if (!xk_list_row(&s_plan, i, &row)) continue;
        const int lo = (int)(C[i].lo_hz / 1000000), hi = (int)((C[i].hi_hz + 999999) / 1000000);
        xk_put(sf, row, row.x, row.y, XB(TUI_WHITE), "%4d - %d", lo, hi);
        int x = row.x + 13, y = row.y;
        for (int b = 0; b < BANDS; b++) {
            if (B[b].hi <= lo || B[b].lo >= hi) continue;
            bool again = false;
            for (int k = 0; k < b; k++) if (B[k].hi > lo && B[k].lo < hi && !strcmp(B[k].name, B[b].name)) again = true;
            if (again) continue;
            const int w = (int)strlen(B[b].name);
            if (x + w > row.x + row.w) {
                if (y + 1 >= row.y + row.h) break;
                y++;
                x = row.x + 13;
            }
            x = xk_put(sf, row, x, y, XA(B[b].hue), "%s", B[b].name) + 2;
        }
        xk_list_mark(sf, &s_plan, i, TUI_YELLOW);
    }
}

XP_PART strongest(tui_surface *sf, tui_rect r)
{
    char a[12];
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "STRONGEST FIRST", V.n_top ? "dBm / TIME UP" : NULL, TUI_GREEN);
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    if (in.h < 1) return;
    if (!V.n_top) {
        xk_wrap(sf, in, in.y, in.h, LS_ATTR_DIM, V.running ? "Nothing over the quiet level yet. The first look only learns it." : "Nothing rose over the quiet level.");
        return;
    }
    const uint32_t hz = picked_hz();
    s_list.sel = -1;
    for (int i = 0; i < V.n_top; i++) if (V.top[i].hz == hz) s_list.sel = i;
    if (xk_list_fit(sf, &s_list, in, V.n_top, 1, TUI_GREEN)) { s_hz = V.top[s_list.sel].hz; s_chunk = -1; }
    for (int i = 0; i < V.n_top; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const exp_sv_top_t *p = &V.top[i];
        const uint8_t h = xk_heat((p->dbm + 115) / 60) & 7;
        xk_put(sf, row, row.x, row.y, XB(TUI_WHITE), "%9.3f", p->hz / 1e6);
        xk_put_r(sf, row, row.x + 14, row.y, XB(h), "%.0f", (double)p->dbm);
        xk_put_r(sf, row, row.x + 19, row.y, XB(p->duty > 0.8f ? TUI_RED : p->duty > 0.25f ? TUI_YELLOW : TUI_GREEN), "%.0f%%", (double)(p->duty * 100));
        xk_put(sf, row, row.x + 21, row.y, LS_ATTR_DIM, "%.*s", row.w - 28, band_name(p->hz));
        xk_age(a, sizeof(a), (int64_t)(V.secs > p->last_s ? V.secs - p->last_s : 0) * 1000000);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s", a);
        xk_list_mark(sf, &s_list, i, h);
    }
}

XP_PART came_up(tui_surface *sf, tui_rect r)
{
    char a[12];
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "CAME ON THE AIR", V.n_log ? "NEWEST FIRST" : NULL, TUI_MAGENTA);
    if (!V.n_log && in.h) xk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "%s", V.running ? "Nothing new yet" : "Nothing came up");
    for (int i = 0; i < V.n_log && i < in.h; i++) {
        xk_age(a, sizeof(a), (int64_t)(V.secs > V.log[i].t_s ? V.secs - V.log[i].t_s : 0) * 1000000);
        xk_put_r(sf, in, in.x + 5, in.y + i, LS_ATTR_DIM, "%s", a);
        xk_put(sf, in, in.x + 6, in.y + i, XB(TUI_MAGENTA), "%9.3f", V.log[i].hz / 1e6);
        xk_put_r(sf, in, in.x + 21, in.y + i, XA(TUI_WHITE), "%.0f", (double)V.log[i].dbm);
        xk_put(sf, in, in.x + 23, in.y + i, LS_ATTR_DIM, "%s", band_name(V.log[i].hz));
    }
}

XP_PART look(void)
{
    exp_sv_view(&V);
    s_n = exp_sv_chunks(C, EXP_SV_CHUNKS);
}

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    const int least = a.h < 20 ? 9 : 0;           /* a small panel: a list needs a view to itself */
    const xk_sec_t SEC[] = {{7, 0, 0}, {8, 2, 0}, {11, 4, 1}, {least ? least : 6, 3, 1}, {least ? least : 5, 1, 0}};
    static const xk_sec_t FRESH[] = {{7, 0, 0}, {7, 0, 0}, {8, 1, 1}, {0, 0, 1}, {0, 0, 0}};
    (void)running;
    tui_rect r[5];
    look();
    const int show = shown();
    xk_layout(a, V.started ? SEC : FRESH, 5, r);
    if (!xk_wide(a)) {
        int y = a.y;
        for (int i = 0; i < 5; i++) if (r[i].h) { r[i].y = y; y += r[i].h; }
    }
    s_whole = s_close = s_list.hit = s_plan.hit = tui_rect_make(0, 0, 0, 0);
    if (r[0].h) headline(sf, r[0]);
    if (r[1].h) whole(sf, r[1], show);
    if (r[2].h && !V.started) plan(sf, r[2], show);
    else if (r[2].h && show < s_n) close_up(sf, r[2], show);
    if (r[3].h) strongest(sf, r[3]);
    if (r[4].h) came_up(sf, r[4]);
}

/* What a plain receiver should open it as. */
static const char *mode_for(uint32_t hz)
{
    const uint32_t m = hz / 1000000;
    return m >= 88 && m < 108 ? "WFM" : m >= 225 && m < 400 ? "AM" : "NFM";
}
static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    uint32_t lo, hi;
    if (max < 3) return 0;
    const bool none = !picked_hz(), one = exp_sv_custom(&lo, &hi);
    out[0] = (ls_btn_t){one ? "ALL" : "ONLY", one ? "BANDS" : "THIS BAND", 'z', one, !s_n};
    out[1] = (ls_btn_t){"TUNE", "RECEIVER", 't', false, none};
    out[2] = (ls_btn_t){"SAVE", "FREQS", 'f', false, none};
    hues[0] = TUI_YELLOW; hues[1] = TUI_CYAN; hues[2] = TUI_BLUE;
    return 3;
}
static void act(char k)
{
    uint32_t lo, hi;
    const uint32_t hz = picked_hz();
    if (k == 'z') {
        if (exp_sv_custom(&lo, &hi)) exp_sv_range(0, 0);
        else if (s_n) exp_sv_range(C[shown()].lo_hz, C[shown()].hi_hz);
        s_chunk = -1;
        return;
    }
    if (!hz) return;
    if (k == 't') xp_tune(hz, mode_for(hz), band_name(hz));
    if (k == 'f') xp_save(hz, mode_for(hz), band_name(hz), "BAND SURVEY");
}
static bool key(ls_tk_t k, char ch)
{
    (void)ch;
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) {
        if (!s_n) return false;
        s_chunk = (shown() + (k == LS_TK_RIGHT ? 1 : s_n - 1)) % s_n;
        return true;
    }
    if (!V.started) {
        if (!s_n || !xk_list_move(&s_plan, k)) return false;
        s_chunk = s_plan.sel;
        return true;
    }
    if (!V.n_top || !xk_list_move(&s_list, k)) return false;
    s_hz = V.top[s_list.sel].hz;
    s_chunk = -1;
    return true;
}
static bool touch(int x, int y)
{
    if (s_whole.w && tui_rect_contains(s_whole, x, y)) { s_chunk = (x - s_whole.x) * s_n / s_whole.w; return true; }
    if (s_close.w && tui_rect_contains(s_close, x, y)) {
        /* The peak nearest the finger, not the bare place under it. */
        const int show = shown(), at = (x - s_close.x) * EXP_SV_BINS / s_close.w;
        int best = at;
        for (int b = at - 2; b <= at + 2; b++) if (b >= 0 && b < EXP_SV_BINS && C[show].peak[b] > C[show].peak[best]) best = b;
        s_hz = bin_hz(&C[show], best);
        s_chunk = show;
        return true;
    }
    if (!V.started && s_plan.hit.w && xk_list_touch(&s_plan, x, y)) { s_chunk = s_plan.sel; return true; }
    if (!xk_list_touch(&s_list, x, y)) return false;
    if (s_list.sel >= 0 && s_list.sel < V.n_top) { s_hz = V.top[s_list.sel].hz; s_chunk = -1; }
    return true;
}
static void enter(void) { s_hz = 0; s_chunk = -1; s_list = (xk_list_t){0}; }
static uint32_t finds(char *name, size_t n)
{
    exp_sv_view(&V);
    if (V.n_log) snprintf(name, n, "%.3f MHz, %.0f dBm", V.log[0].hz / 1e6, (double)V.log[0].dbm);
    return (uint32_t)V.n_top;
}
static int csv(FILE *f)
{
    int rows = 0;
    look();
    fprintf(f, "mhz,floor_dbm,peak_dbm,time_up_pct\n");
    for (int i = 0; i < s_n; i++) for (int b = 0; b < EXP_SV_BINS && C[i].rows; b++, rows++)
        fprintf(f, "%.4f,%d,%d,%u\n", bin_hz(&C[i], b) / 1e6, C[i].floor, C[i].peak[b], C[i].duty[b]);
    return rows;
}

const exp_page_t exp_page_survey = {
    .id = "survey", .hue = TUI_CYAN, .enter = enter, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .finds = finds, .csv = csv,
};
