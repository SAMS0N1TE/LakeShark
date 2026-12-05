/* A radio's crystal warms while it sends (`lrb heat`), and the TX grid.

   Radio B's carrier climbs from each key-up and falls back while it is
   off. HackRF at 903 MHz (seven key-ups, 1..120 s apart, 2..12 s
   long): three heat states that cool as fast as they heat fit every 50 ms
   window to 0.31 Hz rms:
       27.1 Hz tau 0.32 s + 18.8 Hz tau 2.42 s + 31.3 Hz tau 26.8 s.
   A key-up 2 s after a 12 s carrier starts +18 Hz warm, 11..16 s after a
   6 s one +8..10 Hz, 60 s after an FT8 frame ~1 Hz. (The older fit from A's
   ears, 25.0 tau 0.44 + 27.2 tau 5.46 with 60 s cooling, would take ~30 Hz
   off a key-up 5 s after the last; B's own carrier showed +3. A's +28 Hz
   "warm start" a minute later was A's receiver, not B.)

   One model a radio, shared by everything that keys it: lrb_fmtx (FM,
   APRS, P25, voice, FT8) and the I/Q stream (SSB, PSK, gw, xp). Each heat
   state rises toward 1 with its time constant while the radio is keyed and
   falls toward 0 with its cooling constant (the same, unless `lrb heat
   cool` says otherwise); the carrier is off by hz x sum(p x) ppm. The
   amplitudes are kept in ppm on the guess that the crystal is what moves.
   Radio A's model is empty until someone measures it. */
#include "lrb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define NS LRB_HEAT_N

typedef struct {
    bool init;
    bool on;
    bool keyed;
    float p[NS], tau[NS];   /* ppm and heating time constant (s) of each state */
    float c[NS];            /* cooling time constants (s) */
    float x[NS];            /* heat at t: 0 cold, 1 settled */
    int64_t t;              /* when x was brought up to date (0: never) */
    int64_t t_off;          /* the last key-down (0: never sent) */
} heat_t;

static EXT_RAM_BSS_ATTR heat_t s_h[2];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/* B, HackRF fit at 903.0 MHz: 27.08 / 18.80 / 31.27 Hz */
static const float B_PPM[NS] = { 27.08f / 903.0f, 18.80f / 903.0f, 31.27f / 903.0f };
static const float B_TAU[NS] = { 0.32f, 2.42f, 26.84f };

static heat_t *heat(int radio)
{
    heat_t *h = &s_h[radio ? 1 : 0];
    if (!h->init) {
        h->init = true;
        for (int i = 0; i < NS; i++) {
            h->tau[i] = h->c[i] = B_TAU[i];
            h->p[i] = radio ? B_PPM[i] : 0.0f;
        }
        h->on = radio != 0;
    }
    return h;
}

static float drift_ppm(const heat_t *h)
{
    float d = 0.0f;
    for (int i = 0; i < NS; i++) d += h->p[i] * h->x[i];
    return d;
}

static void advance(heat_t *h, int64_t now)
{
    if (!h->t) { h->t = now; return; }
    const float dt = (float)(now - h->t) * 1e-6f;
    if (dt <= 0.0f) return;
    for (int i = 0; i < NS; i++) {
        if (h->keyed) h->x[i] = 1.0f - (1.0f - h->x[i]) * expf(-dt / h->tau[i]);
        else h->x[i] *= expf(-dt / h->c[i]);
    }
    h->t = now;
}

void lrb_heat_key(int radio, bool keyed)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    heat_t *h = heat(radio);
    advance(h, now);
    if (h->keyed && !keyed) h->t_off = now;
    h->keyed = keyed;
    portEXIT_CRITICAL(&s_mux);
}

float lrb_heat_hz(int radio, uint32_t hz)
{
    const int64_t now = esp_timer_get_time();
    float d = 0.0f;
    portENTER_CRITICAL(&s_mux);
    heat_t *h = heat(radio);
    if (h->on) {
        advance(h, now);
        d = drift_ppm(h) * (float)hz * 1e-6f;
    }
    portEXIT_CRITICAL(&s_mux);
    return d;
}

void lrb_heat_fit(int radio, uint32_t hz, int n, const float *a_hz, const float *tau)
{
    if (!hz || n < 1 || n > NS) return;
    for (int i = 0; i < n; i++)
        if (tau[i] <= 0.0f) return;
    portENTER_CRITICAL(&s_mux);
    heat_t *h = heat(radio);
    advance(h, esp_timer_get_time());   /* the heat so far under the old time constants */
    for (int i = 0; i < NS; i++) {
        h->p[i] = i < n ? a_hz[i] / ((float)hz * 1e-6f) : 0.0f;
        if (i < n) h->tau[i] = h->c[i] = tau[i];
    }
    portEXIT_CRITICAL(&s_mux);
}

