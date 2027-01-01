/* P25 SITE FINDER: which P25 site is on the air here. The network code of
 * the picked channel large, the kinds of frame it sends as one stacked bar,
 * how clean they are, and every channel of the profile with what answered. */
#include "exp_page.h"
#include "exp_views.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static EXT_RAM_BSS_ATTR exp_p25_view_t V;
static EXT_RAM_BSS_ATTR exp_p25_ch_t C[EXP_P25_MAX];
static int s_n;
static uint32_t s_pick;               /* 0 follows the one with most frames, else the one in hand */
static xk_list_t s_list;
static char s_why[64];

/* What each kind of frame means to somebody finding a site. */
static const struct { const char *tag, *what; uint8_t hue; } TYPE[7] = {
    {"HDU", "call starts", TUI_YELLOW}, {"TDU", "call ends", TUI_WHITE}, {"LDU1", "voice", TUI_GREEN}, {"TSBK", "control", TUI_CYAN},
    {"LDU2", "voice", TUI_GREEN}, {"PDU", "data", TUI_MAGENTA}, {"TDULC", "call ends", TUI_WHITE},
};

XP_PART look(void) { exp_p25_view(&V); s_n = exp_p25_channels(C, EXP_P25_MAX); }
static int picked(void)
{
    int best = V.running && V.cur < s_n ? V.cur : 0;
    for (int i = 0; i < s_n; i++) if (s_pick && C[i].hz == s_pick) return i;
    for (int i = 0; i < s_n; i++) if (C[i].frames > C[best].frames) best = i;
    return best;
}
/* What a channel turned out to be. */
static const char *verdict(const exp_p25_ch_t *c, uint8_t *hue)
{
    *hue = TUI_WHITE;
    if (c->frames >= 3) {
        const bool control = c->type[3] * 2 > c->frames;
        *hue = control ? TUI_GREEN : TUI_YELLOW;
        return control ? "CONTROL CHANNEL" : "VOICE CHANNEL";
    }
    if (c->frames || c->syncs > 2) { *hue = TUI_YELLOW; return "WEAK P25"; }
    if (!c->measured) return "NOT LOOKED AT";
    if (c->peak > -100) { *hue = TUI_MAGENTA; return "NOT READABLE"; }
    return "QUIET";
}

XP_PART headline(tui_surface *sf, tui_rect r, int pick)
{
    char t[24], age[12];
    uint8_t hue;
    const exp_p25_ch_t *c = &C[pick];
    const char *v = verdict(c, &hue);
    snprintf(t, sizeof(t), "%.4f MHz", c->hz / 1e6);
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, t, v, hue);
    if (in.h < 4) return;
    const bool heard = c->nac_n[0] > 0;
    if (heard) snprintf(t, sizeof(t), "%03X", c->nac[0]);
    else snprintf(t, sizeof(t), "---");
    const int x = xk_big(sf, in, in.x, in.y, t, "NAC", heard ? TUI_CYAN : TUI_WHITE) + 3;
    if (c->label[0]) xk_put(sf, in, x, in.y, XB(TUI_WHITE), "%s", c->label);
    else xk_put(sf, in, x, in.y, LS_ATTR_DIM, "%s", in.x + in.w - x >= 24 ? "not named in the profile" : "no name for it");
    if (c->want >= 0) {
        const bool ok = heard && c->nac[0] == (unsigned)c->want;
        xk_kv(sf, in, x, in.y + 1, "PROFILE SAYS", ok ? TUI_GREEN : heard ? TUI_RED : TUI_WHITE, "%03X%s", (unsigned)c->want, ok ? ", a match" : heard ? ", not this" : "");
    } else if (c->nac_n[1]) xk_kv(sf, in, x, in.y + 1, "ALSO", TUI_YELLOW, "%03X", c->nac[1]);
    xk_age(age, sizeof(age), c->last_us < 0 ? -1 : esp_timer_get_time() - c->last_us);
    xk_kv(sf, in, x, in.y + 2, "LAST FRAME", TUI_WHITE, c->last_us < 0 ? "never" : "%s ago", age);
    if (in.h > 4) xk_level(sf, in, in.x, in.y + 4, in.w, V.running && pick == V.cur && V.have_now ? V.now : c->measured ? c->peak : NAN, -120, -40, TUI_CYAN);
    if (in.h > 5) {
        const exp_p25_ch_t *q = V.cur < s_n ? &C[V.cur] : c;
        if (V.running && !V.single) {
            const int k = xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "Listening on ");
            xk_put(sf, in, k, in.y + 5, XB(TUI_GREEN), "%.4f", q->hz / 1e6);
            xk_put_r(sf, in, in.x + in.w, in.y + 5, LS_ATTR_DIM, "%d of %d, round %d", V.cur + 1, s_n, V.pass + 1);
        } else xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", V.running ? "Staying on this one" : V.started ? "Stopped: what it found stays" : "Not listened to yet");
    }
}

