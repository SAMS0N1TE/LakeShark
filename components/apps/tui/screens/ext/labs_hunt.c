/* LORA LABS > HUNT: every LoRa packet on up to 32 channels at once.

   The LR2021 runs a channel-activity scan on its own (lr2021_coproc.inc):
   it hops a list of channels, each with its own frequency, spreading factor
   and bandwidth, listens for a preamble on each, and receives whatever it
   finds, telling the host which channel it came in on. A pass over 32
   channels takes about 40 ms. HUNT gives it a PLAN (LoRaWAN, Meshtastic,
   MeshCore, the band, this board's own mesh settings), shows each channel's
   packets and signal, and names what it recognises in each packet:
   Meshtastic's header, LoRaWAN's frame type and device, MeshCore's packet
   type. Payloads are encrypted; the headers are not.

   The scan runs on its own task with the mesh paused, and stops with the
   mode. */

#include "../../ls_tui_screen.h"
#include "labs_modes.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "../../ls_tui_ui.h"
#include "../../ls_motion.h"
#include "ls_lora.h"
#ifdef ESP_PLATFORM
#include "ls_lora_lr20xx.h"
extern bool ls_mesh_radio_hold(bool on);
#else
typedef struct { uint32_t hz, bw_hz; uint8_t sf; } lr20xx_chip_chan_t;
#endif

#define WHITE   TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
#define DIMW    TUI_ATTR(TUI_WHITE, TUI_BLACK)
#define CYAN    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
#define MAGENTA TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)
#define YELLOW  TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)
#define GREEN   TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
#define RED     TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)
#define FAINT   TUI_ATTR(TUI_BLUE, TUI_BLACK)

#define MAXCH 32
#define RING 32
#define SHOWN 40

/* ------------------------------------------------------------ plans */

enum { SY_MESHTASTIC = 0x2B, SY_LORAWAN = 0x34, SY_PRIVATE = 0x12 };
typedef struct { const char *name, *what; uint8_t sync; } plan_t;
static const plan_t PLANS[] = {
    { "THIS MESH",      "the board's own LoRa settings", 0 },
    { "MESHTASTIC US",  "all eight presets at their default slots", SY_MESHTASTIC },
    { "MESHCORE US",    "910.525 and the wide presets", SY_PRIVATE },
    { "LORAWAN US",     "sub-band 2, SF7 and SF10, +SF8/500", SY_LORAWAN },
    { "LORAWAN EU",     "868 MHz, SF7 and SF12", SY_LORAWAN },
    { "MESHTASTIC EU",  "869.525 LongFast + 433.875", SY_MESHTASTIC },
    { "LORAWAN 433",    "433.175 433.375 433.575", SY_LORAWAN },
    { "MESHTASTIC 2.4", "2.4 GHz presets (wide: x3.25 bandwidth)", SY_MESHTASTIC },
    { "US BAND",        "902-927 every 800 kHz, SF7/125, private", SY_PRIVATE },
};
#define NPLANS ((int)(sizeof(PLANS) / sizeof(PLANS[0])))

static int s_plan = 1;
EXT_RAM_BSS_ATTR static lr20xx_chip_chan_t s_ch[MAXCH];
static int s_nch;
static uint8_t s_sync;

static void add(double mhz, int sf, double bw_khz)
{
    if (s_nch >= MAXCH) return;
    s_ch[s_nch].hz = (uint32_t)(mhz * 1e6 + 0.5);
    s_ch[s_nch].sf = (uint8_t)sf;
    s_ch[s_nch].bw_hz = (uint32_t)(bw_khz * 1000 + 0.5);
    s_nch++;
}

