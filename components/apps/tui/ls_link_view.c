#include "ls_link_view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_ble_names.h"
#include "ls_braille.h"
#include "ls_calls.h"
#include "ls_drag_scroll.h"
#include "ls_hills.h"
#include "ls_rterm_log.h"

#define HUE(c) ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define INK(c) HUE((c) | TUI_BRIGHT)

static int right(tui_surface *sf, tui_rect r, int y, const char *s, uint8_t at)
{
    const int x = r.x + r.w - (int)strlen(s);
    tui_put_str(sf, r, x, y, s, at);
    return x;
}
static bool in(tui_rect r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
static float part(int rssi) { return rssi <= -100 ? 0 : rssi >= -30 ? 1 : (rssi + 100) / 70.0f; }
static uint8_t level_hue(int rssi)
{
    return rssi >= -55 ? TUI_GREEN | TUI_BRIGHT : rssi >= -70 ? TUI_YELLOW | TUI_BRIGHT : TUI_RED | TUI_BRIGHT;
}
static uint8_t own_hue(const char *s, int n)
{
    static const uint8_t H[] = { TUI_CYAN | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT, TUI_MAGENTA | TUI_BRIGHT,
                                 TUI_GREEN | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT, TUI_RED | TUI_BRIGHT };
    uint32_t h = 2166136261u;
    for (int i = 0; i < n && s[i]; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return H[(h >> 8) % (sizeof(H) / sizeof(H[0]))];
}

/* ------------------------------------------------ a canvas of braille dots -- */

#define CW 124
#define CH 40
EXT_RAM_BSS_ATTR static uint8_t s_bit[CH][CW], s_ink[CH][CW];
static int s_cw, s_ch;

static void canvas(int w, int h)
{
    s_cw = w > CW ? CW : w < 0 ? 0 : w;
    s_ch = h > CH ? CH : h < 0 ? 0 : h;
    for (int y = 0; y < s_ch; y++) memset(s_bit[y], 0, (size_t)s_cw);
}
static void dot(int x, int y, uint8_t hue)
{
    if (x < 0 || y < 0 || x >= s_cw * 2 || y >= s_ch * 4) return;
    s_bit[y / 4][x / 2] |= ls_braille_dot((unsigned)(3 - (y & 3)), x & 1);
    s_ink[y / 4][x / 2] = hue;
}
static void stroke(int x0, int y0, int x1, int y1, uint8_t hue)
{
    const int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int e = dx + dy;
    for (int guard = 0; guard < 2000; guard++) {
        dot(x0, y0, hue);
        if (x0 == x1 && y0 == y1) return;
        const int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}
static void canvas_out(tui_surface *sf, tui_rect r)
{
    ls_ink_keep(r);
    for (int y = 0; y < s_ch; y++)
        for (int x = 0; x < s_cw; x++)
            if (s_bit[y][x]) ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | s_bit[y][x]), HUE(s_ink[y][x]));
}

/* Names beside or over lines: a taken cell is not written twice. */
EXT_RAM_BSS_ATTR static uint8_t s_used[CH][CW];
static void names_clear(void) { memset(s_used, 0, sizeof(s_used)); }
static bool name_put(tui_surface *sf, tui_rect r, int x, int y, int most, const char *s, uint8_t at, tui_rect *took)
{
    int n = (int)strlen(s);
    if (n > most) n = most;
    if (x + n > r.w) x = r.w - n;
    if (x < 0) x = 0;
    if (n < 1 || y < 0 || y >= r.h || y >= CH || x + n > CW) return false;
    for (int i = x > 0 ? x - 1 : 0; i < x + n + 1 && i < CW; i++) if (s_used[y][i]) return false;
    for (int i = x; i < x + n; i++) s_used[y][i] = 1;
    char t[36];
    snprintf(t, sizeof(t), "%.*s", n, s);
    tui_put_str(sf, r, r.x + x, r.y + y, t, at);
    if (took) *took = tui_rect_make(r.x + x, r.y + y, n, 1);
    return true;
}

/* ------------------------------------------------------- what the scans said -- */

#define NETS 24
#define SCANS 60
typedef struct { char ssid[33]; uint8_t ch; uint8_t hue; int8_t lv[SCANS]; } net_t;
EXT_RAM_BSS_ATTR static net_t s_net[NETS];
EXT_RAM_BSS_ATTR static uint32_t s_at[SCANS];
static int s_nets;
static uint32_t s_scans, s_rev;

bool ls_link_feed(const ls_wireless_snapshot_t *v)
{
    if (!v->scan_revision || v->scan_revision == s_rev) return true;
    s_rev = v->scan_revision;
    const unsigned at = s_scans++ % SCANS;
    s_at[at] = v->scan_ms;
    for (int i = 0; i < s_nets; i++) s_net[i].lv[at] = 0;
    for (int i = 0; i < v->ap_count; i++) {
        const ls_wireless_ap_t *a = &v->aps[i];
        int k = 0;
        while (k < s_nets && (s_net[k].ch != (uint8_t)a->channel || strcmp(s_net[k].ssid, a->ssid))) k++;
        if (k == s_nets) {
            if (s_nets == NETS) {              /* the one gone longest makes room */
                int worst = -1;
                k = 0;
                for (int j = 0; j < NETS; j++) {
                    int gone = 0;
                    while (gone < SCANS && !s_net[j].lv[(at + SCANS - gone) % SCANS]) gone++;
                    if (gone > worst) { worst = gone; k = j; }
                }
            } else s_nets++;
            memset(&s_net[k], 0, sizeof(s_net[k]));
            snprintf(s_net[k].ssid, sizeof(s_net[k].ssid), "%s", a->ssid);
            s_net[k].ch = (uint8_t)a->channel;
            s_net[k].hue = own_hue(a->ssid, 32);
        }
        s_net[k].lv[at] = (int8_t)(a->rssi ? a->rssi : -1);
    }
    return true;
}

/* ------------------------------------------------------------------- the air -- */

typedef struct { tui_rect r; int ap; } hit_t;
EXT_RAM_BSS_ATTR static hit_t s_air_hit[LS_WIRELESS_APS * 2];
static int s_air_hits;

static void air_hit(tui_rect r, int ap)
{
    if (s_air_hits < (int)(sizeof(s_air_hit) / sizeof(s_air_hit[0]))) s_air_hit[s_air_hits++] = (hit_t){r, ap};
}
int ls_link_air_touch(int col, int row)
{
    int near = -1, best = 99;
    for (int i = 0; i < s_air_hits; i++) {
        const tui_rect r = s_air_hit[i].r;
        if (row < r.y - 1 || row > r.y + r.h || col < r.x - 1 || col > r.x + r.w) continue;
        const int d = abs(row - r.y) * 2 + (in(r, col, row) ? 0 : 1);
        if (d < best) { best = d; near = s_air_hit[i].ap; }
    }
    return near;
}

/* Every network is an arch as wide as its 20 MHz and as high as it is
   strong, its name on top; the one picked stands filled. */
void ls_link_air(tui_surface *sf, tui_rect a, const ls_wireless_snapshot_t *v, int selected)
{
    s_air_hits = 0;
    /* Before the first scan the one network known is the one it is on. */
    const bool mine = !v->ap_count && v->wifi_connected && v->wifi_signal && v->channel > 0;
    if (mine) {
        EXT_RAM_BSS_ATTR static ls_wireless_snapshot_t own;
        own = *v;
        own.ap_count = 1;
        own.aps[0] = (ls_wireless_ap_t){.rssi = v->wifi_rssi, .channel = v->channel, .secure = true, .saved = true};
        snprintf(own.aps[0].ssid, sizeof(own.aps[0].ssid), "%s", v->ssid);
        v = &own;
        selected = 0;
    }
    int on[15] = {0}, high[24], highs = 0;
    float load[3] = {0};
    for (int i = 0; i < v->ap_count; i++) {
        const int c = v->aps[i].channel;
        if (c >= 1 && c <= 14) {
            on[c]++;
            for (int k = 0; k < 3; k++) {
                const int d = abs(c - (1 + 5 * k));
                if (d < 5) load[k] += (5 - d) * (part(v->aps[i].rssi) + 0.05f);
            }
        } else if (c > 14) {
            int k = 0;
            while (k < highs && high[k] != c) k++;
            if (k == highs && highs < 24) high[highs++] = c;
        }
    }
    for (int i = 1; i < highs; i++) for (int k = i; k > 0 && high[k - 1] > high[k]; k--) { int t = high[k]; high[k] = high[k - 1]; high[k - 1] = t; }
    const int quiet = load[0] <= load[1] && load[0] <= load[2] ? 1 : load[2] <= load[1] ? 11 : 6;
    char t[56];
    if (mine) snprintf(t, sizeof(t), "AIR / ONLY YOUR NETWORK SO FAR");
    else if (v->ap_count) snprintf(t, sizeof(t), "AIR / CHANNEL %d IS QUIETEST", quiet);
    else snprintf(t, sizeof(t), "AIR");
    ls_panel_box(sf, a, t, TUI_YELLOW);
    const tui_rect g = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 3);
    if (g.w < 20 || g.h < 3) return;
    if (!v->ap_count) {
        ls_dither_label(sf, g, g.h / 2, v->busy ? "Listening on every channel" : v->wifi_available ? "Wi-Fi is on, nothing scanned" : "Wi-Fi is off", INK(TUI_WHITE));
        return;
    }
    /* 5 GHz gets room by the channels in use there; none, none. */
    int hw = highs ? highs * 5 + 2 : 0;
    if (hw > g.w / 2) hw = g.w / 2;
    const int lw = g.w - hw, base = g.h * 4 - 1;
    #define AT(c) (((c) + 1) * (lw - 1) * 2 / 16)
    int order[LS_WIRELESS_APS];
    for (int i = 0; i < v->ap_count; i++) {
        int k = i;
        for (; k > 0 && v->aps[order[k - 1]].rssi < v->aps[i].rssi; k--) order[k] = order[k - 1];
        order[k] = i;
    }
    canvas(g.w, g.h);
    names_clear();
    for (int i = 0; i < g.w * 2; i += 6) dot(i, base, TUI_CYAN);
    for (int o = v->ap_count - 1; o >= -1; o--) {
        const int i = o >= 0 ? order[o] : selected;
        if (i < 0 || i >= v->ap_count || (o >= 0 && i == selected)) continue;
        const ls_wireless_ap_t *p = &v->aps[i];
        const uint8_t hue = own_hue(p->ssid, 32);
        const int top = base - (int)(part(p->rssi) * (base - 4));
        if (p->channel >= 1 && p->channel <= 14) {
            const int c = AT(p->channel), half = (lw - 1) * 2 * 2 / 16;
            int py = base;
            for (int x = -half; x <= half; x++) {
                const float u = (float)x / half, u4 = u * u * u * u;
                const int y = top + (int)((base - top) * u4);
                stroke(c + x - (x > -half), py, c + x, y, hue);
                if (i == selected) for (int q = y; q <= base; q += 2) dot(c + x, q + ((c + x) & 1), hue);
                py = y;
            }
        } else if (p->channel > 14) {
            int k = 0;
            while (k < highs - 1 && high[k] != p->channel) k++;
            const int step = (hw - 2) * 2 / highs, x0 = (lw + 2) * 2 + k * step, x1 = x0 + (step > 4 ? step - 3 : step);
            stroke(x0, base, x0, top, hue); stroke(x0, top, x1, top, hue); stroke(x1, top, x1, base, hue);
            if (i == selected) for (int x = x0; x <= x1; x++) for (int q = top; q <= base; q += 2) dot(x, q + (x & 1), hue);
        }
    }
    if (hw) for (int y = 0; y < g.h * 4; y += 3) dot(lw * 2 + 1, y, TUI_CYAN);
    canvas_out(sf, g);
    for (int o = -1; o < v->ap_count; o++) {
        const int i = o < 0 ? selected : order[o];
        if (i < 0 || i >= v->ap_count || (o >= 0 && i == selected)) continue;
        const ls_wireless_ap_t *p = &v->aps[i];
        const bool low = p->channel <= 14;
        int c, most = low ? 12 : 9;
        if (low) c = AT(p->channel) / 2;
        else {
            int k = 0;
            while (k < highs - 1 && high[k] != p->channel) k++;
            c = lw + 2 + (k * 2 + 1) * (hw - 2) / highs / 2;
        }
        int n = (int)strlen(p->ssid), y = (base - (int)(part(p->rssi) * (base - 4))) / 4 - 1;
        if (n > most) n = most;
        if (y < 0) y = 0;
        tui_rect took;
        const uint8_t at = i == selected ? ls_ink_hue(TUI_ATTR(TUI_BLACK, own_hue(p->ssid, 32))) : HUE(own_hue(p->ssid, 32));
        for (; y < g.h - 1; y++)
            if (name_put(sf, g, c - n / 2, y, most, p->ssid[0] ? p->ssid : "(hidden)", at, &took)) { air_hit(took, i); break; }
    }
    const int ay = a.y + a.h - 2;
    for (int c = 1; c <= 13; c++) {
        if (lw < 44 && c % 5 != 1) continue;
        snprintf(t, sizeof(t), "%d", c);
        const bool ours = v->wifi_connected && c == v->channel;
        tui_put_str(sf, a, g.x + AT(c) / 2 - (c > 9), ay, t, ours ? ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)) :
                    c == quiet ? INK(TUI_GREEN) : on[c] ? INK(TUI_YELLOW) : LS_ATTR_DIM);
    }
    for (int k = 0; k < highs; k++) {
        const int w = (hw - 2) / highs;
        if (w < 4 && (k & 1)) continue;
        snprintf(t, sizeof(t), "%d", high[k]);
        tui_put_str(sf, a, g.x + lw + 2 + k * (hw - 2) / highs, ay, t,
                    v->wifi_connected && high[k] == v->channel ? ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)) : INK(TUI_YELLOW));
    }
    if (hw >= 7) {
        int up = 0;
        for (int i = 0; i < v->ap_count; i++) up += v->aps[i].channel > 14;
        char five[20];
        snprintf(five, sizeof(five), " %d on 5 GHz ", up);
        const int n = (int)strlen(five);
        tui_put_str(sf, a, a.x + a.w - 1 - n, a.y, five, INK(TUI_CYAN));
    }
    #undef AT
}

