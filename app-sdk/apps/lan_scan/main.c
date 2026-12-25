/* LAN SCAN: who is new on this network?
   A look asks every address of the subnet (ARP), then pings what answered and
   collects names (mDNS, SSDP). Each network is a roll call of its own, told by
   its router's address and kept on the card (lap_roll): who was never here
   before, who is away, and at which hours each device is here. It looks again
   every five minutes, with WATCH also after the page is left. A device's page
   has its week and a slow TCP connect scan of 30 common ports. API 2.8. */
#include <lakeshark_app.h>
#include "lakeshark_ui.h"
#include "lap_day.h"
#include "lap_ids.h"
#include "lap_plot.h"
#include "lap_roll.h"
#include "lap_scroll.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LAP_ICON_PX("....................", "....................", "........cccc........", "......cc....cc......",
            ".....c..bbbb..c.....", "....c..b....b..c....", "....c.b..ff..b.c....", "....c.b..ff..b.c....",
            "....c..b....b..c....", ".....c..bbbb..c.....", "......cc....cc......", "........cccc..e.....",
            ".............eee....", "..............eee...", "...............eee..", "................ee..",
            "....................", "....................");

#define MAXH 256
#define SWEEP_PINGS 4
#define NPORTS 30
#define SCAN_PAR 3          /* connects in flight; the SDK allows six */
#define SCAN_GAP_MS 60      /* between new connects */
#define LOOK_MS 300000u     /* between two looks */
#define LEARN_MS 60000u     /* while the network is new to us */

enum { F_ARP = 1, F_PING = 2, F_MDNS = 4, F_SSDP = 8, F_SELF = 16, F_GW = 32 };
enum { P_NONE, P_OPEN, P_CLOSED, P_FILTERED, P_TRYING };
typedef struct {
    uint32_t ip, rtt_us;
    uint8_t mac[6], flags, scanned;
    char name[40], ssdp[48];
    uint8_t port[NPORTS];
} host_t;
typedef struct { int16_t host, one; uint8_t state; uint32_t ip; } row_t;     /* host or one: -1 when there is none */

static const uint16_t ports[NPORTS] = {21, 22, 23, 25, 53, 80, 110, 135, 139, 143, 443, 445, 548, 554, 631,
                                       993, 995, 1883, 3306, 3389, 5000, 5432, 5900, 6379, 8000, 8008, 8080,
                                       8443, 9100, 32400};
static const char *const port_names[NPORTS] = {
    "ftp", "ssh", "telnet", "smtp", "dns", "http", "pop3", "msrpc", "netbios", "imap", "https", "smb",
    "afp", "rtsp", "ipp", "imaps", "pop3s", "mqtt", "mysql", "rdp", "upnp", "postgres", "vnc", "redis",
    "http-alt", "cast", "http-alt", "https-alt", "printer", "plex"};

/* A small OUI subset: common home, lab and maker gear. */
static const struct { uint8_t p[3]; const char *name; } ouis[] = {
    {{0xB8, 0x27, 0xEB}, "Raspberry Pi"}, {{0xDC, 0xA6, 0x32}, "Raspberry Pi"}, {{0xE4, 0x5F, 0x01}, "Raspberry Pi"},
    {{0x24, 0x0A, 0xC4}, "Espressif"},    {{0x30, 0xAE, 0xA4}, "Espressif"},    {{0xA4, 0xCF, 0x12}, "Espressif"},
    {{0x84, 0xF3, 0xEB}, "Espressif"},    {{0x60, 0x01, 0x94}, "Espressif"},    {{0x50, 0xC7, 0xBF}, "TP-Link"},
    {{0xF8, 0x1A, 0x67}, "TP-Link"},      {{0xB4, 0xFB, 0xE4}, "Ubiquiti"},     {{0x24, 0xA4, 0x3C}, "Ubiquiti"},
    {{0xFC, 0xEC, 0xDA}, "Ubiquiti"},     {{0x00, 0x17, 0x88}, "Philips Hue"},  {{0x00, 0x11, 0x32}, "Synology"},
    {{0x00, 0x0E, 0x58}, "Sonos"},        {{0x18, 0xB4, 0x30}, "Nest"},         {{0xF4, 0xF5, 0xD8}, "Google"},
    {{0x3C, 0x5A, 0xB4}, "Google"},       {{0x00, 0x1B, 0x63}, "Apple"},        {{0x28, 0xCF, 0xE9}, "Apple"},
    {{0x00, 0x1E, 0xC2}, "Apple"},        {{0x00, 0x0C, 0x29}, "VMware"},       {{0x00, 0x50, 0x56}, "VMware"},
    {{0x08, 0x00, 0x27}, "VirtualBox"},   {{0x52, 0x54, 0x00}, "QEMU/KVM"},     {{0x00, 0x15, 0x5D}, "Hyper-V"},
    {{0x00, 0x1C, 0x42}, "Parallels"},    {{0x00, 0x04, 0x4B}, "NVIDIA"},       {{0x00, 0x80, 0x77}, "Brother"},
    {{0x3C, 0xD9, 0x2B}, "HP"},           {{0x00, 0x00, 0x48}, "Epson"},
};
static const char *const mdns_types[] = {"_http", "_workstation", "_ssh", "_smb", "_googlecast", "_ipp"};
#define NMDNS (int)(sizeof(mdns_types) / sizeof(mdns_types[0]))

static lap_caps_t caps;
static lap_net_info_t net;
static lap_wifi_status_t wifi;
static bool carded;                     /* the marked device has its card under the list */
static bool ready;                      /* a session is here, also while only the service runs */
static host_t *hosts;
static int nhosts;
static lap_roll_t *roll;                /* this network's book */
static char slot[24];                   /* its place on the card; empty: the router has not answered yet */
static int job = -1;
static uint32_t saved_hour, save_at, save_wait;
static bool no_card;
static bool unsaved, stale;
static row_t rows[MAXH + LAP_ROLL_MAX];
static int nrows, rows_new, rows_here, rows_away, sel, view, dialog;
static uint32_t sel_ip;
static uint8_t sel_mac[6], view_mac[6];
static int scroll, smax, kr, list_y, list_end, per_row;
static bool map;                        /* the list page draws the tree under the router */
static bool dragging, show_sel, moved;  /* moved: the mark stands where the person put it */
static uint32_t now;                    /* lap_millis() for this frame or tick */
static lap_scroll_t drag;
static uint32_t self_ip, mask, base, span, gw_ip;
static char status[80];
static uint32_t status_at;
static int W, H;
static uint32_t opened_at, look_at;     /* look_at: when the last look ended */
static lap_week_t week;                 /* the device's page */
static int week_for = -1;
static uint32_t week_at;

/* the sweep */
static bool scanning, full, named;      /* full: with ping and names; named: one full look was made */
static uint32_t arp_next, ping_next, arp_done_at, scan_started, table_at;
static uint32_t *order;
static int order_n, pinged;
static struct { int h; uint32_t ip; } sweep[SWEEP_PINGS];
static int mdns_i, mdns_h, mdns_found;
static int ssdp_h, ssdp_sent, ssdp_replies;
static uint32_t ssdp_at;
/* the port scan */
static uint32_t target_ip;
static host_t *target;
static int port_next, port_open, port_done;
static struct { int h, port; uint32_t at; } conn[SCAN_PAR];
static uint32_t conn_at;

