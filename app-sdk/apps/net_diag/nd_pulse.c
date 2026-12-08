/* PULSE: the connection as a chain, BOARD --Wi-Fi-- ROUTER --WAN-- INTERNET,
   each link coloured by how it is doing, fed by two slow pings (the gateway
   and an internet host, one a second each). Under it the last minute of both
   round trips in braille, the Wi-Fi signal, loss, jitter and a plain verdict.
   Every moving thing on this screen is a real echo: a dot runs out along the
   links when a reply lands and runs back at a pace set by its round trip. */
#include "nd.h"

#define PN 64                       /* samples kept: a minute at one a second */
typedef struct {
    int h;                          /* ping handle, 0 none */
    char host[64];                  /* what it pings */
    int32_t v[PN];                  /* round trips in us, -1 timeout, newest last */
    int n;
    int err;                        /* the last start or poll error, 0 none */
    uint32_t retry_at, ev_ms;
    int32_t ev_rtt;
    bool ev;
} probe_t;
typedef struct {
    int n, lost, tail_lost;
    float avg, jit, max, last;      /* ms */
    bool last_ok;
} stats_t;

char nd_pulse_host[64];
static probe_t pr[2];               /* 0 the gateway, 1 the internet host */
static bool paused;
static int16_t rssi_v[PN];
static int rssi_n;
static uint32_t rssi_at;
static float fv[PN];                /* one trace's values for nd_plot */

static void probe_stop(probe_t *p) {
    if (p->h > 0) lap_ping_stop(p->h);
    p->h = 0;
}
static void probe_clear(probe_t *p) { p->n = 0; p->ev = false; p->err = 0; }
static void probe_push(probe_t *p, int32_t v) {
    if (p->n == PN) { memmove(p->v, p->v + 1, sizeof(p->v) - sizeof(p->v[0])); p->n--; }
    p->v[p->n++] = v;
    p->ev = true; p->ev_ms = lap_millis(); p->ev_rtt = v;
}
static void probe_poll(probe_t *p, const char *want, bool run) {
    if (!run || !want[0]) { probe_stop(p); return; }
    if (strcmp(p->host, want)) {            /* a new gateway or target: a new history */
        probe_stop(p);
        snprintf(p->host, sizeof(p->host), "%s", want);
        probe_clear(p);
        p->retry_at = 0;
    }
    if (p->h <= 0) {
        if ((int32_t)(nd_now - p->retry_at) < 0) return;
        lap_ping_config_t c = {.size = sizeof(c), .version = 1, .count = 1000, .interval_ms = 1000, .timeout_ms = 1500};
        int h = lap_ping_start(p->host, &c);
        if (h > 0) { p->h = h; p->err = 0; }
        else { p->err = h; p->retry_at = nd_now + 3000; return; }
    }
    lap_ping_reply_t r;
    int e;
    while ((e = lap_ping_next(p->h, &r)) == 1)
        probe_push(p, r.type == LAP_PING_REPLY ? (int32_t)r.rtt_us : -1);
    if (e == LAP_IO_EAGAIN) return;
    probe_stop(p);                          /* 1000 done (start again now) or an error (in 3 s) */
    p->err = e;
    p->retry_at = e ? nd_now + 3000 : nd_now;
}

void nd_pulse_enter(void) {
    memset(pr, 0, sizeof(pr));
    paused = false;
    rssi_n = 0; rssi_at = 0;
    snprintf(nd_pulse_host, sizeof(nd_pulse_host), "1.1.1.1");
}
void nd_pulse_leave(void) { probe_stop(&pr[0]); probe_stop(&pr[1]); }
void nd_pulse_poll(bool hold) {
    const bool run = !paused && !hold && nd_net.link_up;
    probe_poll(&pr[0], nd_net.gateway, run);
    probe_poll(&pr[1], nd_pulse_host, run);
    if (!paused && nd_now - rssi_at >= 1000) {
        rssi_at = nd_now;
        if (nd_net.kind == LAP_NETIF_WIFI) {
            if (rssi_n == PN) { memmove(rssi_v, rssi_v + 1, sizeof(rssi_v) - sizeof(rssi_v[0])); rssi_n--; }
            rssi_v[rssi_n++] = nd_ws.connected ? nd_ws.rssi : -127;
        }
    }
}
void nd_pulse_toggle(void) { paused = !paused; nd_say(paused ? "Pulse paused" : "Pulse running"); }
void nd_pulse_clear(void) { probe_clear(&pr[0]); probe_clear(&pr[1]); rssi_n = 0; }
bool nd_pulse_running(void) { return pr[0].h > 0 || pr[1].h > 0; }
bool nd_pulse_paused(void) { return paused; }
int nd_pulse_last_event(uint32_t *at) {
    const probe_t *p = pr[0].ev && (!pr[1].ev || pr[0].ev_ms > pr[1].ev_ms) ? &pr[0] : &pr[1];
    if (!p->ev) return 0;
    *at = p->ev_ms;
    return p->ev_rtt < 0 ? -1 : 1;
}