/* The frames of a channel as one bar, each kind as long as its share. */
XP_PART frames(tui_surface *sf, tui_rect r, int pick)
{
    const exp_p25_ch_t *c = &C[pick];
    char t[16];
    xk_num(t, sizeof(t), (long)c->frames);
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "FRAMES IT SENDS", c->frames ? t : NULL, TUI_GREEN);
    if (in.h < 4) return;
    const int bh = in.h >= 11 ? 2 : 1;
    int x = in.x;
    uint32_t left = c->frames;
    int room = in.w;
    if (!c->frames) for (int i = 0; i < in.w; i++) tui_put_char(sf, in, in.x + i, in.y, '.', LS_ATTR_FAINT);
    for (int k = 0; k < 7 && left; k++) {
        if (!c->type[k]) continue;
        int w = (int)((uint64_t)room * c->type[k] / left);
        if (!w) w = 1;
        if (c->type[k] == left) w = room;
        const uint8_t face = TUI_ATTR(TUI_BLACK, TYPE[k].hue | TUI_BRIGHT);
        tui_fill(sf, tui_rect_make(x, in.y, w, bh), ' ', face);
        if (w > (int)strlen(TYPE[k].tag)) tui_put_str(sf, in, x + 1, in.y, TYPE[k].tag, face);
        x += w; room -= w; left -= c->type[k];
        if (room <= 0) break;
    }
    int y = in.y + bh + (in.h > 6);
    const bool two = in.h - (y - in.y) < 9;
    for (int k = 0; k < 7; k++) {
        const int col = two ? k % 2 : 0, row = two ? k / 2 : k, cw = two ? in.w / 2 : in.w;
        const int xx = in.x + col * cw, yy = y + row;
        if (yy >= in.y + in.h) break;
        const bool on = c->type[k] > 0;
        xk_put(sf, in, xx, yy, on ? XB(TYPE[k].hue) : LS_ATTR_FAINT, "%-5s", TYPE[k].tag);
        xk_put(sf, in, xx + 6, yy, on ? XA(TUI_WHITE) : LS_ATTR_FAINT, "%s", cw < 26 && !strncmp(TYPE[k].what, "call ", 5) ? TYPE[k].what + 5 : TYPE[k].what);
        xk_num(t, sizeof(t), (long)c->type[k]);
        xk_put_r(sf, in, xx + cw - 2, yy, on ? XB(TYPE[k].hue) : LS_ATTR_FAINT, "%s", t);
    }
    y += two ? 4 : 7;
    if (y < in.y + in.h && c->syncs) {
        const float good = 100.0f * (float)c->clean[0] / (float)c->syncs;
        int k = xk_kv(sf, in, in.x, y, "CLEAN", good > 80 ? TUI_GREEN : good > 40 ? TUI_YELLOW : TUI_RED, "%.0f%%", (double)good) + 2;
        k = xk_kv(sf, in, k, y, "MENDED", TUI_YELLOW, "%lu", (unsigned long)(c->clean[1] + c->clean[2])) + 2;
        xk_kv(sf, in, k, y, "NOT READ", c->bad ? TUI_RED : TUI_WHITE, "%lu", (unsigned long)c->bad);
    }
}

