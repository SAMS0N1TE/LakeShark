/* LORA SNIFF: any LoRa channel, every frame the LR2021 hears on it.
 *
 * A preset (Meshtastic's, MeshCore's, LoRaWAN's US uplinks) or your own
 * frequency, spreading factor, bandwidth, coding rate, sync word and
 * preamble. Every frame: time, length, RSSI, SNR, airtime and its first
 * bytes; frames whose CRC or header failed are counted (they are something
 * on the channel, not readable). Receive only.
 *
 *   RAIN  time runs right to left, 2 minutes across in one-second steps: a frame is a solid bar as
 *         wide as its airtime (2 px at least) and as tall as it stood over the floor; a
 *         failed one is an open bar. The floor is the line under them.
 *   LOG   the frames, newest first; OK opens one: its bytes in hex and text.
 *
 * Keys: LEFT / RIGHT switch the view, OK starts or opens, MENU (CONFIG)
 * sets the channel. Console: app do start [preset|MHz sf bw_khz [cr sync pre]]
 * | stop | stat | presets. The LR2021 trap: a receive preamble much shorter
 * than the sender's loses every frame, so a preset uses the sender's. */
#include "napp.h"

/* ------------------------------------------------------------ settings */
typedef struct { const char *name; uint32_t hz; uint32_t bw; uint8_t sf, cr, sync, pre; } preset_t;
static const preset_t PRE[] = {
    {"LONGFAST", 906875000u, 250000, 11, 5, 0x2B, 16},
    {"MEDIUMFAST", 913125000u, 250000, 9, 5, 0x2B, 16},
    {"SHORTFAST", 918875000u, 250000, 7, 5, 0x2B, 16},
    {"LONGSLOW", 905312500u, 125000, 12, 8, 0x2B, 16},
    {"MESHCORE", 910525000u, 62500, 7, 5, 0x12, 32},
    {"LORAWAN 903.9", 903900000u, 125000, 7, 5, 0x34, 8},
    {"LORAWAN SF10", 903900000u, 125000, 10, 5, 0x34, 8},
    {"433.175 SF12", 433175000u, 125000, 12, 5, 0x12, 8},
};
#define NPRE (int)(sizeof(PRE) / sizeof(PRE[0]))
static struct { uint32_t hz, bw; uint8_t sf, cr, sync, pre; int8_t preset; uint8_t view, pad[2]; } P;
static void use_preset(int i)
{
    P.preset = (int8_t)i; P.hz = PRE[i].hz; P.bw = PRE[i].bw; P.sf = PRE[i].sf; P.cr = PRE[i].cr;
    P.sync = PRE[i].sync; P.pre = PRE[i].pre;
}

/* ------------------------------------------------------------ frames */
#define FR 32
typedef struct { uint32_t ms; int16_t rssi10, snr4; uint16_t len, air; bool bad; uint8_t b[64]; } frame_t;
typedef struct {
    frame_t f[FR];
    int head, n;
    uint32_t good, bad, pre_seen;
    int floor10;            /* the channel's floor, tenths of a dBm */
    bool floor_ok;
    uint32_t change, started_ms;
    int err;
} view_t;
static view_t *VW;
static void *mx;

static unsigned airtime_ms(unsigned len)
{
    if(P.sf < 5 || P.sf > 12 || !P.bw) return 0;
    const double ts = (double)(1u << P.sf) / P.bw;
    const int de = ts >= 0.016 ? 1 : 0;
    double sym = ceil((8.0 * len - 4.0 * P.sf + 28 + 16) / (4.0 * (P.sf - 2 * de)));
    if(sym < 0) sym = 0;
    return (unsigned)ceil((P.pre + 4.25 + 8 + sym * P.cr) * ts * 1000.0);
}

static void add(const frame_t *f)
{
    napp_mutex_take(mx);
    VW->head = (VW->head + 1) % FR;
    VW->f[VW->head] = *f;
    if(VW->n < FR) VW->n++;
    if(f->bad) VW->bad++; else VW->good++;
    VW->change++;
    napp_mutex_give(mx);
}

