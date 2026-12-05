/* NET DIAG: a live picture of the connection (PULSE), ping, traceroute, a
   DNS race, what is on the network (DISCOVER), how the internet sees the
   board (WHO AM I), Wake-on-LAN and the interface's addresses, one tab each.
   API 2.8 (lap_ping_*, lap_dns_*, lap_net_info, lap_arp_table) with the 2.4
   UDP, HTTP and mDNS calls.

   Tabs along the top (the < name > keys on the handheld, every tab in a
   row on a wide screen), the board's keys along the bottom; tap the target
   line to type a new one. Long tabs follow the finger. Every tab fills
   whatever width it is given. This file: the frame, input, the shared
   helpers and the PING, TRACE, WOL and INFO tabs; the others have a file
   each (nd_pulse.c, nd_dns.c, nd_disc.c, nd_who.c). */
#include "nd.h"
#include "lap_scroll.h"
#include "lap_art.h"

LAP_ICON_PX("....................", "....................", "..ffffffffffffffff..", "..f..............f..",
            "..f.a............f..", "..f.aa...........f..", "..f.a.a......a...f..", "..f.a..a....a.a..f..",
            "..f.a...a..a...a.f..", "..f.a....aa.....af..", "..f.a............f..", "..f.aaaaaaaaaaaa.f..",
            "..f..............f..", "..ffffffffffffffff..", "........ffff........", "......ffffffff......",
            "....................", "....................");

/* the shared frame (nd.h) */
int nd_W, nd_H, nd_clip0, nd_clip1;
bool nd_desk, nd_clipping;
uint32_t nd_now;
lap_net_info_t nd_net;
lap_wifi_status_t nd_ws;
lap_caps_t nd_caps;
#define W nd_W
#define H nd_H
#define desk nd_desk
#define now nd_now
#define net nd_net
#define ws nd_ws
#define clip0 nd_clip0
#define clip1 nd_clip1
#define clipping nd_clipping
#define put nd_put
#define cell nd_cell
#define vis nd_vis
#define hue nd_hue
#define centre nd_centre
#define along nd_along
#define say nd_say
#define err_text nd_err
#define ms_text nd_ms_text
#define parse_ip nd_parse_ip

enum { T_PULSE, T_PING, T_TRACE, T_DNS, T_DISC, T_WHO, T_WOL, T_INFO, TABS };
static const char *const tab_names[TABS] = {"PULSE", "PING", "TRACE", "DNS", "DISCOVER", "WHO AM I", "WOL", "INFO"};
static int tab, dialog, dialog_for;
static int scroll, smax, kr, tbr;   /* tbr: the tab strip's rows */
static bool dragging;
static int top;                     /* the row the tabs start on: under the header art when there is one */
static uint32_t tab_at;             /* when this tab was picked: the header types its command once */
static lap_scroll_t drag;
static char status[80];
static uint32_t status_at;

/* ping */
#define HIST 256
static char ping_host[64];
static int ping_h, ping_sent, ping_recv;
static uint32_t ping_min, ping_max;
static uint64_t ping_sum;
static int32_t hist[HIST];          /* rtt us, -1 timeout */
static float histf[HIST];           /* the same in ms for the braille graph */
static uint32_t ping_ev_ms;         /* the last reply or timeout, and its rtt, for the path animation */
static int32_t ping_ev_rtt;
static bool ping_ev;
static int hist_n;
static char ping_log[12][64];
static int log_n;
/* traceroute */
#define MAXHOP 30
#define PROBES 3
static char trace_host[64];
static struct { char from[16]; int32_t rtt[PROBES]; uint8_t n, type, code, active; uint32_t at; } hops[MAXHOP];
static struct { int h, hop; } tr[4];
static int trace_next, trace_last;  /* next hop to probe; 0 or the destination's hop */
static bool tracing;
/* wake-on-lan */
static char wol_mac[24], wol_to[24];
static int wol_h, wol_sent;
static char wol_log[6][64];
static int wol_n;
static uint32_t wol_ev_ms;          /* the last magic packet, for its trip across */
/* info */
static lap_arp_entry_t arp[32];
static int arp_n;
static uint32_t arp_at;

/* ---- shared helpers ------------------------------------------------------------ */
void nd_put(int x, int y, int w, uint8_t attr, const char *fmt, ...) {
    if (w <= 0 || y < 0 || y >= H) return;
    if (clipping && (y < clip0 || y >= clip1)) return;
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if ((int)strlen(b) > w) b[w] = 0;
    lap_put_str(x, y, b, attr);
}
void nd_say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof(status), fmt, ap);
    va_end(ap);
    status_at = lap_millis();
}
const char *nd_err(int e) {
    switch (e) {
    case LAP_IO_ENOTFOUND: return "name not found";
    case LAP_IO_ENETDOWN: return "network down";
    case LAP_IO_ETIMEOUT: return "timed out";
    case LAP_IO_EACCES: return "no network permission";
    case LAP_IO_EBUSY: return "busy";
    case LAP_IO_EINVAL: return "invalid";
    case LAP_IO_ENOTSUP: return "not on this board";
    case LAP_IO_ETLS: return "TLS failed";
    case LAP_IO_ELIMIT: return "too big";
    case LAP_IO_ECLOSED: return "closed";
    default: return "error";
    }
}
bool nd_has_cable(void) {
    lap_net_info_t e = {.size = sizeof(e), .version = 1};
    return lap_net_info(LAP_NETIF_ETH, &e) == 0 && e.kind == LAP_NETIF_ETH;
}
void nd_ms_text(char *out, size_t cap, int32_t us) {
    if (us < 0) snprintf(out, cap, "*");
    else snprintf(out, cap, us < 10000 ? "%.2f" : us < 100000 ? "%.1f" : "%.0f", us / 1000.0);
}
bool nd_vis(int y) { return y >= 0 && y < H && (!clipping || (y >= clip0 && y < clip1)); }
void nd_cell(int x, int y, int16_t ch, uint8_t a) { if (vis(y) && x >= 0 && x < W) lap_put_cell(x, y, ch, a); }
void nd_field(int y, const char *name, const char *value, uint8_t h) {
    const int w = W - X0 * 2;
    put(X0, y, 7, LAP_UI_DIM, "%s", name);
    put(X0 + 7, y, 1, hue(h & 7), "[");
    put(X0 + 9, y, w - 13, value[0] ? LAP_UI_TEXT : LAP_UI_DIM, "%s", value[0] ? value : "tap to set");
    put(X0 + w - 3, y, 1, hue(h & 7), "]");
    put(X0 + w - 1, y, 1, hue(LAP_YELLOW | LAP_BRIGHT), ">");
}
void nd_rule(int y, const char *title, uint8_t h) {
    if (!vis(y)) return;
    const int w = W - X0 * 2;
    for (int x = 0; x < w; x++) lap_put_cell(X0 + x, y, '-', hue(h & 7));
    put(X0 + 2, y, w - 2, hue(h), " %s ", title);
}
void nd_centre(int a, int b, int y, uint8_t attr, const char *t) {
    int n = (int)strlen(t), w = b - a + 1;
    if (n > w) n = w;
    put(a + (w - n) / 2, y, n, attr, "%s", t);
}
/* x for a thing at t of 0..span along a..b */
int nd_along(int a, int b, int t, int span) { return span > 0 ? a + (b - a) * (t < 0 ? 0 : t > span ? span : t) / span : a; }
uint8_t nd_health_hue(int h) {
    switch (h) {
    case ND_GOOD: return LAP_GREEN | LAP_BRIGHT;
    case ND_FAIR: return LAP_YELLOW | LAP_BRIGHT;
    case ND_BAD: return LAP_RED | LAP_BRIGHT;
    case ND_DEAD: return LAP_RED;
    default: return LAP_WHITE;
    }
}
bool nd_parse_ip(const char *s, uint32_t *out) {
    uint32_t a = 0;
    for (int i = 0; i < 4; i++) {
        char *end;
        long v = strtol(s, &end, 10);
        if (end == s || v < 0 || v > 255 || (i < 3 && *end != '.')) return false;
        a = a << 8 | (uint32_t)v;
        s = end + (i < 3);
    }
    *out = a;
    return true;
}
void nd_plot(int x, int y, int w, int h, const float *v, int n, float lo, float hi, uint8_t attr) {
    static uint8_t dots[16][128];
    static const uint8_t bit[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};
    if (w > 128) w = 128;
    if (h > 16) h = 16;
    if (w <= 0 || h <= 0 || hi <= lo) return;
    memset(dots, 0, sizeof(dots));
    const int cols = w * 2, rows = h * 4, first = n > cols ? n - cols : 0, x0 = cols - (n - first);
    int prev = -1;
    for (int i = first; i < n; i++) {
        const float f = v[i];
        if (f != f) { prev = -1; continue; }            /* NAN: a gap */
        float t = (f - lo) / (hi - lo);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        const int r = rows - 1 - (int)(t * (float)(rows - 1) + 0.5f), c = x0 + i - first;
        int a = r, b = r;                               /* joined to the last value by a vertical run */
        if (prev >= 0 && prev < r) { a = prev + 1; b = r; }
        else if (prev >= 0 && prev > r) { a = r; b = prev - 1; }
        for (int k = a; k <= b; k++) dots[k / 4][c / 2] |= bit[c & 1][k & 3];
        prev = r;
    }
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++)
            if (dots[r][c]) cell(x + c, y + r, LAP_BRAILLE(dots[r][c]), attr);
}
/* A word in a three-row box, .----. | LS | '----'; returns its width. */
static int node(int x, int y, const char *word, uint8_t frame, uint8_t text) {
    char rule[40];
    int n = (int)strlen(word);
    if (n > 34) n = 34;
    memset(rule, '-', (size_t)n + 2);
    rule[n + 2] = 0;
    put(x, y, n + 4, frame, ".%s.", rule);
    put(x, y + 1, 1, frame, "|");
    put(x + 2, y + 1, n, text, "%.*s", n, word);
    put(x + n + 3, y + 1, 1, frame, "|");
    put(x, y + 2, n + 4, frame, "'%s'", rule);
    return n + 4;
}
/* A wire from a to b on row y: dashes with a bead every third cell. */
static void wire(int a, int b, int y, uint8_t attr) {
    for (int x = a; x <= b; x++) cell(x, y, (x - a) % 3 == 1 ? '.' : '-', attr);
}