/* ------------------------------------------------------- strength over time -- */

typedef struct { const char *name; uint8_t hue; int y; bool lit; int ap; } end_t;

/* The lines' names at their right ends, the picked one first. */
static void ends(tui_surface *sf, tui_rect r, end_t *e, int n)
{
    names_clear();
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            if (e[i].lit != (pass == 0)) continue;
            const uint8_t at = e[i].lit ? ls_ink_hue(TUI_ATTR(TUI_BLACK, e[i].hue)) : HUE(e[i].hue);
            for (int d = 0; d < r.h; d++) {
                const int y = e[i].y + (d & 1 ? (d + 1) / 2 : -d / 2);
                tui_rect took;
                if (y >= 0 && y < r.h && name_put(sf, r, 0, y, r.w, e[i].name, at, &took)) { if (e[i].ap >= 0) air_hit(took, e[i].ap); break; }
            }
        }
}

static void scale(tui_surface *sf, tui_rect a, tui_rect g, int top, int bottom, const char *left)
{
    char t[16];
    snprintf(t, sizeof(t), "%4d", top);
    tui_put_str(sf, a, a.x + 1, g.y, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), "%4d", bottom);
    tui_put_str(sf, a, a.x + 1, g.y + g.h - 1, t, LS_ATTR_DIM);
    tui_put_str(sf, a, g.x, a.y + a.h - 2, left, LS_ATTR_DIM);
    tui_put_str(sf, a, g.x + g.w - 3, a.y + a.h - 2, "now", LS_ATTR_DIM);
}

