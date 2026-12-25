#include "lap_fair.h"
#include <math.h>
#include <string.h>

/* The complementary error function, Chebyshev fit, good to a millionth. */
static float erfc_(float x)
{
    static const float C[10] = { -1.26551223f, 1.00002368f, .37409196f, .09678418f, -.18628806f, .27886807f, -1.13520398f, 1.48851587f, -.82215223f, .17087277f };
    const float t = 1 / (1 + .5f * x);
    float p = 0;
    for (int i = 9; i >= 0; i--) p = p * t + C[i];
    return t * expf(p - x * x);
}

/* The upper tail of chi-square with k degrees, in closed form: a sum for even
   k, erfc and a sum for odd. */
static float tail(float x, int k)
{
    const float h = x / 2;
    float term, sum = 0;
    if (x <= 0) return 1;
    if (k & 1) {
        sum = erfc_(sqrtf(h));
        term = sqrtf(h / 3.14159265f) * 2 * expf(-h);
        for (int i = 3; i <= k; i += 2) { sum += term; term *= x / (float)i; }
    } else {
        term = expf(-h);
        for (int i = 0; i < k / 2; i++) { sum += term; term *= h / (float)(i + 1); }
    }
    return sum > 1 ? 1 : sum;
}

lap_fair_t lap_fair(const uint32_t *count, int places)
{
    lap_fair_t f;
    memset(&f, 0, sizeof(f));
    f.p = 1;
    if (places < 2 || places > 64) return f;
    uint32_t sum = 0;
    float x = 0;
    for (int i = 0; i < places; i++) sum += count[i];
    f.n = sum;
    f.expect = (float)sum / (float)places;
    f.need = 5u * (uint32_t)places;
    /* One place at 1.25 of its share moves chi-square by n * .0625 / (places-1);
       seen at 1 in 20 four times of five once that is about 4.9 + 3.6 * sqrt(k). */
    const float k = (float)(places - 1);
    f.shows = (uint32_t)((4.9f + 3.6f * sqrtf(k)) * k * 16 + .5f);
    if (f.n) {
        for (int i = 0; i < places; i++) { const float d = (float)count[i] - f.expect; x += d * d; }
        x /= f.expect;
        f.chi2 = x;
        f.p = tail(x, places - 1);
    }
    return f;
}

int lap_fair_dice(const uint8_t *sides, int dice, float *chance, int room)
{
    int top = 0;
    for (int i = 0; i < dice; i++) top += sides[i];
    if (dice < 1 || top >= room) return 0;
    memset(chance, 0, (size_t)room * sizeof(*chance));
    chance[0] = 1;
    int at = 0;
    for (int i = 0; i < dice; i++) {
        if (!sides[i]) return 0;
        at += sides[i];
        /* From the top down, so what is still to be read is not yet written. */
        for (int t = at; t >= 0; t--) {
            float s = 0;
            for (int k = 1; k <= sides[i] && k <= t; k++) s += chance[t - k];
            chance[t] = s / sides[i];
        }
    }
    return top;
}