/* ------------------------------------------------------------ radio job */
static int put(uint16_t op, const uint8_t *a, unsigned n) { return napp_lr_cmd(op, a, n); }

static int lora_open(void)
{
    int e = napp_lr_open(P.hz);
    if(e) return e;
    const uint32_t w = napp_lr_hz(P.hz);
    const uint8_t freq[4] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w};
    const uint8_t bw = P.bw == 62500u ? 0x03 : P.bw == 125000u ? 0x04 : P.bw == 250000u ? 0x05 : 0x06;
    const bool ldro = ((uint64_t)1 << P.sf) * 1000000ull >= 16000ull * P.bw;
    const uint8_t mod[2] = {(uint8_t)(P.sf << 4 | bw), (uint8_t)((P.cr - 4) << 4 | (ldro ? 1 : 0))};
    const uint8_t pkt[4] = {0, P.pre, 255, 2};   /* explicit header, CRC on, IQ normal */
    const uint8_t all[4] = {0xFF, 0xFF, 0xFF, 0xFF}, cont[3] = {0xFF, 0xFF, 0xFF};
    e = put(0x0220, mod, 2);
    if(!e) e = put(0x0200, freq, 4);
    if(!e) e = put(0x0221, pkt, 4);
    if(!e) e = put(0x0223, &P.sync, 1);
    uint32_t tol = 0;   /* frequency error up to a third of the bandwidth, as the MESH job */
    if(!e) e = napp_lr_reg(0xF30A2C, &tol, false);
    if(!e) { tol = (tol & ~0x00030000u) | 0x00010000u; e = napp_lr_reg(0xF30A2C, &tol, true); }
    if(!e) e = put(0x0116, all, 4);
    if(!e) e = napp_lr_fifo(NULL, 0);
    if(!e) e = put(0x020C, cont, 3);
    return e;
}

static void radio(volatile bool *stop)
{
    napp_mutex_take(mx);
    VW->head = VW->n = 0; VW->good = VW->bad = VW->pre_seen = 0; VW->floor_ok = false; VW->err = 0;
    VW->started_ms = napp_ms(); VW->change++;
    napp_mutex_give(mx);
    const int e0 = lora_open();
    if(e0) { VW->err = e0; node_emit("ER lora radio %d", e0); return; }
    node_emit("OK lora %lu.%04lu sf%u bw%lu cr4/%u sync=%02X pre=%u", (unsigned long)(P.hz / 1000000),
              (unsigned long)(P.hz % 1000000 / 100), P.sf, (unsigned long)(P.bw / 1000), P.cr, P.sync, P.pre);
    unsigned tick = 0, fn = 0;
    int fsum = 0;
    while(!*stop) {
        napp_sleep_ms(10);
        uint8_t irq[4] = {0}, rs[2] = {0};
        const bool floor_now = ++tick % 25 == 0;
        if(napp_lr_get(0x0117, irq, 4)) continue;
        if(floor_now && !napp_lr_get(0x020B, rs, 2)) {
            fsum += -(int)((((unsigned)rs[0] << 1) | (rs[1] & 1u)) * 5);
            if(++fn == 8) { napp_mutex_take(mx); VW->floor10 = fsum / 8; VW->floor_ok = true; napp_mutex_give(mx); fsum = 0; fn = 0; }
        }
        const uint32_t q = (uint32_t)irq[0] << 24 | (uint32_t)irq[1] << 16 | (uint32_t)irq[2] << 8 | irq[3];
        if(q & (1u << 5)) VW->pre_seen++;
        if(q & ((1u << 22) | (1u << 9))) {
            /* CRC or header failed: a frame was there */
            frame_t f;
            memset(&f, 0, sizeof(f));
            uint8_t ri[2] = {0};
            napp_lr_get(0x020B, ri, 2);
            f.ms = napp_ms(); f.bad = true;
            f.rssi10 = (int16_t)-(int)((((unsigned)ri[0] << 1) | (ri[1] & 1u)) * 5);
            f.air = (uint16_t)airtime_ms(16);
            napp_lr_fifo(NULL, 0);
            add(&f);
            node_emit("LS bad %s rssi=%d", (q & (1u << 22)) ? "crc" : "header", f.rssi10 / 10);
            continue;
        }
        if(!(q & (1u << 18))) continue;
        uint8_t ln[2] = {0}, st[9] = {0};
        int e = napp_lr_get(0x0212, ln, 2);
        if(!e) e = napp_lr_get(0x022A, st, 9);
        unsigned n = (unsigned)ln[0] << 8 | ln[1];
        static uint8_t buf[256];
        if(n > sizeof(buf)) n = sizeof(buf);
        if(!e && n) e = napp_lr_fifo(buf, n);
        napp_lr_fifo(NULL, 0);
        if(e || !n) continue;
        frame_t f;
        memset(&f, 0, sizeof(f));
        f.ms = napp_ms(); f.len = (uint16_t)n;
        f.snr4 = (int8_t)st[2];
        f.rssi10 = (int16_t)-(int)((((unsigned)st[3] << 1) | ((st[5] >> 1) & 1u)) * 5);
        f.air = (uint16_t)airtime_ms(n);
        memcpy(f.b, buf, n < sizeof(f.b) ? n : sizeof(f.b));
        add(&f);
        char hex[2 * 16 + 1];
        const unsigned k = n < 16 ? n : 16;
        for(unsigned i = 0; i < k; i++) snprintf(hex + 2 * i, 3, "%02x", buf[i]);
        node_emit("LS %u rssi=%d snr=%d air=%u %s%s", n, f.rssi10 / 10, f.snr4 / 4, f.air, hex, n > 16 ? ".." : "");
    }
}