/* ---- ping --------------------------------------------------------------------- */
static void ping_stop(void) { if (ping_h > 0) lap_ping_stop(ping_h); ping_h = 0; }
static void ping_reset(void) {
    ping_sent = ping_recv = hist_n = log_n = 0;
    ping_min = ping_max = 0; ping_sum = 0;
    ping_ev = false;
}
static void ping_start(void) {
    ping_stop();
    ping_reset();
    lap_ping_config_t c = {.size = sizeof(c), .version = 1, .count = 1000, .interval_ms = 1000, .timeout_ms = 2000};
    ping_h = lap_ping_start(ping_host, &c);
    if (ping_h < 0) { say("Ping: %s", err_text(ping_h)); ping_h = 0; }
}
static void ping_poll(void) {
    lap_ping_reply_t r;
    int e = LAP_IO_EAGAIN;
    while (ping_h > 0 && (e = lap_ping_next(ping_h, &r)) == 1) {
        char line[64], ms[12];
        ping_sent++;
        int32_t v = -1;
        if (r.type == LAP_PING_REPLY) {
            ping_recv++;
            v = (int32_t)r.rtt_us;
            ping_sum += r.rtt_us;
            if (!ping_min || r.rtt_us < ping_min) ping_min = r.rtt_us;
            if (r.rtt_us > ping_max) ping_max = r.rtt_us;
            ms_text(ms, sizeof(ms), v);
            snprintf(line, sizeof(line), "seq=%-3u %-15s ttl=%-3u %s ms", r.seq, r.from, r.ttl, ms);
        } else if (r.type == LAP_PING_TIMEOUT) snprintf(line, sizeof(line), "seq=%-3u timeout", r.seq);
        else snprintf(line, sizeof(line), "seq=%-3u %-15s %s", r.seq, r.from,
                      r.type == LAP_PING_UNREACHABLE ? "unreachable" : "ttl exceeded");
        ping_ev = true; ping_ev_ms = lap_millis(); ping_ev_rtt = v;
        if (hist_n == HIST) { memmove(hist, hist + 1, sizeof(hist) - sizeof(hist[0])); hist_n--; }
        hist[hist_n++] = v;
        if (log_n == 12) { memmove(ping_log, ping_log + 1, sizeof(ping_log) - sizeof(ping_log[0])); log_n--; }
        snprintf(ping_log[log_n++], sizeof(ping_log[0]), "%s", line);
    }
    if (ping_h > 0 && e != LAP_IO_EAGAIN && e != 1) {
        if (e) say("Ping: %s", err_text(e));
        ping_stop();
    }
}
/* The path: the board, the wire, the host. A packet runs out and its echo
   runs back each time a reply lands; each leg takes 200 ms plus the round
   trip in ms (at most 450), so a far host is visibly slower than the LAN. */
