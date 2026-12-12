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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "../../ls_tui_ui.h"
#include "../../ls_motion.h"
#include "../../ls_field.h"
#include "../../ls_options.h"
#include "ls_lora.h"
#include "ls_gps.h"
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
#define SHOWN 64
#define PKT_MAX 255

#ifndef LS_SNIFF_ROOT
#define LS_SNIFF_ROOT "/sdcard/lakeshark"
#endif
#define SNIFF_DIR LS_SNIFF_ROOT "/lora"
#define SNIFF_CFG SNIFF_DIR "/sniff.cfg"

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
#define PLAN_24 7
static const char *const PLAN_NAMES[NPLANS] = {
    "THIS MESH", "MESHTASTIC US", "MESHCORE US", "LORAWAN US", "LORAWAN EU",
    "MESHTASTIC EU", "LORAWAN 433", "MESHTASTIC 2.4", "US BAND",
};

static int s_plan = 1;
EXT_RAM_BSS_ATTR static lr20xx_chip_chan_t s_ch[MAXCH];
static int s_nch;
static uint8_t s_sync;

static bool have_lr(void) { return ls_lora_chip() == LS_LORA_CHIP_LR20XX; }
static bool plan_ok(int p) { return p != PLAN_24 || have_lr(); }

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
    uint32_t hz, bw_hz;
    uint8_t ch, len, sf, sync;
    bool crc, fei_ok;
    float rssi, snr;
    int32_t fei;                /* carrier offset, Hz */
    uint8_t data[PKT_MAX];
} pkt_t;
static void fingerprint(const pkt_t *p);

EXT_RAM_BSS_ATTR static pkt_t s_ring[RING];
static volatile uint32_t s_w, s_r;            /* producer: the scan task; consumer: the screen */
static volatile uint32_t s_drop;
static volatile bool s_stop, s_running;
static volatile int s_err;
static int64_t s_t0;
static bool s_sx, s_alone;
static int s_sx_ch;
static volatile uint8_t s_sx_ch_now;
EXT_RAM_BSS_ATTR static ls_field_state_t s_fs;

static pkt_t *slot_free(void)
{
    if (s_w - s_r >= RING) { s_drop++; return NULL; }
    return &s_ring[s_w % RING];
}

#ifdef ESP_PLATFORM
static bool sink(void *ctx, const lr20xx_chip_packet_t *p)
{
    (void)ctx;
    if (!p) return !s_stop;
    pkt_t *d = slot_free();
    if (d) {
        d->us = esp_timer_get_time();
        d->ch = p->channel; d->len = p->len; d->crc = p->crc_ok;
        d->rssi = p->rssi_dbm; d->snr = p->snr_db; d->fei = p->fei_hz; d->fei_ok = true;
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

static void sx_sink(const uint8_t *data, int len, float rssi, float snr)
{
    pkt_t *d = slot_free();
    if (!d || len <= 0) return;
    d->us = esp_timer_get_time();
    d->ch = s_sx_ch_now; d->len = (uint8_t)(len > PKT_MAX ? PKT_MAX : len); d->crc = true;
    d->rssi = rssi; d->snr = snr; d->fei = 0; d->fei_ok = false;
    memcpy(d->data, data, d->len);
    __atomic_store_n(&s_w, s_w + 1, __ATOMIC_RELEASE);
}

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

static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }
static void say(const char *s) { snprintf(s_say, sizeof(s_say), "%s", s); }

enum { F_ALL, F_GOOD, F_MT, F_LW, F_MC, F_OTHER, F_N };
static const char *const FILTERS[F_N] = { "ALL", "GOOD CRC", "MESHTASTIC", "LORAWAN", "MESHCORE", "OTHER" };
static int s_filter;
static int s_floor = -140;
static bool s_save;
static FILE *s_csv, *s_pcap;
static uint32_t s_saved;
static int64_t s_flush_us;
static char s_save_name[32];

EXT_RAM_BSS_ATTR static ls_gps_state_t s_gps;
static int64_t s_gps_us;

static bool fix_now(double *lat, double *lon)
{
    const int64_t now = esp_timer_get_time();
    if (!s_gps_us || now - s_gps_us > 1000000) { ls_gps_get(&s_gps); s_gps_us = now; }
    if (!s_gps.fix) return false;
    *lat = s_gps.lat_deg;
    *lon = s_gps.lon_deg;
    return true;
}

static int make_dir(const char *p)
{
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0775);
#endif
}

static bool dirs(void)
{
    make_dir(LS_SNIFF_ROOT);
    return make_dir(SNIFF_DIR) == 0 || errno == EEXIST;
}

static void cfg_save(void)
{
    if (!s_alone || !dirs()) return;
    FILE *f = fopen(SNIFF_CFG, "w");
    if (!f) return;
    fprintf(f, "plan=%d\nch=%d\nfilter=%d\nfloor=%d\nsave=%d\n", s_plan, s_sx_ch, s_filter, s_floor, s_save ? 1 : 0);
    fclose(f);
}

static void cfg_load(void)
{
    FILE *f = fopen(SNIFF_CFG, "r");
    if (!f) return;
    char line[40];
    while (fgets(line, sizeof(line), f)) {
        int v;
        if (sscanf(line, "plan=%d", &v) == 1 && v >= 0 && v < NPLANS) s_plan = v;
        else if (sscanf(line, "ch=%d", &v) == 1 && v >= 0 && v < MAXCH) s_sx_ch = v;
        else if (sscanf(line, "filter=%d", &v) == 1 && v >= 0 && v < F_N) s_filter = v;
        else if (sscanf(line, "floor=%d", &v) == 1 && v >= -140 && v <= -40) s_floor = v;
        else if (sscanf(line, "save=%d", &v) == 1) s_save = v != 0;
    }
    fclose(f);
    if (!plan_ok(s_plan)) s_plan = 1;
}

static void put16be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void save_close(void)
{
    if (s_csv) fclose(s_csv);
    if (s_pcap) fclose(s_pcap);
    s_csv = s_pcap = NULL;
}

