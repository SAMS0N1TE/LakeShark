/* Frosted glass and marks. See ls_sheet.h. */
#include "ls_slide.h"

#if LS_HAS_SLIDES
#include "ls_sheet.h"
#include <string.h>

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void ls_sheet_aim(ls_sheet_t *s, uint16_t *px, int pw, int ph, int turned)
{
    *s = (ls_sheet_t){ .px = px, .pw = pw, .ph = ph, .w = turned ? ph : pw, .h = turned ? pw : ph };
    if (turned == 1) { s->o = (ph - 1) * pw; s->sx = -pw; s->sy = 1; }
    else if (turned == 2) { s->o = pw - 1; s->sx = pw; s->sy = -1; }
    else { s->sx = 1; s->sy = pw; }
}

tui_rect ls_sheet_panel(const ls_sheet_t *s, tui_rect r)
{
    r = tui_rect_intersect(r, tui_rect_make(0, 0, s->w, s->h));
    if (s->sx == 1) return r;
    if (s->sx < 0) return tui_rect_make(r.y, s->w - r.x - r.w, r.h, r.w);
    return tui_rect_make(s->h - r.y - r.h, r.x, r.h, r.w);
}

void ls_sheet_fill(const ls_sheet_t *s, tui_rect r, uint16_t ink)
{
    r = ls_sheet_panel(s, r);
    for (int y = r.y; y < r.y + r.h; y++) {
        uint16_t *p = s->px + (size_t)y * s->pw + r.x;
        for (int x = 0; x < r.w; x++) p[x] = ink;
    }
}

/* ------------------------------------------------------------- frost */

/* Red, green and blue in one word, 10 bits apart. Each is 0..119, so eight of
   them added up still fit, with room for the grain that hides the steps. */
#define PACK(r, g, b) ((uint32_t)(r) << 20 | (uint32_t)(g) << 10 | (uint32_t)(b))
#define SEVEN 0x07F1FC7Fu
#define HALF  PACK(4, 4, 4)
#define MOST  119
#define GAIN  100                     /* of 256: how much of the app's light comes through */

static void soften(const uint32_t *in, uint32_t *out, int n, int step, int lines, int next)
{
    for (int l = 0; l < lines; l++, in += next, out += next)
        for (int i = 0; i < n; i++) {
#define AT(k) in[clampi(i + (k), 0, n - 1) * step]
            const uint32_t sum = AT(-2) + AT(2) + ((AT(-1) + AT(0) + AT(1)) << 1);
#undef AT
            out[i * step] = (sum + HALF) >> 3 & SEVEN;
        }
}

bool ls_frost_take(ls_frost_t *f, const uint16_t *app, int pw, int ph, tui_rect r, uint16_t tint)
{
    const bool same = !memcmp(&r, &f->r, sizeof(r));
    f->r = r;
    f->cols = (r.w + LS_FROST_STEP - 1) / LS_FROST_STEP;
    f->rows = (r.h + LS_FROST_STEP - 1) / LS_FROST_STEP;
    const int n = f->cols * f->rows;
    uint32_t *work = f->v + n;
    const int t[3] = { tint >> 11 << 3, (tint >> 5 & 63) << 2, (tint & 31) << 3 };
    f->light = t[1] >= 128;
    for (int by = 0; by < f->rows; by++) {
        const uint16_t *a = app + (size_t)clampi(r.y + by * LS_FROST_STEP + 1, 0, ph - 1) * pw + r.x;
        const uint16_t *b = app + (size_t)clampi(r.y + by * LS_FROST_STEP + 5, 0, ph - 1) * pw + r.x;
        for (int bx = 0; bx < f->cols; bx++, a += LS_FROST_STEP, b += LS_FROST_STEP) {
            int c[3] = { 0, 0, 0 };                 /* eight pixels of 5 bits add up to 8 */
            const int over = r.x + bx * LS_FROST_STEP + 7 - (pw - 1);
            for (int k = 0; k < 8; k += 2) {
                const uint16_t p = a[over > 0 ? k % (8 - over) : k], q = b[over > 0 ? (k + 1) % (8 - over) : k + 1];
                c[0] += (p >> 11) + (q >> 11);
                c[1] += (p >> 5 & 63) + (q >> 5 & 63);
                c[2] += (p & 31) + (q & 31);
            }
            c[1] >>= 1;
            /* Mixing greys colours; a little more of them than there was. */
            const int grey = (c[0] * 77 + c[1] * 150 + c[2] * 29) >> 8;
            for (int k = 0; k < 3; k++) {            /* light glass is kept as how dark it is: it fits the same */
                const int mix = grey + (c[k] - grey) * 3 / 2;
                c[k] = clampi(f->light ? 248 - (t[k] & 248) + ((248 - mix) * GAIN >> 8) : t[k] + (mix * GAIN >> 8), 0, MOST);
            }
            work[by * f->cols + bx] = PACK(c[0], c[1], c[2]);
        }
    }
    for (int k = 0; k < 2; k++) {
        soften(work, f->v, f->cols, 1, f->rows, f->cols);
        soften(f->v, work, f->rows, f->cols, f->cols, 1);
    }
    memcpy(f->v, work, (size_t)n * sizeof(uint32_t));
    int moved = same ? 0 : n;
    for (int i = 0; same && i < n; i++) {
        const uint32_t p = f->v[i], q = f->was[i];
        for (int s = 0; s <= 20; s += 10) {
            const int d = (int)(p >> s & 127) - (int)(q >> s & 127);
            if (d > 3 || d < -3) { moved++; break; }
        }
    }
    if (moved * 50 <= n) return false;
    memcpy(f->was, f->v, (size_t)n * sizeof(uint32_t));
    return true;
}

