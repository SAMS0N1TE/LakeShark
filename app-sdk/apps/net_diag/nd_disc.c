/* DISCOVER: what is on this network, by what it says about itself. An mDNS
   browse of twelve common service types, one after another (each a two
   second snapshot of at most eight answers), and an SSDP M-SEARCH for UPnP
   devices, both at once. Answers are grouped by address into devices; each
   gets a kind (router, printer, TV or cast target, speaker, computer, home
   hub) from its services, its TXT records and its UPnP device type, and a
   small picture of that kind. A device lights for a moment when found. */
#include "nd.h"

enum { K_ROUTER, K_PRINTER, K_CAST, K_AUDIO, K_PC, K_HUB, K_OTHER, KINDS };
static const struct { const char *word, *art[2]; uint8_t hue; const char *rule; } kinds[KINDS] = {
    {"GW", {"\\ | /", "[ooo]"}, LAP_YELLOW | LAP_BRIGHT, "ROUTER"},
    {"PRINT", {" |=| ", "[___]"}, LAP_WHITE | LAP_BRIGHT, "PRINTER"},
    {"CAST", {"[~~~]", " /_\\ "}, LAP_MAGENTA | LAP_BRIGHT, "TV AND CAST"},
    {"AUDIO", {"|(o)|", "|(O)|"}, LAP_GREEN | LAP_BRIGHT, "SPEAKER"},
    {"PC", {"|:::|", "/___\\"}, LAP_CYAN | LAP_BRIGHT, "COMPUTER"},
    {"HUB", {" /^\\ ", "|[ ]|"}, LAP_BLUE | LAP_BRIGHT, "HOME HUB"},
    {"OTHER", {" .?. ", "[   ]"}, LAP_WHITE, "OTHER"},
};
#define NTYPES 12
static const struct { const char *type, *tag; uint8_t hue; } types[NTYPES] = {
    {"_http", "web", LAP_WHITE},
    {"_ipp", "ipp", LAP_WHITE | LAP_BRIGHT},
    {"_printer", "lpd", LAP_WHITE | LAP_BRIGHT},
    {"_googlecast", "cast", LAP_MAGENTA | LAP_BRIGHT},
    {"_airplay", "airplay", LAP_MAGENTA | LAP_BRIGHT},
    {"_raop", "raop", LAP_GREEN | LAP_BRIGHT},
    {"_spotify-connect", "spotify", LAP_GREEN | LAP_BRIGHT},
    {"_hap", "homekit", LAP_BLUE | LAP_BRIGHT},
    {"_ssh", "ssh", LAP_CYAN | LAP_BRIGHT},
    {"_smb", "smb", LAP_CYAN | LAP_BRIGHT},
    {"_workstation", "ws", LAP_CYAN},
    {"_matter", "matter", LAP_BLUE | LAP_BRIGHT},
};
#define DEVS 32
typedef struct {
    char ip[16], name[40], model[32], upnp[28], server[48];
    uint16_t svc;                   /* a bit per types[] */
    bool ssdp;
    uint8_t kind;
    uint32_t found_ms;
} nd_dev_t;
static nd_dev_t devs[DEVS];
static int ndev, order[DEVS];
static int mdns_i, mdns_h, ssdp_h, ssdp_sent, ssdp_n;
static uint32_t ssdp_at, scan_t0, scan_ms;
static bool scanning, visited, cut;    /* cut: STOP ended the scan before it finished */
static char ssdp_text[1473];        /* one datagram, the largest lap_udp_recv hands over */

