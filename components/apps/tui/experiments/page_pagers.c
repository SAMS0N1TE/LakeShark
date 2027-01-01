/* PAGER RECON: every paging channel of the plan as a cell, coloured by what
 * was found on it and as tall as it is loud; the busiest ones by name; and
 * the picked one in full, to stay on, open in the receiver or keep. */
#include "exp_page.h"
#include "exp_views.h"
#include "../ls_motion.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static EXT_RAM_BSS_ATTR exp_pgr_view_t V;
static EXT_RAM_BSS_ATTR exp_pgr_ch_t C[EXP_PGR_MAX];
static int s_n;
static uint32_t s_pick;                 /* the channel picked; 0 follows the busiest */
static uint8_t s_rank[EXP_PGR_MAX];     /* those with something on them, busiest first */
static int s_ranked;
static xk_list_t s_list;
static EXT_RAM_BSS_ATTR tui_rect s_cell[EXP_PGR_MAX];

static const uint8_t KIND_HUE[4] = {TUI_WHITE, TUI_YELLOW, TUI_MAGENTA, TUI_GREEN};
static const char KIND_CH[4] = {'.', '~', 'F', 'P'};
static const char *const KIND_NAME[4] = {"QUIET", "CARRIER", "FLEX", "POCSAG"};

static uint64_t rank_of(const exp_pgr_ch_t *c)
{
    return (uint64_t)c->kind << 32 | (c->kind == EXP_PGR_POCSAG ? c->frames : c->kind == EXP_PGR_FLEX ? c->flex : c->hot);
}

XP_PART look(void)
{
    exp_pgr_view(&V);
    s_n = exp_pgr_channels(C, EXP_PGR_MAX);
    s_ranked = 0;
    for (int i = 0; i < s_n; i++) {
        if (C[i].kind == EXP_PGR_QUIET) continue;
        int at = s_ranked++;
        while (at && rank_of(&C[s_rank[at - 1]]) < rank_of(&C[i])) { s_rank[at] = s_rank[at - 1]; at--; }
        s_rank[at] = (uint8_t)i;
    }
}

static int picked(void)
{
    for (int i = 0; s_pick && i < s_n; i++) if (C[i].hz == s_pick) return i;
    return s_ranked ? s_rank[0] : s_n && !V.running ? 0 : V.cur < s_n ? V.cur : 0;
}

static float bad_pct(const exp_pgr_ch_t *c)
{
    const float bits = c->codewords * 32.0f;
    return bits > 0 ? 100.0f * (c->fixed + 2.0f * c->bad) / bits : NAN;
}

/* ------------------------------------------------------------------ parts */

XP_PART headline(tui_surface *sf, tui_rect r)
{
    char chip[24], t[24];
    if (!V.running) snprintf(chip, sizeof(chip), "%s", V.started ? "STOPPED" : "OFF");
    else if (V.single) snprintf(chip, sizeof(chip), "ONE CHANNEL");
    else if (!V.have_floor) snprintf(chip, sizeof(chip), "FIRST LOOK");
    else snprintf(chip, sizeof(chip), "PASS %d", V.pass);
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "PAGING CHANNELS IN USE", chip, V.running ? TUI_GREEN : TUI_WHITE);
    if (in.h < 4) return;
    const int live = V.n_kind[EXP_PGR_POCSAG] + V.n_kind[EXP_PGR_FLEX];
    snprintf(t, sizeof(t), "%d", live);
    int x = xk_big(sf, in, in.x, in.y, t, NULL, live ? TUI_GREEN : TUI_WHITE) + 2;
    xk_put(sf, in, x, in.y, XB(TUI_WHITE), "of %d", s_n);
    xk_put(sf, in, x, in.y + 1, LS_ATTR_DIM, "%s", V.plan);
    xk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, "%s", V.running ? "" : V.started ? "as it was left" : "not listened to yet");
    if (V.running) { xp_listened(t, sizeof(t)); xk_kv(sf, in, x, in.y + 2, "FOR", TUI_GREEN, "%s", t); }
    const int kx = in.x + in.w - 14;
    if (kx > x + 12) for (int k = EXP_PGR_POCSAG; k >= EXP_PGR_CARRIER; k--) {
        const int y = in.y + EXP_PGR_POCSAG - k;
        ls_plate_tab(sf, in, kx, y, KIND_NAME[k], KIND_HUE[k]);
        xk_put_r(sf, in, in.x + in.w, y, XB(TUI_WHITE), "%d", V.n_kind[k]);
    }
    const int y = in.y + 3;
    if (V.running) {
        xk_put(sf, in, in.x, y + (in.h > 4), LS_PLATE_LABEL, "%.4f", V.cur < s_n ? C[V.cur].hz / 1e6 : 0);
        xk_put(sf, in, in.x + 9, y + (in.h > 4), XB(V.listening ? TUI_GREEN : TUI_CYAN), "%s", V.listening ? V.tag : "LEVEL");
        xk_level(sf, in, in.x + 17, y + (in.h > 4), in.w - 17, V.have_now ? V.now : NAN, -120, -50, V.listening ? TUI_GREEN : TUI_CYAN);
    } else xk_put(sf, in, in.x, y + (in.h > 4), LS_ATTR_DIM, "%s", "POCSAG at 512, 1200 and 2400, and FLEX");
}

