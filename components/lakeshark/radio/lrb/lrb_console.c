/* Console for radio B: `lrb info | rssi <MHz> | uat [secs] [down|up] |
   air [up|down]`, and `radios`, one line per radio on the board. */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "uat_decode.h"
#include "settings.h"

/* main/ owns the C6 link; weak so this links in any build. */
extern bool ls_wifi_running(void) __attribute__((weak));
extern bool ls_wifi_sta_connected(void) __attribute__((weak));
extern const char *ble_link_state_name(void) __attribute__((weak));

static bool usable(void)
{
    if (!lrb_ready()) { printf("lrb: radio B %s\n", lrb_status()); return false; }
    if (lrb_uat_running()) { printf("lrb: radio B is busy with AIR's UAT receiver\n"); return false; }
    return true;
}

static float rssi_inst(void)
{
    uint8_t rs[2] = { 0 };
    if (lrb_raw_read(0x020B, rs, 2)) return 0.0f;
    return -(float)((((unsigned)rs[0]) << 1) | (rs[1] & 1u)) / 2.0f;
}

static int cmd_info(void)
{
    if (!lrb_ready()) { printf("radio B: %s\n", lrb_status()); return 1; }
    lr2021_iq_dev *d = lrb_dev();
    uint8_t v[2] = { 0 }, err[2] = { 0 };
    lrb_lock();
    int e = lrb_raw_read(0x0101, v, 2);
    if (!e) e = lrb_raw_read(0x0110, err, 2);
    lrb_unlock();
    if (e) { printf("radio B: read failed %d\n", e); return 1; }
    printf("radio B: LR2021 ROM %u.%u SPI3 %d kHz freq=%lu errors=%02X%02X clock=%s uat=%s\n",
           v[0], v[1], CONFIG_LS_LRB_SPI_HZ / 1000, (unsigned long)d->rx.frequency_hz, err[0], err[1],
           d->board.tcxo ? "tcxo" : d->xtal_fallback ? "crystal (TCXO did not start)" : "crystal",
           lrb_uat_running() ? "running (AIR)" : "idle");
    printf("radio B pins: sclk %d mosi %d miso %d cs %d busy %d rst %d\n", CONFIG_LS_LRB_SCLK,
           CONFIG_LS_LRB_MOSI, CONFIG_LS_LRB_MISO, CONFIG_LS_LRB_CS, CONFIG_LS_LRB_BUSY, CONFIG_LS_LRB_RST);
    return 0;
}

/* Noise floor: GFSK receive with the 1538 kHz filter (code 8), instant RSSI
   sampled for about a second. */