/* ---- devices ------------------------------------------------------------ */
static bool icontains(const char *h, const char *n) {
    const size_t k = strlen(n);
    for (; *h; h++) {
        size_t i = 0;
        while (i < k && h[i] && (h[i] | 32) == (n[i] | 32)) i++;
        if (i == k) return true;
    }
    return false;
}
static void classify(nd_dev_t *d) {
    char t[136];
    snprintf(t, sizeof(t), "%s %s %s", d->name, d->model, d->server);
#define HAS(b) (d->svc & (1u << (b)))
    if (nd_net.gateway[0] && !strcmp(d->ip, nd_net.gateway)) d->kind = K_ROUTER;
    else if (HAS(1) || HAS(2) || icontains(d->upnp, "printer")) d->kind = K_PRINTER;
    else if (HAS(7) || HAS(11) || icontains(t, "hue") || icontains(t, "ipbridge")) d->kind = K_HUB;
    else if (icontains(t, " tv") || icontains(t, "tv ") || icontains(t, "roku") || icontains(t, "chromecast") ||
             icontains(t, "shield") || icontains(t, "appletv") || icontains(d->upnp, "roku")) d->kind = K_CAST;
    else if (icontains(t, "speaker") || icontains(t, "sonos") || icontains(t, "homepod") || icontains(t, "nest mini") ||
             icontains(t, "home mini") || icontains(t, "nest audio") || icontains(t, "echo") ||
             icontains(t, "audioaccessory") || icontains(d->upnp, "zoneplayer")) d->kind = K_AUDIO;
    else if (HAS(3) || HAS(4)) d->kind = K_CAST;
    else if (HAS(5) || HAS(6) || icontains(d->upnp, "mediarenderer")) d->kind = K_AUDIO;
    else if (icontains(d->upnp, "internetgateway") || icontains(d->upnp, "wandevice")) d->kind = K_ROUTER;
    else if (HAS(8) || HAS(9) || HAS(10) || icontains(d->upnp, "mediaserver")) d->kind = K_PC;
    else d->kind = K_OTHER;
#undef HAS
}
static nd_dev_t *dev(const char *ip) {
    if (!ip[0] || !strcmp(ip, nd_net.ip)) return NULL;          /* not this board */
    for (int i = 0; i < ndev; i++) if (!strcmp(devs[i].ip, ip)) return &devs[i];
    if (ndev == DEVS) return NULL;
    nd_dev_t *d = &devs[ndev++];
    memset(d, 0, sizeof(*d));
    snprintf(d->ip, sizeof(d->ip), "%s", ip);
    d->found_ms = nd_now;
    return d;
}
/* key=value out of a TXT record ("k=v;k=v") */
static bool txt_get(const char *txt, const char *key, char *out, size_t cap) {
    const size_t k = strlen(key);
    for (const char *p = txt; *p;) {
        if (!strncmp(p, key, k) && p[k] == '=') {
            p += k + 1;
            size_t n = 0;
            while (p[n] && p[n] != ';' && n + 1 < cap) { out[n] = p[n]; n++; }
            out[n] = 0;
            return n > 0;
        }
        const char *semi = strchr(p, ';');
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}
static void from_mdns(int type, const lap_mdns_service_t *s) {
    nd_dev_t *d = dev(s->ip);
    if (!d) return;
    d->svc |= (uint16_t)(1u << type);
    char v[40];
    if (txt_get(s->txt, "fn", v, sizeof(v))) snprintf(d->name, sizeof(d->name), "%s", v);   /* a cast target's own name */
    if (!d->model[0] && (txt_get(s->txt, "md", v, sizeof(v)) || txt_get(s->txt, "ty", v, sizeof(v)) ||
                         txt_get(s->txt, "model", v, sizeof(v)) || txt_get(s->txt, "am", v, sizeof(v))))
        snprintf(d->model, sizeof(d->model), "%.31s", v);
    if (!d->name[0]) {
        const char *n = s->instance[0] ? s->instance : s->hostname;
        const char *at = strchr(n, '@');                         /* AirPlay audio: MAC@name */
        snprintf(d->name, sizeof(d->name), "%.39s", at ? at + 1 : n);
        char *cut = strstr(d->name, " [");                        /* workstation: name [mac] */
        if (cut) *cut = 0;
        cut = strstr(d->name, ".local");
        if (cut) *cut = 0;
    }
    classify(d);
}
static void header_value(const char *line, const char *key, char *out, size_t cap) {
    const size_t k = strlen(key);
    for (size_t i = 0; i < k; i++) if ((line[i] | 32) != (key[i] | 32)) return;
    line += k;
    while (*line == ' ') line++;
    snprintf(out, cap, "%s", line);
}
static void from_ssdp(const char *ip, char *text) {
    nd_dev_t *d = dev(ip);
    if (!d) return;
    d->ssdp = true;
    for (char *line = text, *end; *line; line = end) {
        end = strchr(line, '\n');
        if (end) *end++ = 0; else end = line + strlen(line);
        char *cr = strchr(line, '\r');
        if (cr) *cr = 0;
        char st[96] = "";
        if (!d->server[0]) header_value(line, "server:", d->server, sizeof(d->server));
        header_value(line, "st:", st, sizeof(st));
        if (!st[0]) header_value(line, "nt:", st, sizeof(st));
        if (!st[0]) continue;
        /* urn:schemas-upnp-org:device:MediaRenderer:1 -> MediaRenderer; a vendor
           search target (roku:ecp) as it is; root device and uuid say nothing */
        const char *dt = strstr(st, ":device:");
        if (dt) {
            dt += 8;
            size_t n = 0;
            while (dt[n] && dt[n] != ':' && n + 1 < sizeof(d->upnp)) n++;
            if (!d->upnp[0] || !icontains(d->upnp, "device")) { memcpy(d->upnp, dt, n); d->upnp[n] = 0; }
        } else if (!d->upnp[0] && strncmp(st, "uuid:", 5) && strcmp(st, "upnp:rootdevice") && !strstr(st, ":service:"))
            snprintf(d->upnp, sizeof(d->upnp), "%.27s", st);
    }
    if (!d->name[0] && d->server[0]) {
        /* the first word of the server line names the box when nothing else does */
        snprintf(d->name, sizeof(d->name), "%.39s", d->server);
    }
    classify(d);
}

/* ---- the scan ----------------------------------------------------------- */
static void ssdp_close(void) {
    if (ssdp_h > 0) { lap_udp_join(ssdp_h, "239.255.255.250", false); lap_udp_close(ssdp_h); }
    ssdp_h = 0;
}
static void stop(void) {
    if (mdns_h > 0) lap_mdns_stop(mdns_h);
    mdns_h = 0;
    ssdp_close();
    if (scanning) scan_ms = nd_now - scan_t0;
    scanning = false;
}
static void start(void) {
    stop();
    if (!nd_net.link_up) { nd_say("Discover: %s", nd_err(LAP_IO_ENETDOWN)); return; }
    mdns_i = (nd_caps.hardware & LAP_HW_MDNS) ? 0 : NTYPES;
    ssdp_sent = ssdp_n = 0;
    ssdp_at = 0;
    lap_socket_address_t any = {.size = sizeof(any), .version = 1};
    ssdp_h = lap_udp_open(&any);
    if (ssdp_h > 0) lap_udp_join(ssdp_h, "239.255.255.250", true);    /* multicast on, TTL 1 */
    else { nd_say("SSDP: %s", nd_err(ssdp_h)); ssdp_h = 0; }
    scan_t0 = nd_now;
    scanning = true;
    cut = false;
}
void nd_disc_enter(void) {
    ndev = 0;
    mdns_h = ssdp_h = 0;
    mdns_i = NTYPES;
    scanning = visited = false;
    scan_ms = 0;
}
void nd_disc_leave(void) { stop(); }
void nd_disc_toggle(void) {
    if (!scanning) { start(); return; }
    stop();
    cut = true;
    nd_say("Discover stopped: SCAN asks again");
}
void nd_disc_clear(void) { stop(); ndev = 0; }
bool nd_disc_running(void) { return scanning; }
int nd_disc_count(void) { return ndev; }
void nd_disc_poll(void) {
    if (!scanning) return;
    if (mdns_i < NTYPES) {
        if (!mdns_h) {
            mdns_h = lap_mdns_browse(types[mdns_i].type, "_tcp");
            if (mdns_h < 0) { nd_say("mDNS: %s", nd_err(mdns_h)); mdns_h = 0; mdns_i = NTYPES; }
        } else {
            lap_mdns_service_t s = {.size = sizeof(s), .version = 1};
            int e;
            while ((e = lap_mdns_next(mdns_h, &s)) == 1) from_mdns(mdns_i, &s);
            if (e != LAP_IO_EAGAIN) { lap_mdns_stop(mdns_h); mdns_h = 0; mdns_i++; }
        }
    }
    if (ssdp_h > 0) {
        /* one M-SEARCH, said twice a second apart in case one is lost; answers for five seconds */
        if (ssdp_sent < 2 && nd_now - ssdp_at >= 1000) {
            static const char msearch[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                                          "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ssdp:all\r\n\r\n";
            lap_socket_address_t to = {.size = sizeof(to), .version = 1, .port = 1900};
            snprintf(to.ip, sizeof(to.ip), "239.255.255.250");
            if (lap_udp_send(ssdp_h, &to, msearch, sizeof(msearch) - 1) > 0) ssdp_sent++;
            ssdp_at = nd_now;
        }
        lap_socket_address_t from = {.size = sizeof(from), .version = 1};
        int n;
        while ((n = lap_udp_recv(ssdp_h, &from, ssdp_text, sizeof(ssdp_text) - 1)) > 0) {
            ssdp_text[n] = 0;
            ssdp_n++;
            from_ssdp(from.ip, ssdp_text);
        }
        if (n == LAP_IO_ELIMIT) ssdp_close();          /* an oversized datagram would block the queue */
        if (ssdp_sent >= 2 && nd_now - ssdp_at > 4000) ssdp_close();
    }
    if (mdns_i >= NTYPES && ssdp_h <= 0) { stop(); nd_say("Found %d device%s", ndev, ndev == 1 ? "" : "s"); }
}

/* ---- drawing ------------------------------------------------------------ */
static void sort(void) {
    for (int i = 0; i < ndev; i++) order[i] = i;
    for (int i = 1; i < ndev; i++) {
        const int v = order[i];
        uint32_t a;
        nd_parse_ip(devs[v].ip, &a);
        int j = i - 1;
        for (; j >= 0; j--) {
            const nd_dev_t *o = &devs[order[j]];
            uint32_t b;
            nd_parse_ip(o->ip, &b);
            if (o->kind < devs[v].kind || (o->kind == devs[v].kind && b <= a)) break;
            order[j + 1] = order[j];
        }
        order[j + 1] = v;
    }
}
/* The census: every kind's picture with how many there are; lit when any. */
static int census(int y) {
    int count[KINDS] = {0};
    for (int i = 0; i < ndev; i++) count[devs[i].kind]++;
    const int A = nd_W - X0 * 2, step = A / KINDS, x0 = X0 + (A - step * KINDS) / 2;
    for (int k = 0; k < KINDS; k++) {
        const int cx = x0 + k * step + (step - 5) / 2;
        const uint8_t on = nd_hue(kinds[k].hue), at = count[k] ? on : LAP_UI_FAINT;
        nd_put(cx, y, 5, at, "%s", kinds[k].art[0]);
        nd_put(cx, y + 1, 5, at, "%s", kinds[k].art[1]);
        char t[12];
        snprintf(t, sizeof(t), "%s", kinds[k].word);
        nd_centre(x0 + k * step, x0 + (k + 1) * step - 1, y + 2, count[k] ? LAP_UI_DIM : LAP_UI_FAINT, t);
        snprintf(t, sizeof(t), "%d", count[k]);
        nd_centre(x0 + k * step, x0 + (k + 1) * step - 1, y + 3, count[k] ? on : LAP_UI_FAINT, t);
    }
    return y + 4;
}
static void device(int x, int y, int w, const nd_dev_t *d) {
    const bool fresh = nd_now - d->found_ms < 1500;
    const uint8_t kh = nd_hue(kinds[d->kind].hue);
    nd_put(x, y, 5, kh, "%s", kinds[d->kind].art[0]);
    nd_put(x, y + 1, 5, kh, "%s", kinds[d->kind].art[1]);
    const int tx = x + 6, tw = w - 6, il = (int)strlen(d->ip);
    nd_put(tx, y, tw - il - 1, fresh ? nd_hue(LAP_GREEN | LAP_BRIGHT) : LAP_UI_TEXT, "%s%s", fresh ? "+ " : "",
           d->name[0] ? d->name : d->ip);
    nd_put(x + w - il, y, il, LAP_UI_DIM, "%s", d->ip);
    /* the second line: service tags in their colours, then what the box says it is */
    int cx = tx;
    for (int t = 0; t < NTYPES && cx < x + w; t++)
        if (d->svc & (1u << t)) {
            nd_put(cx, y + 1, x + w - cx, nd_hue(types[t].hue), "%s", types[t].tag);
            cx += (int)strlen(types[t].tag) + 1;
        }
    if (d->ssdp && cx < x + w) { nd_put(cx, y + 1, x + w - cx, nd_hue(LAP_YELLOW), "upnp"); cx += 5; }
    const char *about = d->model[0] ? d->model : d->upnp[0] ? d->upnp : d->server;
    if (about[0] && cx + 4 < x + w) nd_put(cx, y + 1, x + w - cx, LAP_UI_DIM, ": %s", about);
}
/* ---- the room ------------------------------------------------------------- */
/* Larger pictures, 7 x 4, for the room. */
static const char *const big[KINDS][4] = {
    {" \\ | / ", ".-----.", "|o o o|", "'-----'"},
    {" .---. ", ".|===|.", "|_____|", " |___| "},
    {".-----.", "|~~~~~|", "|_____|", "  /_\\  "},
    {" .---. ", " |(o)| ", " |(O)| ", " '---' "},
    {".-----.", "|:::::|", "'-----'", "/_____\\"},
    {"  /^\\  ", " /   \\ ", "| [=] |", "'-----'"},
    {" .---. ", " | ? | ", " |   | ", " '---' "},
};
static void art(int x, int y, int k, uint8_t a) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 7; c++)
            if (big[k][r][c] != ' ') nd_cell(x + c, y + r, big[k][r][c], a);
}
static const char *octet(const char *ip) { const char *d = strrchr(ip, '.'); return d ? d : ip; }
#define FRESH_MS 1200
/* The network as a room: the router at the top, a cable down the middle,
   each device on its own drop in the order it answered, empty ports dotted.
   A device that has just answered is bright, and its answer runs up its
   cable to the router for a second. Fills `rows` when it can. */