static void plan_fill(int p)
{
    s_nch = 0;
    s_sync = PLANS[p].sync;
    switch (p) {
    case 0: {
        const ls_lora_cfg_t *c = ls_lora_cfg();
        if (c && c->freq_hz) { add(c->freq_hz / 1e6, c->sf, c->bw_hz / 1000.0); s_sync = c->sync_word; }
        else { add(910.525, 7, 62.5); s_sync = SY_PRIVATE; }
        break;
    }
    /* Each preset's default slot: djb2(name) mod the band's channel count,
       as Meshtastic picks it (LongFast 906.875 checks out). */
    case 1:
        add(906.875, 11, 250); add(913.125, 9, 250); add(918.875, 7, 250); add(908.625, 12, 125);
        add(914.875, 10, 250); add(920.625, 8, 250); add(923.625, 11, 125); add(914.375, 7, 500);
        break;
    case 2: add(910.525, 7, 62.5); add(910.525, 10, 250); add(927.875, 7, 62.5); break;
    case 3:
        for (int i = 0; i < 8; i++) add(903.9 + 0.2 * i, 7, 125);
        for (int i = 0; i < 8; i++) add(903.9 + 0.2 * i, 10, 125);
        add(904.6, 8, 500);
        break;
    case 4: {
        static const double F[8] = { 868.1, 868.3, 868.5, 867.1, 867.3, 867.5, 867.7, 867.9 };
        for (int i = 0; i < 8; i++) add(F[i], 7, 125);
        for (int i = 0; i < 8; i++) add(F[i], 12, 125);
        break;
    }
    case 5: add(869.525, 11, 250); add(869.525, 9, 250); add(433.875, 11, 250); break;
    case 6: add(433.175, 7, 125); add(433.375, 7, 125); add(433.575, 7, 125); add(433.175, 12, 125); break;
    /* LORA_24: 2400-2483.5 MHz, bandwidths x3.25, so 250 kHz presets are
       812.5 kHz wide (102 slots) and 125 kHz ones 406.25 (205 slots). */
    case 7:
        add(2404.46875, 11, 812.5); add(2410.15625, 9, 812.5); add(2445.09375, 7, 812.5);
        add(2441.84375, 10, 812.5); add(2476.78125, 8, 812.5);
        break;
    default: for (double f = 902.3; f < 928 && s_nch < MAXCH; f += 0.8) add(f, 7, 125); break;
    }
}

/* ------------------------------------------------------------ the scan */

typedef struct {
    int64_t us;
    uint8_t ch, len;
    bool crc;
    float rssi, snr;
    int32_t fei;                /* carrier offset, Hz */
    uint8_t data[64];           /* enough for every header named here */
} pkt_t;
static void fingerprint(const pkt_t *p);

EXT_RAM_BSS_ATTR static pkt_t s_ring[RING];
static volatile uint32_t s_w, s_r;            /* producer: the scan task; consumer: the screen */
static volatile bool s_stop, s_running;
static volatile int s_err;
static int64_t s_t0;

#ifdef ESP_PLATFORM
static bool sink(void *ctx, const lr20xx_chip_packet_t *p)
{
    (void)ctx;
    if (!p) return !s_stop;
    if (s_w - s_r < RING) {
        pkt_t *d = &s_ring[s_w % RING];
        d->us = esp_timer_get_time();
        d->ch = p->channel; d->len = p->len; d->crc = p->crc_ok;
        d->rssi = p->rssi_dbm; d->snr = p->snr_db; d->fei = p->fei_hz;
        memcpy(d->data, p->data, p->len < sizeof(d->data) ? p->len : sizeof(d->data));
        __atomic_store_n(&s_w, s_w + 1, __ATOMIC_RELEASE);
    }
    return !s_stop;
}

