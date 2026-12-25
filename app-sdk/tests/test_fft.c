/* lap_fft on made-up tones. */
#include "lap_fft.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

int main(void)
{
    int bad = 0;
    static lap_fft_t f;
    static int16_t iq[2 * LAP_FFT_MAX];
    static float p[LAP_FFT_MAX];
    CHECK(!lap_fft_init(&f, 100) && !lap_fft_init(&f, 2048) && !lap_fft_init(&f, 4));
    float worst = 0;
    for (int n = 8; n <= LAP_FFT_MAX; n *= 2) {
        CHECK(lap_fft_init(&f, n));
        if (n < 64) continue;
        for (int k = 0; k < 20; k++) {
            const float bin = (float)n * (0.1f + 0.04f * (float)k) + 0.05f * (float)k, turn = (bin / (float)n - 0.5f) * 6.2831853f;
            for (int i = 0; i < n; i++) { iq[2 * i] = (int16_t)lroundf(8000 * cosf(turn * (float)i)); iq[2 * i + 1] = (int16_t)lroundf(8000 * sinf(turn * (float)i)); }
            lap_fft_power(&f, iq, p);
            int top = 0;
            for (int i = 0; i < n; i++) if (p[i] > p[top]) top = i;
            worst = fmaxf(worst, fabsf(lap_fft_top(p, n, top) - bin));
            const float db = lap_fft_db(p[top]);
            CHECK(db < -12.1f && db > -13.8f);          /* 8000 of 32768 is -12.2 dB, less at most 1.4 between bins */
        }
    }
    printf("tones within %.3f of a bin\n", worst);
    CHECK(worst < 0.02f);
    CHECK(lap_fft_db(0) == -200 && lap_fft_top(p, 8, 0) == 0);
    printf("%d bad\n", bad);
    return bad != 0;
}