/* ------------------------------------------------------------ views */
enum { V_RAIN, V_LOG };
enum { PG_VIEW, PG_PKT, PG_CFG };
static int page = PG_VIEW, l_cur, l_top, c_cur, c_top, pk_at, pk_scroll;
static bool p_dirty;

static void chan_str(char *b, size_t n)
{
    if(P.preset >= 0) snprintf(b, n, "%s", PRE[P.preset].name);
    else snprintf(b, n, "SF%u %luK", P.sf, (unsigned long)(P.bw / 1000));
}

static void draw_rain(uint32_t now_ms)
{
    const uint32_t now = now_ms / 1000 * 1000;   /* the time axis steps once a second */
    clear();
    char c[24], b[48];
    chan_str(c, sizeof(c));
    header("LORA", napp_radio_running() ? c : "STOPPED");
    const int y0 = 11, y1 = 52;          /* bars stand on y1 */
    const uint32_t span = 120000;   /* two minutes across, a pixel a second */
    napp_mutex_take(mx);
    const int fl = VW->floor_ok ? VW->floor10 : -1200;
    /* the scale: floor at the bottom, 50 dB over it at the top */
    hline(0, 127, y1 + 1, true);
    for(int k = 0; k < VW->n; k++) {
        const frame_t *f = &VW->f[(VW->head - k + FR) % FR];
        const uint32_t age = f->ms > now ? 0 : now - f->ms;
        if(age > span) break;
        const int xr = 127 - (int)((uint64_t)age * 128 / span);
        int w = (int)((uint64_t)f->air * 128 / span);
        if(w < 2) w = 2;
        int over = (f->rssi10 - fl) / 10;
        if(over < 3) over = 3;
        if(over > 50) over = 50;
        const int h = over * (y1 - y0) / 50;
        const int xl = xr - w + 1;
        if(f->bad) { fill(xl, y1 - h, xr, y1, false); rframe(xl, y1 - h, xr, y1, true); }
        else fill(xl, y1 - h, xr, y1, true);
    }
    const uint32_t good = VW->good, bad = VW->bad;
    napp_mutex_give(mx);
    /* 30 s ticks under the line, moving with time */
    const uint32_t ph = now % 30000;
    for(int t = 0; t < 4; t++) {
        const int x = 127 - (int)((uint64_t)(ph + t * 30000u) * 128 / span);
        if(x >= 0) vline(x, y1 + 1, y1 + 3, true);
    }
    if(!napp_radio_running()) {
        small(4, 26, "OK STARTS LISTENING", true);
    } else if(!good && !bad) {
        small(4, 26, "LISTENING: NO FRAME YET", true);
    }
    if(VW->floor_ok) snprintf(b, sizeof(b), "%lu.%03lu  FLOOR %d", (unsigned long)(P.hz / 1000000), (unsigned long)(P.hz % 1000000 / 1000), fl / 10);
    else snprintf(b, sizeof(b), "%lu.%03lu MHZ", (unsigned long)(P.hz / 1000000), (unsigned long)(P.hz % 1000000 / 1000));
    char tag[16];
    snprintf(tag, sizeof(tag), "%lu/%lu", (unsigned long)good, (unsigned long)bad);
    strip(b, tag);
}

