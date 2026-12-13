/* ZIGBEE: IEEE 802.15.4 at 2.4 GHz (Zigbee, Thread, Matter), on the node's
 * MESH job, which runs the LR2021's own O-QPSK receiver on one channel and
 * checks every frame's FCS. This app picks the channel (or walks 11..26,
 * a few seconds each) and reads the job's lines (napp_lines):
 *
 *   MS Z <type> pan=<pan> src=<addr> rssi= lqi= len= hdr=...   a frame with a sender
 *   MS Z <type> seq=<n> rssi= len=                               an ack and the like
 *
 *   HIVE   the 16 channels as a honeycomb; a cell fills as frames are heard
 *          on it (log scale to the busiest), the channel listened to now is
 *          the one the pointer under the comb points at. Under it the newest frame.
 *   NETS   networks (PAN IDs): channel, devices, frames, level, last heard
 *   DEVS   devices: PAN:address, last frame type, level, count, channel
 *
 * Keys: OK listens or stops, UP / DOWN pick HOP or a channel, LEFT / RIGHT
 * switch the view and move in a list. Receive only.
 * Console: zigbee start [hop|11..26] | stop | stat | nets */
#include "napp.h"

#define NDEV 40
#define NNET 12
#define DWELL_MS 3000
typedef struct { uint16_t pan; uint32_t src; char type[6]; int8_t rssi; uint8_t ch; uint16_t n; uint32_t last; } dev_t;
typedef struct { uint16_t pan; uint8_t ch, devs; int8_t rssi; uint16_t n; uint32_t last; } net_t;
typedef struct {
    dev_t dev[NDEV]; unsigned ndev;
    net_t net[NNET]; unsigned nnet;
    unsigned ch_n[16];              /* frames heard on 11..26 */
    unsigned frames, acks, lines, dropped;
    char newest[40]; uint32_t newest_ms;
    uint32_t change;
} view_t;
static view_t *VW;
static void *mx;

static struct { uint8_t view, ch; } P = {0, 0};   /* ch 0: HOP, else 11..26 */
enum { V_HIVE, V_NETS, V_DEVS, NV };
static int cur[NV], top[NV];
static uint8_t listen_ch;          /* the channel this app last asked for, 0 none */
static uint32_t hop_t;
static bool want_on;

static uint32_t ch_mhz_x10(int ch) { return 24050u + (unsigned)(ch - 11) * 50u; }   /* tenths of a MHz */

/* ------------------------------------------------------------ lines */
static void on_line(const char *l)
{
    if(!VW || strncmp(l, "MS Z ", 5)) return;
    if(!napp_mutex_take_ms(mx, 30)) { VW->dropped++; return; }
    const uint32_t now = napp_ms();
    VW->lines++;
    char type[6];
    unsigned pan = 0;
    unsigned long src = 0;
    const char *r = strstr(l, "rssi=");
    const int rssi = r ? atoi(r + 5) : -127;
    const uint8_t ch = listen_ch;
    if(ch >= 11 && ch <= 26) VW->ch_n[ch - 11]++;
    if(sscanf(l, "MS Z %5s pan=%x src=%lx", type, &pan, &src) == 3) {
        VW->frames++;
        int d = -1;
        for(unsigned i = 0; i < VW->ndev; i++) if(VW->dev[i].pan == pan && VW->dev[i].src == src) { d = (int)i; break; }
        if(d < 0) {
            if(VW->ndev < NDEV) d = (int)VW->ndev++;
            else { d = 0; for(int i = 1; i < NDEV; i++) if(VW->dev[i].last < VW->dev[d].last) d = i; }
            memset(&VW->dev[d], 0, sizeof(dev_t));
            VW->dev[d].pan = (uint16_t)pan; VW->dev[d].src = (uint32_t)src;
            int k = -1;
            for(unsigned i = 0; i < VW->nnet; i++) if(VW->net[i].pan == pan) { k = (int)i; break; }
            if(k < 0 && VW->nnet < NNET) { k = (int)VW->nnet++; memset(&VW->net[k], 0, sizeof(net_t)); VW->net[k].pan = (uint16_t)pan; }
            if(k >= 0) VW->net[k].devs++;
        }
        dev_t *v = &VW->dev[d];
        strlcpy(v->type, type, sizeof(v->type));
        v->rssi = (int8_t)rssi; v->ch = ch; v->n++; v->last = now;
        for(unsigned i = 0; i < VW->nnet; i++) if(VW->net[i].pan == pan) {
            net_t *t = &VW->net[i];
            t->ch = ch; t->rssi = (int8_t)rssi; t->n++; t->last = now;
        }
        snprintf(VW->newest, sizeof(VW->newest), "%s %04X:%04lX %d", type, pan, src & 0xFFFF, rssi);
    } else if(sscanf(l, "MS Z %5s", type) == 1) {
        VW->acks++;
        snprintf(VW->newest, sizeof(VW->newest), "%s CH%u %d", type, ch, rssi);
    }
    VW->newest_ms = now;
    VW->change++;
    napp_mutex_give(mx);
}

