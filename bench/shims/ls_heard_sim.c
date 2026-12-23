/* lap_hear_* and lap_heard on the PC: made-up senders round the position the
 * simulator has, each on its own beat, worked out from the clock alone so the
 * same run gives the same list. Nothing is received.
 *   sensors   an Acurite outside and one in a cellar, a Lacrosse, a water meter
 *   sondes    one RS41 going up and drifting east
 *   collars   two dogs, one circling, one that stops on point
 *   pagers    a POCSAG and a FLEX channel
 *   LoRa      two nodes;  aircraft: one on 978 MHz
 * LSSIM_HEARD=none refuses every start (LAP_RX_EUNSUPPORTED), busy is a board
 * whose owner runs an experiment that apps do not have, newer one that listens
 * for a kind the app was never told of. */
#include "experiments/exp_heard.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint32_t ls_lap_av_now(void);

static int on;                      /* LAP_HEAR_* */
static uint32_t since[LAP_HEAR_KINDS], spent[LAP_HEAR_KINDS];
static bool is(const char *w) { const char *e = getenv("LSSIM_HEARD"); return e && !strcmp(e, w); }
static uint32_t total(int w) { return spent[w] + (on == w ? ls_lap_av_now() - since[w] : 0); }
static void stop(void) { if (on) spent[on] = total(on); on = 0; }
static bool start(int w) { stop(); if (is("none")) return false; on = w; since[w] = ls_lap_av_now(); return true; }

typedef struct { const char *id, *name, *text; uint32_t hz, first, beat; float dbm; } sender_t;
static const sender_t SENDER[] = {
    [0] = { "1A2F", "Acurite tower", "channel 0", 433920000, 400, 1600, -71 },
    [1] = { "07C4", "Acurite tower", "channel 2", 433920000, 900, 1900, -94 },
    [2] = { "92", "LaCrosse TX141", "channel 1", 433920000, 1500, 2700, -83 },
    [3] = { "31477120", "ERT SCM", "meter 48213", 915000000, 2100, 6100, -101 },
    [4] = { "V2140877", "RS41", "11 satellites", 404200000, 800, 1000, -88 },
    [5] = { "3-1", "collar 1", "moving", 0, 600, 2500, -79 },
    [6] = { "3-2", "collar 2", "on point", 0, 1100, 2500, -90 },
    [7] = { "152480000", "POCSAG", "1200N, 14 pages", 152480000, 700, 900, -64 },
    [8] = { "929612500", "FLEX", "1600/2, 0 pages", 929612500, 1300, 1900, -86 },
    [9] = { "a10c44e2", "RIDGE", "SF11, 1840 ms on the air", 906875000, 900, 4000, -108 },
    [10] = { "5be2071f", "", "SF11, 460 ms on the air", 906875000, 2400, 7000, -119 },
    [11] = { "A4F21B", "N412GX", "flying", 978000000, 500, 1000, -82 },
};
static const int8_t KIND[] = { 1, 1, 1, 1, 2, 4, 4, 5, 5, 6, 6, 9 };

static int list(int what, lap_heard_t *out, int max, size_t size)
{
    lap_gps_t g;
    if (!lap_gps(&g) || !g.fix) { g.lat = 42.3601; g.lon = -71.0589; }
    int n = 0;
    for (int i = 0; i < (int)(sizeof(KIND)) && n < max; i++) {
        const sender_t *s = &SENDER[i];
        const uint32_t t = total(KIND[i]);
        if ((what && what != KIND[i]) || t < s->first) continue;
        lap_heard_t *h = (lap_heard_t *)((char *)out + (size_t)n++ * size);
        memset(h, 0, sizeof(*h));
        h->what = (uint8_t)KIND[i];
        h->count = (t - s->first) / s->beat + 1;
        const uint32_t last = s->first + (h->count - 1) * s->beat;
        h->age_ms = t - last + (on == KIND[i] ? 0 : ls_lap_av_now() - since[KIND[i]] - spent[KIND[i]]);
        h->hz = s->hz;
        const float k = (float)last / 1000.0f;
        h->has = LAP_HEARD_LEVEL; h->level_dbm = s->dbm + 3 * sinf(k * 0.7f + (float)i);
        snprintf(h->id, sizeof(h->id), "%s", s->id);
        snprintf(h->name, sizeof(h->name), "%s", s->name);
        snprintf(h->text, sizeof(h->text), "%s", s->text);
        if (i < 3) {
            h->has |= LAP_HEARD_TEMP | LAP_HEARD_BATTERY | (i < 2 ? LAP_HEARD_HUMIDITY : 0);
            h->temp_c = (i == 1 ? 13.4f : 4.2f - (float)i) + 0.6f * sinf(k * 0.05f + (float)i);
            h->humidity = i == 1 ? 71 : 48; h->battery = i == 2 ? 10 : 100;
            if (i == 2) h->humidity = 0;
        } else if (i == 4) {
            h->has |= LAP_HEARD_PLACE | LAP_HEARD_ALT | LAP_HEARD_CLIMB | LAP_HEARD_TEMP;
            h->alt_m = 4100 + 5.1f * k; h->climb_mps = 5.1f; h->temp_c = 15 - h->alt_m * 0.0065f;
            h->lat = g.lat + 0.06 + 0.00002 * k; h->lon = g.lon - 0.11 + 0.00018 * k;
        } else if (i == 5 || i == 6) {
            h->has |= LAP_HEARD_PLACE | LAP_HEARD_BATTERY; h->battery = i == 5 ? 75 : 50;
            const float a = i == 5 ? k * 0.12f : 2.1f;
            h->lat = g.lat + 0.0035 * cosf(a) + (i == 6 ? 0.002 : 0); h->lon = g.lon + 0.0045 * sinf(a);
        } else if (i == 11) {
            h->has |= LAP_HEARD_PLACE | LAP_HEARD_ALT | LAP_HEARD_SPEED | LAP_HEARD_COURSE | LAP_HEARD_CLIMB;
            h->alt_m = 1370; h->speed_mps = 56; h->course_deg = 72; h->climb_mps = -1.5f;
            h->lat = g.lat - 0.03 + 0.00016 * k; h->lon = g.lon - 0.09 + 0.00064 * k;
        }
    }
    return n;
}
static int state(int what, bool *busy, char *text, size_t n)
{
    *busy = false;
    if (is("newer")) { if (text && n) snprintf(text, n, "running 3s"); return 200; }
    if (is("busy")) { if (text && n) text[0] = 0; return -1; }
    if (text && n) {
        const int w = what ? what : on;
        if (w && w == on) snprintf(text, n, "running %us", (unsigned)((ls_lap_av_now() - since[w]) / 1000));
        else snprintf(text, n, "%s", w ? "stopped" : "");
    }
    return on;
}
const exp_heard_api_t exp_heard_api = { start, stop, state, list };
void ls_heard_sim_reset(void) { on = 0; memset(spent, 0, sizeof(spent)); memset(since, 0, sizeof(since)); }
