/* LORA SNIFF, and LORA LABS > HUNT: every LoRa packet on up to 32 channels at
   once.

   The LR2021 runs a channel-activity scan on its own (lr2021_coproc.inc):
   it hops a list of channels, each with its own frequency, spreading factor
   and bandwidth, listens for a preamble on each, and receives whatever it
   finds, telling the host which channel it came in on. A pass over 32
   channels takes about 40 ms. A PLAN names the channels (LoRaWAN,
   Meshtastic, MeshCore, the band, this board's own mesh settings). An SX1262
   steps through them one by one instead (ls_lora_hop.h), staying where it
   hears a preamble, or sits on the one channel picked with CHANNEL.

   CHANNELS is how busy each one is and has been. SENDERS is who was heard:
   the louder, the nearer the middle, with a line between those who talk,
   and each one's crystal. PACKETS is every packet, one of them taken apart.
   What is learnt from a packet is ls_lora_watch's. Payloads are encrypted;
   the headers, and MeshCore's adverts, are not.

   The scan runs on its own task with the mesh paused, and stops with the
   app. Nothing drawn here moves unless a packet was heard. */

#include "../../ls_tui_screen.h"
#include "labs_modes.h"

#include <errno.h>
#include <stdarg.h>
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
#include "../../ls_drag_scroll.h"
#include "../../ls_braille.h"
#include "../../ls_field.h"
#include "../../ls_fieldkit.h"
#include "../../ls_lora_watch.h"
#include "../../ls_map_ink.h"
#include "../../ls_motion.h"
#include "../../ls_options.h"
#include "../../ls_rfmap.h"
#include "ls_lora.h"
#include "ls_gps.h"
#ifdef ESP_PLATFORM
#include "ls_lora_lr20xx.h"
#include "ls_lora_hop.h"
extern bool ls_mesh_radio_hold(bool on);
#else
#include "labs_sim_radio.h"
#endif

#define WHITE   FK_B(TUI_WHITE)
#define CYAN    FK_B(TUI_CYAN)
#define MAGENTA FK_B(TUI_MAGENTA)
#define YELLOW  FK_B(TUI_YELLOW)
#define GREEN   FK_B(TUI_GREEN)
#define RED     FK_B(TUI_RED)
#define DIMW    FK_A(TUI_WHITE)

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

#define SY_MESHTASTIC LS_LW_SYNC_MESHTASTIC
#define SY_LORAWAN LS_LW_SYNC_LORAWAN
#define SY_PRIVATE LS_LW_SYNC_PRIVATE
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

static bool have_lr(void)
{
#ifndef ESP_PLATFORM
    if (labs_sim_radio()) return true;
#endif
    return ls_lora_chip() == LS_LORA_CHIP_LR20XX;
}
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

typedef ls_lw_packet_t pkt_t;
EXT_RAM_BSS_ATTR static pkt_t s_ring[RING];
static volatile uint32_t s_w, s_r;            /* producer: the scan task; consumer: the screen */
static volatile uint32_t s_drop;
static volatile bool s_stop, s_running;
static volatile int s_err;
static int64_t s_t0;
static bool s_sx, s_alone;
/* The start asked for a radio and none has answered. */
static bool no_lora(void) { return s_sx && !ls_lora_present() && ls_lora_fitted() == LS_LORA_CHIP_NONE && esp_timer_get_time() - s_t0 > 1500000; }
EXT_RAM_BSS_ATTR static ls_lw_watch_t s_who;        /* who was heard, and what they said to whom */
static int s_sx_ch = -1;                /* the SX1262's one channel; -1 steps through them all */
static volatile uint8_t s_sx_ch_now;
EXT_RAM_BSS_ATTR static ls_field_state_t s_fs;

static pkt_t *slot_free(void)
{
    if (s_w - s_r >= RING) { s_drop++; return NULL; }
    return &s_ring[s_w % RING];
}

#ifdef ESP_PLATFORM
static lr20xx_chip_scan_stats_t s_scan_st;
static bool sink(void *ctx, const lr20xx_chip_packet_t *p)
{
    (void)ctx;
    if (!p) return !s_stop;
    pkt_t *d = slot_free();
    if (d) {
        d->us = esp_timer_get_time();
        d->ch = p->channel; d->len = p->len; d->crc = p->crc_ok; d->no_crc = p->no_crc;
        d->rssi = p->rssi_dbm; d->snr = p->snr_db; d->fei = p->fei_hz; d->fei_ok = !p->no_fei;
        memcpy(d->data, p->data, p->len < sizeof(d->data) ? p->len : sizeof(d->data));
        __atomic_store_n(&s_w, s_w + 1, __ATOMIC_RELEASE);
    }
    return !s_stop;
}