static int leg_ms(int32_t rtt_us) { int ms = rtt_us < 0 ? 450 : 200 + rtt_us / 1000; return ms > 450 ? 450 : ms; }
static void ping_path(int y) {
    const bool live = ping_h > 0;
    char hb[24];
    snprintf(hb, sizeof(hb), "%.16s", ping_host[0] ? ping_host : "?");
    const int lw = node(X0, y, "LS", hue(LAP_CYAN | LAP_BRIGHT), hue(LAP_GREEN | LAP_BRIGHT));
    const int hw = (int)strlen(hb) + 4, hx = W - X0 - hw;
    node(hx, y, hb, hue(LAP_YELLOW), live ? hue(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_DIM);
    const int a = X0 + lw, b = hx - 1;
    wire(a, b, y + 1, live ? hue(LAP_BLUE | LAP_BRIGHT) : LAP_UI_FAINT);
    char lab[40];
    uint8_t la = LAP_UI_DIM;
    if (ping_ev) {
        const int leg = leg_ms(ping_ev_rtt), t = (int)(now - ping_ev_ms);
        if (t < leg) {
            const int x = along(a, b - 1, t, leg);
            cell(x, y + 1, 'o', hue(LAP_CYAN | LAP_BRIGHT));
            cell(x + 1, y + 1, '>', hue(LAP_CYAN | LAP_BRIGHT));
        } else if (t < 2 * leg && ping_ev_rtt >= 0) {
            const int x = along(b, a + 1, t - leg, leg);
            cell(x - 1, y + 1, '<', hue(LAP_GREEN | LAP_BRIGHT));
            cell(x, y + 1, 'o', hue(LAP_GREEN | LAP_BRIGHT));
        }
        if (ping_ev_rtt < 0 && t >= leg) cell(b, y + 1, 'x', hue(LAP_UI_ALARM));
        char ms[12];
        ms_text(ms, sizeof(ms), ping_ev_rtt);
        if (ping_ev_rtt < 0) { snprintf(lab, sizeof(lab), "no echo"); la = hue(LAP_UI_ALARM); }
        else { snprintf(lab, sizeof(lab), "echo %s ms", ms); la = hue(LAP_GREEN | LAP_BRIGHT); }
    } else snprintf(lab, sizeof(lab), live ? "waiting for an echo" : "START: one ping a second");
    centre(a, b, y + 2, la, lab);
    centre(a, b, y, hue(LAP_BLUE), "ICMP echo");
}
static void draw_ping(int y) {
    nd_field(y, "Host", ping_host, LAP_YELLOW);
    y += 2;
    ping_path(y);
    y += 4;
    char a[16], b[16], c[16];
    ms_text(a, sizeof(a), ping_min ? (int32_t)ping_min : -1);
    ms_text(b, sizeof(b), ping_recv ? (int32_t)(ping_sum / ping_recv) : -1);
    ms_text(c, sizeof(c), ping_max ? (int32_t)ping_max : -1);
    int loss = ping_sent ? (ping_sent - ping_recv) * 100 / ping_sent : 0;
    if (vis(y)) {
        put(X0, y, 5, LAP_UI_DIM, "sent");
        put(X0 + 5, y, 6, LAP_UI_TEXT, "%d", ping_sent);
        put(X0 + 12, y, 9, LAP_UI_DIM, "received");
        put(X0 + 21, y, 6, hue(LAP_GREEN | LAP_BRIGHT), "%d", ping_recv);
        put(X0 + 28, y, 5, LAP_UI_DIM, "lost");
        put(X0 + 33, y, 6, hue(ping_sent - ping_recv ? LAP_RED | LAP_BRIGHT : LAP_WHITE), "%d", ping_sent - ping_recv);
    }
    y++;
    /* min / avg / max as chips, lit once there is a round trip */
    if (vis(y)) {
        char t[3][24];
        snprintf(t[0], sizeof(t[0]), "MIN %s", a);
        snprintf(t[1], sizeof(t[1]), "AVG %s", b);
        snprintf(t[2], sizeof(t[2]), "MAX %s", c);
        static const uint8_t hues[3] = {LAP_CYAN | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT};
        int x = X0;
        for (int i = 0; i < 3; i++) x = lap_ui_chip(x, y, t[i], ping_recv > 0, hues[i]);
        put(x, y, W - X0 - x, LAP_UI_DIM, "ms");
    }
    y++;
    /* loss on the board's ASCII meter, its colour by how bad */
    put(X0, y, 5, LAP_UI_DIM, "LOSS");
    if (vis(y)) lap_ui_meter(X0 + 5, y, W - X0 * 2 - 10, ping_sent ? loss / 100.0f : 0,
                             loss >= 20 ? LAP_RED | LAP_BRIGHT : loss ? LAP_YELLOW | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT);
    put(W - X0 - 4, y, 4, loss ? hue(LAP_UI_ALARM) : hue(LAP_UI_LIVE), "%3d%%", loss);
    y += 2;
    /* the round trips in a framed braille graph; timeouts are x on its floor.
       A wide screen puts the log beside the graph and gives the graph the height */
    const int avail = clip1 - y;
    int gh = desk ? avail - 2 : avail - 2 - log_n;
    if (!desk && gh < avail / 2 - 2) gh = avail / 2 - 2;
    if (gh > 14) gh = 14;
    if (gh < 3) gh = 3;
    const int bw = desk ? (W - X0 * 2) * 3 / 5 : W - X0 * 2, gx = X0 + 7, gw = bw - 8;
    int32_t topv = 1000;
    const int shown = hist_n < gw * 2 ? hist_n : gw * 2;      /* a ping a dot column, two a cell */
    for (int i = hist_n - shown; i < hist_n; i++) if (hist[i] > topv) topv = hist[i];
    topv = (topv + 999) / 1000 * 1000;
    char tl[12], box[24];
    ms_text(tl, sizeof(tl), topv);
    snprintf(box, sizeof(box), "RTT ms  %d", hist_n);
    if (vis(y) && vis(y + gh + 1)) lap_box(X0, y, bw, gh + 2, box, hue(LAP_BLUE | LAP_BRIGHT));
    put(X0 + 1, y + 1, 6, LAP_UI_DIM, "%5s", tl);
    put(X0 + 1, y + gh, 6, LAP_UI_DIM, "%5s", "0");
    for (int r = 0; r < gh; r++) cell(gx - 1, y + 1 + r, ':', LAP_UI_FAINT);
    if (shown > 0 && vis(y + 1) && vis(y + gh)) {
        for (int i = 0; i < shown; i++) {
            const int32_t v = hist[hist_n - shown + i];
            histf[i] = v < 0 ? NAN : v / 1000.0f;
        }
        nd_plot(gx, y + 1, gw, gh, histf, shown, 0, topv / 1000.0f, hue(LAP_GREEN | LAP_BRIGHT));
        for (int i = 0; i < shown; i++)
            if (hist[hist_n - shown + i] < 0) cell(gx + gw - 1 - (shown - 1 - i) / 2, y + gh + 1, 'x', hue(LAP_UI_ALARM));
    } else if (!shown)
        for (int x = gx; x < gx + gw; x++) cell(x, y + gh, '.', LAP_UI_FAINT);
    int lx = X0, lw = W - X0 * 2;
    if (desk) { lx = X0 + bw + 2; lw = W - X0 - lx; }
    else y += gh + 2;
    for (int i = log_n - (clip1 - y) > 0 ? log_n - (clip1 - y) : 0; i < log_n && y < clip1; i++)
        put(lx, y++, lw, strstr(ping_log[i], "timeout") ? hue(LAP_UI_ALARM) : i == log_n - 1 ? LAP_UI_TEXT : LAP_UI_DIM, "%s", ping_log[i]);
}

/* ---- traceroute ----------------------------------------------------------------- */
static void trace_stop(void) {
    for (int i = 0; i < 4; i++) if (tr[i].h > 0) lap_ping_stop(tr[i].h), tr[i].h = 0;
    tracing = false;
}
static void trace_start(void) {
    trace_stop();
    memset(hops, 0, sizeof(hops));
    trace_next = 1; trace_last = 0;
    tracing = true;
}
static void trace_poll(void) {
    if (!tracing) return;
    for (int i = 0; i < 4; i++) {
        if (tr[i].h > 0) {
            lap_ping_reply_t r;
            int e;
            while ((e = lap_ping_next(tr[i].h, &r)) == 1) {
                int k = tr[i].hop - 1;
                if (hops[k].n < PROBES) hops[k].rtt[hops[k].n++] = r.type == LAP_PING_TIMEOUT ? -1 : (int32_t)r.rtt_us;
                if (r.type != LAP_PING_TIMEOUT) {
                    snprintf(hops[k].from, sizeof(hops[k].from), "%s", r.from);
                    if (!hops[k].at) hops[k].at = lap_millis();
                    hops[k].type = r.type; hops[k].code = r.code;
                    if (r.type == LAP_PING_REPLY || r.type == LAP_PING_UNREACHABLE)
                        if (!trace_last || tr[i].hop < trace_last) trace_last = tr[i].hop;
                }
            }
            if (e == LAP_IO_EAGAIN) continue;
            if (e < 0) { say("Trace: %s", err_text(e)); trace_stop(); return; }
            hops[tr[i].hop - 1].active = 0;
            lap_ping_stop(tr[i].h);
            tr[i].h = 0;
        }
        if (trace_next <= MAXHOP && (!trace_last || trace_next < trace_last)) {
            lap_ping_config_t c = {.size = sizeof(c), .version = 1, .count = PROBES, .interval_ms = 50,
                                   .timeout_ms = 2000, .ttl = (uint8_t)trace_next};
            int h = lap_ping_start(trace_host, &c);
            if (h > 0) { tr[i].h = h; tr[i].hop = trace_next; hops[trace_next - 1].active = 1; trace_next++; }
        }
    }
    bool busy = false;
    for (int i = 0; i < 4; i++) {
        if (tr[i].h > 0 && trace_last && tr[i].hop > trace_last) { lap_ping_stop(tr[i].h); tr[i].h = 0; }
        busy = busy || tr[i].h > 0;
    }
    if (!busy && (trace_last || trace_next > MAXHOP)) {
        tracing = false;
        say(trace_last ? "Reached in %d hops" : "No answer within %d hops", trace_last ? trace_last : MAXHOP);
    }
}
/* A hop's colour by its round trip: near is green, far is magenta. */
static uint8_t hop_hue(int k) {
    int32_t best = -1;
    for (int p = 0; p < hops[k].n; p++) if (hops[k].rtt[p] >= 0 && (best < 0 || hops[k].rtt[p] < best)) best = hops[k].rtt[p];
    if (best < 0) return LAP_WHITE;
    return best < 10000 ? LAP_GREEN | LAP_BRIGHT : best < 40000 ? LAP_CYAN | LAP_BRIGHT : best < 100000 ? LAP_YELLOW | LAP_BRIGHT : LAP_MAGENTA | LAP_BRIGHT;
}
/* The hops as a chain hanging from the board: a node per hop that lights as
   it answers (bright for a moment when its answer lands), coloured by how
   far away it is. */
static int draw_trace(int y) {
    nd_field(y, "Host", trace_host, LAP_MAGENTA);
    y += 2;
    int shown = trace_last ? trace_last : trace_next - 1;
    if (shown > MAXHOP) shown = MAXHOP;
    put(X0, y, 4, hue(LAP_CYAN | LAP_BRIGHT), "[LS]");
    put(X0 + 5, y, W - X0 * 2 - 5, LAP_UI_DIM, "this board to %s", trace_host);
    y++;
    if (!shown) {
        /* idle: the chain as it will look, dim, with a ? at the end */
        static const char chain[] = " |  o  |  o  |  o  |  ?";
        for (int i = 0; chain[i]; i++) cell(X0 + i, y, chain[i], chain[i] == '?' ? hue(LAP_YELLOW) : LAP_UI_FAINT);
        y += 2;
        put(X0, y++, W - X0 * 2, LAP_UI_TEXT, "START: one ping per hop, 3 probes each.");
        put(X0, y++, W - X0 * 2, LAP_UI_DIM, "Each hop lights as it answers:");
        put(X0, y, 6, hue(LAP_GREEN | LAP_BRIGHT), "<10ms");
        put(X0 + 7, y, 6, hue(LAP_CYAN | LAP_BRIGHT), "<40ms");
        put(X0 + 14, y, 7, hue(LAP_YELLOW | LAP_BRIGHT), "<100ms");
        put(X0 + 22, y++, 8, hue(LAP_MAGENTA | LAP_BRIGHT), "further");
        return y;
    }
    put(X0 + 3, y, W - X0 * 2 - 3, hue(LAP_YELLOW), "HOP ADDRESS           RTT ms");
    y++;
    for (int k = 0; k < shown; k++) {
        const bool fresh = hops[k].at && now - hops[k].at < 700;
        cell(X0 + 1, y, '|', fresh ? hue(LAP_WHITE | LAP_BRIGHT) : hue(LAP_BLUE));
        y++;
        char line[96], ms[PROBES][12];
        for (int p = 0; p < PROBES; p++) {
            if (p < hops[k].n) ms_text(ms[p], sizeof(ms[p]), hops[k].rtt[p]);
            else snprintf(ms[p], sizeof(ms[p]), hops[k].active ? "." : "");
        }
        const bool dest = k + 1 == trace_last, unreach = hops[k].type == LAP_PING_UNREACHABLE;
        int16_t g;
        uint8_t ga;
        if (unreach) { g = '!'; ga = hue(LAP_UI_ALARM); }
        else if (dest) { g = '@'; ga = hue(LAP_YELLOW | LAP_BRIGHT); }
        else if (hops[k].from[0]) { g = fresh ? '*' : 'O'; ga = fresh ? hue(LAP_WHITE | LAP_BRIGHT) : hue(hop_hue(k)); }
        else if (hops[k].active) { g = 'o'; ga = hue(LAP_YELLOW); }
        else { g = '*'; ga = LAP_UI_FAINT; }
        cell(X0 + 1, y, g, ga);
        snprintf(line, sizeof(line), "%2d  %-15.15s %6s %6s %6s%s", k + 1, hops[k].from[0] ? hops[k].from : "*", ms[0], ms[1],
                 ms[2], unreach ? " !U" : "");
        put(X0 + 3, y, W - X0 * 2 - 3, dest ? hue(LAP_YELLOW | LAP_BRIGHT) : hops[k].from[0] ? hue(hop_hue(k)) : LAP_UI_DIM, "%s", line);
        y++;
    }
    if (trace_last) put(X0, y++, W - X0 * 2, LAP_UI_DIM, "Reached %s in %d hops.", trace_host, trace_last);
    /* the same path laid flat: LS -O-O-*-@ */
    y++;
    int x = X0;
    put(x, y, 2, hue(LAP_CYAN | LAP_BRIGHT), "LS");
    x += 2;
    for (int k = 0; k < shown && x + 3 < W - X0; k++) {
        const bool dest = k + 1 == trace_last;
        cell(x++, y, '-', hue(LAP_BLUE));
        cell(x++, y, dest ? '@' : hops[k].from[0] ? 'O' : hops[k].active ? 'o' : '*',
             dest ? hue(LAP_YELLOW | LAP_BRIGHT) : hops[k].from[0] ? hue(hop_hue(k)) : LAP_UI_FAINT);
    }
    if (!trace_last && tracing) cell(x, y, '?', hue(LAP_YELLOW));
    y++;
    return y;
}

/* ---- wake-on-lan ------------------------------------------------------------------ */
static bool parse_mac(const char *s, uint8_t m[6]) {
    int n = 0;
    while (*s && n < 12) {
        char c = *s++;
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) { if (c == ':' || c == '-' || c == '.') continue; return false; }
        m[n / 2] = (uint8_t)(n % 2 ? m[n / 2] | v : v << 4);
        n++;
    }
    return n == 12 && !*s;
}
static void broadcast_default(void) {
    uint32_t a, m;
    if (parse_ip(net.ip, &a) && parse_ip(net.mask, &m)) {
        a |= ~m;
        snprintf(wol_to, sizeof(wol_to), "%u.%u.%u.%u", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255),
                 (unsigned)(a >> 8 & 255), (unsigned)(a & 255));
    }
}
static void wol_send(void) {
    uint8_t mac[6], pkt[102];
    if (!parse_mac(wol_mac, mac)) { say("MAC: six hex pairs, e.g. 00:11:22:33:44:55"); return; }
    if (!wol_to[0]) broadcast_default();
    if (wol_h <= 0) {
        lap_socket_address_t any = {.size = sizeof(any), .version = 1};
        wol_h = lap_udp_open(&any);
        if (wol_h < 0) { say("UDP: %s", err_text(wol_h)); wol_h = 0; return; }
    }
    memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; i++) memcpy(pkt + 6 + i * 6, mac, 6);
    /* "address" or "address:port"; port 9 (discard) by default */
    lap_socket_address_t to = {.size = sizeof(to), .version = 1, .port = 9};
    char addr[24];
    snprintf(addr, sizeof(addr), "%s", wol_to);
    char *colon = strchr(addr, ':');
    if (colon) { *colon = 0; int p = atoi(colon + 1); if (p > 0 && p < 65536) to.port = (uint16_t)p; }
    snprintf(to.ip, sizeof(to.ip), "%.15s", addr);
    int r = lap_udp_send(wol_h, &to, pkt, sizeof(pkt));
    if (wol_n == 6) { memmove(wol_log, wol_log + 1, sizeof(wol_log) - sizeof(wol_log[0])); wol_n--; }
    if (r == (int)sizeof(pkt)) {
        wol_sent++;
        wol_ev_ms = lap_millis();
        snprintf(wol_log[wol_n++], sizeof(wol_log[0]), "%02x:%02x:%02x:%02x:%02x:%02x -> %s:%u", mac[0], mac[1], mac[2],
                 mac[3], mac[4], mac[5], to.ip, to.port);
        say("Magic packet sent (102 bytes)");
    } else {
        snprintf(wol_log[wol_n++], sizeof(wol_log[0]), "send failed: %s", err_text(r));
    }
}
/* The magic packet crossing to a sleeping machine; it starts at the board
   when SEND goes and lands 1.2 s later. Whether the machine wakes is not
   something the board can see, so it only flashes at the landing. */