/* ---- helpers ---------------------------------------------------------------- */
static uint8_t hue(uint8_t h) { return LAP_ATTR(h, LAP_BLACK); }
#define HI(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)
static void put(int x, int y, int w, uint8_t attr, const char *fmt, ...) {
    if (w <= 0 || y < 0 || y >= H) return;
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if ((int)strlen(b) > w) b[w] = 0;
    lap_put_str(x, y, b, attr);
}
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof(status), fmt, ap);
    va_end(ap);
    status_at = lap_millis();
}
static bool parse_ip(const char *s, uint32_t *out) {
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
static void ip_text(char out[16], uint32_t a) {
    snprintf(out, 16, "%u.%u.%u.%u", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255), (unsigned)(a >> 8 & 255),
             (unsigned)(a & 255));
}
static bool mac_known(const uint8_t *m) { return m[0] | m[1] | m[2] | m[3] | m[4] | m[5]; }
static void mac_text(char out[18], const uint8_t *m) {
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}
/* The maker: the names file on the card has them all, the short list is for a board without it. */
static const char *maker(const uint8_t *m) {
    if (!mac_known(m)) return "";
    if (m[0] & 2) return "private address";
    const char *n = lap_ids_maker(m);
    if (n) return n;
    for (unsigned i = 0; i < sizeof(ouis) / sizeof(ouis[0]); i++)
        if (!memcmp(m, ouis[i].p, 3)) return ouis[i].name;
    return "";
}
/* What a person calls it: his own name, the one it gives itself, its maker, its address. */
static const char *called(const row_t *r) {
    static char t[40];
    const host_t *h = r->host >= 0 ? &hosts[r->host] : NULL;
    const lap_roll_one_t *o = r->one >= 0 ? &roll->one[r->one] : NULL;
    if (o && o->name[0]) return o->name;
    const char *n = o ? lap_ids_device(o->id, 0) : NULL;
    if (n) return n;
    if (h && h->name[0]) return h->name;
    if (r->ip == gw_ip) return "ROUTER";
    n = h ? maker(h->mac) : o ? maker(o->id) : "";
    if (n[0] && strcmp(n, "private address")) return n;
    if (h && h->ssdp[0]) return h->ssdp;
    snprintf(t, sizeof(t), "device .%u", (unsigned)(r->ip & 255));
    return t;
}
static const char *when(char *out, size_t cap, uint32_t day, int min) {
    char d[LAP_DAY_TEXT] = "";
    int y, m, dd;
    if (!day) { snprintf(out, cap, "before"); return out; }
    lap_week_date(day, &y, &m, &dd);
    if (day != roll->day) lap_day_text(d, sizeof(d), (uint32_t)(y * 10000 + m * 100 + dd));
    snprintf(out, cap, "%s%s%02d:%02d", d, d[0] ? " " : "", min / 60, min % 60);
    return out;
}
/* A board with a wired port can take the cable as well as Wi-Fi. */
static bool has_cable(void) {
    lap_net_info_t e = {.size = sizeof(e), .version = 1};
    return lap_net_info(LAP_NETIF_ETH, &e) == 0 && e.kind == LAP_NETIF_ETH;
}
static uint32_t clock_day(int *hour, int *minute) {
    lap_time_t t;
    lap_time(&t);
    *hour = t.hour; *minute = t.minute;
    return t.year > 2024 ? lap_week_day(t.year, t.month, t.day) : 0;
}

/* ---- the book ---------------------------------------------------------------- */
static void book_save(void) {
    if (!slot[0] || !unsaved || !roll->looks) return;
    if (job >= 0 || now - save_at < save_wait) return;
    save_at = now;
    job = lap_save_write(slot, roll, sizeof(*roll), 1);
    if (job >= 0) { unsaved = false; return; }
    no_card = true; save_wait = 30000;
}
static void book_poll(void) {
    if (job < 0) return;
    const int r = lap_sd_poll(job);
    if (r == LAP_SD_PENDING) return;
    job = -1;
    no_card = r < 0;
    save_wait = r < 0 ? 30000 : 0;
    if (r < 0) unsaved = true;
}
static void roll_all(void);
/* The router has answered, so we know which network this is. */
static void book_open(void) {
    host_t *g = NULL;
    for (int i = 0; i < nhosts; i++) if (hosts[i].ip == gw_ip) g = &hosts[i];
    char s[24];
    if (g && mac_known(g->mac)) snprintf(s, sizeof(s), "net-%02x%02x%02x%02x%02x%02x", g->mac[0], g->mac[1], g->mac[2], g->mac[3], g->mac[4], g->mac[5]);
    else if (arp_done_at && now - arp_done_at > 1000) snprintf(s, sizeof(s), "net-%08x", (unsigned)base);      /* no router: the subnet has to do */
    else return;
    snprintf(slot, sizeof(slot), "%s", s);
    uint32_t schema = 0;
    if (lap_save_read(slot, roll, sizeof(*roll), &schema) != (int)sizeof(*roll) || schema != 1 || roll->n > LAP_ROLL_MAX) memset(roll, 0, sizeof(*roll));
    int hh, mm;
    const uint32_t day = clock_day(&hh, &mm);
    lap_roll_begin(roll, day, hh, mm);
    roll_all();
}
static void notice(const char *who) {
    char t[80];
    snprintf(t, sizeof(t), "%s, never on this network before", who);
    lap_notify("NEW DEVICE", t);
    lap_decoded_t d = {.kind = LAP_EV_TEXT, .from = "LAN SCAN", .text = "new device on the network"};
    lap_emit(&d);
}
/* Everybody who has answered in this look is on the roll. */
static void roll_all(void) {
    if (!slot[0]) return;
    for (int i = 0; i < nhosts; i++) {
        host_t *h = &hosts[i];
        if (!(h->flags & (F_ARP | F_PING)) || h->flags & F_SELF || !mac_known(h->mac)) continue;
        const int was = roll->n;
        const int k = lap_roll_here(roll, h->mac);
        if (k < 0) continue;
        lap_roll_one_t *o = &roll->one[k];
        o->user = (uint16_t)(h->ip & 255);
        if (h->name[0] && !o->name[0]) snprintf(o->name, sizeof(o->name), "%.23s", h->name);
        if (roll->n > was && lap_roll_state(roll, k) == LAP_ROLL_NEW) {
            const row_t r = {.host = (int16_t)i, .one = (int16_t)k, .ip = h->ip};
            notice(called(&r));
        }
    }
    stale = true;
}

/* ---- hosts ------------------------------------------------------------------- */
static host_t *host(uint32_t ip, bool add) {
    int lo = 0, hi = nhosts;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (hosts[m].ip < ip) lo = m + 1; else hi = m;
    }
    if (lo < nhosts && hosts[lo].ip == ip) return &hosts[lo];
    if (!add || nhosts >= MAXH || (ip & mask) != (self_ip & mask)) return NULL;
    memmove(&hosts[lo + 1], &hosts[lo], (size_t)(nhosts - lo) * sizeof(host_t));
    memset(&hosts[lo], 0, sizeof(host_t));
    hosts[lo].ip = ip;
    nhosts++;
    stale = true;
    target = target_ip ? host(target_ip, false) : NULL;
    return &hosts[lo];
}
static void merge_arp(void) {
    static lap_arp_entry_t t[32];
    int n = lap_arp_table(t, 32);
    for (int i = 0; i < n; i++) {
        uint32_t ip;
        if (t[i].age_ms > now - scan_started + 250 || !parse_ip(t[i].ip, &ip)) continue;      /* that was before this look */
        host_t *h = host(ip, true);
        if (!h) continue;
        h->flags |= F_ARP;
        if (memcmp(h->mac, t[i].mac, 6)) {      /* another device has this address now */
            if (mac_known(h->mac)) { h->name[0] = h->ssdp[0] = 0; h->scanned = 0; memset(h->port, 0, sizeof(h->port)); }
            memcpy(h->mac, t[i].mac, 6);
        }
    }
    if (!slot[0]) book_open(); else roll_all();
}