void ls_frost_fill(const ls_frost_t *f, const ls_sheet_t *s, tui_rect r, int keep)
{
    static const uint8_t GRAIN[4][4] = { {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5} };
    uint32_t line[100];                              /* a panel up to 790 px across */
    const uint16_t turn = f->light ? 0xFFFF : 0;
    r = tui_rect_intersect(ls_sheet_panel(s, r), f->r);
    if (r.w <= 0 || r.h <= 0 || f->cols > 98) return;
    const int from = r.x - f->r.x;
    const int c0 = (from - 4) >> 3, c1 = (from + r.w - 1 - 4) >> 3;
    for (int y = r.y; y < r.y + r.h; y++) {
        uint16_t *const row = s->px + (size_t)y * s->pw + r.x;
        if ((y - r.y) & 2 && r.w >= 4) {             /* the glass is soft and its grain repeats two along: half the rows are copies */
            const uint16_t *was = row - 2 * (size_t)s->pw;
            memcpy(row, was + 2, (size_t)(r.w - 2) * sizeof(uint16_t));
            row[r.w - 2] = was[r.w - 4];
            row[r.w - 1] = was[r.w - 3];
            continue;
        }
        const int u = y - f->r.y - 4, ty = u & 7;
        const uint32_t *a = f->was + (size_t)clampi(u >> 3, 0, f->rows - 1) * f->cols;
        const uint32_t *b = f->was + (size_t)clampi((u >> 3) + 1, 0, f->rows - 1) * f->cols;
        for (int c = c0; c <= c1 + 1; c++) {
            const int i = clampi(c, 0, f->cols - 1);
            uint32_t v = (a[i] * (8 - ty) + b[i] * ty + HALF) >> 3 & SEVEN;
            if (keep < 8) v = (v * keep + HALF) >> 3 & SEVEN;
            line[c - c0] = v;
        }
        uint32_t grain[4];
        for (int i = 0; i < 4; i++) { const int g = GRAIN[y & 3][i]; grain[i] = PACK(g * 4, g * 2, g * 4); }
        uint16_t *o = row, *const end = o + r.w;
        const uint32_t *l = line;
        int t = (from - 4) & 7, x = r.x;
        while (o < end) {
            const uint32_t d = l[1] - l[0];          /* a borrow between colours pays itself back */
            uint32_t v = l[0] * 8 + d * t;
            for (; t < 8 && o < end; t++, v += d) {
                const uint32_t p = v + grain[x++ & 3];
                *o++ = (uint16_t)((p >> 26) << 11 | (p >> 15 & 31) << 5 | (p >> 6 & 15)) ^ turn;
            }
            t = 0;
            l++;
        }
    }
}

/* ------------------------------------------------------------- marks */

/* ink over a pixel, a in 0..32 */
static inline uint16_t over(uint16_t under, uint16_t ink, uint32_t a)
{
    const uint32_t u = (under | (uint32_t)under << 16) & 0x07E0F81Fu, i = (ink | (uint32_t)ink << 16) & 0x07E0F81Fu;
    const uint32_t v = (u + (((i - u) * a) >> 5)) & 0x07E0F81Fu;
    return (uint16_t)(v | v >> 16);
}

uint16_t ls_sheet_mix(uint16_t under, uint16_t ink, int a) { return over(under, ink, (uint32_t)a); }

/* Twelve bars, a bit 2 px of one, the lowest its top; `low`: 1 px. A board whose
   sheets have no key for the last three has no room to waste on them. */