static int draw_wol(int y) {
    nd_field(y, "MAC", wol_mac, LAP_GREEN);
    y += 1;
    nd_field(y, "To", wol_to, LAP_BLUE);
    y += 2;
    const int t = wol_sent ? (int)(now - wol_ev_ms) : 1 << 30;
    const bool landed = t >= 1200 && t < 1800;
    const int lw = node(X0, y, "LS", hue(LAP_CYAN | LAP_BRIGHT), hue(LAP_GREEN | LAP_BRIGHT));
    /* the sleeping machine: a monitor, asleep (zZ) until a packet lands */
    const int px = W - X0 - 9;
    put(px, y, 9, hue(LAP_MAGENTA | LAP_BRIGHT), ".-------.");
    put(px, y + 1, 1, hue(LAP_MAGENTA | LAP_BRIGHT), "|");
    put(px + 2, y + 1, 5, landed ? hue(LAP_YELLOW | LAP_BRIGHT) : hue(LAP_BLUE | LAP_BRIGHT), landed ? " !!! " : " z Z ");
    put(px + 8, y + 1, 1, hue(LAP_MAGENTA | LAP_BRIGHT), "|");
    put(px, y + 2, 9, hue(LAP_MAGENTA | LAP_BRIGHT), "'--/_\\--'");
    const int a = X0 + lw, b = px - 1;
    wire(a, b, y + 1, LAP_UI_FAINT);
    static const char pkt[] = "[FFx6|MACx16]";
    const int pl = (int)sizeof(pkt) - 1;
    if (t < 1200 && b - a > pl) put(along(a, b - pl + 1, t, 1200), y + 1, pl, hue(LAP_YELLOW | LAP_BRIGHT), "%s", pkt);
    char lab[48];
    uint16_t port = 9;
    const char *colon = strchr(wol_to, ':');
    if (colon && atoi(colon + 1) > 0) port = (uint16_t)atoi(colon + 1);
    snprintf(lab, sizeof(lab), "102 bytes UDP to %.*s:%u", colon ? (int)(colon - wol_to) : 15, wol_to[0] ? wol_to : "?", port);
    centre(a, b, y, hue(LAP_BLUE), "magic packet");
    centre(a, b, y + 2, t < 1800 ? hue(LAP_GREEN | LAP_BRIGHT) : LAP_UI_DIM, lab);
    y += 4;
    put(X0, y++, W - X0 * 2, LAP_UI_DIM, "Magic packet: 6 x FF, then the MAC 16 times,");
    put(X0, y++, W - X0 * 2, LAP_UI_DIM, "as a UDP broadcast to port 9.");
    y++;
    char t2[16];
    snprintf(t2, sizeof(t2), "SENT %d", wol_sent);
    nd_rule(y++, t2, LAP_YELLOW | LAP_BRIGHT);
    for (int i = wol_n - 1; i >= 0; i--) put(X0, y++, W - X0 * 2, strstr(wol_log[i], "failed") ? hue(LAP_UI_ALARM) : LAP_UI_TEXT, "%s", wol_log[i]);
    return y;
}

