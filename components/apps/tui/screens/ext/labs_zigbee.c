/* LORA LABS > ZIGBEE: what the 2.4 GHz 802.15.4 networks around are saying, on the
   LR2021's O-QPSK receiver.

   SCAN hops channels 11..26 and fills the CHANNEL STRIP (frames heard on each
   channel, coloured by their best signal, the Wi-Fi channels that sit on top
   of them marked under it). LISTEN stays on one channel. Every frame heard
   lands in NETWORKS (grouped by PAN: Zigbee when its NWK header reads, plain
   802.15.4 / Thread otherwise, devices counted by address) and FRAMES (the
   newest at the top). The driver writes each session to a .pcap on the card
   for Wireshark (link type 195).

   Nothing here moves unless a frame was heard or the receiver hopped. */

#include "../../ls_tui_screen.h"
#include "labs_modes.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#define gmtime_r(t, m) (gmtime_s((m), (t)) ? NULL : (m))
#endif

#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_tui_ui.h"
#include "../../ls_motion.h"
#include "../../ls_options.h"
#include "ls_lora.h"
#include "ls_gps.h"
#include "ls_ieee802154.h"
#ifdef ESP_PLATFORM
#include "ls_lora_lr20xx.h"
#endif

#define WHITE   TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
#define DIMW    TUI_ATTR(TUI_WHITE, TUI_BLACK)
#define CYAN    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
#define MAGENTA TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)
#define YELLOW  TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)
#define GREEN   TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
#define BLUE    TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK)
#define RED     TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)
#define FAINT   TUI_ATTR(TUI_BLUE, TUI_BLACK)

#define CH_LO 11
#define CH_HI 26
#define NCH (CH_HI - CH_LO + 1)
#define DWELL_MS 600            /* SCAN: time on each channel */
#define NETS 24
#define FRAMES 40

#ifndef ESP_PLATFORM
/* The simulator has no LR2021: the screen draws and says so. */
typedef struct { int64_t timestamp_us; int16_t rssi_half_dbm; uint8_t lqi_quarter_db, channel, length; bool fcs_ok; uint8_t psdu[127]; } lr20xx_zb_frame_t;
static int lr20xx_zb_start(unsigned c) { (void)c; return -1; }
static int lr20xx_zb_hop(unsigned c) { (void)c; return -1; }
static int lr20xx_zb_stop(void) { return 0; }
static bool lr20xx_zb_read(lr20xx_zb_frame_t *f) { (void)f; return false; }
#endif

typedef struct {
    uint32_t frames;
    int16_t peak_half;          /* best RSSI, half dB; 0 none */
    uint32_t last_ms;
} chan_t;

typedef struct {
    uint16_t pan;
    uint8_t ch;
    bool zigbee;                /* a NWK header read in its data frames */
    bool secured;
    uint32_t frames, last_ms;
    int16_t best_half;
    bool placed;
    double lat, lon;
    uint8_t ndev;
    uint64_t dev[12];           /* addresses seen, short or extended */
    /* MAP: the last frames between them, a small ring */
    struct { uint64_t src, dst; uint32_t ms; } link[16];
    uint8_t nlink;
} net_t;

typedef struct {
    uint32_t ms;
    uint8_t ch, len, type;
    int16_t rssi_half;
    bool fcs, parsed, sec, zb;
    uint16_t pan;
    uint64_t src, dst;
    uint8_t src_len, dst_len, seq;
    uint16_t nwk_src, nwk_dst;
} frame_t;

enum { MODE_OFF, MODE_SCAN, MODE_LISTEN };
static int s_mode;
static int s_ch = 15;            /* LISTEN's channel, and the picked one */
static int s_scan_ch = CH_LO;
static uint32_t s_hop_ms;
static uint32_t s_total, s_bad;
static char s_say[64];
EXT_RAM_BSS_ATTR static chan_t s_chan[NCH];
EXT_RAM_BSS_ATTR static net_t s_net[NETS];
static int s_nnet;
EXT_RAM_BSS_ATTR static frame_t s_fr[FRAMES];
static int s_nfr, s_fr_head;
static ls_fresh_t s_new;
static tui_rect s_strip;
static int s_strip_x0, s_strip_pitch;
static char s_hint[] = "S SCAN  L LISTEN  < > CHANNEL  C CLEAR  M LABS";
static bool s_alone, s_detail, s_auto = true;
static int s_dwell = DWELL_MS, s_sel, s_last_mode = MODE_SCAN;
static int s_order[NETS], s_rows_top;
static tui_rect s_net_in;
static char s_keys[8];

#ifndef LS_ZB_ROOT
#define LS_ZB_ROOT "/sdcard/lakeshark"
#endif
#define ZB_DIR LS_ZB_ROOT "/zigbee"
#define ZB_CFG ZB_DIR "/zigbee.cfg"

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool have_lr(void) { return ls_lora_chip() == LS_LORA_CHIP_LR20XX; }
static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }

/* ------------------------------------------------------------ receiving */

static void stop_rx(void)
{
    if (s_mode != MODE_OFF) lr20xx_zb_stop();
    s_mode = MODE_OFF;
}

static void start(int mode)
{
    if (!have_lr()) { snprintf(s_say, sizeof(s_say), "ZIGBEE needs the LR2021 radio"); return; }
    stop_rx();
    const int ch = mode == MODE_SCAN ? CH_LO : s_ch;
    const int e = (int)lr20xx_zb_start((unsigned)ch);
    if (e) { snprintf(s_say, sizeof(s_say), "The radio would not start (%d): another app may hold it", e); return; }
    s_mode = mode;
    s_scan_ch = ch;
    s_hop_ms = now_ms();
    snprintf(s_say, sizeof(s_say), mode == MODE_SCAN ? "Scanning 11 to 26" : "Listening on %d", ch);
}

