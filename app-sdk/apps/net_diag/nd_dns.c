/* DNS RACE: one name asked of five resolvers at once. The board's own
   lookup (lap_dns_resolve, through whatever DNS server the network handed
   out) races raw queries over UDP port 53 to the router, Cloudflare, Google
   and Quad9. A bar runs for each while it waits and stops where its answer
   lands; the fastest gets the medal, timeouts and refusals show in red, and
   the answers are compared (a CDN gives each resolver a nearby server; a
   filtering resolver says the name does not exist). */
#include "nd.h"

#define LANES 5
#define RACE_MS 2500
enum { L_IDLE, L_SKIP, L_WAIT, L_OK, L_FAIL, L_TIMEOUT };
typedef struct {
    const char *name;
    uint8_t hue;
    char server[16];                /* who is asked; the board lane shows its DNS server */
    int state, rcode, nans, place;
    uint16_t id;
    uint32_t ms, ttl;
    uint32_t sent;                  /* when its query went; 0 still to send */
    char ip[16];
} lane_t;
static lane_t lanes[LANES] = {
    {"BOARD", LAP_WHITE | LAP_BRIGHT, "", 0, 0, 0, 0, 0, 0, 0, 0, ""},
    {"ROUTER", LAP_YELLOW | LAP_BRIGHT, "", 0, 0, 0, 0, 0, 0, 0, 0, ""},
    {"CLOUDFLARE", LAP_MAGENTA | LAP_BRIGHT, "1.1.1.1", 0, 0, 0, 0, 0, 0, 0, 0, ""},
    {"GOOGLE", LAP_BLUE | LAP_BRIGHT, "8.8.8.8", 0, 0, 0, 0, 0, 0, 0, 0, ""},
    {"QUAD9", LAP_CYAN | LAP_BRIGHT, "9.9.9.9", 0, 0, 0, 0, 0, 0, 0, 0, ""},
};
char nd_dns_name[64];
static char race_name[64];
static int udp, board_h;
static bool racing;
static uint32_t t0, done_ms;
static struct { char name[32], winner[12]; uint32_t ms, board_ms; int board_state; } past[8];
static int past_n, wins[LANES];
static uint8_t pkt[1472];          /* the largest datagram lap_udp_recv hands over */
#define HIST 48
static float hist[LANES][HIST];    /* each race's time per lane, oldest first; NAN no answer */
static int hist_n, last_winner = -1;

void nd_dns_enter(void) {
    udp = board_h = 0;
    racing = false;
    past_n = hist_n = 0;
    last_winner = -1;
    memset(wins, 0, sizeof(wins));
    for (int i = 0; i < LANES; i++) lanes[i].state = L_IDLE;
    race_name[0] = 0;
    snprintf(nd_dns_name, sizeof(nd_dns_name), "example.org");
}
void nd_dns_leave(void) {
    if (udp > 0) lap_udp_close(udp);
    udp = 0;
    board_h = 0;                    /* an uncollected lookup frees itself */
    racing = false;
}
bool nd_dns_racing(void) { return racing; }
void nd_dns_clear(void) {
    past_n = hist_n = 0;
    last_winner = -1;
    memset(wins, 0, sizeof(wins));
    if (!racing) { race_name[0] = 0; for (int i = 0; i < LANES; i++) lanes[i].state = L_IDLE; }
}