/* ---- numbers ------------------------------------------------------------ */
static stats_t stats(const probe_t *p) {
    stats_t s;
    memset(&s, 0, sizeof(s));
    s.n = p->n;
    float sum = 0, jsum = 0;
    int got = 0, pairs = 0;
    for (int i = 0; i < p->n; i++) {
        const int32_t v = p->v[i];
        if (v < 0) { s.lost++; continue; }
        const float ms = (float)v / 1000.0f;
        sum += ms; got++;
        if (ms > s.max) s.max = ms;
        if (i && p->v[i - 1] >= 0) { jsum += fabsf(ms - (float)p->v[i - 1] / 1000.0f); pairs++; }
    }
    for (int i = p->n - 1; i >= 0 && p->v[i] < 0; i--) s.tail_lost++;
    s.avg = got ? sum / (float)got : 0;
    s.jit = pairs ? jsum / (float)pairs : 0;
    if (p->n) { s.last_ok = p->v[p->n - 1] >= 0; s.last = s.last_ok ? (float)p->v[p->n - 1] / 1000.0f : 0; }
    return s;
}
static int loss_pct(const stats_t *s) { return s->n ? s->lost * 100 / s->n : 0; }
/* k 0: the LAN (a router answers in a few ms), 1: the internet */
static int health(const stats_t *s, int k) {
    if (s->n < 2) return ND_UNKNOWN;
    if (s->tail_lost >= 4 || (s->n >= 4 && s->lost == s->n)) return ND_DEAD;
    const int l = loss_pct(s);
    if (k == 0) {
        if (l >= 20 || s->avg > 60) return ND_BAD;
        if (l >= 5 || s->avg > 20 || s->jit > 15) return ND_FAIR;
    } else {
        if (l >= 15 || s->avg > 300) return ND_BAD;
        if (l >= 3 || s->avg > 100 || s->jit > 40) return ND_FAIR;
    }
    return ND_GOOD;
}
static int wifi_health(void) {
    if (nd_net.kind != LAP_NETIF_WIFI) return nd_net.link_up ? ND_GOOD : ND_DEAD;
    if (!nd_ws.connected) return ND_DEAD;
    return nd_ws.rssi >= -67 ? ND_GOOD : nd_ws.rssi >= -75 ? ND_FAIR : ND_BAD;
}
static void ms_short(char *o, size_t cap, float ms) {
    snprintf(o, cap, ms < 10 ? "%.1f" : "%.0f", (double)ms);
}

/* The verdict: one word on a lamp and one plain line. */
static void verdict(char *word, size_t wc, char *line, size_t lc, uint8_t *hue) {
    const stats_t g = stats(&pr[0]), i = stats(&pr[1]);
    const int hg = health(&g, 0), hi = health(&i, 1), hw = wifi_health();
    char a[12], b[12];
    ms_short(a, sizeof(a), g.avg);
    ms_short(b, sizeof(b), i.avg);
#define V(w, h, ...) do { snprintf(word, wc, "%s", w); *hue = (h); snprintf(line, lc, __VA_ARGS__); } while (0)
    if (!nd_net.link_up)
        V("DOWN", LAP_RED, "%s", nd_has_cable() ? "No network: plug in, or Wi-Fi in LINK"      /* where to fix it */
                                 : nd_net.kind == LAP_NETIF_WIFI && !nd_ws.connected ? "Wi-Fi not joined: LINK (W) joins"
                                 : "No network: join Wi-Fi in LINK (W)");
    else if (paused) V("HELD", LAP_BLUE, "Paused: RUN starts the pings again");
    else if (hg == ND_UNKNOWN && hi == ND_UNKNOWN) V("WAIT", LAP_CYAN, "Measuring: a ping a second to each");
    else if (hg == ND_DEAD && hi == ND_DEAD)
        V("DOWN", LAP_RED, hw >= ND_BAD ? "Wi-Fi too weak: nothing answers" : "Nothing answers past the board");
    else if (hi == ND_DEAD && hg != ND_DEAD) V("DOWN", LAP_RED, "Internet down, LAN fine");
    else if (hg == ND_DEAD) V("OK", LAP_GREEN, "Router ignores ping; internet fine");
    else if (hw == ND_BAD) V("WEAK", LAP_YELLOW, "Wi-Fi weak (%d dBm): move closer", nd_ws.rssi);
    else if (hg == ND_BAD) V("SLOW", LAP_YELLOW, hw == ND_FAIR ? "Wi-Fi busy: router %s ms" : "Router slow: %s ms", a);
    else if (hi == ND_BAD) {
        if (loss_pct(&i) >= 15) V("LOSS", LAP_YELLOW, "Internet losing packets (%d%%)", loss_pct(&i));
        else V("SLOW", LAP_YELLOW, "Internet slow: %s ms", b);
    } else if (i.jit > 40 || g.jit > 15) V("JITTER", LAP_YELLOW, "Jittery: calls may stutter");
    else if (hg == ND_FAIR || hi == ND_FAIR || hw == ND_FAIR) V("FAIR", LAP_CYAN, "Working, a little slow");
    else V("GOOD", LAP_GREEN, "All good");
#undef V
}