static net_t *net_for(uint16_t pan, uint8_t ch)
{
    for (int i = 0; i < s_nnet; i++) if (s_net[i].pan == pan) return &s_net[i];
    int slot = s_nnet;
    if (s_nnet < NETS) s_nnet++;
    else {                       /* full: the one heard longest ago goes */
        slot = 0;
        for (int i = 1; i < NETS; i++) if (s_net[i].last_ms < s_net[slot].last_ms) slot = i;
    }
    memset(&s_net[slot], 0, sizeof(s_net[slot]));
    s_net[slot].pan = pan;
    s_net[slot].ch = ch;
    return &s_net[slot];
}

/* 0x0000 is the coordinator, a real device; 0xFFFF and up are broadcasts. */
static void net_dev(net_t *n, uint64_t a, uint8_t len)
{
    if (!len || (len == 2 && a >= 0xFFF8)) return;
    for (int i = 0; i < n->ndev; i++) if (n->dev[i] == a) return;
    if (n->ndev < (int)(sizeof(n->dev) / sizeof(n->dev[0]))) n->dev[n->ndev++] = a;
}

/* a short address is under 0x10000; a long one practically never is */
static uint64_t node_key(uint64_t a, uint8_t len) { (void)len; return a; }
static void net_link(net_t *n, uint64_t src, uint64_t dst, uint32_t ms)
{
    const int i = n->nlink % (int)(sizeof(n->link) / sizeof(n->link[0]));
    n->link[i].src = src; n->link[i].dst = dst; n->link[i].ms = ms;
    n->nlink = (uint8_t)(n->nlink + 1);
}

EXT_RAM_BSS_ATTR static ls_gps_state_t s_gps;
static uint32_t s_gps_ms;

static bool fix_now(double *lat, double *lon)
{
    const uint32_t ms = now_ms();
    if (!s_gps_ms || ms - s_gps_ms > 1000) { ls_gps_get(&s_gps); s_gps_ms = ms; }
    if (!s_gps.fix) return false;
    *lat = s_gps.lat_deg;
    *lon = s_gps.lon_deg;
    return true;
}

static void take(const lr20xx_zb_frame_t *f, uint32_t ms)
{
    s_total++;
    if (!f->fcs_ok) s_bad++;
    if (f->channel >= CH_LO && f->channel <= CH_HI) {
        chan_t *c = &s_chan[f->channel - CH_LO];
        c->frames++;
        c->last_ms = ms;
        if (!c->peak_half || f->rssi_half_dbm > c->peak_half) c->peak_half = f->rssi_half_dbm;
    }
    frame_t *r = &s_fr[s_fr_head];
    s_fr_head = (s_fr_head + 1) % FRAMES;
    if (s_nfr < FRAMES) s_nfr++;
    memset(r, 0, sizeof(*r));
    r->ms = ms; r->ch = f->channel; r->len = f->length; r->rssi_half = f->rssi_half_dbm; r->fcs = f->fcs_ok;
    ls_154_header_t h;
    if (!f->fcs_ok || !ls_154_parse(f->psdu, f->length, &h)) return;
    r->parsed = true;
    r->type = h.type; r->sec = h.security; r->seq = h.seq; r->zb = h.has_nwk;
    r->src = h.src.addr; r->src_len = h.src.addr_len;
    r->dst = h.dst.addr; r->dst_len = h.dst.addr_len;
    r->nwk_src = h.nwk_src; r->nwk_dst = h.nwk_dst;
    const bool pan_known = h.dst.has_pan || h.src.has_pan;
    r->pan = h.src.has_pan ? h.src.pan : h.dst.pan;
    if (!pan_known || r->type == 2) return;      /* an ACK names no network */
    net_t *n = net_for(r->pan, f->channel);
    n->frames++;
    n->last_ms = ms;
    n->ch = f->channel;
    if (h.has_nwk) n->zigbee = true;
    if (h.security) n->secured = true;
    if (!n->best_half || f->rssi_half_dbm > n->best_half) {
        n->best_half = f->rssi_half_dbm;
        double lat, lon;
        if (fix_now(&lat, &lon)) { n->placed = true; n->lat = lat; n->lon = lon; }
    }
    net_dev(n, r->src, r->src_len);
    if (h.has_nwk) net_dev(n, h.nwk_src, 2);
    if (h.has_nwk) net_link(n, node_key(h.nwk_src, 2), node_key(h.nwk_dst, 2), ms);
    else if (r->src_len) net_link(n, node_key(r->src, r->src_len), node_key(r->dst, r->dst_len), ms);
}

static void pump(void)
{
    if (s_mode == MODE_OFF) return;
    const uint32_t ms = now_ms();
    static lr20xx_zb_frame_t f;
    for (int i = 0; i < 32 && lr20xx_zb_read(&f); i++) { take(&f, ms); ls_fresh_bump(&s_new); }
    if (s_mode == MODE_SCAN && ms - s_hop_ms >= (uint32_t)s_dwell) {
        s_scan_ch = s_scan_ch >= CH_HI ? CH_LO : s_scan_ch + 1;
        if (lr20xx_zb_hop((unsigned)s_scan_ch)) { stop_rx(); snprintf(s_say, sizeof(s_say), "The radio stopped answering; SCAN again"); }
        s_hop_ms = ms;
    }
}

/* ------------------------------------------------------------- drawing */

static uint8_t rssi_ink(int16_t half)
{
    const int dbm = half / 2;
    return !half ? FAINT : dbm >= -60 ? RED : dbm >= -72 ? YELLOW : dbm >= -84 ? GREEN : CYAN;
}