static void scan_task(void *arg)
{
    (void)arg;
    bool held = false;
    for (int i = 0; i < 300 && !s_stop && !(held = ls_mesh_radio_hold(true)); i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (!held) { ls_mesh_radio_hold(false); s_err = s_stop ? 0 : -2; s_running = false; vTaskDelete(NULL); return; }
    const lr20xx_chip_scan_cfg_t cfg = { .chans = s_ch, .n = (uint8_t)s_nch, .sync_word = s_sync,
                                         .cad_symbols = 1, .cad_flags = 0x10, .poll_ms = 5 };
    const esp_err_t e = ls_lora_multi_scan(&cfg, sink, NULL, &s_scan_st);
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
    d->ch = s_sx_ch_now; d->len = (uint8_t)(len > PKT_MAX ? PKT_MAX : len);
    d->no_crc = ls_lora_rx_no_crc(); d->crc = !d->no_crc;
    d->rssi = rssi; d->snr = snr; d->fei = 0; d->fei_ok = false;
    memcpy(d->data, data, d->len);
    __atomic_store_n(&s_w, s_w + 1, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------ what was heard */

typedef struct { uint32_t n, bad, air_ms; float rssi, snr; int64_t last_us; } chstat_t;
EXT_RAM_BSS_ATTR static chstat_t s_stat[MAXCH];
/* SKYLINE: packets a channel in 15 s steps, the newest step at the front. */
#define DEPTH 16
#define STEP_US 15000000LL
EXT_RAM_BSS_ATTR static uint16_t s_hist[DEPTH][MAXCH];
static int64_t s_step_us;
static void air_age(int64_t now);
static void hist_age(int64_t now)
{
    if (!s_step_us) { s_step_us = now; return; }
    while (now - s_step_us >= STEP_US) {
        memmove(&s_hist[1], &s_hist[0], sizeof(s_hist[0]) * (DEPTH - 1));
        memset(&s_hist[0], 0, sizeof(s_hist[0]));
        s_step_us += STEP_US;
    }
}
/* The air: milliseconds of packets in each five seconds, on any channel. */
#define AIRS 240
#define AIR_US 5000000LL
EXT_RAM_BSS_ATTR static uint16_t s_air[AIRS];
static int s_nair, s_air_at;
static int64_t s_air_us;
EXT_RAM_BSS_ATTR static pkt_t s_shown[SHOWN];
static int s_nshown, s_head;
static uint32_t s_total;
static ls_fresh_t s_new;
static char s_say[96];
static int64_t s_say_us;

static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }
static void say(const char *f, ...)
{
    va_list v;
    va_start(v, f);
    vsnprintf(s_say, sizeof(s_say), f, v);
    va_end(v);
    s_say_us = esp_timer_get_time();
}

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

static int s_page;
static void cfg_save(void)
{
    if (!s_alone || !dirs()) return;
    FILE *f = fopen(SNIFF_CFG, "w");
    if (!f) return;
    fprintf(f, "plan=%d\nch=%d\nfilter=%d\nfloor=%d\nsave=%d\npage=%d\n", s_plan, s_sx_ch, s_filter, s_floor, s_save ? 1 : 0, s_page);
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
        else if (sscanf(line, "ch=%d", &v) == 1 && v >= -1 && v < MAXCH) s_sx_ch = v;
        else if (sscanf(line, "filter=%d", &v) == 1 && v >= 0 && v < F_N) s_filter = v;
        else if (sscanf(line, "floor=%d", &v) == 1 && v >= -140 && v <= -40) s_floor = v;
        else if (sscanf(line, "save=%d", &v) == 1) s_save = v != 0;
        else if (sscanf(line, "page=%d", &v) == 1 && v >= 0 && v < 3) s_page = v;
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
    if (on) say("Saving to %s", s_save_name);
    cfg_save();
}

/* The kinds as the saved file's proto column has always written them. */
static char proto(const pkt_t *p) { return "XMLC?"[ls_lw_kind(p)]; }

static void save_pkt(const pkt_t *p)
{
    if (!s_csv || !s_pcap) return;
    const int64_t now = esp_timer_get_time();
    const time_t wall = time(NULL);
    const double at = (wall > 1600000000 ? (double)wall : 0) - (now - p->us) / 1e6;
    char summary[80], stamp[24] = "";
    ls_lw_line(p, summary, sizeof(summary));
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
    if (s_sx_ch >= s_nch || s_sx_ch < 0) s_sx_ch = 0;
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

/* An SX1262 can go through the whole plan; without a radio there is nothing to go through. */
static bool all_in_turn(void) { return ls_lora_fitted() == LS_LORA_CHIP_SX126X; }

static void start_scan(void)
{
    if (!plan_ok(s_plan)) { say("That plan needs the LR2021 radio"); return; }
    stop_scan();
    if (s_running) { say("The radio is still letting go of the last scan"); return; }   /* its task still reads the plan */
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
    if (!have_lr() && (s_sx_ch >= 0 || !all_in_turn())) {
        if (sx_start())
            say("Listening on channel %d of %d", s_sx_ch + 1, s_nch);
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
    s_running = labs_sim_radio() || all_in_turn();
#endif
    say(have_lr() ? "Hunting %d channel%s, %s" : "Hunting %d channel%s in turn, %s", s_nch, s_nch == 1 ? "" : "s", PLANS[s_plan].name);
    if (s_save && !s_csv) set_save(true);
}

static void air_age(int64_t now)
{
    if (!s_air_us) { s_air_us = now; s_nair = 1; return; }
    while (now - s_air_us >= AIR_US) {
        s_air_us += AIR_US;
        s_air_at = (s_air_at + 1) % AIRS;
        s_air[s_air_at] = 0;
        if (s_nair < AIRS) s_nair++;
    }
}

static void pump(void)
{
    static bool was;
#ifndef ESP_PLATFORM
    for (pkt_t *d; s_running && labs_sim_packet(s_ch, s_nch, s_sync, s_sx ? s_sx_ch : -1, &s_ring[s_w % RING]);) { d = slot_free(); if (!d) break; s_w = s_w + 1; }
#endif
    while (s_r != __atomic_load_n(&s_w, __ATOMIC_ACQUIRE)) {
        pkt_t *p = &s_ring[s_r % RING];
        if (p->ch < s_nch) { p->hz = s_ch[p->ch].hz; p->bw_hz = s_ch[p->ch].bw_hz; p->sf = s_ch[p->ch].sf; }
        else { p->hz = 0; p->bw_hz = 0; p->sf = 0; }
        p->sync = s_sync;
        if (p->ch < MAXCH) {
            chstat_t *c = &s_stat[p->ch];
            c->n++;
            if (!p->crc && !p->no_crc) c->bad++;
            c->rssi = p->rssi; c->snr = p->snr; c->last_us = p->us;
            c->air_ms += ls_lw_packet_air_us(p) / 1000;
            hist_age(p->us);
            if (s_hist[0][p->ch] < 0xFFFF) s_hist[0][p->ch]++;
        }
        s_shown[s_head] = *p;
        s_head = (s_head + 1) % SHOWN;
        if (s_nshown < SHOWN) s_nshown++;
        s_total++;
        ls_lw_feed(&s_who, p);
        air_age(p->us);
        s_air[s_air_at] = (uint16_t)(s_air[s_air_at] + ls_lw_packet_air_us(p) / 1000);
        if (s_save) save_pkt(p);
        ls_fresh_bump(&s_new);
        s_r++;
    }
    if (was && !s_running && s_err)
        say(s_err == -2 ? "The mesh would not give up the radio" : "The scan stopped: error %d", s_err);
    was = s_running;
    if (s_running) { const int64_t now = esp_timer_get_time(); hist_age(now); air_age(now); }
}

/* ------------------------------------------------------------ the page */

enum { PG_CHAN, PG_WHO, PG_PACK, PG_N };
static const fk_tab_t TAB[PG_N] = {
    { "CHANNELS", "=.:=|", TUI_MAGENTA }, { "SENDERS", "o-(@)", TUI_GREEN }, { "PACKETS", "[1A2B]", TUI_YELLOW },
};
static tui_rect s_tab[PG_N], s_chans, s_nodes, s_rows;
static int s_chan_cols, s_node_top, s_node_fit, s_node_rows;
static int s_nord, s_order[LS_LW_NODES], s_row_back[48], s_nrow, s_row_top;
static ls_slide_pick_t s_node_drag, s_row_drag;
static bool s_mark;                     /* the packet held was only slid to: a narrow page keeps its list */
static uint32_t s_pick;                 /* the sender chosen; with its kind, 0 for none */
static uint8_t s_pick_kind;
static bool s_only, s_held;             /* PACKETS: that sender's alone; one packet stays put */
EXT_RAM_BSS_ATTR static pkt_t s_pkt;

static const uint8_t KIND_HUE[LS_LW_KINDS] = { TUI_RED, TUI_YELLOW, TUI_GREEN, TUI_MAGENTA, TUI_CYAN };
static uint8_t kind_ink(int k) { return FK_B(KIND_HUE[k]); }
static int level_step(float dbm) { const int s = (int)((dbm + 130) / 15); return s < 0 ? 0 : s > 4 ? 4 : s; }
static uint8_t level_ink(float dbm) { return FK_A(ls_rfmap_hue(level_step(dbm))); }
static void ago(int64_t us, char *out, size_t n) { const uint32_t s = (uint32_t)((esp_timer_get_time() - us) / 1000000); if (s < 3) snprintf(out, n, "now"); else fk_span(s, out, n); }
/* How long the receiver has been at it, and the share of that a channel used. */
static float used(const chstat_t *c) { const float ms = (float)(esp_timer_get_time() - s_t0) / 1000; return ms > 1000 ? 100 * c->air_ms / ms : 0; }

static void head(tui_surface *sf, tui_rect a)
{
    char t[72];
    const uint8_t lvl = ls_fresh_level(&s_new, 1200);
    int x = a.x + 1;
    x += fk_put(sf, a, x, a.y, s_running ? YELLOW : LS_ATTR_DIM, "%s", PLANS[s_plan].name) + 2;
    if (!s_running) x += fk_put(sf, a, x, a.y, LS_ATTR_DIM, "%s", plan_ok(s_plan) ? "stopped" : "needs the LR2021");
    else if (no_lora()) x += fk_put(sf, a, x, a.y, RED, "no radio");
    else if (s_sx && s_sx_ch < s_chans.h * s_chan_cols) x += fk_put(sf, a, x, a.y, LS_ATTR_DIM, "one channel");
    else if (s_sx) x += fk_put(sf, a, x, a.y, LS_ATTR_DIM, a.w >= 50 ? "one channel, %.3f" : "%.3f", s_ch[s_sx_ch].hz / 1e6);
    else x += fk_put(sf, a, x, a.y, LS_ATTR_DIM, a.w < 50 ? "%d ch" : have_lr() ? "%d channels at once" : "%d channels in turn", s_nch);
    put(sf, a, x + 1, a.y, lvl > 170 ? "(((" : lvl > 85 ? "((" : lvl ? "(" : "", GREEN);
    if (s_save && s_csv) { snprintf(t, sizeof(t), "saving %lu", (unsigned long)s_saved); fk_right(sf, a, a.x + a.w - 1, a.y, RED, t); return; }
    snprintf(t, sizeof(t), "%lu packet%s", (unsigned long)s_total, s_total == 1 ? "" : "s");
    fk_right(sf, a, a.x + a.w - 1, a.y, CYAN, t);
}

/* Each channel of the plan: its last four minutes a mark a quarter minute,
   what it carried, how loudly, and the share of the time it was in use. */
static void channels(tui_surface *sf, tui_rect a)
{
    if (!s_nch) plan_fill(s_plan);
    char t[64], span[16];
    const int64_t now = esp_timer_get_time();
    if (s_running) snprintf(t, sizeof(t), a.w >= 40 ? " %d CHANNELS, HEARD FOR %s " : " %d CHANNELS ", s_nch, fk_span((uint32_t)((now - s_t0) / 1000000), span, sizeof(span)));
    else snprintf(t, sizeof(t), " %d CHANNELS ", s_nch);
    const tui_rect in = fk_glass(sf, a, t);
    s_chan_cols = in.w >= 84 ? 2 : 1;
    s_chans = in;
    const int cw = in.w / s_chan_cols;
    for (int i = 0; i < s_nch && i < in.h * s_chan_cols; i++) {
        const tui_rect r = tui_rect_make(in.x + i / in.h * cw, in.y + i % in.h, cw - (s_chan_cols > 1), 1);
        const chstat_t *c = &s_stat[i];
        const bool hot = c->last_us && now - c->last_us < 3000000, here = s_sx && i == s_sx_ch;
        int x = r.x + fk_put(sf, r, r.x, r.y, here ? YELLOW : hot ? WHITE : c->n ? DIMW : LS_ATTR_DIM, r.w >= 46 ? "%8.3f SF%-2u %5.1fk" : "%8.3f SF%-2u", s_ch[i].hz / 1e6, s_ch[i].sf, s_ch[i].bw_hz / 1000.0) + 1;
        const int hist = r.w - (x - r.x) - (r.w >= 46 ? 16 : 10) < DEPTH ? r.w - (x - r.x) - (r.w >= 46 ? 16 : 10) : DEPTH;
        for (int k = 0; k < hist; k++) {
            const int v = s_hist[hist - 1 - k][i];
            const bool known = s_running && s_step_us && (int64_t)(hist - 1 - k) * STEP_US < now - s_t0;
            tui_put_char(sf, r, x + k, r.y, !known && !v ? ' ' : v ? ls_rfmap_glyph(v > 8 ? 4 : v > 4 ? 3 : v > 2 ? 2 : 1) : '.', v ? level_ink(c->rssi) : LS_ATTR_FAINT);
        }
        if (!c->n) { fk_right(sf, r, r.x + r.w, r.y, LS_ATTR_FAINT, here && !no_lora() ? "listening" : "-"); continue; }
        snprintf(t, sizeof(t), "%.0f", (double)c->rssi);
        fk_right(sf, r, r.x + r.w, r.y, level_ink(c->rssi), t);
        snprintf(t, sizeof(t), "%lu", (unsigned long)c->n);
        fk_right(sf, r, r.x + r.w - 5, r.y, WHITE, t);
        if (r.w >= 46) { const float u = used(c); snprintf(t, sizeof(t), u < 10 ? "%.1f%%" : "%.0f%%", (double)u); fk_right(sf, r, r.x + r.w - 10, r.y, u >= 10 ? RED : u >= 1 ? YELLOW : LS_ATTR_DIM, t); }
    }
}

static bool air_get(void *p, int i, float *v)
{
    const int n = *(const int *)p, k = n - 1 - i;                  /* steps back, 0 the one filling */
    if (k >= s_nair) return false;
    *v = s_air[(s_air_at + AIRS - k) % AIRS] / 50.0f;             /* ms in 5 s, as a percent */
    return *v > 0;
}
static void air(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    const tui_rect in = fk_glass(sf, a, a.w >= 34 ? " HOW MUCH OF THE AIR IS IN USE " : " AIR IN USE ");
    if (in.h < 2) return;
    int n = in.w * 2 > AIRS ? AIRS : in.w * 2;
    float top = 2, v, sum = 0;
    for (int i = 0; i < n; i++) if (air_get(&n, i, &v)) { sum += v; if (v > top) top = v; }
    ls_ink_keep(in);
    fk_hills(sf, tui_rect_make(in.x, in.y, in.w, in.h - 1), air_get, &n, n, 0, top, 0);
    snprintf(t, sizeof(t), "%.0f%%", (double)top);
    if (sum > 0) fk_right(sf, in, in.x + in.w, in.y, LS_ATTR_DIM, t);
    const int have = s_nair < n ? s_nair : n;
    fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, in.w >= 40 ? "%.1f%% over the last %s" : "%.1f%%, %s", have ? (double)(sum / have) : 0.0, fk_span((uint32_t)have * 5, g, sizeof(g)));
    if (in.w >= 50) { snprintf(t, sizeof(t), "%.1f s in all", s_who.air_us / 1e6); fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t); }
}

/* The plan on its band: every channel where it lies and as wide as it is,
   as tall as the air it used. */
static void band(tui_surface *sf, tui_rect a)
{
    char t[64];
    const tui_rect in = fk_glass(sf, a, a.w >= 34 ? " WHERE THEY LIE, AND THE AIR EACH USED " : " THE BAND ");
    if (in.h < 4 || !s_nch) return;
    double lo = 1e12, hi = 0;
    uint32_t most = 1;
    for (int i = 0; i < s_nch; i++) {
        if (s_ch[i].hz - s_ch[i].bw_hz / 2.0 < lo) lo = s_ch[i].hz - s_ch[i].bw_hz / 2.0;
        if (s_ch[i].hz + s_ch[i].bw_hz / 2.0 > hi) hi = s_ch[i].hz + s_ch[i].bw_hz / 2.0;
        if (s_stat[i].air_ms > most) most = s_stat[i].air_ms;
    }
    if (hi - lo < 1e6) { const double m = (hi + lo) / 2; lo = m - 5e5; hi = m + 5e5; }
    const int rows = in.h - 2;
    ls_ink_keep(in);
    tui_hline(sf, in, in.x, in.y + rows, in.w, '-', LS_ATTR_DIM);
    for (int i = 0; i < s_nch; i++) {
        const int x0 = in.x + (int)((s_ch[i].hz - s_ch[i].bw_hz / 2.0 - lo) / (hi - lo) * (in.w - 1)), x1 = in.x + (int)((s_ch[i].hz + s_ch[i].bw_hz / 2.0 - lo) / (hi - lo) * (in.w - 1));
        const int up = s_stat[i].n ? 1 + (int)((uint64_t)s_stat[i].air_ms * (uint32_t)(rows * 4 - 1) / most) : 0;
        for (int x = x0; x <= x1; x++) {
            tui_put_char(sf, in, x, in.y + rows, '=', s_stat[i].n ? WHITE : MAGENTA);
            for (int r = 0; r < rows; r++) {
                const int k = up - (rows - 1 - r) * 4;
                if (k > 0) ls_braille_put(sf, in, x, in.y + r, (int16_t)(0x2800 | ls_braille_column(k > 4 ? 4u : (unsigned)k, 0) | ls_braille_column(k > 4 ? 4u : (unsigned)k, 1)), level_ink(s_stat[i].rssi));
            }
        }
    }
    /* each bar's spreading factor on top of it, where it does not land on another's */
    int8_t row[MAXCH], from[MAXCH];
    int nl = 0;
    for (int i = 0; i < s_nch && s_nch <= 8 && in.w >= 40; i++) {
        if (!s_stat[i].n) continue;
        const int up = 1 + (int)((uint64_t)s_stat[i].air_ms * (uint32_t)(rows * 4 - 1) / most), w = snprintf(t, sizeof(t), "SF%u", s_ch[i].sf);
        int x = (int)((s_ch[i].hz - lo) / (hi - lo) * (in.w - 1)) - 1, y = rows - 1 - (up + 3) / 4;
        x = x < 0 ? 0 : x > in.w - w ? in.w - w : x;
        if (y < 0) y = 0;
        bool clear = true;
        for (int k = 0; k < nl; k++) if (row[k] == y && x < from[k] + 5 && from[k] < x + 5) clear = false;
        if (!clear) continue;
        put(sf, in, in.x + x, in.y + y, t, DIMW);
        row[nl] = (int8_t)y; from[nl++] = (int8_t)x;
    }
    fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%.1f", lo / 1e6);
    snprintf(t, sizeof(t), "%.1f MHz", hi / 1e6);
    fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
}

/* ---- SENDERS -------------------------------------------------------------- */

static void sort_nodes(void)
{
    s_nord = s_who.nnode;
    for (int i = 0; i < s_nord; i++) s_order[i] = i;
    for (int i = 1; i < s_nord; i++)
        for (int j = i; j > 0 && s_who.node[s_order[j]].n > s_who.node[s_order[j - 1]].n; j--) { const int t = s_order[j]; s_order[j] = s_order[j - 1]; s_order[j - 1] = t; }
}
static int picked(void)
{
    for (int i = 0; i < s_who.nnode; i++) if (s_pick_kind && s_who.node[i].kind == s_pick_kind && s_who.node[i].id == s_pick) return i;
    if (s_pick_kind == LS_LW_MESHCORE)                             /* its advert came since: the whole key */
        for (int i = 0; i < s_who.nnode; i++) if (s_who.node[i].kind == s_pick_kind && s_who.node[i].id >> 24 == s_pick >> 24) return i;
    sort_nodes();
    return s_nord ? s_order[0] : -1;
}
static void pick(int i) { if (i >= 0 && i < s_who.nnode) { s_pick = s_who.node[i].id; s_pick_kind = s_who.node[i].kind; } }

/* You in the middle, each sender as far out as it was faint; the ones only
   heard through others stand outside. Lines and sparks are packets. */
static void around(tui_surface *sf, tui_rect a)
{
    EXT_RAM_BSS_ATTR static fk_spot_t at[LS_LW_NODES + 1];
    EXT_RAM_BSS_ATTR static fk_tie_t tie[LS_LW_LINKS + LS_LW_NODES];
    const tui_rect in = fk_glass(sf, a, a.w >= 40 ? " WHO IS OUT THERE, THE LOUDER THE NEARER " : " THE LOUDER, THE NEARER ");
    ls_ink_keep(in);
    const int64_t now = esp_timer_get_time();
    const int n = s_who.nnode, W = in.w * 2, H = in.h * 4, on = picked();
    const float rx = W / 2.0f - 8, ry = H / 2.0f - 4;
    int byid[LS_LW_NODES], nt = 0;
    for (int i = 0; i < n; i++) byid[i] = i;
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && s_who.node[byid[j]].id < s_who.node[byid[j - 1]].id; j--) { const int t = byid[j]; byid[j] = byid[j - 1]; byid[j - 1] = t; }
    #define OUT(dbm) ((dbm) >= -40 ? 0.12f : (dbm) <= -130 ? 0.86f : 0.12f + 0.74f * (-40 - (dbm)) / 90)
    for (int k = 0; k < n; k++) {
        const int i = byid[k];
        const ls_lw_node_t *d = &s_who.node[i];
        const float r = d->straight ? OUT(d->rssi) : 1, w = 6.2831853f * (k + 0.35f) / n;
        at[i].x = W / 2 + (int)lroundf(r * rx * sinf(w));
        at[i].y = H / 2 - (int)lroundf(r * ry * cosf(w));
        char t[24];
        ls_lw_node_name(d, t, sizeof(t));
        snprintf(at[i].text, sizeof(at[i].text), i == on ? "[%.12s]" : "%.12s", t);
        at[i].ink = d->flagged ? RED : kind_ink(d->kind);
        at[i].hot = d->n && now - d->us < (int64_t)FK_FLIGHT_MS * 1000;
        at[i].dim = !d->n;
        if (d->straight) tie[nt++] = (fk_tie_t){ i, LS_LW_NODES, (uint32_t)((now - d->us) / 1000) };
    }
    at[LS_LW_NODES] = (fk_spot_t){ .x = W / 2, .y = H / 2, .text = "(@)", .ink = WHITE };
    const int own = nt;
    for (int k = 0; k < s_who.nlink; k++) tie[nt++] = (fk_tie_t){ s_who.link[k].a, s_who.link[k].to_all ? -1 : s_who.link[k].b, (uint32_t)((now - s_who.link[k].us) / 1000) };
    if (ls_ink_begin_braille(in)) {
        ls_ink_set_tint(0);
        static const int AT[3] = { -70, -100, -130 };
        for (int k = 0; k < 3; k++) ls_ink_ellipse(W / 2, H / 2, (int)(OUT(AT[k]) * rx), (int)(OUT(AT[k]) * ry), FK_A(TUI_BLUE), 1, k == 2 ? 0 : -2);
        for (int k = 0; k < own; k++)                              /* what reached this receiver: only while it does */
            if (tie[k].age_ms < FK_FLIGHT_MS) fk_ties(at, &tie[k], 1);
        fk_ties(at, tie + own, nt - own);
        ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
        for (int k = 0; k < 3; k++) fk_put(sf, in, in.x + in.w / 2 + 1, in.y + in.h / 2 - (int)(OUT(AT[k]) * ry) / 4, LS_ATTR_DIM, "%d", AT[k]);
    }
    #undef OUT
    fk_spots(sf, in, at + LS_LW_NODES, 1);
    fk_spots(sf, in, at, n);
    if (!n) fk_mid(sf, in, in.y + in.h - 1, LS_ATTR_DIM, s_running ? "nobody heard yet" : "stopped");
}

/* One line each, or two where there is room: who, how often, how loudly, and
   under it the crystal's offset on a ruler and its last levels. */
static void nodes(tui_surface *sf, tui_rect a)
{
    char t[64], g[24];
    sort_nodes();
    snprintf(t, sizeof(t), s_nord ? " %d HEARD OR SPOKEN TO " : " NOBODY YET ", s_nord);
    const tui_rect in = fk_glass(sf, a, t);
    int on = picked(), at = -1;
    const int rows = in.h >= 6 || in.h >= 2 * s_nord ? 2 : 1;
    s_node_rows = rows; s_node_fit = in.h / rows;
    s_nodes = tui_rect_make(in.x, in.y, in.w, s_node_fit * rows);
    for (int k = 0; k < s_nord; k++) if (s_order[k] == on) at = k;
    if (ls_slide_view(&s_node_drag, s_nodes, rows, &s_node_top, s_nord, s_node_fit, &at)) pick(s_order[at]), on = s_order[at];
    if (!s_nord) {
        const float s = s_running ? (float)(esp_timer_get_time() - s_t0) / 1e6f : 0;
        fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, in.w >= 34 ? "%d channels heard for %s" : "%d ch, %s", s_running ? s_nch : 0, fk_span((uint32_t)s, g, sizeof(g)));
        return;
    }
    for (int r = 0; r < s_node_fit && s_node_top + r < s_nord; r++) {
        const int i = s_order[s_node_top + r];
        const ls_lw_node_t *d = &s_who.node[i];
        const tui_rect q = tui_rect_make(in.x, in.y + r * rows, in.w, rows);
        const bool sel = i == on;
        if (sel) tui_fill(sf, tui_rect_make(q.x, q.y, q.w, 1), ' ', TUI_ATTR(TUI_BLACK, TUI_GREEN));
        const uint8_t hi = sel ? TUI_ATTR(TUI_BLACK, TUI_GREEN) : d->flagged ? RED : kind_ink(d->kind), lo = sel ? hi : LS_ATTR_DIM;
        if (!d->n) snprintf(t, sizeof(t), q.w >= 30 ? "only spoken to" : "--");
        else if (d->straight) snprintf(t, sizeof(t), "%.0f", (double)d->rssi);
        else snprintf(t, sizeof(t), q.w >= 44 ? "through others" : "relay");
        fk_put(sf, q, q.x + 1, q.y, hi, "%.*s", q.w >= 44 ? 22 : q.w - 3 - (int)strlen(t), ls_lw_node_name(d, g, sizeof(g)));
        fk_right(sf, q, q.x + q.w - 1, q.y, sel ? hi : d->straight ? level_ink(d->rssi) : LS_ATTR_DIM, t);
        if (q.w >= 44 && d->n) { ago(d->us, g, sizeof(g)); snprintf(t, sizeof(t), "%lu", (unsigned long)d->n); fk_right(sf, q, q.x + 28, q.y, sel ? hi : WHITE, t); fk_put(sf, q, q.x + 30, q.y, lo, "%.7s", d->straight ? g : ""); }
        if (rows < 2 || !d->n) continue;
        const int y = q.y + 1, sig = q.w >= 44 ? 14 : 0, rw = q.w - 9 - sig;
        if (d->nfei) {
            /* +-10 kHz, zero in the middle: the bracket is its spread */
            for (int k = 0; k < rw; k++) tui_put_char(sf, q, q.x + 1 + k, y, k == rw / 2 ? '|' : '-', LS_ATTR_FAINT);
            const int c = q.x + 1 + rw / 2 + (int)lroundf(d->mean / 10000 * (rw / 2)), w = (int)lroundf((ls_lw_spread(d) * 2 + 100) / 10000 * (rw / 2));
            tui_put_char(sf, q, c - w - 1, y, '[', CYAN);
            tui_put_char(sf, q, c + w + 1, y, ']', CYAN);
            tui_put_char(sf, q, c, y, 'o', kind_ink(d->kind));
            if (d->flagged) tui_put_char(sf, q, q.x + 1 + rw / 2 + (int)lroundf(d->fei / 10000.0f * (rw / 2)), y, 'X', RED);
            fk_put(sf, q, q.x + 2 + rw, y, d->flagged ? RED : LS_ATTR_DIM, "%+.1fk", (double)d->mean / 1000);
        } else fk_put(sf, q, q.x + 1, y, LS_ATTR_DIM, q.w >= 44 ? "%s, never heard straight from it" : "%s", ls_lw_kind_name((ls_lw_kind_t)d->kind));
        const int have = d->nsig < LS_LW_SIG ? d->nsig : LS_LW_SIG;
        for (int k = 0; k < sig - 1 && k < have; k++) {
            const int8_t v = d->sig[(d->nsig + LS_LW_SIG - 1 - k) % LS_LW_SIG];
            tui_put_char(sf, q, q.x + q.w - 2 - k, y, ls_rfmap_glyph(level_step(v)), level_ink(v));
        }
    }
    if (s_node_top + s_node_fit < s_nord) { snprintf(t, sizeof(t), " %d more v ", s_nord - s_node_top - s_node_fit); fk_right(sf, a, a.x + a.w - 3, a.y + a.h - 1, GREEN, t); }
}