/* ---- info ------------------------------------------------------------------------- */
static int bars(void) { return !ws.connected ? 0 : ws.rssi >= -60 ? 3 : ws.rssi >= -70 ? 2 : 1; }
static int draw_info(int y) {
    lap_net_info_t eth;
    int er = lap_net_info(LAP_NETIF_ETH, &eth);
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", net.mac[0], net.mac[1], net.mac[2], net.mac[3], net.mac[4], net.mac[5]);
    /* Wi-Fi is fitted or not whichever port carries the traffic: on a cable
       it still says whether it is joined */
    char wifi[64] = "not fitted";
    if (nd_caps.hardware & LAP_HW_WIFI)
        snprintf(wifi, sizeof(wifi), ws.connected ? "%s  %d dBm  ch %u" : "not joined", ws.ssid, ws.rssi, ws.channel);
    const char *using = net.kind == LAP_NETIF_ETH ? "Ethernet" : net.kind == LAP_NETIF_WIFI ? "Wi-Fi" : "-";
    struct { const char *k; const char *v; uint8_t h; } rows[] = {
        {"Using", using, LAP_CYAN | LAP_BRIGHT}, {"Wi-Fi", wifi, LAP_GREEN | LAP_BRIGHT}, {"Link", net.link_up ? "up" : "down", net.link_up ? LAP_GREEN | LAP_BRIGHT : LAP_RED | LAP_BRIGHT},
        {"Address", net.ip[0] ? net.ip : "-", LAP_YELLOW | LAP_BRIGHT}, {"Mask", net.mask[0] ? net.mask : "-", LAP_WHITE},
        {"Gateway", net.gateway[0] ? net.gateway : "-", LAP_CYAN | LAP_BRIGHT}, {"DNS", net.dns[0] ? net.dns : "-", LAP_MAGENTA | LAP_BRIGHT},
        {"MAC", net.kind ? mac : "-", LAP_WHITE},
        {"Ethernet", er == LAP_IO_ENOTSUP ? "not available" : eth.link_up ? eth.ip : "down", LAP_WHITE},
    };
    /* a mast beside the table: its rings are the signal's bars */
    const int mx = W - X0 - 9, my = y + 1;
    if (mx > X0 + 36) {
        const int b = bars();
        const uint8_t on = hue(b >= 3 ? LAP_GREEN | LAP_BRIGHT : b == 2 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT), off = LAP_UI_FAINT;
        for (int r = 0; r < 3; r++) {
            cell(mx + 2 - r, my, '(', r < b ? on : off);
            cell(mx + 4 + r, my, ')', r < b ? on : off);
        }
        cell(mx + 3, my, 'o', net.link_up ? hue(LAP_YELLOW | LAP_BRIGHT) : hue(LAP_UI_ALARM));
        put(mx + 3, my + 1, 1, hue(LAP_CYAN), "|");
        put(mx + 2, my + 2, 3, hue(LAP_CYAN), "/|\\");
        put(mx + 1, my + 3, 5, hue(LAP_CYAN), "/_|_\\");
        put(mx, my + 4, 7, net.link_up ? hue(LAP_UI_LIVE) : hue(LAP_UI_ALARM), net.link_up ? "  LINK " : "  DOWN ");
    }
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        put(X0, y, 10, LAP_UI_DIM, "%s", rows[i].k);
        put(X0 + 10, y++, W - X0 * 2 - 10, strcmp(rows[i].v, "-") ? hue(rows[i].h) : LAP_UI_FAINT, "%s", rows[i].v);
    }
    /* the signal on the board's meter */
    if ((nd_caps.hardware & LAP_HW_WIFI) && ws.connected) {
        float f = (ws.rssi + 90) / 60.0f;
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        put(X0, y, 10, LAP_UI_DIM, "Signal");
        if (vis(y)) lap_ui_meter(X0 + 10, y, W - X0 * 2 - 18, f, ws.rssi >= -67 ? LAP_UI_LIVE : ws.rssi >= -80 ? LAP_UI_WARN : LAP_UI_ALARM);
        put(W - X0 - 8, y, 8, hue(LAP_UI_VALUE), "%4d dBm", ws.rssi);
        y++;
    }
    y++;
    char t[24];
    snprintf(t, sizeof(t), "ARP TABLE %d", arp_n);
    nd_rule(y++, t, LAP_BLUE | LAP_BRIGHT);
    for (int i = 0; i < arp_n; i++) {
        snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", arp[i].mac[0], arp[i].mac[1], arp[i].mac[2],
                 arp[i].mac[3], arp[i].mac[4], arp[i].mac[5]);
        const bool gw = !strcmp(arp[i].ip, net.gateway);
        put(X0, y, 16, gw ? hue(LAP_CYAN | LAP_BRIGHT) : LAP_UI_TEXT, "%s", arp[i].ip);
        put(X0 + 17, y, 17, LAP_UI_DIM, "%s", mac);
        put(X0 + 35, y, W - X0 * 2 - 35, gw ? hue(LAP_CYAN) : LAP_UI_DIM, gw ? "gateway" : "%us", (unsigned)(arp[i].age_ms / 1000));
        y++;
    }
    if (!arp_n) put(X0, y++, W - X0 * 2, LAP_UI_DIM, "(empty: the stack has not talked to anyone yet)");
    return y;
}