void ls_link_trend(tui_surface *sf, tui_rect a, const ls_wireless_snapshot_t *v, int selected)
{
    const char *pick = selected >= 0 && selected < v->ap_count ? v->aps[selected].ssid : "";
    const int pick_ch = selected >= 0 && selected < v->ap_count ? v->aps[selected].channel : 0;
    const int n = s_scans < SCANS ? (int)s_scans : SCANS;
    char t[64];
    const unsigned newest = (s_scans - 1u) % SCANS, oldest = (s_scans - (unsigned)n) % SCANS;
    uint32_t span = n ? v->now_ms - s_at[oldest] : 0;
    if (span < 60000u) span = 60000u;
    snprintf(t, sizeof(t), "STRENGTH / %d SCAN%s", n, n == 1 ? "" : "S");
    ls_panel_box(sf, a, t, TUI_CYAN);
    const int nw = a.w >= 90 ? 18 : a.w >= 44 ? 13 : 9;
    const tui_rect g = tui_rect_make(a.x + 6, a.y + 1, a.w - 8 - nw, a.h - 3);
    if (g.w < 8 || g.h < 2) return;
    if (!n) {                /* no scan: the link it is on, a reading a second */
        const ls_wireless_history_t *h = &v->history;
        float lv[LS_WIRELESS_SAMPLES];
        int m = 0;
        for (unsigned i = 0; i < h->count && i < LS_WIRELESS_SAMPLES; i++) {
            const ls_wireless_sample_t *s = &h->samples[(h->next + LS_WIRELESS_SAMPLES - (h->count < LS_WIRELESS_SAMPLES ? h->count : LS_WIRELESS_SAMPLES) + i) % LS_WIRELESS_SAMPLES];
            if (s->valid & LS_WIRELESS_WIFI_VALID) lv[m++] = s->wifi;
        }
        if (m < 2) { ls_dither_label(sf, tui_rect_make(a.x + 1, g.y, a.w - 2, g.h), g.h / 2, v->wifi_available ? "Wi-Fi is on, nothing scanned" : "Wi-Fi is off", INK(TUI_WHITE)); return; }
        ls_hills(sf, g, lv, NULL, m, -95, -30, 0);
        snprintf(t, sizeof(t), "%d s ago", m);
        scale(sf, a, g, -30, -95, t);
        snprintf(t, sizeof(t), "%.*s", nw, v->ssid);
        tui_put_str(sf, a, g.x + g.w + 1, g.y, t, INK(TUI_GREEN));
        snprintf(t, sizeof(t), "%d dBm", (int)lv[m - 1]);
        tui_put_str(sf, a, g.x + g.w + 1, g.y + 1, t, INK(TUI_WHITE));
        return;
    }
    canvas(g.w, g.h);
    const int W = s_cw * 2 - 1, H = s_ch * 4 - 1;
    #define YY(lv) (H - ((lv) + 95 < 0 ? 0 : (lv) + 95 > 65 ? H : ((lv) + 95) * H / 65))
    end_t e[NETS];
    int en = 0;
    /* As many lines as names have room, the strongest first. */
    const int most = g.h - 1 < 4 ? 4 : g.h - 1;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < s_nets; i++) {
            const net_t *p = &s_net[i];
            const bool lit = p->ch == pick_ch && !strcmp(p->ssid, pick);
            if (lit != (pass == 1)) continue;
            int above = 0;
            for (int k = 0; k < s_nets; k++) above += s_net[k].lv[newest] && (!p->lv[newest] || s_net[k].lv[newest] > p->lv[newest]);
            if (!lit && above >= most) continue;
            int px = -1, py = 0;
            for (int k = n - 1; k >= 0; k--) {
                const unsigned s = (newest + SCANS - (unsigned)k) % SCANS;
                if (!p->lv[s]) { px = -1; continue; }
                const int x = W - (int)((uint64_t)(v->now_ms - s_at[s]) * (unsigned)W / span);
                /* With the scan before and after it: one scan alone jumps by a few dB. */
                int sum = p->lv[s], of = 1;
                if (k < n - 1 && p->lv[(s + SCANS - 1) % SCANS]) { sum += p->lv[(s + SCANS - 1) % SCANS]; of++; }
                if (k > 0 && p->lv[(s + 1) % SCANS]) { sum += p->lv[(s + 1) % SCANS]; of++; }
                const int y = YY(sum / of);
                if (px >= 0) { stroke(px, py, x, y, p->hue); if (lit) stroke(px, py + 1, x, y + 1, p->hue); }
                else { dot(x, y, p->hue); dot(x, y - 1, p->hue); }
                px = x; py = y;
            }
            /* Up to now the last level holds, as faint dots. */
            if (px >= 0) for (int x = px + 3; x <= W; x += 4) dot(x, py, p->hue);
            int ap = v->ap_count - 1;
            while (ap >= 0 && (v->aps[ap].channel != p->ch || strcmp(v->aps[ap].ssid, p->ssid))) ap--;
            if (px >= 0 && en < NETS) e[en++] = (end_t){ p->ssid[0] ? p->ssid : "(hidden)", p->hue, py / 4, lit, ap };
        }
    canvas_out(sf, g);
    ends(sf, tui_rect_make(g.x + g.w + 1, g.y, nw, g.h), e, en);
    if (span < 100000u) snprintf(t, sizeof(t), "%us ago", (unsigned)(span / 1000u));
    else snprintf(t, sizeof(t), "%u min ago", (unsigned)(span / 60000u));
    scale(sf, a, g, -30, -95, t);
    #undef YY
}