/* The emblem: three cells of a honeycomb, a radio calling out of it. */
static void emblem(tui_surface *sf, tui_rect a, int x, int y, bool live)
{
    static const char *const HIVE[4] = { "  __    __  ", " /  \\__/  \\ ", " \\__/  \\__/ ", "    \\__/    " };
    for (int i = 0; i < 4; i++) put(sf, a, x, y + i, HIVE[i], i == 3 ? YELLOW : TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    /* the waves light with real frames only */
    const uint8_t lvl = ls_fresh_level(&s_new, 1500);
    put(sf, a, x + 12, y + 1, "(", live && lvl > 0 ? CYAN : FAINT);
    put(sf, a, x + 13, y + 1, "(", live && lvl > 85 ? CYAN : FAINT);
    put(sf, a, x + 14, y + 1, "(", live && lvl > 170 ? WHITE : FAINT);
    put(sf, a, x + 5, y + 2, "oo", live ? MAGENTA : FAINT);
}

static void header(tui_surface *sf, tui_rect a)
{
    emblem(sf, a, a.x + 1, a.y, s_mode != MODE_OFF);
    const int x = a.x + 18;
    put(sf, a, x, a.y, "802.15.4  2.4 GHz  O-QPSK", WHITE);
    char t[64];
    if (s_mode == MODE_SCAN) snprintf(t, sizeof(t), "SCAN  ch %d  (11-26, %d ms each)", s_scan_ch, s_dwell);
    else if (s_mode == MODE_LISTEN) snprintf(t, sizeof(t), "LISTEN  ch %d  %u MHz", s_ch, 2405u + 5u * (unsigned)(s_ch - CH_LO));
    else snprintf(t, sizeof(t), "%s", have_lr() ? "stopped" : "needs the LR2021");
    put(sf, a, x, a.y + 1, t, s_mode ? GREEN : YELLOW);
    snprintf(t, sizeof(t), "%lu frames  %d networks", (unsigned long)s_total, s_nnet);
    put(sf, a, x, a.y + 2, t, CYAN);
    if (s_bad) { snprintf(t, sizeof(t), "%lu failed the checksum", (unsigned long)s_bad); put(sf, a, x, a.y + 3, t, FAINT); }
}

/* One column a channel: frames heard as a stack of rungs (log scale), its
   number under it, the Wi-Fi channel lying on it under that. */
static void strip(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "CHANNELS", TUI_YELLOW);
    s_strip = a;
    const int inner = a.w - 2;
    const int pitch = inner / NCH >= 3 ? inner / NCH : 2;
    const int x0 = a.x + 1 + (inner - pitch * NCH) / 2;
    s_strip_x0 = x0; s_strip_pitch = pitch;
    const int bars = a.h - 5;
    const uint32_t ms = now_ms();
    for (int i = 0; i < NCH; i++) {
        const chan_t *c = &s_chan[i];
        const int ch = CH_LO + i, x = x0 + i * pitch;
        int lit = 0;
        for (uint32_t n = c->frames; n && lit < bars; n /= 2) lit++;      /* 1, 2-3, 4-7 ... */
        const uint8_t ink = rssi_ink(c->peak_half);
        const bool recent = c->last_ms && ms - c->last_ms < 3000;
        for (int k = 0; k < bars; k++) {
            const int y = a.y + a.h - 4 - k;
            const bool on = k < lit;
            tui_put_char(sf, a, x, y, on ? (k == lit - 1 ? (recent ? '#' : '=') : '|') : '.', on ? ink : FAINT);
            if (pitch >= 3) tui_put_char(sf, a, x + 1, y, on ? (k == lit - 1 ? (recent ? '#' : '=') : '|') : ' ', on ? ink : FAINT);
        }
        char n[4];
        snprintf(n, sizeof(n), "%d", ch);
        const bool here = (s_mode == MODE_SCAN && ch == s_scan_ch) || (s_mode != MODE_SCAN && ch == s_ch);
        put(sf, a, x, a.y + a.h - 3, n, here ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : DIMW);
        /* Wi-Fi 1, 6 and 11 sit on 11-14, 16-19 and 21-24; 15, 20, 25, 26 are clear */
        const int wifi = ch <= 14 ? 1 : ch >= 16 && ch <= 19 ? 6 : ch >= 21 && ch <= 24 ? 11 : 0;
        tui_put_char(sf, a, x, a.y + a.h - 2, wifi ? '~' : '+', wifi ? TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK) : GREEN);
        if (pitch >= 3) tui_put_char(sf, a, x + 1, a.y + a.h - 2, wifi ? '~' : '+', wifi ? TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK) : GREEN);
    }
    put(sf, a, a.x + a.w - 22, a.y + a.h - 1, " ~ wifi  + clear ", DIMW);
}

static void addr_text(uint64_t a, uint8_t len, char *out, size_t n)
{
    if (len == 2) snprintf(out, n, "%04X", (unsigned)(a & 0xFFFF));
    else if (len == 8) snprintf(out, n, "%08lX%08lX", (unsigned long)(a >> 32), (unsigned long)(a & 0xFFFFFFFFu));
    else snprintf(out, n, "-");
}

static void sort_nets(void)
{
    for (int i = 0; i < s_nnet; i++) s_order[i] = i;
    for (int i = 1; i < s_nnet; i++)
        for (int j = i; j > 0 && s_net[s_order[j]].best_half > s_net[s_order[j - 1]].best_half; j--) { const int t = s_order[j]; s_order[j] = s_order[j - 1]; s_order[j - 1] = t; }
}

static void networks(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "NETWORKS", TUI_GREEN);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (!s_nnet) {
        put(sf, in, in.x + 1, in.y + 1, s_mode ? "none heard yet" : "SCAN to look for networks", FAINT);
        return;
    }
    put(sf, in, in.x, in.y, " PAN   CH KIND    DEV  FRAMES  SIGNAL", FAINT);
    /* loudest first */
    const int *order = s_order;
    sort_nets();
    s_net_in = in;
    const int rows = in.h - 1;
    if (s_sel >= s_nnet) s_sel = s_nnet - 1;
    if (s_sel < 0) s_sel = 0;
    if (s_sel < s_rows_top) s_rows_top = s_sel;
    if (rows > 0 && s_sel >= s_rows_top + rows) s_rows_top = s_sel - rows + 1;
    if (!s_alone) s_rows_top = 0;
    const uint32_t ms = now_ms();
    for (int r = 0; s_rows_top + r < s_nnet && r < rows; r++) {
        const net_t *n = &s_net[order[s_rows_top + r]];
        const bool old = ms - n->last_ms > 30000;
        char t[80];
        snprintf(t, sizeof(t), " %04X  %2u", n->pan, n->ch);
        put(sf, in, in.x, in.y + 1 + r, t, old ? FAINT : WHITE);
        if (s_alone && s_rows_top + r == s_sel) tui_put_char(sf, in, in.x, in.y + 1 + r, '>', YELLOW);
        put(sf, in, in.x + 11, in.y + 1 + r, n->zigbee ? "ZIGBEE" : "15.4", old ? FAINT : n->zigbee ? YELLOW : MAGENTA);
        snprintf(t, sizeof(t), "%3u  %6lu", n->ndev, (unsigned long)n->frames);
        put(sf, in, in.x + 19, in.y + 1 + r, t, old ? FAINT : CYAN);
        /* the signal as a short ladder, -100 to -40 dBm */
        const int w = in.w - 33 > 12 ? 12 : in.w - 33;
        if (w > 3) {
            int dbm = n->best_half / 2;
            int lit = (dbm + 100) * w / 60;
            lit = lit < 0 ? 0 : lit > w ? w : lit;
            for (int k = 0; k < w; k++)
                tui_put_char(sf, in, in.x + 32 + k, in.y + 1 + r, k < lit ? '=' : '-', k < lit ? (old ? FAINT : rssi_ink(n->best_half)) : FAINT);
            snprintf(t, sizeof(t), "%d", dbm);
            put(sf, in, in.x + 33 + w, in.y + 1 + r, t, old ? FAINT : DIMW);
        }
    }
}