static void scan_task(void *arg)
{
    (void)arg;
    bool held = false;
    for (int i = 0; i < 300 && !(held = ls_mesh_radio_hold(true)); i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (!held) { ls_mesh_radio_hold(false); s_err = -2; s_running = false; vTaskDelete(NULL); return; }
    const lr20xx_chip_scan_cfg_t cfg = { .chans = s_ch, .n = (uint8_t)s_nch, .sync_word = s_sync,
                                         .cad_symbols = 1, .cad_flags = 0x10, .poll_ms = 5 };
    lr20xx_chip_scan_stats_t st;
    lr20xx_chip_result_t r;
    const esp_err_t e = lr20xx_chip_lora_scan(&cfg, sink, NULL, &st, &r);
    ls_mesh_radio_hold(false);
    s_err = e;
    s_running = false;
    vTaskDelete(NULL);
}
#endif

/* ------------------------------------------------------------ what was heard */

typedef struct { uint32_t n, bad; float rssi, snr; int64_t last_us; } chstat_t;
static chstat_t s_stat[MAXCH];
/* SKYLINE: packets a channel in 15 s steps, the newest step at the front. */
#define DEPTH 16
#define STEP_US 15000000LL
EXT_RAM_BSS_ATTR static uint16_t s_hist[DEPTH][MAXCH];
static int64_t s_step_us;
static void hist_age(int64_t now)
{
    if (!s_step_us) { s_step_us = now; return; }
    while (now - s_step_us >= STEP_US) {
        memmove(&s_hist[1], &s_hist[0], sizeof(s_hist[0]) * (DEPTH - 1));
        memset(&s_hist[0], 0, sizeof(s_hist[0]));
        s_step_us += STEP_US;
    }
}
EXT_RAM_BSS_ATTR static pkt_t s_shown[SHOWN];
static int s_nshown, s_head;
static uint32_t s_total;
static ls_fresh_t s_new;
static char s_say[72];

static bool have_lr(void) { return ls_lora_chip() == LS_LORA_CHIP_LR20XX; }
static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }

static void stop_scan(void)
{
    if (!s_running) return;
    s_stop = true;
    for (int i = 0; i < 150 && s_running; i++) vTaskDelay(pdMS_TO_TICKS(10));   /* the scan sees the stop within a poll */
}

static void start_scan(void)
{
    if (!have_lr()) { snprintf(s_say, sizeof(s_say), "HUNT needs the LR2021 radio"); return; }
    stop_scan();
    plan_fill(s_plan);
    if (!s_nch) return;
    memset(s_stat, 0, sizeof(s_stat));
    memset(s_hist, 0, sizeof(s_hist));
    s_step_us = 0;
    s_w = s_r = 0;
    s_stop = false;
    s_err = 0;
    s_running = true;
    s_t0 = esp_timer_get_time();
#ifdef ESP_PLATFORM
    if (xTaskCreatePinnedToCore(scan_task, "labs_hunt", 6144, NULL, 5, NULL, tskNO_AFFINITY) != pdPASS) {
        s_running = false;
        snprintf(s_say, sizeof(s_say), "No memory for the scan");
        return;
    }
#else
    s_running = false;
#endif
    snprintf(s_say, sizeof(s_say), "Hunting %d channel%s, %s", s_nch, s_nch == 1 ? "" : "s", PLANS[s_plan].name);
}

static void pump(void)
{
    static bool was;
    while (s_r != __atomic_load_n(&s_w, __ATOMIC_ACQUIRE)) {
        const pkt_t *p = &s_ring[s_r % RING];
        if (p->ch < MAXCH) {
            chstat_t *c = &s_stat[p->ch];
            c->n++;
            if (!p->crc) c->bad++;
            c->rssi = p->rssi; c->snr = p->snr; c->last_us = p->us;
            hist_age(p->us);
            if (s_hist[0][p->ch] < 0xFFFF) s_hist[0][p->ch]++;
        }
        s_shown[s_head] = *p;
        s_head = (s_head + 1) % SHOWN;
        if (s_nshown < SHOWN) s_nshown++;
        s_total++;
        fingerprint(p);
        ls_fresh_bump(&s_new);
        s_r++;
    }
    if (was && !s_running && s_err)
        snprintf(s_say, sizeof(s_say), s_err == -2 ? "The mesh would not give up the radio" : "The scan stopped: error %d", s_err);
    was = s_running;
}