/* ------------------------------------------------------- Bluetooth around us -- */

#define DEVS 24
#define SECS 60
typedef struct { uint8_t addr[6]; uint8_t hue; uint32_t sec, adverts, rate; int8_t lv[SECS]; } dev_t;
EXT_RAM_BSS_ATTR static dev_t s_dev[DEVS];
EXT_RAM_BSS_ATTR static ls_ble_heard_t s_heard[DEVS];
EXT_RAM_BSS_ATTR static hit_t s_ble_hit[DEVS + 2];
EXT_RAM_BSS_ATTR static char s_name[DEVS][24];
static int s_ble_hits, s_heards, s_top, s_rows;
static uint8_t s_follow[6];
static bool s_following;
static ls_slide_pick_t s_ble_drag;
static int s_ble_mark;                  /* where the one followed has the whole page, the row a finger chose */
static uint32_t s_act_hid;
static ls_link_act_t s_act;
static tui_rect s_act_at, s_back_at;

static dev_t *dev_of(const ls_ble_heard_t *h, uint32_t sec)
{
    int old = 0;
    for (int i = 0; i < DEVS; i++) {
        if (s_dev[i].sec && !memcmp(s_dev[i].addr, h->addr, 6)) return &s_dev[i];
        if (s_dev[i].sec < s_dev[old].sec) old = i;
    }
    dev_t *d = &s_dev[old];
    memset(d, 0, sizeof(*d));
    memcpy(d->addr, h->addr, 6);
    d->hue = own_hue((const char[]){ (char)(h->addr[0] | 1), (char)(h->addr[1] | 1), (char)(h->addr[5] | 1), 0 }, 3);
    d->sec = sec; d->adverts = h->adverts;
    return d;
}

static void ble_sample(uint32_t sec, int64_t now)
{
    for (int i = 0; i < s_heards; i++) {
        const ls_ble_heard_t *h = &s_heard[i];
        dev_t *d = dev_of(h, sec);
        if (d->sec < sec) {
            /* A new scan counts a device from nothing again. */
            const uint32_t gap = sec - d->sec, more = h->adverts < d->adverts ? h->adverts : h->adverts - d->adverts;
            d->rate = (more + gap / 2) / gap;
            d->adverts = h->adverts;
            if (gap > SECS) d->sec = sec - SECS;
            while (d->sec < sec) d->lv[++d->sec % SECS] = 0;
        }
        if (now - h->last_us < 1500000) d->lv[sec % SECS] = (int8_t)h->smooth;
    }
}

static const char *kind_of(const ls_ble_heard_t *h, const ls_link_hid_t *hid)
{
    if (hid) return hid->mouse ? "mouse" : "keyboard";
    if (h->ad_have & 4) switch (h->appearance >> 6) {
        case 1: return "phone";
        case 2: return "computer";
        case 3: return "watch";
        case 5: return "display";
        case 6: return "remote";
        case 8: return "tag";
        case 13: return "heart rate";
        case 15: return "input";
        case 0x21: case 0x25: return "speaker";
    }
    if (h->uuid16 == 0xfeaa) return "beacon";
    if (h->uuid16 == 0xfd5a || h->uuid16 == 0xfeed) return "tag";
    if (h->uuid16 == 0x1812) return "input";
    return h->addr_type == 1 ? "private address" : "";
}

/* The radio hands an address over last byte first. */
static void shown(const uint8_t raw[6], uint8_t out[6]) { for (int i = 0; i < 6; i++) out[i] = raw[5 - i]; }