static bool save_open(void)
{
    save_close();
    if (!dirs()) { say("No card: SAVE needs the SD card"); return false; }
    const time_t t = time(NULL);
    struct tm tm_buf;
    const struct tm *tm = t > 1600000000 ? localtime_r(&t, &tm_buf) : NULL;
    if (tm) strftime(s_save_name, sizeof(s_save_name), "sniff-%Y%m%d-%H%M%S", tm);
    else snprintf(s_save_name, sizeof(s_save_name), "sniff-up%lu", (unsigned long)(esp_timer_get_time() / 1000000));
    char path[96];
    snprintf(path, sizeof(path), SNIFF_DIR "/%s.csv", s_save_name);
    s_csv = fopen(path, "w");
    snprintf(path, sizeof(path), SNIFF_DIR "/%s.pcap", s_save_name);
    s_pcap = fopen(path, "wb");
    if (!s_csv || !s_pcap) { save_close(); say("The card would not take the files"); return false; }
    fputs("time,uptime_ms,lat,lon,freq_hz,sf,bw_hz,sync,rssi_dbm,snr_db,offset_hz,crc,len,proto,summary,hex\n", s_csv);
    const uint32_t gh[6] = { 0xa1b2c3d4u, 0x00040002u, 0, 0, 65535, 270 };
    fwrite(gh, 1, sizeof(gh), s_pcap);
    s_saved = 0;
    s_flush_us = esp_timer_get_time();
    return true;
}

static void set_save(bool on)
{
    if (on && !save_open()) on = false;
    if (!on) save_close();
    s_save = on;
    if (on) snprintf(s_say, sizeof(s_say), "Saving to %s", s_save_name);
    cfg_save();
}

static char proto(const pkt_t *p);
static uint8_t describe(const pkt_t *p, char *out, size_t n);

static void save_pkt(const pkt_t *p)
{
    if (!s_csv || !s_pcap) return;
    const int64_t now = esp_timer_get_time();
    const time_t wall = time(NULL);
    const double at = (wall > 1600000000 ? (double)wall : 0) - (now - p->us) / 1e6;
    char summary[80], stamp[24] = "";
    describe(p, summary, sizeof(summary));
    for (char *c = summary; *c; c++) if (*c == '"') *c = '\'';
    if (wall > 1600000000) {
        const time_t ts = (time_t)at;
        struct tm tm_buf;
        const struct tm *tm = gmtime_r(&ts, &tm_buf);
        if (tm) strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", tm);
    }
    double lat, lon;
    fprintf(s_csv, "%s,%lld,", stamp, (long long)(p->us / 1000));
    if (fix_now(&lat, &lon)) fprintf(s_csv, "%.6f,%.6f,", lat, lon);
    else fputs(",,", s_csv);
    fprintf(s_csv, "%lu,%u,%lu,%02X,%.1f,%.1f,", (unsigned long)p->hz,
            p->sf, (unsigned long)p->bw_hz, p->sync, (double)p->rssi, (double)p->snr);
    if (p->fei_ok) fprintf(s_csv, "%ld", (long)p->fei);
    fprintf(s_csv, ",%d,%u,%c,\"%s\",", p->crc ? 1 : 0, p->len, proto(p), summary);
    for (int i = 0; i < p->len; i++) fprintf(s_csv, "%02X", p->data[i]);
    fputc('\n', s_csv);
    uint8_t lt[15];
    lt[0] = 0; lt[1] = 0; put16be(lt + 2, sizeof(lt)); put32be(lt + 4, p->hz);
    lt[8] = (uint8_t)(p->bw_hz / 125000); lt[9] = p->sf;
    const int r = (int)lroundf(p->rssi) + 139;
    lt[10] = lt[11] = lt[12] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
    lt[13] = (uint8_t)(int8_t)lroundf(p->snr * 4);
    lt[14] = p->sync;
    const double whole = at > 0 ? at : p->us / 1e6;
    const uint32_t rec[4] = { (uint32_t)whole, (uint32_t)((whole - (uint32_t)whole) * 1e6), (uint32_t)(sizeof(lt) + p->len), (uint32_t)(sizeof(lt) + p->len) };
    fwrite(rec, 1, sizeof(rec), s_pcap);
    fwrite(lt, 1, sizeof(lt), s_pcap);
    fwrite(p->data, 1, p->len, s_pcap);
    s_saved++;
    if (now - s_flush_us > 2000000) {
        s_flush_us = now;
        if (fflush(s_csv) || fflush(s_pcap)) { save_close(); s_save = false; say("SD write failed; SAVE is off"); }
    }
}

static void sx_stop(void)
{
    ls_field_packet_sink(NULL);
    ls_field_direct(false);
    s_sx = false;
    s_running = false;
}

static bool sx_tune(void)
{
    if (!s_nch) return false;
    if (s_sx_ch >= s_nch) s_sx_ch = 0;
    ls_field_snapshot(&s_fs);
    ls_lora_cfg_t c = s_fs.config;
    const lr20xx_chip_chan_t *ch = &s_ch[s_sx_ch];
    c.freq_hz = ch->hz; c.sf = ch->sf; c.bw_hz = ch->bw_hz; c.sync_word = s_sync;
    c.invert_iq = false; c.implicit_rx_bytes = 0; c.crc_on = true;
    if (c.preamble < 8) c.preamble = 16;
    c.cal_min_mhz = (uint16_t)(ch->hz / 4000000u * 4u);
    c.cal_max_mhz = c.cal_min_mhz + 4;
    s_sx_ch_now = (uint8_t)s_sx_ch;
    return ls_field_configure(&c);
}

static bool sx_start(void)
{
    if (!ls_field_start()) { say("The LoRa worker would not start"); return false; }
    ls_field_packet_sink(sx_sink);
    if (!ls_field_mode(LS_LAB_PACKETS) || !sx_tune() || !ls_field_direct(true)) {
        ls_field_packet_sink(NULL);
        say("The LoRa radio refused that channel");
        return false;
    }
    s_sx = s_running = true;
    return true;
}