/* The chosen one: everything its packets gave away. */
static void node_one(tui_surface *sf, tui_rect a)
{
    char t[64], g[32];
    const int at = picked();
    const ls_lw_node_t *d = at < 0 ? NULL : &s_who.node[at];
    if (d) snprintf(t, sizeof(t), " %.20s ", ls_lw_node_name(d, g, sizeof(g))); else snprintf(t, sizeof(t), " ONE OF THEM ");
    const tui_rect in = fk_glass(sf, a, t);
    if (!d) { fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "%.1f s of packets so far", s_who.air_us / 1e6); return; }
    int y = in.y;
    #define ROW(name, ink, ...) do { if (y < in.y + in.h) { put(sf, in, in.x, y, name, LS_ATTR_DIM); fk_put(sf, in, in.x + 10, y++, ink, __VA_ARGS__); } } while (0)
    ROW("IS", kind_ink(d->kind), "%s%s", ls_lw_kind_name((ls_lw_kind_t)d->kind), d->role == 'R' ? " repeater" : d->role == 'C' ? " companion" : d->role == 'O' ? " room server" : d->role == 'S' ? " sensor" : d->kind == LS_LW_LORAWAN ? " device" : " node");
    if (d->straight) ROW("LEVEL", level_ink(d->rssi), "%.0f now, %.0f best, SNR %+.0f", (double)d->rssi, (double)d->best, (double)d->snr);
    if (d->n) ROW("PACKETS", WHITE, "%lu, %u of them straight here", (unsigned long)d->n, d->straight);
    if (d->n) ROW("AIR", WHITE, "%.1f s, %lu bytes", d->air_ms / 1000.0, (unsigned long)d->bytes);
    if (d->hops >= 0) { if (d->hops) ROW("AWAY", WHITE, "%d hop%s at the nearest", d->hops, d->hops == 1 ? "" : "s"); else ROW("AWAY", GREEN, "in reach of this board"); }
    double la, lo;
    if (d->placed) {
        if (fix_now(&la, &lo)) {
            const double dy = (d->lat - la) * 111320, dx = (d->lon - lo) * 111320 * cos(la * 0.017453293);
            static const char *const N[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
            const double b = atan2(dx, dy) * 57.29578;
            ROW("PLACE", CYAN, "%s %s, by its own word", fk_dist(sqrt(dx * dx + dy * dy), g, sizeof(g)), N[(int)floor((b < 0 ? b + 360 : b) / 45 + 0.5) & 7]);
        } else ROW("PLACE", CYAN, "%.4f %.4f, by its own word", (double)d->lat, (double)d->lon);
    }
    if (d->nfei) ROW("CRYSTAL", d->flagged ? RED : WHITE, d->flagged ? "%+.2f kHz, then %+.2f: another radio" : "%+.2f kHz off, %.0f Hz apart", (double)d->mean / 1000, d->flagged ? d->fei / 1000.0 : (double)ls_lw_spread(d));
    for (int k = 0, said = 0; k < s_who.nlink && y < in.y + in.h; k++) {
        const ls_lw_link_t *l = &s_who.link[k];
        if (l->a != at && (l->to_all || l->b != at)) continue;
        if (l->to_all) snprintf(t, sizeof(t), "everyone, %lu", (unsigned long)l->n);
        else snprintf(t, sizeof(t), "%s, %lu %s", ls_lw_node_name(&s_who.node[l->a == at ? l->b : l->a], g, sizeof(g)), (unsigned long)l->n, l->a == at ? "to it" : "from it");
        put(sf, in, in.x, y, said++ ? "" : "TALKS TO", LS_ATTR_DIM);
        put(sf, in, in.x + 10, y++, t, GREEN);
    }
    #undef ROW
}