static void name_of(const ls_ble_heard_t *h, char *out, size_t n)
{
    if (h->name[0]) { snprintf(out, n, "%s", h->name); return; }
    char label[LS_BLE_NAMES_LEN];
    uint8_t a[6];
    shown(h->addr, a);
    if (ls_ble_names_label(a, h->addr_type, h->ad_have & 1 ? h->company : -1, h->ad_have & 2 ? h->uuid16 : -1, label, sizeof(label)))
        snprintf(out, n, "%.18s %02X%02X", label, a[4], a[5]);
    else snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

/* The level says no distance: a body or a wall changes it more than the room
   does. Three words are all it is good for. */
static void reach(char *out, size_t n, float rssi)
{
    snprintf(out, n, "%s", rssi >= -55 ? "near" : rssi >= -78 ? "in the room" : "far");
}

static const ls_link_hid_t *hid_of(const ls_link_ble_t *b, const uint8_t addr[6])
{
    for (int i = 0; i < b->hids; i++) if (!memcmp(b->hid[i].addr, addr, 6)) return &b->hid[i];
    return NULL;
}

static void act_key(tui_surface *sf, tui_rect r, const char *label, ls_link_act_t act, uint32_t hid, uint8_t hue)
{
    ls_fill_dither(sf, r, LS_DITHER_MEDIUM, hue);
    ls_panel_box(sf, r, "", hue);
    ls_dither_label(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2), (r.h - 3) / 2, label, INK(TUI_WHITE));
    s_act = act; s_act_hid = hid; s_act_at = r;
}

static void ble_chart(tui_surface *sf, tui_rect a, uint32_t sec, const char *title)
{
    ls_panel_box(sf, a, title, TUI_CYAN);
    const int nw = a.w >= 90 ? 22 : a.w >= 44 ? 14 : 9;
    const tui_rect g = tui_rect_make(a.x + 6, a.y + 1, a.w - 8 - nw, a.h - 3);
    if (g.w < 8 || g.h < 2) return;
    canvas(g.w, g.h);
    const int W = s_cw * 2 - 1, H = s_ch * 4 - 1;
    end_t e[DEVS];
    int en = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = s_heards - 1; i >= 0; i--) {
            const bool lit = s_following && !memcmp(s_heard[i].addr, s_follow, 6);
            if (lit != (pass == 1)) continue;
            const dev_t *d = dev_of(&s_heard[i], sec);
            int px = -1, py = 0, gap = 0;
            for (int k = SECS - 1; k >= 0; k--) {
                if (sec < (uint32_t)k) continue;
                const int lv = d->lv[(sec - (uint32_t)k) % SECS];
                if (!lv) { if (++gap > 6) px = -1; continue; }
                gap = 0;
                const int x = W - k * W / (SECS - 1), v = lv < -100 ? 0 : lv > -30 ? H : (lv + 100) * H / 70, y = H - v;
                if (px >= 0) { stroke(px, py, x, y, d->hue); if (lit) stroke(px, py + 1, x, y + 1, d->hue); }
                else dot(x, y, d->hue);
                px = x; py = y;
            }
            if (px >= 0) e[en++] = (end_t){ s_name[i], d->hue, py / 4, lit, -1 };
        }
    canvas_out(sf, g);
    ends(sf, tui_rect_make(g.x + g.w + 1, g.y, nw, g.h), e, en);
    scale(sf, a, g, -30, -100, "a minute ago");
}

static void ble_row(tui_surface *sf, tui_rect r, int i, const ls_link_ble_t *b, uint32_t sec)
{
    const ls_ble_heard_t *h = &s_heard[i];
    const dev_t *d = dev_of(h, sec);
    const ls_link_hid_t *hid = hid_of(b, h->addr);
    const int lv = (int)h->smooth;
    char t[48], far[12];
    snprintf(t, sizeof(t), "%d dBm", lv);
    const int x = right(sf, tui_rect_make(r.x, r.y, r.w - 1, r.h), r.y, t, HUE(level_hue(lv)));
    tui_put_str(sf, tui_rect_make(r.x + 1, r.y, x - r.x - 2, 1), r.x + 1, r.y, s_name[i], HUE(d->hue));
    if (r.h < 2) return;
    reach(far, sizeof(far), h->smooth);
    const char *kind = kind_of(h, hid);
    if (r.w < 46 && !strcmp(kind, "private address")) kind = "private";
    snprintf(t, sizeof(t), "%-8s %u/s  %s%s", far, (unsigned)d->rate, kind, hid && hid->ready ? " / IN USE" : hid && hid->saved ? " / PAIRED" : "");
    tui_put_str(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 11, 1), r.x + 3, r.y + 1, t, hid ? INK(TUI_GREEN) : LS_ATTR_DIM);
    /* The last quarter minute, small, beside the words. */
    const tui_rect s = tui_rect_make(r.x + r.w - 9, r.y + 1, 8, 1);
    canvas(8, 1);
    for (int k = 0; k < 16; k++) {
        const int l = sec >= (uint32_t)k ? d->lv[(sec - (uint32_t)k) % SECS] : 0;
        if (l) dot(15 - k, 3 - (int)(part(l) * 3.4f), level_hue(l));
    }
    canvas_out(sf, s);
}