static void stop_scan(void)
{
    if (s_sx) { sx_stop(); return; }
    if (!s_running) return;
    s_stop = true;
    for (int i = 0; i < 150 && s_running; i++) vTaskDelay(pdMS_TO_TICKS(10));   /* the scan sees the stop within a poll */
}

static void start_scan(void)
{
    if (!plan_ok(s_plan)) { say("That plan needs the LR2021 radio"); return; }
    stop_scan();
    plan_fill(s_plan);
    if (!s_nch) return;
    memset(s_stat, 0, sizeof(s_stat));
    memset(s_hist, 0, sizeof(s_hist));
    s_step_us = 0;
    s_w = s_r = 0;
    s_drop = 0;
    s_stop = false;
    s_err = 0;
    s_t0 = esp_timer_get_time();
    if (!have_lr()) {
        if (sx_start())
            snprintf(s_say, sizeof(s_say), "Listening on %.3f, channel %d of %d", s_ch[s_sx_ch].hz / 1e6, s_sx_ch + 1, s_nch);
        if (s_save && !s_csv) set_save(true);
        return;
    }
    s_running = true;
#ifdef ESP_PLATFORM
    if (xTaskCreatePinnedToCore(scan_task, "labs_hunt", 6144, NULL, 5, NULL, tskNO_AFFINITY) != pdPASS) {
        s_running = false;
        say("No memory for the scan");
        return;
    }
#else
    s_running = false;
#endif
    snprintf(s_say, sizeof(s_say), "Hunting %d channel%s, %s", s_nch, s_nch == 1 ? "" : "s", PLANS[s_plan].name);
    if (s_save && !s_csv) set_save(true);
}

static void pump(void)
{
    static bool was;
    while (s_r != __atomic_load_n(&s_w, __ATOMIC_ACQUIRE)) {
        pkt_t *p = &s_ring[s_r % RING];
        if (p->ch < s_nch) { p->hz = s_ch[p->ch].hz; p->bw_hz = s_ch[p->ch].bw_hz; p->sf = s_ch[p->ch].sf; }
        else { p->hz = 0; p->bw_hz = 0; p->sf = 0; }
        p->sync = s_sync;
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
        if (s_save) save_pkt(p);
        ls_fresh_bump(&s_new);
        s_r++;
    }
    if (was && !s_running && s_err)
        snprintf(s_say, sizeof(s_say), s_err == -2 ? "The mesh would not give up the radio" : "The scan stopped: error %d", s_err);
    was = s_running;
}

/* ------------------------------------------------------------ naming packets */

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return (unsigned)(p[0] | p[1] << 8); }

static char proto(const pkt_t *p)
{
    if (!p->crc) return 'X';
    if (p->sync == SY_MESHTASTIC && p->len >= 16) return 'M';
    if (p->sync == SY_LORAWAN && p->len >= 5) return 'L';
    if (p->sync == SY_PRIVATE && p->len >= 1) return 'C';
    return '?';
}

static bool passes(const pkt_t *p)
{
    if (s_floor > -140 && p->rssi < s_floor) return false;
    const char k = proto(p);
    switch (s_filter) {
    case F_GOOD: return p->crc;
    case F_MT: return k == 'M';
    case F_LW: return k == 'L';
    case F_MC: return k == 'C';
    case F_OTHER: return k == '?';
    default: return true;
    }
}

static int visible(int *idx)
{
    int n = 0;
    for (int r = 0; r < s_nshown; r++) {
        const int i = (s_head - 1 - r + SHOWN) % SHOWN;
        if (passes(&s_shown[i])) idx[n++] = i;
    }
    return n;
}

static const char *const MC_TYPE[16] = { "REQ", "RESPONSE", "TEXT", "ACK", "ADVERT", "GROUP TEXT", "GROUP DATA", "ANON REQ",
                                         "PATH", "TRACE", "MULTIPART", "CONTROL", "12", "13", "14", "RAW" };
static const char *const MC_ROUTE[4] = { "transport flood", "flood", "direct", "transport direct" };
static const char *const LW_TYPE[8] = { "JoinReq", "JoinAccept", "Up", "Down", "ConfUp", "ConfDown", "Rejoin", "Proprietary" };