static void draw_log(uint32_t now)
{
    clear();
    char c[24];
    chan_str(c, sizeof(c));
    header("LORA LOG", c);
    napp_mutex_take(mx);
    const int n = VW->n;
    if(!n) {
        napp_mutex_give(mx);
        empty_note(napp_radio_running() ? "LISTENING" : "STOPPED", "NO FRAMES YET");
        return;
    }
    if(l_cur >= n) l_cur = n - 1;
    if(l_cur < l_top) l_top = l_cur;
    if(l_cur > l_top + 5) l_top = l_cur - 5;
    for(int r = 0; r < 6 && l_top + r < n; r++) {
        const frame_t *f = &VW->f[(VW->head - (l_top + r) + FR) % FR];
        const int y = 11 + r * 8;
        const bool sel = l_top + r == l_cur;
        if(sel) fill(0, y - 1, 127, y + 6, true);
        char a[8], b[40];
        age_str(a, sizeof(a), now - f->ms);
        if(f->bad) snprintf(b, sizeof(b), "%-4s BAD      %4d", a, f->rssi10 / 10);
        else snprintf(b, sizeof(b), "%-4s %3uB %+3d %4d %02X%02X", a, f->len, f->snr4 / 4, f->rssi10 / 10, f->b[0], f->b[1]);
        small(1, y, b, !sel);
    }
    napp_mutex_give(mx);
    char b[24];
    snprintf(b, sizeof(b), "%d OF %d", l_cur + 1, n);
    strip(b, "OK OPENS");
}

static void draw_pkt(uint32_t now)
{
    clear();
    napp_mutex_take(mx);
    if(pk_at >= VW->n) { napp_mutex_give(mx); page = PG_VIEW; return; }
    const frame_t f = VW->f[(VW->head - pk_at + FR) % FR];
    napp_mutex_give(mx);
    char b[40], a[8];
    snprintf(b, sizeof(b), "%uB", f.len);
    header("FRAME", b);
    const unsigned shown = f.len < sizeof(f.b) ? f.len : sizeof(f.b);
    const unsigned rows = (shown + 7) / 8;
    if(pk_scroll > (int)rows - 4) pk_scroll = rows > 4 ? (int)rows - 4 : 0;
    for(unsigned r = 0; r < 4 && pk_scroll + r < rows; r++) {
        const unsigned o = (pk_scroll + r) * 8;
        char h[40] = "", t[10] = "";
        int p = snprintf(h, sizeof(h), "%02X ", o);
        for(unsigned i = 0; i < 8 && o + i < shown; i++) {
            p += snprintf(h + p, sizeof(h) - p, "%02X", f.b[o + i]);
            t[i] = f.b[o + i] >= 32 && f.b[o + i] < 127 ? (char)f.b[o + i] : '.';
            t[i + 1] = 0;
        }
        small(0, 11 + r * 8, h, true);
        small(92, 11 + r * 8, upper(t), true);
    }
    age_str(a, sizeof(a), now - f.ms);
    snprintf(b, sizeof(b), "%d DBM  SNR %d  %u MS  %s", f.rssi10 / 10, f.snr4 / 4, f.air, a);
    strip(b, NULL);
}