/* ---- a look ------------------------------------------------------------------- */
static void look_stop(void) {
    for (int i = 0; i < SWEEP_PINGS; i++) if (sweep[i].h > 0) lap_ping_stop(sweep[i].h), sweep[i].h = 0;
    if (mdns_h > 0) lap_mdns_stop(mdns_h);
    if (ssdp_h > 0) lap_udp_close(ssdp_h);
    mdns_h = ssdp_h = 0;
    scanning = false;
}
static void look_start(bool with_names) {
    look_stop();
    lap_net_info(LAP_NETIF_ACTIVE, &net);
    lap_wifi_status(&wifi);
    uint32_t m;
    look_at = now;
    if (!net.link_up || !parse_ip(net.ip, &self_ip) || !parse_ip(net.mask, &m)) return;
    mask = m | 0xFFFFFF00u;                 /* a /24 at most: 254 addresses */
    span = ~mask + 1;
    const uint32_t was = gw_ip;
    gw_ip = 0;
    parse_ip(net.gateway, &gw_ip);
    if (base != (self_ip & mask) || was != gw_ip) {        /* another network, another book */
        book_save();
        base = self_ip & mask;
        nhosts = 0; slot[0] = 0; target = NULL; target_ip = 0; named = false; view = 0;
        memset(roll, 0, sizeof(*roll));
    }
    for (int i = 0; i < nhosts; i++) hosts[i].flags &= (uint8_t)~(F_ARP | F_PING);
    host_t *me = host(self_ip, true);
    if (me) { me->flags |= F_SELF; memcpy(me->mac, net.mac, 6); }
    full = with_names || !named;
    arp_next = 1; ping_next = 0; order_n = pinged = 0; arp_done_at = 0;
    mdns_i = mdns_found = 0; mdns_h = 0;
    ssdp_sent = ssdp_replies = 0; ssdp_at = 0;
    scan_started = now;
    scanning = true;
    if (slot[0]) { int hh, mm; const uint32_t day = clock_day(&hh, &mm); lap_roll_begin(roll, day, hh, mm); }
    if (full) {
        lap_socket_address_t any = {.size = sizeof(any), .version = 1};
        ssdp_h = lap_udp_open(&any);
    }
    stale = true;
}
static void build_order(void) {             /* those that answered, then the rest: some answer a ping and no ARP */
    order_n = 0;
    for (int i = 0; i < nhosts; i++) if (hosts[i].flags & F_ARP && !(hosts[i].flags & F_SELF)) order[order_n++] = hosts[i].ip;
    const int first = order_n;
    for (uint32_t a = 1; a + 1 < span; a++) {
        const uint32_t ip = base | a;
        bool in = ip == self_ip;
        for (int i = 0; i < first && !in; i++) in = order[i] == ip;
        if (!in) order[order_n++] = ip;
    }
}
static void name_from_mdns(const lap_mdns_service_t *s) {
    uint32_t ip;
    if (!parse_ip(s->ip, &ip)) return;
    host_t *h = host(ip, true);
    if (!h) return;
    h->flags |= F_MDNS;
    if (h->name[0]) return;
    stale = true;
    snprintf(h->name, sizeof(h->name), "%.39s", s->hostname[0] ? s->hostname : s->instance);
    char *dot = strstr(h->name, ".local");
    if (dot) *dot = 0;
    mdns_found++;
}
static void ssdp_reply(const char *from, char *text) {
    uint32_t ip;
    if (!parse_ip(from, &ip)) return;
    host_t *h = host(ip, true);
    if (!h) return;
    h->flags |= F_SSDP;
    ssdp_replies++;
    for (char *line = text, *end; *line; line = end) {
        end = strchr(line, '\n');
        if (end) *end++ = 0; else end = line + strlen(line);
        char *cr = strchr(line, '\r');
        if (cr) *cr = 0;
        if (!strncmp(line, "SERVER:", 7) || !strncmp(line, "Server:", 7) || !strncmp(line, "server:", 7)) {
            line += 7;
            while (*line == ' ') line++;
            snprintf(h->ssdp, sizeof(h->ssdp), "%.47s", line);
        }
    }
}
static void look_step(void) {
    /* ARP: a few requests a frame, so answers arrive no faster than the
       board copies the stack's ten-pair ARP table. */
    for (int n = 0; n < 4 && arp_next + 1 < span; n++) {
        char ip[16];
        ip_text(ip, base | arp_next);
        int r = lap_arp_probe(ip);
        if (r == LAP_IO_EAGAIN) break;
        arp_next++;
    }
    if (now - table_at > 250) { table_at = now; merge_arp(); }
    if (arp_next + 1 >= span && !arp_done_at) arp_done_at = now;
    if (full) {
        /* Ping: after ARP has had a second to answer, hosts it found first. */
        if (arp_done_at && now - arp_done_at > 1000 && !order_n && !pinged) build_order();
        for (int i = 0; i < SWEEP_PINGS; i++) {
            lap_ping_reply_t r;
            if (sweep[i].h > 0) {
                int e = lap_ping_next(sweep[i].h, &r);
                if (e == 1 && r.type == LAP_PING_REPLY) {
                    host_t *h = host(sweep[i].ip, true);
                    if (h) { h->flags |= F_PING; h->rtt_us = r.rtt_us; }
                }
                if (e == LAP_IO_EAGAIN || e == 1) continue;
                lap_ping_stop(sweep[i].h);
                sweep[i].h = 0;
                pinged++;
            }
            if (order_n && (int)ping_next < order_n) {
                char ip[16];
                ip_text(ip, order[ping_next]);
                lap_ping_config_t c = {.size = sizeof(c), .version = 1, .count = 1, .timeout_ms = 300};
                int h = lap_ping_start(ip, &c);
                if (h > 0) { sweep[i].h = h; sweep[i].ip = order[ping_next++]; }
            }
        }
        /* mDNS, one service type at a time (each a two second snapshot). */
        if (caps.hardware & LAP_HW_MDNS) {
            if (!mdns_h && mdns_i < NMDNS) {
                mdns_h = lap_mdns_browse(mdns_types[mdns_i], "_tcp");
                if (mdns_h < 0) { mdns_h = 0; mdns_i = NMDNS; }
            } else if (mdns_h > 0) {
                lap_mdns_service_t s = {.size = sizeof(s), .version = 1};
                int e;
                while ((e = lap_mdns_next(mdns_h, &s)) == 1) name_from_mdns(&s);
                if (e != LAP_IO_EAGAIN) { lap_mdns_stop(mdns_h); mdns_h = 0; mdns_i++; }
            }
        }
        /* SSDP: M-SEARCH twice, a second apart; listen four seconds. */
        if (ssdp_h > 0) {
            if (ssdp_sent < 2 && now - ssdp_at >= 1000) {
                static const char msearch[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                                              "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ssdp:all\r\n\r\n";
                lap_socket_address_t to = {.size = sizeof(to), .version = 1, .port = 1900};
                strcpy(to.ip, "239.255.255.250");
                if (lap_udp_send(ssdp_h, &to, msearch, sizeof(msearch) - 1) > 0) { ssdp_sent++; ssdp_at = now; }
            }
            static char text[1473];
            lap_socket_address_t from = {.size = sizeof(from), .version = 1};
            int n;
            while ((n = lap_udp_recv(ssdp_h, &from, text, sizeof(text) - 1)) > 0) { text[n] = 0; ssdp_reply(from.ip, text); }
            if (ssdp_sent == 2 && now - ssdp_at > 4000) { lap_udp_close(ssdp_h); ssdp_h = -1; }
        }
    }
    bool more = !arp_done_at || now - arp_done_at < 1500;
    if (full) {
        more = more || !order_n || (int)ping_next < order_n || mdns_h || ssdp_h > 0 || ((caps.hardware & LAP_HW_MDNS) && mdns_i < NMDNS);
        for (int i = 0; i < SWEEP_PINGS; i++) more = more || sweep[i].h > 0;
    }
    if (more) return;
    merge_arp();
    look_stop();
    named = named || full;
    look_at = now;
    if (slot[0]) {
        lap_roll_end(roll);
        const uint32_t hour = roll->day * 24 + roll->min / 60;
        unsaved = unsaved || hour != saved_hour || roll->looks <= LAP_ROLL_LEARN || lap_roll_count(roll, LAP_ROLL_NEW);
        if (unsaved) saved_hour = hour;
    }
    stale = true;
}
static uint32_t gap(void) { return !net.link_up ? 3000 : roll->looks < LAP_ROLL_LEARN ? LEARN_MS : LOOK_MS; }
/* All of the work, from draw() or from the service, whichever runs. */
static void run(void) {
    now = lap_millis();
    if (!scanning) {
        if (now - table_at > 1000) {
            table_at = now;
            lap_net_info(LAP_NETIF_ACTIVE, &net);
            char ip[16] = "";
            if (self_ip) ip_text(ip, self_ip);
            if (net.link_up && strcmp(ip, net.ip)) look_start(true);
        }
        if (!scanning && now - look_at >= gap()) look_start(false);
    }
    if (scanning && !net.link_up) look_stop();
    if (scanning) look_step();
    book_poll();
    if (unsaved && !scanning) book_save();
    lap_ids_pump();
}
static void stopped(void) { look_stop(); }
static bool watching(void) { return lap_service_running(); }
static void watch(bool on) {
    if (!on) { lap_service_stop(); say("WATCH off: it looks only while this page is open"); return; }
    const lap_service_t s = {run, stopped, 200};
    if (lap_service_start(&s) == LAP_SVC_OK) say("WATCH on: a new device is told on any page");
    else say("The board did not allow a service");
}

/* ---- port scan ------------------------------------------------------------------ */
static void ports_start(host_t *h) {
    for (int i = 0; i < SCAN_PAR; i++) if (conn[i].h >= 0) lap_tcp_close(conn[i].h), conn[i].h = -1;
    /* a scan cut short by this one stops where it was: its knocking ports
       go back to untried, so it never reads "30/30 scanning" for ever */
    if (target && target != h && target->scanned == 1) {
        for (int p = 0; p < NPORTS; p++) if (target->port[p] == P_TRYING) target->port[p] = P_NONE;
        target->scanned = 3;
    }
    target = h;
    target_ip = h->ip;
    memset(h->port, 0, sizeof(h->port));
    h->scanned = 1;
    port_next = port_open = port_done = 0;
}
static void ports_step(void) {
    if (!target || target->scanned != 1) return;
    char ip[16];
    ip_text(ip, target->ip);
    for (int i = 0; i < SCAN_PAR; i++) {
        if (conn[i].h >= 0) {
            int s = lap_tcp_state(conn[i].h);
            if (s == LAP_TCP_PENDING) continue;
            uint8_t *p = &target->port[conn[i].port];
            *p = s == LAP_TCP_CONNECTED ? P_OPEN : s == LAP_NET_ETIMEOUT ? P_FILTERED : P_CLOSED;
            port_open += *p == P_OPEN;
            port_done++;
            lap_tcp_close(conn[i].h);
            conn[i].h = -1;
        }
        if (port_next < NPORTS && now - conn_at >= SCAN_GAP_MS) {
            int h = lap_tcp_connect(ip, ports[port_next], 1500);
            if (h < 0) break;               /* sockets busy: next frame */
            conn[i].h = h; conn[i].port = port_next; conn_at = now;
            target->port[port_next++] = P_TRYING;
        }
    }
    if (port_done == NPORTS) {
        target->scanned = 2;
    }
}


/* ---- CSV ---------------------------------------------------------------------- */
static void collect(void);
static void csv(char *t) { for (; *t; t++) if (*t == '"' || *t == ',') *t = ' '; }
static void save(void) {
    static char line[400];
    lap_time_t t;
    lap_time(&t);
    char name[40];
    if (t.synced) snprintf(name, sizeof(name), "scan_%04d%02d%02d_%02d%02d%02d.csv", t.year, t.month, t.day, t.hour, t.minute, t.second);
    else snprintf(name, sizeof(name), "scan_%lu.csv", (unsigned long)lap_millis());
    int fd = lap_file_open(name, "w");
    if (fd < 0) { say("Cannot write %s", name); return; }
    static const char head[] = "state,name,ip,mac,maker,rtt_ms,own_name,ssdp_server,first_seen,last_seen,looks,open_ports\n";
    lap_file_write(fd, head, sizeof(head) - 1);
    for (int i = 0; i < nrows; i++) {
        const row_t *r = &rows[i];
        const host_t *h = r->host >= 0 ? &hosts[r->host] : NULL;
        const lap_roll_one_t *o = r->one >= 0 ? &roll->one[r->one] : NULL;
        char ip[16], mac[18] = "", open[128] = "", a[24] = "", b[24] = "", own[40] = "", ss[48] = "", nm[40];
        ip_text(ip, r->ip);
        if (o) { mac_text(mac, o->id); when(a, sizeof(a), o->first, o->first_min); when(b, sizeof(b), o->last, o->last_min); }
        for (int p = 0, n = 0; h && p < NPORTS && n < (int)sizeof(open) - 8; p++)
            if (h->port[p] == P_OPEN) n += snprintf(open + n, sizeof(open) - (size_t)n, "%s%u", n ? " " : "", ports[p]);
        if (h) { snprintf(own, sizeof(own), "%s", h->name); snprintf(ss, sizeof(ss), "%s", h->ssdp); }
        snprintf(nm, sizeof(nm), "%.39s", called(r));
        csv(nm); csv(own); csv(ss);
        static const char *const S[] = {"away", "here", "new"};
        int n = snprintf(line, sizeof(line), "%s,%s,%s,%s,%s,", S[r->state], nm, ip, mac, o ? maker(o->id) : "");
        if (h && h->rtt_us) n += snprintf(line + n, sizeof(line) - (size_t)n, "%.2f", h->rtt_us / 1000.0);
        n += snprintf(line + n, sizeof(line) - (size_t)n, ",%s,%s,%s,%s,%u,%s\n", own, ss, a, b, o ? o->looks : 0, open);
        lap_file_write(fd, line, (size_t)n);
    }
    lap_file_close(fd);
    say("%d devices in %s", nrows, name);
}

/* ---- the list ------------------------------------------------------------------ */
static bool before(const row_t *a, const row_t *b) {        /* new, here by address, away by when */
    if (a->state != b->state) return a->state > b->state;
    if (a->state != LAP_ROLL_AWAY || a->one < 0 || b->one < 0) return a->ip < b->ip;
    const lap_roll_one_t *p = &roll->one[a->one], *q = &roll->one[b->one];
    if (p->last != q->last) return p->last > q->last;
    return p->last_min != q->last_min ? p->last_min > q->last_min : a->ip < b->ip;
}
static void row_add(int h, int one, int state, uint32_t ip) {
    const row_t r = {.host = (int16_t)h, .one = (int16_t)one, .state = (uint8_t)state, .ip = ip};
    int k = nrows++;
    while (k > 0 && before(&r, &rows[k - 1])) { rows[k] = rows[k - 1]; k--; }
    rows[k] = r;
    rows_new += state == LAP_ROLL_NEW; rows_here += state == LAP_ROLL_HERE; rows_away += state == LAP_ROLL_AWAY;
}
static const uint8_t *row_mac(const row_t *r) { static const uint8_t none[6]; return r->one >= 0 ? roll->one[r->one].id : r->host >= 0 ? hosts[r->host].mac : none; }
static void collect(void) {
    if (!stale) return;
    stale = false;
    nrows = rows_new = rows_here = rows_away = 0;
    static int8_t shown[LAP_ROLL_MAX];
    memset(shown, 0, sizeof(shown));
    for (int i = 0; i < nhosts; i++) {
        const host_t *h = &hosts[i];
        if (h->flags & F_SELF) continue;
        const int one = mac_known(h->mac) ? lap_roll_find(roll, h->mac) : -1;
        if (one >= 0 && (shown[one] || roll->one[one].user != (h->ip & 255))) continue;     /* it has moved to another address */
        if (one < 0 && !(h->flags & (F_ARP | F_PING))) continue;
        if (one >= 0) shown[one] = 1;
        row_add(i, one, one >= 0 ? lap_roll_state(roll, one) : LAP_ROLL_HERE, h->ip);
    }
    for (int i = 0; i < roll->n; i++) if (!shown[i]) row_add(-1, i, lap_roll_state(roll, i), base | roll->one[i].user);
    /* the mark stays on its device, the page too */
    int at = -1;
    for (int i = 0; i < nrows && at < 0; i++) if (rows[i].ip == sel_ip && !memcmp(row_mac(&rows[i]), sel_mac, 6)) at = i;
    if (at >= 0) { if (at != sel) show_sel = true; sel = at; }
    else if (view) view = 0;
    if (sel >= nrows) sel = nrows ? nrows - 1 : 0;
    week_for = -1;
}
static void pick(int i) {
    if (i < 0) i = 0;
    if (i >= nrows) i = nrows - 1;
    if (i < 0) return;
    sel = i; sel_ip = rows[i].ip; memcpy(sel_mac, row_mac(&rows[i]), 6);
    show_sel = true; week_for = -1;
}

/* ---- drawing -------------------------------------------------------------------- */
static void rule(int x, int y, int w, const char *name) {
    lap_hline(x, y, w, '=', hue(LAP_UI_FRAME));
    put(x + 2, y, w - 2, LAP_UI_TEXT, " %s ", name);
}
/* The subnet as a strip, each cell a few addresses: : asked,
   o one that answered, @ the router, and the place it is at. */
static void strip(int x, int y, int n) {
    const uint32_t total = span > 2 ? span - 2 : 0;
    if (n < 4 || !total) return;
    static uint8_t st[128];
    if (n > 128) n = 128;
    memset(st, 0, sizeof(st));
    for (int i = 0; i < nhosts; i++) {
        const host_t *h = &hosts[i];
        if (!(h->flags & (F_ARP | F_PING | F_SELF)) || h->ip <= base) continue;
        const int c = (int)((uint64_t)(h->ip - base - 1) * (uint64_t)n / total);
        if (c >= 0 && c < n && st[c] < 2) st[c] = h->ip == gw_ip ? 2 : 1;
    }
    const uint32_t at = arp_next + 1 < span ? arp_next : order_n && ping_next ? order[ping_next - 1] - base : arp_next;
    const int cur = (int)((uint64_t)(at ? at - 1 : 0) * (uint64_t)n / total);
    for (int c = 0; c < n; c++) {
        const bool asked = arp_next > 1 + (uint32_t)((uint64_t)c * total / (uint64_t)n);
        const int16_t ch = st[c] == 2 ? '@' : st[c] ? 'o' : asked ? ':' : '.';
        lap_put_cell(x + c, y, ch, scanning && c == cur ? LAP_ATTR(LAP_BLACK, LAP_YELLOW) : st[c] == 2 ? hue(LAP_UI_VALUE) : st[c] ? hue(LAP_UI_LIVE)
                     : asked ? hue(LAP_UI_FRAME) : LAP_UI_FAINT);
    }
}
static void bar(const char *t, uint8_t attr) { lap_fill(0, 0, W, 1, ' ', attr); put(1, 0, W - 2, attr, "%s", t); }
static void ago(char *out, size_t cap, uint32_t ms) {
    const unsigned s = (unsigned)(ms / 1000);
    if (s < 100) snprintf(out, cap, "%u s", s); else snprintf(out, cap, "%u min", s / 60);
}
/* The answer, why, and what it rests on. */
static void answer(void) {
    char t[80], why[96] = "", a[24];
    uint8_t c = LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE);
    if (!net.link_up) {
        const bool wait = now - opened_at < 3000;
        snprintf(t, sizeof(t), wait ? "LOOKING FOR THE NETWORK" : "NO NETWORK");
        if (!wait) { c = LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED); snprintf(why, sizeof(why), has_cable() ? "Plug in the cable, or join Wi-Fi in LINK" : "Join Wi-Fi in LINK"); }
    } else if (!slot[0]) {
        snprintf(t, sizeof(t), "LOOKING WHO IS HERE");
        snprintf(why, sizeof(why), "%s", rows_here ? "" : "waiting for the router to answer");
    } else if (rows_new) {
        const row_t *r = &rows[0];
        const lap_roll_one_t *o = &roll->one[r->one];
        snprintf(t, sizeof(t), rows_new == 1 ? "1 NEW DEVICE" : "%d NEW DEVICES", rows_new);
        snprintf(why, sizeof(why), "%s, first here %s", called(r), when(a, sizeof(a), o->first, o->first_min));
        c = LAP_ATTR(LAP_BLACK, LAP_YELLOW);
    } else if (roll->looks < LAP_ROLL_LEARN || (scanning && roll->looks == LAP_ROLL_LEARN - 1)) {
        snprintf(t, sizeof(t), "LEARNING THIS NETWORK, LOOK %u OF %d", (unsigned)roll->looks + scanning, LAP_ROLL_LEARN);
        snprintf(why, sizeof(why), "%d device%s noted so far", roll->n, roll->n == 1 ? "" : "s");
    } else {
        snprintf(t, sizeof(t), "NOBODY NEW, %d HERE, %d AWAY", rows_here, rows_away);
        for (int i = 0; i < nrows; i++) if (rows[i].state == LAP_ROLL_AWAY && rows[i].one >= 0) {
            const lap_roll_one_t *o = &roll->one[rows[i].one];
            snprintf(why, sizeof(why), "last to leave: %s, %s", called(&rows[i]), when(a, sizeof(a), o->last, o->last_min));
            break;
        }
        if (!why[0]) snprintf(why, sizeof(why), "everybody on the list is here");
    }
    bar(t, c);
    put(1, 1, W - 2, LAP_UI_TEXT, "%s", why);
    if (scanning) {
        const int n = W > 60 ? 34 : 24;
        const int done = !full ? 0 : order_n ? pinged * 100 / order_n : 0;
        char p[40];
        if (!full) snprintf(p, sizeof(p), "asking");
        else if (arp_next + 1 < span) snprintf(p, sizeof(p), "asking");
        else snprintf(p, sizeof(p), "ping %d%% names %d/%d", done, mdns_i, caps.hardware & LAP_HW_MDNS ? NMDNS : 0);
        put(1, 2, W - n - 3, hue(LAP_UI_LIVE), "%s", p);
        strip(W - n - 1, 2, n);
    } else if (net.link_up) {
        char ip[16], ag[16];
        snprintf(ip, sizeof(ip), "%s", net.ip);
        ago(ag, sizeof(ag), now - look_at);
        const char *nm = net.kind == LAP_NETIF_ETH ? "cable" : wifi.connected ? wifi.ssid : "Wi-Fi";
        if (no_card) put(1, 2, W - 2, hue(LAP_UI_WARN), "no card, the list is gone when you leave");
        else put(1, 2, W - 2, LAP_UI_DIM, W < 50 ? "%.12s  us %s  look %u, %s ago" : "%.20s  this board %s  look %u, %s ago", nm, ip, (unsigned)roll->looks, ag);
    }
}
/* When it is here: a cell an hour, over the last four weeks. */
static void hours(int x, int y, int one) {
    for (int h = 0; h < 24; h++) {
        int of;
        const int n = lap_roll_hour(roll, one, h, &of);
        const float f = of ? (float)n / (float)of : 0;
        lap_put_cell(x + h, y, !of ? ' ' : !n ? '.' : f < 0.34f ? '-' : f < 0.67f ? '=' : '#',
                     !n ? LAP_ATTR(LAP_BLUE, LAP_BLACK) : f < 0.34f ? hue(LAP_CYAN) : f < 0.67f ? HI(LAP_GREEN) : HI(LAP_YELLOW));
    }
}
/* One device: is it usual that it is here now, its week, and what it answers to. */
static int draw_device(int y, int end, bool page) {       /* the first free row under it */
    char t[96], a[24], ip[16], mac[18] = "not seen";
    const row_t *r = &rows[sel];
    const host_t *h = r->host >= 0 ? &hosts[r->host] : NULL;
    const lap_roll_one_t *o = r->one >= 0 ? &roll->one[r->one] : NULL;
    const bool wide = W >= 90;
    int y0 = y;
    ip_text(ip, r->ip);
    if (o) mac_text(mac, o->id); else if (h && mac_known(h->mac)) mac_text(mac, h->mac);
    snprintf(t, sizeof(t), "%s", called(r));
    if (!page) rule(0, y, wide ? 58 : W, t);
    else bar(t, r->state == LAP_ROLL_NEW ? LAP_ATTR(LAP_BLACK, LAP_YELLOW) : r->state == LAP_ROLL_HERE ? LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE) : LAP_ATTR(LAP_WHITE, LAP_BLACK));
    if (o && (week_for != r->one || now - week_at > 5000)) { lap_roll_week(roll, r->one, &week); week_for = r->one; week_at = now; }
    int seen, of;
    y++;
    if (o) {
        const int is = roll->day ? lap_week_is(&week, roll->day, roll->min / 60, &seen, &of) : LAP_WEEK_LEARNING;
        if (r->state == LAP_ROLL_AWAY) snprintf(t, sizeof(t), "away, last here %s", when(a, sizeof(a), o->last, o->last_min));
        else if (r->state == LAP_ROLL_NEW) snprintf(t, sizeof(t), "NEW, first here %s", when(a, sizeof(a), o->first, o->first_min));
        else if (is == LAP_WEEK_NEW) snprintf(t, sizeof(t), "NEVER HERE AT THIS HOUR BEFORE, in %d days", of);
        else if (is == LAP_WEEK_NEW_DAY) snprintf(t, sizeof(t), "NEVER HERE AT THIS HOUR OF THIS WEEKDAY");
        else if (is == LAP_WEEK_RARE) snprintf(t, sizeof(t), "rarely here at this hour, %d of %d days", seen, of);
        else if (is == LAP_WEEK_USUAL) snprintf(t, sizeof(t), "usual at this hour, %d of %d days", seen, of);
        else snprintf(t, sizeof(t), "here since %s", when(a, sizeof(a), o->first, o->first_min));
        put(1, y++, W - 2, r->state == LAP_ROLL_NEW || is >= LAP_WEEK_NEW ? HI(LAP_YELLOW) : LAP_UI_TEXT, "%s", t);
    } else put(1, y++, W - 2, LAP_UI_TEXT, "it answers a ping, its address card is still missing");
    if (page) y++;
    const int fw = wide ? 58 : W;
    const struct { const char *k, *v; } fact[] = {
        {"address", ip}, {"maker", o && maker(o->id)[0] ? maker(o->id) : "unknown"}, {"MAC", mac},
        {"its name", h && h->name[0] ? h->name : NULL}, {"it runs", h && h->ssdp[0] ? h->ssdp : NULL},
    };
    for (unsigned i = 0; i < sizeof(fact) / sizeof(fact[0]); i++) {
        if (!fact[i].v) continue;
        put(1, y, 9, hue(LAP_CYAN), "%s", fact[i].k);
        put(11, y++, fw - 12, LAP_UI_TEXT, "%s", fact[i].v);
    }
    if (h && h->rtt_us) { put(1, y, 9, hue(LAP_CYAN), "ping"); put(11, y++, fw - 12, LAP_UI_TEXT, "%.1f ms", h->rtt_us / 1000.0); }
    int py = y + (H > 34 && !wide), wx = 0, wy = py, cw = W >= 55 ? 2 : 1;
    if (wide) { wx = fw + 1; wy = page ? 3 : y0; cw = 2; }
    if (o) {
        rule(wx, wy, W - wx, "ITS WEEK");
        lap_week_begin(lap_day_metric() ? 0 : 6);
        lap_week_draw(&week, wx + 1, wy + 1, cw, roll->day, -1);
        lap_week_axis(wx + 1, wy + 8, cw, roll->day ? roll->min / 60 : -1, LAP_UI_DIM);
        if (!wide) {
            const int ox = 31;
            const int days = lap_week_learned(&week, roll->day);
            put(ox, wy + 2, W - ox, LAP_UI_TEXT, "%d day%s", days, days == 1 ? "" : "s");
            put(ox, wy + 3, W - ox, LAP_UI_TEXT, "%u looks", o->looks);
        } else {
            const int n = end - (wy + 10) - 2;
            if (n > 2) {
                rule(wx, wy + 10, W - wx, "THE DAYS");
                lap_week_dates(&week, wx + 1, wy + 11, n > 14 ? 14 : n, cw, roll->day, -1);
            }
        }
        if (!wide) py = wy + 9 + (H > 34);
        if (!wide && page && end - py > 24) {
            rule(0, py, W, "THE DAYS");
            lap_week_dates(&week, 1, py + 1, 14, cw, roll->day, -1);
            py += 16;
        }
    }
    if (wide && wy + 9 > py) y0 = wy + 9; else y0 = py;
    if (!h || py + 2 >= end) return y0;
    const int tried = h == target ? port_done : h->scanned ? NPORTS : 0;
    int open = 0;
    for (int p = 0; p < NPORTS; p++) open += h->port[p] == P_OPEN;
    if (!h->scanned) snprintf(t, sizeof(t), "OPEN PORTS, not looked at");
    else if (h->scanned == 3) snprintf(t, sizeof(t), "OPEN PORTS %d, stopped", open);
    else if (h->scanned == 1) snprintf(t, sizeof(t), "OPEN PORTS %d, %d of %d asked", open, tried, NPORTS);
    else snprintf(t, sizeof(t), "OPEN PORTS %d of %d", open, NPORTS);
    rule(0, py++, fw, t);
    if (!h->scanned) return py > y0 ? py : y0;
    /* the thirty as lamps: O open, x closed, - no answer, ? asked just now */
    for (int i = 0; i < NPORTS; i++) {
        const uint8_t s = h->port[i];
        lap_put_cell(1 + i, py, s == P_OPEN ? 'O' : s == P_CLOSED ? 'x' : s == P_FILTERED ? '-' : s == P_TRYING ? '?' : '.',
                     s == P_OPEN ? hue(LAP_UI_LIVE) : s == P_TRYING ? hue(LAP_UI_WARN) : s == P_NONE ? LAP_UI_FAINT : LAP_UI_DIM);
    }
    py++;
    int x = 1;
    for (int i = 0; i < NPORTS && py < end; i++) {
        if (h->port[i] != P_OPEN) continue;
        const int n = snprintf(t, sizeof(t), "%u %s", ports[i], port_names[i]);
        if (x + n >= fw) { x = 1; if (++py >= end) break; }
        put(x, py, n, hue(LAP_UI_LIVE), "%s", t);
        x += n + 3;
    }
    return py + 1 > y0 ? py + 1 : y0;
}
/* The finger or the mark moves the rows between list_y and list_end. */
static void follow(int need, int room) {
    smax = need > room ? need - room : 0;
    dragging = lap_scroll_follow(&drag, &scroll, smax, list_y, list_end);
    if (show_sel && !dragging) {
        if (sel * per_row < scroll) scroll = sel * per_row;
        if ((sel + 1) * per_row > scroll + room) scroll = (sel + 1) * per_row - room;
        show_sel = false;
    }
    if (scroll > smax) scroll = smax;
    if (scroll < 0) scroll = 0;
    scroll -= scroll % per_row;
}
/* The network as it hangs together: the router, the trunk, a branch for every
   device with its address, its card and its open ports. */