void ls_link_ble(tui_surface *sf, tui_rect a, const ls_link_ble_t *b)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t sec = (uint32_t)(now / 1000000) + 1u;
    s_ble_hits = 0; s_act = LS_LINK_NOTHING; s_act_at = s_back_at = tui_rect_make(0, -9, 0, 0);
    s_heards = b->available ? ls_ble_heard_list(s_heard, DEVS, now, 30000000) : 0;
    for (int i = 0; i < s_heards; i++) name_of(&s_heard[i], s_name[i], sizeof(s_name[i]));
    ble_sample(sec, now);

    if (b->pairing && b->passkey) {            /* one thing to do: type these digits on it */
        char t[12];
        ls_panel_box(sf, a, "TYPE THIS ON THE KEYBOARD", TUI_GREEN);
        snprintf(t, sizeof(t), "%06u", (unsigned)b->passkey);
        const int w = ls_calls_big_width(t);
        ls_calls_big_text(sf, a, a.x + (a.w - w) / 2, a.y + a.h / 2 - 2, t, INK(TUI_WHITE));
        return;
    }
    char t[64];
    if (!s_heards) {
        ls_panel_box(sf, a, "AROUND", TUI_CYAN);
        ls_dither_label(sf, tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2), a.h / 2 - 1,
                        b->why ? b->why : b->listening ? "Nothing heard yet" : "Not listening", INK(TUI_WHITE));
        return;
    }
    int f = -1;
    for (int i = 0; s_following && i < s_heards; i++) if (!memcmp(s_heard[i].addr, s_follow, 6)) f = i;
    const bool wide = a.w >= 90;
    tui_rect top = a, list = a;
    if (wide) { top.w = a.w * 5 / 9; list.x += top.w; list.w -= top.w; }
    else { top.h = a.h < 20 ? 0 : a.h * 2 / 5; list.y += top.h; list.h -= top.h; }

    if (s_following) {                         /* one device: its level large, warmer or colder */
        const int ch = wide ? 6 : a.h < 20 ? a.h : 7;
        tui_rect card = tui_rect_make(top.x, top.y, top.w, ch);
        if (f < 0) {
            ls_panel_box(sf, card, "LOST", TUI_RED);
            ls_dither_label(sf, tui_rect_make(card.x + 1, card.y + 1, card.w - 2, card.h - 2), 1, "Not heard for 30 seconds", INK(TUI_YELLOW));
        } else {
            const ls_ble_heard_t *h = &s_heard[f];
            const dev_t *d = dev_of(h, sec);
            const ls_link_hid_t *hid = hid_of(b, h->addr);
            ls_panel_box(sf, card, s_name[f], d->hue);
            snprintf(t, sizeof(t), "%d", (int)h->smooth);
            ls_calls_big_text(sf, card, card.x + 2, card.y + 1, t, HUE(level_hue((int)h->smooth)));
            const int x = card.x + 3 + ls_calls_big_width(t);
            float was = 0;
            int n = 0;
            for (int k = 5; k < 15; k++) if (sec >= (uint32_t)k && d->lv[(sec - (uint32_t)k) % SECS]) { was += d->lv[(sec - (uint32_t)k) % SECS]; n++; }
            const float move = n ? h->smooth - was / n : 0;
            tui_put_str(sf, card, x, card.y + 1, "dBm", LS_ATTR_DIM);
            tui_put_str(sf, card, x, card.y + 2, !n ? "" : move > 3 ? "CLOSER" : move < -3 ? "FARTHER" : "STEADY", move > 3 ? INK(TUI_GREEN) : move < -3 ? INK(TUI_RED) : INK(TUI_YELLOW));
            reach(t, sizeof(t), h->smooth);
            tui_put_str(sf, card, x, card.y + 3, t, INK(TUI_WHITE));
            uint8_t m[6];
            shown(h->addr, m);
            snprintf(t, sizeof(t), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
            const int x2 = x + 10;
            const tui_rect side = tui_rect_make(x2, card.y, card.x + card.w - 1 - x2, card.h);
            tui_put_str(sf, side, x2, card.y + 1, t, LS_ATTR_DIM);
            tui_put_str(sf, side, x2, card.y + 2, kind_of(h, hid), INK(TUI_CYAN));
            if (h->ad_have & 1) {
                char who[LS_BLE_NAMES_LEN];
                if (ls_ble_names_company(h->company, who, sizeof(who))) tui_put_str(sf, side, x2, card.y + 3, who, LS_ATTR_DIM);
            }
            if (card.h >= 6) ls_meter_ascii(sf, card, card.x + 2, card.y + card.h - 2, card.w - 4, part((int)h->smooth), level_hue((int)h->smooth));
            if (hid && !hid->ready && list.h >= 12) {
                list.h -= 5;
                act_key(sf, tui_rect_make(list.x, list.y + list.h, list.w, 5), b->pairing ? (b->pair_note ? b->pair_note : "PAIRING") : hid->saved ? "PAIRED / TAP TO FORGET" : hid->mouse ? "PAIR THIS MOUSE" : "PAIR THIS KEYBOARD",
                        b->pairing ? LS_LINK_TAKEN : hid->saved ? LS_LINK_FORGET : LS_LINK_PAIR, hid->id, TUI_GREEN);
            }
        }
        s_back_at = card;
        top.y += ch; top.h -= ch;
        if (!wide && a.h < 20) return;
    }
    snprintf(t, sizeof(t), "STRENGTH / LAST MINUTE");
    if (top.h >= 6) ble_chart(sf, top, sec, t);

    const bool low = !wide && a.h < 20;
    if (low) { ls_open_key(sf, &list, "FOLLOW", TUI_CYAN); f = s_ble_mark < s_heards ? s_ble_mark : (s_ble_mark = 0); }
    s_rows = (list.h - 2) / 2;
    if (s_rows < 1) return;
    if (ls_slide_list(&s_ble_drag, tui_rect_make(list.x + 1, list.y + 1, list.w - 2, s_rows * 2), 2, &s_top, s_heards, s_rows, &f) && f >= 0 && !low) {
        memcpy(s_follow, s_heard[f].addr, 6);
        s_following = true;
    }
    if (low) s_ble_mark = f;
    if (s_top > s_heards - s_rows) s_top = s_heards - s_rows;
    if (s_top < 0) s_top = 0;
    if (s_heards > s_rows) snprintf(t, sizeof(t), "AROUND / %d-%d OF %d", s_top + 1, s_top + s_rows, s_heards);
    else snprintf(t, sizeof(t), "AROUND / %d", s_heards);
    ls_panel_box(sf, list, t, TUI_CYAN);
    for (int k = 0; k < s_rows && s_top + k < s_heards; k++) {
        const int i = s_top + k;
        const tui_rect r = tui_rect_make(list.x + 1, list.y + 1 + k * 2, list.w - 2, 2);
        if (i == f) ls_fill_dither(sf, r, LS_DITHER_LIGHT, TUI_CYAN);
        ble_row(sf, r, i, b, sec);
        s_ble_hit[s_ble_hits++] = (hit_t){r, i};
    }
}

ls_link_act_t ls_link_ble_touch(int col, int row, uint32_t *hid)
{
    if (s_act && in(s_act_at, col, row)) { if (hid) *hid = s_act_hid; return s_act; }
    if (in(s_back_at, col, row)) { s_following = false; return LS_LINK_TAKEN; }
    if (ls_open_key_hit(col, row)) {
        if (s_ble_mark >= s_heards) return LS_LINK_TAKEN;
        memcpy(s_follow, s_heard[s_ble_mark].addr, 6);
        s_following = true;
        return LS_LINK_TAKEN;
    }
    if (ls_slide_pick_tap_is_lift(&s_ble_drag)) return LS_LINK_TAKEN;
    for (int i = 0; i < s_ble_hits; i++)
        if (in(s_ble_hit[i].r, col, row)) {
            const uint8_t *addr = s_heard[s_ble_hit[i].ap].addr;
            if (s_following && !memcmp(addr, s_follow, 6)) s_following = false;
            else { memcpy(s_follow, addr, 6); s_following = true; }
            return LS_LINK_TAKEN;
        }
    return LS_LINK_NOTHING;
}