#if defined(LS_SWIPE_TRIAL)
#define DRAWN LS_MARK_EDGE
#else
#define DRAWN LS_MARKS
#endif
static const uint32_t BARS[DRAWN][12] = {
    [LS_MARK_SOUND] = { 0x001FF800, 0x001FF800, 0x001FF800, 0x007FFE00, 0x03FFFFC0, 0x1FFFFFF8, 0x00000000, 0x000FF000, 0x01C00380, 0x003FFC00, 0x1E000078, 0x01FFFF80 },
    [LS_MARK_MUTED] = { 0x001FF800, 0x001FF800, 0x001FF800, 0x007FFE00, 0x03FFFFC0, 0x1FFFFFF8, 0x00000000, 0x00700E00, 0x000E7000, 0x0003C000, 0x000E7000, 0x00700E00 },
    [LS_MARK_MOON] = { 0x00000000, 0x001FFC00, 0x01FFFFC0, 0x0FFFFFF0, 0x1FFFFFFC, 0x3FF03FFE, 0x7FFE0000, 0x7FF00000, 0x7FC00000, 0x3F800000, 0x1F800000, 0x03C00000 },
    [LS_MARK_LOCK] = { 0x00000000, 0x7FFF8000, 0x7FFFFFE0, 0x7FFF81FC, 0x7FFF801E, 0x7E0F800F, 0x7E0F800F, 0x7FFF801E, 0x7FFF81FC, 0x7FFFFFE0, 0x7FFF8000, 0x00000000 },
    [LS_MARK_THEME] = { 0x001FF800, 0x01E00780, 0x0F0000F0, 0x1C000038, 0x3800001C, 0x7000000E, 0x7FFFFFFE, 0x3FFFFFFC, 0x1FFFFFF8, 0x0FFFFFF0, 0x01FFFF80, 0x001FF800 },
    [LS_MARK_ANTENNA] = { 0x0000001C, 0x000000EC, 0x0000038C, 0x00001C0C, 0x0000700C, 0x7FFFFFFC, 0x7FFFFFFC, 0x0000700C, 0x00001C0C, 0x0000038C, 0x000000EC, 0x0000001C },
    [LS_MARK_HOME] = { 0x0001C000, 0x00007800, 0x7FFFFE00, 0x7FFFFFC0, 0x7FFFFFF0, 0x0007FFFE, 0x0007FFFE, 0x7FFFFFF0, 0x7FFFFFC0, 0x7FFFFE00, 0x00007800, 0x0001C000 },
    [LS_MARK_MESH] = { 0x1F800000, 0x7FE00000, 0x7FFC0000, 0x1F878000, 0x06007FF0, 0x060003FC, 0x060003FC, 0x06007FF0, 0x1F878000, 0x7FFC0000, 0x7FE00000, 0x1F800000 },
    [LS_MARK_RADIO] = { 0x0003FFC0, 0x003C003C, 0x00000000, 0x0000FF00, 0x780700E0, 0x7FF87E00, 0x7FF87E00, 0x780700E0, 0x0000FF00, 0x00000000, 0x003C003C, 0x0003FFC0 },
    [LS_MARK_GEAR] = { 0x00000000, 0x00FE0000, 0x7FFFFFFE, 0x00FE0000, 0x00000000, 0x00000FE0, 0x7FFFFFFE, 0x00000FE0, 0x00000000, 0x000FE000, 0x7FFFFFFE, 0x000FE000 },
    [LS_MARK_GRID] = { 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x00000000, 0x00000000, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC, 0x3FFC3FFC },
#if !defined(LS_SWIPE_TRIAL)
    [LS_MARK_EDGE] = { 0x00018000, 0x0007E000, 0x003FFC00, 0x00FFFF00, 0x03FFFFC0, 0x0007E000, 0x0007E000, 0x0007E000, 0x0007E000, 0x00000000, 0x7FFFFFFE, 0x7FFFFFFE },
    [LS_MARK_TURN] = { 0x00000000, 0x00FFFC00, 0x07FFFF80, 0x0FC00FC0, 0x1F0003E0, 0x1F0003E0, 0x1F0001E0, 0x1F800600, 0x07F83E00, 0x01FFFE00, 0x00047E00, 0x00000E00 },
    [LS_MARK_HELP] = { 0x00000000, 0x00000000, 0x000000C0, 0x000000FC, 0x0000007E, 0x7C7F001F, 0x7C7F001F, 0x0003F07E, 0x0001FFFC, 0x00001FC0, 0x00000000, 0x00000000 },
#endif
};
void ls_bars_put(const ls_sheet_t *s, ls_mark_t mark, int x, int y, uint16_t ink, bool low)
{
    if (mark <= LS_MARK_NONE || mark >= DRAWN) return;
    const int step = low ? 3 : 5, wide = low ? 2 : 3, air = low ? 0 : 1, bit = low ? 1 : 2;
    for (int b = 0; b < 12; b++)
        for (int k = 0, n; k < 32; k += n) {
            const bool on = BARS[mark][b] >> k & 1;
            for (n = 1; k + n < 32 && (BARS[mark][b] >> (k + n) & 1) == on; n++) { }
            if (on) ls_sheet_fill(s, tui_rect_make(x + b * step + air, y + k * bit, wide, n * bit), ink);
        }
}
#endif