/* Cells in rows by band; the label is the frequency its row starts at. */
XP_PART grid(tui_surface *sf, tui_rect r, int pick)
{
    memset(s_cell, 0, sizeof(s_cell));
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "THE CHANNELS, MHz", V.text_on ? "TEXT SHOWN" : NULL, TUI_YELLOW);
    if (in.h < 3 || !s_n) return;
    const int lab = 9, room = in.w - lab;
    int per = s_n <= 16 ? 8 : room >= 60 ? 20 : room >= 39 ? 13 : 10;
    int cw = room / per;
    if (cw > 5) cw = 5;
    int rows = 0, gaps = 0, in_row = 0;
    for (int i = 0; i < s_n; i++) {
        const bool band = i && C[i].hz - C[i - 1].hz > 500000;
        if (!i || band || in_row == per) { rows++; in_row = 0; }
        if (band) gaps++;
        in_row++;
    }
    int ch = (in.h - gaps - 1) / rows;
    if (ch > 3) ch = 3;
    if (ch < 1) ch = 1;
    if (rows * ch + gaps > in.h) gaps = 0;
    int y = in.y - ch, x = 0;
    in_row = per;
    const float lo = V.have_floor ? V.floor : -112;
    for (int i = 0; i < s_n; i++) {
        const bool band = i && C[i].hz - C[i - 1].hz > 500000;
        if (!i || band || in_row == per) {
            y += ch + (band && gaps ? 1 : 0);
            x = in.x + lab;
            in_row = 0;
            if (y + ch > in.y + in.h) break;
            xk_put(sf, in, in.x, y, LS_ATTR_DIM, "%.4f", C[i].hz / 1e6);
        }
        const exp_pgr_ch_t *c = &C[i];
        s_cell[i] = tui_rect_make(x, y, cw, ch);
        const uint8_t hue = KIND_HUE[c->kind];
        if (c->kind != EXP_PGR_QUIET) {
            const uint8_t face = TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT);
            tui_fill(sf, tui_rect_make(x, y, cw - (cw > 2), 1), ' ', face);
            tui_put_char(sf, in, x + (cw > 2), y, KIND_CH[c->kind], face);
        } else tui_put_char(sf, in, x + (cw > 2), y, c->measured ? '.' : '-', LS_ATTR_FAINT);
        if (ch > 1) {
            float v[2] = {c->measured ? c->peak : NAN, c->measured ? c->peak : NAN};
            xk_hills(sf, tui_rect_make(x, y + 1, cw - (cw > 2), ch - 1), v, NULL, 2, lo, lo + 45, XA(c->kind == EXP_PGR_QUIET ? TUI_BLUE : hue));
        }
        if (V.running && i == V.cur) tui_put_char(sf, in, x + cw - 1, y, '<', XB(TUI_WHITE));
        x += cw;
        in_row++;
    }
    if (s_cell[pick].w) {
        const tui_rect b = s_cell[pick];
        for (int yy = b.y; yy < b.y + b.h; yy++) for (int xx = b.x; xx < b.x + b.w; xx++) {
            tui_cell *q = &sf->back[yy * sf->w + xx];
            q->attr = TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT);
        }
    }
    if (y + ch < in.y + in.h) {
        int k = in.x;
        for (int j = EXP_PGR_POCSAG; j >= EXP_PGR_CARRIER; j--) k = xk_put(sf, in, k, in.y + in.h - 1, XB(KIND_HUE[j]), "%c ", KIND_CH[j]), k = xk_put(sf, in, k, in.y + in.h - 1, LS_ATTR_DIM, "%s", KIND_NAME[j]) + 2;
        k = xk_put(sf, in, k, in.y + in.h - 1, LS_ATTR_DIM, ". quiet") + 2;
        if (!V.have_floor && k + 9 <= in.x + in.w) xk_put(sf, in, k, in.y + in.h - 1, LS_ATTR_DIM, "- not yet");
    }
}

