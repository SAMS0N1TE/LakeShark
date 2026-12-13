/* MESH RX: Meshtastic and MeshCore listening, on the node's own MESH job (the
 * LR2021's LoRa modem, the same job the P4 uses as its second mesh radio).
 * The job decodes; this app reads its lines (napp_lines):
 *
 *   MS T <from>><to> id=<id> <what> rssi= snr= hop= ch=<hash> <text|name|pos>
 *   MS C <id> <type> rssi= snr= path= len= <name>
 *
 *   SKY    us in the middle, every node heard on a ring by its hops (direct,
 *          1, 2, 3 or more), lit as strong as it came in; the newest has a
 *          line to us. Beside it the newest packet: who, what, SNR, level.
 *          While the job listens the screen is held between packets (the
 *          OLED's bus reads as noise below 1 GHz): it redraws per packet.
 *   NODES  every node: name, SNR, kind, last packet, level, hops, how long ago
 *   LOG    packets, newest first
 *
 * Keys: OK starts or stops listening, UP / DOWN pick the preset (it starts
 * again on the new one), LEFT / RIGHT switch the view and move in a list.
 * Receive only: the app never arms the node's mesh transmit.
 * Console: meshrx start [LF|MF|SF|LS|MS|SS|LM|MC] | stop | stat | nodes */
#include "napp.h"

#define NN 32
#define NLOG 24
typedef struct {
    uint32_t id; char kind;         /* 'T' Meshtastic, 'C' MeshCore */
    char name[16], last[8];
    int8_t rssi; int16_t snr10;
    uint8_t hops, ch; bool has_ch;
    uint16_t n; uint32_t first, last_ms;
    uint8_t ang;                    /* where on its ring, from its id */
} node_t;
typedef struct { uint8_t node; char what[8]; int16_t snr10; int8_t rssi; uint32_t ms; char text[24]; } logl_t;
typedef struct {
    node_t node[NN]; unsigned nn;
    logl_t log[NLOG]; unsigned log_head, log_n;
    unsigned pkts, lines, dropped;
    int newest;                     /* node index of the last packet, -1 none */
    char preset[16]; uint32_t hz;   /* from the job's OK line */
    uint32_t change;
} view_t;
static view_t *VW;
static void *mx;

static const struct { const char *tag, *name; } PS[] = {
    {"LF", "LONGFAST"}, {"MF", "MEDIUMFAST"}, {"SF", "SHORTFAST"}, {"LS", "LONGSLOW"},
    {"MS", "MEDIUMSLOW"}, {"SS", "SHORTSLOW"}, {"LM", "LONGMOD"}, {"MC", "MESHCORE"},
};
#define NPS (int)(sizeof(PS) / sizeof(PS[0]))
static struct { uint8_t view, preset; } P = {0, 7};
enum { V_SKY, V_NODES, V_LOG, NV };
static int cur[NV], top[NV];

