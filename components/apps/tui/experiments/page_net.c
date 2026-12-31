/* LORA MONITOR, Z-WAVE and WI-SUN: three kinds of network and one question,
 * who is on the air and how much of it they take. Senders with what each has
 * cost in air time, the speeds they use, the last packets, and where in the
 * 900 MHz band it all sits. */
#include "exp_page.h"
#include "exp_views.h"
#include "lorafam_decode.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

enum { LORA, ZWAVE, WISUN };
static int s_what;
static EXT_RAM_BSS_ATTR exp_net_t V;
static uint8_t s_order[EXP_NET_NODES];
static xk_list_t s_list;
static const uint8_t SLOT_HUE[4] = {TUI_GREEN, TUI_CYAN, TUI_YELLOW, TUI_MAGENTA};
static const uint8_t HOME_HUE[4] = {TUI_CYAN, TUI_MAGENTA, TUI_YELLOW, TUI_GREEN};

static const char *type_name(int t)
{
    static const char *const MC[] = {"request", "answer", "message", "receipt", "advert", "group text", "group data", "anonymous", "path", "trace"};
    static const char *const ZW[] = {"?", "command", "to many", "receipt", "?", "beam", "?", "?", "relayed"};
    static const char *const WS[] = {"beacon", "data", "receipt", "command"};
    if (s_what == LORA) return V.hz != 910525000u ? "packet" : t < 10 ? MC[t] : "other";
    if (s_what == ZWAVE) return t < 9 ? ZW[t] : "?";
    return t < 4 ? WS[t] : "no reading";
}
static void who(const exp_net_node_t *n, char *out, size_t size)
{
    if (n->name[0]) snprintf(out, size, "%s", n->name);
    else if (s_what == ZWAVE) snprintf(out, size, "NODE %lu", (unsigned long)n->id);
    else if (n->kind == 2) snprintf(out, size, "hash %02lX", (unsigned long)n->id);
    else if (n->kind == 1) snprintf(out, size, "key %08lX", (unsigned long)n->id);
    else snprintf(out, size, "!%08lx", (unsigned long)n->id);
}
static void ms_text(char *out, size_t n, uint32_t ms)
{
    if (ms < 1000) snprintf(out, n, "%lu ms", (unsigned long)ms);
    else if (ms < 100000) snprintf(out, n, "%.1f s", ms / 1000.0);
    else snprintf(out, n, "%lu min", (unsigned long)(ms / 60000));
}
/* The homes of the Z-Wave nodes, each its own color. */
static int home_of(uint32_t network, uint32_t *homes, int *n)
{
    for (int i = 0; i < *n; i++) if (homes[i] == network) return i;
    if (*n < EXP_NET_NODES) homes[(*n)++] = network;
    return *n - 1;
}

XP_PART look(void)
{
    if (s_what == LORA) exp_loramon_net(&V);
    else if (s_what == ZWAVE) exp_zwave_net(&V);
    else exp_wisun_net(&V);
    /* Most air first; a Z-Wave home stays together. */
    uint32_t homes[EXP_NET_NODES], sum[EXP_NET_NODES] = {0};
    int nh = 0, h[EXP_NET_NODES];
    for (int i = 0; i < V.n; i++) { h[i] = home_of(s_what == ZWAVE ? V.node[i].network : 0, homes, &nh); sum[h[i]] += V.node[i].air_ms; }
    for (int i = 0; i < V.n; i++) {
        int at = i;
        for (; at > 0; at--) {
            const int b = s_order[at - 1];
            const bool over = h[i] == h[b] ? V.node[i].air_ms > V.node[b].air_ms : sum[h[i]] > sum[h[b]] || (sum[h[i]] == sum[h[b]] && h[i] < h[b]);
            if (!over) break;
            s_order[at] = s_order[at - 1];
        }
        s_order[at] = (uint8_t)i;
    }
    if (s_list.sel >= V.n) s_list.sel = V.n ? V.n - 1 : 0;
}