/* ---- the chain ------------------------------------------------------------ */
/* A link's wire, its texture saying the same as its colour: = good, - fair,
   ~ bad, a broken run with an x when nothing comes back, dots unknown. */
static void link(int a, int b, int y, int h) {
    const uint8_t at = nd_hue(nd_health_hue(h));
    const int mid = (a + b) / 2;
    for (int x = a; x <= b; x++) {
        int16_t c = '.';
        if (h == ND_GOOD) c = '=';
        else if (h == ND_FAIR) c = '-';
        else if (h == ND_BAD) c = '~';
        else if (h == ND_DEAD) c = x == mid ? 'x' : (x - a) % 2 ? ' ' : '-';
        nd_cell(x, y, c, h == ND_UNKNOWN ? LAP_UI_FAINT : at);
    }
}
static int leg_ms(int32_t rtt_us) { int ms = rtt_us < 0 ? 450 : 150 + rtt_us / 1000; return ms > 450 ? 450 : ms; }
/* An echo's trip: out from a to b and back, skipping the columns between
   skip0..skip1 (inside the router). */
static void trip(const probe_t *p, int a, int b, int y, int skip0, int skip1, uint8_t hue) {
    if (!p->ev || b <= a) return;
    const int leg = leg_ms(p->ev_rtt), t = (int)(nd_now - p->ev_ms);
    int x = -1;
    int16_t g = 0;
    if (t < leg) { x = nd_along(a, b, t, leg); g = '>'; }
    else if (t < 2 * leg && p->ev_rtt >= 0) { x = nd_along(b, a, t - leg, leg); g = '<'; }
    else if (p->ev_rtt < 0 && t < leg + 900) { x = b; g = 'X'; hue = LAP_RED | LAP_BRIGHT; }
    if (x >= 0 && (x < skip0 || x > skip1)) nd_cell(x, y, g, nd_hue(hue));
}
static int chain(int y) {
    const stats_t g = stats(&pr[0]), i = stats(&pr[1]);
    const int hg = health(&g, 0), hi = health(&i, 1), hw = wifi_health();
    const int avail = nd_W - X0 * 2;
    int L = (avail - 20) / 2;
    if (L > 30) L = 30;
    if (L < 6) L = 6;
    const int x0 = X0 + (avail - (20 + 2 * L)) / 2;
    const int bx = x0, a1 = bx + 6, rx = a1 + L, a2 = rx + 7, gx = a2 + L;
    const uint8_t white = LAP_UI_TEXT, yel = nd_hue(LAP_YELLOW | LAP_BRIGHT), blu = nd_hue(LAP_BLUE | LAP_BRIGHT);
    /* BOARD: the handheld, its prompt lit while the pings run */
    nd_put(bx, y, 6, nd_hue(LAP_CYAN | LAP_BRIGHT), ".----.");
    nd_put(bx, y + 1, 6, nd_hue(LAP_CYAN | LAP_BRIGHT), "|    |");
    nd_put(bx + 1, y + 1, 3, nd_hue(nd_pulse_running() ? LAP_GREEN | LAP_BRIGHT : LAP_WHITE), " >_");
    nd_put(bx, y + 2, 6, nd_hue(LAP_CYAN | LAP_BRIGHT), "'-==-'");
    /* ROUTER: three lamps, Wi-Fi, LAN and WAN, each in its link's colour */
    nd_put(rx, y, 7, nd_hue(nd_health_hue(hw)), " \\ | / ");
    nd_put(rx, y + 1, 7, yel, "[     ]");
    nd_cell(rx + 2, y + 1, hw == ND_UNKNOWN ? '.' : 'o', nd_hue(nd_health_hue(hw)));
    nd_cell(rx + 3, y + 1, hg == ND_UNKNOWN ? '.' : 'o', nd_hue(nd_health_hue(hg)));
    nd_cell(rx + 4, y + 1, hi == ND_UNKNOWN ? '.' : 'o', nd_hue(nd_health_hue(hi)));
    nd_put(rx, y + 2, 7, yel, " '---' ");
    /* INTERNET: a globe, blue sea and green land */
    const uint8_t land = nd_hue(LAP_GREEN | LAP_BRIGHT), sea = blu;
    nd_put(gx, y, 7, sea, " .-~-. ");
    nd_put(gx, y + 1, 7, sea, "(     )");
    nd_put(gx + 2, y + 1, 3, land, "~:~");
    nd_put(gx, y + 2, 7, sea, " '-~-' ");
    nd_cell(gx + 3, y, '~', land);
    nd_cell(gx + 3, y + 2, '~', land);
    /* the links and what crosses them */
    /* the first link is the worse of the radio and the LAN; a router that
       ignores ping while the internet answers does not break it */
    int h1 = hw;
    if (hg != ND_UNKNOWN && !(hg == ND_DEAD && hi != ND_DEAD && hi != ND_UNKNOWN) && hg > h1) h1 = hg;
    link(a1, rx - 1, y + 1, h1);
    link(a2, gx - 1, y + 1, hi);
    trip(&pr[0], a1, rx - 1, y + 1, 0, -1, LAP_CYAN | LAP_BRIGHT);
    trip(&pr[1], a1, gx - 1, y + 1, rx, a2 - 1, LAP_MAGENTA | LAP_BRIGHT);
    char t[24], ms[12];
    if (nd_net.kind == LAP_NETIF_WIFI && nd_ws.connected) snprintf(t, sizeof(t), "wifi %d", nd_ws.rssi);
    else snprintf(t, sizeof(t), "%s", nd_net.kind == LAP_NETIF_WIFI ? "no wifi" : nd_net.kind == LAP_NETIF_ETH ? "cable" : "link");
    nd_centre(a1, rx - 1, y, nd_hue(nd_health_hue(hw)), t);
    if (!g.n) snprintf(t, sizeof(t), "%s", pr[0].err ? nd_err(pr[0].err) : nd_net.gateway[0] ? "lan" : "no gateway");
    else if (!g.last_ok) snprintf(t, sizeof(t), "timeout");
    else { ms_short(ms, sizeof(ms), g.last); snprintf(t, sizeof(t), "%s ms", ms); }
    nd_centre(a1, rx - 1, y + 2, nd_hue(g.n ? nd_health_hue(hg) : LAP_WHITE), t);
    if (g.n && i.n && g.avg > 0 && i.avg > 0) {
        ms_short(ms, sizeof(ms), i.avg > g.avg ? i.avg - g.avg : 0);
        snprintf(t, sizeof(t), "wan +%s", ms);
    } else snprintf(t, sizeof(t), "wan");
    nd_centre(a2, gx - 1, y, LAP_UI_DIM, t);
    if (!i.n) snprintf(t, sizeof(t), "%s", pr[1].err ? nd_err(pr[1].err) : "");
    else if (!i.last_ok) snprintf(t, sizeof(t), "timeout");
    else { ms_short(ms, sizeof(ms), i.last); snprintf(t, sizeof(t), "%s ms", ms); }
    nd_centre(a2, gx - 1, y + 2, nd_hue(i.n ? nd_health_hue(hi) : LAP_WHITE), t);
    /* names, then addresses */
    nd_put(bx, y + 3, 6, white, "BOARD");
    nd_centre(rx - 2, rx + 8, y + 3, yel, "ROUTER");
    nd_put(gx + 7 - 8, y + 3, 8, blu, "INTERNET");
    nd_put(bx, y + 4, 15, LAP_UI_DIM, "%s", nd_net.ip[0] ? nd_net.ip : "-");
    nd_centre(rx - 4, rx + 10, y + 4, LAP_UI_DIM, nd_net.gateway[0] ? nd_net.gateway : "-");
    const int hl = (int)strlen(nd_pulse_host) > 15 ? 15 : (int)strlen(nd_pulse_host);
    nd_put(gx + 7 - hl, y + 4, hl, nd_hue(LAP_CYAN | LAP_BRIGHT), "%.15s", nd_pulse_host);
    return y + 5;
}