static int cfg_rows(crow_t *r)
{
    int n = 0;
    r[n] = (crow_t){"PRESET", "", "A KNOWN CHANNEL", RK_VAL, 0, false};
    snprintf(r[n].val, sizeof(r[n].val), "%s", P.preset >= 0 ? PRE[P.preset].name : "OWN"); n++;
    r[n] = (crow_t){"MHZ", "", "LEFT/RIGHT 25 KHZ", RK_VAL, 1, false};
    snprintf(r[n].val, sizeof(r[n].val), "%lu.%04lu", (unsigned long)(P.hz / 1000000), (unsigned long)(P.hz % 1000000 / 100)); n++;
    r[n] = (crow_t){"SF", "", "SPREADING FACTOR", RK_VAL, 2, false}; snprintf(r[n].val, sizeof(r[n].val), "%u", P.sf); n++;
    r[n] = (crow_t){"BW", "", "BANDWIDTH", RK_VAL, 3, false};
    snprintf(r[n].val, sizeof(r[n].val), P.bw == 62500 ? "62.5K" : "%luK", (unsigned long)(P.bw / 1000)); n++;
    r[n] = (crow_t){"CR", "", "CODING RATE", RK_VAL, 4, false}; snprintf(r[n].val, sizeof(r[n].val), "4/%u", P.cr); n++;
    r[n] = (crow_t){"SYNC", "", "SYNC WORD", RK_VAL, 5, false}; snprintf(r[n].val, sizeof(r[n].val), "%02X", P.sync); n++;
    r[n] = (crow_t){"PREAMBLE", "", "THE SENDER'S, OR LONGER", RK_VAL, 6, false}; snprintf(r[n].val, sizeof(r[n].val), "%u", P.pre); n++;
    return n;
}
static void cfg_change(int id, int d)
{
    static const uint32_t BW[4] = {62500, 125000, 250000, 500000};
    if(id == 0) { int i = P.preset + d; if(i < 0) i = NPRE - 1; if(i >= NPRE) i = 0; use_preset(i); }
    else {
        P.preset = -1;
        if(id == 1) P.hz += (uint32_t)(d * 25000);
        else if(id == 2) { int s = P.sf + d; P.sf = (uint8_t)(s < 5 ? 12 : s > 12 ? 5 : s); }
        else if(id == 3) { int k = 0; while(k < 3 && BW[k] != P.bw) k++; k = (k + d + 4) % 4; P.bw = BW[k]; }
        else if(id == 4) { int c = P.cr + d; P.cr = (uint8_t)(c < 5 ? 8 : c > 8 ? 5 : c); }
        else if(id == 5) P.sync = (uint8_t)(P.sync + d);
        else { int p = P.pre + d * 4; P.pre = (uint8_t)(p < 8 ? 64 : p > 64 ? 8 : p); }
    }
    p_dirty = true;
}

static void draw(uint32_t now)
{
    if(page == PG_CFG) { crow_t r[8]; const int n = cfg_rows(r); cfg_draw("LORA", r, n, &c_cur, &c_top); return; }
    if(page == PG_PKT) { draw_pkt(now); return; }
    if(P.view == V_LOG) draw_log(now);
    else draw_rain(now);
    /* the rain steps once a second (4 px), with the clock; a frame comes at once anyway (the node draws on its own when the table changes) */
    napp_next_frame(1000);
}

static void restart_if_running(void) { if(napp_radio_running()) { napp_radio_stop(); napp_radio_start(); } }

