/* See lap_quiet.h. */
#include "lap_quiet.h"
#include <string.h>

void lap_quiet_clear(lap_quiet_t *q, int n)
{
    memset(q, 0, sizeof(*q));
    q->n = (uint16_t)(n < 0 ? 0 : n > LAP_QUIET_MAX ? LAP_QUIET_MAX : n);
    for (int i = 0; i < q->n; i++) q->top[i] = INT16_MIN;
}
void lap_quiet_learn(lap_quiet_t *q, const int16_t *v)
{
    for (int i = 0; i < q->n; i++) if (v[i] > q->top[i]) q->top[i] = v[i];
    if (q->looks < UINT16_MAX) q->looks++;
}
int lap_quiet_top(const lap_quiet_t *q, int i)
{
    int t = q->top[i];
    if (i > 0 && q->top[i - 1] > t) t = q->top[i - 1];
    if (i + 1 < q->n && q->top[i + 1] > t) t = q->top[i + 1];
    return t;
}
int lap_quiet_over(const lap_quiet_t *q, const int16_t *v, int margin, int *first, int *last)
{
    int at = -1, best = 0;
    if (!q->looks) return 0;
    for (int i = 0; i < q->n; i++) {
        const int d = v[i] - lap_quiet_top(q, i);
        if (d >= margin && d > best) { best = d; at = i; }
    }
    if (at < 0) return 0;
    int a = at, b = at;
    while (a > 0 && v[a - 1] - lap_quiet_top(q, a - 1) >= margin) a--;
    while (b + 1 < q->n && v[b + 1] - lap_quiet_top(q, b + 1) >= margin) b++;
    if (first) *first = a;
    if (last) *last = b;
    return best;
}
