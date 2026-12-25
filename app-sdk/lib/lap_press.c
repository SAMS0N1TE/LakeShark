/* See lap_press.h. */
#include "lap_press.h"
#include <string.h>

enum { FRAMES = 40, LEAST = 12, LONGEST = 512 };
static int size(int32_t v) { return (int)(v < 0 ? -v : v); }
static int off(int a, int b) { return a > b ? a - b : b - a; }

/* The shortest pulse: the middle of those within 1.6 of a small one. Counted in
   steps of 1/8 of an octave, so no list has to be sorted. */
static int shortest(const int32_t *us, int n)
{
    int k = 0, low = 0, seen = 0, m = 0;
    for (int i = 0; i < n; i++) k += size(us[i]) >= 60;         /* less is a glitch */
    if (k < 16) return 0;
    for (int at = 60, next; at < 20000; at = next) {            /* 5 % of them are shorter */
        next = at + at / 8;
        for (int i = 0; i < n; i++) seen += size(us[i]) >= at && size(us[i]) < next;
        low = next;
        if (seen * 20 >= k) break;
    }
    int64_t sum = 0;
    for (int i = 0; i < n; i++) if (size(us[i]) >= 60 && size(us[i]) * 10 <= low * 16) { sum += size(us[i]); m++; }
    return m * 4 < k ? 0 : (int)(sum / m);                      /* a code is made of short pulses; noise is not */
}
static int units(int32_t us, int s) { const int u = (size(us) + s / 2) / s; return u > 250 ? 250 : u; }

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
/* A frame us[a..z): how many bits, 0 when its pairs are not all as long. */
static int pairs(const int32_t *us, int a, int z, int s)
{
    if (z - a < 5 || us[a] < 0) return 0;
    const int sum = units(us[a + 2], s) + units(us[a + 3], s);
    int even = 0, n = 0;
    for (int i = a; i + 1 < z; i += 2, n++) even += off(units(us[i], s) + units(us[i + 1], s), sum) <= 1 && units(us[i], s) != units(us[i + 1], s);
    return sum > 2 && even * 10 >= n * 9 ? (z - a + 1) / 2 : 0;
}
/* The last pulse of a frame has the long gap after it: its own length says what it is. */
static int bit_at(const int32_t *us, int i, int z, int sum, int s)
{
    const int high = units(us[i], s), low = i + 1 < z ? units(us[i + 1], s) : sum - high;
    return high > low;
}
static uint32_t print_of(const int32_t *us, int a, int z, int s)
{
    uint32_t h = 2166136261u;
    if (pairs(us, a, z, s)) {
        const int sum = units(us[a + 2], s) + units(us[a + 3], s);
        for (int i = a; i < z; i += 2) h = mix(h, (uint32_t)bit_at(us, i, z, sum, s));
    } else for (int i = a; i < z; i++) h = mix(h, (uint32_t)units(us[i], s));
    return h;
}
typedef struct { int s, a, z, times; } frame_t;
static bool choose(const int32_t *us, int n, frame_t *out)
{
    int from[FRAMES], to[FRAMES], frames = 0, a = 0;
    uint32_t print[FRAMES];
    if (n > LONGEST) n = LONGEST;
    const int s = shortest(us, n);
    if (!s) return false;
    for (int i = 0; i <= n && frames < FRAMES; i++) {
        if (i < n && (us[i] > 0 || units(us[i], s) <= 6)) continue;
        while (a < i && us[a] < 0) a++;                         /* a frame begins with a pulse */
        if (i - a >= LEAST) {
            int wild = 0, varied = 0;                           /* all pulses alike is a preamble, not a code */
            for (int k = a; k < i; k++) { wild += size(us[k]) * 2 < s || units(us[k], s) > 12; varied += units(us[k], s) != units(us[a], s); }
            if (varied && wild * 10 <= i - a) { from[frames] = a; to[frames] = i; print[frames++] = print_of(us, a, i, s); }
        }
        a = i + 1;
    }
    int best = -1, times = 0;
    for (int f = 0; f < frames; f++) {
        int same = 0;
        for (int g = 0; g < frames; g++) same += to[g] - from[g] == to[f] - from[f] && print[g] == print[f];
        if (same > times || (same == times && to[f] - from[f] > to[best] - from[best])) { best = f; times = same; }
    }
    if (best < 0) return false;
    *out = (frame_t){ s, from[best], to[best], times };
    return true;
}
bool lap_press_read(const int32_t *us, int n, lap_press_t *out)
{
    frame_t f;
    memset(out, 0, sizeof(*out));
    if (!choose(us, n, &f)) return false;
    out->print = print_of(us, f.a, f.z, f.s);
    out->short_us = (uint16_t)f.s;
    out->n = (uint16_t)(f.z - f.a);
    out->bits = (uint16_t)pairs(us, f.a, f.z, f.s);
    out->times = (uint8_t)f.times;
    return true;
}
int lap_press_bits(const int32_t *us, int n, uint8_t *bit, int cap)
{
    frame_t f;
    int k = 0;
    if (!choose(us, n, &f) || !pairs(us, f.a, f.z, f.s)) return 0;
    const int sum = units(us[f.a + 2], f.s) + units(us[f.a + 3], f.s);
    for (int i = f.a; i < f.z && k < cap; i += 2) bit[k++] = (uint8_t)bit_at(us, i, f.z, sum, f.s);
    return k;
}
int lap_press_is(const lap_press_t *a, const lap_press_t *b)
{
    if (!a->n || !b->n) return LAP_PRESS_UNSURE;
    if (a->fsk != b->fsk || off(a->short_us, b->short_us) * 5 > a->short_us) return LAP_PRESS_OTHER;
    if (a->n == b->n && a->print == b->print) return LAP_PRESS_SAME;
    if (a->times < 2 || b->times < 2) return LAP_PRESS_UNSURE;
    return off(a->n, b->n) <= 2 && !a->bits == !b->bits ? LAP_PRESS_OTHER_CODE : LAP_PRESS_OTHER;
}
