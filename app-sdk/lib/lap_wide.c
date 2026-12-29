/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lap_wide.h"
#include <math.h>
#include <stdbool.h>
#include <string.h>

/* The band's quiet level: a quarter of the bins were never seen above it. A
   sender that never pauses is loud in its own bins only, so it does not hide. */
static int quiet(const lap_wide_t *w)
{
    uint8_t count[128] = {0};
    for (int i = 0; i < w->bins; i++) count[-lap_wide_held(w, (unsigned)i, 100)]++;
    int seen = 0, k = 127;
    for (; k > 0; k--) { seen += count[k]; if (seen * 4 > w->bins) break; }
    return -k;
}

int lap_wide_find(const lap_wide_t *w, float first, float step, lap_wide_say_t *out, int max)
{
    int8_t q[LAP_WIDE_BINS];
    bool used[LAP_WIDE_BINS] = {0};
    int n = 0;
    if (w->rows < LAP_WIDE_ROWS || w->bins < 5) return 0;
    const int over = quiet(w) + LAP_WIDE_GATE, last = w->bins - 1, rows = w->rows < LAP_WIDE_KEPT ? w->rows : LAP_WIDE_KEPT;
    for (int i = 0; i <= last; i++) q[i] = (int8_t)lap_wide_held(w, (unsigned)i, LAP_WIDE_BUSY);
    while (n < max) {
        /* The strongest: four bins of five hold its level. */
        int from = -1, level = over - 1;
        for (int i = 0; i + 4 <= last; i++) {
            int low = 1, second = 1;
            bool unnamed = true;
            for (int k = i; k < i + 5; k++) {
                unnamed &= !used[k];
                if (q[k] < low) { second = low; low = q[k]; }
                else if (q[k] < second) second = q[k];
            }
            if (unnamed && second > level) { level = second; from = i; }
        }
        if (from < 0) break;
        /* As far as it holds that level, one ragged bin at a time allowed. */
        const int cut = level - LAP_WIDE_SIDE > over ? level - LAP_WIDE_SIDE : over;
        int to = from + 4;
        while (q[from] < cut) from++;
        while (q[to] < cut) to--;
        while (from > 0 && !used[from - 1] && (q[from - 1] >= cut || (from > 1 && !used[from - 2] && q[from - 2] >= cut))) from -= q[from - 1] >= cut ? 1 : 2;
        while (to < last && !used[to + 1] && (q[to + 1] >= cut || (to + 1 < last && !used[to + 2] && q[to + 2] >= cut))) to += q[to + 1] >= cut ? 1 : 2;
        const bool beside = (from > 0 && used[from - 1]) || (to < last && used[to + 1]);
        int sum = 0, on = 0, uneven = 0;
        for (int k = from; k <= to; k++) {
            used[k] = true;
            sum += q[k];
            uneven += lap_wide_held(w, (unsigned)k, LAP_WIDE_BUSY / 2) - q[k] > LAP_WIDE_SIDE;
            for (int r = 0; r < rows; r++) on += w->dbm[r][k] >= cut;
        }
        /* Right beside a stronger one: the foot of that, or what it hides half of. */
        if (beside || to - from < 5) continue;
        const int bins = to - from + 1;
        const float width = (float)bins * step, mhz = first + step * (float)(from + to) / 2;
        const float ch = (mhz - 2412) / 5, off = fabsf(ch - roundf(ch)) * 5;
        const bool at_edge = from == 0 || to == last;
        lap_wide_say_t *s = &out[n++];
        *s = (lap_wide_say_t){ LAP_WIDE_OTHER, (uint8_t)(on * 100 / (bins * rows)), mhz, width, (float)sum / (float)bins };
        /* One sender holds one level while it is on. Where half as often is much louder, the run is what several
         * networks leave between them, and its width says nothing. Nor does it when it is so weak that the band's quiet
         * level cuts its sides off. */
        if (uneven * 4 > bins || level - cut < LAP_WIDE_CLEAR) continue;
        if (width >= 7 && width <= 12.1f && !at_edge) s->kind = LAP_WIDE_NARROW;
        else if (width >= 15.5f && width <= 20.2f) s->kind = off >= 1.6f && !at_edge ? LAP_WIDE_OFFSET : LAP_WIDE_WIFI;
    }
    return n;
}

int lap_wide_again(lap_wide_past_t *p, lap_wide_say_t say[LAP_WIDE_SAYS], int n)
{
    if (n < 0 || n > LAP_WIDE_SAYS) return 0;
    lap_wide_say_t now[LAP_WIDE_SAYS] = {0};
    if (n) memcpy(now, say, (size_t)n * sizeof(*say));
    int kept = 0;
    for (int i = 0; i < n; i++) {
        bool again = false;
        for (int r = 0; r < 2; r++)
            for (int k = 0; k < p->n[r]; k++)
                again |= p->was[r][k].kind == now[i].kind && fabsf(p->was[r][k].mhz - now[i].mhz) < 1.6f && fabsf(p->was[r][k].width - now[i].width) < 2.1f;
        if (again) say[kept++] = now[i];
    }
    memcpy(p->was[1], p->was[0], sizeof(p->was[0]));
    p->n[1] = p->n[0];
    memcpy(p->was[0], now, sizeof(now));
    p->n[0] = (uint8_t)n;
    return kept;
}
