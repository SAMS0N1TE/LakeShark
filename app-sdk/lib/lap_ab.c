#include "lap_ab.h"
#include <math.h>
#include <string.h>

void lap_ab_clear(lap_ab_t *a, uint32_t block_ms, int keep)
{
    memset(a, 0, sizeof(*a));
    a->block_ms = block_ms ? block_ms : 1;
    a->keep = (uint8_t)(keep < 3 ? 3 : keep > LAP_AB_BLOCKS ? LAP_AB_BLOCKS : keep);
}
void lap_ab_add(lap_ab_t *a, float v, uint32_t now)
{
    if (a->in && now - a->from >= a->block_ms) {
        /* a block with a pause in it counts all the same; the next begins with this reading */
        a->v[a->at] = a->sum / (float)a->in;
        a->at = (uint8_t)((a->at + 1) % a->keep);
        if (a->n < a->keep) a->n++;
        a->in = 0; a->sum = 0;
    }
    if (!a->in) a->from = now;
    a->sum += v; a->in++;
}
int lap_ab_blocks(const lap_ab_t *a) { return a->n; }
float lap_ab_mean(const lap_ab_t *a)
{
    if (!a->n) return a->in ? a->sum / (float)a->in : 0;
    float s = 0;
    for (int i = 0; i < a->n; i++) s += a->v[i];
    return s / (float)a->n;
}
float lap_ab_error(const lap_ab_t *a)
{
    if (a->n < 3) return LAP_AB_OPEN;
    const float m = lap_ab_mean(a);
    float q = 0;
    for (int i = 0; i < a->n; i++) q += (a->v[i] - m) * (a->v[i] - m);
    const float df = (float)(a->n - 1), t = 1.96f + 2.4f / df + 4.6f / (df * df);     /* Student's t, 95 %, within 2 % from two degrees on */
    /* Blocks that follow each other are still a little alike when the level drifts: how much,
       from neighbour to neighbour, and fewer of them count for as much. */
    const int old = a->n < a->keep ? 0 : a->at;
    float side = 0;
    for (int i = 1; i < a->n; i++) side += (a->v[(old + i) % a->n] - m) * (a->v[(old + i - 1) % a->n] - m);
    float like = q > 0 ? side / q : 0;
    like += (1 + 3 * like) / (float)a->n;           /* a short row makes it look smaller */
    if (like < 0) like = 0;
    if (like > 0.8f) like = 0.8f;
    return t * sqrtf(q / df / (float)a->n * (1 + like) / (1 - like));
}
lap_ab_answer_t lap_ab_compare(float a, float ea, float b, float eb, float least)
{
    lap_ab_answer_t r = { b - a, LAP_AB_OPEN, LAP_AB_UNSURE };
    if (ea >= LAP_AB_OPEN || eb >= LAP_AB_OPEN) return r;
    r.error = sqrtf(ea * ea + eb * eb);
    const float d = fabsf(r.diff);
    if (d > r.error && d >= least) r.verdict = r.diff > 0 ? LAP_AB_MORE : LAP_AB_LESS;
    else if (d + r.error < 2 * least || (d < least && d > r.error)) r.verdict = LAP_AB_SAME;
    return r;
}
