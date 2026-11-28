/* WHO AM I: how the internet sees this board, and how right its clock is.
   Only on LOOKUP, never by itself: one HTTPS GET to ipinfo.io/json (the
   public address, its owner and the city it is registered to; ipinfo.io sees
   the request, and the screen says so) and an NTP query to pool.ntp.org over
   UDP 123. The board's clock reads in whole seconds, so the second's edge is
   caught between frames and the offset is good to about half a frame. */
#include "nd.h"
#include "nd_world.h"

enum { W_IDLE, W_BUSY, W_DONE, W_FAIL };
/* the lookup */
static int http_h, http_state, http_code, http_err, body_n;
static uint32_t http_t0, http_ms;
static char body[4096];
static lap_http_request_t req;
static char f_ip[48], f_host[64], f_city[40], f_region[40], f_country[8], f_loc[32], f_org[64], f_tz[40];
/* the clock */
static int ntp_state, ntp_err, ntp_dns, ntp_udp, stratum;
static char ntp_ip[16], refid[8];
static uint32_t ntp_t1, ntp_ms;
static uint32_t ntp_t0;      /* when the socket opened: sending gives up 2 s after */
static int32_t offset_ms, delay_ms;
static uint8_t npkt[64];
/* the board clock's second edge */
static int64_t last_unix, edge_unix;
static uint32_t edge_ms, prev_ms, gap_ms;
static bool have_edge;

void nd_who_enter(void) {
    http_h = ntp_dns = ntp_udp = 0;
    http_state = ntp_state = W_IDLE;
    last_unix = 0; have_edge = false; prev_ms = 0; gap_ms = 50;
    f_ip[0] = 0;
}
static void ntp_close(void) {
    if (ntp_udp > 0) lap_udp_close(ntp_udp);
    ntp_udp = ntp_dns = 0;
}
void nd_who_leave(void) {
    if (http_h > 0) lap_http_close(http_h);
    http_h = 0;
    ntp_close();
}
bool nd_who_busy(void) { return http_state == W_BUSY || ntp_state == W_BUSY; }

/* board time in Unix ms at lap_millis() m: the last second edge plus what
   has passed since; the edge is placed midway between the frames around it */
static int64_t board_ms(uint32_t m) { return edge_unix * 1000 + (int32_t)(m - edge_ms); }

/* ---- ipinfo -------------------------------------------------------------- */
static void jget(const char *key, char *out, size_t cap) {
    char pat[24];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    out[0] = 0;
    const char *p = strstr(body, pat);
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    size_t n = 0;
    if (*p != '"') {                /* a bare value: true, a number */
        while (*p && *p != ',' && *p != '}' && *p != '\n' && n + 1 < cap) out[n++] = *p++;
        out[n] = 0;
        return;
    }
    for (p++; *p && *p != '"' && n + 1 < cap; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u') { out[n++] = '?'; for (int k = 0; k < 4 && p[1]; k++) p++; continue; }
            out[n++] = *p == 'n' ? ' ' : *p;
            continue;
        }
        out[n++] = *p;
    }
    out[n] = 0;
}
static void http_poll(void) {
    if (http_state != W_BUSY || http_h <= 0) return;
    lap_http_status_t st = {.size = sizeof(st), .version = 1};
    if (!lap_http_status(http_h, &st) && st.status_code) http_code = st.status_code;
    for (;;) {
        char sink[256];
        const bool full = body_n >= (int)sizeof(body) - 1;
        const int n = full ? lap_http_read(http_h, sink, sizeof(sink)) : lap_http_read(http_h, body + body_n, sizeof(body) - 1 - (size_t)body_n);
        if (n > 0) { if (!full) body_n += n; continue; }
        if (n == LAP_IO_EAGAIN) return;
        http_ms = lap_millis() - http_t0;
        lap_http_close(http_h);
        http_h = 0;
        body[body_n] = 0;
        if (n < 0) { http_err = n; http_state = W_FAIL; return; }
        if (http_code != 200) { http_err = 0; http_state = W_FAIL; return; }
        jget("ip", f_ip, sizeof(f_ip));
        jget("hostname", f_host, sizeof(f_host));
        jget("city", f_city, sizeof(f_city));
        jget("region", f_region, sizeof(f_region));
        jget("country", f_country, sizeof(f_country));
        jget("loc", f_loc, sizeof(f_loc));
        jget("org", f_org, sizeof(f_org));
        jget("timezone", f_tz, sizeof(f_tz));
        http_state = f_ip[0] ? W_DONE : W_FAIL;
        return;
    }
}

