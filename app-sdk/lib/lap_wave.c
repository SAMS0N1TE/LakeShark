/* See lap_wave.h. */
#include "lap_wave.h"
#include <string.h>

void lap_wave_init(lap_wave_t *w, lap_mark_t *mark, int cap, uint32_t rate)
{
    memset(w, 0, sizeof(*w));
    w->mark = mark; w->cap = cap; w->rate = rate;
}
/* Turns through zero in a second, halved, are the pitch of a tone. */
static uint8_t band(uint32_t hz)
{
    static const uint16_t top[7] = { 200, 420, 750, 1200, 1900, 2900, 4200 };
    uint8_t b = 0;
    while (b < 7 && hz >= top[b]) b++;
    return b;
}
void lap_wave_put(lap_wave_t *w, const int16_t *pcm, int n)
{
    for (int i = 0; i < n; i++) {
        /* Without the steady part, and a turn counts only past a little dead zone. */
        w->mean += ((int32_t)pcm[i] * 256 - w->mean) / 512;
        const int32_t v = pcm[i] - w->mean / 256;
        const int a = v < 0 ? -v : v;
        if (a > w->peak) w->peak = a;
        if (a > 40) { if ((v < 0) != (w->last < 0)) w->turns++; w->last = v; }
        if (++w->in < LAP_WAVE_STEP) continue;
        lap_mark_t m;
        m.peak = (uint8_t)(w->peak > 32767 ? 255 : w->peak / 128);
        m.pitch = m.peak ? band((uint32_t)w->turns * w->rate / (2 * LAP_WAVE_STEP)) : LAP_WAVE_STILL;
        w->in = w->peak = w->turns = 0;
        if (w->ring) { w->mark[w->total++ % (uint32_t)w->cap] = m; if (w->n < w->cap) w->n++; }
        else if (w->n < w->cap) { w->mark[w->n++] = m; w->total++; }
    }
}
static const lap_mark_t *mark_at(const lap_wave_t *w, uint32_t i) { return &w->mark[w->ring ? i % (uint32_t)w->cap : i]; }
lap_mark_t lap_wave_at(const lap_wave_t *w, int x, int width, uint32_t from, uint32_t to)
{
    lap_mark_t m = { 0, LAP_WAVE_STILL };
    if (to <= from || width <= 0) return m;
    const uint32_t span = to - from;
    uint32_t a = from + (uint32_t)((uint64_t)span * (uint32_t)x / (uint32_t)width);
    uint32_t b = from + (uint32_t)((uint64_t)span * (uint32_t)(x + 1) / (uint32_t)width);
    if (b <= a) b = a + 1;
    const uint32_t oldest = w->total - (uint32_t)w->n;
    for (uint32_t i = a; i < b; i++) {
        if (i < oldest || i >= w->total) continue;
        const lap_mark_t *q = mark_at(w, i);
        if (q->peak >= m.peak) m = *q;
    }
    return m;
}
uint8_t lap_wave_ink(uint8_t pitch)
{
    static const uint8_t ink[8] = { 1, 9, 11, 10, 14, 12, 13, 5 };
    return pitch < 8 ? ink[pitch] : 8;
}
/* Quiet is the level a fifth of the marks stay under. */
static int gate_of(const lap_wave_t *w)
{
    uint32_t h[256] = { 0 }, sum = 0;
    for (int i = 0; i < w->n; i++) h[w->mark[i].peak]++;
    int quiet = 0;
    while (quiet < 255 && (sum += h[quiet]) < (uint32_t)w->n / 5) quiet++;
    return quiet * 2 + 4;
}
static bool grow(const lap_wave_t *w, uint32_t at, int gate, int gap, uint32_t *from, uint32_t *to)
{
    const uint32_t oldest = w->total - (uint32_t)w->n;
    *from = at; *to = at + 1;
    int still = 0;
    for (uint32_t i = at; i-- > oldest && still < gap;) { if (mark_at(w, i)->peak > gate) { *from = i; still = 0; } else still++; }
    still = 0;
    for (uint32_t i = at + 1; i < w->total && still < gap; i++) { if (mark_at(w, i)->peak > gate) { *to = i + 1; still = 0; } else still++; }
    if (*to < w->total) ++*to;
    if (*from > oldest) --*from;
    return true;
}
bool lap_wave_around(const lap_wave_t *w, uint32_t at, int gap, uint32_t *from, uint32_t *to)
{
    const uint32_t oldest = w->total - (uint32_t)w->n;
    if (w->n < 8 || at < oldest || at >= w->total) return false;
    const int gate = gate_of(w);
    /* A finger is no needle: the nearest sound within the gap will do. */
    for (int d = 0; d <= gap; d++)
        for (int side = 0; side < 2; side++) {
            const uint32_t i = side ? at + (uint32_t)d : at - (uint32_t)d;
            if (i >= oldest && i < w->total && mark_at(w, i)->peak > gate) return grow(w, i, gate, gap, from, to);
        }
    return false;
}
bool lap_wave_last(const lap_wave_t *w, int gap, uint32_t *from, uint32_t *to)
{
    if (w->n < 8) return false;
    const int gate = gate_of(w);
    const uint32_t oldest = w->total - (uint32_t)w->n;
    for (uint32_t i = w->total; i-- > oldest;) if (mark_at(w, i)->peak > gate) return grow(w, i, gate, gap, from, to);
    return false;
}