static int room(int y, int rows) {
    const int A = nd_W - X0 * 2, xi = X0 + 1, wi = A - 2, sc = xi + wi / 2;
    const int half = (wi - 4) / 20 > 0 ? (wi - 4) / 20 : 1, per = half * 2;
    /* who goes where: the router up top, the rest by arrival */
    int router = -1, slot[DEVS], ns = 0;
    for (int i = 0; i < ndev; i++) {
        if (router < 0 && devs[i].kind == K_ROUTER && nd_net.gateway[0] && !strcmp(devs[i].ip, nd_net.gateway)) router = i;
        else slot[ns++] = i;
    }
    int R = (ns + per - 1) / per, fit = (rows - 8) / 8;
    if (fit > R) R = fit;
    if (R < 1) R = 1;
    if (R > 3) R = 3;
    int spine = rows - 8 - 8 * R + 1;
    spine = spine < 1 ? 1 : spine > 3 ? 3 : spine;
    const int H = 8 + 8 * R + spine - 1;
    /* the walls */
    const uint8_t wall = nd_hue(LAP_BLUE);
    for (int c = 0; c < A; c++) { nd_cell(X0 + c, y, '-', wall); nd_cell(X0 + c, y + H - 1, '-', wall); }
    nd_cell(X0, y, '.', wall); nd_cell(X0 + A - 1, y, '.', wall);
    nd_cell(X0, y + H - 1, '\'', wall); nd_cell(X0 + A - 1, y + H - 1, '\'', wall);
    for (int r = 1; r < H - 1; r++) { nd_cell(X0, y + r, '|', wall); nd_cell(X0 + A - 1, y + r, '|', wall); }
    char t[40];
    uint32_t a = 0;
    if (nd_parse_ip(nd_net.ip, &a)) snprintf(t, sizeof(t), " LAN %u.%u.%u.x ", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255), (unsigned)(a >> 8 & 255));
    else snprintf(t, sizeof(t), " LAN ");
    nd_put(X0 + 3, y, A - 6, nd_hue(LAP_BLUE | LAP_BRIGHT), "%s", t);
    /* the router, lit when it answered; the board beside it */
    const int ry = y + 1;
    const nd_dev_t *gw = router >= 0 ? &devs[router] : NULL;
    const bool gfresh = gw && nd_now - gw->found_ms < FRESH_MS;
    art(sc - 3, ry, K_ROUTER, gw ? nd_hue(gfresh ? LAP_GREEN | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT) : LAP_UI_FAINT);
    snprintf(t, sizeof(t), "ROUTER %s", nd_net.gateway[0] ? octet(nd_net.gateway) : "?");
    nd_centre(sc - 8, sc + 8, ry + 4, gw ? nd_hue(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_DIM, t);
    if (wi >= 40) {
        const int bx = sc - 17;
        nd_put(bx, ry + 1, 4, nd_hue(LAP_CYAN | LAP_BRIGHT), "[LS]");
        for (int c = bx + 4; c < sc - 4; c++) nd_cell(c, ry + 1, '-', nd_hue(LAP_CYAN));
        nd_put(bx, ry + 2, 9, LAP_UI_DIM, "you %s", octet(nd_net.ip));
    }
    /* the spine down the middle */
    const int sy0 = ry + 5;
    int row_y[3];
    for (int k = 0; k < R; k++) row_y[k] = sy0 + spine + k * 8;
    for (int r = sy0; r < row_y[R - 1]; r++) nd_cell(sc, r, '|', LAP_UI_DIM);
    /* each row of ports: a bus, a drop to each, the device or a dotted port */
    for (int k = 0; k < R; k++) {
        const int by = row_y[k];
        const int x0 = sc - 1 - 10 * half + 4, x1 = sc + 3 + 10 * (half - 1) + 4;
        for (int c = x0; c <= x1; c++) nd_cell(c, by, '-', LAP_UI_DIM);
        nd_cell(sc, by, '+', LAP_UI_DIM);
        for (int j = 0; j < per; j++) {
            const int bx = j < half ? sc - 1 - 10 * (half - j) : sc + 3 + 10 * (j - half), cx = bx + 4, s = k * per + j;
            const nd_dev_t *d = s < ns && !(k == R - 1 && j == per - 1 && ns > R * per) ? &devs[slot[s]] : NULL;
            if (!d) {
                nd_cell(cx, by, '+', LAP_UI_FAINT);
                nd_cell(cx, by + 1, ':', LAP_UI_FAINT);
                nd_put(bx + 1, by + 2, 7, LAP_UI_FAINT, ". . . ");
                nd_put(bx + 1, by + 4, 7, LAP_UI_FAINT, ".  .  .");
                if (k == R - 1 && j == per - 1 && ns > R * per) {
                    snprintf(t, sizeof(t), "+%d", ns - (R * per - 1));
                    nd_centre(bx, bx + 8, by + 3, nd_hue(LAP_WHITE | LAP_BRIGHT), t);
                    nd_centre(bx, bx + 8, by + 4, LAP_UI_DIM, "more");
                }
                continue;
            }
            const bool fresh = nd_now - d->found_ms < FRESH_MS;
            const uint8_t kh = nd_hue(fresh ? LAP_GREEN | LAP_BRIGHT : kinds[d->kind].hue);
            nd_cell(cx, by, '+', kh);
            nd_cell(cx, by + 1, '|', nd_hue(kinds[d->kind].hue & 7));
            art(bx + 1, by + 2, d->kind, kh);
            nd_put(bx, by + 6, 9, fresh ? kh : LAP_UI_TEXT, "%.9s", d->name[0] ? d->name : kinds[d->kind].word);
            nd_put(bx, by + 7, 9, LAP_UI_DIM, "%s", octet(d->ip));
            if (fresh) {
                /* its answer on the way up: the drop, along the bus, up the spine */
                const int drop = 1, run = cx > sc ? cx - sc : sc - cx, up = by - sy0;
                const int L = drop + run + up, p = (int)((nd_now - d->found_ms) * (uint32_t)L / FRESH_MS);
                int px = cx, py = by + 1;
                if (p < drop) py = by + 1 - p;
                else if (p < drop + run) { py = by; px = cx + (cx > sc ? -(p - drop) : p - drop); }
                else { px = sc; py = by - (p - drop - run); }
                nd_cell(px, py, 'o', nd_hue(LAP_GREEN | LAP_BRIGHT));
            }
        }
    }
    return H;
}
int nd_disc_draw(int y) {
    if (!visited) { visited = true; if (!scanning && !ndev) start(); }   /* local only: the first visit looks */
    const int bottom = y + (nd_clip1 - nd_clip0);
    const int A = nd_W - X0 * 2;
    y = census(y) + 1;
    /* progress: the mDNS types on the board's meter, then SSDP */
    nd_put(X0, y, 5, nd_hue(LAP_CYAN | LAP_BRIGHT), "mDNS");
    if (!(nd_caps.hardware & LAP_HW_MDNS)) nd_put(X0 + 6, y, A - 6, LAP_UI_DIM, "not on this firmware");
    else {
        const int mw = A - 6 - 22;
        if (nd_vis(y)) lap_ui_meter(X0 + 6, y, mw, (float)mdns_i / NTYPES, mdns_i < NTYPES && scanning ? LAP_CYAN | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT);
        nd_put(X0 + 7 + mw, y, 6, LAP_UI_DIM, "%2d/%d", mdns_i, NTYPES);
        if (scanning && mdns_i < NTYPES) nd_put(X0 + 13 + mw, y, A - 13 - mw, nd_hue(types[mdns_i].hue), "%s", types[mdns_i].type);
    }
    y++;
    nd_put(X0, y, 5, nd_hue(LAP_YELLOW | LAP_BRIGHT), "SSDP");
    if (ssdp_h > 0) nd_put(X0 + 6, y, A - 6, nd_hue(LAP_YELLOW), "%d answer%s, listening %us", ssdp_n, ssdp_n == 1 ? "" : "s",
                           (unsigned)(nd_now - ssdp_at < 5000 ? (5000 - (nd_now - ssdp_at)) / 1000 : 0));
    else nd_put(X0 + 6, y, A - 6, ssdp_n ? LAP_UI_DIM : LAP_UI_DIM, "%d answer%s to M-SEARCH", ssdp_n, ssdp_n == 1 ? "" : "s");
    y++;
    if (scanning) nd_put(X0, y, A, LAP_UI_DIM, "Listening %us: %d device%s so far", (unsigned)((nd_now - scan_t0) / 1000), ndev, ndev == 1 ? "" : "s");
    else if (scan_ms && cut) nd_put(X0, y, A, LAP_UI_DIM, "Stopped after %u s: %d device%s", (unsigned)(scan_ms / 1000), ndev, ndev == 1 ? "" : "s");
    else if (scan_ms) nd_put(X0, y, A, LAP_UI_DIM, "%d device%s answered in %u s", ndev, ndev == 1 ? "" : "s", (unsigned)(scan_ms / 1000));
    else nd_put(X0, y, A, LAP_UI_DIM, "SCAN asks the network what is on it");
    y += 2;
    sort();
    if (!ndev && !scanning && scan_ms) nd_put(X0, y++, A, LAP_UI_DIM, "Nothing answered mDNS or SSDP.");
    const int cols = nd_desk ? 2 : 1, cw = cols == 2 ? (A - 2) / 2 : A;
    /* the room, as tall as the space the list leaves */
    int list = 0, kk = -1;
    for (int i = 0; i < ndev; i++) {
        if (cols == 1 && devs[order[i]].kind != kk) { kk = devs[order[i]].kind; list++; }
        if (i % cols == cols - 1 || i == ndev - 1) list += 3;
    }
    y += room(y, bottom - y - list - 1) + 1;
    int k = -1;
    for (int i = 0; i < ndev; i++) {
        const nd_dev_t *d = &devs[order[i]];
        if (cols == 1 && d->kind != k) {            /* a rule at each kind on the handheld */
            k = d->kind;
            nd_rule(y++, kinds[k].rule, kinds[k].hue);
        }
        const int c = cols == 2 ? i % 2 : 0;
        device(X0 + c * (cw + 2), y, cw, d);
        if (c == cols - 1 || i == ndev - 1) y += 3;
    }
    return y;
}