static bool key(int k, uint32_t now)
{
    (void)now;
    if(page == PG_CFG) {
        crow_t r[8];
        const int n = cfg_rows(r);
        if(k == UI_UP) { c_cur = (c_cur + n - 1) % n; return true; }
        if(k == UI_DOWN || k == UI_NEXT) { c_cur = (c_cur + 1) % n; return true; }
        if(k == UI_LEFT || k == UI_RIGHT) { cfg_change(r[c_cur].id, k == UI_LEFT ? -1 : 1); return true; }
        if(k == UI_BACK || k == UI_CFG || k == UI_OK) {
            page = PG_VIEW;
            if(p_dirty) { if(!napp_radio_running()) napp_prefs_save(&P, sizeof(P)); restart_if_running(); p_dirty = false; }
            return true;
        }
        return false;
    }
    if(page == PG_PKT) {
        if(k == UI_UP) { if(pk_scroll) pk_scroll--; return true; }
        if(k == UI_DOWN) { pk_scroll++; return true; }
        if(k == UI_BACK || k == UI_LEFT || k == UI_OK) { page = PG_VIEW; return true; }
        return k == UI_RIGHT;
    }
    if(k == UI_CFG) { page = PG_CFG; return true; }
    if(k == UI_LEFT && P.view == V_LOG) { P.view = V_RAIN; return true; }
    if(k == UI_RIGHT) { P.view = P.view == V_RAIN ? V_LOG : V_RAIN; return true; }
    if(P.view == V_LOG) {
        if(k == UI_UP) { if(l_cur) l_cur--; return true; }
        if(k == UI_DOWN) { l_cur++; return true; }
        if(k == UI_OK && VW->n) { pk_at = l_cur; pk_scroll = 0; page = PG_PKT; return true; }
    }
    if(k == UI_OK) { if(napp_radio_running()) napp_radio_stop(); else napp_radio_start(); return true; }
    return false;
}

static int cmd(int argc, char **argv)
{
    if(argc >= 1 && !strcmp(argv[0], "presets")) {
        for(int i = 0; i < NPRE; i++)
            node_emit("LS preset %s %lu sf%u bw%lu", PRE[i].name, (unsigned long)PRE[i].hz, PRE[i].sf, (unsigned long)PRE[i].bw);
        return 0;
    }
    if(argc >= 1 && !strcmp(argv[0], "stop")) { napp_radio_stop(); node_emit("OK lora stop"); return 0; }
    if(argc >= 1 && !strcmp(argv[0], "start")) {
        if(argc == 2) {
            int i = 0;
            while(i < NPRE && strncmp(PRE[i].name, upper(argv[1]), strlen(argv[1]))) i++;
            if(i == NPRE) { node_emit("ER lora preset? (app do presets)"); return 0; }
            use_preset(i);
        } else if(argc >= 4) {
            P.preset = -1;
            P.hz = (uint32_t)lround(atof(argv[1]) * 1e6);
            P.sf = (uint8_t)atoi(argv[2]);
            P.bw = atof(argv[3]) < 100 ? 62500u : (uint32_t)atoi(argv[3]) * 1000u;
            P.cr = argc > 4 ? (uint8_t)atoi(argv[4]) : 5;
            P.sync = argc > 5 ? (uint8_t)strtoul(argv[5], NULL, 16) : 0x12;
            P.pre = argc > 6 ? (uint8_t)atoi(argv[6]) : 8;
            if(P.sf < 5 || P.sf > 12 || P.cr < 5 || P.cr > 8) { node_emit("ER lora sf 5-12, cr 5-8"); return 0; }
        }
        if(napp_radio_running()) napp_radio_stop();
        napp_prefs_save(&P, sizeof(P));
        const int e = napp_radio_start();
        if(e < 0) node_emit("ER lora start %d", e);
        return 0;
    }
    napp_mutex_take(mx);
    node_emit("LS stat %s hz=%lu sf%u bw%lu good=%lu bad=%lu preambles=%lu floor=%d", napp_radio_running() ? "on" : "off",
              (unsigned long)P.hz, P.sf, (unsigned long)P.bw, (unsigned long)VW->good, (unsigned long)VW->bad,
              (unsigned long)VW->pre_seen, VW->floor10 / 10);
    napp_mutex_give(mx);
    return 0;
}

static void close_app(void) { }

static const napp_t APP = {NAPP_API, "LORA SNIFF", draw, key, NULL, radio, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mx = napp_mutex_new();
    VW = napp_alloc(sizeof(view_t));
    if(!VW) return -1;
    if(!napp_prefs_load(&P, sizeof(P)) || P.sf < 5 || P.sf > 12) { use_preset(0); P.view = V_RAIN; }
    napp_register(&APP);
    return 0;
}
