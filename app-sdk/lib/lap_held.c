#include "lap_held.h"
#include <lakeshark_app.h>
#include <lakeshark_ui.h>
#include <stdio.h>
#include <string.h>

static bool before(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }

void lap_held_clear(lap_held_t *h) { memset(h, 0, sizeof(*h)); }
void lap_held_put(lap_held_t *h, uint32_t mask, uint32_t now) {
    const uint32_t diff = mask ^ h->mask;
    for (int i = 0; diff && i < LAP_HELD_LINES; i++) {
        if (!(diff >> i & 1)) continue;
        if (mask >> i & 1) { h->from[i] = now; h->count[i]++; continue; }
        h->last_ms[i] = now - h->from[i];
        if (h->n == LAP_HELD_PRESSES) { memmove(h->past, h->past + 1, sizeof(h->past) - sizeof(h->past[0])); h->n--; }
        h->past[h->n].from = h->from[i]; h->past[h->n].to = now; h->past[h->n++].line = (uint8_t)i;
    }
    h->mask = mask;
    h->used |= mask;
}
uint32_t lap_held_ms(const lap_held_t *h, int i, uint32_t now, bool *on) {
    const bool is = h->mask >> i & 1;
    if (on) *on = is;
    return is ? now - h->from[i] : h->last_ms[i];
}
bool lap_held_at(const lap_held_t *h, int i, uint32_t a, uint32_t b) {
    if (h->mask >> i & 1 && before(h->from[i], b)) return true;
    for (int k = h->n - 1; k >= 0; k--) {
        if (before(h->past[k].to, a)) break;            /* in the order they ended */
        if (h->past[k].line == i && before(h->past[k].from, b) && (h->past[k].to != a || h->past[k].from == a)) return true;
    }
    return false;
}
int lap_held_pick(const lap_held_t *h, int n, int rows, uint8_t *out) {
    uint32_t show = h->used;
    if (n < LAP_HELD_LINES) show &= (1u << n) - 1;
    int have = 0;
    for (int i = 0; i < LAP_HELD_LINES; i++) have += show >> i & 1;
    for (; have > rows; have--) {                       /* the one whose last press began longest ago goes */
        int old = -1;
        for (int i = 0; i < LAP_HELD_LINES; i++) if (show >> i & 1 && !(h->mask >> i & 1) && (old < 0 || before(h->from[i], h->from[old]))) old = i;
        if (old < 0) for (old = 0; !(show >> old & 1); old++) {}
        show &= ~(1u << old);
    }
    int k = 0;
    for (int i = 0; i < LAP_HELD_LINES; i++) if (show >> i & 1) out[k++] = (uint8_t)i;
    return k;
}
int lap_held_draw(const lap_held_t *h, int x, int y, int w, int rows, const lap_held_line_t *line, int n, uint32_t span, uint32_t now) {
    uint8_t pick[LAP_HELD_LINES];
    char t[16];
    size_t name = 1;
    for (int i = 0; i < n; i++) if (strlen(line[i].name) > name) name = strlen(line[i].name);
    const int x0 = x + (int)name + 1, cells = w - (int)name - 1 - 7;
    if (cells < 4 || rows < 1) return 0;
    const uint32_t step = span / (uint32_t)cells;
    const int k = lap_held_pick(h, n, rows, pick);
    for (int r = 0; r < k; r++) {
        const int i = pick[r];
        bool on;
        const uint32_t ms = lap_held_ms(h, i, now, &on);
        lap_put_str(x, y + r, line[i].name, line[i].attr);
        /* cells stand on whole steps of the clock, so a mark moves and does not change its length */
        const uint32_t end = now / step * step + step;
        for (int c = 0; c < cells; c++) {
            const uint32_t a = end - (uint32_t)(cells - c) * step;
            const bool is = lap_held_at(h, i, a, a + step);
            lap_put_cell(x0 + c, y + r, is ? '=' : '.', is ? line[i].attr : LAP_UI_FAINT);
        }
        if (ms < 1000) snprintf(t, sizeof(t), "%4u ms", (unsigned)ms); else if (ms < 100000) snprintf(t, sizeof(t), "%5.1f s", (double)ms / 1000); else snprintf(t, sizeof(t), "%3u min", (unsigned)(ms / 60000));
        lap_put_str(x + w - 7, y + r, t, on ? LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK) : LAP_UI_DIM);
    }
    return k;
}
