#include "../ls_experiments.h"
#include "exp_own.h"
#include "../ls_extnodes.h"
#include "atemos_decode.h"
#include "exp_views.h"
#include "esp_attr.h"
#include "ls_location.h"
#include "ls_lora.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const ls_experiment_t exp_atemos;

typedef struct {
    atemos_fix_t fix;
    int64_t heard_us;
    float rssi;
    unsigned good, bad, other;
    uint8_t ch, last_ch;
} view_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static view_t s_v;
static int s_pick;
static uint32_t s_own_hz;       /* our own test signal instead of the channels; 0 none */
/* Every collar heard, with the way it went. Under s_lock. */
static EXT_RAM_BSS_ATTR exp_dog_t s_dog[EXP_DOGS];
static EXT_RAM_BSS_ATTR exp_dogs_view_t s_see;
static bool s_on;
static int64_t s_tune_us;

static void listen(int ch)
{
    if (s_on) ls_lora_fsk_end();
    const uint32_t caps = ls_lora_caps();
    const ls_fsk_cfg_t c = {
        .freq_hz = s_own_hz ? s_own_hz : atemos_channels[ch], .bitrate = 2500, .deviation_hz = 1116,
        .bandwidth_hz = ls_lora_fsk_bw_snap(12000), .sync_word = ATEMOS_SYNC, .sync_bits = 16,
        .payload_bytes = ATEMOS_BODY, .pulse_shape = (caps & LS_LORA_CAP_RX_EXT) ? 0x05 : 0,
    };
    s_on = ls_lora_fsk_begin(&c) == ESP_OK;
    s_tune_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock); s_v.ch = (uint8_t)ch; portEXIT_CRITICAL(&s_lock);
}

static bool start(char *why, size_t n)
{
    portENTER_CRITICAL(&s_lock); memset(&s_v, 0, sizeof(s_v)); portEXIT_CRITICAL(&s_lock);
    listen(s_pick ? s_pick - 1 : 0);
    if (!s_on) snprintf(why, n, "169 MHz FSK listen refused");
    return s_on;
}

static double apart_m(double la, double lo, double lb, double lp)
{
    const double y = (lb - la) * 111194.9, x = (lp - lo) * 111194.9 * cos(la * 0.017453292519943295);
    return sqrt(x * x + y * y);
}

/* File a burst under the collar that sent it. A track point is one that
   moved, or half a minute on; a full track drops every other point. */
static void met(const atemos_fix_t *f, uint8_t ch, float rssi, int64_t now)
{
    static const char *const WHAT[4] = { "parked", "moving", "on point", "treed" };
    int at = -1, old = 0;
    for (int i = 0; i < EXP_DOGS; i++) {
        if (s_dog[i].heard_us && s_dog[i].ch == ch && s_dog[i].addr == f->addr) { at = i; break; }
        if (at < 0 && !s_dog[i].heard_us) at = i;
        if (s_dog[i].heard_us < s_dog[old].heard_us) old = i;
    }
    if (at < 0) at = old;
    exp_dog_t *d = &s_dog[at];
    const bool fresh = !d->heard_us || d->ch != ch || d->addr != f->addr;
    if (fresh) { memset(d, 0, sizeof(*d)); d->ch = ch; d->addr = f->addr; }
    if (fresh || (f->behavior >= 2 && d->behavior != f->behavior)) {
        s_see.events++;
        snprintf(s_see.event, sizeof(s_see.event), fresh ? "Collar %02X heard, %s" : "Collar %02X is %s", f->addr, WHAT[f->behavior]);
    }
    d->behavior = f->behavior;
    d->battery = f->battery;
    d->rate = f->rate;
    d->rssi = rssi;
    d->count++;
    d->heard_us = now;
    if (!f->placed) return;
    d->placed = true;
    d->lat = f->lat;
    d->lon = f->lon;
    if (d->n && now - d->track[d->n - 1].us < 30000000 && apart_m(d->track[d->n - 1].lat, d->track[d->n - 1].lon, f->lat, f->lon) < 8) return;
    if (d->n == EXP_DOG_TRACK) {
        for (int i = 0; i < EXP_DOG_TRACK / 2; i++) d->track[i] = d->track[2 * i];
        d->n = EXP_DOG_TRACK / 2;
    }
    d->track[d->n].lat = f->lat;
    d->track[d->n].lon = f->lon;
    d->track[d->n++].us = now;
}

static void stop(void) { if (s_on) ls_lora_fsk_end(); s_on = false; }