/* ------------------------------------------------------------ the job */
static bool job_is_zigbee(void)
{
    const int j = napp_job();
    const int p = (j >> 16) & 0xFF;
    return (j & 0xFF) == NAPP_JOB_MESH && p >= 12 && p <= 15;   /* the node's Z11..Z25 presets */
}
static void tune(int ch)
{
    char c[32];
    snprintf(c, sizeof(c), "mesh Z11 %lu", (unsigned long)(ch_mhz_x10(ch) / 10));   /* MHz: 2405 + 5 per channel */
    listen_ch = (uint8_t)ch;
    napp_node_cmd(c);
}
static void listen(bool on, uint32_t now)
{
    want_on = on;
    if(!on) { if(job_is_zigbee()) napp_node_cmd("stop"); listen_ch = 0; return; }
    tune(P.ch ? P.ch : (listen_ch >= 11 && listen_ch < 26 ? listen_ch + 1 : 11));
    hop_t = now;
}
static void tick(uint32_t now)
{
    /* HOP: the next channel every DWELL_MS, while this app's job runs */
    if(!want_on || P.ch) return;
    if(!job_is_zigbee() && now - hop_t > 2000) { want_on = false; listen_ch = 0; return; }   /* stopped elsewhere */
    if(now - hop_t >= DWELL_MS) { hop_t = now; tune(listen_ch >= 11 && listen_ch < 26 ? listen_ch + 1 : 11); }
}

/* ------------------------------------------------------------ HIVE */
static uint8_t cell_from[16], cell_to[16];
static uint32_t cell_t0[16];
static unsigned seen_n[16], scale = 3;
#define CELL_MS 240
static int cell_level(unsigned n)   /* 0..9 rows of the cell lit */
{
    if(!n) return 0;
    const float f = 1.0f + 8.0f * log10f(1.0f + (float)n) / log10f(1.0f + (float)scale);
    return f > 9.0f ? 9 : (int)(f + 0.5f);
}
/* a hexagon, pointy left and right: 15 wide, 11 tall; rows from the bottom lit up to `lit` */
static void hex(int cx, int cy, int lit, bool ring)
{
    for(int dy = -5; dy <= 5; dy++) {
        const int half = 7 - (dy < 0 ? -dy : dy) * 3 / 5;
        const int y = cy + dy;
        const bool on = 5 - dy < lit + 1 && lit > 0 && dy > -5 && dy < 5;
        if(on) hline(cx - half + 1, cx + half - 1, y, true);
        px(cx - half, y, true); px(cx + half, y, true);
        if(dy == -5 || dy == 5) hline(cx - half, cx + half, y, true);
    }
    if(ring) {   /* the channel listened to now: its outline doubled, inside the cell */
        for(int dy = -4; dy <= 4; dy++) {
            const int half = 6 - (dy < 0 ? -dy : dy) * 3 / 5;
            px(cx - half, cy + dy, true); px(cx + half, cy + dy, true);
            if(dy == -4 || dy == 4) hline(cx - half, cx + half, cy + dy, true);
        }
    }
}
static void draw_hive(uint32_t now)
{
    clear();
    const bool on = job_is_zigbee();
    char badge[12];
    if(!on) snprintf(badge, sizeof(badge), "OFF");
    else snprintf(badge, sizeof(badge), "%s%u", P.ch ? "CH" : "HOP ", listen_ch);
    header("ZIGBEE", badge);
    napp_mutex_take(mx);
    unsigned n[16], mx_n = 3;
    for(int c = 0; c < 16; c++) { n[c] = VW->ch_n[c]; if(n[c] > mx_n) mx_n = n[c]; }
    char newest[40];
    strlcpy(newest, VW->newest, sizeof(newest));
    const uint32_t nms = VW->newest_ms;
    const unsigned nd = VW->ndev, nn = VW->nnet, fr = VW->frames + VW->acks;
    napp_mutex_give(mx);
    bool moving = false;
    if(mx_n != scale) {
        for(int c = 0; c < 16; c++) { cell_from[c] = (uint8_t)cell_level(seen_n[c]); cell_t0[c] = now; }
        scale = mx_n;
        for(int c = 0; c < 16; c++) cell_to[c] = (uint8_t)cell_level(seen_n[c]);
    }
    for(int c = 0; c < 16; c++) {
        if(n[c] != seen_n[c]) {
            const int was = cell_t0[c] && now - cell_t0[c] < CELL_MS ? cell_to[c] : cell_level(seen_n[c]);
            cell_from[c] = (uint8_t)was; cell_to[c] = (uint8_t)cell_level(n[c]); cell_t0[c] = now; seen_n[c] = n[c];
        }
        int lit = cell_level(n[c]);
        if(cell_t0[c] && now - cell_t0[c] < CELL_MS) {
            const float t = (float)(now - cell_t0[c]) / CELL_MS;
            lit = cell_from[c] + (int)((cell_to[c] - cell_from[c]) * (1.0f - (1.0f - t) * (1.0f - t)) + 0.5f);
            moving = true;
        }
        /* two rows of eight, the second set half a cell over: a comb */
        const int row = c / 8, k = c % 8;
        const int cx = 8 + k * 14 + row * 7, cy = 19 + row * 12;
        hex(cx, cy, lit, false);
        if(on && listen_ch == c + 11)   /* the channel listened to now: a solid pointer under the comb, up at it */
            for(int r = 0; r < 4; r++) hline(cx - r - 1, cx + r + 1, 39 + r, true);
        if(c == 0 || c == 4 || c == 9 || c == 14 || c == 15) {   /* 11, 15, 20, 25, 26: the ones people pick */
            char b[3];
            snprintf(b, sizeof(b), "%d", c + 11);
            const int w = small_w(b);
            if(lit >= 6) small(cx - w / 2, cy - 2, b, false);
            else if(lit <= 3) small(cx - w / 2, cy - 4, b, true);
        }
    }
    if(newest[0]) {
        char age[8];
        age_str(age, sizeof(age), now - nms);
        smallf(0, 45, "%s", newest);
        small(128 - small_w(age), 45, age, true);
    } else small(0, 45, on ? "LISTENING, NO FRAME YET" : "OK LISTENS  UP/DOWN CHANNEL", true);
    char s[32];
    snprintf(s, sizeof(s), "%u NETS %u DEVS %u FR", nn, nd, fr);
    strip(s, NULL);
    if(moving) napp_next_frame(25);
}