/* What the header says, by the sync word the plan listens with. */
static uint8_t describe(const pkt_t *p, char *out, size_t n)
{
    const uint8_t *d = p->data;
    const int len = p->len;
    switch (proto(p)) {
    case 'X': snprintf(out, n, "CRC failed, %d bytes", len); return RED;
    case 'M': {
        const uint32_t to = le32(d), from = le32(d + 4);
        const uint8_t f = d[12];
        char dst[12];
        if (to == 0xFFFFFFFFu) snprintf(dst, sizeof(dst), "ALL");
        else snprintf(dst, sizeof(dst), "!%08lx", (unsigned long)to);
        snprintf(out, n, "MT !%08lx>%s hop %u/%u ch %02X%s", (unsigned long)from, dst, f & 7, (f >> 5) & 7, d[13],
                 f & 8 ? " ack" : "");
        return YELLOW;
    }
    case 'L': {
        const int mt = d[0] >> 5;
        if (mt == 0 && len >= 23)
            snprintf(out, n, "LW JoinReq dev %08lX%08lX", (unsigned long)le32(d + 13), (unsigned long)le32(d + 9));
        else if ((mt >= 2 && mt <= 5) && len >= 8)
            snprintf(out, n, "LW %s dev %08lX fcnt %u", LW_TYPE[mt], (unsigned long)le32(d + 1), le16(d + 6));
        else snprintf(out, n, "LW %s %d bytes", LW_TYPE[mt], len);
        return GREEN;
    }
    case 'C':
        snprintf(out, n, "MC %s %s %dB", MC_TYPE[(d[0] >> 2) & 15], MC_ROUTE[d[0] & 3], len);
        return MAGENTA;
    default: break;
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
    const int len = p->len;
    switch (proto(p)) {
    case 'M': *id = le32(d + 4); *kind = 'M'; return true;
    case 'L': {
        if (len < 8) return false;
        const int mt = d[0] >> 5;
        if (mt == 0 && len >= 23) { *id = le32(d + 9); *kind = 'L'; return true; }       /* DevEUI, low half */
        if (mt == 2 || mt == 4) { *id = le32(d + 1); *kind = 'L'; return true; }          /* uplink DevAddr */
        return false;
    }
    case 'C': {
        if (len < 2 || ((d[0] >> 2) & 15) != 4) return false;
        int at = 1;
        if ((d[0] & 3) == 0 || (d[0] & 3) == 3) at += 4;                                   /* transport codes */
        if (at >= len) return false;
        at += 1 + d[at];                                                                    /* path */
        if (at + 4 > len) return false;
        *id = (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3];
        *kind = 'C';
        return true;
    }
    default: return false;
    }
}

static void fingerprint(const pkt_t *p)
{
    uint32_t id; char kind;
    if (!p->fei_ok || !sender(p, &id, &kind)) return;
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

static int s_sel;
static bool s_detail;
static tui_rect s_pk_rect;
static int s_pk_top;
static char s_bar_keys[8];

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

static void sniff_mark(tui_surface *sf, tui_rect a, int x, int y)
{
    const uint8_t lvl = ls_fresh_level(&s_new, 1500);
    put(sf, a, x, y,     " .-------.  ", s_running ? CYAN : FAINT);
    put(sf, a, x, y + 1, "( )|/|/|( ) ", lvl > 85 ? WHITE : s_running ? MAGENTA : FAINT);
    put(sf, a, x, y + 2, " '---+---'  ", s_running ? CYAN : FAINT);
    put(sf, a, x, y + 3, "   [=O=]    ", lvl > 0 ? YELLOW : FAINT);
}

static void header(tui_surface *sf, tui_rect a)
{
    if (s_alone) sniff_mark(sf, a, a.x + 1, a.y);
    else emblem(sf, a, a.x + 1, a.y);
    const int x = a.x + 16;
    char t[96];
    snprintf(t, sizeof(t), "%s  %s", s_alone ? "LORA SNIFF" : "HUNT", PLANS[s_plan].name);
    put(sf, a, x, a.y, t, WHITE);
    if (!have_lr() && s_nch) {
        const lr20xx_chip_chan_t *c = &s_ch[s_sx_ch < s_nch ? s_sx_ch : 0];
        snprintf(t, sizeof(t), "ch %d/%d  %.3f SF%u %gk", (s_sx_ch < s_nch ? s_sx_ch : 0) + 1, s_nch,
                 c->hz / 1e6, c->sf, c->bw_hz / 1000.0);
        put(sf, a, x, a.y + 1, t, DIMW);
    } else put(sf, a, x, a.y + 1, PLANS[s_plan].what, DIMW);
    if (s_running) {
        const unsigned secs = (unsigned)((esp_timer_get_time() - s_t0) / 1000000);
        if (s_sx) {
            ls_field_snapshot(&s_fs);
            snprintf(t, sizeof(t), "listening %us  %lu pkts  %lu bad", secs, (unsigned long)s_total, (unsigned long)s_fs.bad);
        } else snprintf(t, sizeof(t), "%d ch  sync %02X  %us  %lu pkts", s_nch, s_sync, secs, (unsigned long)s_total);
        put(sf, a, x, a.y + 2, t, GREEN);
    } else put(sf, a, x, a.y + 2, plan_ok(s_plan) ? "stopped: START listens to this plan" : "this plan needs the LR2021", YELLOW);
    int k = 0;
    if (s_save && s_csv) k = snprintf(t, sizeof(t), "SAVING %s  %lu", s_save_name, (unsigned long)s_saved);
    if (s_filter != F_ALL || s_floor > -140)
        k += snprintf(t + k, sizeof(t) - (size_t)k, "%sfilter %s%s", k ? "  " : "", FILTERS[s_filter], s_floor > -140 ? " above floor" : "");
    if (s_drop) k += snprintf(t + k, sizeof(t) - (size_t)k, "%s%lu dropped", k ? "  " : "", (unsigned long)s_drop);
    if (k) put(sf, a, x, a.y + 3, t, s_save ? RED : CYAN);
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
        const bool here = !have_lr() && i == s_sx_ch;
        char t[48];
        snprintf(t, sizeof(t), "%c%9.3f SF%-2u %5.1fk", here ? '>' : ' ', s_ch[i].hz / 1e6, s_ch[i].sf, s_ch[i].bw_hz / 1000.0);
        put(sf, in, cx, cy, t, here ? YELLOW : hot ? WHITE : c->n ? DIMW : FAINT);
        /* packets as a ladder: one rung per doubling */
        int lit = 0;
        for (uint32_t k = c->n; k && lit < 8; k /= 2) lit++;
        for (int k = 0; k < 8; k++)
            tui_put_char(sf, in, cx + 24 + k, cy, k < lit ? (hot && k == lit - 1 ? '#' : '=') : '.', k < lit ? rssi_ink(c->rssi) : FAINT);
        if (c->n && cw >= 46) {
            snprintf(t, sizeof(t), "%4lu %4.0f", (unsigned long)c->n, (double)c->rssi);
            put(sf, in, cx + 33, cy, t, hot ? rssi_ink(c->rssi) : DIMW);
        }
    }
}

static void packets(tui_surface *sf, tui_rect a)
{
    static int idx[SHOWN];
    const int n = visible(idx);
    char t[96], d[80];
    if (s_filter != F_ALL || s_floor > -140) snprintf(t, sizeof(t), "PACKETS  %d of %d shown", n, s_nshown);
    else snprintf(t, sizeof(t), "PACKETS");
    ls_panel_box(sf, a, t, TUI_YELLOW);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    s_pk_rect = in;
    if (!n) {
        put(sf, in, in.x + 1, in.y + 1, s_nshown ? "nothing passes the filter" : s_running ? (have_lr() ? "listening on every channel at once..." : "listening...")
                                                  : "PLAN picks the channels, START listens", FAINT);
        return;
    }
    if (s_sel >= n) s_sel = n - 1;
    if (s_sel < 0) s_sel = 0;
    if (s_sel < s_pk_top) s_pk_top = s_sel;
    if (s_sel >= s_pk_top + in.h) s_pk_top = s_sel - in.h + 1;
    if (s_pk_top > n - 1) s_pk_top = 0;
    const int64_t now = esp_timer_get_time();
    const bool wide = in.w >= 72;
    const int dx = wide ? 33 : 10;
    for (int r = 0; r < in.h && s_pk_top + r < n; r++) {
        const pkt_t *p = &s_shown[idx[s_pk_top + r]];
        const bool on = s_alone && s_pk_top + r == s_sel;
        const unsigned age = (unsigned)((now - p->us) / 1000000);
        if (!wide)
            snprintf(t, sizeof(t), "%3us %4.0f", age > 999 ? 999 : age, (double)p->rssi);
        else if (p->fei_ok)
            snprintf(t, sizeof(t), "%3us %8.3f %4.0f %+3.0f %+5.1fk", age > 999 ? 999 : age, p->hz / 1e6,
                     (double)p->rssi, (double)p->snr, p->fei / 1000.0);
        else
            snprintf(t, sizeof(t), "%3us %8.3f %4.0f %+3.0f       ", age > 999 ? 999 : age, p->hz / 1e6,
                     (double)p->rssi, (double)p->snr);
        const uint8_t ink = describe(p, d, sizeof(d));
        if (on) {
            char row[160];
            snprintf(row, sizeof(row), "%-*s%s", dx, t, d);
            for (int k = (int)strlen(row); k < in.w && k < (int)sizeof(row) - 1; k++) { row[k] = ' '; row[k + 1] = 0; }
            put(sf, in, in.x, in.y + r, row, ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)));
            continue;
        }
        put(sf, in, in.x, in.y + r, t, age < 3 ? WHITE : DIMW);
        put(sf, in, in.x + dx, in.y + r, d, ink);
    }
}

