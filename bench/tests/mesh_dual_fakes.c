#include <string.h>
#include "ls_radios.h"

bool t_b_present = true;
int t_b_configs, t_b_receives, t_b_sends, t_b_parks;
ls_lora_cfg_t t_b_cfg;
static bool b_valid, b_rx;

void t_b_reset(void)
{
    t_b_present = true;
    t_b_configs = t_b_receives = t_b_sends = t_b_parks = 0;
    memset(&t_b_cfg, 0, sizeof(t_b_cfg));
    b_valid = b_rx = false;
}

static esp_err_t b_configure(const ls_lora_cfg_t *c) { t_b_cfg = *c; b_valid = true; b_rx = false; t_b_configs++; return ESP_OK; }
static const ls_lora_cfg_t *b_cfg(void) { return b_valid ? &t_b_cfg : NULL; }
static esp_err_t b_receive(void) { b_rx = true; t_b_receives++; return ESP_OK; }
static bool b_is_rx(void) { return b_rx; }
static bool b_no(void) { return false; }
static bool b_yes(void) { return true; }
static esp_err_t b_send(const uint8_t *d, size_t n) { (void)d; (void)n; b_rx = false; t_b_sends++; return ESP_OK; }
static int b_poll(uint8_t *b, size_t m, float *r, float *s) { (void)b; (void)m; (void)r; (void)s; return 0; }
static esp_err_t b_rssi(float *d) { *d = -120; return ESP_OK; }
static uint32_t b_air(int n) { return (uint32_t)n; }
static esp_err_t b_park(void) { b_rx = false; t_b_parks++; return ESP_OK; }
static bool b_present(void) { return t_b_present; }
static const char *b_chip(void) { return "LR2021"; }

const ls_radio_lora_t lrb_mesh_ops = {
    .configure = b_configure, .cfg = b_cfg, .receive = b_receive, .is_receiving = b_is_rx,
    .is_transmitting = b_no, .send = b_send, .send_done = b_yes, .poll = b_poll, .rssi_inst = b_rssi,
    .airtime_ms = b_air, .park = b_park, .present = b_present, .chip_name = b_chip, .fsk_active = b_no,
    .modes_active = b_no, .ook_active = b_no, .scanning = b_no,
};

bool lrb_ready(void) { return t_b_present; }
bool lrb_uat_running(void) { return false; }
