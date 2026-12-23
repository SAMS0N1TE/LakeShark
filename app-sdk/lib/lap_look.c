/* See lap_look.h. The strokes and bars are the drop-down's own (ls_sheet.c). */
#include "lakeshark_app.h"
#include "lap_look.h"
#include <math.h>
#include <string.h>

/* On a 24 x 24 field. L: x0 y0 x1 y1. A: middle, radius, from and to in
   degrees, clockwise from the right. H: the right half of a disc, filled. */
#define L(x0, y0, x1, y1) { 'L', x0, y0, x1, y1, 0 }
#define A(x, y, r, from, to) { 'A', x, y, r, from, to }
#define O(x, y, r) { 'A', x, y, r, 0, 360 }
#define SPEAKER L(3, 9, 7, 9), L(7, 9, 12, 4.5f), L(12, 4.5f, 12, 19.5f), L(12, 19.5f, 7, 15), L(7, 15, 3, 15), L(3, 15, 3, 9)
static const lap_stroke_t SOUND[] = { SPEAKER, A(12, 12, 4.2f, -45, 45), A(12, 12, 8.2f, -48, 48) };
static const lap_stroke_t MUTED[] = { SPEAKER, L(16, 9.2f, 21.5f, 14.8f), L(21.5f, 9.2f, 16, 14.8f) };
static const lap_stroke_t SUN[] = { O(12, 12, 4), L(12, 2.5f, 12, 5), L(12, 19, 12, 21.5f), L(2.5f, 12, 5, 12), L(19, 12, 21.5f, 12),
                                L(5.3f, 5.3f, 7, 7), L(17, 17, 18.7f, 18.7f), L(5.3f, 18.7f, 7, 17), L(17, 7, 18.7f, 5.3f) };
static const lap_stroke_t MOON[] = { A(12, 12, 9, 0, 270), A(17.1f, 6.9f, 6.42f, 52.6f, 217.4f) };
static const lap_stroke_t LOCK[] = { L(5, 11, 19, 11), L(19, 11, 19, 20.5f), L(19, 20.5f, 5, 20.5f), L(5, 20.5f, 5, 11),
                                 L(8, 11, 8, 7.5f), A(12, 7.5f, 4, 180, 360), L(16, 7.5f, 16, 11), L(12, 14.8f, 12, 16.8f) };
static const lap_stroke_t THEME[] = { O(12, 12, 9), { 'H', 12, 12, 9, 0, 0 } };
static const lap_stroke_t HOME[] = { L(3, 11.5f, 12, 3.5f), L(12, 3.5f, 21, 11.5f), L(5.8f, 9.5f, 5.8f, 20.5f), L(5.8f, 20.5f, 18.2f, 20.5f),
                                 L(18.2f, 20.5f, 18.2f, 9.5f), L(10, 20.5f, 10, 14.5f), L(10, 14.5f, 14, 14.5f), L(14, 14.5f, 14, 20.5f) };
static const lap_stroke_t MESH[] = { O(12, 5, 2.4f), O(5, 18.5f, 2.4f), O(19, 18.5f, 2.4f), L(10.8f, 7.4f, 6.2f, 16.1f),
                                 L(13.2f, 7.4f, 17.8f, 16.1f), L(7.6f, 18.5f, 16.4f, 18.5f) };
static const lap_stroke_t RADIO[] = { O(12, 9.5f, 1), L(12, 11, 12, 21), L(8.5f, 21, 15.5f, 21), A(12, 9.5f, 4.8f, -48, 48), A(12, 9.5f, 4.8f, 132, 228),
                                  A(12, 9.5f, 8.8f, -48, 48), A(12, 9.5f, 8.8f, 132, 228) };
#define TOOTH(x, y) L(12 + (x) * 6.6f, 12 + (y) * 6.6f, 12 + (x) * 9.2f, 12 + (y) * 9.2f)
static const lap_stroke_t GEAR[] = { O(12, 12, 6.4f), O(12, 12, 2.4f), TOOTH(0.924f, 0.383f), TOOTH(0.383f, 0.924f), TOOTH(-0.383f, 0.924f),
                                 TOOTH(-0.924f, 0.383f), TOOTH(-0.924f, -0.383f), TOOTH(-0.383f, -0.924f), TOOTH(0.383f, -0.924f), TOOTH(0.924f, -0.383f) };