static void kv(tui_surface *sf, tui_rect in, int *y, const char *label, const char *value, uint8_t ink)
{
    if (*y >= in.y + in.h) return;
    put(sf, in, in.x, *y, label, FAINT);
    put(sf, in, in.x + 10, *y, value, ink);
    (*y)++;
}

static void fields(tui_surface *sf, tui_rect in, int *y, const pkt_t *p)
{
    const uint8_t *d = p->data;
    const int len = p->len;
    char t[96];
    switch (proto(p)) {
    case 'M': {
        const uint32_t to = le32(d);
        snprintf(t, sizeof(t), "!%08lx", (unsigned long)le32(d + 4)); kv(sf, in, y, "FROM", t, YELLOW);
        if (to == 0xFFFFFFFFu) snprintf(t, sizeof(t), "everyone (broadcast)");
        else snprintf(t, sizeof(t), "!%08lx", (unsigned long)to);
        kv(sf, in, y, "TO", t, YELLOW);
        snprintf(t, sizeof(t), "%08lx", (unsigned long)le32(d + 8)); kv(sf, in, y, "PACKET ID", t, DIMW);
        const uint8_t f = d[12];
        snprintf(t, sizeof(t), "%u left of %u%s%s", f & 7, (f >> 5) & 7, f & 8 ? ", wants ack" : "", f & 16 ? ", via MQTT" : "");
        kv(sf, in, y, "HOPS", t, WHITE);
        snprintf(t, sizeof(t), "hash %02X", d[13]); kv(sf, in, y, "CHANNEL", t, DIMW);
        if (len >= 16) { snprintf(t, sizeof(t), "next hop %02X, relay %02X", d[14], d[15]); kv(sf, in, y, "ROUTE", t, DIMW); }
        snprintf(t, sizeof(t), "%d bytes, encrypted", len - 16); kv(sf, in, y, "PAYLOAD", t, DIMW);
        break;
    }
    case 'L': {
        const int mt = d[0] >> 5;
        kv(sf, in, y, "TYPE", LW_TYPE[mt], GREEN);
        if (mt == 0 && len >= 23) {
            snprintf(t, sizeof(t), "%08lX%08lX", (unsigned long)le32(d + 5), (unsigned long)le32(d + 1)); kv(sf, in, y, "JOIN EUI", t, WHITE);
            snprintf(t, sizeof(t), "%08lX%08lX", (unsigned long)le32(d + 13), (unsigned long)le32(d + 9)); kv(sf, in, y, "DEV EUI", t, WHITE);
            snprintf(t, sizeof(t), "%04X", le16(d + 17)); kv(sf, in, y, "DEV NONCE", t, DIMW);
        } else if (mt >= 2 && mt <= 5 && len >= 8) {
            const int fopts = d[5] & 15;
            snprintf(t, sizeof(t), "%08lX", (unsigned long)le32(d + 1)); kv(sf, in, y, "DEV ADDR", t, WHITE);
            snprintf(t, sizeof(t), "%u", le16(d + 6)); kv(sf, in, y, "FRAME CNT", t, WHITE);
            snprintf(t, sizeof(t), "%s%s%s%d opts", d[5] & 0x80 ? "ADR " : "", d[5] & 0x20 ? "ACK " : "", d[5] & 0x10 ? "PENDING " : "", fopts);
            kv(sf, in, y, "CONTROL", t, DIMW);
            const int port_at = 8 + fopts;
            if (port_at < len - 4) {
                snprintf(t, sizeof(t), "%u, %d bytes encrypted", d[port_at], len - 4 - port_at - 1);
                kv(sf, in, y, "PORT", t, DIMW);
            }
            if (len >= 4) { snprintf(t, sizeof(t), "%08lX", (unsigned long)le32(d + len - 4)); kv(sf, in, y, "MIC", t, DIMW); }
        }
        break;
    }
    case 'C': {
        kv(sf, in, y, "TYPE", MC_TYPE[(d[0] >> 2) & 15], MAGENTA);
        kv(sf, in, y, "ROUTE", MC_ROUTE[d[0] & 3], DIMW);
        snprintf(t, sizeof(t), "%u", d[0] >> 6); kv(sf, in, y, "VERSION", t, DIMW);
        int at = 1;
        if ((d[0] & 3) == 0 || (d[0] & 3) == 3) {
            if (at + 4 <= len) { snprintf(t, sizeof(t), "%04X %04X", le16(d + at), le16(d + at + 2)); kv(sf, in, y, "TRANSPORT", t, DIMW); }
            at += 4;
        }
        if (at < len) {
            const int pl = d[at];
            int k = snprintf(t, sizeof(t), "%d hop%s", pl, pl == 1 ? "" : "s");
            for (int i = 0; i < pl && at + 1 + i < len && k + 4 < (int)sizeof(t); i++) k += snprintf(t + k, sizeof(t) - (size_t)k, " %02X", d[at + 1 + i]);
            kv(sf, in, y, "PATH", t, WHITE);
            at += 1 + pl;
        }
        if (((d[0] >> 2) & 15) == 4 && at + 8 <= len) {
            snprintf(t, sizeof(t), "%02X%02X%02X%02X%02X%02X%02X%02X...", d[at], d[at + 1], d[at + 2], d[at + 3], d[at + 4], d[at + 5], d[at + 6], d[at + 7]);
            kv(sf, in, y, "KEY", t, YELLOW);
        } else if (at + 2 <= len) {
            snprintf(t, sizeof(t), "to %02X from %02X", d[at], d[at + 1]);
            kv(sf, in, y, "HASHES", t, DIMW);
        }
        break;
    }
    default: break;
    }
}