XP_PART headline(tui_surface *sf, tui_rect r, bool running)
{
    static const char *const NAME[] = {"PACKETS HEARD", "Z-WAVE FRAMES", "UTILITY FRAMES"};
    static const uint8_t HUE[] = {TUI_GREEN, TUI_CYAN, TUI_YELLOW};
    char t[24];
    const tui_rect in = xk_plate(sf, r, HUE[s_what], NAME[s_what], running ? "LISTENING" : V.t0 ? "STOPPED" : "OFF", running ? TUI_GREEN : TUI_WHITE);
    if (in.h < 4) return;
    xk_num(t, sizeof(t), (long)V.frames);
    const int x = xk_big(sf, in, in.x, in.y, t, NULL, HUE[s_what]) + 3;
    xk_kv(sf, in, x, in.y, "ON", TUI_WHITE, "%.3f MHz", V.hz / 1e6);
    const int64_t for_us = V.t0 ? esp_timer_get_time() - V.t0 : 0;
    uint32_t ms = 0;
    for (int i = 0; i < 4; i++) ms += V.slot_ms[i];
    if (running) {
        xk_clock(t, sizeof(t), for_us);
        xk_kv(sf, in, x, in.y + 1, "FOR", TUI_GREEN, "%s", t);
        const double share = for_us > 0 ? ms * 1e5 / (double)for_us : 0;
        if (ms) xk_kv(sf, in, x, in.y + 2, "AIR IN USE", share > 10 ? TUI_RED : share > 3 ? TUI_YELLOW : TUI_GREEN, "%.*f%%", share < 1 ? 2 : 1, share);
        else xk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, "nothing heard yet");
    } else xk_put(sf, in, x, in.y + 1, LS_ATTR_DIM, "%s", V.plan);
    if (in.h > 4) xk_level(sf, in, in.x, in.y + 4, in.w, V.n_log ? V.log[0].rssi : NAN, -130, -40, TUI_GREEN);
    if (in.h > 5) {
        const int y = in.y + 5;
        if (!V.n_log) { xk_put(sf, in, in.x, y, LS_ATTR_DIM, "%s", running ? "" : "Nothing is listening"); return; }
        xk_age(t, sizeof(t), esp_timer_get_time() - V.log[0].us);
        int k = xk_kv(sf, in, in.x, y, "LAST", TUI_WHITE, "%s ago", t) + 2;
        k = xk_kv(sf, in, k, y, "BYTES", TUI_WHITE, "%u", V.log[0].len) + 2;
        if (s_what == LORA) k = xk_kv(sf, in, k, y, "SNR", TUI_WHITE, "%.0f dB", (double)V.log[0].snr) + 2;
        if (V.bad + V.errors) xk_kv(sf, in, k, y, "SPOILT", TUI_RED, "%lu", (unsigned long)(V.bad + V.errors));
    }
}

/* The band from end to end, and what of it this listens to. */
XP_PART band(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "WHERE IN THE BAND", "902 TO 928 MHz", TUI_BLUE);
    if (in.h < 4) return;
    static const float ZM[3] = {908.42f, 908.40f, 916.0f};
    const int ax = in.y + in.h - 2, w = in.w - 1;
#define AT(mhz) (in.x + (int)(((mhz) - 902) * w / 26 + 0.5))
    tui_hline(sf, in, in.x, ax, in.w, '-', LS_ATTR_FAINT);
    for (int m = 902; m <= 928; m += 2) {
        const bool say = (m - 902) % 6 == 0 || m == 928;
        tui_put_char(sf, in, AT(m), ax, say ? '+' : '\'', XA(say ? TUI_WHITE : TUI_BLUE));
        if (say && m < 926) xk_put(sf, in, m == 902 ? in.x : AT(m) - 1, ax + 1, LS_ATTR_DIM, "%d", m);
        if (m == 928) xk_put_r(sf, in, in.x + in.w, ax + 1, LS_ATTR_DIM, "928");
    }
    if (s_what == ZWAVE) {
        for (int i = 2; i >= 0; i--) {
            const int x = AT(ZM[i]), y = in.y + i;
            for (int yy = y + 1; yy < ax; yy++) tui_put_char(sf, in, x, yy, '|', XB(SLOT_HUE[i]));
            xk_put(sf, in, i == 2 ? x - 4 : x + 1, y, XB(SLOT_HUE[i]), i == 2 ? "916.0, 100 kbps" : i ? "908.40, 40 kbps" : "908.42, 9.6 kbps");
        }
    } else {
        const double mhz = V.hz / 1e6, half = V.bw_hz / 2e6;
        const int a = AT(mhz - half), b = AT(mhz + half);
        const uint8_t hue = s_what == LORA ? TUI_GREEN : TUI_YELLOW;
        if (s_what == WISUN) for (int x = in.x; x <= AT(927.8); x++) tui_put_char(sf, in, x, ax - 1, '.', XA(TUI_YELLOW));
        if (s_what == LORA) {          /* the other mesh's channel, which OPTIONS can pick */
            const bool here = V.hz == 910525000u;
            const double other = here ? 906.875 : 910.525, oh = here ? 0.125 : 0.03125;
            const int c = AT(other - oh), d = AT(other + oh);
            for (int x = c; x <= d; x++) for (int y = in.y + 3; y < ax; y += 1) tui_put_char(sf, in, x, y, ':', XA(TUI_MAGENTA));
            if (in.h > 7) xk_put(sf, in, here ? in.x : d + 2, in.y + 2, XA(TUI_MAGENTA), "%s", here ? "Meshtastic" : "MeshCore");
            if (in.h > 7) xk_put(sf, in, here ? b + 2 : in.x, in.y + 1, XA(hue), "%s", here ? "MeshCore" : "Meshtastic");
        }
        for (int x = a; x <= b; x++) for (int y = in.y + 1; y < ax; y++) tui_put_char(sf, in, x, y, x == a && b > a ? '[' : x == b && b > a ? ']' : '|', XB(hue));
        const int room = a + 24 < in.x + in.w ? a : in.x + in.w - 24;
        if (s_what == LORA) xk_put(sf, in, room, in.y, XB(hue), "%.3f, %.1f kHz wide", mhz, V.bw_hz / 1e3);
        else xk_put(sf, in, room, in.y, XB(hue), "channel %d of %d, %.1f", exp_wisun_channel(0), V.bw_hz > 300000 ? 41 : 128, mhz);
    }
