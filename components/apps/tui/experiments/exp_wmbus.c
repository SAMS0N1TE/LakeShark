/* METERS' European receiver: Wireless M-Bus modes S, T and C on either LoRa
   chip's FSK engine, 868 MHz, one mode and one frame size at a time.

   METERS starts and stops it on the experiments worker (ls_experiments.h),
   as it does LR433's ERT session. It is not in the EXPERIMENTS list: METERS
   is its page. The store is ls_wmbus.c's, changed under s_lock by the worker
   and by METERS' keys; `session` tells the worker to open the radio again. */

#include "../ls_wmbus.h"
#include "../ls_experiments.h"
#include "exp_own.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "ls_lora.h"
#include "ls_textpack.h"

#define NOISE_US 125000
#define RETRY_US 1000000

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
/* Zero after a boot, which is no mode anybody chose: METERS calls
   exp_wmbus_set_profile before it starts the session. */
static EXT_RAM_BSS_ATTR lsw_store_t s_store;
static bool s_open;
static uint32_t s_own_hz;            /* our own test signal instead of the meters' channel; 0 none */
static int16_t s_noise = LSW_NO_RSSI;
static int64_t s_noise_us;
static uint64_t s_listened_us;

/* The worker's own. */
static EXT_RAM_BSS_ATTR uint8_t s_frame[LAP_PACKET_MAX];
static uint32_t s_session;           /* the store's when the radio was opened */
static uint8_t s_profile, s_bytes;   /* and what it was opened with */
static int64_t s_clock_us, s_retry_us;

static int16_t tenths(float dbm)
{
    return isnan(dbm) || dbm < -300 || dbm > 300 ? LSW_NO_RSSI : (int16_t)lroundf(dbm * 10);
}

static void shut(void)
{
    if (s_open) ls_lora_fsk_end();
    portENTER_CRITICAL(&s_lock);
    s_open = false;
    s_noise = LSW_NO_RSSI;
    portEXIT_CRITICAL(&s_lock);
}

static esp_err_t tune(void)
{
    shut();
    portENTER_CRITICAL(&s_lock);
    s_session = s_store.session;
    s_profile = s_store.profile;
    s_bytes = s_store.bytes;
    portEXIT_CRITICAL(&s_lock);
    lap_packet_config_t c;
    if (!lap_meter_config((lap_meter_profile_t)s_profile, s_bytes, &c)) return ESP_ERR_INVALID_ARG;
    const ls_fsk_cfg_t cfg = {
        .freq_hz = s_own_hz ? s_own_hz : (uint32_t)c.frequency_hz,
        .bitrate = c.bitrate,
        .deviation_hz = c.deviation_hz,
        .bandwidth_hz = ls_lora_fsk_bw_snap(c.bandwidth_hz),
        .sync_word = c.sync_word,
        .sync_bits = c.sync_bits,
        .payload_bytes = c.payload_bytes,
        .preamble_bits = c.preamble,
    };
    const esp_err_t err = ls_lora_fsk_begin(&cfg);
    s_clock_us = esp_timer_get_time();
    if (err != ESP_OK) { s_retry_us = s_clock_us + RETRY_US; return err; }
    portENTER_CRITICAL(&s_lock);
    s_open = true;
    portEXIT_CRITICAL(&s_lock);
    return ESP_OK;
}

static bool start(char *why, size_t n)
{
    if (!(ls_lora_caps() & LS_LORA_CAP_FSK)) {
        LS_SNPUTS(t_exp_wmbus_no_fsk, why, n, "No FSK receiver on this chip");
        return false;
    }
    const esp_err_t err = tune();
    if (err == ESP_OK) return true;
    LS_SNPRINTF(t_exp_wmbus_refused, why, n, "The radio refused WM-BUS: %s", esp_err_to_name(err));
    return false;
}

static void stop(void) { shut(); }