/* ---- frame, input ------------------------------------------------------------------- */
static char *target(int what, size_t *cap) {
    switch (what) {
    case ND_ASK_PING: *cap = sizeof(ping_host); return ping_host;
    case ND_ASK_TRACE: *cap = sizeof(trace_host); return trace_host;
    case ND_ASK_DNS: *cap = sizeof(nd_dns_name); return nd_dns_name;
    case ND_ASK_MAC: *cap = sizeof(wol_mac); return wol_mac;
    case ND_ASK_TO: *cap = sizeof(wol_to); return wol_to;
    default: *cap = sizeof(nd_pulse_host); return nd_pulse_host;
    }
}
void nd_ask(int what) {
    static const char *const prompts[] = {"Ping host", "Traceroute host", "Name to race", "MAC address", "Broadcast address",
                                          "Internet host for PULSE"};
    size_t cap;
    const char *cur = target(what, &cap);
    if (dialog > 0) return;
    dialog = lap_text_input(prompts[what], cur, 63, LAP_TEXT_LOWER);
    dialog_for = what;
}
static void answer(void) {
    char t[64];
    int v = 0, r = lap_dialog_poll(dialog, t, sizeof(t), &v);
    if (!r) return;
    lap_dialog_cancel(dialog);
    dialog = 0;
    if (r != 1) return;
    char *s = t;
    while (*s == ' ') s++;
    for (char *e = s + strlen(s); e > s && e[-1] == ' ';) *--e = 0;
    if (!*s && dialog_for == ND_ASK_PULSE) return;            /* PULSE always has a host */
    size_t cap;
    char *dst = target(dialog_for, &cap);
    snprintf(dst, cap, "%s", s);
    if (dialog_for == ND_ASK_PING && ping_h > 0) ping_start();
}
static void primary(void) {
    switch (tab) {
    case T_PULSE: nd_pulse_toggle(); break;
    case T_PING: if (ping_h > 0) ping_stop(); else if (ping_host[0]) ping_start(); else nd_ask(ND_ASK_PING); break;
    case T_TRACE: if (tracing) trace_stop(); else if (trace_host[0]) trace_start(); else nd_ask(ND_ASK_TRACE); break;
    case T_DNS: nd_dns_race(); break;
    case T_DISC: nd_disc_toggle(); break;
    case T_WHO: nd_who_lookup(); break;
    case T_WOL: wol_send(); break;
    default: arp_at = 0; break;
    }
}
static void second(void) {
    switch (tab) {
    case T_PULSE: nd_ask(ND_ASK_PULSE); break;
    case T_PING: nd_ask(ND_ASK_PING); break;
    case T_TRACE: nd_ask(ND_ASK_TRACE); break;
    case T_DNS: nd_ask(ND_ASK_DNS); break;
    case T_DISC: nd_disc_clear(); break;                       /* its second key is CLEAR */
    case T_WHO: nd_who_ntp(); break;
    case T_WOL: nd_ask(ND_ASK_MAC); break;
    default: break;
    }
}
static void third(void) {
    switch (tab) {
    case T_PULSE: nd_pulse_clear(); break;
    case T_PING: ping_reset(); break;
    case T_TRACE: trace_stop(); memset(hops, 0, sizeof(hops)); trace_next = 1; trace_last = 0; break;
    case T_DNS: nd_dns_clear(); break;
    case T_DISC: nd_disc_clear(); break;
    case T_WOL: nd_ask(ND_ASK_TO); break;
    default: break;
    }
}
/* The header: a terminal with its aerial beside the interface's key facts.
   The terminal types the tab's command once when the tab is picked; the
   aerial's arcs are the signal's bars and flash when a PULSE echo lands.
   Four rows, from row 1. */
