/* lap_paint: nothing is written outside the picture, the picture has the
   screen's shape, colours meet their ends and the words come and go in time. */
#include <stdio.h>
#include <string.h>
#include "lap_paint.h"

static int bad, cols = 52, rows = 70;
int lap_cols(void) { return cols; }
int lap_rows(void) { return rows; }
void lap_cell_px(int *w, int *h) { *w = 10; *h = 17; }
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); bad++; } } while (0)

#define EDGE 4000
static uint16_t room[LAP_PAINT_MAX + 2 * EDGE];

static bool edges_kept(int n)
{
    for (int i = 0; i < EDGE; i++) if (room[i] != 0xA5A5 || room[EDGE + n + i] != 0xA5A5) return false;
    return true;
}

int main(void)
{
    static const int SHAPE[4][2] = { { 52, 70 }, { 118, 31 }, { 45, 28 }, { 80, 40 } };
    static const int WANT[5] = { 1, 200, 22000, 61000, 9999999 };
    for (int s = 0; s < 4; s++) for (int w = 0; w < 5; w++) {
        cols = SHAPE[s][0]; rows = SHAPE[s][1];
        for (int i = 0; i < LAP_PAINT_MAX + 2 * EDGE; i++) room[i] = 0xA5A5;
        const lap_paint_t p = lap_paint_fit(room + EDGE, LAP_PAINT_MAX, WANT[w]);
        const int n = p.w * p.h;
        CHECK(p.w >= 1 && p.h >= 1 && n <= LAP_PAINT_MAX);
        if (WANT[w] >= 22000) {
            const double is = (double)p.w / p.h, should = cols * 10.0 / (rows * 17.0);
            CHECK(is / should > 0.98 && is / should < 1.02);
            CHECK(n > (WANT[w] < LAP_PAINT_MAX ? WANT[w] : LAP_PAINT_MAX) * 9 / 10);
        }
        for (int i = 0; i < 4000; i++) {
            const uint32_t h = lap_paint_hash((uint32_t)i * 977u + (uint32_t)w);
            const int x = (int)(h % 1200) - 400, y = (int)(h >> 11 & 2047) - 700, r = (int)(h >> 24) - 20;
            const uint16_t c = (uint16_t)h;
            lap_paint_dot(&p, x, y, c); lap_paint_veil(&p, x, y, c, i % 12 - 2); lap_paint_row(&p, x, y, r * 4, c);
            if (i < 400) {
                lap_paint_line(&p, x, y, y, x, c); lap_paint_disc(&p, x, y, r, c); lap_paint_glow(&p, x, y, r, h, i % 300);
                lap_paint_text(&p, x, y, "AZ 09.,:-+/%>'~\xff", c); lap_paint_note(&p, x, y, i % 10, "ONE LINE", "AND ITS OTHER", h, h >> 3);
                lap_paint_band(&p, y, x, h, h >> 4);
            }
        }
        lap_paint_note(&p, -1, p.h / 2, 8, "A LINE THAT IS FAR TOO LONG FOR ANY OF THE PICTURES IN THIS TEST", NULL, 0xffffff, 0);
        CHECK(edges_kept(n));
    }
    /* Colours. */
    CHECK(lap_paint_ink(0xffffff) == 0xffff && lap_paint_ink(0) == 0);
    CHECK(lap_paint_fade(0x102030, 0xf0e0d0, 0, 9) == 0x102030 && lap_paint_fade(0x102030, 0xf0e0d0, 9, 9) == 0xf0e0d0);
    CHECK(lap_paint_fade(0x102030, 0xf0e0d0, -5, 9) == 0x102030 && lap_paint_fade(0x102030, 0xf0e0d0, 50, 9) == 0xf0e0d0);
    CHECK(lap_paint_over(0x1234, 0xfedc, 0) == 0x1234 && lap_paint_over(0x1234, 0xfedc, 8) == 0xfedc);
    /* Every letter differs from every other. */
    static const char *ALL = "ABCDEFGHIJKLMNPQRSTUVWXYZ123456789.,:-+/%>'";      /* O and 0 are the same on purpose */
    uint16_t a[60], b[60];
    const lap_paint_t A = { a, 10, 6 }, B = { b, 10, 6 };
    for (const char *i = ALL; *i; i++) for (const char *j = ALL; *j; j++) {
        const char si[2] = { *i, 0 }, sj[2] = { *j, 0 };
        memset(a, 0, sizeof(a)); memset(b, 0, sizeof(b));
        lap_paint_text(&A, 0, 0, si, 1); lap_paint_text(&B, 0, 0, sj, 1);
        if ((i == j) != !memcmp(a, b, sizeof(a))) { printf("FAIL letters %c %c\n", *i, *j); bad++; }
    }
    /* The words: twice for nine seconds, then nine of every ten minutes, faded at both ends. */
    int turn, k, on = 0;
    for (uint32_t ms = 0; ms < 1300000; ms += 100) {
        const bool due = lap_paint_note_due(ms, &turn, &k);
        CHECK(k >= 0 && k <= 5 && due == (k > 0));
        CHECK(!due || (ms < 20000 ? ms % 10000 : ms % 600000) < 9000);
        CHECK(!due || turn == (ms < 10000 ? 0 : ms < 20000 ? 1 : 1 + (int)(ms / 600000)));
        on += due;
    }
    CHECK(on > 330 && on <= 360);
    for (int i = -2000; i < 2000; i++) {
        CHECK(lap_paint_wave(i) >= -64 && lap_paint_wave(i) <= 64 && lap_paint_wave(i) == lap_paint_wave(i + 256));
        const int d = lap_paint_wander(9, i + 1, 40) - lap_paint_wander(9, i, 40);
        CHECK(i < 0 || (d > -16 && d < 16));
    }
    printf(bad ? "%d failed\n" : "paint ok\n", bad);
    return bad != 0;
}
