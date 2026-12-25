/* See lap_lanes.h. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_lanes.h"
#include <stdio.h>
#include <string.h>

#define N LAP_LANE_SLOTS
static const uint32_t MS[LAP_LANE_SPANS] = { 10000, 320000 };

/* The lane brought up to `now`; time in between was not listened. */
static uint8_t *slot(lap_lane_t *l, int span, uint32_t now)
{
    const uint32_t t = now / MS[span];
    if ((int32_t)(t - l->at[span]) > 0) {
        const uint32_t gone = t - l->at[span];
        for (uint32_t i = 1; i <= (gone < N ? gone : N); i++) l->s[span][(l->at[span] + i) % N] = 0;
        if (gone >= N) memset(l->s[span], 0, N);
        l->at[span] = t;
    }
    return &l->s[span][l->at[span] % N];
}
void lap_lane_clear(lap_lane_t *l) { memset(l, 0, sizeof(*l)); }
void lap_lane_look(lap_lane_t *l, uint32_t now)
{
    for (int k = 0; k < LAP_LANE_SPANS; k++) { uint8_t *v = slot(l, k, now); if (!*v) *v = 1; }
}
void lap_lane_hit(lap_lane_t *l, uint32_t now, unsigned times)
{
    for (int k = 0; k < LAP_LANE_SPANS; k++) {
        uint8_t *v = slot(l, k, now);
        const unsigned n = (*v ? *v : 1u) + (times > 255 ? 255 : times);
        *v = (uint8_t)(n > 255 ? 255 : n);
    }
}
/* The slot `ago` slots back, 0 where the lane does not reach. */
static int back(const lap_lane_t *l, int span, uint32_t now, int ago)
{
    const int32_t behind = (int32_t)(now / MS[span] - l->at[span]), a = ago - behind;
    if (a < 0 || a >= N || (uint32_t)a > l->at[span]) return 0;
    return l->s[span][(l->at[span] - (uint32_t)a) % N];
}
void lap_lane_share(const lap_lane_t *l, uint32_t now, int span, int *listened, int *heard)
{
    int a = 0, b = 0;
    for (int i = 0; i < N; i++) { const int v = back(l, span, now, i); a += v > 0; b += v > 1; }
    if (listened) *listened = a * 100 / N;
    if (heard) *heard = a ? b * 100 / a : 0;
}
/* The busiest slot under column c of w. */
static int column(const lap_lane_t *l, int span, uint32_t now, int c, int w)
{
    const int from = (w - 1 - c) * N / w;
    int to = (w - c) * N / w, top = 0;
    if (to <= from) to = from + 1;
    for (int i = from; i < to; i++) { const int v = back(l, span, now, i); if (v > top) top = v; }
    return top;
}
void lap_lane_mark(const lap_lane_t *l, int x, int y, int w, uint32_t now, int span, char mark, uint8_t attr)
{
    for (int c = 0; c < w; c++) if (column(l, span, now, c, w) > 1) lap_put_cell(x + c, y, mark, attr);
}
void lap_lane_draw(const lap_lane_t *l, int x, int y, int w, uint32_t now, int span, uint8_t attr)
{
    for (int c = 0; c < w; c++) {
        const int top = column(l, span, now, c, w);
        if (!top) continue;
        const int heard = top - 1;
        lap_put_cell(x + c, y, !heard ? '.' : heard < 3 ? '-' : heard < 20 ? '=' : '#', heard ? attr : LAP_UI_FAINT);
    }
}
void lap_lane_axis(int x, int y, int w, int span, uint8_t attr)
{
    static const char *const T[LAP_LANE_SPANS][2] = { { "-15m", "-7m" }, { "-8h", "-4h" } };
    for (int c = 0; c < w; c++) lap_put_cell(x + c, y, '-', LAP_UI_FAINT);
    if (w >= 7) lap_put_str(x, y, T[span][0], attr);
    if (w >= 20) lap_put_str(x + w / 2 - 1, y, T[span][1], attr);
    if (w >= 3) lap_put_str(x + w - 3, y, "now", attr);
}
const char *lap_lane_span_name(int span) { return span == LAP_LANE_8H ? "8 HOURS" : "15 MIN"; }
