/* A Meshnology W16 for the simulator's square face: LSSIM_W16=1 plugs one in.
   A made-up 902-928 MHz, or whatever span is asked for: noise, two steady
   carriers and a hopper. LSSIM_W16=tv: LAKE TV has it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "w16_spec.h"

static uint32_t s_lo, s_hi, s_serial;
static int64_t s_at;
bool ls_w16_present(void) { return getenv("LSSIM_W16") != NULL; }
w16_spec_state_t ls_w16_spec_ask(uint32_t lo, uint32_t hi)
{
    if (!strcmp(getenv("LSSIM_W16"), "tv")) return W16_SPEC_WAIT_TV;
    s_lo = lo; s_hi = hi;
    return W16_SPEC_RUNNING;
}
void ls_w16_spec_stop(void) { }
bool ls_w16_spec_read(w16_spec_row_t *o, uint32_t last)
{
    static uint32_t seed = 7;
    const int64_t now = esp_timer_get_time();
    if (last == s_serial && last && now - s_at < 60000) return false;
    s_at = now;
    memset(o, 0, sizeof(*o));
    if (getenv("LSSIM_RECEIVER") && !last)
        printf("lssim: W16 pass center %u\n", (unsigned)(s_lo+(s_hi-s_lo)/2));
    o->lo_hz = s_lo; o->hi_hz = s_hi; o->serial = ++s_serial; o->pass_ms = 740;
    for (int i = 0; i < W16_SPEC_BINS; i++) { seed = seed * 1103515245u + 12345u; o->db[i] = (int16_t)(-104 + (int)(seed >> 16) % 7); }
    o->db[34] = -71; o->db[35] = -78; o->db[88] = -84;
    const int hop = (int)(s_serial * 37 % 118) + 4;
    o->db[hop] = -58; o->db[hop + 1] = -62;
    return true;
}