/* ------------------------------------------------------------ lists */
static row_t ROWS[NDEV];
static uint8_t ORD[NDEV];
static void draw_nets(uint32_t now)
{
    napp_mutex_take(mx);
    const int n = (int)VW->nnet;
    for(int i = 0; i < n; i++) {
        const net_t *t = &VW->net[i];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        snprintf(r->label, sizeof(r->label), "PAN %04X", t->pan);
        snprintf(r->state, sizeof(r->state), "%d", t->rssi);
        char age[8];
        age_str(age, sizeof(age), now - t->last);
        snprintf(r->info, sizeof(r->info), "CH%u %u DEV %u FR %s", t->ch, t->devs, t->n, age);
        r->ic = &IC_GRID;
    }
    char badge[12];
    snprintf(badge, sizeof(badge), "%d", n);
    napp_mutex_give(mx);
    if(!n) { clear(); header("NETS", "0"); empty_note(job_is_zigbee() ? "LISTENING" : "NOT LISTENING", "OK LISTENS"); return; }
    list_draw("NETS", badge, ROWS, n, &cur[V_NETS], &top[V_NETS]);
}
static void draw_devs(uint32_t now)
{
    napp_mutex_take(mx);
    const int n = (int)VW->ndev;
    for(int i = 0; i < n; i++) ORD[i] = (uint8_t)i;
    for(int i = 1; i < n; i++)
        for(int k = i; k > 0 && VW->dev[ORD[k]].last > VW->dev[ORD[k - 1]].last; k--) { const uint8_t t = ORD[k]; ORD[k] = ORD[k - 1]; ORD[k - 1] = t; }
    for(int i = 0; i < n; i++) {
        const dev_t *d = &VW->dev[ORD[i]];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        if(d->src > 0xFFFF) snprintf(r->label, sizeof(r->label), "%04X:%06lX", d->pan, (unsigned long)(d->src & 0xFFFFFF));
        else snprintf(r->label, sizeof(r->label), "%04X:%04lX", d->pan, (unsigned long)d->src);
        snprintf(r->state, sizeof(r->state), "%d", d->rssi);
        char age[8];
        age_str(age, sizeof(age), now - d->last);
        snprintf(r->info, sizeof(r->info), "%s CH%u %ux %s", d->type, d->ch, d->n, age);
        r->ic = &IC_CHIP;
    }
    char badge[12];
    snprintf(badge, sizeof(badge), "%d", n);
    napp_mutex_give(mx);
    if(!n) { clear(); header("DEVICES", "0"); empty_note(job_is_zigbee() ? "LISTENING" : "NOT LISTENING", "OK LISTENS"); return; }
    list_draw("DEVICES", badge, ROWS, n, &cur[V_DEVS], &top[V_DEVS]);
}

