/* lap_press on made-up captures: PT2262, a rolling frame and Manchester. */
#include "lap_press.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)

static int32_t us[1024];
static int n;
static uint32_t seed = 7;
static int wob(int v) { seed = seed * 1103515245u + 12345u; return v + (int)(seed >> 16 & 63) - 32; }   /* edges are never exact */
static void put(int v) { if (n < 1024) us[n++] = v < 0 ? -wob(-v) : wob(v); }
/* bits as short/long pairs, `times` over, each after a sync pulse and gap */
static void frames(uint64_t code, int bits, int t, int times)
{
    while (times--) {
        for (int i = bits - 1; i >= 0; i--) { const int one = code >> i & 1; put(t * (one ? 3 : 1)); put(-t * (one ? 1 : 3)); }
        put(t); put(-31 * t);
    }
}
static lap_press_t press(void) { lap_press_t p; OK(lap_press_read(us, n, &p)); n = 0; return p; }
static int bits_of(uint8_t *b) { const int k = lap_press_bits(us, n, b, 80); return k; }

int main(void)
{
    uint8_t b1[80], b2[80];
    /* the same press twice, with the wobble of a real receiver */
    frames(0x5A3C96, 24, 350, 6); OK(bits_of(b1) == 25); const lap_press_t a = press();
    frames(0x5A3C96, 24, 356, 5); const lap_press_t same = press();
    OK(a.bits == 25 && a.times == 6 && same.times == 5);        /* the sync pulse counts as the last bit */
    OK(a.short_us > 330 && a.short_us < 370);
    OK(lap_press_is(&a, &same) == LAP_PRESS_SAME);
    for (int i = 0; i < 24; i++) OK(b1[i] == (0x5A3C96 >> (23 - i) & 1));       /* long pulse is 1, the first sent first */
    /* one bit changed */
    frames(0x5A3C97, 24, 350, 6); OK(bits_of(b2) == 25); const lap_press_t one = press();
    int changed = 0;
    for (int i = 0; i < 25; i++) changed += b1[i] != b2[i];
    OK(changed == 1 && b1[23] != b2[23]);
    OK(lap_press_is(&a, &one) == LAP_PRESS_OTHER_CODE);
    /* a rolling code: 66 bits, half of them changed */
    frames(0x1234567890ABCDEull, 60, 400, 4); const lap_press_t r1 = press();
    frames(0xC0FFEE1890ABCDEull & 0xFFFFFFFFFFFFFFFull, 60, 400, 4); const lap_press_t r2 = press();
    OK(r1.bits == 61 && lap_press_is(&r1, &r2) == LAP_PRESS_OTHER_CODE);
    OK(lap_press_is(&a, &r1) == LAP_PRESS_OTHER);
    /* a preamble of 23 like pulses before each frame, as hopping remotes send: it is not the code */
    for (int f = 0; f < 4; f++) {
        for (int i = 0; i < 23; i++) put(i & 1 ? -400 : 400);
        put(-4000);
        for (int i = 0; i < 66; i++) { const int one = 0x5A3C96F1u >> i % 32 & 1; put(one ? 400 : 800); put(one ? -800 : -400); }
        us[n - 1] = -16000;
    }
    const lap_press_t hop = press();
    OK(hop.bits == 66 && hop.times >= 2);
    /* a capture that starts and ends in the middle of a frame */
    frames(0x5A3C96, 24, 350, 4);
    memmove(us, us + 21, (size_t)(n - 21) * sizeof(us[0])); n -= 21 + 17;
    OK(us[0] < 0);
    const lap_press_t cut = press();
    OK(cut.times == 2 && lap_press_is(&a, &cut) == LAP_PRESS_SAME);
    /* only a piece of one: never called another code */
    frames(0x5A3C96, 24, 350, 1); n -= 12; const lap_press_t piece = press();
    OK(lap_press_is(&a, &piece) == LAP_PRESS_UNSURE);
    /* Manchester: half bits of one or two units, no pairs, still compared */
    const uint32_t M[2] = { 0xB4C3D215, 0xB4C3D21D };
    lap_press_t m[3];
    for (int k = 0; k < 3; k++) {
        for (int t = 0; t < 3; t++) {
            int level = 0, run = 0;
            for (int i = 63; i >= 0; i--) {
                const int h = (M[k == 2] >> i / 2 & 1) == (uint32_t)(i & 1);
                if (run && h != level) { put(level ? 500 * run : -500 * run); run = 0; }
                level = h; run++;
            }
            put(level ? 500 * run : -500 * run);
            if (level) put(-9000); else us[n - 1] = -9500;
        }
        OK(lap_press_bits(us, n, b1, 80) == 0);
        m[k] = press();
    }
    OK(!m[0].bits && lap_press_is(&m[0], &m[1]) == LAP_PRESS_SAME && lap_press_is(&m[0], &m[2]) != LAP_PRESS_SAME);
    /* noise and next to nothing */
    lap_press_t p;
    int took = 0;
    for (int k = 0; k < 200; k++) {
        for (n = 0; n < 200; n++) { seed = seed * 1103515245u + 12345u; const int v = 20 + (int)((seed >> 8) % 4000); us[n] = n & 1 ? -v : v; }
        took += lap_press_read(us, n, &p) && p.times > 1;
    }
    OK(!took);
    OK(!lap_press_read(us, 5, &p) && !lap_press_read(us, 0, &p) && !p.n);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
