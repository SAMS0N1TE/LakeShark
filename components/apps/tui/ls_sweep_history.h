/* A whole SWEEP session on one graph: how many contacts of each kind were in
   view, a column per step. When the columns run out, neighbours are joined and
   the step doubles, so the first minute and the last are always both there. */
#ifndef LS_SWEEP_HISTORY_H
#define LS_SWEEP_HISTORY_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define SWH_COLS 164                    /* two graphs wide: a fold still fills one */
#define SWH_KINDS 5
#define SWH_GAP 0xFF                    /* nobody was looking */
typedef struct {
    uint8_t n[SWH_COLS][SWH_KINDS];
    uint16_t rate[SWH_COLS];            /* everything received, a second */
    int used;
    int64_t step_us, start_us, next_us;
} sweep_history_t;

static inline void sweep_history_begin(sweep_history_t *h, int64_t now)
{
    memset(h, 0, sizeof(*h));
    h->step_us = 1000000;
    h->start_us = h->next_us = now;
}
static inline void sweep_history_fold(sweep_history_t *h)
{
    for (int i = 0; i < SWH_COLS / 2; i++)
        for (int k = 0; k < SWH_KINDS; k++) {
            const uint8_t a = h->n[i * 2][k], b = h->n[i * 2 + 1][k];
            h->n[i][k] = a == SWH_GAP ? b : b == SWH_GAP ? a : a > b ? a : b;
        }
    for (int i = 0; i < SWH_COLS / 2; i++)
        h->rate[i] = h->rate[i * 2] > h->rate[i * 2 + 1] ? h->rate[i * 2] : h->rate[i * 2 + 1];
    h->used = SWH_COLS / 2;
    h->step_us *= 2;
    h->next_us = h->start_us + h->step_us * h->used;
}
/* Call as often as liked; a column is kept once a step. Steps nobody called
   in stay gaps. */
static inline void sweep_history_add(sweep_history_t *h, const unsigned count[SWH_KINDS], float rate, int64_t now)
{
    while (h->step_us && now >= h->next_us) {
        if (h->used == SWH_COLS) { sweep_history_fold(h); continue; }
        const bool late = now >= h->next_us + h->step_us;
        for (int k = 0; k < SWH_KINDS; k++)
            h->n[h->used][k] = late ? SWH_GAP : count[k] > 254 ? 254 : (uint8_t)count[k];
        h->rate[h->used] = late || rate < 0 ? 0 : rate > 65535 ? 65535 : (uint16_t)(rate + .5f);
        h->used++;
        h->next_us += h->step_us;
    }
}
/* The kind on dot `dot` (0 the lowest) of a column `dots` high with `top` its
   full scale, stacked in `order`; -1 where nothing is. A kind that was there
   gets a dot of its own while there is room. */
static inline int sweep_history_dot(const uint8_t n[SWH_KINDS], const unsigned order[SWH_KINDS],
                                    int dot, int dots, int top)
{
    int at = 0;
    if (n[0] == SWH_GAP || top < 1) return -1;
    for (int k = 0; k < SWH_KINDS; k++) {
        const int c = n[order[k]];
        if (!c) continue;
        int h = (c * dots + top / 2) / top;
        if (h < 1) h = 1;
        if (dot < at + h) return dot >= at ? (int)order[k] : -1;
        at += h;
    }
    return -1;
}
static inline int sweep_history_top(const sweep_history_t *h)
{
    int top = 0;
    for (int i = 0; i < h->used; i++) {
        if (h->n[i][0] == SWH_GAP) continue;
        int all = 0;
        for (int k = 0; k < SWH_KINDS; k++) all += h->n[i][k];
        if (all > top) top = all;
    }
    return top;
}
#endif