/* ---- the wire ------------------------------------------------------------ */
static int query(uint8_t *q, int cap, uint16_t id, const char *name) {
    memset(q, 0, 12);
    q[0] = (uint8_t)(id >> 8); q[1] = (uint8_t)id;
    q[2] = 0x01;                    /* recursion desired */
    q[5] = 1;                       /* one question */
    int n = 12;
    for (const char *s = name; *s;) {
        const char *dot = strchr(s, '.');
        const int l = dot ? (int)(dot - s) : (int)strlen(s);
        if (l > 63 || n + l + 6 > cap) return -1;
        if (l) { q[n++] = (uint8_t)l; memcpy(q + n, s, (size_t)l); n += l; }
        if (!dot) break;
        s = dot + 1;
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1;         /* A */
    q[n++] = 0; q[n++] = 1;         /* IN */
    return n;
}
static int skip_name(const uint8_t *p, int n, int i) {
    while (i < n) {
        const uint8_t l = p[i];
        if (!l) return i + 1;
        if ((l & 0xC0) == 0xC0) return i + 2;
        if (l & 0xC0) return -1;
        i += l + 1;
    }
    return -1;
}
/* An answer to lane k: rcode, how many A records, the first and its TTL. */
static void parse(lane_t *L, const uint8_t *p, int n) {
    L->rcode = p[3] & 15;
    L->nans = 0;
    L->ip[0] = 0;
    const int qd = p[4] << 8 | p[5], an = p[6] << 8 | p[7];
    int i = 12;
    for (int k = 0; k < qd && i >= 0; k++) { i = skip_name(p, n, i); if (i >= 0) i += 4; }
    for (int k = 0; k < an && i >= 0 && i < n; k++) {
        i = skip_name(p, n, i);
        if (i < 0 || i + 10 > n) break;
        const int type = p[i] << 8 | p[i + 1], len = p[i + 8] << 8 | p[i + 9];
        const uint32_t ttl = (uint32_t)p[i + 4] << 24 | (uint32_t)p[i + 5] << 16 | (uint32_t)p[i + 6] << 8 | p[i + 7];
        i += 10;
        if (i + len > n) break;
        if (type == 1 && len == 4) {
            if (!L->nans) { snprintf(L->ip, sizeof(L->ip), "%u.%u.%u.%u", p[i], p[i + 1], p[i + 2], p[i + 3]); L->ttl = ttl; }
            L->nans++;
        }
        i += len;
    }
    L->state = !L->rcode && L->nans ? L_OK : L_FAIL;
}
static const char *rcode_text(const lane_t *L) {
    switch (L->rcode) {
    case 0: return L->nans ? "" : "no A record";
    case 2: return "SERVFAIL";
    case 3: return "NXDOMAIN";
    case 5: return "REFUSED";
    default: return "error";
    }
}

/* ---- the race ------------------------------------------------------------ */
static void finish(void) {
    racing = false;
    done_ms = nd_now;
    /* places by time among the ones that answered with an address */
    int place = 1;
    for (;;) {
        int best = -1;
        for (int i = 0; i < LANES; i++)
            if (lanes[i].state == L_OK && !lanes[i].place && (best < 0 || lanes[i].ms < lanes[best].ms)) best = i;
        if (best < 0) break;
        lanes[best].place = place++;
    }
    if (past_n == 8) { memmove(past, past + 1, sizeof(past) - sizeof(past[0])); past_n--; }
    snprintf(past[past_n].name, sizeof(past[0].name), "%.31s", race_name);
    past[past_n].winner[0] = 0;
    past[past_n].ms = 0;
    for (int i = 0; i < LANES; i++)
        if (lanes[i].place == 1) { snprintf(past[past_n].winner, sizeof(past[0].winner), "%s", lanes[i].name); past[past_n].ms = lanes[i].ms; wins[i]++; }
    past[past_n].board_ms = lanes[0].ms;
    past[past_n].board_state = lanes[0].state;
    past_n++;
    /* every lane's time into its history */
    if (hist_n == HIST) { for (int i = 0; i < LANES; i++) memmove(hist[i], hist[i] + 1, sizeof(hist[0]) - sizeof(float)); hist_n--; }
    last_winner = -1;
    for (int i = 0; i < LANES; i++) {
        hist[i][hist_n] = lanes[i].state == L_OK ? (float)lanes[i].ms : NAN;
        if (lanes[i].place == 1) last_winner = i;
    }
    hist_n++;
}
/* A query out. Busy or full (the board's worker had the socket, or four
   were already queued) is tried again next frame: on the board every send
   in the frame the socket opened came back busy and read as failed. */
static void lane_send(lane_t *L) {
    const int n = query(pkt, sizeof(pkt), L->id, race_name);
    lap_socket_address_t to = {.size = sizeof(to), .version = 1, .port = 53};
    snprintf(to.ip, sizeof(to.ip), "%s", L->server);
    const int r = n < 0 ? n : lap_udp_send(udp, &to, pkt, (size_t)n);
    if (r == n) L->sent = lap_millis() | 1;
    else if (r != LAP_IO_EBUSY && r != LAP_IO_EAGAIN) { L->state = L_FAIL; L->rcode = -1; }
}
void nd_dns_race(void) {
    if (racing) return;
    if (!nd_dns_name[0]) { nd_ask(ND_ASK_DNS); return; }
    if (!nd_net.link_up) { nd_say("DNS: %s", nd_err(LAP_IO_ENETDOWN)); return; }
    if (udp <= 0) {
        lap_socket_address_t any = {.size = sizeof(any), .version = 1};
        udp = lap_udp_open(&any);
        if (udp < 0) { nd_say("UDP: %s", nd_err(udp)); udp = 0; return; }
    }
    snprintf(race_name, sizeof(race_name), "%s", nd_dns_name);
    t0 = nd_now = lap_millis();
    snprintf(lanes[0].server, sizeof(lanes[0].server), "%s", nd_net.dns);
    snprintf(lanes[1].server, sizeof(lanes[1].server), "%s", nd_net.gateway);
    for (int i = 0; i < LANES; i++) {
        lane_t *L = &lanes[i];
        L->state = L_WAIT; L->place = 0; L->ms = 0; L->ip[0] = 0; L->rcode = 0; L->nans = 0; L->ttl = 0;
        if (!i) {
            board_h = lap_dns_resolve(race_name, RACE_MS);
            if (board_h <= 0) { L->state = L_FAIL; L->rcode = -1; board_h = 0; }
            continue;
        }
        if (!L->server[0]) { L->state = L_SKIP; continue; }
        L->id = (uint16_t)(lap_random() ^ (uint32_t)i);
        L->sent = 0;
        lane_send(L);
    }
    racing = true;
}
void nd_dns_poll(void) {
    if (!racing) return;
    const uint32_t el = nd_now - t0;
    if (board_h > 0) {
        char ip[16];
        const int r = lap_dns_result(board_h, ip);
        if (r != LAP_IO_EAGAIN) {
            lane_t *L = &lanes[0];
            board_h = 0;
            L->ms = lap_millis() - t0;
            if (!r) { L->state = L_OK; L->nans = 1; snprintf(L->ip, sizeof(L->ip), "%s", ip); }
            else if (r == LAP_IO_ETIMEOUT) L->state = L_TIMEOUT;
            else { L->state = L_FAIL; L->rcode = r == LAP_IO_ENOTFOUND ? 3 : -1; }
        }
    }
    for (int i = 1; i < LANES && udp > 0; i++)
        if (lanes[i].state == L_WAIT && !lanes[i].sent) lane_send(&lanes[i]);
    if (udp > 0) {
        lap_socket_address_t from = {.size = sizeof(from), .version = 1};
        int n;
        while ((n = lap_udp_recv(udp, &from, pkt, sizeof(pkt))) > 0) {
            if (n < 12) continue;
            const uint16_t id = (uint16_t)(pkt[0] << 8 | pkt[1]);
            for (int i = 1; i < LANES; i++)
                if (lanes[i].state == L_WAIT && lanes[i].id == id && !strcmp(lanes[i].server, from.ip)) {
                    lanes[i].ms = lap_millis() - (lanes[i].sent ? lanes[i].sent : t0);
                    parse(&lanes[i], pkt, n);
                }
        }
    }
    bool waiting = false;
    for (int i = 0; i < LANES; i++) {
        if (lanes[i].state != L_WAIT) continue;
        if (el > RACE_MS + (i ? 0 : 500)) { lanes[i].state = L_TIMEOUT; lanes[i].ms = el; if (!i) board_h = 0; }
        else waiting = true;
    }
    if (!waiting) finish();
}

/* ---- drawing ------------------------------------------------------------ */
static uint32_t scale_ms(void) {
    uint32_t m = racing ? nd_now - t0 : 0;
    for (int i = 0; i < LANES; i++) if ((lanes[i].state == L_OK || lanes[i].state == L_FAIL) && lanes[i].ms > m) m = lanes[i].ms;
    static const uint32_t s[] = {20, 50, 100, 200, 500, 1000, 2000, 3000};
    for (unsigned k = 0; k < sizeof(s) / sizeof(s[0]); k++) if (m <= s[k]) return s[k];
    return 3000;
}
/* The track: [===>.....] from x, w wide; its bar runs to t of the scale. */
static void track(int x, int y, int w, const lane_t *L, uint32_t S) {
    if (!nd_vis(y) || w < 6) return;
    const int in = w - 2;
    nd_cell(x, y, '[', LAP_UI_FAINT);
    nd_cell(x + w - 1, y, '|', nd_hue(LAP_WHITE | LAP_BRIGHT));        /* the finish line */
    for (int c = 0; c < in; c++) nd_cell(x + 1 + c, y, '.', LAP_UI_FAINT);
    if (L->state == L_IDLE || L->state == L_SKIP) return;
    if (L->state == L_TIMEOUT) {
        for (int c = 0; c < in; c++) nd_cell(x + 1 + c, y, c % 2 ? ' ' : '-', nd_hue(LAP_RED));
        nd_cell(x + w - 2, y, 'x', nd_hue(LAP_RED | LAP_BRIGHT));
        return;
    }
    const uint32_t t = L->state == L_WAIT ? nd_now - t0 : L->ms;
    int len = (int)((uint64_t)t * (uint32_t)in / (S ? S : 1));
    if (len > in) len = in;
    if (len < 1) len = 1;
    const uint8_t body = nd_hue(L->state == L_FAIL ? LAP_RED : L->hue & 7), head = nd_hue(L->state == L_FAIL ? LAP_RED | LAP_BRIGHT : L->hue);
    for (int c = 0; c < len - 1; c++) nd_cell(x + 1 + c, y, '=', body);
    int16_t g = L->state == L_WAIT ? '>' : L->state == L_FAIL ? 'x' : L->place == 1 ? '*' : 'o';
    nd_cell(x + len, y, g, L->place == 1 ? nd_hue(LAP_GREEN | LAP_BRIGHT) : head);
}
static void medal(int x, int y, const lane_t *L) {
    static const char *const words[] = {"", "1ST", "2ND", "3RD", "4TH", "5TH"};
    static const uint8_t hues[] = {0, LAP_GREEN | LAP_BRIGHT, LAP_CYAN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_WHITE, LAP_WHITE};
    if (L->place) nd_put(x, y, 3, nd_hue(hues[L->place]), "%s", words[L->place]);
    else if (L->state == L_WAIT) nd_put(x, y, 3, nd_hue(L->hue), "...");
    else if (L->state == L_TIMEOUT || L->state == L_FAIL) nd_put(x, y, 3, nd_hue(LAP_RED | LAP_BRIGHT), " x ");
    else nd_put(x, y, 3, LAP_UI_FAINT, " - ");
}
static void result_text(char *o, size_t cap, const lane_t *L) {
    if (L->state == L_OK) {
        if (L->nans > 1) snprintf(o, cap, "%s +%d", L->ip, L->nans - 1);
        else snprintf(o, cap, "%s", L->ip);
    } else if (L->state == L_TIMEOUT) snprintf(o, cap, "no answer");
    else if (L->state == L_FAIL) snprintf(o, cap, "%s", L->rcode < 0 ? "send failed" : rcode_text(L));
    else if (L->state == L_SKIP) snprintf(o, cap, "no gateway");
    else if (L->state == L_WAIT) snprintf(o, cap, "asking");
    else o[0] = 0;
}
static void time_text(char *o, size_t cap, const lane_t *L) {
    if (L->state == L_OK || L->state == L_FAIL) snprintf(o, cap, L->rcode < 0 ? "" : "%u ms", (unsigned)L->ms);
    else if (L->state == L_WAIT) snprintf(o, cap, "%u ms", (unsigned)(nd_now - t0));
    else if (L->state == L_TIMEOUT) snprintf(o, cap, "TIMEOUT");
    else o[0] = 0;
}
/* What the answers say when put side by side. */
static void verdict(char *o, size_t cap, uint8_t *hue) {
    int ok = 0, nx = 0, differ = 0;
    const char *first = NULL, *nxname = NULL;
    for (int i = 0; i < LANES; i++) {
        if (lanes[i].state == L_OK) { if (first && strcmp(first, lanes[i].ip)) differ = 1; if (!first) first = lanes[i].ip; ok++; }
        if (lanes[i].state == L_FAIL && lanes[i].rcode == 3) { nx++; nxname = lanes[i].name; }
    }
    if (racing) { snprintf(o, cap, "Racing for %.40s", race_name); *hue = LAP_YELLOW | LAP_BRIGHT; }
    else if (!ok && !nx) { snprintf(o, cap, "No resolver answered"); *hue = LAP_RED | LAP_BRIGHT; }
    else if (!ok) { snprintf(o, cap, "No such name, every resolver agrees"); *hue = LAP_RED | LAP_BRIGHT; }
    else if (nx) { snprintf(o, cap, "%s says no such name: filtered?", nxname); *hue = LAP_YELLOW | LAP_BRIGHT; }
    else if (ok == 1) { snprintf(o, cap, "Only %s answered", first == lanes[0].ip ? "the board" : "one resolver"); *hue = LAP_YELLOW | LAP_BRIGHT; }
    else if (differ) { snprintf(o, cap, "Answers differ: a CDN picks nearby servers"); *hue = LAP_CYAN | LAP_BRIGHT; }
    else { snprintf(o, cap, "All %d answers agree", ok); *hue = LAP_GREEN | LAP_BRIGHT; }
}
/* The podium: the three with most wins on their steps, each step framed in
   its lane's colour and shaded with dots; the last race's winner glows for
   two seconds after the race. Beside it every lane's tally. 7 rows. */
static void podium(int x, int y, int w) {
    int rank[LANES];
    for (int i = 0; i < LANES; i++) rank[i] = i;
    for (int i = 1; i < LANES; i++)                  /* most wins first, lane order on a tie */
        for (int j = i; j > 0 && wins[rank[j]] > wins[rank[j - 1]]; j--) { const int t = rank[j]; rank[j] = rank[j - 1]; rank[j - 1] = t; }
    static const int at[3] = {10, 0, 20}, top[3] = {1, 2, 3};      /* 1ST in the middle, higher */
    static const char *const word[3] = {"1ST", "2ND", "3RD"};
    const bool glow = last_winner >= 0 && nd_now - done_ms < 2000 && !racing;
    for (int p = 0; p < 3; p++) {
        const int L = rank[p], sx = x + at[p];
        const bool has = wins[L] > 0;
        const uint8_t fr = !has ? LAP_UI_FAINT : nd_hue(glow && L == last_winner ? LAP_GREEN | LAP_BRIGHT : lanes[L].hue);
        char t[12];
        snprintf(t, sizeof(t), "%s", has ? lanes[L].name : "-");
        nd_centre(sx - 1, sx + 9, y + top[p] - 1, has ? nd_hue(lanes[L].hue) : LAP_UI_FAINT, t);
        nd_put(sx, y + top[p], 9, fr, ".-------.");
        for (int r = y + top[p] + 1; r < y + 5; r++) {
            nd_cell(sx, r, '|', fr);
            nd_cell(sx + 8, r, '|', fr);
            for (int c = 1; c < 8; c++) nd_cell(sx + c, r, (r + c) % 2 ? '.' : ' ', has ? nd_hue(lanes[L].hue & 7) : LAP_UI_FAINT);
        }
        nd_put(sx + 3, y + top[p] + 1, 3, has ? nd_hue(p == 0 ? LAP_YELLOW | LAP_BRIGHT : LAP_WHITE | LAP_BRIGHT) : LAP_UI_FAINT, "%s", word[p]);
        snprintf(t, sizeof(t), has ? "x%d" : "", wins[L]);
        nd_centre(sx, sx + 8, y + 6, nd_hue(LAP_WHITE | LAP_BRIGHT), t);
    }
    for (int c = 0; c < 31 && c < w; c++) nd_cell(x - 1 + c, y + 5, c % 10 == 0 ? '+' : '=', nd_hue(LAP_YELLOW));
    /* the tally: a tick a win, five lanes */
    const int tx = x + 32, tw = w - 32;
    if (tw < 12) return;
    int most = 1;
    for (int i = 0; i < LANES; i++) if (wins[i] > most) most = wins[i];
    nd_put(tx, y, tw, LAP_UI_DIM, "WINS %d race%s", hist_n, hist_n == 1 ? "" : "s");
    for (int i = 0; i < LANES; i++) {
        const int r = y + 1 + i, bw = tw - 8;
        nd_put(tx, r, 4, nd_hue(lanes[i].hue), "%.4s", lanes[i].name);
        const int n = wins[i] * bw / most;
        for (int c = 0; c < bw; c++) nd_cell(tx + 5 + c, r, c < n ? '|' : '.', c < n ? nd_hue(lanes[i].hue) : LAP_UI_FAINT);
        if (wins[i]) nd_put(tx + 5 + bw, r, 3, nd_hue(LAP_WHITE | LAP_BRIGHT), "%d", wins[i]);
    }
}
/* Every race so far, a braille trace a lane on one shared scale; the track
   under each is dots, a gap is a race it did not answer. 2 + 5 * lh rows. */
static int traces(int x, int y, int w, int lh) {
    float hi = 0;
    int miss[LANES] = {0};
    for (int i = 0; i < LANES; i++)
        for (int k = 0; k < hist_n; k++) { if (hist[i][k] != hist[i][k]) miss[i]++; else if (hist[i][k] > hi) hi = hist[i][k]; }
    static const uint32_t s[] = {20, 50, 100, 200, 500, 1000, 2000, 3000};
    uint32_t S = 3000;
    for (unsigned k = 0; k < sizeof(s) / sizeof(s[0]); k++) if (hi <= (float)s[k]) { S = s[k]; break; }
    const int nx = x + 6, pw = w - 6 - 8;
    for (int i = 0; i < LANES; i++) {
        const int r = y + i * lh;
        nd_put(x, r, 5, nd_hue(lanes[i].hue), "%.5s", lanes[i].name);
        for (int c = 0; c < pw; c++) nd_cell(nx + c, r + lh - 1, c % 2 ? ' ' : '.', LAP_UI_FAINT);
        nd_plot(nx, r, pw, lh, hist[i], hist_n, 0, (float)S, nd_hue(lanes[i].hue));
        const float v = hist_n ? hist[i][hist_n - 1] : NAN;
        if (hist_n && v == v) nd_put(nx + pw + 1, r, 7, nd_hue(lanes[i].hue), "%4.0f ms", (double)v);
        else if (hist_n) nd_put(nx + pw + 1, r, 7, nd_hue(LAP_RED | LAP_BRIGHT), "   miss");
        if (lh > 1 && miss[i]) nd_put(nx + pw + 1, r + 1, 7, nd_hue(LAP_RED), "%3d x", miss[i]);
    }
    y += LANES * lh;
    nd_put(nx, y, pw, LAP_UI_FAINT, "%s", hist_n ? "older" : "each RACE adds a step");
    char t[16];
    snprintf(t, sizeof(t), "0-%u ms", (unsigned)S);
    nd_put(nx + pw - (int)strlen(t), y, (int)strlen(t), LAP_UI_DIM, "%s", t);
    return LANES * lh + 1;
}
int nd_dns_draw(int y) {
    const int bottom = y + (nd_clip1 - nd_clip0);
    nd_field(y, "Name", nd_dns_name, LAP_CYAN | LAP_BRIGHT);
    y += 2;
    const int A = nd_W - X0 * 2;
    /* the banner: what is asked, and the finish flag */
    const bool any = race_name[0] != 0;
    nd_put(X0, y, A - 7, LAP_UI_DIM, "A? ");
    nd_put(X0 + 3, y, A - 10, any ? LAP_UI_TEXT : LAP_UI_DIM, "%s", any ? race_name : "RACE asks five resolvers at once");
    const int fx = nd_W - X0 - 6;
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 4; c++)
            nd_cell(fx + 1 + c, y + r, (r + c) % 2 ? ':' : '#', nd_hue((r + c) % 2 ? LAP_WHITE : LAP_WHITE | LAP_BRIGHT));
    nd_cell(fx, y, '|', nd_hue(LAP_YELLOW)); nd_cell(fx, y + 1, '|', nd_hue(LAP_YELLOW)); nd_cell(fx, y + 2, '|', nd_hue(LAP_YELLOW));
    y += 3;
    const uint32_t S = scale_ms();
    char res[40], tm[16];
    if (nd_desk) {
        /* one row a lane: medal, name, server, track, time, answer */
        const int tw = A - (4 + 11 + 16 + 9 + 24);
        for (int i = 0; i < LANES; i++, y++) {
            const lane_t *L = &lanes[i];
            medal(X0, y, L);
            nd_put(X0 + 4, y, 10, nd_hue(L->hue), "%s", L->name);
            nd_put(X0 + 15, y, 15, LAP_UI_DIM, "%s", L->server[0] ? L->server : "-");
            track(X0 + 31, y, tw, L, S);
            time_text(tm, sizeof(tm), L);
            nd_put(X0 + 32 + tw, y, 8, nd_hue(L->state == L_TIMEOUT ? LAP_RED | LAP_BRIGHT : L->place == 1 ? LAP_GREEN | LAP_BRIGHT : LAP_WHITE | LAP_BRIGHT), "%7s", tm);
            result_text(res, sizeof(res), L);
            nd_put(X0 + 41 + tw, y, A - 41 - tw, L->state == L_OK ? nd_hue(L->hue) : nd_hue(LAP_RED | LAP_BRIGHT), "%s", res);
        }
        /* the scale under the tracks */
        nd_put(X0 + 31, y, 1, LAP_UI_FAINT, "0");
        nd_put(X0 + 31 + tw - 8, y, 9, LAP_UI_DIM, "%6u ms", (unsigned)S);
        y++;
    } else {
        /* two rows a lane: medal, name, time / track, answer */
        const int tw = A - 4 - 18;
        for (int i = 0; i < LANES; i++) {
            const lane_t *L = &lanes[i];
            medal(X0, y, L);
            nd_put(X0 + 4, y, 10, nd_hue(L->hue), "%s", L->name);
            nd_put(X0 + 15, y, 15, LAP_UI_DIM, "%s", L->server[0] ? L->server : "-");
            time_text(tm, sizeof(tm), L);
            nd_put(nd_W - X0 - 8, y, 8, nd_hue(L->state == L_TIMEOUT ? LAP_RED | LAP_BRIGHT : L->place == 1 ? LAP_GREEN | LAP_BRIGHT : LAP_WHITE | LAP_BRIGHT), "%8s", tm);
            y++;
            track(X0 + 3, y, tw, L, S);
            result_text(res, sizeof(res), L);
            nd_put(X0 + 4 + tw, y, A - 4 - tw, L->state == L_OK ? nd_hue(L->hue) : L->state == L_WAIT ? LAP_UI_DIM : nd_hue(LAP_RED | LAP_BRIGHT), "%s", res);
            y++;
        }
        nd_put(X0 + 3, y, 1, LAP_UI_FAINT, "0");
        nd_put(X0 + 3 + tw - 8, y, 9, LAP_UI_DIM, "%6u ms", (unsigned)S);
        y++;
    }
    /* what the answers mean, and the winner's TTL */
    if (any) {
        char v[64];
        uint8_t vh;
        verdict(v, sizeof(v), &vh);
        nd_put(X0, y++, A, nd_hue(vh), "%s", v);
        for (int i = 0; i < LANES; i++)
            if (lanes[i].place == 1 && lanes[i].ttl)
                nd_put(X0, y, A, LAP_UI_DIM, "%s answered first; the record lives %u s", lanes[i].name, (unsigned)lanes[i].ttl);
        y++;
    }
    y++;
    /* the podium and every race's trace: side by side on the desk, stacked
       here, the traces as tall as the room left over allows */
    const int earlier = 1 + (past_n ? past_n : 1);
    if (nd_desk) {
        nd_rule(y++, "PODIUM / EVERY RACE", LAP_MAGENTA | LAP_BRIGHT);
        podium(X0 + 1, y, 50);
        traces(X0 + 54, y, A - 54, 1);
        y += 8;
    } else {
        nd_rule(y++, "PODIUM", LAP_MAGENTA | LAP_BRIGHT);
        podium(X0 + 1, y, A - 1);
        y += 8;
        int lh = (bottom - y - 3 - earlier) / LANES;
        lh = lh < 1 ? 1 : lh > 4 ? 4 : lh;
        nd_rule(y++, "EVERY RACE", LAP_CYAN | LAP_BRIGHT);
        y += traces(X0, y, A, lh) + 1;
    }
    nd_rule(y++, "EARLIER", LAP_BLUE | LAP_BRIGHT);
    if (!past_n) nd_put(X0, y++, A, LAP_UI_DIM, "nothing raced yet");
    for (int i = past_n - 1; i >= 0; i--) {
        const int nw = nd_desk ? 32 : 18;
        nd_put(X0, y, nw, LAP_UI_TEXT, "%s", past[i].name);
        if (past[i].winner[0])
            nd_put(X0 + nw + 1, y, A - nw - 1, nd_hue(LAP_GREEN | LAP_BRIGHT), "%-10s %4u ms", past[i].winner, (unsigned)past[i].ms);
        else nd_put(X0 + nw + 1, y, A - nw - 1, nd_hue(LAP_RED | LAP_BRIGHT), "no answer");
        if (past[i].board_state == L_OK && strcmp(past[i].winner, "BOARD") && A - nw - 20 > 12)
            nd_put(X0 + nw + 20, y, A - nw - 20, LAP_UI_DIM, "board %u ms", (unsigned)past[i].board_ms);
        y++;
    }
    return y;
}