/* ---- NTP ----------------------------------------------------------------- */
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int64_t ntp_unix_ms(const uint8_t *p) {
    return ((int64_t)be32(p) - 2208988800LL) * 1000 + (int64_t)(((uint64_t)be32(p + 4) * 1000u) >> 32);
}
static void ntp_fail(int e) { ntp_err = e; ntp_state = W_FAIL; ntp_close(); }
static void ntp_poll(void) {
    if (ntp_state != W_BUSY) return;
    if (ntp_dns > 0) {
        const int r = lap_dns_result(ntp_dns, ntp_ip);
        if (r == LAP_IO_EAGAIN) return;
        ntp_dns = 0;
        if (r) { ntp_fail(r); return; }
        lap_socket_address_t any = {.size = sizeof(any), .version = 1};
        ntp_udp = lap_udp_open(&any);
        if (ntp_udp < 0) { const int e = ntp_udp; ntp_udp = 0; ntp_fail(e); return; }
        ntp_t1 = 0;                 /* sent below, once the socket takes it */
        ntp_t0 = lap_millis();
    }
    if (ntp_udp <= 0) return;
    if (!ntp_t1) {
        /* busy or full is tried again next frame: a send in the frame the
           socket opened came back busy on the board */
        memset(npkt, 0, 48);
        npkt[0] = 0x23;             /* leap 0, version 4, client */
        lap_socket_address_t to = {.size = sizeof(to), .version = 1, .port = 123};
        snprintf(to.ip, sizeof(to.ip), "%s", ntp_ip);
        const uint32_t t = lap_millis();
        const int s = lap_udp_send(ntp_udp, &to, npkt, 48);
        if (s == 48) { ntp_t1 = t | 1; return; }
        if ((s != LAP_IO_EBUSY && s != LAP_IO_EAGAIN) || t - ntp_t0 > 2000) ntp_fail(s < 0 ? s : LAP_IO_EIO);
        return;
    }
    lap_socket_address_t from = {.size = sizeof(from), .version = 1};
    const int n = lap_udp_recv(ntp_udp, &from, npkt, sizeof(npkt));
    const uint32_t t4 = lap_millis();
    if (n == LAP_IO_EAGAIN || n == 0) {
        if (t4 - ntp_t1 > 3000) ntp_fail(LAP_IO_ETIMEOUT);
        return;
    }
    if (n < 48 || (npkt[0] & 7) != 4 || !npkt[1]) { ntp_fail(n < 0 ? n : LAP_IO_EIO); return; }
    stratum = npkt[1];
    if (stratum == 1) { memcpy(refid, npkt + 12, 4); refid[4] = 0; }
    else snprintf(refid, sizeof(refid), "%u.%u", npkt[12], npkt[13]);
    const int64_t T2 = ntp_unix_ms(npkt + 32), T3 = ntp_unix_ms(npkt + 40);
    const int32_t rt = (int32_t)(t4 - ntp_t1);
    delay_ms = rt - (int32_t)(T3 - T2);
    if (!have_edge) { ntp_fail(LAP_IO_ENOTSUP); return; }
    const int64_t T1 = board_ms(ntp_t1), T4 = T1 + rt;
    offset_ms = (int32_t)(((T2 - T1) + (T3 - T4)) / 2);
    ntp_ms = rt;
    ntp_state = W_DONE;
    ntp_close();
}