static void header(void) {
    const uint8_t f = hue(LAP_CYAN);
    static const char *const cmd[TABS] = {"pulse", "ping", "trace", "dig", "mdns", "whoami", "wol", "ip a"};
    const int n = (int)strlen(cmd[tab]), typed = (int)((now - tab_at) / 70);
    const int shown = typed < n ? typed : n;
    put(1, 1, 10, f, ".--------.");
    put(1, 2, 1, f, "|");
    put(2, 2, 2, hue(LAP_GREEN | LAP_BRIGHT), ">");
    put(4, 2, shown, hue(LAP_YELLOW | LAP_BRIGHT), "%s", cmd[tab]);
    if (now / 500 % 2) put(4 + shown, 2, 1, hue(LAP_GREEN | LAP_BRIGHT), "_");
    put(10, 2, 1, f, "|");
    put(1, 3, 10, f, "'---..---'");
    put(3, 4, 6, hue(LAP_BLUE), "[____]");
    /* the aerial */
    uint32_t at = 0;
    const int ev = nd_pulse_last_event(&at);
    const bool flash = ev && now - at < 250;
    const int b = bars();
    const uint8_t on = flash ? hue(ev > 0 ? LAP_WHITE | LAP_BRIGHT : LAP_RED | LAP_BRIGHT)
                             : hue(b >= 3 ? LAP_GREEN | LAP_BRIGHT : b == 2 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT);
    put(15, 1, 1, net.link_up ? hue(LAP_YELLOW | LAP_BRIGHT) : hue(LAP_UI_ALARM), net.link_up ? "o" : "x");
    put(13, 2, 1, b >= 2 ? on : LAP_UI_FAINT, "(");
    put(14, 2, 1, b >= 1 ? on : LAP_UI_FAINT, "(");
    put(15, 2, 1, hue(LAP_CYAN), "|");
    put(16, 2, 1, b >= 1 ? on : LAP_UI_FAINT, ")");
    put(17, 2, 1, b >= 2 ? on : LAP_UI_FAINT, ")");
    put(12, 2, 1, b >= 3 ? on : LAP_UI_FAINT, "(");
    put(18, 2, 1, b >= 3 ? on : LAP_UI_FAINT, ")");
    put(14, 3, 3, hue(LAP_CYAN), "/|\\");
    put(13, 4, 5, hue(LAP_CYAN), "/_|_\\");
    const int x = 21, w = W - x - 1;
    if (net.kind == LAP_NETIF_WIFI && ws.connected) put(x, 1, w, LAP_UI_TEXT, "%s", ws.ssid);
    else put(x, 1, w, LAP_UI_TEXT, "%s", net.kind == LAP_NETIF_ETH ? "Ethernet" : net.kind ? "Wi-Fi: not joined" : "no interface");
    put(x, 2, w, hue(LAP_YELLOW | LAP_BRIGHT), "%s", net.ip[0] ? net.ip : "no address");
    if (net.mask[0]) put(x + (int)strlen(net.ip) + 1, 2, w - (int)strlen(net.ip) - 1, LAP_UI_DIM, "/ %s", net.mask);
    put(x, 3, 3, LAP_UI_DIM, "gw");
    put(x + 3, 3, 16, hue(LAP_CYAN | LAP_BRIGHT), "%s", net.gateway[0] ? net.gateway : "-");
    const int dx = x + 4 + (int)strlen(net.gateway[0] ? net.gateway : "-");
    put(dx, 3, 4, LAP_UI_DIM, "dns");
    put(dx + 4, 3, W - dx - 5, hue(LAP_MAGENTA | LAP_BRIGHT), "%s", net.dns[0] ? net.dns : "-");
    char rssi[12], ch[8];
    snprintf(rssi, sizeof(rssi), "%d dBm", ws.rssi);
    snprintf(ch, sizeof(ch), "CH %u", ws.channel);
    int cx = lap_ui_chip(x, 4, net.link_up ? "LINK" : "DOWN", true, net.link_up ? LAP_UI_LIVE : LAP_UI_ALARM);
    if (net.kind == LAP_NETIF_WIFI && ws.connected) {
        cx = lap_ui_chip(cx, 4, rssi, true, ws.rssi >= -67 ? LAP_UI_LIVE : LAP_UI_WARN);
        lap_ui_chip(cx, 4, ch, false, LAP_UI_FRAME);
    }
}
static const char *panel_title(char *t, size_t cap) {
    switch (tab) {
    case T_PULSE:       /* HELD only when PAUSE was pressed; otherwise say what stops the pings */
        snprintf(t, cap, "PULSE  %s", nd_pulse_paused() ? "HELD" : nd_pulse_running() ? "LIVE" : !net.link_up ? "NO NETWORK"
                                      : tracing ? "WAITS FOR TRACE" : "STARTING");
        break;
    case T_PING: snprintf(t, cap, "PING%s", ping_h > 0 ? "  LIVE" : ""); break;
    case T_TRACE:
        if (tracing) snprintf(t, cap, "TRACEROUTE  HOP %d", trace_next - 1);
        else if (trace_last) snprintf(t, cap, "TRACEROUTE  %d HOPS", trace_last);
        else snprintf(t, cap, "TRACEROUTE");
        break;
    case T_DNS: snprintf(t, cap, "DNS RACE%s", nd_dns_racing() ? "  RACING" : ""); break;
    case T_DISC: snprintf(t, cap, "DISCOVER  %d FOUND%s", nd_disc_count(), nd_disc_running() ? "  LISTENING" : ""); break;
    case T_WHO: snprintf(t, cap, "WHO AM I%s", nd_who_busy() ? "  ASKING" : ""); break;
    case T_WOL: snprintf(t, cap, "WAKE-ON-LAN"); break;
    default: snprintf(t, cap, "INTERFACE"); break;
    }
    return t;
}
static void go_tab(int t) {
    tab = (t + TABS) % TABS;
    tab_at = lap_millis();
    scroll = 0;
    lap_scroll_stop(&drag);
}
static void draw(void) {
    W = lap_cols(); H = lap_rows();
    desk = W >= 90;
    if (dialog > 0) answer();
    now = lap_millis();
    lap_net_info(LAP_NETIF_ACTIVE, &net);
    /* a read that fails (the board's worker busy) keeps the last answer:
       zeroing it drew "not joined" every other frame */
    lap_wifi_status_t w;
    memset(&w, 0, sizeof(w));
    w.size = sizeof(w); w.version = 1;
    if (lap_wifi_status(&w) == 0) ws = w;
    if (!ping_host[0] && net.gateway[0]) snprintf(ping_host, sizeof(ping_host), "%s", net.gateway);
    if (!wol_to[0] && net.link_up) broadcast_default();
    ping_poll();
    trace_poll();
    nd_pulse_poll(tracing);
    nd_dns_poll();
    nd_disc_poll();
    nd_who_poll();
    if (tab == T_INFO && lap_millis() - arp_at > 1000) { arp_at = lap_millis(); arp_n = lap_arp_table(arp, 32); if (arp_n < 0) arp_n = 0; }
    int sw = lap_swipe();
    if (sw == LAP_SWIPE_LEFT) go_tab(tab + 1);
    if (sw == LAP_SWIPE_RIGHT) go_tab(tab - 1);
    /* the title, the header art on a tall screen, the tabs; the keys at the
       bottom; the tab's bezel between, its content scrolling inside the frame */
    kr = lap_ui_keys_rows(3);
    const bool art = !desk && H >= 40;
    top = art ? 6 : 1;
    tbr = desk ? 1 : lap_ui_keys_rows(3);
    const int py = top + tbr, ph = H - kr - py;
    clip0 = py + 1;
    clip1 = py + ph - 1;
    const bool fits = tab == T_PULSE || tab == T_PING;              /* these fit themselves to the area */
    if (fits) { scroll = smax = 0; dragging = false; }
    else {
        dragging = lap_scroll_follow(&drag, &scroll, smax, clip0, clip1);
        if (scroll > smax) scroll = smax;
    }

    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    lap_fill(0, 0, W, 1, ' ', LAP_ATTR(LAP_BLACK, LAP_CYAN));
    put(1, 0, W - 2, LAP_ATTR(LAP_BLACK, LAP_CYAN), "NET DIAG");
    put(W - 17, 0, 16, net.link_up ? LAP_ATTR(LAP_BLACK, LAP_CYAN) : LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED), "%15s", net.link_up ? net.ip : "no network");
    if (art) header();
    if (desk) {
        lap_fill(0, top, W, 1, ' ', LAP_ATTR(LAP_WHITE, LAP_BLACK));
        for (int i = 0; i < TABS; i++) {
            const int x0 = i * W / TABS, x1 = (i + 1) * W / TABS, n = (int)strlen(tab_names[i]);
            put(x0 + (x1 - x0 - n - 2) / 2, top, n + 2, i == tab ? LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT) : LAP_ATTR(LAP_YELLOW, LAP_BLACK),
                " %s ", tab_names[i]);
        }
    } else {
        char n[16];
        snprintf(n, sizeof(n), "%d/%d", tab + 1, TABS);
        art_strip(top, W, tbr, tab_names[tab], n, false);   /* one board key bar a frame: see lap_art.h */
    }
    char title[48];
    lap_ui_bezel(0, py, W, ph, panel_title(title, sizeof(title)));
    int y = clip0 - scroll, end = clip0;
    clipping = true;
    switch (tab) {
    case T_PULSE: nd_pulse_draw(y); break;
    case T_PING: draw_ping(y); break;
    case T_TRACE: end = draw_trace(y); break;
    case T_DNS: end = nd_dns_draw(y); break;
    case T_DISC: end = nd_disc_draw(y); break;
    case T_WHO: end = nd_who_draw(y); break;
    case T_WOL: end = draw_wol(y); break;
    default: end = draw_info(y); break;
    }
    clipping = false;
    if (!fits) {
        smax = end + scroll - clip1;
        if (smax < 0) smax = 0;
        /* more above / below, on the frame */
        if (scroll > 0) put(W - 3, py, 1, hue(LAP_UI_VALUE), "^");
        if (scroll < smax) put(W - 3, py + ph - 1, 1, hue(LAP_UI_VALUE), "v");
    }
    /* a note for six seconds over the title, left of the address; a tap there clears it */
    if (status[0] && lap_millis() - status_at < 6000) {
        const uint8_t a = LAP_ATTR(LAP_BLACK, LAP_YELLOW);
        const int room = (int)strlen(status) <= W - 20 ? W - 18 : W;
        lap_fill(0, 0, room, 1, ' ', a);
        put(1, 0, room - 2, a, "%s", status);
    }
    lap_btn_t k[3] = {{"START", NULL, 's', false, false, false}, {"HOST", NULL, 'e', false, false, false},
                      {"CLEAR", NULL, 'c', false, false, false}};
    int n = 3;
    switch (tab) {
    case T_PULSE:
        k[0].label = nd_pulse_paused() ? "RUN" : "PAUSE"; k[0].on = !nd_pulse_paused();
        k[1].label = "TARGET"; k[1].value = nd_pulse_host;
        break;
    case T_PING: if (ping_h > 0) { k[0].label = "STOP"; k[0].on = true; } break;
    case T_TRACE: if (tracing) { k[0].label = "STOP"; k[0].on = true; } break;
    case T_DNS: k[0].label = "RACE"; k[0].on = nd_dns_racing(); k[1].label = "NAME"; break;
    case T_DISC:
        k[0].label = nd_disc_running() ? "STOP" : "SCAN"; k[0].on = nd_disc_running();
        k[1].label = "CLEAR"; k[1].key = 'c'; n = 2;
        break;
    case T_WHO: k[0].label = "LOOKUP"; k[0].on = nd_who_busy(); k[1].label = "CLOCK"; k[1].key = 't'; n = 2; break;
    case T_WOL: k[0].label = "SEND"; k[1].label = "MAC"; k[2].label = "TO"; break;
    default: k[0].label = "REFRESH"; n = 1; break;
    }
    lap_ui_keys(0, H - kr, W, kr, k, n, -1);
}
static bool key(lap_key_t k, char ch) {
    const int page = clip1 - clip0 > 1 ? clip1 - clip0 - 1 : 1;
    if (k == LAP_KEY_TAB || k == LAP_KEY_RIGHT) { go_tab(tab + 1); return true; }
    if (k == LAP_KEY_LEFT) { go_tab(tab - 1); return true; }
    if (k == LAP_KEY_ENTER) { primary(); return true; }
    if (k == LAP_KEY_UP) { if (scroll > 0) scroll--; return true; }
    if (k == LAP_KEY_DOWN) { if (scroll < smax) scroll++; return true; }
    if (k == LAP_KEY_PGUP) { scroll = scroll > page ? scroll - page : 0; return true; }
    if (k == LAP_KEY_PGDN) { scroll = scroll + page < smax ? scroll + page : smax; return true; }
    if (k != LAP_KEY_CHAR) return false;
    if (ch >= '1' && ch <= '0' + TABS) { go_tab(ch - '1'); return true; }
    if (ch == ' ' || ch == 's') { primary(); return true; }
    if (ch == 'e' || ch == 'h') { if (tab != T_DISC) second(); return true; }
    if (ch == 't' && tab == T_WHO) { nd_who_ntp(); return true; }
    if (ch == 'c') { third(); return true; }
    return false;
}
static bool touch(int col, int row) {
    if (row >= H - kr) {
        if (dragging) return true;
        int b = lap_ui_key_hit(col, row);
        if (b == 0) primary(); else if (b == 1) second(); else if (b == 2) third();
        return true;
    }
    if (row == 0) { if (status[0] && lap_millis() - status_at < 6000) status[0] = 0; return true; }
    if (row < top) return true;                         /* the header art */
    if (row >= top && row < top + tbr) {
        if (desk) go_tab(col * TABS / (W > 0 ? W : 1));
        else {
            const int t = col * 3 / (W > 0 ? W : 1) - 1;      /* the strip's three keys: < name > */
            if (t) go_tab(tab + t);
        }
        return true;
    }
    if (row < clip0 || row >= clip1 || dragging) return true;
    /* the target lines sit at the top of the tab */
    const int f = row - clip0 + scroll;
    if (f == 0) {
        if (tab == T_PING) nd_ask(ND_ASK_PING);
        else if (tab == T_TRACE) nd_ask(ND_ASK_TRACE);
        else if (tab == T_DNS) nd_ask(ND_ASK_DNS);
        else if (tab == T_WOL) nd_ask(ND_ASK_MAC);
        return true;
    }
    if (f == 1 && tab == T_WOL) { nd_ask(ND_ASK_TO); return true; }
    if (tab == T_PULSE && f >= 1 && f <= 5 && col > W * 2 / 3) { nd_ask(ND_ASK_PULSE); return true; }   /* the globe: its host */
    /* Every tap on this screen is the app's: one left unused reaches the
       board as UP, ENTER or DOWN by where it fell, and ENTER acts. */
    return true;
}
static void enter(void) {
    tab = T_PULSE;
    tab_at = 0;
    dialog = 0;
    scroll = smax = 0;
    memset(&drag, 0, sizeof(drag));
    dragging = clipping = false;
    kr = tbr = top = 1;
    clip0 = 3; clip1 = lap_rows() - 1;
    memset(&nd_caps, 0, sizeof(nd_caps));
    lap_caps(&nd_caps, sizeof(nd_caps));
    memset(&ws, 0, sizeof(ws));
    ping_ev = false;
    wol_ev_ms = 0;
    ping_h = wol_h = 0;
    memset(tr, 0, sizeof(tr));
    tracing = false;
    trace_next = 1; trace_last = 0;
    wol_n = wol_sent = log_n = hist_n = 0;
    ping_host[0] = wol_mac[0] = wol_to[0] = status[0] = 0;
    snprintf(trace_host, sizeof(trace_host), "example.org");
    nd_pulse_enter();
    nd_dns_enter();
    nd_disc_enter();
    nd_who_enter();
}
static void leave(void) {
    ping_stop();
    trace_stop();
    nd_pulse_leave();
    nd_dns_leave();
    nd_disc_leave();
    nd_who_leave();
    if (wol_h > 0) lap_udp_close(wol_h);
    if (dialog > 0) lap_dialog_cancel(dialog);
}

LAP_APP(.id = "net_diag", .name = "NET DIAG", .sub = "pulse dns discover", .version = "1.2.2",
        .author = "LakeShark", .icon = LAP_ICON_CHIP, .color = LAP_GREEN, .flags = LAP_CAP_NETWORK,
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