static int cmd_rssi(const char *mhz)
{
    if (!usable()) return 1;
    const double f = mhz ? atof(mhz) : 978.0;
    if (f < 150.0 || f > 2700.0) { printf("usage: lrb rssi <150..2700 MHz>\n"); return 1; }
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = (uint32_t)(f * 1e6 + 0.5);
    rx.gain_step = 0;
    int e = lrb_configure(&rx);
    if (e) { printf("lrb: tune to %.3f MHz failed %d\n", f, e); return 1; }
    lrb_lock();
    e = lrb_uat_rx_begin(false);
    float mn = 0, mx = -200;
    double sum = 0;
    unsigned n = 0;
    const int64_t end = esp_timer_get_time() + 1000000;
    vTaskDelay(pdMS_TO_TICKS(5));
    while (!e && esp_timer_get_time() < end) {
        const float r = rssi_inst();
        if (r != 0.0f) {
            if (!n || r < mn) mn = r;
            if (r > mx) mx = r;
            sum += r;
            n++;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);
    if (e || !n) { printf("lrb: rssi at %.3f MHz failed %d\n", f, e); return 1; }
    printf("lrb: %.3f MHz floor min/avg/max %.1f/%.1f/%.1f dBm (%u reads, GFSK filter code 8)\n",
           f, (double)mn, sum / n, (double)mx, n);
    return 0;
}

static void print_down(const uint8_t *f, float rssi, double t, unsigned *clean)
{
    uat_fix_t fix;
    int corrected = 0;
    if (!uat_frame_decode(f, LRB_UAT_DOWN_LEN, &fix, &corrected)) {
        printf("UAT %8.3f down RS-fail rssi=%.1f %02X%02X%02X%02X%02X%02X\n", t, (double)rssi,
               f[0], f[1], f[2], f[3], f[4], f[5]);
        return;
    }
    (*clean)++;
    printf("UAT %8.3f down type=%u qual=%u addr=%06lX", t, fix.type, fix.qualifier, (unsigned long)fix.address);
    if (fix.position) printf(" lat=%.4f lon=%.4f", fix.lat, fix.lon);
    if (fix.altitude_valid) printf(" alt=%d", fix.altitude);
    if (fix.callsign[0]) printf(" call=%s", fix.callsign);
    printf(" fixed=%d rssi=%.1f\n", corrected, (double)rssi);
}

static void print_up(const uint8_t *f, float rssi, double t, unsigned *clean, uint8_t *payload)
{
    const int corrected = uat_uplink_decode(f, payload);
    if (corrected < 0) { printf("UAT %8.3f up RS-fail rssi=%.1f\n", t, (double)rssi); return; }
    (*clean)++;
    const uint32_t rawlat = ((uint32_t)payload[0] << 15) | ((uint32_t)payload[1] << 7) | (payload[2] >> 1);
    const uint32_t rawlon = (((uint32_t)payload[2] & 1) << 23) | ((uint32_t)payload[3] << 15) |
                            ((uint32_t)payload[4] << 7) | (payload[5] >> 1);
    double lat = rawlat * 360.0 / 16777216.0, lon = rawlon * 360.0 / 16777216.0;
    if (lat > 90) lat -= 180;
    if (lon > 180) lon -= 360;
    printf("UAT %8.3f up station lat=%.4f lon=%.4f fixed=%d rssi=%.1f\n", t, lat, lon, corrected, (double)rssi);
}

static int cmd_uat(int argc, char **argv)
{
    unsigned secs = 10;
    bool up = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "up")) up = true;
        else if (!strcmp(argv[i], "down")) up = false;
        else secs = (unsigned)atoi(argv[i]);
    }
    if (!secs || secs > 600) { printf("usage: lrb uat [1..600 s] [down|up]\n"); return 1; }
    if (!usable()) return 1;
    const size_t len = up ? LRB_UAT_UP_LEN : LRB_UAT_DOWN_LEN, cap = LRB_UAT_UP_LEN + 64;
    uint8_t *buf = heap_caps_malloc(cap + 432, MALLOC_CAP_SPIRAM);
    if (!buf) { printf("lrb: no memory\n"); return 1; }
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = LRB_UAT_HZ;
    rx.gain_step = 0;
    rx.boost = 7;
    int e = lrb_configure(&rx);
    if (e) { printf("lrb: receive setup at 978 MHz failed %d\n", e); heap_caps_free(buf); return 1; }
    lrb_lock();
    e = lrb_uat_rx_begin(up);
    printf("lrb: UAT %s 978.000 MHz %u s setup=%d\n", up ? "uplink" : "downlink", secs, e);
    unsigned frames = 0, clean = 0, rn = 0;
    float rmin = 0, rmax = -200;
    double rsum = 0;
    size_t have = 0;
    const int64_t t0 = esp_timer_get_time(), end = t0 + (int64_t)secs * 1000000;
    int64_t next_print = t0 + 5000000;
    while (!e && esp_timer_get_time() < end) {
        const float r = rssi_inst();
        if (r != 0.0f) {
            if (!rn || r < rmin) rmin = r;
            if (r > rmax) rmax = r;
            rsum += r;
            rn++;
        }
        float prssi = 0;
        const int s = lrb_uat_rx_step(up, buf, cap, &have, &prssi);
        if (s < 0) { e = s; break; }
        if (s == 1) {
            const double t = (esp_timer_get_time() - t0) / 1e6;
            frames++;
            if (have < len) printf("lrb: short frame %u bytes\n", (unsigned)have);
            else if (up) print_up(buf, prssi, t, &clean, buf + cap);
            else print_down(buf, prssi, t, &clean);
            have = 0;
        }
        if (esp_timer_get_time() >= next_print) {
            next_print += 5000000;
            printf("lrb: %u s frames=%u clean=%u rssi min/avg/max %.1f/%.1f/%.1f\n",
                   (unsigned)((esp_timer_get_time() - t0) / 1000000), frames, clean,
                   (double)rmin, rn ? rsum / rn : 0.0, (double)rmax);
            rmin = 0; rmax = -200; rsum = 0; rn = 0;
        }
        vTaskDelay(1);
    }
    uint8_t st[14] = { 0 };
    (void)lrb_raw_read(0x0246, st, 14);
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    heap_caps_free(buf);
    printf("lrb: done err=%d frames=%u clean=%u chip: rx=%u crc=%u len_err=%u pre=%u sync_ok=%u sync_fail=%u tmo=%u\n",
           e, frames, clean, (st[0] << 8) | st[1], (st[2] << 8) | st[3], (st[4] << 8) | st[5],
           (st[6] << 8) | st[7], (st[8] << 8) | st[9], (st[10] << 8) | st[11], (st[12] << 8) | st[13]);
    if (lrb_configure(&saved)) printf("lrb: restoring the receive setup failed\n");
    return e ? 1 : 0;
}