#undef AT
}

/* By spreading factor or speed: a bar as long as its share of the air. */
XP_PART speeds(tui_surface *sf, tui_rect r)
{
    char t[16], a[16];
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, s_what == LORA ? "BY SPREADING FACTOR" : s_what == ZWAVE ? "BY CHANNEL" : "BY KIND", s_what == WISUN ? "FRAMES" : "PACKETS / AIR", TUI_CYAN);
    if (in.h < 2) return;
    int n = V.slots;
    uint32_t cnt[4], ms[4], most = 1;
    for (int i = 0; i < n; i++) { cnt[i] = V.slot_n[i]; ms[i] = V.slot_ms[i]; }
    if (s_what == WISUN) { n = 4; for (int i = 0; i < 4; i++) { cnt[i] = V.types[i]; ms[i] = 0; } }
    for (int i = 0; i < n; i++) { const uint32_t m = s_what == WISUN ? cnt[i] : ms[i]; if (m > most) most = m; }
    const int each = in.h >= 2 * n ? 2 : 1;
    for (int i = 0; i < n && i * each < in.h; i++) {
        const int y = in.y + i * each, lab = 8, bw = in.w - lab - (s_what == WISUN ? 9 : 17);
        const uint32_t m = s_what == WISUN ? cnt[i] : ms[i];
        xk_put(sf, in, in.x, y, cnt[i] ? XB(SLOT_HUE[i]) : LS_ATTR_DIM, "%s", s_what == WISUN ? type_name(i) : V.slot[i]);
        const int fill = (int)((uint64_t)bw * m / most);
        for (int x = 0; x < bw; x++) tui_put_char(sf, in, in.x + lab + x, y, x < fill || (x == 0 && m) ? '=' : '.', x < fill || (x == 0 && m) ? XB(SLOT_HUE[i]) : LS_ATTR_FAINT);
        xk_num(t, sizeof(t), (long)cnt[i]);
        ms_text(a, sizeof(a), ms[i]);
        xk_put_r(sf, in, in.x + in.w - (s_what == WISUN ? 0 : 8), y, cnt[i] ? XB(TUI_WHITE) : LS_ATTR_FAINT, "%s", t);
        if (s_what != WISUN) xk_put_r(sf, in, in.x + in.w, y, cnt[i] ? XA(TUI_WHITE) : LS_ATTR_FAINT, "%s", a);
    }
}

