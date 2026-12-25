/* See lap_when.h. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_when.h"
#include <stdio.h>
#include <string.h>

void lap_when_clear(lap_when_t *w)
{
    w->slot_ms = 0;
    memset(w->v, 0, (size_t)w->lanes * LAP_WHEN_N);
}
void lap_when_lane(lap_when_t *w, int lane) { if (lane >= 0 && lane < w->lanes) memset(w->v[lane], 0, LAP_WHEN_N); }
void lap_when_hit(lap_when_t *w, int lane, uint32_t now)
{
    if (lane < 0 || lane >= w->lanes) return;
    if (!w->slot_ms) w->slot_ms = 1000;
    while (now / w->slot_ms >= LAP_WHEN_N) {
        for (int i = 0; i < w->lanes; i++)
            for (int k = 0; k < LAP_WHEN_N; k++) {
                const int v = k < LAP_WHEN_N / 2 ? w->v[i][k * 2] + w->v[i][k * 2 + 1] : 0;
                w->v[i][k] = (uint8_t)(v > 255 ? 255 : v);
            }
        w->slot_ms *= 2;
    }
    uint8_t *v = &w->v[lane][now / w->slot_ms];
    if (*v < 255) ++*v;
}
int lap_when_at(const lap_when_t *w, int lane, int c, int cols, uint32_t now)
{
    if (!w->slot_ms || cols < 1 || lane < 0 || lane >= w->lanes) return 0;
    const uint32_t from = (uint32_t)((uint64_t)now * (unsigned)c / (unsigned)cols) / w->slot_ms;
    uint32_t to = (uint32_t)((uint64_t)now * (unsigned)(c + 1) / (unsigned)cols) / w->slot_ms;
    int top = 0;
    if (to > from && c < cols - 1) to--;                /* the next column has that one */
    for (uint32_t k = from; k <= to && k < LAP_WHEN_N; k++) if (w->v[lane][k] > top) top = w->v[lane][k];
    return top;
}
void lap_when_draw(const lap_when_t *w, int lane, int x, int y, int cols, uint32_t now, uint8_t attr)
{
    for (int c = 0; c < cols; c++) {
        const int v = lap_when_at(w, lane, c, cols, now);
        lap_put_cell(x + c, y, !v ? '.' : v < 3 ? '-' : v < 20 ? '=' : '#', v ? attr : LAP_UI_FAINT);
    }
}
static void ago(char *b, size_t n, uint32_t ms)
{
    const uint32_t s = ms / 1000;
    if (s < 100) snprintf(b, n, "-%us", (unsigned)s);
    else if (s < 6000) snprintf(b, n, "-%um", (unsigned)(s / 60));
    else snprintf(b, n, "-%uh", (unsigned)(s / 3600));
}
void lap_when_axis(int x, int y, int cols, uint32_t now, uint8_t attr)
{
    char t[16];
    for (int c = 0; c < cols; c++) lap_put_cell(x + c, y, '-', LAP_UI_FAINT);
    if (cols >= 8) { ago(t, sizeof(t), now); lap_put_str(x, y, t, attr); }
    if (cols >= 22) { ago(t, sizeof(t), now / 2); lap_put_str(x + cols / 2 - 1, y, t, attr); }
    if (cols >= 3) lap_put_str(x + cols - 3, y, "now", attr);
}