int lrb_bt_command(int argc, char **argv);
int lrb_dect_command(int argc, char **argv);
int lrb_urh_command(int argc, char **argv);
int lrb_flrc_command(int argc, char **argv);
int lrb_rng_command(int argc, char **argv);
int lrb_ssr_command(int argc, char **argv);
int lrb_tdoa_command(int argc, char **argv);
int lrb_cell_command(int argc, char **argv);
int lrb_cellscan_command(int argc, char **argv);
int lrb_sweep_command(int argc, char **argv);
int lrb_iq_command(int argc, char **argv);
int lrb_fmtx_command(int argc, char **argv);
int lrb_aprs_command(int argc, char **argv);
int lrb_voice_command(int argc, char **argv);
int lrb_p25_command(int argc, char **argv);
int lrb_iqtx_command(int argc, char **argv);
int lrb_ssb_command(int argc, char **argv);
bool lrb_iq_running(void);

static int lrb_cmd(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "info";
    /* A network I/Q run streams from its own task and leaves the console free; radio B stays its,
       and anything that takes radio B's lock would hold the console until the run ends. */
    if (lrb_iq_running() && strcmp(sub, "iq") && strcmp(sub, "air")) {
        if (!strcmp(sub, "info")) {
            printf("radio B: LR2021 streaming I/Q at %lu Hz\n", (unsigned long)lrb_dev()->rx.frequency_hz);
            return 0;
        }
        printf("lrb: radio B is streaming I/Q (lrb iq stop)\n");
        return 1;
    }
    if (!strcmp(sub, "info")) return cmd_info();
    if (!strcmp(sub, "rssi")) return cmd_rssi(argc > 2 ? argv[2] : NULL);
    if (!strcmp(sub, "uat")) return cmd_uat(argc, argv);
    if (!strcmp(sub, "bt")) return lrb_bt_command(argc, argv);
    if (!strcmp(sub, "dect")) return lrb_dect_command(argc, argv);
    if (!strcmp(sub, "urh")) return lrb_urh_command(argc, argv);
    if (!strcmp(sub, "flrc")) return lrb_flrc_command(argc, argv);
    if (!strcmp(sub, "rng")) return lrb_rng_command(argc, argv);
    if (!strcmp(sub, "ssr")) return lrb_ssr_command(argc, argv);
    if (!strcmp(sub, "tdoa")) return lrb_tdoa_command(argc, argv);
    if (!strcmp(sub, "cell")) return lrb_cell_command(argc - 1, argv + 1);
    if (!strcmp(sub, "cellscan")) return lrb_cellscan_command(argc - 1, argv + 1);
    if (!strcmp(sub, "sweep")) return lrb_sweep_command(argc, argv);
    if (!strcmp(sub, "iq")) return lrb_iq_command(argc, argv);
    if (!strcmp(sub, "fmtx")) return lrb_fmtx_command(argc, argv);
    if (!strcmp(sub, "aprs")) return lrb_aprs_command(argc, argv);
    if (!strcmp(sub, "voice")) return lrb_voice_command(argc, argv);
    if (!strcmp(sub, "p25")) return lrb_p25_command(argc, argv);
    if (!strcmp(sub, "ft8")) { int lrb_ft8_command(int, char **); return lrb_ft8_command(argc, argv); }
    if (!strcmp(sub, "heat")) return lrb_heat_command(argc, argv);
    if (!strcmp(sub, "gps")) { int lrb_gps_command(int, char **); return lrb_gps_command(argc, argv); }
    if (!strcmp(sub, "iqtx")) return lrb_iqtx_command(argc, argv);
    if (!strcmp(sub, "ssb")) return lrb_ssb_command(argc, argv);
    if (!strcmp(sub, "psk")) { int lrb_psk_command(int, char **); return lrb_psk_command(argc, argv); }
    if (!strcmp(sub, "fref")) { int lrb_fref_command(int, char **); return lrb_fref_command(argc, argv); }
    if (!strcmp(sub, "gw")) { int lrb_gw_command(int, char **); return lrb_gw_command(argc, argv); }
    if (!strcmp(sub, "xp")) { int lrb_xp_command(int, char **); return lrb_xp_command(argc, argv); }
    if (!strcmp(sub, "chip")) { int lrb_chip_command(int, char **); return lrb_chip_command(argc, argv); }
    if (!strcmp(sub, "busy")) { int lrb_busy_command(int, char **); return lrb_busy_command(argc, argv); }
    if (!strcmp(sub, "irqpad")) { int lrb_irqpad_command(int, char **); return lrb_irqpad_command(argc, argv); }
    if (!strcmp(sub, "irq")) { int lrb_irq_command(int, char **); return lrb_irq_command(argc, argv); }
    if (!strcmp(sub, "tbus")) { int lrb_tbus_command(int, char **); return lrb_tbus_command(argc, argv); }
    if (!strcmp(sub, "poke")) { int lrb_poke_command(int, char **); return lrb_poke_command(argc, argv); }
    if (!strcmp(sub, "fmc")) { int lrb_fmc_command(int, char **); return lrb_fmc_command(argc, argv); }
    /* the board's clock for a host time transfer (bench/timesync.py): stamped first thing */
    if (!strcmp(sub, "now")) { const int64_t t = esp_timer_get_time(); printf("now %lld\n", (long long)t); return 0; }
    /* the "lora lr..." handlers (lrgain and friends) on builds without the lora command */
    if (!strcmp(sub, "lora")) return lr20xx_clock_command(argc - 1, argv + 1);
    if (!strcmp(sub, "air")) {
        if (argc > 2) lrb_uat_set_air_alternate(!strcmp(argv[2], "up"));
        lrb_uat_stats_t s;
        lrb_uat_stats(&s);
        printf("lrb air: %s, receiver %s down=%lu up=%lu dropped=%lu errors=%lu\n",
               lrb_uat_air_alternate() ? "downlink + uplink every 2 s" : "downlink only",
               s.running ? "running" : "stopped", (unsigned long)s.down, (unsigned long)s.up,
               (unsigned long)s.dropped, (unsigned long)s.errors);
        return 0;
    }
    printf("lrb info | rssi <MHz> | uat [secs] [down|up] | air [up|down]\n");
    return 1;
}