/* ---- PACKETS --------------------------------------------------------------- */

static bool by_pick(const pkt_t *p)
{
    uint32_t id; bool brief;
    const int at = picked();
    if (at < 0 || !ls_lw_sender(p, &id, &brief)) return false;
    const ls_lw_node_t *d = &s_who.node[at];
    return ls_lw_kind(p) == d->kind && (brief || d->short_id ? id >> 24 == d->id >> 24 : id == d->id);
}
static bool passes(const pkt_t *p)
{
    if (s_only && !by_pick(p)) return false;
    if (s_floor > -140 && p->rssi < s_floor) return false;
    const ls_lw_kind_t k = ls_lw_kind(p);
    switch (s_filter) {
    case F_GOOD: return p->crc;
    case F_MT: return k == LS_LW_MESHTASTIC;
    case F_LW: return k == LS_LW_LORAWAN;
    case F_MC: return k == LS_LW_MESHCORE;
    case F_OTHER: return k == LS_LW_OTHER;
    default: return true;
    }
}
static const pkt_t *back(int k) { return k < 0 || k >= s_nshown ? NULL : &s_shown[(s_head - 1 - k + 2 * SHOWN) % SHOWN]; }
static bool same(const pkt_t *a, const pkt_t *b) { return a->us == b->us && a->len == b->len && !memcmp(a->data, b->data, a->len); }