void nd_who_poll(void) {
    /* the board clock's second edge, every frame */
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    const uint32_t m = lap_millis();
    if (prev_ms) { const uint32_t g = m - prev_ms; gap_ms = (gap_ms * 7 + g) / 8; }
    if (t.unix != last_unix) {
        if (last_unix) { edge_unix = t.unix; edge_ms = prev_ms ? prev_ms + (m - prev_ms) / 2 : m; have_edge = true; }
        last_unix = t.unix;
    }
    prev_ms = m;
    http_poll();
    ntp_poll();
}
void nd_who_ntp(void) {
    if (ntp_state == W_BUSY) return;
    if (!nd_net.link_up) { nd_say("NTP: %s", nd_err(LAP_IO_ENETDOWN)); return; }
    ntp_close();
    ntp_dns = lap_dns_resolve("pool.ntp.org", 4000);
    if (ntp_dns <= 0) { const int e = ntp_dns; ntp_dns = 0; ntp_fail(e ? e : LAP_IO_EIO); return; }
    ntp_state = W_BUSY;
    ntp_err = 0;
}
void nd_who_lookup(void) {
    if (!nd_net.link_up) { nd_say("Lookup: %s", nd_err(LAP_IO_ENETDOWN)); return; }
    if (http_state != W_BUSY) {
        memset(&req, 0, sizeof(req));
        req.size = sizeof(req); req.version = 1;
        req.method = LAP_HTTP_GET;
        req.timeout_ms = 10000;
        req.response_limit = sizeof(body) - 1;
        snprintf(req.url, sizeof(req.url), "https://ipinfo.io/json");
        snprintf(req.headers, sizeof(req.headers), "Accept: application/json\r\n");
        body_n = 0; http_code = 0; http_err = 0;
        http_t0 = lap_millis();
        http_h = lap_http_open(&req);
        if (http_h > 0) http_state = W_BUSY;
        else { http_err = http_h; http_h = 0; http_state = W_FAIL; }
    }
    nd_who_ntp();
}

/* ---- drawing ------------------------------------------------------------- */
/* A globe, blue sea and green land, with the pin where ipinfo puts the city. */
static void globe(int x, int y) {
    static const char *const g[5] = {"  .-'''-.  ", " / .--.  \\ ", "|  '. \\   |", " \\   '-' / ", "  '-...-'  "};
    for (int r = 0; r < 5; r++)
        for (int c = 0; g[r][c]; c++) {
            const char ch = g[r][c];
            if (ch == ' ') continue;
            const bool rim = r == 0 || r == 4 || c <= 1 || c >= 9;
            nd_cell(x + c, y + r, ch, nd_hue(rim ? LAP_BLUE | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT));
        }
    float lat, lon;
    if (http_state == W_DONE && f_loc[0]) {
        lat = strtof(f_loc, NULL);
        const char *comma = strchr(f_loc, ',');
        lon = comma ? strtof(comma + 1, NULL) : 0;
        int px = x + 5 + (int)(lon / 180.0f * 4.5f), py = y + 2 - (int)(lat / 90.0f * 2.0f);
        nd_cell(px, py, '@', nd_hue(LAP_RED | LAP_BRIGHT));
    } else nd_cell(x + 5, y + 2, '?', nd_hue(http_state == W_BUSY ? LAP_YELLOW | LAP_BRIGHT : LAP_WHITE));
}
static bool private_ip(const char *s) {
    uint32_t a;
    if (!nd_parse_ip(s, &a)) return false;
    return (a >> 24) == 10 || (a >> 20) == (172u << 4 | 1) || (a >> 16) == (192u << 8 | 168) || (a >> 22) == (100u << 2 | 1);
}
/* ---- the map ------------------------------------------------------------- */
static bool parse_loc(const char *s, float *lat, float *lon) {
    if (!s[0]) return false;
    char *end;
    *lat = strtof(s, &end);
    if (end == s || *end != ',') return false;
    const char *b = end + 1;
    *lon = strtof(b, &end);
    return end != b && *lat >= -90 && *lat <= 90 && *lon >= -180 && *lon <= 180;
}
/* a place's dot on the map, two across and four down a cell */
static bool map_dot(float lat, float lon, int *dx, int *dy) {
    *dx = (int)((lon + 180.0f) / 360.0f * (WORLD_COLS * 2));
    *dy = (int)((WORLD_LAT_TOP - lat) / (WORLD_LAT_TOP - WORLD_LAT_BOT) * (WORLD_ROWS * 4));
    if (*dx >= WORLD_COLS * 2) *dx -= WORLD_COLS * 2;
    return *dx >= 0 && *dy >= 0 && *dy < WORLD_ROWS * 4;
}
static float rad(float d) { return d * 0.017453293f; }
static float km_between(float la1, float lo1, float la2, float lo2) {
    const float a = sinf(rad(la2 - la1) / 2), b = sinf(rad(lo2 - lo1) / 2);
    const float h = a * a + cosf(rad(la1)) * cosf(rad(la2)) * b * b;
    return 2 * 6371.0f * asinf(sqrtf(h > 1 ? 1 : h));
}
/* The land in braille, the graticule faint, a pin where ipinfo puts the
   network and, with a GPS fix, this board's own place joined to it by the
   great circle between them, dotted. Static: it moves only when an answer
   or a fix does. Returns the rows used. */
