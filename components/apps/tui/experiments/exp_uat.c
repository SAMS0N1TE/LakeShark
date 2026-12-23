/* UAT 978: one hardware sync at a time. By default it listens for the
   aircraft downlink all the time: no window changes, so nothing is lost to a
   retune and every frame on the air can be caught. LISTEN DOWN + UPLINK
   alternates equal one-second downlink and uplink windows and shows the
   listening time of each. Downlink always reads 48 bytes, a long frame's
   length: uat_frame_decode tries long and falls back to the first 30 bytes as
   basic, so neither kind is cut short. The uplink is only a prefix capture
   because a 432-byte payload exceeds the session API's 255-byte limit. */
#include "../ls_experiments.h"
#include "uat_decode.h"
#include "exp_views.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "ls_lora.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR struct {
    uint32_t sync[2], valid[2], bad, corrected, errors;
    uint64_t listen_us[2];
    float rssi[2], peak;
    bool have[2], have_peak;
    int window;
    bool active;
    uat_fix_t fix;
    bool have_fix;
} s;
static EXT_RAM_BSS_ATTR uint8_t raw[48];
/* Every aircraft heard. Under the lock. */
static EXT_RAM_BSS_ATTR exp_uat_plane_t s_plane[EXP_UAT_MAX];
static EXT_RAM_BSS_ATTR exp_rate_t s_rate;
static uint32_t s_met;
static char s_last[12];
static bool s_started;
static void met(const uat_fix_t *f, float dbm, int64_t now)
{
    int at = -1, old = 0;
    for (int i = 0; i < EXP_UAT_MAX; i++) {
        if (s_plane[i].count && s_plane[i].address == f->address) { at = i; break; }
        if (at < 0 && !s_plane[i].count) at = i;
        if (s_plane[i].heard_us < s_plane[old].heard_us) old = i;
    }
    if (at < 0) { at = old; s_plane[at].count = 0; }
    exp_uat_plane_t *p = &s_plane[at];
    if (!p->count) { memset(p, 0, sizeof(*p)); p->address = f->address; s_met++; }
    p->count++;
    p->heard_us = now;
    p->rssi = dbm;
    if (f->callsign[0]) memcpy(p->call, f->callsign, sizeof(p->call));
    if (p->call[0]) snprintf(s_last, sizeof(s_last), "%s", p->call);
    else snprintf(s_last, sizeof(s_last), "%06lX", (unsigned long)p->address);
    p->airground = f->airground;
    if (f->altitude_valid) { p->has_alt = true; p->alt_ft = f->altitude; }
    if (f->velocity_valid) {
        p->has_speed = true;
        p->mph = 1.150779f * sqrtf((float)(f->ns_velocity * f->ns_velocity + f->ew_velocity * f->ew_velocity));
        const float c = atan2f((float)f->ew_velocity, (float)f->ns_velocity) * 57.29578f;
        p->course = c < 0 ? c + 360 : c;
    }
    if (f->vert_rate_valid) { p->has_climb = true; p->fpm = f->vert_rate; }
    if (!f->position) return;
    p->placed = true;
    p->lat = f->lat;
    p->lon = f->lon;
    if (p->n && now - p->track[p->n - 1].us < 5000000) return;
    if (p->n == EXP_UAT_TRACK) { memmove(&p->track[0], &p->track[1], sizeof(p->track[0]) * (EXP_UAT_TRACK - 1)); p->n--; }
    p->track[p->n].lat = f->lat;
    p->track[p->n].lon = f->lon;
    p->track[p->n++].us = now;
}
static int64_t changed, last, read_at;
extern const ls_experiment_t exp_uat;
static const char *const LISTENS[] = {"DOWNLINK", "DOWN + UPLINK"};
static unsigned s_listen;          /* 0 downlink only, 1 both in turn */
static esp_err_t tune(int window)
{
    const ls_fsk_cfg_t cfg = {.freq_hz = 978000000,
                              .bitrate = 1041667,
                              .deviation_hz = 312500,
                              .bandwidth_hz = 2222222,
                              .sync_word = window ? ~0xACDDA4E2u : 0xACDDA4E2u,
                              .sync_bits = 32,
                              .payload_bytes = 48,
                              .preamble_bits = 8,
                              .rssi_at_sync = true};
    return ls_lora_fsk_begin(&cfg);
}
static bool start(char *why, size_t n)
{
    /* 978 MHz is past the SX126x's 960; only a part that listens wide can open it. */
    if (!(ls_lora_caps() & LS_LORA_CAP_FSK) || !ls_lora_rx_range_ok(ls_lora_caps(), 978000000u, 978000000u)) {
        snprintf(why, n, "%s", LS_EXP_NEEDS_LR2021);
        return false;
    }
    portENTER_CRITICAL(&lock);
    memset(&s, 0, sizeof(s));
    memset(s_plane, 0, sizeof(s_plane));
    memset(&s_rate, 0, sizeof(s_rate));
    s_met = 0;
    s_started = true;
    portEXIT_CRITICAL(&lock);
    esp_err_t e = tune(0);
    if (e != ESP_OK) {
        ls_lora_fsk_end();
        snprintf(why, n, "UAT FSK: %s", esp_err_to_name(e));
        return false;
    }
    portENTER_CRITICAL(&lock);
    s.active = true;
    portEXIT_CRITICAL(&lock);
    last = changed = read_at = esp_timer_get_time();
    return true;
}
static void stop(void)
{
    ls_lora_fsk_end();
    portENTER_CRITICAL(&lock);
    s.active = false;
    portEXIT_CRITICAL(&lock);
}
static void poll(void)
{
    int64_t now = esp_timer_get_time();
    int polarity = s.window;
    portENTER_CRITICAL(&lock);
    if (s.active) s.listen_us[polarity] += (uint64_t)(now - last);
    portEXIT_CRITICAL(&lock);
    last = now;
    if (s.active)
        for (int drain = 0; drain < 8; drain++) {
            float dbm = NAN;
            int n = ls_lora_fsk_poll(raw, sizeof(raw), &dbm);
            if (n < 0) {
                portENTER_CRITICAL(&lock);
                s.errors++;
                portEXIT_CRITICAL(&lock);
                break;
            }
            if (!n) break;
            uat_fix_t fix;
            int errors = 0;
            bool valid = !polarity && uat_frame_decode(raw, n, &fix, &errors);
            portENTER_CRITICAL(&lock);
            s.sync[polarity]++;
            if (isfinite(dbm)) {
                s.rssi[polarity] = dbm;
                s.have[polarity] = true;
            }
            if (!polarity) {
                if (valid) {
                    s.valid[fix.type != 0]++;
                    s.corrected += errors;
                    s.fix = fix;
                    s.have_fix = true;
                    exp_rate_add(&s_rate, now, 1000000, 1);
                    met(&fix, dbm, now);
                } else
                    s.bad++;
            }
            portEXIT_CRITICAL(&lock);
        }
    if (s.active && now - read_at >= 2000) {
        float dbm;
        if (ls_lora_rssi_inst(&dbm) == ESP_OK && isfinite(dbm)) {
            portENTER_CRITICAL(&lock);
            if (!s.have_peak || dbm > s.peak) {
                s.peak = dbm;
                s.have_peak = true;
            }
            portEXIT_CRITICAL(&lock);
        }
        read_at = now;
    }
    if (s_listen && now - changed >= 1000000) {
        ls_lora_fsk_end();
        int next = !s.window;
        esp_err_t e = tune(next);
        portENTER_CRITICAL(&lock);
        s.window = next;
        s.active = e == ESP_OK;
        if (e != ESP_OK) s.errors++;
        portEXIT_CRITICAL(&lock);
        changed = last = esp_timer_get_time();
    }
}
void exp_uat_view(exp_uat_view_t *o)
{
    memset(o, 0, sizeof(*o));
    portENTER_CRITICAL(&lock);
    o->started = s_started; o->running = s.active; o->uplink = s.window != 0; o->have_peak = s.have_peak;
    memcpy(o->sync, s.sync, sizeof(o->sync));
    memcpy(o->valid, s.valid, sizeof(o->valid));
    memcpy(o->listen_us, s.listen_us, sizeof(o->listen_us));
    o->bad = s.bad; o->corrected = s.corrected; o->errors = s.errors; o->peak = s.peak; o->met = s_met;
    o->rate = s_rate;
    memcpy(o->last, s_last, sizeof(o->last));
    portEXIT_CRITICAL(&lock);
    o->both = s_listen != 0;
}
int exp_uat_planes(exp_uat_plane_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < EXP_UAT_MAX && n < max; i++) {
        portENTER_CRITICAL(&lock);
        out[n] = s_plane[i];
        portEXIT_CRITICAL(&lock);
        if (out[n].count) n++;
    }
    return n;
}
static int lines(char (*out)[LS_EXP_LINE], int max)
{
    uint32_t sync[2], valid[2], bad, corrected, errors;
    uint64_t listen[2];
    float rssi[2], peak;
    bool have[2], have_peak, have_fix;
    int window;
    uat_fix_t fix;
    portENTER_CRITICAL(&lock);
    memcpy(sync, s.sync, sizeof(sync));
    memcpy(valid, s.valid, sizeof(valid));
    memcpy(listen, s.listen_us, sizeof(listen));
    memcpy(rssi, s.rssi, sizeof(rssi));
    memcpy(have, s.have, sizeof(have));
    bad = s.bad;
    corrected = s.corrected;
    errors = s.errors;
    peak = s.peak;
    have_peak = s.have_peak;
    window = s.window;
    fix = s.fix;
    have_fix = s.have_fix;
    portEXIT_CRITICAL(&lock);
    int n = 0;
    if (n < max) LS_SNPUTS(t_exp_uat_978_mhz_1_041667, out[n++], LS_EXP_LINE, "978 MHz 1.041667 Mbps FSK  +/-312.5 kHz");
    if (n < max) {
        if (s_listen) snprintf(out[n++], LS_EXP_LINE, "WINDOW %s 48B / 1s", window ? "uplink prefix" : "downlink");
        else snprintf(out[n++], LS_EXP_LINE, "WINDOW downlink 48B, all the time");
    }
    for (int p = 0; p < 2 && n < max; p++)
        LS_SNPRINTF(t_exp_uat_s_sync_lu_listen, out[n++], LS_EXP_LINE, "%s SYNC %lu  listen %.1fs", p ? "UP" : "DN", (unsigned long)sync[p],
                 listen[p] / 1e6);
    for (int p = 0; p < 2 && n < max; p++) {
        if (have[p])
            LS_SNPRINTF(t_exp_uat_s_sync_rssi_0f, out[n++], LS_EXP_LINE, "%s sync RSSI %.0f dBm", p ? "UP" : "DN", (double)rssi[p]);
        else
            snprintf(out[n++], LS_EXP_LINE, "%s sync RSSI --", p ? "UP" : "DN");
    }
    if (n < max)
        LS_SNPRINTF(t_exp_uat_rs_basic_lu_long, out[n++], LS_EXP_LINE, "RS basic %lu long %lu bad %lu", (unsigned long)valid[0],
                 (unsigned long)valid[1], (unsigned long)bad);
    if (n < max)
        LS_SNPRINTF(t_exp_uat_corrected_lu_symbols_radio, out[n++], LS_EXP_LINE, "Corrected %lu symbols; radio errors %lu", (unsigned long)corrected,
                 (unsigned long)errors);
    if (n < max) {
        if (have_peak)
            LS_SNPRINTF(t_exp_uat_rssi_sampled_peak_0f, out[n++], LS_EXP_LINE, "RSSI sampled peak %.0f dBm", (double)peak);
        else
            LS_SNPUTS(t_exp_uat_rssi_sampled_peak, out[n++], LS_EXP_LINE, "RSSI sampled peak --");
    }
    if (n < max) {
        if (have_fix)
            LS_SNPRINTF(t_exp_uat_address_06lx_qualifier_u, out[n++], LS_EXP_LINE, "ADDRESS %06lX qualifier %u type %u", (unsigned long)fix.address,
                     fix.qualifier, fix.type);
        else
            LS_SNPUTS(t_exp_uat_address_awaiting_valid_rs, out[n++], LS_EXP_LINE, "ADDRESS -- (awaiting valid RS frame)");
    }
    if (n < max) {
        if (have_fix && fix.position)
            LS_SNPRINTF(t_exp_uat_position_5f_5f, out[n++], LS_EXP_LINE, "POSITION %+.5f %+.5f", fix.lat, fix.lon);
        else
            snprintf(out[n++], LS_EXP_LINE, "POSITION --");
    }
    if (n < max) LS_SNPUTS(t_exp_uat_32_bit_sync_capture, out[n++], LS_EXP_LINE, "32-bit sync capture counts; uplink prefix only");
    return n;
}
static bool configure(int argc, char **argv, char *why, size_t n)
{
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "down")) s_listen = 0;
        else if (!strcmp(argv[i], "both")) s_listen = 1;
        else { snprintf(why, n, "args: down|both"); return false; }
    }
    return true;
}
static int get(const ls_opt_t *o) { (void)o; return (int)s_listen; }
static void set(const ls_opt_t *o, int v)
{
    if (v < 0 || v >= o->n) return;
    s_listen = (unsigned)v;
    if (ls_exp_running() == &exp_uat) ls_exp_start(&exp_uat);
}
static const ls_opt_t OPTS[] = {
    {.label = "LISTEN", .kind = LS_OPT_CYCLE, .names = LISTENS, .n = 2, .get = get, .set = set},
};
const ls_experiment_t exp_uat = {.id = "uat",
                                 .name = "UAT 978",
                                 .sub = "978 MHz ADS-B RS checks and sync diagnostics",
                                 .maturity = LS_EXP_TRYING,
                                 .lr2021_only = true,
                                 .needs = "UAT aircraft or a ground station near",
                                 .start = start,
                                 .stop = stop,
                                 .poll = poll,
                                 .lines = lines,
                                 .configure = configure,
                                 .opts = OPTS,
                                 .n_opts = 1};