static void hexdump(tui_surface *sf, tui_rect in, int y, const pkt_t *p)
{
    const int per = in.w >= 74 ? 16 : in.w >= 40 ? 8 : 4;
    char t[96];
    for (int off = 0; off < p->len && y < in.y + in.h; off += per, y++) {
        int k = snprintf(t, sizeof(t), "%04X ", off);
        for (int i = 0; i < per; i++)
            k += off + i < p->len ? snprintf(t + k, sizeof(t) - (size_t)k, " %02X", p->data[off + i]) : snprintf(t + k, sizeof(t) - (size_t)k, "   ");
        put(sf, in, in.x, y, t, CYAN);
        char asc[20];
        int j = 0;
        for (int i = 0; i < per && off + i < p->len; i++) {
            const uint8_t c = p->data[off + i];
            asc[j++] = c >= 32 && c < 127 ? (char)c : '.';
        }
        asc[j] = 0;
        put(sf, in, in.x + k + 2, y, asc, DIMW);
    }
}

static void detail(tui_surface *sf, tui_rect a)
{
    static int idx[SHOWN];
    const int n = visible(idx);
    if (!n) { s_detail = false; return; }
    if (s_sel >= n) s_sel = n - 1;
    if (s_sel < 0) s_sel = 0;
    const pkt_t *p = &s_shown[idx[s_sel]];
    char t[96];
    snprintf(t, sizeof(t), "PACKET %d of %d", s_sel + 1, n);
    ls_panel_box(sf, a, t, TUI_YELLOW);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    int y = in.y;
    const uint8_t ink = describe(p, t, sizeof(t));
    put(sf, in, in.x, y++, t, ink);
    y++;
    snprintf(t, sizeof(t), "%.4f SF%u %gk sync %02X", p->hz / 1e6, p->sf, p->bw_hz / 1000.0, p->sync);
    kv(sf, in, &y, "CHANNEL", t, WHITE);
    if (p->fei_ok) snprintf(t, sizeof(t), "%.0f dBm SNR %+.1f off %+.2fk", (double)p->rssi, (double)p->snr, p->fei / 1000.0);
    else snprintf(t, sizeof(t), "%.0f dBm  SNR %+.1f dB", (double)p->rssi, (double)p->snr);
    kv(sf, in, &y, "SIGNAL", t, rssi_ink(p->rssi));
    const unsigned age = (unsigned)((esp_timer_get_time() - p->us) / 1000000);
    snprintf(t, sizeof(t), "%u B  CRC %s  %us ago", p->len, p->crc ? "good" : "FAILED", age);
    kv(sf, in, &y, "PACKET", t, p->crc ? DIMW : RED);
    fields(sf, in, &y, p);
    y++;
    if (y < in.y + in.h) put(sf, in, in.x, y++, "PAYLOAD", FAINT);
    hexdump(sf, in, y, p);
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

static const ls_opt_ctx_t CTX_SNIFF;

static void bar(tui_surface *sf, tui_rect area, int bar_h)
{
    char saved[16];
    snprintf(saved, sizeof(saved), "%lu", (unsigned long)s_saved);
    const tui_rect r = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    if (s_alone && s_detail) {
        const ls_btn_t b[] = {
            { "BACK", "list", 'b', false, false, false },
            { "< NEWER", NULL, ',', false, s_sel <= 0, false },
            { "OLDER >", NULL, '.', false, false, false },
            { s_save ? "SAVING" : "SAVE", s_save ? saved : "off", 'w', s_save, false, false },
        };
        snprintf(s_bar_keys, sizeof(s_bar_keys), "b,.w");
        ls_btn_bar_raised(sf, r, b, 4, -1);
    } else if (s_alone) {
        const ls_btn_t b[] = {
            { s_running ? "STOP" : "START", have_lr() ? "all ch" : "1 ch", 's', s_running, !plan_ok(s_plan), false },
            { "PLAN", PLANS[s_plan].name, 'p', false, false, false },
            { "FILTER", FILTERS[s_filter], 'f', s_filter != F_ALL || s_floor > -140, false, false },
            { s_save ? "SAVING" : "SAVE", s_save ? saved : "off", 'w', s_save, false, false },
            ls_opt_button(&CTX_SNIFF),
        };
        snprintf(s_bar_keys, sizeof(s_bar_keys), "spfwo");
        ls_btn_bar_raised(sf, r, b, 5, -1);
    } else {
        const ls_btn_t b[] = {
            { s_running ? "STOP" : "START", NULL, 's', s_running, !plan_ok(s_plan), false },
            { "PLAN", PLANS[s_plan].name, 'p', false, false, false },
            { "CLEAR", NULL, 'c', false, !s_total, false },
            { "LABS", "all", 'm', false, false, false },
            { "< PLAN", NULL, ',', false, false, false },
        };
        snprintf(s_bar_keys, sizeof(s_bar_keys), "spcm,");
        ls_btn_bar_raised(sf, r, b, 5, -1);
    }
}

void labs_hunt_draw(tui_surface *sf, tui_rect area)
{
    pump();
    const int bar_h = ls_btn_raised_height(area, 5);
    const int head_h = 5;
    header(sf, tui_rect_make(area.x, area.y, area.w, head_h));
    const int body_y = area.y + head_h, body_h = area.h - head_h - bar_h - 2;
    if (s_alone && s_detail) {
        detail(sf, tui_rect_make(area.x, body_y, area.w, body_h));
        if (s_say[0]) ls_safe_line(sf, area, area.y + area.h - bar_h - 1, s_say, YELLOW);
        bar(sf, area, bar_h);
        return;
    }
    const int want = (s_nch ? s_nch : 4) + 2;
    const int ch_h = want > body_h / 2 ? body_h / 2 : want;
    channels(sf, tui_rect_make(area.x, body_y, area.w, ch_h));
    const int left = body_h - ch_h;
    int pk_h = left;
    if (left >= 26) pk_h = left * 2 / 5 < 8 ? 8 : left * 2 / 5;      /* tall: the rest is the skyline */
    packets(sf, tui_rect_make(area.x, body_y + ch_h, area.w, pk_h));
    int y = body_y + ch_h + pk_h, rest = left - pk_h;
    if (rest >= 20 && have_lr()) {
        int fh = s_nfp + 2 < 5 ? 5 : s_nfp + 2;
        if (fh > rest / 3) fh = rest / 3;
        fingerprints(sf, tui_rect_make(area.x, y, area.w, fh));
        y += fh; rest -= fh;
    }
    if (rest >= 12) skyline(sf, tui_rect_make(area.x, y, area.w, rest));
    if (s_say[0]) ls_safe_line(sf, area, area.y + area.h - bar_h - 1, s_say, YELLOW);
    bar(sf, area, bar_h);
}

static void set_plan(int p)
{
    pump();
    for (int k = 0; k < NPLANS && !plan_ok((p % NPLANS + NPLANS) % NPLANS); k++) p += p >= s_plan ? 1 : -1;
    s_plan = (p % NPLANS + NPLANS) % NPLANS;
    const bool was = s_running;
    if (was) stop_scan();
    plan_fill(s_plan);
    if (s_sx_ch >= s_nch) s_sx_ch = 0;
    memset(s_stat, 0, sizeof(s_stat));
    if (was) start_scan();
    else snprintf(s_say, sizeof(s_say), "%s: %s", PLANS[s_plan].name, PLANS[s_plan].what);
    cfg_save();
}

static void next_plan(int by) { set_plan(s_plan + by); }

static void set_channel(int c)
{
    if (!s_nch) plan_fill(s_plan);
    if (!s_nch) return;
    s_sx_ch = (c % s_nch + s_nch) % s_nch;
    if (s_sx && sx_tune())
        snprintf(s_say, sizeof(s_say), "Listening on %.3f, channel %d of %d", s_ch[s_sx_ch].hz / 1e6, s_sx_ch + 1, s_nch);
    cfg_save();
}

static void clear(void)
{
    memset(s_stat, 0, sizeof(s_stat)); memset(s_hist, 0, sizeof(s_hist));
    s_nshown = s_head = 0; s_total = 0; s_nfp = 0; s_sel = 0; s_pk_top = 0; s_detail = false; s_drop = 0;
}

static void move_sel(int by)
{
    static int idx[SHOWN];
    const int n = visible(idx);
    s_sel += by;
    if (s_sel >= n) s_sel = n ? n - 1 : 0;
    if (s_sel < 0) s_sel = 0;
}

bool labs_hunt_key(ls_tk_t k, char ch)
{
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (s_alone && s_detail) {
        if (k == LS_TK_ESC || k == LS_TK_BACKSPACE || (k == LS_TK_CHAR && ch == 'b')) { s_detail = false; return true; }
        if (k == LS_TK_UP || k == LS_TK_LEFT || (k == LS_TK_CHAR && (ch == ',' || ch == '<'))) { move_sel(-1); return true; }
        if (k == LS_TK_DOWN || k == LS_TK_RIGHT || (k == LS_TK_CHAR && (ch == '.' || ch == '>'))) { move_sel(1); return true; }
        if (k == LS_TK_ENTER) return true;
    }
    if (s_alone) {
        if (k == LS_TK_UP) { move_sel(-1); return true; }
        if (k == LS_TK_DOWN) { move_sel(1); return true; }
        if (k == LS_TK_ENTER) { static int idx[SHOWN]; if (visible(idx)) s_detail = true; return true; }
        if (!have_lr() && (k == LS_TK_RIGHT || k == LS_TK_LEFT)) { set_channel(s_sx_ch + (k == LS_TK_RIGHT ? 1 : -1)); return true; }
    }
    if (k == LS_TK_RIGHT) { next_plan(1); return true; }
    if (k == LS_TK_LEFT) { next_plan(-1); return true; }
    if (k != LS_TK_CHAR) return false;
    switch (ch) {
    case 's': if (s_running) { stop_scan(); s_say[0] = 0; } else start_scan(); return true;
    case 'p': next_plan(1); return true;
    case '.': case '>': if (s_alone && !have_lr()) set_channel(s_sx_ch + 1); else next_plan(1); return true;
    case ',': case '<': if (s_alone && !have_lr()) set_channel(s_sx_ch - 1); else next_plan(-1); return true;
    case 'c': clear(); return true;
    case 'f': s_filter = (s_filter + 1) % F_N; s_sel = 0; s_pk_top = 0; cfg_save(); return true;
    case 'w': set_save(!s_save); if (!s_save && !s_say[0]) say("SAVE is off"); return true;
    default: return false;
    }
}

char labs_hunt_touch(int col, int row)
{
    const int b = ls_btn_hit(col, row);
    if (b >= 0 && b < (int)strlen(s_bar_keys)) return s_bar_keys[b];
    if (s_alone && !s_detail && tui_rect_contains(s_pk_rect, col, row)) {
        static int idx[SHOWN];
        const int n = visible(idx), i = s_pk_top + row - s_pk_rect.y;
        if (i >= 0 && i < n) { s_sel = i; s_detail = true; }
    }
    return 0;
}

void labs_hunt_enter(void) { s_say[0] = 0; s_detail = false; plan_fill(s_plan); if (!plan_ok(s_plan)) say("That plan needs the LR2021 radio"); }
void labs_hunt_leave(void) { stop_scan(); save_close(); }
/* One line for the LABS page: what HUNT has found, or what it would do. */
void labs_hunt_summary(char *out, size_t n)
{
    if (!s_total) { snprintf(out, n, "%s%s", s_running ? "Listening: " : "Plan ", PLANS[s_plan].name); return; }
    snprintf(out, n, "%lu packet%s, %d sender%s", (unsigned long)s_total, s_total == 1 ? "" : "s",
             s_nfp, s_nfp == 1 ? "" : "s");
}

static int o_plan(const ls_opt_t *o) { (void)o; return s_plan; }
static void o_plan_set(const ls_opt_t *o, int v) { (void)o; set_plan(v); }
static double o_ch(const ls_opt_t *o) { (void)o; return s_sx_ch + 1; }
static void o_ch_set(const ls_opt_t *o, double v) { (void)o; set_channel((int)v - 1); }
static void o_ch_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (!s_nch) plan_fill(s_plan);
    const int c = s_sx_ch < s_nch ? s_sx_ch : 0;
    snprintf(out, n, "%d  %.3f SF%u", c + 1, s_nch ? s_ch[c].hz / 1e6 : 0.0, s_nch ? s_ch[c].sf : 0);
}
static const char *o_ch_why(const ls_opt_t *o) { (void)o; return have_lr() ? "the LR2021 hears every channel of the plan" : NULL; }
static int o_filter(const ls_opt_t *o) { (void)o; return s_filter; }
static void o_filter_set(const ls_opt_t *o, int v) { (void)o; s_filter = (v % F_N + F_N) % F_N; s_sel = 0; s_pk_top = 0; cfg_save(); }
static double o_floor(const ls_opt_t *o) { (void)o; return s_floor; }
static void o_floor_set(const ls_opt_t *o, double v) { (void)o; s_floor = (int)v; s_sel = 0; cfg_save(); }
static void o_floor_show(const ls_opt_t *o, char *out, size_t n) { (void)o; if (s_floor <= -140) snprintf(out, n, "off"); else snprintf(out, n, "%d dBm", s_floor); }
static int o_save(const ls_opt_t *o) { (void)o; return s_save; }
static void o_save_set(const ls_opt_t *o, int v) { (void)o; set_save(v != 0); }
static void o_clear(const ls_opt_t *o) { (void)o; clear(); }
static void o_clear_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d packets", s_nshown); }