static void draw(uint32_t now)
{
    if(P.view == V_NETS) draw_nets(now);
    else if(P.view == V_DEVS) draw_devs(now);
    else draw_hive(now);
    napp_next_frame(1000);
}

static bool key(int k, uint32_t now)
{
    if(k == UI_LEFT) { if(P.view == V_HIVE) return false; P.view--; napp_prefs_save(&P, sizeof(P)); return true; }
    if(k == UI_RIGHT) { P.view = (uint8_t)((P.view + 1) % NV); napp_prefs_save(&P, sizeof(P)); return true; }
    if(k == UI_OK) { const bool on = job_is_zigbee(); listen(!on, now); toast(on ? "STOPPED" : "LISTENING", now); return true; }
    if(k == UI_UP || k == UI_DOWN) {
        if(P.view == V_HIVE) {
            /* HOP, 11, 12 .. 26 */
            int c = P.ch ? P.ch - 10 : 0;
            c = (c + (k == UI_UP ? 16 : 1)) % 17;
            P.ch = (uint8_t)(c ? c + 10 : 0);
            napp_prefs_save(&P, sizeof(P));
            if(job_is_zigbee()) listen(true, now);
            char t[12];
            if(P.ch) snprintf(t, sizeof(t), "CH %u", P.ch); else snprintf(t, sizeof(t), "HOP 11-26");
            toast(t, now);
            return true;
        }
        const int n = (int)(P.view == V_NETS ? VW->nnet : VW->ndev);
        int *c = &cur[P.view];
        *c += k == UI_UP ? -1 : 1;
        if(*c < 0) *c = 0;
        if(*c >= n) *c = n ? n - 1 : 0;
        return true;
    }
    return false;
}

static int cmd(int argc, char **argv)
{
    const uint32_t now = napp_ms();
    if(argc >= 1 && !strcmp(argv[0], "start")) {
        if(argc >= 2) { const int c = atoi(argv[1]); P.ch = (uint8_t)(c >= 11 && c <= 26 ? c : 0); }
        napp_prefs_save(&P, sizeof(P));
        listen(true, now);
        return 0;
    }
    if(argc >= 1 && !strcmp(argv[0], "stop")) { listen(false, now); return 0; }
    if(argc >= 1 && !strcmp(argv[0], "nets")) {
        napp_mutex_take(mx);
        net_t copy[NNET];
        const unsigned n = VW->nnet;
        memcpy(copy, VW->net, sizeof(copy));
        napp_mutex_give(mx);
        for(unsigned i = 0; i < n; i++)
            node_emit("ZB net %04X ch=%u devs=%u frames=%u rssi=%d age=%lus", copy[i].pan, copy[i].ch, copy[i].devs, copy[i].n, copy[i].rssi,
                      (unsigned long)((now - copy[i].last) / 1000));
        return 0;
    }
    napp_mutex_take(mx);
    char per[80];
    int k = 0;
    for(int c = 0; c < 16 && k < (int)sizeof(per) - 8; c++) if(VW->ch_n[c]) k += snprintf(per + k, sizeof(per) - (size_t)k, " %d:%u", c + 11, VW->ch_n[c]);
    per[k] = 0;
    const unsigned fr = VW->frames, ac = VW->acks, nd = VW->ndev, nn = VW->nnet, li = VW->lines;
    napp_mutex_give(mx);
    node_emit("ZB stat %s ch=%u mode=%s frames=%u acks=%u nets=%u devs=%u lines=%u per_ch%s", job_is_zigbee() ? "on" : "off", listen_ch,
              P.ch ? "fixed" : "hop", fr, ac, nn, nd, li, k ? per : " -");
    return 0;
}

static void close_app(void) { napp_lines(NULL); want_on = false; }
static const napp_t APP = {NAPP_API, "ZIGBEE", draw, key, tick, NULL, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mx = napp_mutex_new();
    VW = napp_alloc(sizeof(view_t));
    if(!VW || !mx) return -1;
    if(!napp_prefs_load(&P, sizeof(P)) || P.view >= NV || (P.ch && (P.ch < 11 || P.ch > 26))) { P.view = V_HIVE; P.ch = 0; }
    napp_lines(on_line);
    napp_register(&APP);
    return 0;
}