static const lap_stroke_t EDGE[] = { L(20.5f, 4, 20.5f, 20), L(16.5f, 12, 4, 12), L(4, 12, 9, 7), L(4, 12, 9, 17) };
static const lap_stroke_t GRID[] = { L(4, 4, 10, 4), L(10, 4, 10, 10), L(10, 10, 4, 10), L(4, 10, 4, 4), L(14, 4, 20, 4), L(20, 4, 20, 10), L(20, 10, 14, 10), L(14, 10, 14, 4),
                                 L(4, 14, 10, 14), L(10, 14, 10, 20), L(10, 20, 4, 20), L(4, 20, 4, 14), L(14, 14, 20, 14), L(20, 14, 20, 20), L(20, 20, 14, 20), L(14, 20, 14, 14) };
#undef L
#undef A
#undef O
#define M(m) { m, sizeof(m) / sizeof(m[0]) }
static const struct { const lap_stroke_t *s; int n; } MARK[LAP_MARKS] = {
    { NULL, 0 }, M(SOUND), M(MUTED), M(SUN), M(MOON), M(LOCK), M(THEME), M(HOME), M(MESH), M(RADIO), M(GEAR), M(EDGE), M(GRID) };
#undef M

/* Twelve bars, 5 px from one to the next and 3 wide. A bit is 2 px of one, the lowest its top. */
static const uint32_t BARS[LAP_MARKS][12] = {
    [LAP_MARK_SOUND] = { 0x001FF800, 0x001FF800, 0x001FF800, 0x007FFE00, 0x03FFFFC0, 0x1FFFFFF8, 0x00000000, 0x000FF000, 0x01C00380, 0x003FFC00, 0x1E000078, 0x01FFFF80 },
    [LAP_MARK_MUTED] = { 0x001FF800, 0x001FF800, 0x001FF800, 0x007FFE00, 0x03FFFFC0, 0x1FFFFFF8, 0x00000000, 0x00700E00, 0x000E7000, 0x0003C000, 0x000E7000, 0x00700E00 },
    [LAP_MARK_MOON] = { 0x00000000, 0x001FFC00, 0x01FFFFC0, 0x0FFFFFF0, 0x1FFFFFFC, 0x3FF03FFE, 0x7FFE0000, 0x7FF00000, 0x7FC00000, 0x3F800000, 0x1F800000, 0x03C00000 },
    [LAP_MARK_LOCK] = { 0x00000000, 0x7FFF8000, 0x7FFFFFE0, 0x7FFF81FC, 0x7FFF801E, 0x7E0F800F, 0x7E0F800F, 0x7FFF801E, 0x7FFF81FC, 0x7FFFFFE0, 0x7FFF8000, 0x00000000 },
    [LAP_MARK_THEME] = { 0x001FF800, 0x01E00780, 0x0F0000F0, 0x1C000038, 0x3800001C, 0x7000000E, 0x7FFFFFFE, 0x3FFFFFFC, 0x1FFFFFF8, 0x0FFFFFF0, 0x01FFFF80, 0x001FF800 },
    [LAP_MARK_HOME] = { 0x0001C000, 0x00007800, 0x7FFFFE00, 0x7FFFFFC0, 0x7FFFFFF0, 0x0007FFFE, 0x0007FFFE, 0x7FFFFFF0, 0x7FFFFFC0, 0x7FFFFE00, 0x00007800, 0x0001C000 },
    [LAP_MARK_MESH] = { 0x1F800000, 0x7FE00000, 0x7FFC0000, 0x1F878000, 0x06007FF0, 0x060003FC, 0x060003FC, 0x06007FF0, 0x1F878000, 0x7FFC0000, 0x7FE00000, 0x1F800000 },
    [LAP_MARK_RADIO] = { 0x0003FFC0, 0x003C003C, 0x00000000, 0x0000FF00, 0x780700E0, 0x7FF87E00, 0x7FF87E00, 0x780700E0, 0x0000FF00, 0x00000000, 0x003C003C, 0x0003FFC0 },
    [LAP_MARK_GEAR] = { 0x00000000, 0x00FE0000, 0x7FFFFFFE, 0x00FE0000, 0x00000000, 0x00000FE0, 0x7FFFFFFE, 0x00000FE0, 0x00000000, 0x000FE000, 0x7FFFFFFE, 0x000FE000 },
    [LAP_MARK_GRID] = { 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x00000000, 0x00000000, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC },
};