XP_PART card(tui_surface *sf, tui_rect r, int pick)
{
    const exp_pgr_ch_t *c = &C[pick];
    char t[24], age[12];
    const tui_rect in = xk_plate(sf, r, KIND_HUE[c->kind], s_pick ? "THIS CHANNEL" : s_ranked ? "THE BUSIEST" : "CHANNEL",
                                 c->measured ? KIND_NAME[c->kind] : "NOT LOOKED AT", KIND_HUE[c->kind]);
    if (in.h < 3) return;
    snprintf(t, sizeof(t), "%.4f", c->hz / 1e6);
    const int x = xk_big(sf, in, in.x, in.y, t, "MHz", KIND_HUE[c->kind] == TUI_WHITE ? TUI_CYAN : KIND_HUE[c->kind]) + 3;
    if (x + 16 <= in.x + in.w) {
        if (c->tag[0]) xk_kv(sf, in, x, in.y, "RATE", TUI_WHITE, "%s", c->tag);
        if (c->measured) xk_kv(sf, in, x, in.y + 1, "PEAK", xk_heat((c->peak + 115) / 60) & 7, "%.0f dBm", (double)c->peak);
        xk_age(age, sizeof(age), c->last_us < 0 ? -1 : esp_timer_get_time() - c->last_us);
        xk_kv(sf, in, x, in.y + 2, "LAST", TUI_WHITE, c->last_us < 0 ? "never" : "%s ago", age);
    } else if (in.h > 6) {
        int k = in.x;
        if (c->tag[0]) k = xk_kv(sf, in, k, in.y + 6, "RATE", TUI_WHITE, "%s", c->tag) + 2;
        if (c->measured) k = xk_kv(sf, in, k, in.y + 6, "PEAK", xk_heat((c->peak + 115) / 60) & 7, "%.0f dBm", (double)c->peak) + 2;
        xk_age(age, sizeof(age), c->last_us < 0 ? -1 : esp_timer_get_time() - c->last_us);
        xk_kv(sf, in, k, in.y + 6, "LAST", TUI_WHITE, c->last_us < 0 ? "never" : "%s ago", age);
    }
    if (in.h < 5) return;
    const int y = in.y + 4;
    if (c->kind == EXP_PGR_POCSAG) {
        int k = in.x;
        xk_num(t, sizeof(t), c->frames);
        k = xk_kv(sf, in, k, y, "BATCHES", TUI_GREEN, "%s", t) + 2;
        k = xk_kv(sf, in, k, y, "PAGERS", TUI_GREEN, "%u%s", c->caps, c->caps_over ? "+" : "") + 2;
        k = xk_kv(sf, in, k, y, "PAGES", TUI_GREEN, "%lu", (unsigned long)c->pages) + 2;
        const float b = bad_pct(c);
        if (isfinite(b)) xk_kv(sf, in, k, y, "BAD BITS", b < 1 ? TUI_GREEN : b < 5 ? TUI_YELLOW : TUI_RED, "%.1f%%", (double)b);
    } else if (c->kind == EXP_PGR_FLEX) {
        const int k = xk_kv(sf, in, in.x, y, "FRAMES SEEN", TUI_MAGENTA, "%lu", (unsigned long)c->flex) + 2;
        xk_put(sf, in, k, y, LS_ATTR_DIM, "a FLEX network, named and not read");
    } else if (c->kind == EXP_PGR_CARRIER) xk_put(sf, in, in.x, y, LS_ATTR_DIM, "On the air %lu times, and not paging we know", (unsigned long)c->hot);
    else xk_put(sf, in, in.x, y, LS_ATTR_DIM, "%s", c->measured ? "Nothing over the noise here so far" : "Its turn comes once it runs");
}