static const char *type_name(const frame_t *f)
{
    if (!f->fcs) return "BAD ";
    if (!f->parsed) return "????";
    static const char *const N[4] = { "BCN ", "DATA", "ACK ", "CMD " };
    return N[f->type & 3];
}
static uint8_t type_ink(const frame_t *f)
{
    if (!f->fcs) return RED;
    if (!f->parsed) return FAINT;
    static const uint8_t I[4] = { TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK), TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK),
                                  TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK), TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK) };
    return I[f->type & 3];
}

static void frames(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "FRAMES", TUI_CYAN);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (!s_nfr) { put(sf, in, in.x + 1, in.y + 1, s_mode ? "listening..." : "", FAINT); return; }
    const uint32_t ms = now_ms();
    for (int r = 0; r < s_nfr && r < in.h; r++) {
        const frame_t *f = &s_fr[(s_fr_head - 1 - r + FRAMES) % FRAMES];
        const uint32_t age = (ms - f->ms) / 1000;
        char t[96], s[20], d[20];
        snprintf(t, sizeof(t), "%3lus %2u %4d", (unsigned long)(age > 999 ? 999 : age), f->ch, f->rssi_half / 2);
        put(sf, in, in.x, in.y + r, t, age < 3 ? WHITE : DIMW);
        put(sf, in, in.x + 13, in.y + r, type_name(f), type_ink(f));
        if (!f->parsed) { snprintf(t, sizeof(t), "%u bytes", f->len); put(sf, in, in.x + 18, in.y + r, t, FAINT); continue; }
        if (f->zb) { snprintf(s, sizeof(s), "%04X", f->nwk_src); snprintf(d, sizeof(d), "%04X", f->nwk_dst); }
        else { addr_text(f->src, f->src_len, s, sizeof(s)); addr_text(f->dst, f->dst_len, d, sizeof(d)); }
        snprintf(t, sizeof(t), "%04X %s>%s%s", f->pan, s, d, f->sec ? " sec" : "");
        put(sf, in, in.x + 18, in.y + r, t, f->zb ? YELLOW : CYAN);
    }
}

/* MAP: the busiest network drawn as it talks. The coordinator (0000) in
   the middle, the rest of its devices on a ring round it. A frame heard
   runs along its link as a spark for a second; a broadcast rings out from
   its sender. Every movement is a frame that was heard. */
#define FLIGHT_MS 1200
static void line_at(int x0, int y0, int x1, int y1, float f, int *x, int *y)
{
    *x = x0 + (int)lroundf((x1 - x0) * f);
    *y = y0 + (int)lroundf((y1 - y0) * f);
}
/* One network's cluster in r: its hub in the middle, devices round it. */
static void cluster(tui_surface *sf, tui_rect in, tui_rect r, const net_t *n, uint32_t ms)
{
    int px[12], py[12], order = 0, centre = -1;
    for (int i = 0; i < n->ndev; i++) if (n->dev[i] == 0) centre = i;
    if (centre < 0 && n->ndev) centre = 0;
    const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    const int rx = r.w / 2 - 5 > 2 ? r.w / 2 - 5 : 2, ry = r.h / 2 - 2 > 1 ? r.h / 2 - 2 : 1;
    const int ring = n->ndev - 1;
    for (int i = 0; i < n->ndev; i++) {
        if (i == centre) { px[i] = cx; py[i] = cy; continue; }
        const float ang = ring > 0 ? (float)order++ * 6.2831853f / ring - 1.5707963f : 0;
        px[i] = cx + (int)lroundf(rx * cosf(ang));
        py[i] = cy + (int)lroundf(ry * sinf(ang));
    }
    const int nl = n->nlink < 16 ? n->nlink : 16;
    for (int k = 0; k < nl; k++) {                       /* links ever seen: faint dots */
        int s = -1, d = -1;
        for (int i = 0; i < n->ndev; i++) { if (n->dev[i] == n->link[k].src) s = i; if (n->dev[i] == n->link[k].dst) d = i; }
        if (s < 0 || d < 0 || s == d) continue;
        for (int j = 1; j < 12; j++) { int x, y; line_at(px[s], py[s], px[d], py[d], j / 12.0f, &x, &y); tui_put_char(sf, in, x, y, '.', FAINT); }
    }
    for (int k = 0; k < nl; k++) {                       /* in flight: a spark along its link, a ring round a broadcaster */
        const uint32_t age = ms - n->link[k].ms;
        if (age > FLIGHT_MS) continue;
        int s = -1, d = -1;
        for (int i = 0; i < n->ndev; i++) { if (n->dev[i] == n->link[k].src) s = i; if (n->dev[i] == n->link[k].dst) d = i; }
        if (s < 0) continue;
        const float f = (float)age / FLIGHT_MS;
        if (d >= 0 && d != s) {
            int x, y;
            line_at(px[s], py[s], px[d], py[d], f, &x, &y);
            tui_put_char(sf, in, x, y, '*', YELLOW);
        } else {
            const float rad = 1 + f * (rx < 8 ? rx : 8);
            for (int j = 0; j < 20; j++) {
                const float ang = j * 6.2831853f / 20;
                const int x = px[s] + (int)lroundf(rad * cosf(ang)), y = py[s] + (int)lroundf(rad * 0.5f * sinf(ang));
                if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
                    tui_put_char(sf, in, x, y, f < 0.5f ? 'o' : '.', f < 0.5f ? CYAN : TUI_ATTR(TUI_CYAN, TUI_BLACK));
            }
        }
    }
    char t[16];
    for (int i = 0; i < n->ndev; i++) {
        bool hot = false;
        for (int k = 0; k < nl; k++) if (n->link[k].src == n->dev[i] && ms - n->link[k].ms < FLIGHT_MS) hot = true;
        const bool hub = i == centre;
        put(sf, in, px[i] - 1, py[i], hub ? "[@]" : "(o)", hot ? WHITE : hub ? YELLOW : GREEN);
        const uint64_t a = n->dev[i];
        if (a > 0xFFFF) snprintf(t, sizeof(t), "..%04X", (unsigned)(a & 0xFFFF));
        else snprintf(t, sizeof(t), "%04X", (unsigned)a);
        if (!hub || n->ndev > 1) put(sf, in, px[i] - (int)strlen(t) / 2, py[i] + 1, t, hub ? YELLOW : DIMW);
    }
    snprintf(t, sizeof(t), "PAN %04X", n->pan);
    put(sf, in, r.x + (r.w - (int)strlen(t)) / 2, r.y + r.h - 1, t, n->zigbee ? YELLOW : MAGENTA);
}