/* ------------------------------------------------------------ naming packets */

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* What the header says, by the sync word the plan listens with. */
static uint8_t describe(const pkt_t *p, char *out, size_t n)
{
    const uint8_t *d = p->data;
    const int len = p->len;
    if (!p->crc) { snprintf(out, n, "CRC failed, %d bytes", len); return RED; }
    if (s_sync == SY_MESHTASTIC && len >= 16) {
        const uint32_t to = le32(d), from = le32(d + 4);
        const uint8_t f = d[12];
        char dst[12];
        if (to == 0xFFFFFFFFu) snprintf(dst, sizeof(dst), "ALL");
        else snprintf(dst, sizeof(dst), "!%08lx", (unsigned long)to);
        snprintf(out, n, "MT !%08lx>%s hop %u/%u ch %02X%s", (unsigned long)from, dst, f & 7, (f >> 5) & 7, d[13],
                 f & 8 ? " ack" : "");
        return YELLOW;
    }
    if (s_sync == SY_LORAWAN && len >= 5) {
        static const char *const MT[8] = { "JoinReq", "JoinAccept", "Up", "Down", "ConfUp", "ConfDown", "Rejoin", "Proprietary" };
        const int mt = d[0] >> 5;
        if (mt == 0 && len >= 23)
            snprintf(out, n, "LW JoinReq dev %08lX%08lX", (unsigned long)le32(d + 13), (unsigned long)le32(d + 9));
        else if ((mt >= 2 && mt <= 5) && len >= 8)
            snprintf(out, n, "LW %s dev %08lX fcnt %u", MT[mt], (unsigned long)le32(d + 1), (unsigned)(d[6] | d[7] << 8));
        else snprintf(out, n, "LW %s %d bytes", MT[mt], len);
        return GREEN;
    }
    if (s_sync == SY_PRIVATE && len >= 1) {
        static const char *const PT[16] = { "REQ", "RESPONSE", "TEXT", "ACK", "ADVERT", "GROUP TEXT", "GROUP DATA", "ANON REQ",
                                            "PATH", "TRACE", "MULTIPART", "CONTROL", "12", "13", "14", "RAW" };
        static const char *const RT[4] = { "transport flood", "flood", "direct", "transport direct" };
        snprintf(out, n, "MC %s %s %dB", PT[(d[0] >> 2) & 15], RT[d[0] & 3], len);
        return MAGENTA;
    }
    int k = snprintf(out, n, "%d B ", len);
    for (int i = 0; i < len && i < 10 && k + 3 < (int)n; i++) k += snprintf(out + k, n - (size_t)k, "%02X", d[i]);
    return CYAN;
}

/* ------------------------------------------------------------ fingerprints */

/* Every transmitter's crystal is a little off, and by its own amount: the
   chip measures each packet's carrier offset. A node ID that comes back at
   another offset is another radio claiming that ID. Learned per ID from the
   packets heard: mean and spread of the offset; a packet far outside them
   is flagged. */
#define FPS 24
typedef struct {
    uint32_t id;
    char kind;                  /* M Meshtastic node, L LoRaWAN device, C MeshCore key */
    uint16_t n, odd;
    float mean, m2;             /* running mean and sum of squares (Welford) */
    int32_t last;
    float rssi;
    int64_t last_us;
    bool flagged;
} fp_t;
EXT_RAM_BSS_ATTR static fp_t s_fp[FPS];
static int s_nfp;

/* The sender's ID, by the plan's protocol; false when the header names none. */
static bool sender(const pkt_t *p, uint32_t *id, char *kind)
{
    const uint8_t *d = p->data;
    const int len = p->len < (int)sizeof(p->data) ? p->len : (int)sizeof(p->data);
    if (!p->crc) return false;
    if (s_sync == SY_MESHTASTIC && len >= 16) { *id = le32(d + 4); *kind = 'M'; return true; }
    if (s_sync == SY_LORAWAN && len >= 8) {
        const int mt = d[0] >> 5;
        if (mt == 0 && len >= 23) { *id = le32(d + 9); *kind = 'L'; return true; }       /* DevEUI, low half */
        if (mt == 2 || mt == 4) { *id = le32(d + 1); *kind = 'L'; return true; }          /* uplink DevAddr */
        return false;
    }
    if (s_sync == SY_PRIVATE && len >= 2 && ((d[0] >> 2) & 15) == 4) {                     /* MeshCore ADVERT: its key */
        int at = 1;
        if ((d[0] & 3) == 0 || (d[0] & 3) == 3) at += 4;                                   /* transport codes */
        if (at >= len) return false;
        at += 1 + d[at];                                                                    /* path */
        if (at + 4 > len) return false;
        *id = (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3];
        *kind = 'C';
        return true;
    }
    return false;
}