XP_PART busiest(tui_surface *sf, tui_rect r, int pick)
{
    char t[16], age[12];
    snprintf(t, sizeof(t), "%d", s_ranked);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "BUSIEST FIRST", s_ranked ? t : NULL, TUI_YELLOW);
    if (in.h < 1) return;
    if (!s_ranked) {
        s_list.hit = tui_rect_make(0, 0, 0, 0);
        xk_wrap(sf, in, in.y, in.h, LS_ATTR_DIM, V.running && !V.have_floor ? "First pass: learning how loud quiet is on each channel." : V.running ? "Nothing over the noise yet." : "The channels with paging on them line up here.");
        return;
    }
    s_list.sel = -1;
    for (int i = 0; i < s_ranked; i++) if (s_rank[i] == pick) s_list.sel = i;
    if (xk_list_fit(sf, &s_list, in, s_ranked, 1, TUI_YELLOW)) s_pick = C[s_rank[s_list.sel]].hz;
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_ranked; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const exp_pgr_ch_t *c = &C[s_rank[i]];
        const uint8_t h = KIND_HUE[c->kind];
        xk_put(sf, row, row.x, row.y, XB(TUI_WHITE), "%9.4f", c->hz / 1e6);
        xk_put(sf, row, row.x + 11, row.y, XB(h), "%-7s", KIND_NAME[c->kind]);
        xk_put(sf, row, row.x + 19, row.y, XA(TUI_WHITE), "%-6s", c->tag);
        xk_num(t, sizeof(t), c->kind == EXP_PGR_POCSAG ? c->frames : c->kind == EXP_PGR_FLEX ? c->flex : c->hot);
        xk_put_r(sf, row, row.x + 33, row.y, XB(h), "%s", t);
        if (row.w > 44) xk_put_r(sf, row, row.x + 39, row.y, LS_ATTR_DIM, "%.0f", (double)c->peak);
        xk_age(age, sizeof(age), now - c->last_us);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s", age);
        if (i == s_list.sel) xk_list_mark(sf, &s_list, i, h);
    }
}

/* Before anything was heard: a pager with nothing on its screen, and what
   there is to hear. */
XP_PART beeper(tui_surface *sf, tui_rect r)
{
    static const char *const ART[] = {
        ".================================.",
        "|  .--------------------------.  |",
        "|  |                          |  |",
        "|  |                          |  |",
        "|  '--------------------------'  |",
        "|    (  )     (======)     (  )  |",
        "'================================'",
    };
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "WHAT PAGERS LISTEN FOR", NULL, 0);
    if (in.h < 3) return;
    int y = in.y;
    if (in.h >= 10) {
        const int x = in.x + (in.w - 34) / 2;
        y += (in.h - 10) / 3;
        for (int i = 0; i < 7; i++) xk_put(sf, in, x, y + i, XA(i > 0 && i < 5 ? TUI_WHITE : TUI_YELLOW), "%s", ART[i]);
        const tui_rect face = tui_rect_make(x + 4, y + 2, 26, 2);
        const uint8_t ink = TUI_ATTR(TUI_BLACK, TUI_GREEN);
        tui_fill(sf, face, ' ', ink);
        xk_put(sf, face, face.x + 1, y + 2, ink, "NO PAGES");
        xk_put(sf, face, face.x + 1, y + 3, ink, "0 of %d channels", s_n);
        y += 7 + (in.h >= 12);
    }
    static const struct { const char *name, *rates, *does; uint8_t hue; } K[] = {
        {"POCSAG", "512, 1200, 2400", "read, pagers counted", TUI_GREEN},
        {"FLEX", "1600 to 6400", "named, not read", TUI_MAGENTA},
        {"CARRIER", "anything else", "its level", TUI_YELLOW}};
    for (int i = 0; i < 3 && y < in.y + in.h; i++, y++) {
        ls_plate_tab(sf, in, in.x, y, K[i].name, K[i].hue);
        xk_put(sf, in, in.x + 10, y, XA(TUI_WHITE), "%s", K[i].rates);
        if (in.w >= 46) xk_put(sf, in, in.x + 27, y, LS_ATTR_DIM, "%s", K[i].does);
    }
}