/* Before anyone is heard: what these packets tell anybody who listens. */
XP_PART open_part(tui_surface *sf, tui_rect r)
{
    static const char *const W[4][4][2] = {
        {{"advert", "a name, a key, often a place"}, {"message", "a byte for who, a byte for whom"}, {"group text", "a byte for the channel"}, {"receipt", "that a message arrived"}},
        {{"from, to", "whole node numbers"}, {"number", "of the packet, so repeats show"}, {"hops", "how many are left"}, {"the text", "sealed with the channel's key"}},
        {{"home", "a number of its own, eight digits"}, {"from, to", "node 1 is the controller"}, {"speed", "9.6, 40 or 100 kbps"}, {"command", "sealed between a lock and its hub"}},
        {{"meter", "its address, when it sends one"}, {"kind", "beacon, data, receipt"}, {"channel", "it hops, one is watched"}, {"reading", "sealed"}}};
    static const uint8_t HUES[4] = {TUI_GREEN, TUI_CYAN, TUI_YELLOW, TUI_MAGENTA};
    const int k = s_what == ZWAVE ? 2 : s_what == WISUN ? 3 : V.hz == 910525000u ? 0 : 1;
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "WHAT A PACKET SAYS OPENLY", V.t0 ? "NOBODY YET" : NULL, TUI_YELLOW);
    const int step = in.h >= 11 ? 3 : in.h >= 8 ? 2 : 1;
    for (int i = 0; i < 4 && i * step < in.h; i++) {
        xk_put(sf, in, in.x, in.y + i * step, XB(HUES[i]), "%s", W[k][i][0]);
        xk_put(sf, in, in.x + 12, in.y + i * step, LS_ATTR_DIM, "%s", W[k][i][1]);
    }
}

XP_PART senders(tui_surface *sf, tui_rect r)
{
    if (!V.n) { open_part(sf, r); return; }
    char t[24], a[16], g[12];
    snprintf(t, sizeof(t), V.n == EXP_NET_NODES ? "%d OR MORE" : "%d", V.n);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, s_what == ZWAVE ? "HOMES AND THEIR NODES" : "WHO SENDS, MOST AIR FIRST", V.n ? t : NULL, TUI_YELLOW);
    if (in.h < 1) return;
    uint32_t homes[EXP_NET_NODES];
    int nh = 0;
    xk_list_fit(sf, &s_list, in, V.n, 2, TUI_YELLOW);
    for (int i = 0; i < V.n; i++) {
        const exp_net_node_t *n = &V.node[s_order[i]];
        const int home = home_of(n->network, homes, &nh);
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const uint8_t hue = s_what == ZWAVE ? HOME_HUE[home & 3] : SLOT_HUE[n->slot & 3];
        who(n, t, sizeof(t));
        xk_put(sf, row, row.x, row.y, XB(hue), "%s", t);
        if (s_what == ZWAVE) xk_put(sf, row, row.x + 11, row.y, LS_ATTR_DIM, "home %08lX", (unsigned long)n->network);
        else xk_put(sf, row, row.x + 22, row.y, XA(hue), "%s", V.slot[n->slot & 3]);
        xk_age(g, sizeof(g), esp_timer_get_time() - n->last_us);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s ago", g);
        ms_text(a, sizeof(a), n->air_ms);
        xk_put(sf, row, row.x + 2, row.y + 1, XA(TUI_WHITE), "%lu packet%s, %s of air", (unsigned long)n->count, n->count == 1 ? "" : "s", a);
        if (!isnan(n->rssi)) xk_put_r(sf, row, row.x + row.w, row.y + 1, XB(xk_heat((n->rssi + 125) / 70) & 7), "%.0f dBm", (double)n->rssi);
        xk_list_mark(sf, &s_list, i, hue);
    }
}

XP_PART latest(tui_surface *sf, tui_rect r)
{
    char a[12], t[24];
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "THE LAST ONES", V.n_log ? "AGE / BYTES" : NULL, TUI_MAGENTA);
    if (!V.n_log && in.h) xk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "Each packet, newest on top");
    for (int i = 0; i < V.n_log && i < in.h; i++) {
        const exp_net_pkt_t *p = &V.log[i];
        const int y = in.y + i;
        xk_age(a, sizeof(a), esp_timer_get_time() - p->us);
        xk_put_r(sf, in, in.x + 4, y, LS_ATTR_DIM, "%s", a);
        xk_put_r(sf, in, in.x + 8, y, XA(TUI_WHITE), "%u", p->len);
        xk_put(sf, in, in.x + 9, y, XB(SLOT_HUE[p->slot & 3]), "%s", V.slot[p->slot & 3]);
        xk_put(sf, in, in.x + 16, y, p->ok ? XB(TUI_MAGENTA) : XA(TUI_RED), "%s", p->ok ? type_name(p->type) : s_what == LORA ? "unknown" : "spoilt");
        if (p->known) {
            const exp_net_node_t n = {.id = p->id, .kind = p->kind};
            const exp_net_node_t *f = &n;
            for (int k = 0; k < V.n; k++) if (V.node[k].id == p->id && V.node[k].network == p->network && V.node[k].kind == p->kind) f = &V.node[k];
            who(f, t, sizeof(t));
            xk_put(sf, in, in.x + 27, y, LS_ATTR_DIM, "%.*s", in.w - 32, t);
        }
        if (!isnan(p->rssi)) xk_put_r(sf, in, in.x + in.w, y, LS_ATTR_DIM, "%.0f", (double)p->rssi);
    }
}