static void fingerprint(const pkt_t *p)
{
    uint32_t id; char kind;
    if (!sender(p, &id, &kind)) return;
    fp_t *f = NULL;
    for (int i = 0; i < s_nfp; i++) if (s_fp[i].id == id && s_fp[i].kind == kind) f = &s_fp[i];
    if (!f) {
        int slot = s_nfp < FPS ? s_nfp++ : 0;
        if (slot == 0 && s_nfp == FPS) for (int i = 1; i < FPS; i++) if (s_fp[i].last_us < s_fp[slot].last_us) slot = i;
        f = &s_fp[slot];
        memset(f, 0, sizeof(*f));
        f->id = id; f->kind = kind;
    }
    const float x = (float)p->fei;
    if (f->n >= 3) {
        /* outside four spreads and 400 Hz: not the crystal this ID had */
        const float sd = sqrtf(f->m2 / (f->n - 1));
        if (fabsf(x - f->mean) > 4 * sd + 400) { f->odd++; f->flagged = true; f->last = p->fei; f->rssi = p->rssi; f->last_us = p->us; return; }
    }
    f->n++;
    const float d = x - f->mean;
    f->mean += d / f->n;
    f->m2 += d * (x - f->mean);
    f->last = p->fei; f->rssi = p->rssi; f->last_us = p->us;
}

/* ------------------------------------------------------------ drawing */

static uint8_t rssi_ink(float dbm)
{
    return dbm >= -70 ? RED : dbm >= -90 ? YELLOW : dbm >= -105 ? GREEN : CYAN;
}

static void emblem(tui_surface *sf, tui_rect a, int x, int y)
{
    /* a chirp sweeping up through its channels, lit by real packets */
    const uint8_t lvl = ls_fresh_level(&s_new, 1500);
    put(sf, a, x, y,     "   /|  /|  /|", lvl > 170 ? WHITE : s_running ? MAGENTA : FAINT);
    put(sf, a, x, y + 1, "  / | / | / |", lvl > 85 ? MAGENTA : s_running ? TUI_ATTR(TUI_MAGENTA, TUI_BLACK) : FAINT);
    put(sf, a, x, y + 2, " /  |/  |/  |", s_running ? TUI_ATTR(TUI_MAGENTA, TUI_BLACK) : FAINT);
    put(sf, a, x, y + 3, "=============", lvl > 0 ? YELLOW : FAINT);
}

static void header(tui_surface *sf, tui_rect a)
{
    emblem(sf, a, a.x + 1, a.y);
    const int x = a.x + 16;
    char t[80];
    snprintf(t, sizeof(t), "HUNT  %s", PLANS[s_plan].name);
    put(sf, a, x, a.y, t, WHITE);
    put(sf, a, x, a.y + 1, PLANS[s_plan].what, DIMW);
    if (s_running) {
        const unsigned secs = (unsigned)((esp_timer_get_time() - s_t0) / 1000000);
        snprintf(t, sizeof(t), "%d channels  sync %02X  %u s  %lu packets", s_nch, s_sync, secs, (unsigned long)s_total);
        put(sf, a, x, a.y + 2, t, GREEN);
    } else put(sf, a, x, a.y + 2, have_lr() ? "stopped: START hunts this plan" : "needs the LR2021", YELLOW);
}

