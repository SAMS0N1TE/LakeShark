/* lap_polar: a known pattern turned through once, with noise, gives its own figures back. */
#include "lakeshark_app.h"
#include "lap_polar.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

void lap_put_cell(int x, int y, int16_t ch, uint8_t attr) { (void)attr; (void)ch; if (x < 2 || y < 1 || x >= 42 || y >= 25) exit(3); }
void lap_put_str(int x, int y, const char *s, uint8_t attr) { (void)x; (void)y; (void)s; (void)attr; }
static float dice(void) { return (float)rand() / (float)RAND_MAX - 0.5f; }
/* A beam `width` degrees wide at 3 dB towards `to`, 18 dB down behind. */
static float beam(float deg, float to, float width)
{
    float d = fmodf(deg - to + 540, 360) - 180;
    return -50 - fminf(3 * (2 * d / width) * (2 * d / width), 18);
}

int main(void)
{
    int bad = 0;
    srand(3);
    static lap_polar_t t;
    static lap_plot_t p;
    lap_polar_fig_t f;
    lap_polar_clear(&t);
    lap_polar_read(&t, &f);
    CHECK(!f.clear && f.heard == 0 && isnan(lap_polar_at(&t, 10)));
    float worst = 0;
    for (int k = 0; k < 36; k++) {
        const float to = (float)k * 10 + 3;
        lap_polar_clear(&t);
        for (float d = 0; d < 720; d += 1.5f) lap_polar_put(&t, d - 360, beam(d, to, 70) + 2 * dice());
        lap_polar_read(&t, &f);
        const float off = fabsf(fmodf(f.top_deg - to + 540, 360) - 180);
        if (off > worst) worst = off;
        CHECK(f.clear && f.heard == 72 && off < 6 && fabsf(f.width_deg - 70) < 14 && fabsf(f.back_db - 18) < 2.5f && fabsf(f.top_db + 50) < 2);
    }
    printf("strongest way within %.1f degrees\n", (double)worst);

    for (int k = 0; k < 5; k++) {                           /* a quick turn: a reading every 9 degrees */
        lap_polar_clear(&t);
        for (float d = (float)k; d < 360; d += 9) lap_polar_put(&t, d, beam(d, 110, 62) + dice());
        lap_polar_read(&t, &f);
        CHECK(f.clear && f.heard < 60 && fabsf(f.top_deg - 110) < 8 && fabsf(f.width_deg - 62) < 14);
    }
    lap_polar_clear(&t);                                    /* a third of a turn says nothing yet */
    for (float d = 0; d < 120; d += 2) lap_polar_put(&t, d, beam(d, 40, 70));
    lap_polar_read(&t, &f);
    CHECK(!f.clear && f.back_db == 0);
    lap_polar_clear(&t);                                    /* the same all round: no direction */
    for (float d = 0; d < 360; d += 2) lap_polar_put(&t, d, -60 + 2 * dice());
    lap_polar_read(&t, &f);
    CHECK(!f.clear && f.heard == 72);

    lap_polar_clear(&t);                                    /* a sender that is off half the time */
    for (int i = 0; i < 1440; i++) lap_polar_put(&t, (float)i / 2, (i / 3) % 2 ? beam((float)i / 2, 100, 70) : -95);
    lap_polar_read(&t, &f);
    CHECK(f.clear && fabsf(f.top_deg - 100) < 15);

    int fooled = 0;                                         /* no direction, but a level that flutters by 25 dB */
    static lap_polar_t u;
    for (int k = 0; k < 60; k++) {
        lap_polar_clear(&u);
        for (float d = 0; d < 360; d += 1 + (float)(k % 5)) lap_polar_put(&u, d, -40 + 25 * dice());
        lap_polar_read(&u, &f);
        fooled += f.clear;
    }
    printf("a fluttering level taken for a direction: %d of 60\n", fooled);
    CHECK(fooled == 0);

    CHECK(lap_polar_begin(&p, 2, 1, 40, 24));
    int c, r;
    lap_polar_cell(&p, 0, 1, &c, &r);
    CHECK(r == 1 && c >= 21 && c <= 22);
    lap_polar_cell(&p, 90, 1, &c, &r);
    CHECK(c <= 41 && c >= 40 && r >= 12 && r <= 13);
    lap_polar_rings(&p, 3, 7);
    lap_polar_shape(&p, &t, 30, -80, -50, 1, 7);
    lap_polar_ray(&p, 200, 0, 1.5f, 1, 7);
    lap_plot_flush(&p);
    printf("%d bad\n", bad);
    return bad;
}