/* ---- the traces ------------------------------------------------------------ */
static float nice_top(float v) {
    static const float s[] = {1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000};
    for (unsigned k = 0; k < sizeof(s) / sizeof(s[0]); k++) if (v <= s[k]) return s[k];
    return 2000;
}
/* A framed braille trace: x, y, w wide, gh rows of graph inside the frame. */
static void trace(int x, int y, int w, int gh, const probe_t *p, const char *title, uint8_t hue) {
    if (w < 16 || !nd_vis(y) || !nd_vis(y + gh + 1)) return;
    lap_box(x, y, w, gh + 2, title, nd_hue(hue));
    const int gx = x + 6, gw = w - 7;
    float top = 1;
    for (int i = 0; i < p->n; i++) if (p->v[i] >= 0 && (float)p->v[i] / 1000.0f > top) top = (float)p->v[i] / 1000.0f;
    top = nice_top(top);
    char tl[8];
    if (top >= 1000) snprintf(tl, sizeof(tl), "%ds", (int)(top / 1000));
    else if (top < 100) snprintf(tl, sizeof(tl), "%dms", (int)top);
    else snprintf(tl, sizeof(tl), "%d", (int)top);
    nd_put(x + 1, y + 1, 4, LAP_UI_DIM, "%4s", tl);
    nd_put(x + 1, y + gh, 4, LAP_UI_DIM, "%4s", "0");
    for (int r = 0; r < gh; r++) nd_cell(gx - 1, y + 1 + r, ':', LAP_UI_FAINT);
    if (!p->n) {
        for (int c = gx; c < gx + gw; c++) nd_cell(c, y + gh, '.', LAP_UI_FAINT);
        return;
    }
    /* a sample a dot column, two a cell; a line, broken where pings timed out */
    const int show = p->n < gw * 2 ? p->n : gw * 2, first = p->n - show;
    for (int i = 0; i < show; i++) {
        const int32_t v = p->v[first + i];
        fv[i] = v < 0 ? NAN : (float)v / 1000.0f;
    }
    nd_plot(gx, y + 1, gw, gh, fv, show, 0, top, nd_hue(hue));
    /* timeouts: a red x on the floor under where they fell */
    for (int i = 0; i < show; i++)
        if (p->v[first + i] < 0) nd_cell(gx + gw - 1 - (show - 1 - i) / 2, y + gh + 1, 'x', nd_hue(LAP_RED | LAP_BRIGHT));
}
static void trace_stats(int x, int y, int w, const probe_t *p, int k) {
    if (!nd_vis(y)) return;
    const stats_t s = stats(p);
    if (!s.n) { nd_put(x, y, w, LAP_UI_DIM, "no samples yet"); return; }
    char a[12], j[12], mx[12];
    ms_short(a, sizeof(a), s.avg);
    ms_short(j, sizeof(j), s.jit);
    ms_short(mx, sizeof(mx), s.max);
    const int l = loss_pct(&s), h = health(&s, k);
    struct { const char *k; char v[12]; uint8_t hue; } f[4] = {
        {"avg", "", nd_health_hue(h)}, {"jit", "", s.jit > (k ? 40 : 15) ? LAP_YELLOW | LAP_BRIGHT : LAP_CYAN | LAP_BRIGHT},
        {"max", "", LAP_MAGENTA | LAP_BRIGHT}, {"loss", "", l ? LAP_RED | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT}};
    snprintf(f[0].v, sizeof(f[0].v), "%s", a);
    snprintf(f[1].v, sizeof(f[1].v), "%s", j);
    snprintf(f[2].v, sizeof(f[2].v), "%s", mx);
    snprintf(f[3].v, sizeof(f[3].v), "%d%%", l);
    int cx = x;
    for (int i = 0; i < 4 && cx < x + w; i++) {
        nd_put(cx, y, x + w - cx, LAP_UI_DIM, "%s", f[i].k);
        cx += (int)strlen(f[i].k) + 1;
        nd_put(cx, y, x + w - cx, nd_hue(f[i].hue), "%s", f[i].v);
        cx += (int)strlen(f[i].v) + 2;
    }
    if (cx + 6 < x + w) nd_put(x + w - 4, y, 4, LAP_UI_DIM, "%3ds", s.n);
}
static void wifi_trace(int x, int y, int w, int gh) {
    if (w < 16 || !nd_vis(y) || !nd_vis(y + gh + 1)) return;
    char title[48];
    if (nd_net.kind == LAP_NETIF_WIFI && nd_ws.connected) snprintf(title, sizeof(title), "WI-FI %d dBm  ch %u", nd_ws.rssi, nd_ws.channel);
    else if (nd_net.kind == LAP_NETIF_ETH) snprintf(title, sizeof(title), "WI-FI  idle: traffic on Ethernet");
    else snprintf(title, sizeof(title), "WI-FI");
    const uint8_t hue = nd_health_hue(wifi_health());
    lap_box(x, y, w, gh + 2, title, nd_hue(LAP_GREEN));
    const int gx = x + 6, gw = w - 7;
    nd_put(x + 1, y + 1, 4, LAP_UI_DIM, "%4s", "-30");
    nd_put(x + 1, y + gh, 4, LAP_UI_DIM, "%4s", "-95");
    for (int r = 0; r < gh; r++) nd_cell(gx - 1, y + 1 + r, ':', LAP_UI_FAINT);
    if (!rssi_n) return;
    const int show = rssi_n < gw * 2 ? rssi_n : gw * 2, first = rssi_n - show;
    for (int i = 0; i < show; i++) fv[i] = rssi_v[first + i] <= -127 ? NAN : (float)rssi_v[first + i];
    nd_plot(gx, y + 1, gw, gh, fv, show, -95, -30, nd_hue(hue));
}

