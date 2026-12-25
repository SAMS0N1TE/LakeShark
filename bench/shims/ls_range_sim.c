/* The other board of lap_range_*, made up for the bench: it stands beside
 * this one for twelve seconds, then somebody walks off with it, 1.4 m/s out to
 * 85 m, waits, and comes back. A measurement scatters like the real ones did
 * (0.8 m, now and then 4.7 m too far) round a zero of -5.6 m.
 * LSSIM_RANGE=none: no LR2021; alone: nobody answers; busy: the radio is taken;
 * split: one answer in five 4.4 m too far, as a second pair of boards gave. */
#include "ls_range.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool on;
static unsigned asked, told;
static int64_t t0;
static bool is(const char *s) { const char *e = getenv("LSSIM_RANGE"); return e && !strcmp(e, s); }
static float away(double s)
{
    s = fmod(s, 160);
    return (float)(s < 12 ? 0.3 : s < 72 ? 0.3 + (s - 12) * 1.4 : s < 87 ? 84.3 : s < 147 ? 84.3 - (s - 87) * 1.4 : 0.3);
}
static double rnd(unsigned k) { k = (k ^ 61u) ^ (k >> 16); k *= 9u; k ^= k >> 4; k *= 0x27d4eb2du; k ^= k >> 15; return (double)k / 4294967296.0; }

bool ls_range_supported(void) { return !is("none"); }
esp_err_t ls_range_begin(const ls_range_cfg_t *cfg)
{
    (void)cfg;
    if (is("busy")) return ESP_ERR_INVALID_STATE;
    on = true; asked = told = 0; t0 = esp_timer_get_time();
    return ESP_OK;
}
esp_err_t ls_range_ask(ls_range_hit_t *out)
{
    if (!on) return ESP_ERR_INVALID_STATE;
    asked++;
    const float d = away((double)(esp_timer_get_time() - t0) / 1e6);
    if (is("alone") || rnd(asked * 7) < 0.03) return ESP_ERR_TIMEOUT;
    const double noise = sqrt(-2 * log(rnd(asked * 3 + 1) + 1e-9)) * cos(6.2831853 * rnd(asked * 5 + 2)) * 0.8 + (rnd(asked * 11 + 3) < (is("split") ? 0.2 : 0.026) ? is("split") ? 4.4 : 4.7 : 0);
    out->counts = (int32_t)lround((d + noise - 5.6) / (double)LS_RANGE_M_PER_COUNT);
    out->rssi_dbm = -52 - 20 * log10f(d < 1 ? 1 : d);
    return ESP_OK;
}
unsigned ls_range_answered(void)
{
    if (!on || is("alone")) return 0;
    const unsigned due = (unsigned)(esp_timer_get_time() / 210000);
    const unsigned k = told ? due - told : 0;
    told = due;
    return k > 1 ? 1 : k;
}
void ls_range_end(void) { on = false; }
