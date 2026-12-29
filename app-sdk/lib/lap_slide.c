/* See lap_slide.h. */
#include "lap_slide.h"
#include <math.h>
#include <string.h>

static float step_s(uint32_t *was)
{
    const uint32_t now = lap_millis(), d = now - *was;
    *was = now;
    return d > 100 ? 0.1f : d / 1000.0f;
}

void lap_sheet_set(lap_sheet_t *s, bool open) { s->open = open; s->held = false; }

bool lap_sheet_draw(lap_sheet_t *s, int rows, const char *title, uint8_t attr, int *x, int *y, int *w)
{
    const int cols = lap_cols(), h = lap_rows();
    if (rows > h - LAP_SHEET_HANDLE - 1) rows = h - LAP_SHEET_HANDLE - 1;
    if (rows < 1) return false;
    int cw = 10, ch = 17;
    lap_cell_px(&cw, &ch);
    const float dt = step_s(&s->ms), tall = (float)(rows * ch);
    lap_touch_t t;
    const bool down = lap_touch(&t) && t.down;
    if (down && !s->held && s->ms && (t.y0 != s->y0 || !s->moved)) {
        const int top = h - LAP_SHEET_HANDLE - (int)(s->up * rows + 0.5f);
        if (t.y0 >= top * ch && t.y0 < (top + LAP_SHEET_HANDLE) * ch && t.x0 > 2 * cw) {
            s->held = true; s->moved = false;
            s->y0 = t.y0; s->last = t.y; s->from = s->up; s->speed = 0;
        }
    }
    if (s->held && down) {
        if (t.y - t.y0 > ch / 2 || t.y0 - t.y > ch / 2) s->moved = true;
        if (s->moved) {
            s->up = s->from + (float)(t.y0 - t.y) / tall;
            s->up = s->up < 0 ? 0 : s->up > 1 ? 1 : s->up;
        }
        if (dt > 0) s->speed = s->speed * 0.6f + 0.4f * (float)(s->last - t.y) / tall / dt;
        s->last = t.y;
    } else {
        if (s->held && s->moved) s->open = s->speed > 1.2f || (s->speed > -1.2f && s->up > 0.5f);
        s->held = false;
        if (!down) s->moved = false;
        const float to = s->open ? 1 : 0, go = dt * 6;
        s->up = s->up < to ? (s->up + go > to ? to : s->up + go) : s->up - go < to ? to : s->up - go;
    }
    const int show = (int)(s->up * rows + 0.5f);
    s->rows = show;
    s->top = h - LAP_SHEET_HANDLE - show;
    lap_fill(0, s->top, cols, h - s->top, ' ', attr);
    lap_hline(0, s->top, cols, '=', attr);
    /* Match the grid parity so both shoulders have the same width. */
    const int at = (cols - cols / 5) / 2, bar = cols - 2 * at;
    lap_fill(at, s->top, bar, 1, LAP_BLOCK, attr);
    if (title && *title) lap_put_str((cols - (int)strlen(title)) / 2, s->top + 1, title, attr);
    lap_put_str(at - 3, s->top + 1, s->open ? "v" : "^", attr);
    lap_put_str(at + bar + 2, s->top + 1, s->open ? "v" : "^", attr);
    if (x) *x = 1;
    if (y) *y = s->top + LAP_SHEET_HANDLE;
    if (w) *w = cols - 2;
    return show > 0;
}
bool lap_sheet_key(lap_sheet_t *s, lap_key_t key)
{
    if (key != LAP_KEY_BACK || !s->open) return false;
    lap_sheet_set(s, false);
    return true;
}
bool lap_sheet_touch(lap_sheet_t *s, int col, int row)
{
    (void)col;
    if (row >= s->top && row < s->top + LAP_SHEET_HANDLE) { lap_sheet_set(s, !s->open); return true; }
    if (s->open && row < s->top) { lap_sheet_set(s, false); return true; }
    return false;
}

void lap_pages_go(lap_pages_t *p, int page)
{
    if (page < 0 || page >= p->n || page == p->at) return;
    p->off += (float)((page - p->at) * p->w);
    if (p->off > p->w) p->off = (float)p->w;                     /* a jump slides in from beside */
    if (p->off < -p->w) p->off = (float)-p->w;
    p->at = page;
}
void lap_pages_step(lap_pages_t *p, int n, int top, int bottom)
{
    p->n = n;
    p->w = lap_cols();
    if (p->at >= n) { p->at = n - 1; p->off = 0; }
    int cw = 10, ch = 17;
    lap_cell_px(&cw, &ch);
    const float dt = step_s(&p->ms);
    lap_touch_t t;
    const bool down = lap_touch(&t) && t.down;
    if (down && !p->held) {
        p->held = true;
        p->drag = false;
        p->x0 = t.y0 >= top * ch && t.y0 < bottom * ch && t.x0 > 3 * cw ? t.x0 : -1;
        p->last = t.x; p->speed = 0;
    }
    if (down && p->x0 >= 0) {
        const int dx = t.x - t.x0, dy = t.y - t.y0;
        if (!p->drag && (dx > cw * 3 / 2 || -dx > cw * 3 / 2) && (dx > 0 ? dx : -dx) > (dy > 0 ? dy : -dy)) p->drag = true;
        if (p->drag) {
            p->off = (float)dx / cw;
            if ((p->at == 0 && p->off > 0) || (p->at == n - 1 && p->off < 0)) p->off /= 4;     /* the end gives a little */
        }
        if (dt > 0) p->speed = p->speed * 0.6f + 0.4f * (float)(t.x - p->last) / cw / dt;
        p->last = t.x;
        if (p->drag) return;
    }
    if (!down) {
        if (p->held && p->drag) {
            const float w = (float)lap_cols();
            const int turn = p->off < -w / 3 || p->speed < -w ? 1 : p->off > w / 3 || p->speed > w ? -1 : 0;
            if (turn && p->at + turn >= 0 && p->at + turn < n) { p->at += turn; p->off += turn * w; }
        }
        p->held = p->drag = false;
    }
    const float go = dt * 8 * (fabsf(p->off) + 4);
    p->off = fabsf(p->off) <= go ? 0 : p->off > 0 ? p->off - go : p->off + go;
}
bool lap_pages_x(const lap_pages_t *p, int page, int *x)
{
    const int w = lap_cols();
    *x = (page - p->at) * w + (int)floorf(p->off + 0.5f);
    return page >= 0 && page < p->n && *x > -w && *x < w;
}