static int world_map(int y) {
    static uint8_t path[WORLD_ROWS][WORLD_COLS];
    const int A = nd_W - X0 * 2, mx = X0 + (A - WORLD_COLS) / 2;
    float ilat = 0, ilon = 0;
    const bool pin = http_state == W_DONE && parse_loc(f_loc, &ilat, &ilon);
    lap_gps_t g;
    memset(&g, 0, sizeof(g));
    const bool home = lap_gps(&g) && g.fix;
    memset(path, 0, sizeof(path));
    if (pin && home) {
        /* the great circle, a point every two dots or so */
        const float a1 = rad((float)g.lat), o1 = rad((float)g.lon), a2 = rad(ilat), o2 = rad(ilon);
        const float p[3] = {cosf(a1) * cosf(o1), cosf(a1) * sinf(o1), sinf(a1)};
        const float q[3] = {cosf(a2) * cosf(o2), cosf(a2) * sinf(o2), sinf(a2)};
        float d = acosf(fmaxf(-1.0f, fminf(1.0f, p[0] * q[0] + p[1] * q[1] + p[2] * q[2])));
        int n = (int)(d * 57.29578f / 6.0f);
        if (n > 90) n = 90;
        for (int i = 1; i < n && d > 0.001f; i++) {
            const float t = (float)i / (float)n, s = sinf(d);
            const float ka = sinf((1 - t) * d) / s, kb = sinf(t * d) / s;
            const float x = ka * p[0] + kb * q[0], yy = ka * p[1] + kb * q[1], z = ka * p[2] + kb * q[2];
            int dx, dy;
            if (map_dot(atan2f(z, sqrtf(x * x + yy * yy)) * 57.29578f, atan2f(yy, x) * 57.29578f, &dx, &dy)) {
                static const uint8_t bit[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};
                path[dy / 4][dx / 2] |= bit[dx & 1][dy & 3];
                if ((dy & 3) < 3) path[dy / 4][dx / 2] |= bit[dx & 1][(dy & 3) + 1];   /* a short dash, not a speck */
            }
        }
    }
    /* the rows of the 60, 30, 0 and -30 degree parallels; the equator dashed */
    int par[4], ex, ey, eq = -1;
    for (int k = 0; k < 4; k++) par[k] = map_dot(60.0f - 30.0f * (float)k, 0, &ex, &ey) ? ey / 4 : -1;
    eq = par[2];
    for (int r = 0; r < WORLD_ROWS; r++) {
        if (!nd_vis(y + r)) continue;
        const bool on = r == par[0] || r == par[1] || r == par[2] || r == par[3];
        for (int c = 0; c < WORLD_COLS; c++) {
            const uint8_t land = world[r][c];
            if (path[r][c]) nd_cell(mx + c, y + r, LAP_BRAILLE(path[r][c]), nd_hue(LAP_YELLOW | LAP_BRIGHT));
            else if (land) nd_cell(mx + c, y + r, LAP_BRAILLE(land), nd_hue(LAP_GREEN));
            else if (on && c % 8 == 0) nd_cell(mx + c, y + r, '+', nd_hue(LAP_BLUE));            /* every 30 degrees */
            else if (r == eq && c % 2 == 0) nd_cell(mx + c, y + r, '-', nd_hue(LAP_BLUE));
        }
    }
    int dx, dy;
    if (home && map_dot((float)g.lat, (float)g.lon, &dx, &dy)) nd_cell(mx + dx / 2, y + dy / 4, '*', nd_hue(LAP_CYAN | LAP_BRIGHT));
    if (pin && map_dot(ilat, ilon, &dx, &dy)) nd_cell(mx + dx / 2, y + dy / 4, '@', nd_hue(LAP_RED | LAP_BRIGHT));
    y += WORLD_ROWS;
    /* the key under it */
    if (pin) {
        nd_put(X0, y, 2, nd_hue(LAP_RED | LAP_BRIGHT), "@");
        nd_put(X0 + 2, y, A - 2, LAP_UI_DIM, "ipinfo: %.24s %.6s", f_city[0] ? f_city : f_loc, f_country);
    } else nd_put(X0, y, A, LAP_UI_DIM, http_state == W_BUSY ? "asking where the network is" : "LOOKUP pins where ipinfo places the network");
    y++;
    if (home) {
        nd_put(X0, y, 2, nd_hue(LAP_CYAN | LAP_BRIGHT), "*");
        if (pin) {
            const float km = km_between((float)g.lat, (float)g.lon, ilat, ilon);
            nd_put(X0 + 2, y, A - 2, LAP_UI_DIM, "this board by GPS,");
            nd_put(X0 + 21, y, A - 21, nd_hue(km < 50 ? LAP_GREEN | LAP_BRIGHT : km < 500 ? LAP_YELLOW | LAP_BRIGHT : LAP_MAGENTA | LAP_BRIGHT),
                   km < 10 ? "the same place" : "%.0f km apart", (double)km);
        } else nd_put(X0 + 2, y, A - 2, LAP_UI_DIM, "this board by GPS");
    } else nd_put(X0, y, A, LAP_UI_FAINT, "* marks this board when the GPS has a fix");
    return WORLD_ROWS + 2;
}

