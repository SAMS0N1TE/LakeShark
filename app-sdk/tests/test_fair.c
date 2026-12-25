/* lap_fair against tabled chi-square values, its own promise by simulation, and the chances of dice. */
#include "../lib/lap_fair.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static uint64_t seed = 88172645463325252ull;
static float rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (float)(seed >> 40) / 16777216.0f; }

/* Counts of 12 places a with chi-square x: two places moved apart. */
static float p_of(int places, float x)
{
    uint32_t c[64];
    const float e = 1e6f, d = sqrtf(x * e / 2);
    for (int i = 0; i < places; i++) c[i] = (uint32_t)e;
    c[0] += (uint32_t)(d + .5f); c[1] -= (uint32_t)(d + .5f);
    return lap_fair(c, places).p;
}

int main(void)
{
    /* The 5 and 1 percent points out of any table: degrees 1, 3, 5, 7, 9, 10, 11, 19, 30. */
    static const struct { int k; float five, one; } T[] = { { 1, 3.841f, 6.635f }, { 3, 7.815f, 11.345f }, { 5, 11.070f, 15.086f }, { 7, 14.067f, 18.475f },
        { 9, 16.919f, 21.666f }, { 10, 18.307f, 23.209f }, { 11, 19.675f, 24.725f }, { 19, 30.144f, 36.191f }, { 30, 43.773f, 50.892f } };
    for (int i = 0; i < 9; i++) { OK(fabsf(p_of(T[i].k + 1, T[i].five) - .05f) < .001f); OK(fabsf(p_of(T[i].k + 1, T[i].one) - .01f) < .0004f); }
    const uint32_t even[6] = { 10, 10, 10, 10, 10, 10 }, none[6] = { 0 };
    lap_fair_t f = lap_fair(even, 6);
    OK(f.n == 60 && f.need == 30 && f.p > .999f && f.expect == 10);
    f = lap_fair(none, 6);
    OK(f.n == 0 && f.p == 1);
    OK(lap_fair(even, 1).n == 0);
    /* Fair dice are called odd as often as p says, and the crooked one is found
       as often as `shows` says. */
    int called = 0, found = 0;
    for (int run = 0; run < 2000; run++) {
        uint32_t c[6] = { 0 }, d[6] = { 0 };
        for (int i = 0; i < 300; i++) c[(int)(rnd() * 6)]++;
        called += lap_fair(c, 6).p < .05f;
        for (uint32_t i = 0; i < f.shows; i++) { const float u = rnd(); d[u < 1.25f / 6 ? 0 : 1 + (int)((u - 1.25f / 6) / (1 - 1.25f / 6) * 4.9999f)]++; }
        found += lap_fair(d, 6).p < .05f;
    }
    printf("fair called odd %.1f %%, crooked found %.1f %% after %u\n", called / 20.0, found / 20.0, (unsigned)f.shows);
    OK(called > 70 && called < 130 && found > 1500 && found < 1700);
    /* Dice: two sixes, and a mixed set against counting them all out. */
    float p[121];
    const uint8_t two[2] = { 6, 6 }, mix[3] = { 4, 6, 20 };
    OK(lap_fair_dice(two, 2, p, 121) == 12 && fabsf(p[7] - 6 / 36.0f) < 1e-6f && fabsf(p[2] - 1 / 36.0f) < 1e-6f && p[1] == 0);
    float q[121] = { 0 }, sum = 0;
    for (int a = 1; a <= 4; a++) for (int b = 1; b <= 6; b++) for (int c = 1; c <= 20; c++) q[a + b + c] += 1 / 480.0f;
    OK(lap_fair_dice(mix, 3, p, 121) == 30);
    for (int t = 0; t <= 30; t++) { OK(fabsf(p[t] - q[t]) < 1e-5f); sum += p[t]; }
    OK(fabsf(sum - 1) < 1e-5f);
    OK(lap_fair_dice(mix, 3, p, 30) == 0);
    if (!bad) puts("fair ok");
    return bad;
}