static void kinds(tui_surface *sf, tui_rect r)
{
    uint32_t all = 0;
    int x = r.x, word = r.x;
    for (int i = 0; i < LS_LW_KINDS; i++) all += s_who.kind[i];
    for (int i = LS_LW_KINDS - 1; i >= 0 && all; i--) {
        const uint32_t k = s_who.kind[i];
        if (!k) continue;
        int w = (int)((uint64_t)k * (uint32_t)r.w / all);
        for (int q = 0; q < (w < 1 ? 1 : w) && x < r.x + r.w; q++) tui_put_char(sf, r, x++, r.y, '=', kind_ink(i));
        if (word < r.x + r.w - 10) word += fk_put(sf, r, word, r.y + 1, kind_ink(i), r.w >= 40 ? "%lu %s" : "%lu %.4s", (unsigned long)k, ls_lw_kind_name((ls_lw_kind_t)i)) + 2;
    }
}
static void packet_list(tui_surface *sf, tui_rect a)
{
    char t[96], g[24];
    const int at = picked();
    if (s_only && at >= 0) snprintf(t, sizeof(t), " ONLY %.16s ", ls_lw_node_name(&s_who.node[at], g, sizeof(g)));
    else snprintf(t, sizeof(t), a.w >= 34 ? " EVERY PACKET, NEWEST FIRST " : " PACKETS ");
    if (s_filter != F_ALL || s_floor > -140) { snprintf(t, sizeof(t), " %s", s_filter != F_ALL ? FILTERS[s_filter] : "ABOVE"); if (s_floor > -140) snprintf(t + strlen(t), sizeof(t) - strlen(t), " %d dBm", s_floor); strcat(t, " "); }
    const tui_rect in = fk_glass(sf, a, t);
    s_rows = tui_rect_make(in.x, in.y + 2, in.w, in.h - 2);
    s_nrow = 0;
    if (!s_nshown) {
        fk_put(sf, in, in.x, in.y, WHITE, "No packet yet");
        for (int i = 0; i < s_nch && i + 2 < in.h; i++) fk_put(sf, in, in.x, in.y + 2 + i, LS_ATTR_DIM, "%.3f MHz SF%u", s_ch[i].hz / 1e6, s_ch[i].sf);
        return;
    }
    kinds(sf, tui_rect_make(in.x, in.y, in.w, 2));
    int n = 0, sel = -1;
    for (int k = 0; k < s_nshown; k++) if (passes(back(k))) { if (s_held && same(back(k), &s_pkt)) sel = n; n++; }
    if (ls_slide_view(&s_row_drag, s_rows, 2, &s_row_top, n, s_rows.h / 2, &sel))
        for (int k = 0, i = 0; k < s_nshown; k++) if (passes(back(k)) && i++ == sel) { s_pkt = *back(k); s_held = s_mark = true; }
    int skip = s_row_top;
    for (int k = 0; k < s_nshown && (s_nrow + 1) * 2 <= s_rows.h && s_nrow < 48; k++) {
        const pkt_t *p = back(k);
        if (!passes(p) || skip-- > 0) continue;
        const tui_rect q = tui_rect_make(in.x, s_rows.y + s_nrow * 2, in.w, 2);
        const bool on = s_held && same(p, &s_pkt);
        if (on) tui_fill(sf, q, ' ', TUI_ATTR(TUI_BLACK, TUI_YELLOW));
        const uint8_t hi = on ? TUI_ATTR(TUI_BLACK, TUI_YELLOW) : kind_ink(ls_lw_kind(p)), lo = on ? hi : LS_ATTR_DIM;
        ls_lw_line(p, t, sizeof(t));
        put(sf, q, q.x + 1, q.y, t, hi);
        ago(p->us, g, sizeof(g));
        if (q.w >= 36) fk_put(sf, q, q.x + 1, q.y + 1, lo, q.w >= 44 ? "%.3f SF%u  %u B  %.0f ms" : "%.3f SF%u  %u B", p->hz / 1e6, p->sf, p->len, ls_lw_packet_air_us(p) / 1000.0);
        else fk_put(sf, q, q.x + 1, q.y + 1, lo, "%.1f %uB", p->hz / 1e6, p->len);
        snprintf(t, sizeof(t), q.w >= 36 ? "%.0f dBm  %s" : "%.0f", (double)p->rssi, g);
        fk_right(sf, q, q.x + q.w - 1, q.y + 1, on ? hi : level_ink(p->rssi), t);
        s_row_back[s_nrow++] = k;
    }
    if (!s_nrow) fk_put(sf, in, s_rows.x, s_rows.y, LS_ATTR_DIM, "%d heard, none of them that", s_nshown);
}
/* How strong this sender's own packets came in, oldest first: only those
   heard straight from it, never a relay's. */
static int8_t s_from[LS_LW_SIG];
static bool from_get(void *p, int i, float *v) { if (i < 0 || i >= *(const int *)p) return false; *v = s_from[i]; return true; }
static void sender_levels(tui_surface *sf, tui_rect r, const pkt_t *p)
{
    char g[24];
    uint32_t id;
    bool brief;
    if (!p->crc || !ls_lw_sender(p, &id, &brief)) return;
    const ls_lw_node_t *d = NULL;
    for (int i = 0; i < s_who.nnode && !d; i++) if (s_who.node[i].kind == ls_lw_kind(p) && (s_who.node[i].id == id || (brief && s_who.node[i].id >> 24 == id >> 24))) d = &s_who.node[i];
    if (!d) return;
    int n = d->straight < LS_LW_SIG ? d->straight : LS_LW_SIG;
    ls_lw_node_name(d, g, sizeof(g));
    if (!n) { if (r.w >= 40) fk_put(sf, r, r.x, r.y, LS_ATTR_DIM, "%s has only been heard through others", g); else fk_put(sf, r, r.x, r.y, LS_ATTR_DIM, "never heard straight"); return; }
    float lo = 0, hi = -200;
    for (int i = 0; i < n; i++) {
        s_from[i] = d->sig[(d->nsig + 2 * LS_LW_SIG - n + i) % LS_LW_SIG];
        if (s_from[i] < lo) lo = s_from[i];
        if (s_from[i] > hi) hi = s_from[i];
    }
    if (r.w < 40) {
        fk_put(sf, r, r.x, r.y++, LS_ATTR_DIM, "ITS LEVEL");
        r.h--;
        fk_put(sf, r, r.x, r.y, WHITE, "last %d, %.0f to %.0f", n, (double)lo, (double)hi);
    }
    else fk_put(sf, r, r.x, r.y, LS_ATTR_DIM, n == 1 ? "%s straight here once, %.0f dBm" : "%s, last %.0f straight, %.0f to %.0f dBm", g, n == 1 ? (double)hi : (double)n, (double)lo, (double)hi);
    const int w = n * 2 > r.w ? r.w : n * 2;
    fk_hills(sf, tui_rect_make(r.x, r.y + 1, w, r.h - 1), from_get, &n, n, -140, -30, 0);
}
/* One packet taken apart, then its bytes: the header in the network's
   colour, what is sealed in cyan. */