XP_PART messages(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "MESSAGES", V.n_pages ? "NEWEST FIRST" : NULL, TUI_MAGENTA);
    if (in.h < 1) return;
    if (!V.n_pages) { xk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "None whole yet"); return; }
    for (int i = 0; i < V.n_pages && i < in.h; i++) {
        xk_put(sf, in, in.x, in.y + i, XB(TUI_CYAN), "%07lu", (unsigned long)V.page[i].cap);
        xk_put(sf, in, in.x + 8, in.y + i, XA(TUI_WHITE), "%s", V.page[i].text);
    }
}

XP_PART rate(tui_surface *sf, tui_rect r)
{
    static EXT_RAM_BSS_ATTR float v[EXP_RATE_N];
    char t[24], k[16];
    const float sum = exp_rate_read(&V.rate, esp_timer_get_time(), 10000000, v);
    xk_num(k, sizeof(k), (long)sum);
    snprintf(t, sizeof(t), "%s BATCHES", k);
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "PAGING TRAFFIC", sum > 0 ? t : NULL, TUI_GREEN);
    if (in.h > 1) xk_rate(sf, in, v, EXP_RATE_N, TUI_GREEN, "last 10 minutes", V.running ? "No POCSAG read in ten minutes" : "Not running");
}

/* ------------------------------------------------------------------- page */

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    (void)running;
    look();
    if (!s_n) return;
    const int pick = picked();
    const xk_sec_t scan[] = {{7, 0, 0}, {15, 1, 1}, {7, 0, 0}, {a.h < 20 ? 9 : 5, 3, 0}, {6, 1, 1}, {5, 1, 1}};
    const xk_sec_t fresh[] = {{7, 0, 0}, {15, 1, 1}, {7, 0, 0}, {5, 1, 0}, {0, 0, 1}, {0, 0, 1}};
    const bool idle = !V.started && !s_ranked;
    const xk_sec_t one[] = {{7, 0, 0}, {0, 0, 1}, {7, 0, 0}, {0, 0, 0}, {8, 3, 1}, {6, 2, 1}};
    tui_rect r[6];
    xk_layout(a, V.single ? one : idle ? fresh : scan, V.text_on || V.single ? 6 : 5, r);
    if (!xk_wide(a)) {
        static const int ORDER[] = {0, 1, 2, 3, 4, 5};
        int y = a.y;
        for (int i = 0; i < (V.text_on || V.single ? 6 : 5); i++) if (r[ORDER[i]].h) { r[ORDER[i]].y = y; y += r[ORDER[i]].h; }
    }
    memset(s_cell, 0, sizeof(s_cell));
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    if (r[0].h) headline(sf, r[0]);
    if (r[1].h) grid(sf, r[1], pick);
    if (r[2].h) card(sf, r[2], pick);
    if (r[3].h && idle) beeper(sf, r[3]);
    else if (r[3].h) busiest(sf, r[3], pick);
    if (r[4].h) rate(sf, r[4]);
    if ((V.text_on || V.single) && r[5].h) {
        if (V.text_on) messages(sf, r[5]);
        else {
            const tui_rect in = xk_plate(sf, r[5], TUI_MAGENTA, "MESSAGES", "OFF", TUI_WHITE);
            if (in.h) xk_wrap(sf, in, in.y, in.h, LS_ATTR_DIM, "Only counted. MESSAGE TEXT in OPTIONS shows them.");
        }
    }
}