XP_PART channels(tui_surface *sf, tui_rect r, int pick)
{
    char t[24];
    snprintf(t, sizeof(t), "%d", s_n);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, V.single ? "ONE CHANNEL" : "THE PROFILE'S CHANNELS", s_n ? t : NULL, TUI_YELLOW);
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    if (in.h < 1) return;
    if (!s_n) {
        xk_put(sf, in, in.x, in.y, XB(TUI_YELLOW), "%s", s_why[0] ? s_why : "No control channels to look at");
        xk_wrap(sf, in, in.y + 1, in.h - 1, LS_ATTR_DIM, "It walks the control channels of p25_profile.txt on the SD card, or stays on the one frequency set in OPTIONS.");
        return;
    }
    s_list.sel = pick;
    if (xk_list_fit(sf, &s_list, in, s_n, in.h >= 2 * s_n ? 2 : 1, TUI_YELLOW)) s_pick = C[s_list.sel].hz;
    for (int i = 0; i < s_n; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const exp_p25_ch_t *c = &C[i];
        uint8_t hue;
        const char *v = verdict(c, &hue);
        xk_put(sf, row, row.x, row.y, XB(V.running && i == V.cur ? TUI_GREEN : TUI_WHITE), "%c%9.4f", V.running && i == V.cur ? '>' : ' ', c->hz / 1e6);
        if (c->nac_n[0]) xk_put(sf, row, row.x + 12, row.y, XB(TUI_CYAN), "%03X", c->nac[0]);
        else xk_put(sf, row, row.x + 12, row.y, LS_ATTR_FAINT, "---");
        xk_put(sf, row, row.x + 17, row.y, XB(hue), "%s", v);
        if (c->measured) xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%.0f dBm", (double)c->peak);
        if (row.h > 1) {
            xk_put(sf, row, row.x + 1, row.y + 1, LS_ATTR_DIM, "%s", c->label[0] ? c->label : "");
            if (c->frames) { xk_num(t, sizeof(t), (long)c->frames); xk_put_r(sf, row, row.x + row.w, row.y + 1, LS_ATTR_DIM, "%s frames", t); }
        }
        xk_list_mark(sf, &s_list, i, TUI_YELLOW);
    }
}

/* The start of every P25 frame: what the finder reads out of it. */
XP_PART anatomy(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "HOW EVERY FRAME STARTS", NULL, 0);
    if (in.h < 4) return;
    static const struct { const char *name, *shown, *says; uint8_t hue; } F[4] = {
        {"SYNC", "5575F5FF77FF", "it is P25", TUI_YELLOW}, {"NAC", "293", "the site", TUI_CYAN}, {"KIND", "7", "which one", TUI_GREEN}, {"THE REST", "...", "not kept", TUI_WHITE}};
    const int w[4] = {in.w * 34 / 100, in.w * 22 / 100, in.w * 25 / 100, in.w - in.w * 34 / 100 - in.w * 22 / 100 - in.w * 25 / 100};
    const int y = in.y + (in.h > 6 ? 1 : 0);
    for (int i = 0, x = in.x; i < 4; x += w[i++]) {
        const tui_rect c = tui_rect_make(x, y, w[i] - 1, 2);
        const uint8_t face = TUI_ATTR(TUI_BLACK, F[i].hue | (i < 3 ? TUI_BRIGHT : 0));
        tui_fill(sf, c, ' ', face);
        tui_put_str(sf, c, c.x + ((int)strlen(F[i].name) < c.w), c.y, F[i].name, face);
        tui_put_str(sf, c, c.x + ((int)strlen(F[i].shown) < c.w), c.y + 1, F[i].shown, face);
        const tui_rect under = tui_rect_make(x, y + 2, w[i], 1);
        xk_put(sf, under, x + 1, y + 2, LS_ATTR_DIM, "%s", F[i].says);
    }
}

/* No channel to look at: why, and what there would be to see. */
XP_PART none(tui_surface *sf, tui_rect a)
{
    static const xk_sec_t SEC[] = {{7, 0, 0}, {6, 1, 0}, {9, 1, 1}};
    tui_rect r[3];
    xk_layout(a, SEC, 3, r);
    memset(&C[0], 0, sizeof(C[0]));
    if (r[0].h) channels(sf, r[0], 0);
    if (r[1].h) anatomy(sf, r[1]);
    if (r[2].h) frames(sf, r[2], 0);
}

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    static const xk_sec_t SEC[] = {{8, 0, 0}, {6, 3, 1}, {8, 2, 0}, {6, 1, 1}};
    (void)running;
    tui_rect r[4];
    look();
    const int pick = picked();
    if (!s_n) { none(sf, a); return; }
    xk_layout(a, SEC, 4, r);
    if (!xk_wide(a)) {
        static const int ORDER[] = {0, 2, 3, 1};
        int y = a.y;
        for (int i = 0; i < 4; i++) if (r[ORDER[i]].h) { r[ORDER[i]].y = y; y += r[ORDER[i]].h; }
    }
    if (r[0].h) headline(sf, r[0], pick);
    if (r[1].h) channels(sf, r[1], pick);
    if (r[2].h) frames(sf, r[2], pick);
    if (r[3].h) {
        static EXT_RAM_BSS_ATTR float v[EXP_RATE_N];
        const float sum = exp_rate_read(&V.rate, esp_timer_get_time(), 1000000, v);
        char t[24];
        snprintf(t, sizeof(t), "%.0f IN A MINUTE", (double)sum);
        const bool idle = !V.running && sum <= 0;
        if (idle) anatomy(sf, r[3]);
        const tui_rect in = idle ? tui_rect_make(0, 0, 0, 0) : xk_plate(sf, r[3], TUI_BLUE, "FRAMES READ", sum > 0 ? t : NULL, TUI_BLUE);
        if (in.h > 1) xk_rate(sf, in, v, EXP_RATE_N, TUI_GREEN, "last minute", V.running ? "No frame read this minute" : "Not running");
    }
}