static void packet_one(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    const pkt_t *p = s_held ? &s_pkt : NULL;
    for (int k = 0; !p && k < s_nshown; k++) if (passes(back(k))) p = back(k);
    if (p) ago(p->us, g, sizeof(g));
    snprintf(t, sizeof(t), !p ? " ONE PACKET " : !s_held ? " THE NEWEST " : strcmp(g, "now") ? " HELD, FROM %s AGO " : " HELD ", g);
    const tui_rect in = fk_glass(sf, a, t);
    if (!p) { fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "sync %02X, %d channel%s", s_sync, s_nch, s_nch == 1 ? "" : "s"); return; }
    ls_lw_field_t r[20];
    const int n = ls_lw_explain(p, r, 20), per = in.w >= 40 ? 16 : 8, hex = (p->len + per - 1) / per, two = in.w >= 84 ? 2 : 1, body = ls_lw_header(p);
    int rows = in.h - (hex + 1 > in.h / 2 ? in.h / 2 : hex + 1);
    if (rows * two < n && in.h < 14) rows = in.h;
    if (rows > n) rows = n;
    for (int i = 0; i < n && i < rows * two; i++) {
        const int x = in.x + i / rows * (in.w / two), y = in.y + i % rows;
        put(sf, in, x, y, r[i].name, LS_ATTR_DIM);
        fk_put(sf, in, x + 12, y, i ? WHITE : kind_ink(ls_lw_kind(p)), "%.*s", in.w / two - 12, r[i].value);
    }
    int y = in.y + (two > 1 ? (n + 1) / 2 < rows ? (n + 1) / 2 : rows : rows) + 1;
    if (two > 1 && rows > (n + 1) / 2) y = in.y + rows + 1;
    for (int at = 0; at < p->len && y < in.y + in.h; at += per, y++) {
        fk_put(sf, in, in.x, y, LS_ATTR_FAINT, "%02X", at);
        const int step = per == 16 && in.w < 51 ? 2 : 3;
        for (int i = 0; i < per && at + i < p->len; i++) {
            const uint8_t ink = at + i < body ? kind_ink(ls_lw_kind(p)) : CYAN;
            fk_put(sf, in, in.x + 3 + i * step, y, step == 2 && (i & 1) ? ink & ~TUI_BRIGHT : ink, "%02X", p->data[at + i]);
        }
        if (in.w >= 3 + per * step + per + 1) for (int i = 0; i < per && at + i < p->len; i++) { const uint8_t c = p->data[at + i]; tui_put_char(sf, in, in.x + 4 + per * step + i, y, c >= 32 && c < 127 ? (char)c : '.', LS_ATTR_DIM); }
    }
    if (in.y + in.h - ++y >= 4) sender_levels(sf, tui_rect_make(in.x, y, in.w, in.y + in.h - y), p);
    else if (in.w >= 66 && two == 1) sender_levels(sf, tui_rect_make(in.x + in.w - 20, in.y, 20, 8), p);
}

/* The last four minutes in 3D: a row of towers a channel, stepping back in
   time up and to the right, each as tall as the packets heard on it in that
   step. Only packets raise a tower; nothing here moves on its own except the
   steps sliding back as time passes. */
static void skyline(tui_surface *sf, tui_rect a)
{
    const tui_rect in = fk_glass(sf, a, " SKYLINE, FOUR MINUTES BACK ");
    const int n = s_nch > 0 ? s_nch : 1;
    int depth = DEPTH;
    if (depth > in.h - 5) depth = in.h - 5;
    if (depth < 3) return;
    const int dx = in.w >= n * 4 + depth * 2 + 10 ? 2 : 1;      /* each step back: this far right */
    int cw = (in.w - (depth - 1) * dx - 9) / n;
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
            const uint8_t body = t == 0 ? level_ink(s_stat[c].rssi) : AGE[t < 2 ? 1 : t < 6 ? 2 : 3];
            for (int k = 0; k < (cw >= 6 ? 4 : cw - (cw > 2)); k++) {
                tui_put_char(sf, in, x + k, by, h ? '#' : (k == 0 ? '.' : ' '), h ? body : LS_ATTR_FAINT);
                for (int j = 1; j < h; j++) tui_put_char(sf, in, x + k, by - j, j == h - 1 ? '=' : (k == 0 ? '|' : ':'), j == h - 1 ? WHITE : body);
            }
        }
    }
    /* the axes: channels along the front, time going back on the right */
    for (int c = 0; c < n && cw >= 2; c++) {
        char l[12];
        snprintf(l, sizeof(l), "%d", c + 1);
        put(sf, in, x0 + c * cw, y0 + 1, l, DIMW);
    }
    put(sf, in, x0 + n * cw + 1, y0, "< now", YELLOW);
    put(sf, in, x0 + n * cw + (depth - 1) * dx + 1, y0 - depth + 1, "< 4 min", LS_ATTR_FAINT);
}

static void body(tui_surface *sf, tui_rect r)
{
    const bool wide = r.w >= 90, tight = !wide && r.h < 30;
    s_chans = s_nodes = s_rows = tui_rect_make(0, 0, 0, 0);
    s_nrow = 0;
    if (!s_nch) plan_fill(s_plan);
    if (s_page == PG_CHAN) {
        if (wide) {
            const int l = r.w / 2, two = s_nch > r.h - 2 && l < 88, ch = s_nch + 2 > r.h || two ? r.h : r.h - s_nch - 2 < 6 ? r.h : s_nch + 2;
            channels(sf, tui_rect_make(r.x, r.y, l, ch));
            if (ch < r.h) band(sf, tui_rect_make(r.x, r.y + ch, l, r.h - ch));
            const int h = r.h / 3 < 6 ? 6 : r.h / 3;
            air(sf, tui_rect_make(r.x + l, r.y, r.w - l, h));
            skyline(sf, tui_rect_make(r.x + l, r.y + h, r.w - l, r.h - h));
        } else {
            int ch = s_nch + 2;
            if (ch > r.h * (tight ? 2 : 1) / (tight ? 3 : 2)) ch = r.h * (tight ? 2 : 1) / (tight ? 3 : 2);
            const int left = r.h - ch, h = tight ? left : left / 4 < 7 ? 7 : left / 4;
            channels(sf, tui_rect_make(r.x, r.y, r.w, ch));
            air(sf, tui_rect_make(r.x, r.y + ch, r.w, h));
            if (left - h >= 24) { band(sf, tui_rect_make(r.x, r.y + ch + h, r.w, 10)); skyline(sf, tui_rect_make(r.x, r.y + ch + h + 10, r.w, left - h - 10)); }
            else if (left > h) skyline(sf, tui_rect_make(r.x, r.y + ch + h, r.w, left - h));
        }
    } else if (s_page == PG_WHO) {
        if (wide) {
            const int l = r.w * 2 / 5, h = r.h / 2;
            nodes(sf, tui_rect_make(r.x, r.y, l, h));
            node_one(sf, tui_rect_make(r.x, r.y + h, l, r.h - h));
            around(sf, tui_rect_make(r.x + l, r.y, r.w - l, r.h));
        } else if (tight) {
            nodes(sf, tui_rect_make(r.x, r.y, 20, r.h));
            around(sf, tui_rect_make(r.x + 20, r.y, r.w - 20, r.h));
        } else {
            const int one = 11, list = r.h - one >= 40 ? 16 : (r.h - one) / 3, nl = 2 * s_who.nnode + 2 < list ? 2 * s_who.nnode + 2 < 6 ? 6 : 2 * s_who.nnode + 2 : list;
            around(sf, tui_rect_make(r.x, r.y, r.w, r.h - one - nl));
            nodes(sf, tui_rect_make(r.x, r.y + r.h - one - nl, r.w, nl));
            node_one(sf, tui_rect_make(r.x, r.y + r.h - one, r.w, one));
        }
    } else if (tight) {
        if (s_held && !s_mark) packet_one(sf, r);
        else { if (s_nshown) ls_open_key(sf, &r, "OPEN", TUI_YELLOW); packet_list(sf, r); }
    } else if (wide) {
        const int l = r.w * 2 / 5;
        packet_list(sf, tui_rect_make(r.x, r.y, l, r.h));
        packet_one(sf, tui_rect_make(r.x + l, r.y, r.w - l, r.h));
    } else {
        const int h = 28 > r.h / 2 ? r.h / 2 : 28;
        packet_list(sf, tui_rect_make(r.x, r.y, r.w, r.h - h));
        packet_one(sf, tui_rect_make(r.x, r.y + r.h - h, r.w, h));
    }
}

static const char *news(uint8_t *at)
{
    static char t[112];
    char l[80], g[16];
    const int64_t now = esp_timer_get_time();
    if (s_say[0] && now - s_say_us < 6000000 && !(no_lora() && !strncmp(s_say, "Listening", 9))) { *at = YELLOW; return s_say; }
    if (!plan_ok(s_plan)) { *at = RED; return "That plan needs the LR2021 radio"; }
    if (no_lora()) { *at = RED; return "No LoRa radio answers"; }
    if (s_drop) { *at = RED; snprintf(t, sizeof(t), "%lu packets came faster than they could be read", (unsigned long)s_drop); return t; }
    for (int i = 0; i < s_who.nnode; i++)
        if (s_who.node[i].flagged && now - s_who.node[i].us < 20000000) { *at = RED; snprintf(t, sizeof(t), "Another radio is using the name %s", ls_lw_node_name(&s_who.node[i], g, sizeof(g))); return t; }
    const pkt_t *p = back(0);
    if (p && now - p->us < 5000000) { ls_lw_line(p, l, sizeof(l)); *at = kind_ink(ls_lw_kind(p)); snprintf(t, sizeof(t), "%s  %.0f dBm", l, (double)p->rssi); return t; }
    *at = LS_ATTR_DIM;
    if (!s_running) snprintf(t, sizeof(t), "Stopped, %d packets kept", s_nshown);
    else if (p) { ago(p->us, g, sizeof(g)); snprintf(t, sizeof(t), "Quiet for %s", g); }
    else snprintf(t, sizeof(t), "%s", PLANS[s_plan].what);
    return t;
}

