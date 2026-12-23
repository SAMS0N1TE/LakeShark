#include "ls_fox_walk.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float wrap(float d)
{
    d = fmodf(d, 360);
    return d < 0 ? d + 360 : d;
}

float ls_fox_turn(float heading, float bearing)
{
    if (!isfinite(heading) || !isfinite(bearing)) return NAN;
    const float d = wrap(bearing - heading);
    return d > 180 ? d - 360 : d;
}

float ls_fox_sideways(float bearing, float heading)
{
    const float right = wrap(bearing + 90), left = wrap(bearing + 270);
    if (!isfinite(heading)) return right;
    return fabsf(ls_fox_turn(heading, left)) < fabsf(ls_fox_turn(heading, right)) ? left : right;
}

double ls_fox_sidestep(double range_m, float angle)
{
    if (!(range_m > 0) || !(angle > 0) || angle >= 90) return 0;
    return range_m * tan(angle * M_PI / 180);
}

float ls_fox_nearer(float gain_db) { return isfinite(gain_db) ? powf(10, -gain_db / 20) : 1; }

ls_fox_beep_t ls_fox_beep(float level)
{
    if (!(level > 0)) level = 0;
    if (level > 1) level = 1;
    /* 330 Hz to 1320 Hz, two octaves, so equal steps of dB are equal steps
       to the ear; from about one a second to eight. */
    return (ls_fox_beep_t){330.0f * powf(4, level), 45, (int)lroundf(900 * powf(0.09f, level))};
}

size_t ls_fox_beep_pcm(const ls_fox_beep_t *b, int rate, int peak, int16_t *out, size_t cap)
{
    if (!b || !out || rate <= 0) return 0;
    size_t n = (size_t)rate * (size_t)b->ms / 1000;
    if (n > cap) n = cap;
    const size_t fade = (size_t)rate / 125;          /* 8 ms: no click */
    for (size_t i = 0; i < n; i++) {
        float e = 1;
        if (i < fade) e = (float)i / fade;
        if (n - 1 - i < fade) { const float q = (float)(n - 1 - i) / fade; if (q < e) e = q; }
        out[i] = (int16_t)(sinf((float)(2 * M_PI) * b->hz * i / rate) * peak * e);
    }
    return n;
}

void ls_fox_hist_clear(ls_fox_hist_t *h)
{
    memset(h, 0, sizeof(*h));
    for (int i = 0; i < LS_FOX_HIST; i++) h->v[i] = NAN;
}

void ls_fox_hist_add(ls_fox_hist_t *h, float level, int64_t us)
{
    if (!isfinite(level)) return;
    const int64_t sec = us / 1000000;
    if (!h->any || sec - h->sec >= LS_FOX_HIST || h->sec - sec >= LS_FOX_HIST) {
        ls_fox_hist_clear(h);
        h->any = true;
        h->sec = sec;
    }
    if (sec < h->sec - LS_FOX_HIST + 1) return;      /* a late reading from too far back */
    while (h->sec < sec) h->v[++h->sec % LS_FOX_HIST] = NAN;
    float *v = &h->v[sec % LS_FOX_HIST];
    if (!isfinite(*v) || level > *v) *v = level;
}

bool ls_fox_hist_at(const ls_fox_hist_t *h, int64_t us, int ago, float *v)
{
    const int64_t sec = us / 1000000 - ago;
    if (!h->any || ago < 0 || sec < 0 || sec > h->sec || sec <= h->sec - LS_FOX_HIST) return false;
    *v = h->v[sec % LS_FOX_HIST];
    return isfinite(*v);
}