#define COLS 24                     /* the largest mark, in cells */
#define ROWS 14
static float seg(float px, float py, float x0, float y0, float x1, float y1)
{
    const float dx = x1 - x0, dy = y1 - y0, len = dx * dx + dy * dy;
    px -= x0; py -= y0;
    float t = len > 0 ? (px * dx + py * dy) / len : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    px -= t * dx; py -= t * dy;
    return px * px + py * py;
}
void lap_look_strokes(int x, int y, int w, int h, const lap_stroke_t *s, int n, uint8_t attr)
{
    static const uint8_t BIT[4][2] = { { 1, 8 }, { 2, 16 }, { 4, 32 }, { 64, 128 } };
    uint8_t dot[ROWS][COLS];
    if (w < 1 || h < 1 || !s) return;
    if (w > COLS) { x += (w - COLS) / 2; w = COLS; }
    if (h > ROWS) { y += (h - ROWS) / 2; h = ROWS; }
    int cw = 10, ch = 17;
    lap_cell_px(&cw, &ch);
    if (cw < 1 || ch < 1) { cw = 10; ch = 17; }
    memset(dot, 0, sizeof(dot));
    const float dx = cw / 2.0f, dy = ch / 4.0f;                 /* a dot, in pixels */
    const float px = w * cw < h * ch ? (float)(w * cw) : (float)(h * ch);
    const float k = 24.0f / px;                                 /* the field over a pixel */
    const float ox = (w * cw - px) / 2, oy = (h * ch - px) / 2;
    float half = 0.95f, dotw = (dx > dy ? dx : dy) * k * 0.52f;  /* never thinner than a dot */
    if (half < dotw) half = dotw;
    for (int r = 0; r < h * 4; r++) for (int c = 0; c < w * 2; c++) {
        const float fx = ((c + 0.5f) * dx - ox) * k, fy = ((r + 0.5f) * dy - oy) * k;
        bool on = false;
        for (int i = 0; i < n && !on; i++) {
            if (s[i].kind == 'L') on = seg(fx, fy, s[i].a, s[i].b, s[i].c, s[i].d) <= half * half;
            else {
                const float ex = fx - s[i].a, ey = fy - s[i].b, d = sqrtf(ex * ex + ey * ey);
                if (s[i].kind == 'H') { on = ex >= 0 && d <= s[i].c; continue; }
                if (fabsf(d - s[i].c) > half) continue;
                float at = atan2f(ey, ex) * 57.29578f - s[i].d;
                at -= 360 * floorf(at / 360);
                on = at <= s[i].e - s[i].d;
            }
        }
        if (on) dot[r / 4][c / 2] |= BIT[r & 3][c & 1];
    }
    for (int r = 0; r < h; r++) for (int c = 0; c < w; c++)
        if (dot[r][c]) lap_put_cell(x + c, y + r, LAP_BRAILLE(dot[r][c]), attr);
}
void lap_look_mark(int x, int y, int w, int h, int mark, uint8_t attr)
{
    if (mark > LAP_MARK_NONE && mark < LAP_MARKS) lap_look_strokes(x, y, w, h, MARK[mark].s, MARK[mark].n, attr);
}
bool lap_look_bars(int x, int y, int mark, uint8_t attr)
{
    if (mark <= LAP_MARK_NONE || mark >= LAP_MARKS || !(BARS[mark][5] | BARS[mark][2])) return false;
    for (int b = 0; b < 12; b++) for (int r = 0; r < LAP_LOOK_BARS_H; r++) {
        const uint32_t v = BARS[mark][b] >> (r * 4) & 15;
        const int top = (v & 3) != 0, low = (v >> 2) != 0;
        if (top || low) lap_put_cell(x + b, y + r, LAP_QUAD(top, 0, low, 0), attr);
    }
    return true;
}
void lap_look_fader(int x, int y, int w, int h, int pct, uint8_t lit, uint8_t tip, uint8_t off)
{
    if (h < 1) return;
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    const int full = (pct * h + 99) / 100;
    for (int i = 0; i < h; i++)                                 /* two of the cell's three rows: bars with a gap */
        lap_fill(x, y + h - 1 - i, w, 1, LAP_SEXT(0x3c), i + 1 == full ? tip : i < full ? lit : off);
}
int lap_look_fader_at(int y, int h, int row)
{
    if (h < 2) return 0;
    const int v = (y + h - 1 - row) * 100 / (h - 1);
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