static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 3) return 0;
    out[0] = V.single ? (ls_btn_t){"SCAN", "ALL", 'l', true, false} : (ls_btn_t){"STAY", "ON THIS", 'l', false, !s_n};
    out[1] = (ls_btn_t){"TUNE", "RECEIVER", 't', false, !s_n};
    out[2] = (ls_btn_t){"SAVE", "FREQS", 'f', false, !s_n};
    hues[0] = TUI_GREEN; hues[1] = TUI_CYAN; hues[2] = TUI_BLUE;
    return 3;
}
static void act(char k)
{
    if (!s_n) return;
    const exp_pgr_ch_t *c = &C[picked()];
    const char *mode = c->kind == EXP_PGR_POCSAG ? "POCSAG" : "NFM";
    char name[24];
    snprintf(name, sizeof(name), "%s %.4f", c->kind >= EXP_PGR_FLEX ? KIND_NAME[c->kind] : "PAGING", c->hz / 1e6);
    if (k == 'l') { exp_pgr_only(V.single ? 0 : c->hz); s_pick = 0; }
    if (k == 't') xp_tune(c->hz, mode, name);
    if (k == 'f') xp_save(c->hz, mode, name, "PAGER RECON");
}
static bool key(ls_tk_t k, char ch)
{
    (void)ch;
    if (!s_n || V.single) return false;
    int p = picked();
    if (k == LS_TK_LEFT && p > 0) p--;
    else if (k == LS_TK_RIGHT && p + 1 < s_n) p++;
    else if ((k == LS_TK_UP || k == LS_TK_DOWN) && s_ranked) {
        int at = 0;
        while (at < s_ranked && s_rank[at] != p) at++;
        if (at >= s_ranked) at = 0;
        else at = k == LS_TK_UP ? (at ? at - 1 : 0) : at + 1 < s_ranked ? at + 1 : at;
        p = s_rank[at];
    } else return false;
    s_pick = C[p].hz;
    return true;
}
static bool touch(int x, int y)
{
    for (int i = 0; i < s_n; i++) if (s_cell[i].w && tui_rect_contains(s_cell[i], x, y)) { s_pick = C[i].hz; return true; }
    if (!xk_list_touch(&s_list, x, y)) return false;
    if (s_list.sel >= 0 && s_list.sel < s_ranked) s_pick = C[s_rank[s_list.sel]].hz;
    return true;
}
static void enter(void) { s_pick = 0; s_list = (xk_list_t){0}; }
static uint32_t finds(char *name, size_t n)
{
    look();
    if (s_ranked) snprintf(name, n, "%s on %.4f MHz", KIND_NAME[C[s_rank[0]].kind], C[s_rank[0]].hz / 1e6);
    return (uint32_t)(V.n_kind[EXP_PGR_POCSAG] + V.n_kind[EXP_PGR_FLEX]);
}
static int csv(FILE *f)
{
    look();
    fprintf(f, "mhz,kind,rate,peak_dbm,batches,flex_frames,pagers,pages,bad_bits_pct,last_heard_s\n");
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_n; i++) {
        const exp_pgr_ch_t *c = &C[i];
        const float b = bad_pct(c);
        fprintf(f, "%.4f,%s,%s,", c->hz / 1e6, KIND_NAME[c->kind], c->tag);
        if (c->measured) fprintf(f, "%.0f", (double)c->peak);
        fprintf(f, ",%lu,%lu,%u,%lu,", (unsigned long)c->frames, (unsigned long)c->flex, c->caps, (unsigned long)c->pages);
        if (isfinite(b)) fprintf(f, "%.2f", (double)b);
        if (c->last_us >= 0) fprintf(f, ",%ld\n", (long)((now - c->last_us) / 1000000));
        else fprintf(f, ",\n");
    }
    return s_n;
}

const exp_page_t exp_page_pagers = {
    .id = "pagers", .hue = TUI_GREEN, .enter = enter, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .finds = finds, .csv = csv,
};
