/* lap_cloud: shares count only the time a frequency was listened to, a rare
   signal stays, a memory forgets. lap_film: nothing short is lost in folding,
   time not listened stays apart from quiet. */
#include "lakeshark_app.h"
#include "lap_cloud.h"
#include "lap_film.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)
#define NEAR(a, b, e) CHECK(fabsf((float)(a) - (float)(b)) <= (e))

static int16_t cell[40][80];
static uint8_t ink[40][80];
static int outside;
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr)
{
    if (x < 0 || y < 0 || x >= 80 || y >= 40) { outside++; return; }
    cell[y][x] = ch; ink[y][x] = attr;
}
void lap_put_str(int x, int y, const char *s, uint8_t attr) { (void)x; (void)y; (void)s; (void)attr; }
static void wipe(void) { memset(cell, 0, sizeof(cell)); memset(ink, 0, sizeof(ink)); }
static int inks(uint8_t a) { int n = 0; for (int y = 0; y < 40; y++) for (int x = 0; x < 80; x++) n += cell[y][x] && ink[y][x] == a; return n; }

#define N 160
static float db[N];
static unsigned seed = 7;
static void quiet(void) { for (int i = 0; i < N; i++) { seed = seed * 1103515245u + 12345u; db[i] = -90 + (float)(seed >> 16 & 255) / 64 - 2; } }

int main(void)
{
    int bad = 0;
    static lap_cloud_t c;
    static lap_film_t f;
    CHECK(!lap_cloud_init(&c, NULL, N, 80, -100, 1));
    void *m = malloc(lap_cloud_bytes(N, 80));
    CHECK(lap_cloud_init(&c, m, N, 80, -100, 1));
    CHECK(lap_cloud_share(&c, 3, -80) < 0 && isnan(lap_cloud_top(&c, 3)) && isnan(lap_cloud_usual(&c, 3)));
    /* a carrier always there, one there a quarter of the time, one line in a thousand */
    for (int k = 0; k < 1000; k++) {
        quiet();
        db[20] = -50;
        if (k % 4 == 0) db[60] = -60;
        if (k == 300) db[100] = -45;
        lap_cloud_add(&c, db);
    }
    NEAR(lap_cloud_share(&c, 20, -80), 1, 1e-4f);
    NEAR(lap_cloud_share(&c, 60, -80), 0.25f, 1e-3f);
    NEAR(lap_cloud_share(&c, 100, -80), 0.001f, 1e-5f);
    NEAR(lap_cloud_share(&c, 120, -80), 0, 1e-6f);
    NEAR(lap_cloud_usual(&c, 20), -50, 1);
    NEAR(lap_cloud_usual(&c, 60), -90, 2);
    NEAR(lap_cloud_top(&c, 100), -45, 1);
    wipe();
    lap_cloud_draw(&c, 0, 0, 80, 20, -100, -30, -80, NULL);
    CHECK(inks(LAP_CLOUD_RARE) == 1 && ink[(int)(14.5f / 3.5f)][50] == LAP_CLOUD_RARE);
    CHECK(inks(lap_cloud_ink(1)) >= 1 && !outside);
    /* tuned 40 bins up: what stays keeps its share, what is new counts from here, not from the start */
    lap_cloud_shift(&c, 40);
    NEAR(lap_cloud_share(&c, 20, -80), 0.25f, 1e-3f);
    NEAR(lap_cloud_share(&c, 60, -80), 0.001f, 1e-5f);
    CHECK(lap_cloud_share(&c, N - 1, -80) < 0);
    for (int k = 0; k < 10; k++) { quiet(); if (k < 5) db[N - 1] = -40; lap_cloud_add(&c, db); }
    NEAR(lap_cloud_share(&c, N - 1, -80), 0.5f, 1e-3f);
    lap_cloud_shift(&c, -N);
    CHECK(lap_cloud_share(&c, 5, -80) < 0);
    /* a memory of 100 lines: once in it, gone after three of them; long runs stay finite */
    lap_cloud_memory(&c, 100);
    quiet(); db[7] = -40; lap_cloud_add(&c, db);
    for (int k = 0; k < 100; k++) { quiet(); lap_cloud_add(&c, db); }
    CHECK(lap_cloud_share(&c, 7, -80) > 0);
    for (int k = 0; k < 400; k++) { quiet(); lap_cloud_add(&c, db); }
    CHECK(lap_cloud_share(&c, 7, -80) == 0 && lap_cloud_top(&c, 7) < -80);
    for (int k = 0; k < 20000; k++) { quiet(); if (k & 1) db[9] = -40; lap_cloud_add(&c, db); }
    NEAR(lap_cloud_share(&c, 9, -80), 0.5f, 0.02f);
    CHECK(isfinite(c.w));
    /* the log strip: 100 % full height, 1 % a third, nothing empty */
    static float share[N];
    share[0] = share[1] = 1; share[80] = share[81] = 0.01f;
    wipe();
    lap_cloud_often(share, N, 0, 0, 80, 3);
    CHECK(cell[0][0] == LAP_BRAILLE(0xFF) && !cell[0][40] && cell[2][40] && !cell[2][20]);

    void *v = malloc(lap_film_bytes(N / 2, 64));
    CHECK(!lap_film_init(&f, v, N / 2, 63, 250, -100) && lap_film_init(&f, v, N / 2, 64, 250, -100));
    uint32_t t = 4294960000u;                       /* the clock wraps on the way */
    for (int k = 0; k < 7200 * 4; k++, t += 250) {  /* two hours, a blip of one line after half an hour, silence for a while */
        quiet();
        if (k == 7200) db[51] = -42;
        if (k >= 14000 && k < 18000) continue;
        lap_film_add(&f, db, N, t);
    }
    CHECK(f.used > 32 && f.used <= 64 && f.slot_ms == 128000 && f.ms == 7199750u);
    NEAR(lap_film_max(&f, 0, 64, 25, 26), -42, 1);
    float lane[32];
    CHECK(lap_film_lane(&f, 25, 26, lane, 32) == 32);
    int at = 0, holes = 0;
    for (int i = 0; i < 32; i++) { if (isnan(lane[i])) holes++; else if (lane[i] > -60) at = i; }
    CHECK(at == 8 && holes >= 3 && holes <= 5);
    wipe();
    lap_film_draw(&f, 0, 0, 40, 10, -80, -40);
    int lit = 0, lx = 0, ly = 0;
    for (int y = 0; y < 40; y++) for (int x = 0; x < 80; x++)
        if (cell[y][x] && ink[y][x] != LAP_ATTR(LAP_BLACK | LAP_BRIGHT, LAP_BLACK)) { lit++; lx = x; ly = y; }
    CHECK(lit == 1 && lx == 12 && !outside);
    lap_film_spot_t p;
    CHECK(lap_film_pick(&f, 40, 10, lx + 1, ly, &p) && p.bin == 25 && p.col == 12 && p.row == ly);
    NEAR(p.db, -42, 1);
    CHECK(p.ago_ms <= 5400000u && p.ago_ms + p.span_ms >= 5399000u);
    CHECK(lap_film_row_ms(&f, 10, 0) == 0 && lap_film_row_ms(&f, 10, ly) <= 5400000u && lap_film_row_ms(&f, 10, ly + 1) >= 5270000u);
    lap_film_shift(&f, 5);
    NEAR(lap_film_max(&f, 0, 64, 20, 21), -42, 1);
    CHECK(isnan(lap_film_max(&f, 0, 64, 75, 80)));
    if (!bad) printf("PASS\n");
    return bad;
}