static const ls_opt_ctx_t CTX_SNIFF;
#define KEYS 6
static char s_bar_keys[KEYS + 1];

static bool s_broad;                    /* room for a sixth key */
static int page_keys(ls_btn_t *b)
{
    static char saved[16], who[24], ch[28];
    const int at = picked();
    snprintf(saved, sizeof(saved), "%lu", (unsigned long)s_saved);
    if (s_sx_ch < 0) snprintf(ch, sizeof(ch), "all %d", s_nch); else snprintf(ch, sizeof(ch), "%d of %d", s_sx_ch + 1, s_nch);
    if (at >= 0) { char g[24]; snprintf(who, sizeof(who), "%.9s", ls_lw_node_name(&s_who.node[at], g, sizeof(g))); } else snprintf(who, sizeof(who), "nobody");
    int k = 0;
    b[k++] = (ls_btn_t){ s_running ? "STOP" : "START", have_lr() || s_sx_ch < 0 ? "all" : "one", 's', s_running, !plan_ok(s_plan), false };
    b[k++] = (ls_btn_t){ "PLAN", PLANS[s_plan].name, 'p', false, false, false };
    if (s_page == PG_CHAN) {
        if (!have_lr()) b[k++] = (ls_btn_t){ "CHANNEL", ch, '.', false, s_nch < 2, false };
        else b[k++] = (ls_btn_t){ "CLEAR", NULL, 'c', false, !s_total, false };
    } else if (s_page == PG_WHO) {
        b[k++] = (ls_btn_t){ "NEXT", who, 'n', false, s_who.nnode < 2, false };
        b[k++] = (ls_btn_t){ "PACKETS", "its", 'f', false, at < 0, false };
    } else {
        b[k++] = (ls_btn_t){ s_held ? "LET GO" : "HOLD", s_held ? "to live" : "newest", 'h', s_held, !s_held && !s_nshown, false };
        b[k++] = (ls_btn_t){ s_only ? "ALL" : "ONLY", s_only ? "senders" : who, 'f', s_only, at < 0 && !s_only, false };
    }
    if (s_alone && (s_broad || s_page == PG_CHAN)) b[k++] = (ls_btn_t){ s_save ? "SAVING" : "SAVE", s_save ? saved : "to card", 'w', s_save, false, false };
    b[k++] = s_alone ? ls_opt_button(&CTX_SNIFF) : (ls_btn_t){ "LABS", "all", 'm', false, false, false };
    for (int i = 0; i < k; i++) s_bar_keys[i] = b[i].key;
    s_bar_keys[k] = 0;
    return k;
}

void labs_hunt_draw(tui_surface *sf, tui_rect area)
{
    pump();
    s_broad = area.w >= 90;
    ls_btn_t b[KEYS];
    uint8_t hues[KEYS], at;
    const int nb = page_keys(b);
    const bool low = area.w >= 90 || area.h < 34;
    const int th = low ? 3 : 5, kh = ls_btn_page_height(low ? 4 : 6);
    const char *t = news(&at);
    if (ls_tui_compact()) {             /* a desk window: the keys are the toolbar, the news the status bar */
        const int bh = ls_btn_raised_height(area, nb);
        ls_btn_bar_raised(sf, tui_rect_make(area.x, area.y, area.w, bh), b, nb, -1);
        area.y += bh; area.h -= bh;
        fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, 3), TAB, PG_N, s_page, s_tab);
        body(sf, tui_rect_make(area.x, area.y + 4, area.w, area.h - 4));
        head(sf, tui_rect_make(area.x, area.y + 3, area.w, 1));
        ls_tui_status_set(t, NULL);
        return;
    }
    fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, th), TAB, PG_N, s_page, s_tab);
    body(sf, tui_rect_make(area.x, area.y + th + 1, area.w, area.h - th - kh - 2));
    head(sf, tui_rect_make(area.x, area.y + th, area.w, 1));
    ls_safe_line(sf, area, area.y + area.h - kh - 1, t, at);
    for (int i = 0; i < nb; i++) hues[i] = i == nb - 1 ? TUI_CYAN : !i ? s_running ? TUI_RED : TUI_GREEN : b[i].key == 'w' && s_save ? TUI_RED : TAB[s_page].hue;
    if (kh) ls_btn_bar_grid_slot(sf, tui_rect_make(area.x, area.y + area.h - kh, area.w, kh), b, nb, -1, 0, 1, hues);
    else ls_btn_bar_raised_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), b, nb, -1, LS_BTN_SLOT_SCREEN);
}

/* ------------------------------------------------------------ input */

static void clear(void)
{
    memset(s_stat, 0, sizeof(s_stat)); memset(s_hist, 0, sizeof(s_hist)); memset(s_air, 0, sizeof(s_air));
    ls_lw_reset(&s_who);
    s_nshown = s_head = s_nair = s_air_at = s_node_top = 0; s_air_us = 0; s_total = 0; s_drop = 0;
    s_t0 = esp_timer_get_time();
    s_only = s_held = false; s_pick_kind = 0;
}
static void set_plan(int p)
{
    pump();
    const bool was = s_running;
    if (was) stop_scan();
    if (s_running) { say("The radio is still letting go of the last scan"); return; }
    for (int k = 0; k < NPLANS && !plan_ok((p % NPLANS + NPLANS) % NPLANS); k++) p += p >= s_plan ? 1 : -1;
    s_plan = (p % NPLANS + NPLANS) % NPLANS;
    plan_fill(s_plan);
    if (s_sx_ch >= s_nch) s_sx_ch = 0;
    memset(s_stat, 0, sizeof(s_stat)); memset(s_hist, 0, sizeof(s_hist));
    if (was) start_scan();
    else say("%s: %s", PLANS[s_plan].name, PLANS[s_plan].what);
    cfg_save();
}
static void next_plan(int by) { set_plan(s_plan + by); }
static void set_channel(int c)
{
    if (!s_nch) plan_fill(s_plan);
    if (!s_nch) return;
    const bool was_all = s_sx_ch < 0;
    /* One place more than channels where they can all be had in turn: -1. */
    const int extra = all_in_turn() ? 1 : 0, places = s_nch + extra;
    s_sx_ch = ((c + extra) % places + places) % places - extra;
    if (s_running && (was_all || s_sx_ch < 0)) { stop_scan(); start_scan(); }
    else if (s_sx && sx_tune()) say("Listening on channel %d of %d", s_sx_ch + 1, s_nch);
    cfg_save();
}
static void node_step(int by)
{
    const int on = picked();
    sort_nodes();
    if (!s_nord) return;
    int i = 0;
    for (int k = 0; k < s_nord; k++) if (s_order[k] == on) i = k;
    i = ((i + by) % s_nord + s_nord) % s_nord;
    pick(s_order[i]);
    if (i < s_node_top) s_node_top = i;
    if (s_node_fit > 0 && i >= s_node_top + s_node_fit) s_node_top = i - s_node_fit + 1;
}
/* Holds the packet `by` steps from the one held, older for +1; 0 the newest. */
static void hold(int by)
{
    int at = -1;
    s_mark = false;
    if (s_held) for (int k = 0; k < s_nshown && at < 0; k++) if (same(back(k), &s_pkt)) at = k;
    for (int k = by ? at + by : 0; k >= 0 && k < s_nshown; k += by < 0 ? -1 : 1) if (passes(back(k))) { s_pkt = *back(k); s_held = true; return; }
}
static void page(int p) { s_page = (p + PG_N) % PG_N; cfg_save(); }

bool labs_hunt_key(ls_tk_t k, char ch)
{
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if ((k == LS_TK_ESC || k == LS_TK_BACKSPACE) && s_page == PG_PACK && (s_held || s_only)) { if (s_held) s_held = false; else s_only = false; return true; }
    if (k == LS_TK_UP || k == LS_TK_DOWN) {
        const int by = k == LS_TK_UP ? -1 : 1;
        if (s_page == PG_WHO) node_step(by);
        else if (s_page == PG_PACK) hold(s_held ? by : 0);
        else if (!have_lr()) set_channel(s_sx_ch + by);
        else next_plan(by);
        return true;
    }
    if (k == LS_TK_ENTER) {
        if (s_page == PG_WHO && picked() >= 0) { pick(picked()); s_only = true; s_held = false; page(PG_PACK); }
        else if (s_page == PG_PACK) { if (s_held) s_held = false; else hold(0); }
        return true;
    }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { page(s_page + (k == LS_TK_LEFT ? -1 : 1)); return true; }
    if (k != LS_TK_CHAR) return false;
    switch (ch) {
    case '1': case '2': case '3': page(ch - '1'); return true;
    case 's': if (s_running) { stop_scan(); s_say[0] = 0; } else start_scan(); return true;
    case 'p': next_plan(1); return true;
    case '.': case '>': if (!have_lr()) set_channel(s_sx_ch + 1); else next_plan(1); return true;
    case ',': case '<': if (!have_lr()) set_channel(s_sx_ch - 1); else next_plan(-1); return true;
    case 'c': clear(); return true;
    case 'n': if (s_page != PG_WHO) return false; node_step(1); return true;
    case 'h': if (s_page != PG_PACK) return false; if (s_held) s_held = false; else hold(0); return true;
    case 'f':
        if (s_page == PG_CHAN) return false;
        if (s_page == PG_PACK && s_only) s_only = false;
        else if (picked() >= 0) { pick(picked()); s_only = true; s_held = false; page(PG_PACK); }
        return true;
    case 'w': set_save(!s_save); if (!s_save && !s_say[0]) say("SAVE is off"); return true;
    default: return false;
    }
}