bool ls_link_ble_key(int k)
{
    if (k == LS_TK_ESC) { const bool had = s_following; s_following = false; return had; }
    if (k == LS_TK_PGUP || k == LS_TK_WHEEL_UP) { s_top -= k == LS_TK_PGUP ? s_rows : 1; if (s_top < 0) s_top = 0; return true; }
    if (k == LS_TK_PGDN || k == LS_TK_WHEEL_DOWN) { s_top += k == LS_TK_PGDN ? s_rows : 1; return true; }
    if (k != LS_TK_UP && k != LS_TK_DOWN) return false;
    if (!s_heards) return true;
    int f = -1;
    for (int i = 0; s_following && i < s_heards; i++) if (!memcmp(s_heard[i].addr, s_follow, 6)) f = i;
    f = f < 0 ? s_top : f + (k == LS_TK_UP ? -1 : 1);
    if (f < 0) f = 0;
    if (f >= s_heards) f = s_heards - 1;
    memcpy(s_follow, s_heard[f].addr, 6);
    s_following = true;
    if (f < s_top) s_top = f;
    if (s_rows && f >= s_top + s_rows) s_top = f - s_rows + 1;
    return true;
}

/* ------------------------------------------------------------------ the doors -- */

EXT_RAM_BSS_ATTR static ls_rterm_log_t s_log;
static tui_rect s_door_at[LS_RDOORS];

static void amount(char *out, size_t n, uint32_t b)
{
    if (b < 1000) snprintf(out, n, "%u B", (unsigned)b);
    else if (b < 1000000) snprintf(out, n, "%u.%u KB", (unsigned)(b / 1000u), (unsigned)(b % 1000u / 100u));
    else snprintf(out, n, "%u.%u MB", (unsigned)(b / 1000000u), (unsigned)(b % 1000000u / 100000u));
}
static void took(char *out, size_t n, uint32_t ms)
{
    if (ms < 60000u) snprintf(out, n, "%us", (unsigned)(ms / 1000u));
    else if (ms < 3600000u) snprintf(out, n, "%um", (unsigned)(ms / 60000u));
    else snprintf(out, n, "%uh%02u", (unsigned)(ms / 3600000u), (unsigned)(ms / 60000u % 60u));
}
static void ip_text(char *out, size_t n, uint32_t ip)
{
    const uint8_t *p = (const uint8_t *)&ip;
    if (ip) snprintf(out, n, "%u.%u.%u.%u", p[0], p[1], p[2], p[3]);
    else snprintf(out, n, "USB");
}

static const char *const DOOR[LS_RDOORS] = { "WEB SCREEN", "TERMINAL", "SSH", "USB" };

static void door(tui_surface *sf, tui_rect r, int d, const ls_rterm_status_t *st, const char *ip, uint32_t now)
{
    const ls_rdoor_io_t *p = &s_log.door[d];
    const bool open = d == LS_RDOOR_WEB ? st->web_on : d == LS_RDOOR_TERM ? st->net_on : d == LS_RDOOR_SSH ? st->ssh_on : true;
    const bool busy = d == LS_RDOOR_WEB ? st->web_client : d == LS_RDOOR_TERM ? st->client : d == LS_RDOOR_SSH ? st->ssh_client : st->serial_on;
    const uint32_t from = d == LS_RDOOR_WEB ? st->web_ip : d == LS_RDOOR_TERM ? st->client_ip : d == LS_RDOOR_SSH ? st->ssh_ip : 0;
    const uint8_t hue = busy ? TUI_GREEN | TUI_BRIGHT : open ? TUI_CYAN : LS_FAINT_FG;
    char t[72], a[20], b[20], c[20];
    s_door_at[d] = r;
    ls_panel_box(sf, r, DOOR[d], hue);
    const tui_rect in_ = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    right(sf, tui_rect_make(r.x, r.y, r.w - 2, 1), r.y, busy ? " IN USE " : open ? " OPEN " : " SHUT ",
          busy ? ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)) : open ? INK(TUI_CYAN) : LS_ATTR_DIM);
    /* Where to knock. */
    if (d == LS_RDOOR_USB) snprintf(t, sizeof(t), "%s", st->serial_on ? (st->serial_z ? "screen feed, packed" : "screen feed") : "USB cable to a PC");
    else if (!open) snprintf(t, sizeof(t), "off");
    else if (!ip || !ip[0]) snprintf(t, sizeof(t), "waiting for Wi-Fi");
    else if (d == LS_RDOOR_WEB) snprintf(t, sizeof(t), st->web_named ? "http://" LS_RTERM_WEB_NAME ".local/  %s" : "http://%s/", ip);
    else if (d == LS_RDOOR_TERM) snprintf(t, sizeof(t), "telnet %s %d", ip, st->port ? st->port : 2323);
    else snprintf(t, sizeof(t), "ssh %s%s", ip, st->ssh_listening ? "" : "  starting");
    if (d == LS_RDOOR_SSH && open && ip && ip[0] && st->ssh_port != 22) snprintf(t, sizeof(t), "ssh -p %d %s", st->ssh_port, ip);
    tui_put_str(sf, in_, in_.x, in_.y, t, open ? INK(TUI_WHITE) : LS_ATTR_DIM);
    if (in_.h < 2) return;
    if (busy) {
        ip_text(a, sizeof(a), from);
        took(b, sizeof(b), p->since_ms ? now - p->since_ms : 0);
        snprintf(t, sizeof(t), "%s here for %s", from ? a : "a PC", b);
        tui_put_str(sf, in_, in_.x, in_.y + 1, t, INK(TUI_GREEN));
    } else if (p->refused) {
        snprintf(t, sizeof(t), "%u wrong password%s", (unsigned)p->refused, p->refused == 1 ? "" : "s");
        tui_put_str(sf, in_, in_.x, in_.y + 1, t, INK(TUI_RED));
    } else tui_put_str(sf, in_, in_.x, in_.y + 1, open ? "nobody" : "", LS_ATTR_DIM);
    if (in_.h < 3) return;
    amount(a, sizeof(a), p->out_bytes); amount(b, sizeof(b), p->in_bytes);
    snprintf(c, sizeof(c), "%u", (unsigned)(p->keys + p->taps));
    if (p->out_bytes || p->in_bytes) {
        snprintf(t, sizeof(t), "out %s", a);
        tui_put_str(sf, in_, in_.x, in_.y + 2, t, INK(TUI_CYAN));
        snprintf(t, sizeof(t), "in %s", b);
        tui_put_str(sf, in_, in_.x + 14, in_.y + 2, t, INK(TUI_YELLOW));
        snprintf(t, sizeof(t), "%s keys and taps", c);
        tui_put_str(sf, in_, in_.x + 26, in_.y + 2, t, INK(TUI_WHITE));
    } else tui_put_str(sf, in_, in_.x, in_.y + 2, "nothing sent yet", LS_ATTR_DIM);
}