static void channels(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "CHANNELS", TUI_MAGENTA);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (!s_nch) plan_fill(s_plan);
    const int64_t now = esp_timer_get_time();
    const int cols = in.w >= 80 ? 2 : 1, cw = in.w / cols;
    const int rows = in.h;
    for (int i = 0; i < s_nch && i < rows * cols; i++) {
        const int cx = in.x + (i / rows) * cw, cy = in.y + i % rows;
        const chstat_t *c = &s_stat[i];
        const bool hot = c->last_us && now - c->last_us < 3000000;
        char t[48];
        snprintf(t, sizeof(t), "%9.3f SF%-2u %5.1fk", s_ch[i].hz / 1e6, s_ch[i].sf, s_ch[i].bw_hz / 1000.0);
        put(sf, in, cx, cy, t, hot ? WHITE : c->n ? DIMW : FAINT);
        /* packets as a ladder: one rung per doubling */
        int lit = 0;
        for (uint32_t k = c->n; k && lit < 8; k /= 2) lit++;
        for (int k = 0; k < 8; k++)
            tui_put_char(sf, in, cx + 23 + k, cy, k < lit ? (hot && k == lit - 1 ? '#' : '=') : '.', k < lit ? rssi_ink(c->rssi) : FAINT);
        if (c->n && cw >= 45) {
            snprintf(t, sizeof(t), "%4lu %4.0f", (unsigned long)c->n, (double)c->rssi);
            put(sf, in, cx + 32, cy, t, hot ? rssi_ink(c->rssi) : DIMW);
        }
    }
}

static void packets(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "PACKETS", TUI_YELLOW);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (!s_nshown) {
        put(sf, in, in.x + 1, in.y + 1, s_running ? "listening on every channel at once..." : "PLAN picks the channels, START hunts", FAINT);
        return;
    }
    const int64_t now = esp_timer_get_time();
    for (int r = 0; r < s_nshown && r < in.h; r++) {
        const pkt_t *p = &s_shown[(s_head - 1 - r + SHOWN) % SHOWN];
        const unsigned age = (unsigned)((now - p->us) / 1000000);
        char t[96], d[80];
        snprintf(t, sizeof(t), "%3us %8.3f %4.0f %+3.0f %+5.1fk", age > 999 ? 999 : age, p->ch < s_nch ? s_ch[p->ch].hz / 1e6 : 0.0,
                 (double)p->rssi, (double)p->snr, p->fei / 1000.0);
        put(sf, in, in.x, in.y + r, t, age < 3 ? WHITE : DIMW);
        const uint8_t ink = describe(p, d, sizeof(d));
        put(sf, in, in.x + 33, in.y + r, d, ink);
    }
}

/* FINGERPRINTS: each sender's offset as a mark on a +-10 kHz ruler, its
   spread as the bracket round it; a packet at another offset is flagged. */
static void fingerprints(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "FINGERPRINTS  carrier offset", TUI_CYAN);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (!s_nfp) { put(sf, in, in.x + 1, in.y, "each sender's crystal, learned from its packets", FAINT); return; }
    const int rw = in.w - 24 > 8 ? in.w - 24 : 8;
    const int64_t now = esp_timer_get_time();
    for (int r = 0; r < s_nfp && r < in.h; r++) {
        const fp_t *f = &s_fp[r];
        char t[48];
        snprintf(t, sizeof(t), "%c %08lX %3u", f->kind, (unsigned long)f->id, f->n);
        const bool hot = now - f->last_us < 3000000;
        put(sf, in, in.x, in.y + r, t, f->flagged ? RED : hot ? WHITE : DIMW);
        const int rx = in.x + 15;                          /* the ruler: centre 0, ends +-10 kHz */
        for (int k = 0; k < rw; k++) tui_put_char(sf, in, rx + k, in.y + r, k == rw / 2 ? '|' : '-', FAINT);
        const float sd = f->n > 1 ? sqrtf(f->m2 / (f->n - 1)) : 0;
        const int c = rx + rw / 2 + (int)lroundf(f->mean / 10000.0f * (rw / 2));
        const int w = (int)lroundf((sd * 2 + 100) / 10000.0f * (rw / 2));
        tui_put_char(sf, in, c - w - 1, in.y + r, '[', CYAN);
        tui_put_char(sf, in, c + w + 1, in.y + r, ']', CYAN);
        tui_put_char(sf, in, c, in.y + r, 'o', f->kind == 'M' ? YELLOW : f->kind == 'L' ? GREEN : MAGENTA);
        if (f->flagged) {
            const int lx = rx + rw / 2 + (int)lroundf(f->last / 10000.0f * (rw / 2));
            tui_put_char(sf, in, lx, in.y + r, 'X', RED);
        }
        snprintf(t, sizeof(t), "%+.2fk%s", f->mean / 1000.0f, f->flagged ? " !" : "");
        put(sf, in, rx + rw + 1, in.y + r, t, f->flagged ? RED : DIMW);
    }
}