/* ---- the dials ----------------------------------------------------------- */
/* a hand from the centre: angle in degrees clockwise from twelve, length 0..1 */
static void hand(int cx, int cy, float deg, float len, uint8_t hue) {
    static const char glyph[8] = {'|', '/', '-', '\\', '|', '/', '-', '\\'};
    float a = fmodf(deg, 360.0f);
    if (a < 0) a += 360.0f;
    const char ch = glyph[(int)((a + 22.5f) / 45.0f) & 7];
    const float s = sinf(rad(a)), c = cosf(rad(a));
    for (int k = 1; k <= 12; k++) {
        const float t = len * (float)k / 12.0f;
        nd_cell(cx + (int)roundf(s * t * 7.0f), cy - (int)roundf(c * t * 4.0f), ch, hue);
    }
}
/* a ring of dots 15 wide and 9 high, the marks given at the quarters */
static void ring(int cx, int cy, const char *const marks[4], uint8_t dots, uint8_t mark) {
    for (int k = 0; k < 40; k++) {
        const float a = rad((float)k * 9.0f);
        nd_cell(cx + (int)roundf(sinf(a) * 7.0f), cy - (int)roundf(cosf(a) * 4.0f), k % 10 ? '.' : ':', dots);
    }
    nd_put(cx - (int)strlen(marks[0]) / 2, cy - 4, 4, mark, "%s", marks[0]);
    nd_put(cx + 7, cy, 3, mark, "%s", marks[1]);
    nd_put(cx - (int)strlen(marks[2]) / 2, cy + 4, 4, mark, "%s", marks[2]);
    nd_put(cx - 7, cy, 3, mark, "%s", marks[3]);
}
/* Two faces: the board's own clock, its hands on its real time, and one
   second round, with the pool's second edge at twelve and the board's where
   NTP measured it, the gap between them shaded. Returns the rows used. */