XP_PART traffic(tui_surface *sf, tui_rect r, bool running)
{
    static EXT_RAM_BSS_ATTR float v[EXP_RATE_N];
    char t[24];
    const float sum = exp_rate_read(&V.rate, esp_timer_get_time(), 10000000, v);
    snprintf(t, sizeof(t), "%.0f", (double)sum);
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "TRAFFIC", sum > 0 ? t : NULL, TUI_GREEN);
    if (in.h > 1) xk_rate(sf, in, v, EXP_RATE_N, TUI_GREEN, "last 10 minutes", running ? "Quiet for ten minutes" : "Not running");
}

/* What the numbers in the names mean, worked out for this setting. */
XP_PART facts(tui_surface *sf, tui_rect r)
{
    static const char *const T[] = {"ONE SHORT MESSAGE TAKES", "HOW A HOME TALKS", "HOW METERS TALK"};
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, T[s_what], s_what == LORA ? "40 BYTES" : NULL, TUI_YELLOW);
    if (in.h < 3) return;
    if (s_what == LORA) {
        const int first = V.hz == 910525000u ? 7 : V.slot[0][2] - '0';
        uint32_t ms[4];
        for (int i = 0; i < 4; i++) ms[i] = lorafam_lora_ms((unsigned)(first + i), V.bw_hz, 1, 40, 16);
        const int each = in.h >= 8 ? 2 : 1;
        for (int i = 0; i < 4 && i * each < in.h; i++) {
            const int y = in.y + i * each, bw = in.w - 16;
            xk_put(sf, in, in.x, y, XB(SLOT_HUE[i]), "%s", V.slot[i]);
            for (int x = 0; x < bw && x <= (int)((uint64_t)bw * ms[i] / ms[3]); x++) tui_put_char(sf, in, in.x + 6 + x, y, "/|"[x & 1], XA(SLOT_HUE[i]));
            xk_put_r(sf, in, in.x + in.w, y, XA(TUI_WHITE), "%lu ms", (unsigned long)ms[i]);
        }
        return;
    }
    static const char *const L[2][4] = {
        {"Every home has a number, sent in the clear", "A controller, and up to 231 nodes", "Lamps, locks, plugs relay for each other", "Older ones speak at 9.6, new ones at 100 kbps"},
        {"Meters pass each other's readings along", "They hop: one channel hears a small part", "What they say is locked; its size is not", "Utilities differ: try 1b, 2a and 3 in OPTIONS"}};
    for (int i = 0; i < 4 && i < in.h; i++) {
        const int y = in.y + i * (in.h >= 8 ? 2 : 1);
        tui_put_char(sf, in, in.x, y, '>', XB(SLOT_HUE[i]));
        xk_put(sf, in, in.x + 2, y, LS_ATTR_DIM, "%s", L[s_what - 1][i]);
    }
}

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    look();
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    tui_rect r[6];
    if (!V.n_log) {
        const xk_sec_t sec[] = {{8, 0, 0}, {8, 2, 0}, {7, 1, 1}, {(uint8_t)(running ? 7 : 0), 1, 1}, {5, 1, 1}};
        xk_layout(a, sec, 5, r);
        headline(sf, r[0], running);
        if (r[1].h) band(sf, r[1]);
        if (r[2].h) facts(sf, r[2]);
        if (r[3].h) speeds(sf, r[3]);
        if (r[4].h) senders(sf, r[4]);
        return;
    }
    const xk_sec_t sec[] = {{8, 0, 0}, {(uint8_t)(s_what == WISUN ? 0 : 9), 3, 1}, {(uint8_t)(V.slots + 2), 1, 0}, {5, 2, 0}, {7, 2, 1}, {(uint8_t)(s_what == WISUN ? 7 : 0), 1, 1}};
    xk_layout(a, sec, 6, r);
    if (r[0].h) headline(sf, r[0], running);
    if (r[1].h) senders(sf, r[1]);
    if (r[2].h) speeds(sf, r[2]);
    if (r[3].h) traffic(sf, r[3], running);
    if (r[4].h) latest(sf, r[4]);
    if (r[5].h) band(sf, r[5]);
}

