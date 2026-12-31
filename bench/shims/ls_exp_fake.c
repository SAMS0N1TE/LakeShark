/* The board under ls_experiments for the simulator and the screen tests:
   a socket that is always free, no worker task (whoever waits, or the
   simulator's frame loop, services the request), and a LoRa chip whose FSK
   and OOK sessions open and whose RSSI is a made-up carrier near -100 dBm, so
   the experiment pages have numbers to lay out. */
#include <stdlib.h>
#include "ls_experiments.h"
#include "ls_lora.h"

#include <string.h>

/* The simulator can put something on the air (tools/lssim_exp_air.h). */
#ifdef LSSIM_AIR
#include "../tools/lssim_exp_air.h"
#define AIR(x) do { if (air_on()) { x; } } while (0)
#else
#define AIR(x) do { } while (0)
#endif

const char *ls_exp_hw_radio_busy(void) { return NULL; }
bool ls_exp_hw_radio_take(void) { return true; }
void ls_exp_hw_radio_give(void) { }
bool ls_exp_hw_wake(void) { return false; }

static bool s_fsk;
/* A LoRa configuration, which a sweep wants to hand the part back to. */
static ls_lora_cfg_t s_lora_cfg;
static bool s_lora_cfg_set;
const ls_lora_cfg_t *ls_lora_cfg(void) { return s_lora_cfg_set ? &s_lora_cfg : NULL; }
void ls_lora_cfg_default(ls_lora_cfg_t *out) { memset(out, 0, sizeof(*out)); out->freq_hz = 910525000u; }
esp_err_t ls_lora_configure(const ls_lora_cfg_t *cfg) { s_lora_cfg = *cfg; s_lora_cfg_set = true; return ESP_OK; }
static unsigned s_reads;

uint32_t ls_lora_caps(void)
{
    if (getenv("LSSIM_LR_FALLS") || getenv("LSSIM_LR_CHIP")) return LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_RSSI_INST | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5 | LS_LORA_CAP_RX_EXT;
    /* With signals in the air it is an LR2021, which hears past 960 MHz. */
    AIR(return LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_RSSI_INST | LS_LORA_CAP_MODES_RX | LS_LORA_CAP_FSK_STREAM | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_WIDE_RX_BW | LS_LORA_CAP_OOK_RX);
    return LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_RSSI_INST | LS_LORA_CAP_MODES_RX | LS_LORA_CAP_FSK_STREAM |
           (getenv("LSSIM_LORA_ROM") ? LS_LORA_CAP_CHIP_PROGRAMS : 0);
}
uint32_t ls_lora_fsk_bw_snap(uint32_t hz) { return hz; }
static int s_fsk_bytes;
esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *cfg) { s_fsk_bytes = cfg->payload_bytes; s_fsk = true; AIR(air_fsk_begin(cfg)); return ESP_OK; }
esp_err_t ls_lora_fsk_end(void) { s_fsk = false; AIR(air_end()); return ESP_OK; }
esp_err_t ls_lora_fsk_receive(void) { return s_fsk ? ESP_OK : ESP_ERR_INVALID_STATE; }
esp_err_t ls_lora_fsk_retune(uint32_t hz) { (void)hz; AIR(air_fsk_retune(hz)); return s_fsk ? ESP_OK : ESP_ERR_INVALID_STATE; }
/* LSSIM_FSK="-763:0e443a...;-801:...": what arrives after sync, a frame a
   poll, each with its level in tenths of a dBm. Like the chips, the session
   hands over its fixed length whatever was sent. */
static int scripted(uint8_t *buf, size_t size, float *rssi_dbm)
{
    static const char *at;
    static bool asked;
    if (!asked) { asked = true; at = getenv("LSSIM_FSK"); }
    if (!at || !*at || !s_fsk || (size_t)s_fsk_bytes > size) return 0;
    char *hex;
    *rssi_dbm = (float)strtol(at, &hex, 10) / 10;
    memset(buf, 0, (size_t)s_fsk_bytes);
    if (*hex == ':') hex++;
    for (int i = 0; *hex && *hex != ';'; i++) {
        char two[3] = { hex[0], hex[1], 0 };
        if (i < s_fsk_bytes) buf[i] = (uint8_t)strtoul(two, NULL, 16);
        hex += hex[1] ? 2 : 1;
    }
    at = *hex ? hex + 1 : hex;
    return s_fsk_bytes;
}
int ls_lora_fsk_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    AIR(return air_fsk_poll(buf, size, rssi_dbm));
    return scripted(buf, size, rssi_dbm);
}

/* LR433's OOK sessions open and hear nothing. */
static bool s_ook;
esp_err_t ls_lora_ook_begin(const ls_ook_cfg_t *cfg) { (void)cfg; s_ook = true; AIR(air_ook_begin(cfg)); return ESP_OK; }
int ls_lora_ook_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    (void)buf; (void)size; (void)rssi_dbm;
    AIR(return s_ook ? air_ook_poll(buf, size, rssi_dbm) : -1);
    return s_ook ? 0 : -1;
}
esp_err_t ls_lora_ook_end(void) { s_ook = false; AIR(air_end()); return ESP_OK; }
bool ls_lora_ook_active(void) { return s_ook; }

esp_err_t ls_lora_rssi_inst(float *dbm)
{
    AIR(if (s_fsk || s_ook) { *dbm = air_level(); return ESP_OK; });
    if (!s_fsk) return ESP_ERR_INVALID_STATE;
    static const float WOBBLE[8] = { 0.0f, 1.5f, -2.0f, 3.5f, -1.0f, 0.5f, -3.0f, 2.0f };
    *dbm = -101.0f + WOBBLE[s_reads++ % 8];
    return ESP_OK;
}

/* The simulator's LoRa chip is the SX1262, unless a case asks for the
   LR2021 to see what only that part offers. */
static ls_lora_chip_t s_chip = LS_LORA_CHIP_SX126X;
void ls_exp_fake_lora_chip(ls_lora_chip_t chip) { s_chip = chip; }
ls_lora_chip_t ls_lora_chip(void) { AIR(return LS_LORA_CHIP_LR20XX); return s_chip; }