static void traffic(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "LAST MINUTE", TUI_CYAN);
    const tui_rect g = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 3);
    if (g.h < 2 || g.w < 12) return;
    EXT_RAM_BSS_ATTR static float v[LS_RLOG_SECONDS];
    uint32_t top[2] = {0, 0};
    for (int i = 0; i < LS_RLOG_SECONDS; i++) {
        if (s_log.out[i] > top[0]) top[0] = s_log.out[i];
        if (s_log.in[i] > top[1]) top[1] = s_log.in[i];
    }
    const int up = (g.h + 1) / 2;
    char t[48], n[16];
    for (int k = 0; k < 2; k++) {
        const tui_rect r = tui_rect_make(g.x, g.y + (k ? up : 0), g.w - 14, k ? g.h - up : up);
        for (int i = 0; i < LS_RLOG_SECONDS; i++) v[i] = (float)(k ? s_log.in[i] : s_log.out[i]);
        if (r.h < 1) continue;
        if (top[k]) ls_hills(sf, r, v, NULL, LS_RLOG_SECONDS, 0, (float)top[k], INK(k ? TUI_YELLOW : TUI_CYAN));
        amount(n, sizeof(n), k ? s_log.in[LS_RLOG_SECONDS - 2] : s_log.out[LS_RLOG_SECONDS - 2]);
        snprintf(t, sizeof(t), "%s/s", n);
        right(sf, g, r.y, k ? "in" : "out", INK(k ? TUI_YELLOW : TUI_CYAN));
        if (r.h > 1) right(sf, g, r.y + 1, t, INK(TUI_WHITE));
        if (r.h > 2) { amount(n, sizeof(n), top[k]); snprintf(t, sizeof(t), "top %s", n); right(sf, g, r.y + 2, t, LS_ATTR_DIM); }
    }
    tui_put_str(sf, a, g.x, a.y + a.h - 2, "a minute ago", LS_ATTR_DIM);
    tui_put_str(sf, a, g.x + g.w - 17, a.y + a.h - 2, "now", LS_ATTR_DIM);
}

static void visitors(tui_surface *sf, tui_rect a, uint32_t now)
{
    ls_panel_box(sf, a, "WHO CAME", TUI_MAGENTA);
    if (!s_log.events) { tui_put_str(sf, a, a.x + 2, a.y + 1, "nobody since the start", LS_ATTR_DIM); return; }
    for (int i = 0; i < s_log.events && i < a.h - 2; i++) {
        const ls_rlog_event_t *e = &s_log.event[i];
        char t[80], ago[12], ip[20], d[12];
        took(ago, sizeof(ago), now - e->at_ms);
        ip_text(ip, sizeof(ip), e->ip);
        took(d, sizeof(d), e->stayed_ms);
        snprintf(t, sizeof(t), "%5s ago", ago);
        tui_put_str(sf, a, a.x + 2, a.y + 1 + i, t, LS_ATTR_DIM);
        tui_put_str(sf, a, a.x + 13, a.y + 1 + i, DOOR[e->door], INK(TUI_CYAN));
        tui_put_str(sf, a, a.x + 24, a.y + 1 + i, ip, INK(TUI_WHITE));
        if (e->what == LS_RLOG_WENT) snprintf(t, sizeof(t), "left / %s", d);
        else snprintf(t, sizeof(t), "%s", e->what == LS_RLOG_CAME ? "came in" : "refused");
        right(sf, tui_rect_make(a.x + 1, a.y, a.w - 3, a.h), a.y + 1 + i, t, e->what == LS_RLOG_CAME ? INK(TUI_GREEN) : e->what == LS_RLOG_WENT ? INK(TUI_YELLOW) : INK(TUI_RED));
    }
}

void ls_link_doors(tui_surface *sf, tui_rect a, const ls_rterm_status_t *st, const char *ip)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    ls_rterm_log_get(&s_log);
    for (int d = 0; d < LS_RDOORS; d++) s_door_at[d] = tui_rect_make(0, -9, 0, 0);
    int order[LS_RDOORS], n = 0;
    if (st->web_port) order[n++] = LS_RDOOR_WEB;
    order[n++] = LS_RDOOR_TERM;
    if (st->ssh_port) order[n++] = LS_RDOOR_SSH;
    order[n++] = LS_RDOOR_USB;
    const bool two = a.w >= 90;
    const int rows = two ? (n + 1) / 2 : n;
    int h = a.h >= rows * 5 + 6 ? 5 : a.h >= rows * 4 + 4 ? 4 : 3;
    if (h * rows > a.h) return;
    for (int i = 0; i < n; i++) {
        const int w = two ? a.w / 2 : a.w;
        door(sf, tui_rect_make(a.x + (two ? i % 2 * w : 0), a.y + (two ? i / 2 : i) * h, w, h), order[i], st, ip, now);
    }
    tui_rect left = tui_rect_make(a.x, a.y + rows * h, a.w, a.h - rows * h);
    if (left.h < 4) return;
    if (two) {
        const int w = a.w / 2;
        traffic(sf, tui_rect_make(left.x, left.y, w, left.h));
        visitors(sf, tui_rect_make(left.x + w, left.y, a.w - w, left.h), now);
        return;
    }
    const int th = left.h >= 18 ? 9 : left.h >= 12 ? 7 : left.h;
    traffic(sf, tui_rect_make(left.x, left.y, left.w, th));
    if (left.h - th >= 3) visitors(sf, tui_rect_make(left.x, left.y + th, left.w, left.h - th), now);
}

int ls_link_doors_touch(int col, int row)
{
    for (int d = 0; d < LS_RDOORS; d++) if (in(s_door_at[d], col, row)) return d;
    return -1;
}