static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    static char what[24];
    if (max < 2 || s_what == ZWAVE) return 0;
    if (s_what == LORA) {
        static const char *const P[] = {"MESHCORE", "LONGFAST", "SLOW SF"};
        out[0] = (ls_btn_t){"LISTEN", P[exp_loramon_preset(-1)], 'p', false, false};
        hues[0] = TUI_GREEN;
        return 1;
    }
    snprintf(what, sizeof(what), "NOW %d", exp_wisun_channel(0));
    out[0] = (ls_btn_t){"CHANNEL-", what, ',', false, false};
    out[1] = (ls_btn_t){"CHANNEL+", what, '.', false, false};
    hues[0] = hues[1] = TUI_YELLOW;
    return 2;
}
static void act(char k)
{
    if (k == 'p') exp_loramon_preset(exp_loramon_preset(-1) + 1);
    if (k == ',') exp_wisun_channel(-1);
    if (k == '.') exp_wisun_channel(1);
}
static bool key(ls_tk_t k, char ch) { (void)ch; return V.n && xk_list_move(&s_list, k); }
static bool touch(int x, int y) { return xk_list_touch(&s_list, x, y); }
/* Asked for the one that runs, which need not be the page that is up. */
static uint32_t finds_of(int what, char *name, size_t n)
{
    static uint32_t met;
    static int64_t of;
    s_what = what;
    look();
    if (of != V.t0) { of = V.t0; met = 0; }
    if (s_what == WISUN) { if (V.frames) snprintf(name, n, "Wi-SUN on %.1f MHz", V.hz / 1e6); return V.frames != 0; }
    if ((uint32_t)V.n > met) {
        met = (uint32_t)V.n;
        int last = 0;
        for (int i = 0; i < V.n; i++) if (V.node[i].count <= V.node[last].count && V.node[i].last_us > V.node[last].last_us) last = i;
        char w[24];
        who(&V.node[last], w, sizeof(w));
        snprintf(name, n, "%s heard", w);
    }
    return met;
}
static uint32_t finds_for(int what, char *name, size_t n)
{
    const int was = s_what, sel = s_list.sel;
    const uint32_t k = finds_of(what, name, n);
    s_what = was;
    s_list.sel = sel;
    return k;
}
static uint32_t finds_lora(char *name, size_t n) { return finds_for(LORA, name, n); }
static uint32_t finds_zwave(char *name, size_t n) { return finds_for(ZWAVE, name, n); }
static uint32_t finds_wisun(char *name, size_t n) { return finds_for(WISUN, name, n); }
static int csv(FILE *f)
{
    look();
    const int64_t now = esp_timer_get_time();
    fprintf(f, "sender,network,packets,air_ms,rssi_dbm,heard_s_ago\n");
    for (int i = 0; i < V.n; i++) {
        const exp_net_node_t *n = &V.node[s_order[i]];
        char w[24];
        who(n, w, sizeof(w));
        for (char *p = w; *p; p++) if (*p == ',') *p = ' ';
        fprintf(f, "%s,%08lX,%lu,%lu,%.0f,%ld\n", w, (unsigned long)n->network, (unsigned long)n->count, (unsigned long)n->air_ms, (double)n->rssi, (long)((now - n->last_us) / 1000000));
    }
    if (s_what == WISUN) for (int i = 0; i < 16; i++) if (V.types[i]) fprintf(f, "%s,,%lu,,,\n", type_name(i), (unsigned long)V.types[i]);
    return s_what == WISUN ? (int)V.frames : V.n;
}
static void enter(int what) { s_what = what; s_list = (xk_list_t){0}; }
static void enter_lora(void) { enter(LORA); }
static void enter_zwave(void) { enter(ZWAVE); }
static void enter_wisun(void) { enter(WISUN); }

#define NET(id_, hue_, enter_, finds_) { .id = id_, .hue = hue_, .enter = enter_, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch, .finds = finds_, .csv = csv }
const exp_page_t exp_page_loramon = NET("loramon", TUI_GREEN, enter_lora, finds_lora);
const exp_page_t exp_page_zwave = NET("zwave", TUI_CYAN, enter_zwave, finds_zwave);
const exp_page_t exp_page_wisun = NET("wisun", TUI_YELLOW, enter_wisun, finds_wisun);