static int radios_cmd(int argc, char **argv)
{
    (void)argc; (void)argv;
    lr20xx_info_t a;
    const bool bound = lr20xx_bound_info(&a);
    if (ls_lora_fitted() != LS_LORA_CHIP_NONE) {
        printf("LR A  SPI2 lora.* : %s %s", ls_lora_fitted_name(), ls_lora_present() ? "ready" : "parked");
        if (bound) printf(" ROM %u.%u", a.fw_major, a.fw_minor);
        printf("\n");
    } else {
        printf("LR A  SPI2 lora.* : none answered\n");
    }
    if (lrb_ready())
        printf("LR B  SPI3        : LR2021 ROM %u.%u ready%s\n", lrb_dev()->profile.fw_major,
               lrb_dev()->profile.fw_minor, lrb_uat_running() ? ", UAT for AIR" : "");
    else
        printf("LR B  SPI3        : %s\n", lrb_status());
    if (ls_wifi_running || ble_link_state_name) {
        printf("C6    SDIO        : wifi %s, ble %s\n",
               ls_wifi_running ? (ls_wifi_running() ? (ls_wifi_sta_connected && ls_wifi_sta_connected() ? "connected" : "on") : "off") : "n/a",
               ble_link_state_name ? ble_link_state_name() : "n/a");
    }
    return 0;
}

static int nvhold_cmd(int argc, char **argv)
{
    if (argc > 1) settings_hold_set(!strcmp(argv[1], "on"));
    printf("nvhold: %s, %lu writes dropped\n", settings_held() ? "on" : "off", (unsigned long)settings_hold_dropped());
    return 0;
}

void lrb_console_register(void)
{
    const esp_console_cmd_t lrb = {
        .command = "lrb", .help = "Radio B (second LR2021, SPI3): info, noise floor, UAT receive, classic Bluetooth LAP hunt, LTE cell search",
        .hint = "info | rssi <MHz> | uat [secs] [down|up] | air [up|down] | bt [secs] [ch N|hop S] [len B] | dect [secs] [eu] [c N] [dual] | urh <MHz>|test [ook]|replay [@N=HEX] | flrc [kbps] [count] [len] [cr] [rev] [ts] | rng [count] [sf N] [bw K] [resp S] [z M] | ssr [secs] [1030|1090] | tdoa [secs] [f MHz] [sf N] [bw Hz] | cell <MHz> | cellscan <from> <to> [kHz] | sweep <lo> <hi> [bins N] [secs S] [avg K] | iq <MHz> [rate R] [gain G] [secs S] [baud B]", .func = lrb_cmd,
    };
    const esp_console_cmd_t radios = {
        .command = "radios", .help = "One line per radio: LR A, LR B, C6", .hint = NULL, .func = radios_cmd,
    };
    const esp_console_cmd_t nvhold = {
        .command = "nvhold", .help = "Settings hold: while on, mode, frequency and other settings changes are not saved (RAM only, a reset ends it)",
        .hint = "[on|off]", .func = nvhold_cmd,
    };
    esp_console_cmd_register(&lrb);
    esp_console_cmd_register(&radios);
    esp_console_cmd_register(&nvhold);
}