char labs_hunt_touch(int col, int row)
{
    const int b = ls_btn_hit(col, row);
    if (b >= 0 && b < (int)strlen(s_bar_keys)) return s_bar_keys[b];
    const int t = fk_tab_at(s_tab, PG_N, col, row);
    if (t >= 0) { page(t); return 0; }
    if (ls_open_key_hit(col, row)) { if (s_held) s_mark = false; else hold(0); return 0; }
    if (ls_slide_pick_tap_is_lift(&s_node_drag) || ls_slide_pick_tap_is_lift(&s_row_drag)) return 0;
    if (tui_rect_contains(s_nodes, col, row)) {
        const int i = s_node_top + (row - s_nodes.y) / s_node_rows;
        sort_nodes();
        if (i < s_nord) pick(s_order[i]);
    } else if (tui_rect_contains(s_rows, col, row)) {
        const int i = (row - s_rows.y) / 2;
        const pkt_t *p = i < s_nrow ? back(s_row_back[i]) : NULL;
        if (!p) return 0;
        if (s_held && !s_mark && same(p, &s_pkt)) s_held = false; else { s_pkt = *p; s_held = true; }
        s_mark = false;
    } else if (!have_lr() && tui_rect_contains(s_chans, col, row)) {
        const int i = row - s_chans.y + (col - s_chans.x) / (s_chans.w / s_chan_cols) * s_chans.h;
        if (i >= 0 && i < s_nch) set_channel(i);
    }
    return 0;
}

void labs_hunt_enter(void)
{
    s_say[0] = 0;
    s_held = false;
    plan_fill(s_plan);
    if (!plan_ok(s_plan)) say("That plan needs the LR2021 radio");
}
void labs_hunt_leave(void) { stop_scan(); save_close(); }
/* One line for the LABS page: what HUNT has found, or what it would do. */
void labs_hunt_summary(char *out, size_t n)
{
    if (!s_total) { snprintf(out, n, "%s%s", s_running ? "Listening: " : "Plan ", PLANS[s_plan].name); return; }
    snprintf(out, n, "%lu packet%s, %d sender%s", (unsigned long)s_total, s_total == 1 ? "" : "s",
             s_who.nnode, s_who.nnode == 1 ? "" : "s");
}

/* Every channel of the plan: a bar for the packets caught on it. */
bool labs_hunt_mini(tui_surface *sf, tui_rect r)
{
    if (!s_nch) plan_fill(s_plan);
    if (!s_nch || r.h < 2) return false;
    const tui_rect all = r;
    r.h--;                                  /* its ends in MHz under it */
    uint32_t top = 1;
    for (int c = 0; c < s_nch; c++) if (s_stat[c].n > top) top = s_stat[c].n;
    const int64_t now = esp_timer_get_time();
    const int w = r.w / s_nch > 0 ? r.w / s_nch : 1;
    for (int c = 0; c < s_nch && c * w < r.w; c++) {
        const bool fresh = s_stat[c].n && now - s_stat[c].last_us < 5000000;
        const int k = s_stat[c].n ? 1 + (int)(s_stat[c].n * (uint32_t)(r.h - 1) / top) : 0;
        for (int y = 0; y < r.h; y++) {
            const bool on = y < k;
            if (on || !y) tui_put_char(sf, r, r.x + c * w, r.y + r.h - 1 - y, on ? '|' : '_', TUI_ATTR(!on ? TUI_BLUE : fresh ? TUI_YELLOW | TUI_BRIGHT : TUI_RED | TUI_BRIGHT, TUI_BLACK));
        }
    }
    uint32_t lo = s_ch[0].hz, hi = lo;
    for (int c = 1; c < s_nch; c++) { if (s_ch[c].hz < lo) lo = s_ch[c].hz; if (s_ch[c].hz > hi) hi = s_ch[c].hz; }
    char t[40];
    snprintf(t, sizeof(t), "%d ch  %.1f to %.1f MHz", s_nch, lo / 1e6, hi / 1e6);
    tui_put_str(sf, all, all.x, all.y + all.h - 1, t, LS_ATTR_DIM);
    return true;
}

static int o_plan(const ls_opt_t *o) { (void)o; return s_plan; }
static void o_plan_set(const ls_opt_t *o, int v) { (void)o; set_plan(v); }
static double o_ch(const ls_opt_t *o) { (void)o; return s_sx_ch + 1; }
static void o_ch_set(const ls_opt_t *o, double v) { (void)o; const int c = (int)v - 1; set_channel(c < s_nch ? c : s_nch - 1); }
static void o_ch_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (!s_nch) plan_fill(s_plan);
    if (s_sx_ch < 0) { snprintf(out, n, "all in turn"); return; }
    const int c = s_sx_ch < s_nch ? s_sx_ch : 0;
    snprintf(out, n, "%d  %.3f", c + 1, s_nch ? s_ch[c].hz / 1e6 : 0.0);
}
static const char *o_ch_why(const ls_opt_t *o) { (void)o; return have_lr() ? "the LR2021 hears them all at once" : NULL; }
static int o_filter(const ls_opt_t *o) { (void)o; return s_filter; }
static void o_filter_set(const ls_opt_t *o, int v) { (void)o; s_filter = (v % F_N + F_N) % F_N; cfg_save(); }
static double o_floor(const ls_opt_t *o) { (void)o; return s_floor; }
static void o_floor_set(const ls_opt_t *o, double v) { (void)o; s_floor = (int)v; cfg_save(); }
static void o_floor_show(const ls_opt_t *o, char *out, size_t n) { (void)o; if (s_floor <= -140) snprintf(out, n, "off"); else snprintf(out, n, "%d dBm", s_floor); }
static int o_save(const ls_opt_t *o) { (void)o; return s_save; }
static void o_save_set(const ls_opt_t *o, int v) { (void)o; set_save(v != 0); }
static void o_clear(const ls_opt_t *o) { (void)o; clear(); }
static void o_clear_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d packets", s_nshown); }

static const ls_opt_t OPT_SNIFF[] = {
    { .label = "PLAN", .kind = LS_OPT_CYCLE, .page_key = 'p', .names = PLAN_NAMES, .n = NPLANS, .get = o_plan, .set = o_plan_set, .step = 1 },
    { .label = "CHANNEL", .kind = LS_OPT_LEVEL, .page_key = '.', .num = o_ch, .set_num = o_ch_set, .lo = 0, .hi = MAXCH, .step = 1,
      .unit = "channel of the plan", .show = o_ch_show, .why_not = o_ch_why },
    { .label = "FILTER", .kind = LS_OPT_CYCLE, .names = FILTERS, .n = F_N, .get = o_filter, .set = o_filter_set, .step = 1 },
    { .label = "SIGNAL FLOOR", .kind = LS_OPT_LEVEL, .num = o_floor, .set_num = o_floor_set, .lo = -140, .hi = -40, .step = 5,
      .unit = "dBm, -140 is off", .show = o_floor_show },
    { .label = "SAVE TO CARD", .kind = LS_OPT_TOGGLE, .page_key = 'w', .get = o_save, .set = o_save_set },
    { .label = "CLEAR LIST", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .page_key = 'c', .act = o_clear, .show = o_clear_show },
};
static const ls_opt_ctx_t CTX_SNIFF = { .name = "LORA SNIFF", .job = -1, .radio = LS_RSEL_LORA, LS_OPT_ROWS(OPT_SNIFF) };

static void sniff_draw(tui_surface *sf, tui_rect a)
{
    if (a.h < 16 || a.w < 36) { ls_panel_notice(sf, a, NULL, "Enlarge the pane", NULL); return; }
    labs_hunt_draw(sf, a);
}
static void sniff_enter(void)
{
    s_alone = true;
    cfg_load();
    labs_hunt_enter();
    if (s_sx_ch >= s_nch) s_sx_ch = 0;
    if (plan_ok(s_plan)) start_scan();
}
static void sniff_leave(void) { labs_hunt_leave(); s_alone = false; }
static bool sniff_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && ls_opt_key(&CTX_SNIFF, ch)) return true;
    return labs_hunt_key(k, ch);
}
static bool sniff_touch(int col, int row)
{
    const char c = labs_hunt_touch(col, row);
    if (c == 'o') ls_opt_open(&CTX_SNIFF);
    else if (c) labs_hunt_key(LS_TK_CHAR, c);
    return true;
}

/* Sideways on the square glass: the next page. */
static bool swipe(int dx, int dy, int col, int row) { (void)dy; (void)col; (void)row; return dx && sniff_key(dx < 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0); }

const ls_tui_screen_t ls_scr_lorasniff = {
    .name = "LORA SNIFF",
    .enter = sniff_enter, .leave = sniff_leave, .draw = sniff_draw, .key = sniff_key, .touch = sniff_touch, .swipe = swipe,
};