static void map(tui_surface *sf, tui_rect a)
{
    const uint32_t ms = now_ms();
    ls_panel_box(sf, a, "MAP  every network heard", TUI_MAGENTA);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    int show[6], ns = 0;                       /* the six heard most recently */
    for (int i = 0; i < s_nnet; i++) {
        if (!s_net[i].ndev) continue;
        if (ns < 6) { show[ns++] = i; continue; }
        int old = 0;
        for (int k = 1; k < ns; k++) if (s_net[show[k]].last_ms < s_net[show[old]].last_ms) old = k;
        if (s_net[i].last_ms > s_net[show[old]].last_ms) show[old] = i;
    }
    if (!ns) { put(sf, in, in.x + 2, in.y + in.h / 2, "each network's devices appear here as they talk", FAINT); return; }
    const int cols = ns <= 1 ? 1 : ns <= 4 ? 2 : 3, rows = (ns + cols - 1) / cols;
    const int cw = in.w / cols, rh = in.h / rows;
    for (int k = 0; k < ns; k++)
        cluster(sf, in, tui_rect_make(in.x + (k % cols) * cw, in.y + (k / cols) * rh, cw, rh), &s_net[show[k]], ms);
}

static uint16_t s_detail_pan;

static int wifi_over(int ch) { return ch <= 14 ? 1 : ch >= 16 && ch <= 19 ? 6 : ch >= 21 && ch <= 24 ? 11 : 0; }

static void kv(tui_surface *sf, tui_rect in, int *y, const char *label, const char *value, uint8_t ink)
{
    if (*y >= in.y + in.h) return;
    put(sf, in, in.x, *y, label, FAINT);
    put(sf, in, in.x + 11, *y, value, ink);
    (*y)++;
}

static void net_detail(tui_surface *sf, tui_rect a)
{
    const net_t *n = NULL;
    for (int i = 0; i < s_nnet; i++) if (s_net[i].pan == s_detail_pan) n = &s_net[i];
    if (!n) { s_detail = false; return; }
    char t[96], s[20], d[20];
    snprintf(t, sizeof(t), "NETWORK %04X  %d of %d", n->pan, s_sel + 1, s_nnet);
    ls_panel_box(sf, a, t, n->zigbee ? TUI_YELLOW : TUI_MAGENTA);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    int y = in.y;
    const uint32_t ms = now_ms();
    const int wifi = wifi_over(n->ch);
    if (wifi) snprintf(t, sizeof(t), "%u  %u MHz, under Wi-Fi channel %d", n->ch, 2405u + 5u * (unsigned)(n->ch - CH_LO), wifi);
    else snprintf(t, sizeof(t), "%u  %u MHz, clear of Wi-Fi 1, 6 and 11", n->ch, 2405u + 5u * (unsigned)(n->ch - CH_LO));
    kv(sf, in, &y, "CHANNEL", t, WHITE);
    kv(sf, in, &y, "KIND", n->zigbee ? "Zigbee: its NWK header reads" : "802.15.4: Thread or another stack", n->zigbee ? YELLOW : MAGENTA);
    kv(sf, in, &y, "SECURITY", n->secured ? "encrypted frames seen" : "no encrypted frame seen", n->secured ? GREEN : RED);
    snprintf(t, sizeof(t), "%lu, the last %lu s ago", (unsigned long)n->frames, (unsigned long)((ms - n->last_ms) / 1000));
    kv(sf, in, &y, "FRAMES", t, CYAN);
    snprintf(t, sizeof(t), "best %d dBm", n->best_half / 2);
    kv(sf, in, &y, "SIGNAL", t, rssi_ink(n->best_half));
    y++;
    snprintf(t, sizeof(t), "DEVICES  %u", n->ndev);
    if (y < in.y + in.h) put(sf, in, in.x, y++, t, FAINT);
    const int cw = 24, cols = in.w / cw > 0 ? in.w / cw : 1;
    for (int i = 0; i < n->ndev; i++) {
        const int cx = in.x + (i % cols) * cw, cy = y + i / cols;
        if (cy >= in.y + in.h) break;
        const uint64_t v = n->dev[i];
        int sent = 0;
        for (int k = 0; k < (n->nlink < 16 ? n->nlink : 16); k++) if (n->link[k].src == v) sent++;
        addr_text(v, v > 0xFFFF ? 8 : 2, s, sizeof(s));
        snprintf(t, sizeof(t), "%s %s%s", v == 0 ? "[@]" : "(o)", s, v == 0 ? " hub" : sent ? " *" : "");
        put(sf, in, cx, cy, t, v == 0 ? YELLOW : GREEN);
    }
    y += (n->ndev + cols - 1) / cols + 1;
    if (y < in.y + in.h) put(sf, in, in.x, y++, "LAST FRAMES", FAINT);
    for (int r = 0; r < s_nfr && y < in.y + in.h; r++) {
        const frame_t *f = &s_fr[(s_fr_head - 1 - r + FRAMES) % FRAMES];
        if (!f->parsed || f->pan != n->pan) continue;
        const uint32_t age = (ms - f->ms) / 1000;
        snprintf(t, sizeof(t), "%3lus %4d", (unsigned long)(age > 999 ? 999 : age), f->rssi_half / 2);
        put(sf, in, in.x, y, t, age < 3 ? WHITE : DIMW);
        put(sf, in, in.x + 10, y, type_name(f), type_ink(f));
        if (f->zb) { snprintf(s, sizeof(s), "%04X", f->nwk_src); snprintf(d, sizeof(d), "%04X", f->nwk_dst); }
        else { addr_text(f->src, f->src_len, s, sizeof(s)); addr_text(f->dst, f->dst_len, d, sizeof(d)); }
        snprintf(t, sizeof(t), "%s > %s  seq %u%s", s, d, f->seq, f->sec ? "  encrypted" : "");
        put(sf, in, in.x + 15, y, t, f->zb ? YELLOW : CYAN);
        y++;
    }
}