void lrb_heat_get(int radio, uint32_t hz, lrb_heat_info_t *o)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    heat_t *h = heat(radio);
    advance(h, now);
    o->on = h->on;
    o->keyed = h->keyed;
    for (int i = 0; i < NS; i++) {
        o->a_hz[i] = h->p[i] * (float)hz * 1e-6f;
        o->tau[i] = h->tau[i];
        o->c[i] = h->c[i];
        o->x[i] = h->x[i];
    }
    o->idle_s = (!h->keyed && h->t_off) ? (float)(now - h->t_off) * 1e-6f : -1.0f;
    o->hz = drift_ppm(h) * (float)hz * 1e-6f;
    portEXIT_CRITICAL(&s_mux);
}

void lrb_heat_set_cool(int radio, int state, float c)
{
    if (state < 0 || state >= NS || c <= 0.0f) return;
    portENTER_CRITICAL(&s_mux);
    heat_t *h = heat(radio);
    advance(h, esp_timer_get_time());
    h->c[state] = c;
    portEXIT_CRITICAL(&s_mux);
}

static void set_on(int radio, bool on)
{
    portENTER_CRITICAL(&s_mux);
    heat(radio)->on = on;
    portEXIT_CRITICAL(&s_mux);
}

/* The LR2021 transmits on floor(word / 128) x 128, word = Hz x 2^20 / 1e6:
   lines 1e6 / 8192 = 122.07 Hz apart (HackRF). The tune for the
   line nearest hz: hz itself when it already floors to that line, else a
   whole Hz that lands 1..2 words above the line (safe whether the chip
   floors or rounds the Hz). *line_hz gets the line. */
uint32_t lrb_tx_grid(uint32_t hz, double *line_hz)
{
    const uint64_t k_floor = (uint64_t)hz * 128u / 15625u;
    const uint64_t k = ((uint64_t)hz * 256u + 15625u) / 31250u;   /* round(hz x 128 / 15625) */
    if (line_hz) *line_hz = (double)k * 15625.0 / 128.0;
    if (k == k_floor) return hz;
    return (uint32_t)(k * 15625u / 128u) + 2u;
}

static void print_one(int radio, uint32_t hz)
{
    lrb_heat_info_t o;
    lrb_heat_get(radio, hz, &o);
    printf("lrb heat %c: %s at %.3f MHz:", radio ? 'B' : 'A', o.on ? "on" : "off", hz / 1e6);
    for (int k = 0; k < NS; k++)
        if (o.a_hz[k] != 0.0f) printf(" %s%.1f Hz tau %.2f s (cools %.2f s)", k ? "+ " : "", (double)o.a_hz[k], (double)o.tau[k], (double)o.c[k]);
    printf("\n");
    if (o.keyed) printf("    keyed; heat %.2f / %.2f / %.2f: %+.1f Hz now\n", (double)o.x[0], (double)o.x[1], (double)o.x[2], (double)o.hz);
    else if (o.idle_s >= 0)
        printf("    heat %.2f / %.2f / %.2f, %.0f s since it sent: a key-up now starts at %+.1f Hz\n", (double)o.x[0], (double)o.x[1],
               (double)o.x[2], (double)o.idle_s, (double)o.hz);
    else printf("    not sent since boot: a key-up starts cold\n");
}

/* lrb heat [a|b] [on|off|reset|cool T1 T2 [T3]|set A1 T1 [A2 T2 [A3 T3]]] [at MHz]: A in Hz at that MHz (915) */
int lrb_heat_command(int argc, char **argv)
{
    int radio = 1, i = 2;
    uint32_t hz = 915000000u;
    if (i < argc && (!strcmp(argv[i], "a") || !strcmp(argv[i], "b"))) radio = argv[i++][0] == 'b';
    if (argc >= i + 2 && !strcmp(argv[argc - 2], "at")) {
        const double mhz = strtod(argv[argc - 1], NULL);
        if (mhz > 0.0) hz = (uint32_t)llround(mhz * 1e6);
        argc -= 2;
    }
    if (i < argc) {
        const char *op = argv[i];
        if (!strcmp(op, "on") || !strcmp(op, "off")) set_on(radio, !strcmp(op, "on"));
        else if (!strcmp(op, "reset")) {
            portENTER_CRITICAL(&s_mux);
            heat_t *h = heat(radio);
            for (int k = 0; k < NS; k++) h->x[k] = 0.0f;
            h->t = 0; h->t_off = 0;
            portEXIT_CRITICAL(&s_mux);
        } else if (!strcmp(op, "cool") && i + 1 < argc) {
            for (int k = 0; k < NS && i + 1 + k < argc; k++) lrb_heat_set_cool(radio, k, strtof(argv[i + 1 + k], NULL));
        } else if (!strcmp(op, "set") && i + 2 < argc && (argc - i - 1) % 2 == 0 && (argc - i - 1) / 2 <= NS) {
            float a[NS], t[NS];
            const int n = (argc - i - 1) / 2;
            for (int k = 0; k < n; k++) { a[k] = strtof(argv[i + 1 + 2 * k], NULL); t[k] = strtof(argv[i + 2 + 2 * k], NULL); }
            lrb_heat_fit(radio, hz, n, a, t);
        } else {
            printf("lrb heat [a|b] [on|off|reset|cool T1 T2 [T3]|set A1 T1 [A2 T2 [A3 T3]]] [at MHz]\n");
            return 1;
        }
    }
    print_one(radio, hz);
    return 0;
}
