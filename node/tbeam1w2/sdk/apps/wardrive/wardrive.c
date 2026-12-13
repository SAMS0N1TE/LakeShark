/* WARDRIVE: the S3's own Wi-Fi and BLE, scanned by the node (`wd on`), seen
 * here from the node's own lines (napp_lines): WF for an access point, BL for
 * a BLE device, DT for a tracker that stays with us. The node writes the
 * WiGLE CSV (/sd/node/NNNN_wigle.csv) for every WF and BL line it emits while
 * the GPS has a fix; Wi-Fi is not on the LR2021's bus, so the card is written
 * while it scans.
 *
 *   SKYLINE  the newest network's name on split flaps, and the 2.4 GHz
 *            channels 1..13 as towers that grow when a new access point is
 *            heard on them (and only then).
 *   WIFI     access points, newest first: name, level, channel, security,
 *            how often and how long ago.
 *   BLE      BLE devices, trackers first: name or address, kind, level.
 *   STATS    counts, open networks, trackers, CSV rows, GPS, new per minute.
 *
 * Keys: LEFT / RIGHT switch the view, OK starts or stops the scan, UP / DOWN
 * move in a list. Console: wardrive start | stop | stat */
#include "napp.h"
#include "napp_flap.h"

#define NAP 256
#define NBL 128
#define NTAG 16
#define NFLAP 14
#define HIST 12                     /* 10 s bins, two minutes */

typedef struct { uint8_t a[6]; char ssid[33], auth[8]; uint8_t ch; int8_t rssi, best; uint16_t n; uint32_t first, last; } ap_t;
typedef struct { uint8_t a[6]; char name[20], kind[10]; int8_t rssi; uint16_t n; uint32_t first, last; bool tag; } bl_t;
typedef struct {
    ap_t ap[NAP]; bl_t bl[NBL];
    unsigned nap, nbl, ntag, open, csv, lines, dropped;
    unsigned ch_n[14];              /* access points first heard on each channel */
    uint16_t hist[HIST];            /* new devices per 10 s */
    uint32_t hist_t0;
    char newest[33];
    uint32_t newest_ms, change;
} view_t;
static view_t *VW;
static void *mx;

static struct { uint8_t view; } P;
enum { V_SKY, V_WIFI, V_BLE, V_STATS, NV };
static int cur[NV], top[NV];