static void poll(void)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (s_open) s_listened_us += (uint64_t)(now - s_clock_us);
    const bool moved = s_store.session != s_session, quiet = !s_store.count;
    portEXIT_CRITICAL(&s_lock);
    s_clock_us = now;
    if (moved || (!s_open && now >= s_retry_us)) { tune(); return; }
    if (!s_open) return;

    float dbm = NAN;
    const int got = ls_lora_fsk_poll(s_frame, sizeof(s_frame), &dbm);
    if (got > 0) {
        lsw_event_t ev;
        lsw_read(s_profile, s_bytes, s_frame, (size_t)got, &ev);
        memset(s_frame, 0, sizeof(s_frame));        /* only the header's fields are kept */
        portENTER_CRITICAL(&s_lock);
        /* A key may have moved the store on since this frame was taken. */
        if (s_store.session == s_session) lsw_file(&s_store, &ev, tenths(dbm), now / 1000000 + 1);
        portEXIT_CRITICAL(&s_lock);
    }
    if (quiet && now - s_noise_us >= NOISE_US) {
        dbm = NAN;
        const esp_err_t err = ls_lora_rssi_inst(&dbm);
        if (err == ESP_ERR_INVALID_STATE) ls_lora_fsk_receive();   /* out of receive: listen again */
        portENTER_CRITICAL(&s_lock);
        s_noise = err == ESP_OK ? tenths(dbm) : LSW_NO_RSSI;
        s_noise_us = now;
        portEXIT_CRITICAL(&s_lock);
    }
}

void exp_wmbus_live(exp_wmbus_live_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = (exp_wmbus_live_t){
        .profile = s_store.profile, .bytes = s_store.bytes, .open = s_open, .too_long = s_store.too_long,
        .good = s_store.good, .rejected = s_store.rejected, .count = s_store.count,
        .noise = s_noise, .noise_us = s_noise_us, .listened_s = (uint32_t)(s_listened_us / 1000000),
    };
    portEXIT_CRITICAL(&s_lock);
}

bool exp_wmbus_snapshot(lsw_store_t *out, uint32_t *seq)
{
    portENTER_CRITICAL(&s_lock);
    const bool changed = s_store.seq != *seq;
    if (changed) { *out = s_store; *seq = s_store.seq; }
    portEXIT_CRITICAL(&s_lock);
    return changed;
}

static void reset(int profile)
{
    portENTER_CRITICAL(&s_lock);
    lsw_reset(&s_store, profile < 0 ? s_store.profile : profile);
    s_listened_us = 0;
    portEXIT_CRITICAL(&s_lock);
}

void exp_wmbus_set_profile(int profile) { reset(profile < 0 ? LAP_METER_T : profile); }
void exp_wmbus_clear(void) { reset(-1); }

void exp_wmbus_find_size(void)
{
    portENTER_CRITICAL(&s_lock);
    lsw_find_size(&s_store);
    portEXIT_CRITICAL(&s_lock);
}

/* `exp wmbus start 433.92 [mode 0-3]` for our own test meter, `off` to go back. */
static bool configure(int argc, char **argv, char *why, size_t n)
{
    const uint32_t hz = argc ? exp_own_hz(argv[0]) : 0;
    const int mode = argc > 1 ? atoi(argv[1]) : -1;
    if (argc < 1 || argc > 2 || (!hz && strcmp(argv[0], "off")) || mode > 3 || (argc > 1 && mode < 0)) {
        snprintf(why, n, "433.05-434.79 [mode 0-3] for a test meter, or off");
        return false;
    }
    s_own_hz = hz;
    if (mode >= 0) exp_wmbus_set_profile(mode);
    exp_wmbus_clear();
    return true;
}

const ls_experiment_t exp_wmbus = {
    .id = "wmbus",
    .name = "WM-BUS METERS",
    .sub = "European meters, 868 MHz",
    .maturity = LS_EXP_TRYING,
    .needs = "a Wireless M-Bus meter nearby",
    .start = start,
    .stop = stop,
    .poll = poll,
    .configure = configure,
};