static void poll(void)
{
    uint8_t b[16];
    float rssi = -200.0f;
    const int64_t now = esp_timer_get_time();
    if (ls_lora_fsk_poll(b, sizeof(b), &rssi) == ATEMOS_BODY) {
        double lat = 0, lon = 0;
        atemos_fix_t f;
        /* Asked first: as an argument beside lat and lon it may be asked after they are read. */
        const bool here = ls_location_here(&lat, &lon) != LS_LOC_SRC_NONE;
        const bool ok = atemos_decode(b, here, lat, lon, &f);
        portENTER_CRITICAL(&s_lock);
        const uint8_t ch = s_v.ch;
        if (ok) { s_v.fix = f; s_v.heard_us = now; s_v.rssi = rssi; s_v.last_ch = ch; s_v.good++; met(&f, ch, rssi, now); exp_rate_add(&s_see.rate, now, 10000000, 1); }
        else if (atemos_extended(b)) s_v.other++;
        else s_v.bad++;
        portEXIT_CRITICAL(&s_lock);
        if (ok) {
            ls_extnode_t e = { .src = "GA", .id = (uint32_t)ch << 8 | f.addr, .lat = f.lat, .lon = f.lon,
                               .heard_us = now, .rssi_tenths = (int16_t)(rssi * 10.0f), .has_pos = f.placed };
            snprintf(e.name, sizeof(e.name), "COLLAR %02X", f.addr);
            snprintf(e.short_name, sizeof(e.short_name), "C%02X", f.addr);
            ls_extnode_put(&e);
        }
    }
    if (!s_pick && now - s_tune_us > 6000000 && now - s_v.heard_us > 60000000) listen((s_v.ch + 1) % ATEMOS_NCH);
}

static int lines(char (*out)[LS_EXP_LINE], int max)
{
    static const char *const BEH[4] = { "parked", "moving", "on point", "treed" };
    static const char *const BAT[5] = { "0-10", "11-25", "26-50", "51-75", "76-100" };
    static const char *const EVERY[5] = { "2.5", "5", "10", "30", "120" };
    view_t v;
    portENTER_CRITICAL(&s_lock); v = s_v; portEXIT_CRITICAL(&s_lock);
    const atemos_fix_t *f = &v.fix;
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(out[n++], LS_EXP_LINE, __VA_ARGS__); } while (0)
    LINE("RX CH%d %.4f MHz / 2500 GFSK%s", v.ch + 1, atemos_channels[v.ch] / 1e6, s_pick ? "" : " / AUTO");
    LINE("BURSTS %u / BAD CHECK %u / OTHER %u", v.good, v.bad, v.other);
    if (!v.good) { LINE("Garmin K5/KT15 collars; fixes go to MAP"); return n; }
    LINE("LAST %02X CH%d %llds ago %.0f dBm", f->addr, v.last_ch + 1,
         (long long)((esp_timer_get_time() - v.heard_us) / 1000000), (double)v.rssi);
    if (f->placed) LINE("AT %.5f %.5f / %.1f km", f->lat, f->lon, (double)f->km);
    else LINE("NO PLACE: needs a GPS fix or HOME");
    LINE("%s / battery %s%% / every %s s", BEH[f->behavior], f->battery < 5 ? BAT[f->battery] : "?",
         f->rate < 5 ? EVERY[f->rate] : "?");
#undef LINE
    return n;
}

static void set_pick(int v)
{
    if (v < 0 || v > ATEMOS_NCH) return;
    s_pick = v;
    if (ls_exp_running() == &exp_atemos) ls_exp_start(&exp_atemos);
}

void exp_dogs_view(exp_dogs_view_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_see;
    out->ch = s_v.ch;
    out->good = s_v.good; out->bad = s_v.bad; out->other = s_v.other;
    portEXIT_CRITICAL(&s_lock);
    out->pick = s_pick;
}
int exp_dogs(exp_dog_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < EXP_DOGS && n < max; i++) {
        portENTER_CRITICAL(&s_lock);
        out[n] = s_dog[i];
        portEXIT_CRITICAL(&s_lock);
        if (out[n].heard_us) n++;
    }
    return n;
}
void exp_dogs_channel(int pick) { set_pick(pick); }

static bool configure(int argc, char **argv, char *why, size_t n)
{
    const uint32_t own = argc == 1 ? exp_own_hz(argv[0]) : 0;
    if (own) { s_own_hz = own; set_pick(1); return true; }
    const int v = argc == 1 ? (strcmp(argv[0], "auto") ? atoi(argv[0]) : 0) : -1;
    if (v < 0 || v > ATEMOS_NCH || (v == 0 && strcmp(argv[0], "auto"))) { snprintf(why, n, "channel 1-5 or auto"); return false; }
    s_own_hz = 0;
    set_pick(v);
    return true;
}

static const char *const CH_NAMES[] = { "AUTO", "1 169.4125", "2 169.4250", "3 169.4375", "4 169.4500", "5 169.4625" };
static int o_ch(const ls_opt_t *o) { (void)o; return s_pick; }
static void o_set_ch(const ls_opt_t *o, int v) { (void)o; set_pick(v); }
static const ls_opt_t OPTS[] = {
    { .label = "CHANNEL", .kind = LS_OPT_CYCLE, .names = CH_NAMES, .n = 6, .get = o_ch, .set = o_set_ch },
};

const ls_experiment_t exp_atemos = {
    .id = "atemos", .name = "DOG COLLARS", .sub = "Garmin Atemos / 169.4 MHz / RX only",
    .maturity = LS_EXP_TRYING, .needs = "a Garmin K5 or KT15 collar in range",
    .start = start, .stop = stop, .poll = poll, .lines = lines, .configure = configure,
    .opts = OPTS, .n_opts = 1,
};