static int make_dir(const char *p)
{
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0775);
#endif
}

static bool zb_dir(void)
{
    make_dir(LS_ZB_ROOT);
    return make_dir(ZB_DIR) == 0 || errno == EEXIST;
}

static void cfg_save(void)
{
    if (!s_alone || !zb_dir()) return;
    FILE *f = fopen(ZB_CFG, "w");
    if (!f) return;
    fprintf(f, "ch=%d\ndwell=%d\nauto=%d\nmode=%d\n", s_ch, s_dwell, s_auto ? 1 : 0, s_last_mode);
    fclose(f);
}

static void cfg_load(void)
{
    FILE *f = fopen(ZB_CFG, "r");
    if (!f) return;
    char line[32];
    while (fgets(line, sizeof(line), f)) {
        int v;
        if (sscanf(line, "ch=%d", &v) == 1 && v >= CH_LO && v <= CH_HI) s_ch = v;
        else if (sscanf(line, "dwell=%d", &v) == 1 && v >= 200 && v <= 3000) s_dwell = v;
        else if (sscanf(line, "auto=%d", &v) == 1) s_auto = v != 0;
        else if (sscanf(line, "mode=%d", &v) == 1 && (v == MODE_SCAN || v == MODE_LISTEN)) s_last_mode = v;
    }
    fclose(f);
}

static void save_nets(void)
{
    if (!s_nnet) { snprintf(s_say, sizeof(s_say), "No network heard yet"); return; }
    if (!zb_dir()) { snprintf(s_say, sizeof(s_say), "SAVE needs the SD card"); return; }
    char name[40], path[96];
    const time_t now = time(NULL);
    struct tm tm_buf;
    const struct tm *tm = now > 1600000000 ? localtime_r(&now, &tm_buf) : NULL;
    if (tm) strftime(name, sizeof(name), "zigbee-%Y%m%d-%H%M%S.csv", tm);
    else snprintf(name, sizeof(name), "zigbee-up%lu.csv", (unsigned long)(esp_timer_get_time() / 1000000));
    snprintf(path, sizeof(path), ZB_DIR "/%s", name);
    FILE *f = fopen(path, "w");
    if (!f) { snprintf(s_say, sizeof(s_say), "The card would not take %s", name); return; }
    fputs("pan,channel,kind,secured,frames,best_dbm,last_heard_s,lat,lon,device\n", f);
    const uint32_t ms = now_ms();
    for (int i = 0; i < s_nnet; i++) {
        const net_t *n = &s_net[i];
        for (int k = 0; k < (n->ndev ? n->ndev : 1); k++) {
            char a[20] = "";
            if (n->ndev) addr_text(n->dev[k], n->dev[k] > 0xFFFF ? 8 : 2, a, sizeof(a));
            fprintf(f, "%04X,%u,%s,%d,%lu,%d,%lu,", n->pan, n->ch, n->zigbee ? "zigbee" : "802.15.4", n->secured ? 1 : 0,
                    (unsigned long)n->frames, n->best_half / 2, (unsigned long)((ms - n->last_ms) / 1000));
            if (n->placed) fprintf(f, "%.6f,%.6f,%s\n", n->lat, n->lon, a);
            else fprintf(f, ",,%s\n", a);
        }
    }
    const bool ok = !ferror(f);
    if (fclose(f) || !ok) { snprintf(s_say, sizeof(s_say), "SD write failed"); return; }
    snprintf(s_say, sizeof(s_say), "Saved %d network%s to %s", s_nnet, s_nnet == 1 ? "" : "s", name);
}

static const ls_opt_ctx_t CTX_ZB;