/* ------------------------------------------------------------ the node's lines */
static bool mac(const char *s, uint8_t a[6])
{
    unsigned b[6];
    if(sscanf(s, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for(int i = 0; i < 6; i++) a[i] = (uint8_t)b[i];
    return true;
}
static void hist_add(uint32_t now)
{
    if(!VW->hist_t0) VW->hist_t0 = now;
    while(now - VW->hist_t0 >= 10000) {
        memmove(VW->hist, VW->hist + 1, sizeof(VW->hist) - sizeof(VW->hist[0]));
        VW->hist[HIST - 1] = 0;
        VW->hist_t0 += 10000;
    }
    VW->hist[HIST - 1]++;
}
static int oldest_ap(void)
{
    int o = 0;
    for(int i = 1; i < NAP; i++) if(VW->ap[i].last < VW->ap[o].last) o = i;
    return o;
}
static void on_wf(const char *l, uint32_t now)
{
    /* WF <bssid> <rssi> <ch> <auth> <ssid> */
    char m[18], auth[8];
    int rssi, off = 0;
    unsigned ch;
    if(sscanf(l, "WF %17s %d %u %7s %n", m, &rssi, &ch, auth, &off) < 4) return;
    uint8_t a[6];
    if(!mac(m, a)) return;
    int i = -1;
    for(unsigned k = 0; k < VW->nap && k < NAP; k++) if(!memcmp(VW->ap[k].a, a, 6)) { i = (int)k; break; }
    const bool fresh = i < 0;
    if(fresh) {
        i = VW->nap < NAP ? (int)VW->nap++ : oldest_ap();
        memset(&VW->ap[i], 0, sizeof(ap_t));
        memcpy(VW->ap[i].a, a, 6);
        VW->ap[i].first = now;
        VW->ap[i].best = -127;
        if(ch >= 1 && ch <= 14) VW->ch_n[ch - 1]++;
        if(!strcmp(auth, "open")) VW->open++;
        hist_add(now);
    }
    ap_t *p = &VW->ap[i];
    strlcpy(p->ssid, off ? l + off : "", sizeof(p->ssid));
    strlcpy(p->auth, auth, sizeof(p->auth));
    p->ch = (uint8_t)ch;
    p->rssi = (int8_t)rssi;
    if(rssi > p->best) p->best = (int8_t)rssi;
    p->n++;
    p->last = now;
    if(fresh) {
        strlcpy(VW->newest, p->ssid[0] && strcmp(p->ssid, "<hidden>") ? p->ssid : "HIDDEN", sizeof(VW->newest));
        VW->newest_ms = now;
    }
}
static void on_bl(const char *l, uint32_t now, bool tracker)
{
    /* BL <addr> <atype> <rssi> <kind> <name>  |  DT tracker <addr> <kind> seen=.. n=.. rssi=.. */
    char m[18], kind[10] = "-";
    int rssi = -127, off = 0;
    unsigned at;
    if(tracker) {
        const char *r = strstr(l, "rssi=");
        if(sscanf(l, "DT tracker %17s %9s", m, kind) < 2) return;
        if(r) rssi = atoi(r + 5);
    } else if(sscanf(l, "BL %17s %u %d %9s %n", m, &at, &rssi, kind, &off) < 4) return;
    uint8_t a[6];
    if(!mac(m, a)) return;
    int i = -1;
    for(unsigned k = 0; k < VW->nbl && k < NBL; k++) if(!memcmp(VW->bl[k].a, a, 6)) { i = (int)k; break; }
    if(i < 0) {
        if(VW->nbl < NBL) i = (int)VW->nbl++;
        else { i = 0; for(int k = 1; k < NBL; k++) if(!VW->bl[k].tag && VW->bl[k].last < VW->bl[i].last) i = k; }
        memset(&VW->bl[i], 0, sizeof(bl_t));
        memcpy(VW->bl[i].a, a, 6);
        VW->bl[i].first = now;
        hist_add(now);
    }
    bl_t *b = &VW->bl[i];
    if(!tracker && off && strcmp(l + off, "-")) strlcpy(b->name, l + off, sizeof(b->name));
    if(strcmp(kind, "-")) strlcpy(b->kind, kind, sizeof(b->kind));
    if(tracker && !b->tag) { b->tag = true; VW->ntag++; }
    b->rssi = (int8_t)rssi;
    b->n++;
    b->last = now;
}
static void on_line(const char *l)
{
    if(!VW) return;
    const bool wf = !strncmp(l, "WF ", 3), bl = !strncmp(l, "BL ", 3), dt = !strncmp(l, "DT tracker ", 11);
    if(!wf && !bl && !dt) return;
    if(!napp_mutex_take_ms(mx, 30)) { VW->dropped++; return; }
    const uint32_t now = napp_ms();
    VW->lines++;
    if(wf) on_wf(l, now);
    else on_bl(l, now, dt);
    if(!dt) {
        napp_gps_t g;
        napp_gps_info(&g);
        if(g.fix) VW->csv++;   /* the node writes this line to the WiGLE CSV */
    }
    VW->change++;
    napp_mutex_give(mx);
}
static bool scanning(void) { return (napp_job() & NAPP_JOB_WARDRIVE) != 0; }

/* ------------------------------------------------------------ SKYLINE */
static flap_t F[NFLAP];
static uint8_t tower_from[13], tower_to[13];
static uint32_t tower_t0[13];
static unsigned seen_ch[13];
#define TOWER_MS 240
static unsigned tower_max = 3;     /* the busiest channel sets the scale (3 at least) */
static int tower_h(unsigned n)
{
    /* log scale to the busiest channel: a tower of one AP still stands 4 px */
    if(!n) return 0;
    const float h = 4.0f + 23.0f * log10f(1.0f + (float)n) / log10f(1.0f + (float)tower_max);
    return h > 27.0f ? 27 : (int)(h + 0.5f);
}
static char flap_char(char c)
{
    if(c >= 'a' && c <= 'z') c = (char)(c - 32);
    if((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ' ') return c;
    return c ? '-' : ' ';
}
static void draw_sky(uint32_t now)
{
    clear();
    header("WARDRIVE", scanning() ? "SCAN" : "OFF");
    bool moving = false;
    /* the newest name on flaps: a new network flips them, left to right */
    char nm[NFLAP + 1];
    napp_mutex_take(mx);
    const char *src = VW->newest;
    for(int i = 0; i < NFLAP; i++) nm[i] = flap_char(i < (int)strlen(src) ? src[i] : ' ');
    unsigned ch[13];
    for(int c = 0; c < 13; c++) ch[c] = VW->ch_n[c];
    const unsigned nap = VW->nap, nbl = VW->nbl, ntag = VW->ntag;
    napp_mutex_give(mx);
    for(int i = 0; i < NFLAP; i++) {
        flap_set(&F[i], nm[i], now, (uint32_t)i * 35);
        moving |= flap_draw(&F[i], now);
    }
    if(!src[0] && !nap) {
        small(2, 15, scanning() ? "LISTENING ON 1-13" : "OK STARTS THE SCAN", true);
    }
    /* towers: channel c grows from its old height when a new AP lands on it */
    const int base = 54, x0 = 6;
    unsigned mx_n = 3;
    for(int c = 0; c < 13; c++) if(ch[c] > mx_n) mx_n = ch[c];
    if(mx_n != tower_max) {
        /* a new busiest channel: every tower moves to the new scale together */
        for(int c = 0; c < 13; c++) {
            const unsigned keep = tower_max;
            const int from = tower_h(seen_ch[c]);
            tower_max = mx_n;
            if(seen_ch[c] == ch[c] && tower_h(ch[c]) != from) { tower_from[c] = (uint8_t)from; tower_to[c] = (uint8_t)tower_h(ch[c]); tower_t0[c] = now; }
            tower_max = keep;
        }
        tower_max = mx_n;
    }
    for(int c = 0; c < 13; c++) {
        const int want = tower_h(ch[c]);
        if(ch[c] != seen_ch[c]) {
            tower_from[c] = (uint8_t)(tower_t0[c] && now - tower_t0[c] < TOWER_MS ? tower_to[c] : tower_h(seen_ch[c]));
            tower_to[c] = (uint8_t)want;
            tower_t0[c] = now;
            seen_ch[c] = ch[c];
        }
        int h = want;
        if(tower_t0[c] && now - tower_t0[c] < TOWER_MS) {
            const float t = (float)(now - tower_t0[c]) / TOWER_MS;
            h = tower_from[c] + (int)((tower_to[c] - tower_from[c]) * ease_out(t) + 0.5f);
            moving = true;
        }
        const int x = x0 + c * 9;
        if(h > 0) {
            fill(x, base - h + 1, x + 7, base, true);
            /* windows: a dark slot every 4 rows, so a tower reads as a tower */
            for(int y = base - h + 3; y <= base - 8; y += 4) hline(x + 2, x + 5, y, false);
        }
        if(c == 0 || c == 5 || c == 10) {   /* the three channels most APs use, named */
            char b[3];
            snprintf(b, sizeof(b), "%d", c + 1);
            if(h >= 9) small(x + 4 - small_w(b) / 2, base - 5, b, false);
            else small(x + 4 - small_w(b) / 2, base - 6 - h, b, true);
        }
    }
    hline(0, 127, base + 1, true);
    char s[40];
    snprintf(s, sizeof(s), "WIFI %u  BLE %u", nap, nbl);
    char tag[16] = "";
    if(ntag) snprintf(tag, sizeof(tag), "TAG %u", ntag);
    strip(s, ntag ? tag : NULL);
    if(moving) napp_next_frame(25);
}

/* ------------------------------------------------------------ lists */
static int by_last_ap(const void *a, const void *b)
{
    const ap_t *x = *(const ap_t *const *)a, *y = *(const ap_t *const *)b;
    return x->last == y->last ? y->rssi - x->rssi : (x->last < y->last ? 1 : -1);
}
static int by_bl(const void *a, const void *b)
{
    const bl_t *x = *(const bl_t *const *)a, *y = *(const bl_t *const *)b;
    if(x->tag != y->tag) return x->tag ? -1 : 1;
    return x->last == y->last ? y->rssi - x->rssi : (x->last < y->last ? 1 : -1);
}
static row_t ROWS[NAP];
static const void *ORD[NAP];
static void draw_wifi(uint32_t now)
{
    napp_mutex_take(mx);
    const int n = (int)VW->nap;
    for(int i = 0; i < n; i++) ORD[i] = &VW->ap[i];
    qsort(ORD, (size_t)n, sizeof(ORD[0]), by_last_ap);
    for(int i = 0; i < n; i++) {
        const ap_t *p = ORD[i];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        strlcpy(r->label, p->ssid[0] && strcmp(p->ssid, "<hidden>") ? p->ssid : "(HIDDEN)", sizeof(r->label));
        snprintf(r->state, sizeof(r->state), "%d", p->rssi);
        char age[8];
        age_str(age, sizeof(age), now - p->last);
        snprintf(r->info, sizeof(r->info), "CH%u %s %ux %s", p->ch, upper(p->auth), p->n, age);
        r->ic = &IC_WIFI;
    }
    char badge[8];
    snprintf(badge, sizeof(badge), "%d", n);
    napp_mutex_give(mx);
    if(!n) { clear(); header("WIFI", "0"); empty_note(scanning() ? "LISTENING" : "NOT SCANNING", "OK STARTS THE SCAN"); return; }
    list_draw("WIFI", badge, ROWS, n, &cur[V_WIFI], &top[V_WIFI]);
}
static void draw_ble(uint32_t now)
{
    napp_mutex_take(mx);
    const int n = (int)VW->nbl;
    for(int i = 0; i < n; i++) ORD[i] = &VW->bl[i];
    qsort(ORD, (size_t)n, sizeof(ORD[0]), by_bl);
    for(int i = 0; i < n; i++) {
        const bl_t *b = ORD[i];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        if(b->name[0]) strlcpy(r->label, b->name, sizeof(r->label));
        else snprintf(r->label, sizeof(r->label), "%02X%02X%02X%02X%02X%02X", b->a[0], b->a[1], b->a[2], b->a[3], b->a[4], b->a[5]);
        snprintf(r->state, sizeof(r->state), "%d", b->rssi);
        char age[8];
        age_str(age, sizeof(age), now - b->last);
        snprintf(r->info, sizeof(r->info), "%s%s %ux %s", b->tag ? "TRACKER " : "", b->kind[0] ? upper(b->kind) : "BLE", b->n, age);
        r->ic = b->tag ? &IC_EYE : &IC_BLE;
    }
    char badge[8];
    snprintf(badge, sizeof(badge), "%d", n);
    napp_mutex_give(mx);
    if(!n) { clear(); header("BLE", "0"); empty_note(scanning() ? "LISTENING" : "NOT SCANNING", "OK STARTS THE SCAN"); return; }
    list_draw("BLE", badge, ROWS, n, &cur[V_BLE], &top[V_BLE]);
}
static void draw_stats(uint32_t now)
{
    clear();
    header("WD STATS", scanning() ? "SCAN" : "OFF");
    napp_gps_t g;
    napp_gps_info(&g);
    napp_mutex_take(mx);
    int8_t sp[HIST];
    int hi = 1;
    /* roll the bins to now, so a quiet minute reads as quiet */
    if(VW->hist_t0) while(now - VW->hist_t0 >= 10000) {
        memmove(VW->hist, VW->hist + 1, sizeof(VW->hist) - sizeof(VW->hist[0]));
        VW->hist[HIST - 1] = 0;
        VW->hist_t0 += 10000;
    }
    unsigned per_min = 0;
    for(int i = 0; i < HIST; i++) { if(VW->hist[i] > hi) hi = VW->hist[i]; if(i >= HIST - 6) per_min += VW->hist[i]; }
    for(int i = 0; i < HIST; i++) sp[i] = (int8_t)(VW->hist[i] > 127 ? 127 : VW->hist[i]);
    textf(0, 11, false, "WIFI %u  OPEN %u", VW->nap, VW->open);
    textf(0, 20, false, "BLE %u  TRACKER %u", VW->nbl, VW->ntag);
    textf(0, 29, false, "CSV %u  NEW/MIN %u", VW->csv, per_min);
    napp_mutex_give(mx);
    if(g.fix) textf(0, 38, false, "GPS %u SATS  HDOP %.1f", g.sats, (double)g.hdop);
    else textf(0, 38, false, "GPS NO FIX: NO CSV");
    small(0, 49, "NEW 2 MIN", true);
    spark(44, 47, 127, 55, sp, HIST, 0, hi);
    strip(g.fix ? "WIGLE CSV ON THE CARD" : "CSV WAITS FOR A FIX", NULL);
}

static void draw(uint32_t now)
{
    switch(P.view) {
    case V_WIFI: draw_wifi(now); break;
    case V_BLE: draw_ble(now); break;
    case V_STATS: draw_stats(now); break;
    default: draw_sky(now); break;
    }
    if(P.view != V_SKY) napp_next_frame(1000);   /* ages */
}

static void scan(bool on) { napp_node_cmd(on ? "wd on" : "wd off"); }
static bool key(int k, uint32_t now)
{
    (void)now;
    if(k == UI_LEFT) {
        if(P.view == V_SKY) return false;
        P.view--;
        napp_prefs_save(&P, sizeof(P));
        return true;
    }
    if(k == UI_RIGHT) { P.view = (uint8_t)((P.view + 1) % NV); napp_prefs_save(&P, sizeof(P)); return true; }
    if(k == UI_OK) { scan(!scanning()); toast(scanning() ? "SCAN OFF" : "SCAN ON", now); return true; }
    if((k == UI_UP || k == UI_DOWN) && (P.view == V_WIFI || P.view == V_BLE)) {
        const int n = (int)(P.view == V_WIFI ? VW->nap : VW->nbl);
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
    if(argc >= 1 && !strcmp(argv[0], "start")) { scan(true); return 0; }
    if(argc >= 1 && !strcmp(argv[0], "stop")) { scan(false); return 0; }
    napp_gps_t g;
    napp_gps_info(&g);
    napp_mutex_take(mx);
    char newest[33];
    strlcpy(newest, VW->newest, sizeof(newest));
    const unsigned nap = VW->nap, nbl = VW->nbl, ntag = VW->ntag, open = VW->open, csv = VW->csv, lines = VW->lines, dropped = VW->dropped;
    napp_mutex_give(mx);
    node_emit("WD %s wifi=%u open=%u ble=%u trackers=%u lines=%u dropped=%u csv=%u fix=%d newest=%s", scanning() ? "on" : "off",
              nap, open, nbl, ntag, lines, dropped, csv, g.fix, newest[0] ? newest : "-");
    return 0;
}

static void close_app(void) { napp_lines(NULL); }
static const napp_t APP = {NAPP_API, "WARDRIVE", draw, key, NULL, NULL, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mx = napp_mutex_new();
    VW = napp_alloc(sizeof(view_t));
    if(!VW || !mx) return -1;
    if(!napp_prefs_load(&P, sizeof(P)) || P.view >= NV) P.view = V_SKY;
    for(int i = 0; i < NFLAP; i++) { F[i].kind = SMALL; F[i].x = (int16_t)(1 + i * 9); F[i].y = 13; F[i].cur = F[i].from = ' '; }
    napp_lines(on_line);
    napp_register(&APP);
    return 0;
}
