/* lap_beat: a beat that is there is found from scattered looks, chance and a
   round of looks in step with it are not taken for one. */
#include "lap_beat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad++; } } while (0)
static float dice(void) { return (float)rand() / (float)RAND_MAX; }

/* Looks every 3 ms or so over four seconds; duty of the sender, 0 for none. */
static float look(double sender_hz, double asked_hz, float noise, uint32_t start)
{
    static uint32_t t[4000];
    static float v[4000];
    int n = 0;
    float share = 0;
    for (double s = 0; s < 4; s += 0.0025 + 0.001 * dice(), n++) {
        const double p = s * sender_hz - floor(s * sender_hz);
        t[n] = start + (uint32_t)(s * 1e6);
        v[n] = (sender_hz > 0 && p < 0.45) || dice() < noise;
        share += v[n];
    }
    lap_beat_t b;
    lap_beat_begin(&b, asked_hz);
    for (int i = 0; i < n; i++) lap_beat_add(&b, t[i], v[i], share / (float)n);
    return lap_beat_sure(&b);
}

int main(void)
{
    srand(5);
    float least = 1e9f, most = 0;
    for (int k = 0; k < 40; k++) {
        const float yes = look(60, 60, 0.02f * (float)(k % 20), (uint32_t)k * 199999999u);      /* the clock may wrap */
        if (yes < least) least = yes;
        const float no = fmaxf(fmaxf(look(0, 60, 0.3f, 7), look(50, 60, 0.1f, 7)), look(9.7656, 60, 0, 7));
        if (no > most) most = no;
    }
    printf("there: at least %.0f, not there: at most %.1f\n", least, most);
    CHECK(least > 60 && most < 15);

    /* One frequency always busy, seen every sixth of a tenth of a second: no beat. */
    lap_beat_t b;
    lap_beat_begin(&b, 60);
    for (int i = 0; i < 1200; i++) lap_beat_add(&b, (uint32_t)i * 2778u, i % 6 == 0, i % 6 == 0 ? 1 : 0);
    CHECK(lap_beat_sure(&b) == 0);

    /* The phase: there right after the first look is a turn's first quarter. */
    lap_beat_begin(&b, 10);
    for (int i = 0; i < 1000; i++) { const float p = (float)(i % 100) / 100; lap_beat_add(&b, (uint32_t)i * 1000u, p < 0.5f, 0.5f); }
    CHECK(fabsf(lap_beat_phase(&b) - 0.25f) < 0.01f);
    printf("%d bad\n", bad);
    return bad != 0;
}