void labs_zb_draw(tui_surface *sf, tui_rect area)
{
    pump();
    const int bar_h = ls_btn_raised_height(area, 6);
    const int head_h = 5, hint_h = ls_tui_is_wide() ? 0 : 1;
    header(sf, tui_rect_make(area.x, area.y, area.w, head_h));
    const int body_y = area.y + head_h, body_h = area.h - head_h - bar_h - hint_h - 1;
    if (s_alone && s_detail) net_detail(sf, tui_rect_make(area.x, body_y, area.w, body_h));
    else {
        const int strip_h = body_h / 4 < 10 ? 10 : body_h / 4 > 14 ? 14 : body_h / 4;
        strip(sf, tui_rect_make(area.x, body_y, area.w, strip_h));
        const int rest = body_h - strip_h;
        int net_h = s_nnet + 3 < 5 ? 5 : s_nnet + 3;
        if (net_h > rest / 3) net_h = rest / 3;
        networks(sf, tui_rect_make(area.x, body_y + strip_h, area.w, net_h));
        const int left = rest - net_h;
        const int fr_h = left >= 18 ? (left * 2 / 5 < 7 ? 7 : left * 2 / 5) : left;
        frames(sf, tui_rect_make(area.x, body_y + strip_h + net_h, area.w, fr_h));
        if (left - fr_h >= 9) map(sf, tui_rect_make(area.x, body_y + strip_h + net_h + fr_h, area.w, left - fr_h));
    }
    const int say_y = area.y + area.h - bar_h - 1 - hint_h;
    if (s_say[0]) ls_safe_line(sf, area, say_y, s_say, YELLOW);
    if (hint_h)
        ls_safe_line(sf, area, area.y + area.h - bar_h - 1,
                     !s_alone ? s_hint : s_detail ? "B BACK  < > NETWORK  W SAVE" : "S SCAN  L LISTEN  < > CH  W SAVE  ENTER NET",
                     LS_ATTR_DIM);
    char ch[8], nets[8];
    snprintf(ch, sizeof(ch), "%d", s_ch);
    snprintf(nets, sizeof(nets), "%d", s_nnet);
    const tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    if (s_alone && s_detail) {
        const ls_btn_t b[] = {
            { "BACK", "list", 'b', false, false, false },
            { "< NET", NULL, ',', false, s_nnet < 2, false },
            { "NET >", NULL, '.', false, s_nnet < 2, false },
            { "SAVE", nets, 'w', false, false, false },
        };
        snprintf(s_keys, sizeof(s_keys), "b,.w");
        ls_btn_bar_raised(sf, bar, b, 4, -1);
        return;
    }
    const ls_btn_t b[] = {
        { s_mode == MODE_SCAN ? "STOP" : "SCAN", "11-26", 's', s_mode == MODE_SCAN, !have_lr(), false },
        { s_mode == MODE_LISTEN ? "STOP" : "LISTEN", ch, 'l', s_mode == MODE_LISTEN, !have_lr(), false },
        { "< CH", NULL, ',', false, false, false },
        { "CH >", NULL, '.', false, false, false },
        s_alone ? (ls_btn_t){ "SAVE", nets, 'w', false, !s_nnet, false } : (ls_btn_t){ "CLEAR", NULL, 'c', false, !s_total, false },
        s_alone ? ls_opt_button(&CTX_ZB) : (ls_btn_t){ "LABS", "all", 'm', false, false, false },
    };
    snprintf(s_keys, sizeof(s_keys), s_alone ? "sl,.wo" : "sl,.cm");
    ls_btn_bar_raised(sf, bar, b, 6, -1);
}

/* ------------------------------------------------------------ input */

static void pick_channel(int ch)
{
    s_ch = ch < CH_LO ? CH_HI : ch > CH_HI ? CH_LO : ch;
    if (s_mode == MODE_LISTEN && lr20xx_zb_hop((unsigned)s_ch)) stop_rx();
    if (s_mode == MODE_LISTEN) snprintf(s_say, sizeof(s_say), "Listening on %d", s_ch);
    cfg_save();
}

static void open_detail(void)
{
    if (!s_nnet) return;
    sort_nets();
    if (s_sel >= s_nnet) s_sel = s_nnet - 1;
    if (s_sel < 0) s_sel = 0;
    s_detail_pan = s_net[s_order[s_sel]].pan;
    s_detail = true;
}

static void detail_step(int by)
{
    if (!s_nnet) { s_detail = false; return; }
    sort_nets();
    int i = 0;
    for (int k = 0; k < s_nnet; k++) if (s_net[s_order[k]].pan == s_detail_pan) i = k;
    i = ((i + by) % s_nnet + s_nnet) % s_nnet;
    s_sel = i;
    s_detail_pan = s_net[s_order[i]].pan;
}

static void clear_all(void)
{
    memset(s_chan, 0, sizeof(s_chan));
    s_nnet = 0; s_nfr = 0; s_fr_head = 0; s_total = s_bad = 0;
    s_sel = 0; s_rows_top = 0; s_detail = false;
}

static void start_mode(int mode)
{
    start(mode);
    if (s_mode == mode) { s_last_mode = mode; cfg_save(); }
}

bool labs_zb_key(ls_tk_t k, char ch)
{
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (s_alone && s_detail) {
        if (k == LS_TK_ESC || k == LS_TK_BACKSPACE || (k == LS_TK_CHAR && ch == 'b')) { s_detail = false; return true; }
        if (k == LS_TK_UP || k == LS_TK_LEFT || (k == LS_TK_CHAR && (ch == ',' || ch == '<'))) { detail_step(-1); return true; }
        if (k == LS_TK_DOWN || k == LS_TK_RIGHT || (k == LS_TK_CHAR && (ch == '.' || ch == '>'))) { detail_step(1); return true; }
        if (k == LS_TK_ENTER) return true;
    } else if (s_alone) {
        if (k == LS_TK_UP) { if (s_sel > 0) s_sel--; return true; }
        if (k == LS_TK_DOWN) { if (s_sel + 1 < s_nnet) s_sel++; return true; }
        if (k == LS_TK_ENTER) { open_detail(); return true; }
    }
    if (k == LS_TK_LEFT) { pick_channel(s_ch - 1); return true; }
    if (k == LS_TK_RIGHT) { pick_channel(s_ch + 1); return true; }
    if (k != LS_TK_CHAR) return false;
    switch (ch) {
    case 's': if (s_mode == MODE_SCAN) { stop_rx(); s_say[0] = 0; } else start_mode(MODE_SCAN); return true;
    case 'l': if (s_mode == MODE_LISTEN) { stop_rx(); s_say[0] = 0; } else start_mode(MODE_LISTEN); return true;
    case ',': case '<': pick_channel(s_ch - 1); return true;
    case '.': case '>': pick_channel(s_ch + 1); return true;
    case 'c': clear_all(); return true;
    case 'w': save_nets(); return true;
    default: return false;
    }
}