static int dials(int y) {
    const int A = nd_W - X0 * 2, gap = 6, x0 = X0 + (A - 30 - gap) / 2;
    const int lx = x0 + 7, rx = x0 + 15 + gap + 7, cy = y + 4;
    /* the board's clock */
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    static const char *const hours[4] = {"12", "3", "6", "9"};
    ring(lx, cy, hours, nd_hue(LAP_BLUE | LAP_BRIGHT), LAP_UI_DIM);
    if (t.unix) {
        hand(lx, cy, (float)t.second * 6.0f, 0.75f, nd_hue(LAP_RED | LAP_BRIGHT));
        hand(lx, cy, (float)t.minute * 6.0f, 0.7f, nd_hue(LAP_CYAN | LAP_BRIGHT));
        hand(lx, cy, (float)(t.hour % 12) * 30.0f + (float)t.minute * 0.5f, 0.45f, nd_hue(LAP_WHITE | LAP_BRIGHT));
    }
    nd_cell(lx, cy, 'o', nd_hue(LAP_YELLOW | LAP_BRIGHT));
    char l[24];
    if (t.unix) snprintf(l, sizeof(l), "BOARD %02d:%02d:%02d", t.hour, t.minute, t.second);
    else snprintf(l, sizeof(l), "BOARD not set");
    nd_centre(lx - 8, lx + 8, y + 9, t.synced ? LAP_UI_TEXT : nd_hue(LAP_YELLOW | LAP_BRIGHT), l);
    /* the second edge */
    static const char *const ms[4] = {"0", "250", "500", "750"};
    const bool got = ntp_state == W_DONE;
    const int32_t a = offset_ms < 0 ? -offset_ms : offset_ms;
    const uint8_t h = !got ? LAP_WHITE : a <= 50 ? LAP_GREEN | LAP_BRIGHT : a <= 500 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT;
    ring(rx, cy, ms, nd_hue(got ? LAP_MAGENTA : LAP_BLACK | LAP_BRIGHT), LAP_UI_DIM);
    if (got) {
        /* a board behind the pool ticks its second late: clockwise of twelve */
        const int32_t r = offset_ms % 1000;
        const float deg = (float)r * 0.36f;
        const int steps = (int)(fabsf(deg) / 9.0f);
        for (int k = 1; k <= steps; k++) {
            const float b = rad(deg < 0 ? -9.0f * (float)k : 9.0f * (float)k);
            nd_cell(rx + (int)roundf(sinf(b) * 7.0f), cy - (int)roundf(cosf(b) * 4.0f), '=', nd_hue(h));
        }
        hand(rx, cy, 0, 0.6f, nd_hue(LAP_WHITE | LAP_BRIGHT));
        hand(rx, cy, deg, 0.75f, nd_hue(h));
        if (a >= 1000) {
            snprintf(l, sizeof(l), "%+ds", (int)(offset_ms / 1000));
            nd_centre(rx - 3, rx + 3, cy + 2, nd_hue(h), l);
        }
        nd_cell(rx, cy, 'o', nd_hue(h));
        if (a < 1000) snprintf(l, sizeof(l), "EDGE %s%d ms", offset_ms > 0 ? "+" : "", (int)offset_ms);
        else snprintf(l, sizeof(l), "EDGE %+.1f s", (double)offset_ms / 1000.0);
    } else {
        nd_cell(rx, cy, '?', nd_hue(ntp_state == W_BUSY ? LAP_YELLOW | LAP_BRIGHT : LAP_WHITE));
        snprintf(l, sizeof(l), "EDGE vs NTP");
    }
    nd_centre(rx - 8, rx + 8, y + 9, got ? nd_hue(h) : LAP_UI_DIM, l);
    return 10;
}