/* The last four minutes in 3D: a row of towers a channel, stepping back in
   time up and to the right, each as tall as the packets heard on it in that
   step. Only packets raise a tower; nothing here moves on its own except the
   steps sliding back as time passes. */
static void skyline(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, "SKYLINE  4 MIN", TUI_GREEN);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    const int64_t now = esp_timer_get_time();
    if (s_running) hist_age(now);
    const int n = s_nch > 0 ? s_nch : 1;
    int depth = DEPTH;
    if (depth > in.h - 5) depth = in.h - 5;
    if (depth < 3) return;
    const int dx = in.w >= n * 4 + depth * 2 + 10 ? 2 : 1;      /* each step back: this far right */
    int cw = (in.w - depth * dx - 10) / n;
    if (cw > 9) cw = 9;
    if (cw < 1) cw = 1;
    const int maxh = in.h - depth - 2;
    uint16_t top = 1;
    for (int t = 0; t < depth; t++) for (int c = 0; c < n; c++) if (s_hist[t][c] > top) top = s_hist[t][c];
    const int x0 = in.x + 1, y0 = in.y + in.h - 2;
    static const uint8_t AGE[4] = { TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK),
                                    TUI_ATTR(TUI_GREEN, TUI_BLACK), TUI_ATTR(TUI_CYAN, TUI_BLACK) };
    for (int t = depth - 1; t >= 0; t--) {                 /* back to front: the front hides what is behind */
        const int by = y0 - t, bx = x0 + t * dx;
        for (int c = 0; c < n; c++) {
            const int x = bx + c * cw;
            const int v = s_hist[t][c];
            int h = v ? 1 + (v * (maxh - 1) + top - 1) / top : 0;
            if (h > maxh) h = maxh;
            const uint8_t body = t == 0 ? rssi_ink(s_stat[c].rssi) : AGE[t < 2 ? 1 : t < 6 ? 2 : 3];
            for (int k = 0; k < (cw >= 6 ? 4 : cw - (cw > 2)); k++) {
                tui_put_char(sf, in, x + k, by, h ? '#' : (k == 0 ? '.' : ' '), h ? body : FAINT);
                for (int j = 1; j < h; j++) tui_put_char(sf, in, x + k, by - j, j == h - 1 ? '=' : (k == 0 ? '|' : ':'), j == h - 1 ? WHITE : body);
            }
        }
    }
    /* the axes: channels along the front, time going back on the right */
    for (int c = 0; c < n && cw >= 2; c++) {
        char l[4];
        snprintf(l, sizeof(l), "%d", c + 1);
        put(sf, in, x0 + c * cw, y0 + 1, l, DIMW);
    }
    put(sf, in, x0 + n * cw + 1, y0, "< now", YELLOW);
    put(sf, in, x0 + n * cw + (depth - 1) * dx + 1, y0 - depth + 1, "< 4 min", FAINT);
}