/* A key's letter when a key was hit ('m' is LABS' MODE), 0 otherwise. */
char labs_zb_touch(int col, int row)
{
    const int b = ls_btn_hit(col, row);
    if (b >= 0 && b < (int)strlen(s_keys)) return s_keys[b];
    if (s_detail) return 0;
    if (s_alone && tui_rect_contains(s_net_in, col, row)) {
        const int i = s_rows_top + row - s_net_in.y - 1;
        if (i >= 0 && i < s_nnet) { s_sel = i; open_detail(); }
        return 0;
    }
    /* a tap on a channel picks it: LISTEN then stays there */
    if (tui_rect_contains(s_strip, col, row) && s_strip_pitch > 0 && col >= s_strip_x0) {
        const int i = (col - s_strip_x0) / s_strip_pitch;
        if (i >= 0 && i < NCH) {
            s_ch = CH_LO + i;
            if (s_mode == MODE_LISTEN) pick_channel(s_ch);
            else cfg_save();
        }
    }
    return 0;
}

void labs_zb_enter(void) { s_say[0] = 0; if (!have_lr()) snprintf(s_say, sizeof(s_say), "ZIGBEE needs the LR2021 radio"); }

/* The receiver holds the LR2021: it ends with the mode, so the mesh and
   other apps get it back. */
void labs_zb_leave(void) { stop_rx(); }
/* One line for the LABS page: what ZIGBEE has found, or what it would do. */
void labs_zb_summary(char *out, size_t n)
{
    if (!have_lr()) { snprintf(out, n, "Needs the LR2021 radio"); return; }
    if (!s_total) { snprintf(out, n, "Channels 11-26, nothing heard yet"); return; }
    snprintf(out, n, "%d network%s, %lu frame%s", s_nnet, s_nnet == 1 ? "" : "s",
             (unsigned long)s_total, s_total == 1 ? "" : "s");
}

static const char *const ZB_MODES[3] = { "OFF", "SCAN", "LISTEN" };
static int o_mode(const ls_opt_t *o) { (void)o; return s_mode; }
static void o_mode_set(const ls_opt_t *o, int v) { (void)o; v = (v % 3 + 3) % 3; if (v == MODE_OFF) stop_rx(); else start_mode(v); }
static const char *o_lr_why(const ls_opt_t *o) { (void)o; return have_lr() ? NULL : "needs the LR2021 radio"; }
static double o_ch(const ls_opt_t *o) { (void)o; return s_ch; }
static void o_ch_set(const ls_opt_t *o, double v) { (void)o; pick_channel((int)v); }
static void o_ch_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const int w = wifi_over(s_ch);
    if (w) snprintf(out, n, "%d  %u MHz  Wi-Fi %d", s_ch, 2405u + 5u * (unsigned)(s_ch - CH_LO), w);
    else snprintf(out, n, "%d  %u MHz  clear", s_ch, 2405u + 5u * (unsigned)(s_ch - CH_LO));
}
static double o_dwell(const ls_opt_t *o) { (void)o; return s_dwell; }
static void o_dwell_set(const ls_opt_t *o, double v) { (void)o; s_dwell = (int)v; cfg_save(); }
static int o_auto(const ls_opt_t *o) { (void)o; return s_auto; }
static void o_auto_set(const ls_opt_t *o, int v) { (void)o; s_auto = v != 0; cfg_save(); }
static void o_save(const ls_opt_t *o) { (void)o; save_nets(); }
static void o_count(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d networks", s_nnet); }
static void o_clear(const ls_opt_t *o) { (void)o; clear_all(); }

static const ls_opt_t OPT_ZB[] = {
    { .label = "RECEIVER", .kind = LS_OPT_CYCLE, .names = ZB_MODES, .n = 3, .get = o_mode, .set = o_mode_set, .step = 1, .why_not = o_lr_why },
    { .label = "CHANNEL", .kind = LS_OPT_LEVEL, .num = o_ch, .set_num = o_ch_set, .lo = CH_LO, .hi = CH_HI, .step = 1,
      .unit = "802.15.4 channel, 11 to 26", .show = o_ch_show },
    { .label = "SCAN DWELL", .kind = LS_OPT_LEVEL, .num = o_dwell, .set_num = o_dwell_set, .lo = 200, .hi = 3000, .step = 100,
      .unit = "ms on each channel" },
    { .label = "START ON OPEN", .kind = LS_OPT_TOGGLE, .get = o_auto, .set = o_auto_set },
    { .label = "SAVE NETWORKS", .kind = LS_OPT_ACTION, .act = o_save, .show = o_count },
    { .label = "CLEAR", .kind = LS_OPT_ACTION, .act = o_clear, .show = o_count },
};
static const ls_opt_ctx_t CTX_ZB = { .name = "ZIGBEE", .job = -1, .radio = LS_RSEL_LORA, LS_OPT_ROWS(OPT_ZB) };

static void zb_draw(tui_surface *sf, tui_rect a)
{
    if (a.h < 14 || a.w < 24) {
        ls_panel_box(sf, a, NULL, TUI_GREEN);
        tui_put_str(sf, a, a.x + 1, a.y + 1, "Enlarge the pane", LS_ATTR_DIM);
        return;
    }
    labs_zb_draw(sf, a);
}

static void zb_enter(void)
{
    s_alone = true;
    s_detail = false;
    cfg_load();
    labs_zb_enter();
    if (s_auto && have_lr() && s_mode == MODE_OFF) start(s_last_mode == MODE_LISTEN ? MODE_LISTEN : MODE_SCAN);
}
static void zb_leave(void) { labs_zb_leave(); s_alone = false; s_detail = false; }
static bool zb_key(ls_tk_t k, char ch)
{
    if (!s_detail && k == LS_TK_CHAR && ls_opt_key(&CTX_ZB, ch)) return true;
    return labs_zb_key(k, ch);
}
static bool zb_touch(int col, int row)
{
    const char c = labs_zb_touch(col, row);
    if (c == 'o') ls_opt_open(&CTX_ZB);
    else if (c) labs_zb_key(LS_TK_CHAR, c);
    return true;
}

const ls_tui_screen_t ls_scr_zigbee = {
    .name = "ZIGBEE", .hint = "S scan  L listen  < > channel  W save  O options",
    .enter = zb_enter, .leave = zb_leave, .draw = zb_draw, .key = zb_key, .touch = zb_touch,
};