/* The clock ruler: the pool's time in the middle, the board where it is. */
static void ruler(int y, int w) {
    static const int32_t ranges[] = {50, 200, 1000, 5000, 30000, 300000};
    const int32_t a = offset_ms < 0 ? -offset_ms : offset_ms;
    int32_t R = 3600000;
    for (unsigned k = 0; k < sizeof(ranges) / sizeof(ranges[0]); k++) if (a * 5 / 4 <= ranges[k]) { R = ranges[k]; break; }
    const int x0 = X0 + 6, span = w - 13, mid = x0 + span / 2;
    for (int c = 0; c <= span; c++) nd_cell(x0 + c, y, c % (span / 4 > 0 ? span / 4 : 1) ? '-' : '+', LAP_UI_FAINT);
    nd_cell(mid, y, '|', nd_hue(LAP_WHITE | LAP_BRIGHT));
    char l[12];
    if (R >= 1000) snprintf(l, sizeof(l), "%ds", (int)(R / 1000)); else snprintf(l, sizeof(l), "%dms", (int)R);
    nd_put(X0, y, 5, LAP_UI_DIM, "-%s", l);
    nd_put(x0 + span + 2, y, 6, LAP_UI_DIM, "+%s", l);
    nd_centre(mid - 4, mid + 4, y + 1, nd_hue(LAP_WHITE | LAP_BRIGHT), "NTP");
    if (ntp_state != W_DONE) return;
    /* board minus pool: a board behind the pool sits left of it */
    int32_t b = -offset_ms;
    if (b > R) b = R;
    if (b < -R) b = -R;
    const int bx = mid + (int)((int64_t)b * (span / 2) / R);
    const uint8_t h = a <= 50 ? LAP_GREEN | LAP_BRIGHT : a <= 500 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT;
    nd_cell(bx, y, 'B', nd_hue(h));
    nd_cell(bx, y - 1, 'v', nd_hue(h));
    if (bx < mid - 5 || bx > mid + 5) nd_centre(bx - 5, bx + 5, y + 1, nd_hue(h), "BOARD");
}
int nd_who_draw(int y) {
    const int A = nd_W - X0 * 2;
    globe(X0, y);
    const int fx = X0 + 13, fw = nd_W - X0 - fx, lw = 10;
    struct { const char *k; char v[80]; uint8_t hue; } rows[6];
    memset(rows, 0, sizeof(rows));
    rows[0].k = "PUBLIC IP"; rows[1].k = "HOST"; rows[2].k = "NETWORK"; rows[3].k = "PLACE"; rows[4].k = "TIME ZONE"; rows[5].k = "THIS BOARD";
    rows[0].hue = LAP_YELLOW | LAP_BRIGHT; rows[1].hue = LAP_WHITE; rows[2].hue = LAP_MAGENTA | LAP_BRIGHT;
    rows[3].hue = LAP_GREEN | LAP_BRIGHT; rows[4].hue = LAP_CYAN | LAP_BRIGHT; rows[5].hue = LAP_WHITE | LAP_BRIGHT;
    if (http_state == W_DONE) {
        snprintf(rows[0].v, sizeof(rows[0].v), "%s", f_ip);
        snprintf(rows[1].v, sizeof(rows[1].v), "%s", f_host[0] ? f_host : "-");
        snprintf(rows[2].v, sizeof(rows[2].v), "%s", f_org[0] ? f_org : "-");
        snprintf(rows[3].v, sizeof(rows[3].v), "%.30s%s%.30s %.7s", f_city, f_city[0] && f_region[0] ? ", " : "", f_region, f_country);
        snprintf(rows[4].v, sizeof(rows[4].v), "%s", f_tz[0] ? f_tz : "-");
    } else {
        snprintf(rows[0].v, sizeof(rows[0].v), "%s", http_state == W_BUSY ? "asking ipinfo.io" : http_state == W_FAIL ? "lookup failed" : "-");
        rows[0].hue = http_state == W_FAIL ? LAP_RED | LAP_BRIGHT : http_state == W_BUSY ? LAP_YELLOW | LAP_BRIGHT : LAP_WHITE;
        for (int i = 1; i < 5; i++) snprintf(rows[i].v, sizeof(rows[i].v), "-");
    }
    snprintf(rows[5].v, sizeof(rows[5].v), "%s%s", nd_net.ip[0] ? nd_net.ip : "no address",
             http_state == W_DONE && strcmp(nd_net.ip, f_ip) && private_ip(nd_net.ip) ? " behind NAT" : "");
    for (int i = 0; i < 6; i++) {
        nd_put(fx, y + i, lw, LAP_UI_DIM, "%s", rows[i].k);
        nd_put(fx + lw + 1, y + i, fw - lw - 1, i && !strcmp(rows[i].v, "-") ? LAP_UI_FAINT : nd_hue(rows[i].hue), "%s", rows[i].v);
    }
    y += 7;
    if (http_state == W_DONE) nd_put(X0, y, A, LAP_UI_DIM, "ipinfo.io answered in %u ms", (unsigned)http_ms);
    else if (http_state == W_FAIL && http_err) nd_put(X0, y, A, nd_hue(LAP_RED | LAP_BRIGHT), "ipinfo.io: %s", nd_err(http_err));
    else if (http_state == W_FAIL) nd_put(X0, y, A, nd_hue(LAP_RED | LAP_BRIGHT), "ipinfo.io: HTTP %d", http_code);
    y++;
    nd_put(X0, y++, A, nd_hue(LAP_YELLOW), "LOOKUP sends one HTTPS request to ipinfo.io;");
    nd_put(X0, y++, A, nd_hue(LAP_YELLOW), "they see this network's public address.");
    y++;
    nd_rule(y++, "WHERE", LAP_GREEN | LAP_BRIGHT);
    y += world_map(y) + 1;
    nd_rule(y++, "CLOCK", LAP_CYAN | LAP_BRIGHT);
    if (ntp_state == W_IDLE) nd_put(X0, y, A, LAP_UI_DIM, "CLOCK asks pool.ntp.org how far off the board is");
    else if (ntp_state == W_BUSY) nd_put(X0, y, A, nd_hue(LAP_YELLOW | LAP_BRIGHT), ntp_dns > 0 ? "finding pool.ntp.org" : "asking %s", ntp_ip);
    else if (ntp_state == W_FAIL)
        nd_put(X0, y, A, nd_hue(LAP_RED | LAP_BRIGHT), "NTP: %s", ntp_err == LAP_IO_ENOTSUP ? "the board clock is not ticking" : nd_err(ntp_err));
    else nd_put(X0, y, A, LAP_UI_DIM, "pool.ntp.org %s  stratum %d %s", ntp_ip, stratum, refid);
    y += 2;
    y += dials(y) + 1;
    ruler(y, A);
    y += 2;
    if (ntp_state == W_DONE) {
        const int32_t a = offset_ms < 0 ? -offset_ms : offset_ms;
        const uint8_t h = a <= 50 ? LAP_GREEN | LAP_BRIGHT : a <= 500 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT;
        if (a < 1000) nd_put(X0, y, A, nd_hue(h), "Board clock %d ms %s", (int)a, offset_ms > 0 ? "behind" : offset_ms < 0 ? "ahead" : "on time");
        else nd_put(X0, y, A, nd_hue(h), "Board clock %d.%01d s %s", (int)(a / 1000), (int)(a % 1000 / 100), offset_ms > 0 ? "behind" : "ahead");
        y++;
        nd_put(X0, y++, A, LAP_UI_DIM, "round trip %u ms, path %d ms; board reads +-%u ms", (unsigned)ntp_ms, (int)delay_ms,
               (unsigned)(gap_ms / 2 + 1));
    }
    lap_time_status_t ts = {.size = sizeof(ts), .version = 1};
    if (!lap_time_status(&ts)) {
        const char *src = ts.source == 2 ? "set by SNTP" : ts.source == 1 ? "from the RTC" : "source unknown";
        if (ts.uncertainty_ms != UINT32_MAX && ts.synced)
            nd_put(X0, y, A, LAP_UI_DIM, "Board time %s, %s (+-%u ms)", ts.synced ? "synced" : "not synced", src, (unsigned)ts.uncertainty_ms);
        else nd_put(X0, y, A, ts.synced ? LAP_UI_DIM : nd_hue(LAP_YELLOW | LAP_BRIGHT), "Board time %s, %s", ts.synced ? "synced" : "not synced", src);
        y++;
    }
    return y;
}