/* ------------------------------------------------------------ lines */
static int tenths(const char *p)
{
    /* "-7.5" -> -75, "15" -> 150, "0.25" -> 2 */
    bool neg = *p == '-';
    if(neg || *p == '+') p++;
    int v = 0;
    while(*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    v *= 10;
    if(*p == '.' && p[1] >= '0' && p[1] <= '9') v += p[1] - '0';
    return neg ? -v : v;
}
static const char *field(const char *l, const char *key)
{
    const char *p = strstr(l, key);
    return p ? p + strlen(key) : NULL;
}
static int node_ix(uint32_t id, char kind, uint32_t now)
{
    for(unsigned i = 0; i < VW->nn; i++) if(VW->node[i].id == id && VW->node[i].kind == kind) return (int)i;
    int i;
    if(VW->nn < NN) i = (int)VW->nn++;
    else { i = 0; for(int k = 1; k < NN; k++) if(VW->node[k].last_ms < VW->node[i].last_ms) i = k; }
    node_t *n = &VW->node[i];
    memset(n, 0, sizeof(*n));
    n->id = id; n->kind = kind; n->first = now;
    n->ang = (uint8_t)((id * 2654435761u) >> 24);
    if(kind == 'T') snprintf(n->name, sizeof(n->name), "!%08lx", (unsigned long)id);
    else snprintf(n->name, sizeof(n->name), "#%02lX", (unsigned long)(id & 0xFF));
    return i;
}
static void after_words(const char *l, int words, char *out, size_t n)
{
    /* the text after the first `words` space-separated words, trimmed */
    const char *p = l;
    for(int w = 0; w < words && p; w++) { p = strchr(p, ' '); if(p) while(*p == ' ') p++; }
    strlcpy(out, p ? p : "", n);
}
static void packet(int i, const char *what, int snr10, int rssi, const char *text, uint32_t now)
{
    node_t *n = &VW->node[i];
    strlcpy(n->last, what, sizeof(n->last));
    n->snr10 = (int16_t)snr10; n->rssi = (int8_t)rssi;
    n->n++; n->last_ms = now;
    logl_t *g = &VW->log[VW->log_head];
    g->node = (uint8_t)i; strlcpy(g->what, what, sizeof(g->what));
    g->snr10 = (int16_t)snr10; g->rssi = (int8_t)rssi; g->ms = now;
    strlcpy(g->text, text, sizeof(g->text));
    VW->log_head = (VW->log_head + 1) % NLOG;
    if(VW->log_n < NLOG) VW->log_n++;
    VW->pkts++;
    VW->newest = i;
}
static void on_ms_t(const char *l, uint32_t now)
{
    unsigned long from, to, id;
    char what[8];
    if(sscanf(l, "MS T %lx>%lx id=%lx %7s", &from, &to, &id, what) < 4) return;
    const char *r = field(l, "rssi="), *s = field(l, "snr="), *h = field(l, "hop="), *c = field(l, "ch=");
    const int i = node_ix((uint32_t)from, 'T', now);
    node_t *n = &VW->node[i];
    if(h) n->hops = (uint8_t)atoi(h);
    if(c) { n->ch = (uint8_t)strtoul(c, NULL, 16); n->has_ch = true; }
    char text[40] = "";
    if(c) after_words(c, 1, text, sizeof(text));   /* what comes after ch=xx */
    if(!strcmp(what, "NODE") && text[0]) strlcpy(n->name, text, sizeof(n->name));
    packet(i, what, s ? tenths(s) : 0, r ? atoi(r) : -127, text, now);
}
static void on_ms_c(const char *l, uint32_t now)
{
    unsigned long id;
    char what[8];
    if(sscanf(l, "MS C %lx %7s", &id, what) < 2) return;
    const char *r = field(l, "rssi="), *s = field(l, "snr="), *p = field(l, "path="), *ln = field(l, "len=");
    const int i = node_ix((uint32_t)id, 'C', now);
    node_t *n = &VW->node[i];
    if(p) n->hops = (uint8_t)atoi(p);
    char name[24] = "";
    if(ln) after_words(ln, 1, name, sizeof(name));
    if(name[0]) strlcpy(n->name, name, sizeof(n->name));
    packet(i, what, s ? tenths(s) : 0, r ? atoi(r) : -127, name, now);
}
static void on_line(const char *l)
{
    if(!VW) return;
    const bool t = !strncmp(l, "MS T ", 5), c = !strncmp(l, "MS C ", 5), ok = !strncmp(l, "OK mesh ", 8);
    if(!t && !c && !ok) return;
    if(!napp_mutex_take_ms(mx, 30)) { VW->dropped++; return; }
    const uint32_t now = napp_ms();
    VW->lines++;
    if(t) on_ms_t(l, now);
    else if(c) on_ms_c(l, now);
    else {
        /* OK mesh <name> <MHz> ... : what the job listens to */
        char name[16];
        unsigned mhz = 0, frac = 0;
        if(sscanf(l, "OK mesh %15s %u.%u", name, &mhz, &frac) >= 2) {
            strlcpy(VW->preset, name, sizeof(VW->preset));
            VW->hz = mhz * 1000000u + frac * 100u;
        }
    }
    VW->change++;
    napp_mutex_give(mx);
}

/* ------------------------------------------------------------ job */
static int job_preset(void)
{
    const int j = napp_job();
    return (j & 0xFF) == NAPP_JOB_MESH ? (j >> 16) & 0xFF : -1;
}
static bool listening(void) { const int p = job_preset(); return p >= 0 && p < NPS; }
static void listen(bool on)
{
    if(!on) { napp_node_cmd("stop"); return; }
    char c[16];
    snprintf(c, sizeof(c), "mesh %s", PS[P.preset].tag);
    napp_node_cmd(c);
}

/* ------------------------------------------------------------ SKY */
#define CX 31
#define CY 33
static int ring_r(uint8_t hops) { return hops == 0 ? 8 : hops == 1 ? 13 : hops == 2 ? 18 : 22; }
static void node_xy(const node_t *n, int *x, int *y)
{
    const float a = (float)n->ang * (6.2831853f / 256.0f);
    const int r = ring_r(n->hops);
    *x = CX + (int)lroundf(cosf(a) * r);
    *y = CY + (int)lroundf(sinf(a) * r);
}
static void draw_sky(uint32_t now)
{
    clear();
    const int pr = job_preset();
    header("MESH", pr >= 0 && pr < NPS ? PS[pr].tag : "OFF");
    /* the rings: direct, 1, 2, 3+ hops */
    for(int k = 0; k < 4; k++) circle(CX, CY, ring_r((uint8_t)k), true);
    napp_mutex_take(mx);
    const int nn = (int)VW->nn, nw = VW->newest;
    for(int i = 0; i < nn; i++) {
        const node_t *n = &VW->node[i];
        int x, y;
        node_xy(n, &x, &y);
        /* size by SNR: under -10 dB a 3 px frame, under 0 a 3 px block, else 5 px */
        if(i == nw) line(x, y, CX, CY, true);
        fill(x - 3, y - 3, x + 3, y + 3, false);   /* a dark gap so a node never merges with its ring */
        if(n->snr10 >= 0) fill(x - 2, y - 2, x + 2, y + 2, true);
        else if(n->snr10 >= -100) fill(x - 1, y - 1, x + 1, y + 1, true);
        else rframe(x - 1, y - 1, x + 1, y + 1, true);
        if(i == nw) rframe(x - 4, y - 4, x + 4, y + 4, true);   /* the newest: framed */
    }
    fill(CX - 3, CY - 3, CX + 3, CY + 3, false);
    fill(CX - 2, CY - 2, CX + 2, CY + 2, true);   /* us */
    px(CX, CY, false);
    /* the newest packet */
    const int X = 66;
    vline(X - 3, 11, 55, true);
    if(nw >= 0) {
        const node_t *n = &VW->node[nw];
        char nm[11];
        strlcpy(nm, n->name, sizeof(nm));
        text(X, 11, nm, false);
        small(X, 20, n->kind == 'T' ? "MESHTASTIC" : "MESHCORE", true);
        text(X, 26, upper(n->last), false);
        /* SNR in the big digits, its sign beside them */
        char s[12];
        const int sn = n->snr10;
        snprintf(s, sizeof(s), "%d", abs(sn) / 10);
        hline(X, X + 4, 43, true);
        if(sn >= 0) vline(X + 2, 41, 45, true);
        const int e = big(X + 7, 36, s, NULL, 1.0f);
        small(e + 2, 36, "SNR", true);
        small(e + 2, 44, "DB", true);
        char age[8];
        age_str(age, sizeof(age), now - n->last_ms);
        smallf(X, 51, "%d DBM %uH %s", n->rssi, n->hops, age);
    } else {
        small(X, 14, pr >= 0 ? "LISTENING" : "OK LISTENS", true);
        small(X, 22, PS[P.preset].name, true);
        small(X, 30, "UP/DOWN: PRESET", true);
    }
    char st[32];
    snprintf(st, sizeof(st), "%u NODES  %u PKTS", (unsigned)nn, VW->pkts);
    napp_mutex_give(mx);
    strip(st, NULL);
}

/* ------------------------------------------------------------ lists */
static row_t ROWS[NLOG > NN ? NLOG : NN];
static uint8_t ORD[NN];
static void draw_nodes(uint32_t now)
{
    napp_mutex_take(mx);
    const int n = (int)VW->nn;
    for(int i = 0; i < n; i++) ORD[i] = (uint8_t)i;
    for(int i = 1; i < n; i++)   /* newest first */
        for(int k = i; k > 0 && VW->node[ORD[k]].last_ms > VW->node[ORD[k - 1]].last_ms; k--) { const uint8_t t = ORD[k]; ORD[k] = ORD[k - 1]; ORD[k - 1] = t; }
    for(int i = 0; i < n; i++) {
        const node_t *d = &VW->node[ORD[i]];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        strlcpy(r->label, d->name, sizeof(r->label));
        snprintf(r->state, sizeof(r->state), "%+d", d->snr10 / 10);
        char age[8];
        age_str(age, sizeof(age), now - d->last_ms);
        if(d->kind == 'T' && d->has_ch) snprintf(r->info, sizeof(r->info), "MT %s %d %uH CH%02X %s", upper(d->last), d->rssi, d->hops, d->ch, age);
        else snprintf(r->info, sizeof(r->info), "%s %s %d %uH %ux %s", d->kind == 'T' ? "MT" : "MC", upper(d->last), d->rssi, d->hops, d->n, age);
        r->ic = &IC_ANT;
    }
    char badge[12];
    snprintf(badge, sizeof(badge), "%d", n);
    napp_mutex_give(mx);
    if(!n) { clear(); header("NODES", "0"); empty_note(listening() ? "LISTENING" : "NOT LISTENING", "OK LISTENS"); return; }
    list_draw("NODES", badge, ROWS, n, &cur[V_NODES], &top[V_NODES]);
}
static void draw_log(uint32_t now)
{
    napp_mutex_take(mx);
    const int n = (int)VW->log_n;
    for(int i = 0; i < n; i++) {
        const logl_t *g = &VW->log[(VW->log_head + NLOG - 1 - i) % NLOG];
        const node_t *d = &VW->node[g->node];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        snprintf(r->label, sizeof(r->label), "%.7s %s", upper(g->what), d->name);
        snprintf(r->state, sizeof(r->state), "%+d", g->snr10 / 10);
        char age[8];
        age_str(age, sizeof(age), now - g->ms);
        snprintf(r->info, sizeof(r->info), "%s %d %s", age, g->rssi, g->text[0] ? g->text : (d->kind == 'T' ? "MESHTASTIC" : "MESHCORE"));
        r->ic = &IC_LINES;
    }
    char badge[12];
    snprintf(badge, sizeof(badge), "%u", VW->pkts);
    napp_mutex_give(mx);
    if(!n) { clear(); header("MESH LOG", "0"); empty_note(listening() ? "LISTENING" : "NOT LISTENING", "OK LISTENS"); return; }
    list_draw("MESH LOG", badge, ROWS, n, &cur[V_LOG], &top[V_LOG]);
}

static void draw(uint32_t now)
{
    if(P.view == V_NODES) draw_nodes(now);
    else if(P.view == V_LOG) draw_log(now);
    else draw_sky(now);
    napp_next_frame(1000);   /* ages, when the screen is not held */
}

static bool key(int k, uint32_t now)
{
    if(k == UI_LEFT) { if(P.view == V_SKY) return false; P.view--; napp_prefs_save(&P, sizeof(P)); return true; }
    if(k == UI_RIGHT) { P.view = (uint8_t)((P.view + 1) % NV); napp_prefs_save(&P, sizeof(P)); return true; }
    if(k == UI_OK) { const bool on = listening(); listen(!on); toast(on ? "STOPPED" : PS[P.preset].name, now); return true; }
    if(k == UI_UP || k == UI_DOWN) {
        if(P.view == V_SKY) {
            P.preset = (uint8_t)((P.preset + (k == UI_UP ? NPS - 1 : 1)) % NPS);
            if(listening()) listen(true);
            else napp_prefs_save(&P, sizeof(P));
            toast(PS[P.preset].name, now);
            return true;
        }
        const int n = (int)(P.view == V_NODES ? VW->nn : VW->log_n);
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
    if(argc >= 1 && !strcmp(argv[0], "start")) {
        if(argc >= 2) for(int i = 0; i < NPS; i++) if(!strcasecmp(argv[1], PS[i].tag)) P.preset = (uint8_t)i;
        if(!napp_radio_running()) napp_prefs_save(&P, sizeof(P));
        listen(true);
        return 0;
    }
    if(argc >= 1 && !strcmp(argv[0], "stop")) { listen(false); return 0; }
    if(argc >= 1 && !strcmp(argv[0], "nodes")) {
        const uint32_t now = napp_ms();
        napp_mutex_take(mx);
        node_t copy[NN];
        const unsigned n = VW->nn;
        memcpy(copy, VW->node, sizeof(copy));
        napp_mutex_give(mx);
        for(unsigned i = 0; i < n; i++)
            node_emit("MN %c %08lx %s %s snr=%d.%d rssi=%d hops=%u n=%u age=%lus", copy[i].kind, (unsigned long)copy[i].id, copy[i].name,
                      copy[i].last, copy[i].snr10 / 10, abs(copy[i].snr10 % 10), copy[i].rssi, copy[i].hops, copy[i].n,
                      (unsigned long)((now - copy[i].last_ms) / 1000));
        return 0;
    }
    napp_mutex_take(mx);
    const unsigned nn = VW->nn, pk = VW->pkts, lines = VW->lines, dr = VW->dropped;
    char ps[16];
    strlcpy(ps, VW->preset[0] ? VW->preset : "-", sizeof(ps));
    napp_mutex_give(mx);
    const int pr = job_preset();
    node_emit("MN stat %s job=%s nodes=%u pkts=%u lines=%u dropped=%u", listening() ? "on" : "off", pr >= 0 && pr < NPS ? ps : "-", nn, pk, lines, dr);
    return 0;
}

static void close_app(void) { napp_lines(NULL); }
static const napp_t APP = {NAPP_API, "MESH RX", draw, key, NULL, NULL, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mx = napp_mutex_new();
    VW = napp_alloc(sizeof(view_t));
    if(!VW || !mx) return -1;
    VW->newest = -1;
    if(!napp_prefs_load(&P, sizeof(P)) || P.view >= NV || P.preset >= NPS) { P.view = V_SKY; P.preset = 7; }
    napp_lines(on_line);
    napp_register(&APP);
    return 0;
}