static void draw_map(void) {
    char t[96], ip[16], mac[18];
    const bool wide = W >= 90;
    const uint8_t f = hue(net.link_up ? LAP_UI_FRAME : LAP_UI_DIM);
    per_row = wide ? 1 : 2;
    list_y = list_end = 3;
    carded = false;
    if (!net.link_up && !nrows) return;
    int bits = 0;
    for (uint32_t m = mask; m; m <<= 1) bits++;
    ip_text(ip, base);
    snprintf(t, sizeof(t), "MAP %s/%d, %d HERE", ip, bits, rows_here + rows_new);
    rule(0, 3, W, t);
    strip(1, 4, W - 2);
    const unsigned total = span > 2 ? span - 2 : 0;
    snprintf(t, sizeof(t), "ARP %u/%u  PING %d/%d", (unsigned)(arp_next > total ? total : arp_next - (arp_next > 0)), total, pinged, order_n);
    put(1, 5, W - 2, hue(LAP_CYAN), "%s", t);
    const int px = 3 + (int)strlen(t);
    if (caps.hardware & LAP_HW_MDNS) put(px, 5, W - px - 1, hue(LAP_CYAN), W < 50 ? "mDNS %d/%d" : "mDNS %d/%d  SSDP %d", mdns_i, NMDNS, ssdp_replies);
    else put(px, 5, W - px - 1, hue(LAP_CYAN), "SSDP %d", ssdp_replies);
    /* the router */
    put(1, 6, 10, f, ".========.");
    put(1, 7, 10, f, "|      o |");
    put(2, 7, 6, LAP_UI_TEXT, "ROUTER");
    lap_put_cell(8, 7, net.link_up ? 'o' : 'x', hue(net.link_up ? LAP_UI_LIVE : LAP_UI_ALARM));
    put(1, 8, 10, f, "'===+===='");
    ip_text(ip, gw_ip);
    if (gw_ip) {
        const row_t *g = NULL;
        for (int i = 0; i < nrows && !g; i++) if (rows[i].ip == gw_ip) g = &rows[i];
        put(11, 7, 2, f, "--");
        put(14, 7, W - 15, hue(LAP_UI_VALUE), "%s  %s", ip, g && g->one >= 0 ? maker(roll->one[g->one].id) : "");
    } else put(12, 7, W - 13, LAP_UI_DIM, "%s", net.link_up ? "no router found yet" : "no network");
    if (net.link_up) put(14, 8, W - 15, LAP_UI_DIM, "this board %s, %.20s", net.ip, net.kind == LAP_NETIF_ETH ? "cable" : wifi.connected ? wifi.ssid : "Wi-Fi");
    const int tx = 5, x = tx + 5, end = H - kr;
    list_y = 9; list_end = end;
    if (!nrows) {
        lap_put_cell(tx, 9, '|', f);
        put(x, 9, W - x, LAP_UI_DIM, "No answer yet");
        return;
    }
    const int room = end - list_y;
    follow(nrows * per_row, room);
    for (int i = scroll / per_row; i < nrows; i++) {
        const row_t *r = &rows[i];
        const int y = list_y + i * per_row - scroll;
        if (y + per_row > end) break;
        const host_t *h = r->host >= 0 ? &hosts[r->host] : NULL;
        const lap_roll_one_t *o = r->one >= 0 ? &roll->one[r->one] : NULL;
        const bool on = i == sel, last = i == nrows - 1, away = r->state == LAP_ROLL_AWAY;
        const uint8_t bg = LAP_ATTR(LAP_BLACK, LAP_CYAN), c = r->state == LAP_ROLL_NEW ? HI(LAP_YELLOW) : away ? LAP_UI_DIM : LAP_UI_TEXT;
        const uint8_t br = away ? LAP_UI_DIM : r->state == LAP_ROLL_NEW ? HI(LAP_YELLOW) : hue(LAP_UI_LIVE);
        if (on) lap_fill(x - 1, y, W - x + 1, 1, ' ', bg);
        lap_put_cell(tx, y, last ? '`' : '+', f);
        lap_put_cell(tx + 1, y, away ? '.' : '-', br);
        lap_put_cell(tx + 2, y, away ? '.' : '-', br);
        lap_put_cell(tx + 3, y, away ? '.' : r->state == LAP_ROLL_NEW ? '!' : 'o', br);
        if (per_row > 1 && !last) lap_put_cell(tx, y + 1, '|', f);
        ip_text(ip, r->ip);
        strcpy(mac, "no MAC yet");
        if (o) mac_text(mac, o->id); else if (h && mac_known(h->mac)) mac_text(mac, h->mac);
        const char *mk = o ? maker(o->id) : "";
        char open[48] = "";
        for (int p = 0, n = 0; h && p < NPORTS && n < (int)sizeof(open) - 8; p++)
            if (h->port[p] == P_OPEN) n += snprintf(open + n, sizeof(open) - (size_t)n, "%s%u", n ? "," : "", ports[p]);
        if (away) snprintf(t, sizeof(t), "away");
        else if (h && h->rtt_us) snprintf(t, sizeof(t), h->rtt_us < 10000 ? "%.1f ms" : "%.0f ms", h->rtt_us / 1000.0);
        else snprintf(t, sizeof(t), "here");
        const int rx = wide ? x + 44 : W - 1;            /* the ping ends here */
        put(rx - (int)strlen(t), y, (int)strlen(t), on ? bg : away ? c : hue(LAP_CYAN), "%s", t);
        const int ax = rx - 8 - 15;
        put(x, y, ax - x - 1, on ? bg : c, "%s", called(r));
        put(ax, y, 15, on ? bg : LAP_UI_DIM, "%s", ip);
        if (wide) {
            put(rx + 2, y, 17, on ? bg : LAP_UI_DIM, "%s", mac);
            put(rx + 21, y, 18, on ? bg : LAP_UI_DIM, "%s", mk);
            put(rx + 40, y, W - rx - 41, on ? bg : hue(LAP_UI_LIVE), "%s", open);
        } else {
            put(x, y + 1, 17, LAP_UI_DIM, "%s", mac);
            const int ox = x + 18, n = (int)strlen(open);
            if (n) put(ox, y + 1, W - ox - 1, hue(LAP_UI_LIVE), "%s", open);
            else if (strcmp(mk, called(r))) put(ox, y + 1, W - ox - 1, LAP_UI_DIM, "%s", mk);
        }
    }
    if (smax) {
        snprintf(t, sizeof(t), " %d of %d ", sel + 1, nrows);
        put(W - 2 - (int)strlen(t), 3, 14, hue(LAP_UI_VALUE), "%s", t);
    }
}
static void draw_list(void) {
    char t[64], ip[16], a[24];
    const bool wide = W >= 90;
    per_row = wide ? 1 : 2;
    int y = 3;
    list_y = list_end = y;
    if (!net.link_up && !nrows) return;
    const int hx = wide ? W - 34 : 3;               /* the hours */
    snprintf(t, sizeof(t), "%d HERE, %d AWAY", rows_here + rows_new, rows_away);
    rule(0, y, W, t);
    if (wide) { lap_put_str(hx - 1, y, " 0     6     12    18     ", LAP_UI_DIM); }
    list_y = ++y;
    const int end = H - kr;
    int room = end - list_y;
    const int need = nrows * per_row;
    /* what is left: the marked device, and how many are here by the hour */
    const int rest = nrows ? room - need : 0;
    int crowd = 0, looked = 0;
    const int card = rest >= (wide ? 11 : 24) ? rest : 0;
    carded = card && sel < nrows;
    for (int h = 0; h < 24; h++) looked += lap_roll_crowd(roll, h) >= 0;
    list_end = end;
    if (!nrows) {
        put(1, list_y + 1, W - 2, LAP_UI_DIM, "No answer yet");
        return;
    }
    follow(need, room);
    for (int i = scroll / per_row; i < nrows; i++) {
        const row_t *r = &rows[i];
        const int ry = list_y + i * per_row - scroll;
        if (ry + per_row > end) break;
        const host_t *h = r->host >= 0 ? &hosts[r->host] : NULL;
        const lap_roll_one_t *o = r->one >= 0 ? &roll->one[r->one] : NULL;
        const bool on = i == sel;
        const uint8_t bg = LAP_ATTR(LAP_BLACK, LAP_CYAN), c = r->state == LAP_ROLL_NEW ? HI(LAP_YELLOW) : r->state == LAP_ROLL_HERE ? LAP_UI_TEXT : LAP_UI_DIM;
        if (on) lap_fill(0, ry, wide ? hx - 1 : W, 1, ' ', bg);
        ip_text(ip, r->ip);
        if (r->state == LAP_ROLL_NEW) snprintf(t, sizeof(t), "NEW");
        else if (r->state == LAP_ROLL_AWAY) {
            snprintf(t, sizeof(t), "%s", o ? when(a, sizeof(a), o->last, o->last_min) : "away");
            char *cut = strrchr(t, ' ');
            if (cut && !wide) *cut = 0;                     /* the day alone, the hour is on its page */
        }
        else if (h && h->rtt_us) snprintf(t, sizeof(t), h->rtt_us < 10000 ? "%.1f ms" : "%.0f ms", h->rtt_us / 1000.0);
        else snprintf(t, sizeof(t), "here");
        const int tx = (wide ? hx - 2 : W - 1) - (int)strlen(t);
        lap_put_cell(1, ry, r->state == LAP_ROLL_NEW ? '!' : r->state == LAP_ROLL_HERE ? 'o' : '.', on ? bg : r->state == LAP_ROLL_HERE ? hue(LAP_UI_LIVE) : c);
        if (wide) {
            put(3, ry, 22, on ? bg : c, "%s", called(r));
            put(26, ry, 16, on ? bg : LAP_UI_DIM, "%s", ip);
            put(42, ry, 18, on ? bg : LAP_UI_DIM, "%s", o ? maker(o->id) : "no MAC yet");
        } else {
            const int ax = W - 13 - (int)strlen(ip) - (W < 50 ? 0 : 1);
            put(3, ry, ax - 4, on ? bg : c, "%s", called(r));
            put(ax, ry, 15, on ? bg : LAP_UI_DIM, "%s", ip);
            const char *mk = o ? maker(o->id) : "";
            char mac[18] = "";
            if (o && W >= 50 && !strcmp(mk, called(r))) mac_text(mac, o->id);
            put(hx + 26, ry + 1, W - hx - 27, LAP_UI_DIM, "%s", mac[0] ? mac : strcmp(mk, called(r)) ? mk : "");
        }
        put(tx, ry, (int)strlen(t), on ? bg : r->state == LAP_ROLL_HERE ? LAP_UI_DIM : c, "%s", t);
        if (!o && !wide) put(hx, ry + 1, W - hx, LAP_UI_DIM, "no MAC yet, so no hours are kept");
        if (!o && wide) put(hx, ry, 24, LAP_UI_DIM, "no hours are kept");
        if (o) hours(hx, wide ? ry : ry + 1, r->one);
        if (o && wide) {
            int n = 0, open = 0;
            for (int p = 0; h && p < NPORTS; p++) open += h->port[p] == P_OPEN;
            if (open) n = snprintf(t, sizeof(t), "%d open", open);
            if (n) put(hx + 25, ry, 8, hue(LAP_UI_LIVE), "%s", t);
        }
    }
    if (smax) {
        snprintf(t, sizeof(t), " %d of %d ", sel + 1, nrows);
        put(wide ? 40 : W - 2 - (int)strlen(t), 3, 14, hue(LAP_UI_VALUE), "%s", t);
    }
    int cy = list_y + need;
    if (card && sel < nrows) cy = draw_device(cy + !wide, end, false);
    cy += !wide;
    crowd = looked < 3 || end - cy < (wide ? 5 : 8) ? 0 : end - cy > 14 ? 14 : end - cy;
    if (!crowd) return;
    /* how many are here at each hour of an average day */
    const int ch = crowd - 2, cx = 4, cw = W - cx - 1;
    float most = 1;
    for (int h = 0; h < 24; h++) { const float v = lap_roll_crowd(roll, h); if (v > most) most = v; }
    rule(0, cy, W, "HERE BY THE HOUR");
    static lap_plot_t plot;
    if (!lap_plot_begin(&plot, cx, cy + 1, cw, ch, 0, 24, 0, most)) return;
    const int hour = roll->min / 60;
    for (int d = 0; d < cw * 2; d++) {
        const float vx = (float)d * 12 / (float)cw;
        const int h = (int)vx;
        const float v = lap_roll_crowd(roll, h);
        if (v > 0 && vx - (float)h >= 0.15f) lap_plot_column(&plot, vx, 0, v, roll->day && h == hour ? hue(LAP_UI_VALUE) : hue(LAP_CYAN));
    }
    lap_plot_flush(&plot);
    put(0, cy + 1, 3, LAP_UI_DIM, "%3.0f", most);
    put(0, cy + ch, 3, LAP_UI_DIM, "  0");
    for (int h = 0; h < 24; h += W < 60 ? 6 : 3) put(cx + h * cw / 24, cy + crowd - 1, 3, LAP_UI_DIM, "%d", h);
}
static void draw(void) {
    if (!hosts || !roll || !order) return;
    if (!watching()) run();
    now = lap_millis();
    if (dialog > 0) {
        char t[25] = "";
        const int r = lap_dialog_poll(dialog, t, sizeof(t), NULL);
        if (r) {
            lap_dialog_cancel(dialog);
            dialog = 0;
            const int i = lap_roll_find(roll, view_mac);
            if (r == 1 && i >= 0) {
                snprintf(roll->one[i].name, sizeof(roll->one[i].name), "%.23s", t);
                lap_roll_know(roll, i);
                unsaved = stale = true;
                char m[18];
                mac_text(m, view_mac);
                if (t[0]) lap_ids_user_add("device", m, t);        /* WIFI WATCH and BUGHUNT know it by that name too */
            }
        }
    }
    ports_step();
    if (lap_swipe() == LAP_SWIPE_RIGHT && view) view = 0;
    collect();
    if (nrows && !moved && !view && (!sel_ip || rows[0].state == LAP_ROLL_NEW)) pick(0);
    W = lap_cols(); H = lap_rows();
    kr = lap_ui_keys_rows(view ? 4 : 5);
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    if (view && sel < nrows) draw_device(0, H - kr, true); else { view = 0; answer(); if (map) draw_map(); else draw_list(); }
    if (status[0] && now - status_at < 6000) bar(status, LAP_ATTR(LAP_BLACK, LAP_CYAN));
    const bool any = sel < nrows && rows[sel].one >= 0;
    if (view) {
        const row_t *r = &rows[sel];
        const lap_btn_t k[4] = {{"BACK", NULL, 'b', false, false, false}, {"NAME", NULL, 'n', false, !any, false},
                                {any && r->state == LAP_ROLL_NEW ? "KNOWN" : "FORGET", NULL, 'k', false, !any, false},
                                {"PORTS", r->host >= 0 && hosts[r->host].scanned == 1 ? "asking" : NULL, 'p', false, r->host < 0, false}};
        lap_ui_keys(0, H - kr, W, kr, k, 4, -1);
    } else {
        const lap_btn_t k[5] = {{scanning ? "STOP" : "LOOK", scanning ? NULL : "now", 's', scanning, !net.link_up, false},
                                {"NAME", NULL, 'n', false, !any, false}, {"WATCH", watching() ? "on" : "off", 'w', watching(), false, false},
                                {"SAVE", "CSV", 'x', false, !nrows, false}, {"MAP", map ? "on" : "off", 'm', map, false, false}};
        lap_ui_keys(0, H - kr, W, kr, k, 5, -1);
    }
}

