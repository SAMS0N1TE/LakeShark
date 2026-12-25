#include "lap_trail.h"

void lap_trail_add(lap_trail_t *t, uint32_t now, int v)
{
    if (!t->slot_ms) { t->slot_ms = 1000; t->t0 = now; t->n = 0; }
    if ((int32_t)(now - t->t0) < 0) now = t->t0;
    while ((now - t->t0) / t->slot_ms >= LAP_TRAIL_N) {
        for (int i = 0; i < LAP_TRAIL_N / 2; i++) {
            const int16_t a = i * 2 < t->n ? t->v[i * 2] : LAP_TRAIL_NONE, b = i * 2 + 1 < t->n ? t->v[i * 2 + 1] : LAP_TRAIL_NONE;
            t->v[i] = a > b ? a : b;
        }
        t->n = (int16_t)((t->n + 1) / 2);
        t->slot_ms *= 2;
    }
    const int k = (int)((now - t->t0) / t->slot_ms);
    while (t->n <= k) t->v[t->n++] = LAP_TRAIL_NONE;
    if (v > INT16_MAX) v = INT16_MAX;
    if (v <= LAP_TRAIL_NONE) v = LAP_TRAIL_NONE + 1;
    if (v > t->v[k]) t->v[k] = (int16_t)v;
}
uint32_t lap_trail_secs(const lap_trail_t *t, uint32_t now)
{
    if (!t->slot_ms) return 0;
    const uint32_t s = (now - t->t0) / 1000u;
    return s ? s : 1;
}
bool lap_trail_ends(const lap_trail_t *t, int *lo, int *hi)
{
    bool any = false;
    for (int i = 0; t->slot_ms && i < t->n; i++) {
        if (t->v[i] == LAP_TRAIL_NONE) continue;
        if (!any || t->v[i] < *lo) *lo = t->v[i];
        if (!any || t->v[i] > *hi) *hi = t->v[i];
        any = true;
    }
    return any;
}
void lap_trail_draw(lap_plot_t *p, const lap_trail_t *t, uint32_t now, uint32_t join, uint8_t attr)
{
    int last = -1;
    for (int i = 0; t->slot_ms && i < t->n; i++) {
        if (t->v[i] == LAP_TRAIL_NONE) continue;
        const float x = -((float)(now - t->t0) - (float)i * (float)t->slot_ms) / 1000.0f;
        const bool on = last >= 0 && (i - last <= 3 || (uint32_t)(i - last) * t->slot_ms <= join);
        if (on) lap_plot_line(p, x - (float)(i - last) * (float)t->slot_ms / 1000.0f, t->v[last], x, t->v[i], 1, attr);
        int next = i + 1;
        while (next < t->n && t->v[next] == LAP_TRAIL_NONE) next++;
        if (!on && (next >= t->n || (next - i > 3 && (uint32_t)(next - i) * t->slot_ms > join))) lap_plot_mark(p, x, t->v[i], attr);
        last = i;
    }
}