void labs_hunt_draw(tui_surface *sf, tui_rect area)
{
    pump();
    const int bar_h = ls_btn_raised_height(area, 5);
    const int head_h = 5;
    header(sf, tui_rect_make(area.x, area.y, area.w, head_h));
    const int body_y = area.y + head_h, body_h = area.h - head_h - bar_h - 2;
    const int want = (s_nch ? s_nch : 4) + 2;
    const int ch_h = want > body_h / 2 ? body_h / 2 : want;
    channels(sf, tui_rect_make(area.x, body_y, area.w, ch_h));
    const int left = body_h - ch_h;
    int pk_h = left;
    if (left >= 26) pk_h = left * 2 / 5 < 8 ? 8 : left * 2 / 5;      /* tall: the rest is the skyline */
    packets(sf, tui_rect_make(area.x, body_y + ch_h, area.w, pk_h));
    int y = body_y + ch_h + pk_h, rest = left - pk_h;
    if (rest >= 20) {
        int fh = s_nfp + 2 < 5 ? 5 : s_nfp + 2;
        if (fh > rest / 3) fh = rest / 3;
        fingerprints(sf, tui_rect_make(area.x, y, area.w, fh));
        y += fh; rest -= fh;
    }
    if (rest >= 12) skyline(sf, tui_rect_make(area.x, y, area.w, rest));
    if (s_say[0]) ls_safe_line(sf, area, area.y + area.h - bar_h - 1, s_say, YELLOW);
    const ls_btn_t b[] = {
        { s_running ? "STOP" : "START", NULL, 's', s_running, !have_lr(), false },
        { "PLAN", PLANS[s_plan].name, 'p', false, false, false },
        { "CLEAR", NULL, 'c', false, !s_total, false },
        { "LABS", "all", 'm', false, false, false },
        { "< PLAN", NULL, ',', false, false, false },
    };
    ls_btn_bar_raised(sf, tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h), b, 5, -1);
}

static void next_plan(int by)
{
    s_plan = (s_plan + by + NPLANS) % NPLANS;
    const bool was = s_running;
    if (was) stop_scan();
    plan_fill(s_plan);
    memset(s_stat, 0, sizeof(s_stat));
    if (was) start_scan();
    else snprintf(s_say, sizeof(s_say), "%s: %s", PLANS[s_plan].name, PLANS[s_plan].what);
}

bool labs_hunt_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_RIGHT) { next_plan(1); return true; }
    if (k == LS_TK_LEFT) { next_plan(-1); return true; }
    if (k != LS_TK_CHAR) return false;
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    switch (ch) {
    case 's': if (s_running) { stop_scan(); s_say[0] = 0; } else start_scan(); return true;
    case 'p': case '.': case '>': next_plan(1); return true;
    case ',': case '<': next_plan(-1); return true;
    case 'c': memset(s_stat, 0, sizeof(s_stat)); memset(s_hist, 0, sizeof(s_hist)); s_nshown = s_head = 0; s_total = 0; s_nfp = 0; return true;
    default: return false;
    }
}

char labs_hunt_touch(int col, int row)
{
    (void)col; (void)row;
    const int b = ls_btn_hit(col, row);
    return b >= 0 && b < 5 ? "spcm,"[b] : 0;
}

void labs_hunt_enter(void) { s_say[0] = 0; plan_fill(s_plan); if (!have_lr()) snprintf(s_say, sizeof(s_say), "HUNT needs the LR2021 radio"); }
void labs_hunt_leave(void) { stop_scan(); }
/* One line for the LABS page: what HUNT has found, or what it would do. */
void labs_hunt_summary(char *out, size_t n)
{
    if (!have_lr()) { snprintf(out, n, "Needs the LR2021 radio"); return; }
    if (!s_total) { snprintf(out, n, "%s%s", s_running ? "Listening: " : "Plan ", PLANS[s_plan].name); return; }
    snprintf(out, n, "%lu packet%s, %d sender%s", (unsigned long)s_total, s_total == 1 ? "" : "s",
             s_nfp, s_nfp == 1 ? "" : "s");
}