/* ---- input ---------------------------------------------------------------------- */
static void act(char c) {
    const bool any = sel < nrows && rows[sel].one >= 0;
    if (c == 's') { if (scanning) { look_stop(); look_at = now; say("Stopped, this look does not count"); } else look_start(true); }
    else if (c == 'w') watch(!watching());
    else if (c == 'x') { if (nrows) save(); else say("Nothing to save yet"); }
    else if (c == 'b') view = 0;
    else if (c == 'm') { map = !map; scroll = 0; show_sel = true; }
    else if (c == 'n' && any && !dialog) {
        memcpy(view_mac, roll->one[rows[sel].one].id, 6);
        dialog = lap_text_input("What is it?", roll->one[rows[sel].one].name, 23, 0);
        if (dialog < 0) dialog = 0;
    } else if (c == 'k' && any && view) {
        const int i = rows[sel].one;
        if (rows[sel].state == LAP_ROLL_NEW) lap_roll_know(roll, i);
        else { lap_roll_drop(roll, i); view = 0; }
        unsaved = stale = true;
    } else if (c == 'p' && sel < nrows && rows[sel].host >= 0) { ports_start(&hosts[rows[sel].host]); view = 1; }
}
static bool key(lap_key_t k, char ch) {
    moved = true;
    const int page = (list_end - list_y) / (per_row ? per_row : 1);
    if (k == LAP_KEY_UP) { pick(sel - 1); return true; }
    if (k == LAP_KEY_DOWN) { pick(sel + 1); return true; }
    if (k == LAP_KEY_PGDN) { pick(sel + page); return true; }
    if (k == LAP_KEY_PGUP) { pick(sel - page); return true; }
    if (k == LAP_KEY_ENTER) { view = !view && nrows; return true; }
    if (k == LAP_KEY_BACK && view) { view = 0; return true; }
    if (k == LAP_KEY_BACK && map) { act('m'); return true; }
    if (k == LAP_KEY_CHAR && strchr(view ? "bnkpw" : "snwxpm", ch) && ch) { act(ch); return true; }
    return false;
}
static bool touch(int col, int row) {
    moved = true;
    if (row >= H - kr) {
        const int b = dragging ? -1 : lap_ui_key_hit(col, row);
        if (b >= 0 && b < (view ? 4 : 5)) act((view ? "bnkp" : "snwxm")[b]);
        return true;
    }
    if (row == 0) { if (status[0]) status[0] = 0; else view = 0; return true; }
    if (!view && !dragging && row >= list_y && row < list_end) {
        const int i = (row - list_y + scroll) / per_row;
        if (i < nrows) { const bool again = i == sel; pick(i); if (again || !carded) view = 1; }
    }
    /* Every tap on this screen is the app's: one left unused reaches the
       board as UP, ENTER or DOWN by where it fell, and ENTER acts. */
    return true;
}
static void enter(void) {
    opened_at = lap_millis();
    status[0] = 0;
    view = 0; moved = false;
    if (ready) return;                      /* back from the background: it is all here */
    lap_caps(&caps, sizeof(caps));
    hosts = calloc(MAXH, sizeof(host_t));
    order = calloc(MAXH, sizeof(uint32_t));
    roll = calloc(1, sizeof(lap_roll_t));
    if (!hosts || !order || !roll) { lap_log("no memory"); lap_exit(); return; }
    ready = true;
    nhosts = nrows = sel = dialog = scroll = 0;
    sel_ip = self_ip = base = gw_ip = 0;
    slot[0] = 0; job = -1; save_wait = 0; no_card = unsaved = scanning = named = false; stale = true;
    memset(&drag, 0, sizeof(drag));
    memset(&net, 0, sizeof(net));
    target = NULL; target_ip = 0;
    for (int i = 0; i < SCAN_PAR; i++) conn[i].h = -1;
    memset(sweep, 0, sizeof(sweep));
    per_row = 2; kr = 1;
    table_at = opened_at - 2000;
    look_at = opened_at;
    lap_ids_open();
}
static void leave(void) {
    if (dialog > 0) { lap_dialog_cancel(dialog); dialog = 0; }
    for (int i = 0; i < SCAN_PAR; i++) if (conn[i].h >= 0) { lap_tcp_close(conn[i].h); conn[i].h = -1; }
    if (target && target->scanned == 1) target->scanned = 3;
    if (watching()) return;                 /* it goes on looking: keep the session */
    look_stop();
    job = -1; save_wait = 0;
    book_save();
    lap_ids_close();
    free(hosts); free(order); free(roll);
    hosts = NULL; order = NULL; roll = NULL;
    ready = false;
}

LAP_APP(.id = "lan_scan", .name = "LAN SCAN", .sub = "who is new here", .version = "2.0.2",
        .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_CYAN, .flags = LAP_CAP_NETWORK | LAP_CAP_SERVICE,
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