static const ls_opt_t OPT_SNIFF[] = {
    { .label = "PLAN", .kind = LS_OPT_CYCLE, .names = PLAN_NAMES, .n = NPLANS, .get = o_plan, .set = o_plan_set, .step = 1 },
    { .label = "CHANNEL", .kind = LS_OPT_LEVEL, .num = o_ch, .set_num = o_ch_set, .lo = 1, .hi = MAXCH, .step = 1,
      .unit = "channel of the plan", .show = o_ch_show, .why_not = o_ch_why },
    { .label = "FILTER", .kind = LS_OPT_CYCLE, .names = FILTERS, .n = F_N, .get = o_filter, .set = o_filter_set, .step = 1 },
    { .label = "SIGNAL FLOOR", .kind = LS_OPT_LEVEL, .num = o_floor, .set_num = o_floor_set, .lo = -140, .hi = -40, .step = 5,
      .unit = "dBm, -140 is off", .show = o_floor_show },
    { .label = "SAVE TO CARD", .kind = LS_OPT_TOGGLE, .get = o_save, .set = o_save_set },
    { .label = "CLEAR LIST", .kind = LS_OPT_ACTION, .act = o_clear, .show = o_clear_show },
};
static const ls_opt_ctx_t CTX_SNIFF = { .name = "LORA SNIFF", .job = -1, .radio = LS_RSEL_LORA, LS_OPT_ROWS(OPT_SNIFF) };

