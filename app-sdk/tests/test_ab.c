/* lap_ab: how often it is wrong, on made-up readings that hang together. */
#include "../lib/lap_ab.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static double gauss(void)
{
    const double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2 * log(u)) * cos(6.283185307 * v);
}
/* Four readings a second; each keeps `like` of the one before. */
static void take(lap_ab_t *a, double mean, double sd, double like, int seconds)
{
    double x = gauss() * sd;
    lap_ab_clear(a, 1000, 10);
    for (int i = 0; i < seconds * 4 + 1; i++) {
        x = like * x + sqrt(1 - like * like) * gauss() * sd;
        lap_ab_add(a, (float)(mean + x), (uint32_t)i * 250u + 7u);
    }
}
static lap_ab_answer_t both(double a, double b, double sd, double like)
{
    static lap_ab_t A, B;
    take(&A, a, sd, like, 10); take(&B, b, sd, like, 10);
    return lap_ab_compare(lap_ab_mean(&A), lap_ab_error(&A), lap_ab_mean(&B), lap_ab_error(&B), 0.5f);
}
int main(void)
{
    enum { N = 4000 };
    srand(5);
    static const double LIKE[3] = { 0, 0.5, 0.8 };
    for (int k = 0; k < 3; k++) {
        int wrong = 0, inside = 0, seen = 0;
        for (int i = 0; i < N; i++) {
            const lap_ab_answer_t s = both(18, 18, 1.0, LIKE[k]);       /* nothing changed */
            wrong += s.verdict == LAP_AB_MORE || s.verdict == LAP_AB_LESS;
            const lap_ab_answer_t d = both(18, 21, 1.0, LIKE[k]);       /* 3 dB better */
            seen += d.verdict == LAP_AB_MORE;
            inside += fabsf(d.diff - 3) <= d.error;
        }
        printf("readings %.0f %% alike: false differences %.1f %%, 3 dB found %.1f %%, true value inside the error %.1f %%\n",
               LIKE[k] * 100, 100.0 * wrong / N, 100.0 * seen / N, 100.0 * inside / N);
        OK(wrong < N * (k == 2 ? 0.08 : 0.05) && seen > N * (k == 2 ? 0.88 : 0.98) && inside > N * (k == 2 ? 0.92 : 0.95));
    }
    int same = 0;
    for (int i = 0; i < N; i++) same += both(18, 18, 0.3, 0.3).verdict == LAP_AB_SAME;
    printf("steady and equal: SAME %.1f %%\n", 100.0 * same / N);
    OK(same > N * 0.97);
    static lap_ab_t a;
    lap_ab_clear(&a, 1000, 10);
    OK(lap_ab_error(&a) == LAP_AB_OPEN && lap_ab_mean(&a) == 0);
    lap_ab_add(&a, 4, 0); lap_ab_add(&a, 6, 100);
    OK(lap_ab_mean(&a) == 5 && lap_ab_blocks(&a) == 0);
    OK(lap_ab_compare(5, lap_ab_error(&a), 9, 0.1f, 0.5f).verdict == LAP_AB_UNSURE);
    for (int i = 0; i < 40; i++) lap_ab_add(&a, (float)i, 1000u * (unsigned)(i + 1));  /* only the last ten stay */
    OK(lap_ab_blocks(&a) == 10 && fabsf(lap_ab_mean(&a) - 33.5f) < 0.01f);
    OK(lap_ab_compare(10, 0.1f, 10.3f, 0.1f, 0.5f).verdict == LAP_AB_SAME);     /* sure, and too small to matter */
    OK(lap_ab_compare(10, 3, 12, 3, 0.5f).verdict == LAP_AB_UNSURE);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