static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 4) return 0;
    out[0] = V.single ? (ls_btn_t){"ALL", "PROFILE", 'l', true, false} : (ls_btn_t){"STAY", "ON THIS", 'l', false, !s_n};
    out[1] = (ls_btn_t){"LISTEN", "P25 APP", 't', false, !s_n};
    out[2] = (ls_btn_t){"ADD", "TO PROFILE", 'p', false, !s_n};
    out[3] = (ls_btn_t){"SAVE", "FREQS", 'f', false, !s_n};
    hues[0] = TUI_GREEN; hues[1] = TUI_CYAN; hues[2] = TUI_YELLOW; hues[3] = TUI_BLUE;
    return 4;
}
static void act(char k)
{
    char name[32], said[80];
    if (!s_n) return;
    const exp_p25_ch_t *c = &C[picked()];
    if (c->label[0]) snprintf(name, sizeof(name), "%s", c->label);
    else if (c->nac_n[0]) snprintf(name, sizeof(name), "P25 site %03X", c->nac[0]);
    else snprintf(name, sizeof(name), "P25 %.4f", c->hz / 1e6);
    if (k == 'l') { exp_p25_only(V.single ? 0 : c->hz); s_pick = 0; }
    if (k == 't') xp_tune(c->hz, "P25", name);
    if (k == 'f') xp_save(c->hz, "P25", name, "P25 SITE FINDER");
    if (k == 'p') { exp_p25_add(c->hz, c->nac_n[0] ? c->nac[0] : -1, said, sizeof(said)); xp_say("%s", said); }
}
static bool key(ls_tk_t k, char ch)
{
    (void)ch;
    if (!s_n) return false;
    s_list.sel = picked();
    if (!xk_list_move(&s_list, k)) return false;
    s_pick = C[s_list.sel].hz;
    return true;
}
static bool touch(int x, int y)
{
    if (!xk_list_touch(&s_list, x, y)) return false;
    if (s_list.sel >= 0 && s_list.sel < s_n) s_pick = C[s_list.sel].hz;
    return true;
}
static void enter(void) { s_pick = 0; s_list = (xk_list_t){0}; exp_p25_load(s_why, sizeof(s_why)); }
static uint32_t finds(char *name, size_t n)
{
    uint32_t got = 0;
    look();
    for (int i = 0; i < s_n; i++) if (C[i].frames >= 3) { got++; snprintf(name, n, "NAC %03X on %.4f", C[i].nac[0], C[i].hz / 1e6); }
    return got;
}
static int csv(FILE *f)
{
    look();
    fprintf(f, "mhz,name,nac,nac_in_profile,frames,not_read,peak_dbm");
    for (int k = 0; k < 7; k++) fprintf(f, ",%s", TYPE[k].tag);
    fprintf(f, "\n");
    for (int i = 0; i < s_n; i++) {
        const exp_p25_ch_t *c = &C[i];
        fprintf(f, "%.4f,%s,", c->hz / 1e6, c->label);
        if (c->nac_n[0]) fprintf(f, "%03X", c->nac[0]);
        fprintf(f, ",");
        if (c->want >= 0) fprintf(f, "%03X", (unsigned)c->want);
        fprintf(f, ",%lu,%lu,", (unsigned long)c->frames, (unsigned long)c->bad);
        if (c->measured) fprintf(f, "%.0f", (double)c->peak);
        for (int k = 0; k < 7; k++) fprintf(f, ",%lu", (unsigned long)c->type[k]);
        fprintf(f, "\n");
    }
    return s_n;
}

const exp_page_t exp_page_p25site = {
    .id = "p25site", .hue = TUI_CYAN, .enter = enter, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .finds = finds, .csv = csv,
};