static void sniff_draw(tui_surface *sf, tui_rect a)
{
    if (a.h < 14 || a.w < 24) {
        ls_panel_box(sf, a, NULL, TUI_MAGENTA);
        tui_put_str(sf, a, a.x + 1, a.y + 1, "Enlarge the pane", LS_ATTR_DIM);
        return;
    }
    labs_hunt_draw(sf, a);
}

static void sniff_enter(void)
{
    s_alone = true;
    cfg_load();
    labs_hunt_enter();
    if (s_sx_ch >= s_nch) s_sx_ch = 0;
    s_sel = 0; s_pk_top = 0;
    if (plan_ok(s_plan)) start_scan();
}
static void sniff_leave(void) { labs_hunt_leave(); s_alone = false; s_detail = false; }
static bool sniff_key(ls_tk_t k, char ch)
{
    if (!s_detail && k == LS_TK_CHAR && ls_opt_key(&CTX_SNIFF, ch)) return true;
    return labs_hunt_key(k, ch);
}
static bool sniff_touch(int col, int row)
{
    const char c = labs_hunt_touch(col, row);
    if (c == 'o') ls_opt_open(&CTX_SNIFF);
    else if (c) labs_hunt_key(LS_TK_CHAR, c);
    return true;
}

const ls_tui_screen_t ls_scr_lorasniff = {
    .name = "LORA SNIFF", .hint = "S start  P plan  F filter  W save  O options  Enter detail",
    .enter = sniff_enter, .leave = sniff_leave, .draw = sniff_draw, .key = sniff_key, .touch = sniff_touch,
};