void nd_pulse_draw(int y) {
    y = chain(y + 1) + 1;
    /* the verdict on a lamp */
    char word[12], line[64];
    uint8_t vh;
    verdict(word, sizeof(word), line, sizeof(line), &vh);
    if (nd_vis(y)) {
        const int x = lap_ui_chip(X0, y, word, true, vh);
        nd_put(x + 1, y, nd_W - X0 - x - 1, nd_hue(vh | LAP_BRIGHT), "%s", line);
    }
    if (!nd_desk) {
        y++;
        nd_put(X0, y, nd_W - X0 * 2, LAP_UI_DIM, "a ping a second to the router and %.20s", nd_pulse_host);
    }
    y += 2;
    const int A = nd_W - X0 * 2;
    char t0[40], t1[40];
    snprintf(t0, sizeof(t0), "ROUTER %s", nd_net.gateway[0] ? nd_net.gateway : "");
    snprintf(t1, sizeof(t1), "INTERNET %.20s", nd_pulse_host);
    const int R = nd_clip1 - y;
    if (nd_desk) {
        /* three across: router, internet, Wi-Fi */
        int gh = R - 4;
        if (gh > 10) gh = 10;
        if (gh < 2) gh = 2;
        const int cw = (A - 4) / 3;
        trace(X0, y, cw, gh, &pr[0], t0, LAP_CYAN | LAP_BRIGHT);
        trace(X0 + cw + 2, y, cw, gh, &pr[1], t1, LAP_MAGENTA | LAP_BRIGHT);
        wifi_trace(X0 + 2 * (cw + 2), y, A - 2 * (cw + 2), gh);
        trace_stats(X0 + 1, y + gh + 2, cw - 1, &pr[0], 0);
        trace_stats(X0 + cw + 3, y + gh + 2, cw - 1, &pr[1], 1);
        return;
    }
    /* stacked: router, internet, then the Wi-Fi signal when there is room */
    const int wifi_rows = R >= 26 ? 6 : 0;
    int gh = (R - wifi_rows) / 2 - 4;
    if (gh > 10) gh = 10;
    if (gh < 2) gh = 2;
    trace(X0, y, A, gh, &pr[0], t0, LAP_CYAN | LAP_BRIGHT);
    trace_stats(X0 + 1, y + gh + 2, A - 2, &pr[0], 0);
    y += gh + 4;
    trace(X0, y, A, gh, &pr[1], t1, LAP_MAGENTA | LAP_BRIGHT);
    trace_stats(X0 + 1, y + gh + 2, A - 2, &pr[1], 1);
    y += gh + 4;
    if (wifi_rows) wifi_trace(X0, y, A, 3);
}
