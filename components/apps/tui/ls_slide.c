/* The slide gesture and its picture. See ls_slide.h. */
#include "ls_slide.h"

#if LS_HAS_SLIDES
#include <string.h>

/* The side margins belong to no cell, so nothing else can want them; the top
   and bottom zones are the status and hint rows. */
#define ZONE_SIDE   24
#define ZONE_TOP    34
#define ZONE_BOTTOM 36
#define ZONE_FULL   16      /* a full-screen app keeps all but this */
#define SLIP        7       /* px before a touch is a slide */
#define SLIP_BOTTOM 12      /* allow a thumb to settle on a key */
#define SLIP_CLOSE  10
#define SLIP_TURN   9       /* sideways on HOME, where a tap is likelier */
#define HOLD_US     250000  /* the status row held still: its own long press */
#define FLICK       350     /* px/s that decides whatever the distance */

static int iabs(int v) { return v < 0 ? -v : v; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int ls_sg_edge(const ls_sg_ctx_t *g, int x, int y)
{
    const int s = g->side_zone ? g->side_zone * (g->full ? 2 : 3) / 3 : g->full ? ZONE_FULL : ZONE_SIDE;
    const int t = g->full ? ZONE_FULL : g->bar + 8 > ZONE_TOP ? g->bar + 8 : ZONE_TOP, b = g->full ? ZONE_FULL : ZONE_BOTTOM;
    /* px inside each zone; a corner goes to the edge it is deeper into */
    const int in[LS_SLIDE_SIDES] = { t - y, y - (g->h - b) + 1, s - x, x - (g->w - s) + 1 };
    int best = LS_SLIDE_NONE;
    for (int i = 0; i < LS_SLIDE_SIDES; i++)
        if (in[i] > 0 && g->extent[i] > 0 && (best < 0 || in[i] > in[best])) best = i;
    return best;
}

/* px from the side's own edge to the finger */
static int from_edge(const ls_sg_ctx_t *g, int side, int x, int y)
{
    switch (side) {
    case LS_SLIDE_TOP:    return y;
    case LS_SLIDE_BOTTOM: return g->h - 1 - y;
    case LS_SLIDE_LEFT:   return x;
    default:              return g->w - 1 - x;
    }
}

static void remember(ls_sg_ctx_t *g, int64_t us)
{
    g->hist[g->hist_n % LS_SG_HIST].pos = g->pos;
    g->hist[g->hist_n % LS_SG_HIST].t = us;
    g->hist_n++;
}

bool ls_sg_down(ls_sg_ctx_t *g, int x, int y, int64_t us)
{
    g->state = LS_SG_IDLE;
    int side = g->open != LS_SLIDE_NONE ? g->open : ls_sg_edge(g, x, y);
    g->turning = g->pager && g->open == LS_SLIDE_NONE && side != LS_SLIDE_TOP && side != LS_SLIDE_BOTTOM;
    if (g->turning) side = LS_SLIDE_LEFT;        /* until it moves */
    if (side == LS_SLIDE_NONE) return false;
    g->side = side;
    g->closing = g->open != LS_SLIDE_NONE;
    g->x0 = g->x = x;
    g->y0 = g->y = y;
    g->t0 = us;
    g->pos = g->closing ? g->extent[side] : 0;
    g->grab = 0;
    g->hist_n = 0;
    g->state = LS_SG_WAIT;
    return true;
}

void ls_sg_hold(ls_sg_ctx_t *g)
{
    if (g->state == LS_SG_WAIT && g->closing) g->state = LS_SG_SHEET;
}

/* A finger on HOME: the page it is pulling in, by the way it first went. A
   side with no page there still has the finger, and nothing moves. */
static ls_sg_t turn(ls_sg_ctx_t *g, int64_t us)
{
    const int dx = g->x - g->x0, along = iabs(dx), across = iabs(g->y - g->y0);
    if (g->state == LS_SG_WAIT) {
        if (along >= SLIP_TURN && along > across) {
            g->state = LS_SG_DRAG;
            g->side = dx > 0 ? LS_SLIDE_LEFT : LS_SLIDE_RIGHT;
        } else if (across > SLIP_CLOSE || us - g->t0 >= HOLD_US) return g->state = LS_SG_APP;
        else return g->state;
    }
    if (g->state == LS_SG_DRAG) {
        g->pos = clampi(g->side == LS_SLIDE_LEFT ? dx : -dx, 0, g->extent[g->side]);
        remember(g, us);
    }
    return g->state;
}

ls_sg_t ls_sg_move(ls_sg_ctx_t *g, int x, int y, int64_t us)
{
    if (g->state != LS_SG_WAIT && g->state != LS_SG_DRAG && g->state != LS_SG_SHEET) return g->state;
    g->x = x;
    g->y = y;
    if (g->turning) return turn(g, us);
    const int side = g->side, ext = g->extent[side];
    const int d = from_edge(g, side, x, y), d0 = from_edge(g, side, g->x0, g->y0);
    if (g->state == LS_SG_WAIT) {
        const bool vert = side == LS_SLIDE_TOP || side == LS_SLIDE_BOTTOM;
        const int along = g->closing ? d0 - d : d - d0;
        const int across = iabs(vert ? x - g->x0 : y - g->y0);
        const int slip = g->closing ? SLIP_CLOSE : side == LS_SLIDE_BOTTOM ? SLIP_BOTTOM : SLIP;
        if (along >= slip && along > across) {
            g->state = LS_SG_DRAG;
            /* What is under the finger stays under it, slip included. */
            g->grab = g->closing ? ext - d0 : side == LS_SLIDE_TOP && g->bar ? g->bar - d0 - 1
                    : side == LS_SLIDE_BOTTOM || (side >= LS_SLIDE_LEFT && g->side_zone) ? -d0 - 1 : 0;
        } else if (across > SLIP_CLOSE && across > along) {
            g->state = g->closing ? LS_SG_SHEET : LS_SG_APP;
            return g->state;
        } else if (!g->closing && side == LS_SLIDE_TOP && us - g->t0 >= HOLD_US) {
            g->state = LS_SG_APP;
            return g->state;
        } else return g->state;
    }
    if (g->state == LS_SG_DRAG) {
        g->pos = clampi(g->closing ? d + g->grab : d + 1 + g->grab, 0, ext);
        remember(g, us);
    }
    return g->state;
}

ls_sg_t ls_sg_up(ls_sg_ctx_t *g, int64_t us)
{
    const ls_sg_t was = g->state;
    g->state = LS_SG_IDLE;
    if (was == LS_SG_WAIT) return LS_SG_TAP;
    if (was != LS_SG_DRAG) return was == LS_SG_SHEET ? LS_SG_SHEET : LS_SG_APP;
    /* Speed over the last 60 ms of samples; a finger that stopped first has none. */
    int v = 0;
    const unsigned have = g->hist_n < LS_SG_HIST ? g->hist_n : LS_SG_HIST;
    if (have >= 2) {
        const unsigned last = (g->hist_n - 1) % LS_SG_HIST;
        for (unsigned k = have; k >= 2; k--) {
            const unsigned i = (g->hist_n - k) % LS_SG_HIST;
            const int64_t dt = us - g->hist[i].t;
            if (dt <= 60000 || k == 2) {
                if (dt > 0) v = (int)((int64_t)(g->hist[last].pos - g->hist[i].pos) * 1000000 / dt);
                break;
            }
        }
    }
    if (v > FLICK) return LS_SG_OPEN;
    if (v < -FLICK) return LS_SG_SHUT;
    return ls_sg_far(g) ? LS_SG_OPEN : LS_SG_SHUT;
}

/* Past its reach, in the direction it was going. */
bool ls_sg_far(const ls_sg_ctx_t *g)
{
    const int shown = g->side == LS_SLIDE_TOP ? g->bar : 0, pos = g->pos - shown, ext = g->extent[g->side] - shown;
    const int all = g->reach > 0 ? 100 : 3, need = g->reach > 0 ? g->reach : 1;
    return g->closing ? pos * all >= ext * (all - need) : pos * all > ext * need;
}

int ls_sg_settle(int pos, int target) { return ls_sg_glide(pos, target, 1); }

int ls_sg_glide(int pos, int target, int pace)
{
    if (pace <= 0) return target;
    const int d = target - pos, a = iabs(d);
    int step = pace > 1 ? a / 4 : a / 2;
    if (step < (pace > 1 ? 14 : 24)) step = pace > 1 ? 14 : 24;
    if (step >= a) return target;
    return d > 0 ? pos + step : pos - step;
}

/* ------------------------------------------------------------- picture */

static void put(const ls_slide_pic_t *p, const uint16_t *src, int sx, int sy, int x, int y, int n)
{
    if (n > 0) memcpy(p->glass + (size_t)y * p->w + x, src + (size_t)sy * p->w + sx, (size_t)n * sizeof(uint16_t));
}

/* Eighths of the app that show through, by distance from the moving edge. The
   side tabs hold a mark and a word or two and are clear glass, no line where
   they begin. The top and bottom sheets are full of keys: a short soft edge,
   then solid. */
static int kept(bool tab, int d)
{
    if (tab) return d < 24 ? 7 - d / 6 : 3;
    return d < 12 ? 4 - d / 4 : 0;
}
/* And behind words. */
#define KEPT_TAB   1
#define KEPT_SHEET 0

/* `keep` eighths of two pixels at once, the rest `rest`. */
static inline uint32_t shade(uint32_t u, int keep, uint32_t rest)
{
    uint32_t c = rest;
    if (keep & 4) c += u >> 1 & 0x7BEF7BEFu;
    if (keep & 2) c += u >> 2 & 0x39E739E7u;
    if (keep & 1) c += u >> 3 & 0x18E318E3u;
    return c;
}

void ls_slide_shadow(uint16_t *out, const uint16_t *app, int n, int d, int depth)
{
    const int keep = 2 + d * 6 / depth;
    for (; n > 0; n--) *out++ = (uint16_t)shade(*app++, keep, 0);
}

/* n pixels of the sheet over the app's, both seen. */
static void mix(const ls_slide_pic_t *p, int sx, int sy, int x, int y, int n, int keep, int dark)
{
    if (n <= 0) return;
    uint16_t *o = p->glass + (size_t)y * p->w + x;
    const uint16_t *u = p->under + (size_t)y * p->w + x, *s = p->sheet + (size_t)sy * p->w + sx;
    const uint32_t c2 = p->clear * 0x10001u, k2 = p->smoke * 0x10001u;
    /* the rest is the sheet's colour, so an app of that colour stays it */
    const uint32_t rc = c2 - shade(c2, keep, 0), rk = c2 - shade(c2, dark, 0);
#define ONE() do { const uint16_t v = *s++; \
        *o++ = v == p->clear ? (uint16_t)shade(*u, keep, rc & 0xFFFF) : v == p->smoke ? (uint16_t)shade(*u, dark, rk & 0xFFFF) : v; \
        u++; n--; } while (0)
    if ((uintptr_t)o & 2) ONE();
    if (!(((uintptr_t)u | (uintptr_t)s) & 2))
        for (; n >= 2; n -= 2) {
            const uint32_t v = *(const uint32_t *)(const void *)s;
            if (v == c2) *(uint32_t *)(void *)o = shade(*(const uint32_t *)(const void *)u, keep, rc);
            else if (v == k2) *(uint32_t *)(void *)o = shade(*(const uint32_t *)(const void *)u, dark, rk);
            else { ONE(); ONE(); n += 2; continue; }
            o += 2; u += 2; s += 2;
        }
    while (n > 0) ONE();
#undef ONE
}

/* Sheet pixels to the glass, one row; d is the distance of the first from the
   moving edge and `way` how it goes along the row (0: a sheet from above or
   below, one distance for the row). */
static void lay(const ls_slide_pic_t *p, int sx, int sy, int x, int y, int n, int d, int way)
{
    if (!p->see) { put(p, p->sheet, sx, sy, x, y, n); return; }
    if (!way) { mix(p, sx, sy, x, y, n, kept(false, d), KEPT_SHEET); return; }
    while (n > 0) {                              /* spans of one shade */
        const int k = kept(true, d);
        int m = 1;
        while (m < n && kept(true, d + way * m) == k) m++;
        mix(p, sx, sy, x, y, m, k, KEPT_TAB);
        sx += m; x += m; n -= m; d += way * m;
    }
}

/* The shadow of a sheet that lies along the panel's columns, across one row. */
static void beside(const ls_slide_pic_t *p, int y)
{
    for (int d = 0; p->pos && d < p->shadow && p->pos + d < p->w; d++) {
        const size_t i = (size_t)y * p->w + (p->side == LS_SLIDE_LEFT ? p->pos + d : p->w - 1 - p->pos - d);
        ls_slide_shadow(&p->glass[i], &p->under[i], 1, d, p->shadow);
    }
}

/* The swell is made of bars this far apart, this wide, their ends this bright. */
#define BAR_STEP 12
#define BAR_WIDE 6
#define BAR_TIP  LS_HEM_TIP

int ls_slide_swell(const ls_slide_pic_t *p, int along, int pos)
{
    if (pos <= 0 || p->extent <= 0) return 0;
    /* A bar has one length: judged at its middle. */
    int d = along - p->swell_at + BAR_STEP / 2;
    d = (d >= 0 ? d / BAR_STEP : -((BAR_STEP - 1 - d) / BAR_STEP)) * BAR_STEP;
    const int t = clampi(256 - pos * 256 / p->extent, 0, 256);       /* quick at first, then it resists */
    const int deep = p->swell * (65536 - t * t) >> 16;
    const int half = p->swell_half * (65536 - t * t / 2) >> 16;
    if (iabs(d) >= half) return 0;
    const int u = d * 256 / half, bell = 65536 - u * u;
    return deep * (bell >> 8) * (bell >> 8) >> 16;
}

void ls_slide_swell_box(const ls_slide_pic_t *p, int *x, int *y, int *w, int *h)
{
    const bool beside = p->side >= LS_SLIDE_LEFT;
    const int long_ = beside ? p->h : p->w;
    const int a = clampi(p->swell_at - p->swell_half - BAR_STEP, 0, long_), b = clampi(p->swell_at + p->swell_half + BAR_STEP, 0, long_);
    *x = beside ? (p->side == LS_SLIDE_LEFT ? 0 : p->w - p->swell) : a;
    *y = beside ? a : p->side == LS_SLIDE_TOP ? 0 : p->h - p->swell;
    *w = beside ? p->swell : b - a;
    *h = beside ? b - a : p->swell;
}

/* What the swell has at `in` px from the edge, `along` it, where it is `deep`. */
static inline uint16_t swell_px(const ls_slide_pic_t *p, int along, int in, int deep)
{
    int k = (along - p->swell_at + BAR_STEP / 2) % BAR_STEP;
    if (k < 0) k += BAR_STEP;
    if (k < (BAR_STEP - BAR_WIDE) / 2 || k >= (BAR_STEP + BAR_WIDE) / 2 || in >= deep - 2) return p->swell_ground;
    return in >= deep - 2 - BAR_TIP ? p->swell_tip : p->swell_bar;
}

void ls_slide_swell_row(const ls_slide_pic_t *p, uint16_t *out, int y, int pos)
{
    int x0, y0, w, h;
    ls_slide_swell_box(p, &x0, &y0, &w, &h);
    if (y < y0 || y >= y0 + h) return;
    const uint16_t *u = p->under + (size_t)y * p->w;
    if (p->side >= LS_SLIDE_LEFT) {
        const int deep = ls_slide_swell(p, y, pos);
        for (int i = 0; i < w; i++) {
            const int x = p->side == LS_SLIDE_LEFT ? i : p->w - 1 - i;
            out[x] = i < deep ? swell_px(p, y, i, deep) : u[x];
        }
        return;
    }
    const int in = p->side == LS_SLIDE_TOP ? y : p->h - 1 - y;
    for (int x = x0; x < x0 + w;) {              /* a bar at a time */
        const int deep = ls_slide_swell(p, x, pos);
        int k = (x - p->swell_at + BAR_STEP / 2) % BAR_STEP;
        if (k < 0) k += BAR_STEP;
        int n = BAR_STEP - k;
        if (n > x0 + w - x) n = x0 + w - x;
        if (in >= deep) memcpy(out + x, u + x, (size_t)n * sizeof(uint16_t));
        else for (int i = 0; i < n; i++) out[x + i] = swell_px(p, x + i, in, deep);
        x += n;
    }
}

void ls_slide_hem(const ls_slide_pic_t *p, ls_hem_t *h, int pos)
{
    const int along = p->side >= LS_SLIDE_LEFT ? p->h : p->w, body = p->extent - p->top, q = clampi(pos - p->top, 0, body);
    const int t = body > 0 ? q * 256 / body : 0, f = t * t * (768 - 2 * t) >> 16;      /* f: how much of its whole width comes along */
    const int mid = (p->hem_at * (256 - f) + along / 2 * f) >> 8, half = along / 3 + (along * 3 / 4 * t >> 8);
    h->n = (int16_t)clampi((along - p->hem_from + p->hem_step - 1) / p->hem_step, 0, LS_HEM_BARS);
    h->lo = h->hi = 0;
    h->pos=pos;
    if (p->tray) {
        const int bleed=p->travel?0:p->fringe;
        const int base=clampi(q-p->fringe-bleed,0,q);
        const int glass_h=p->side>=LS_SLIDE_LEFT?p->w:p->h;
        const int full=ls_tray_rise(glass_h);
        const int strength=clampi(p->travel,0,40)*256/40;
        for (int b=0;b<h->n;b++) {
            const int c=p->hem_from+b*p->hem_step+p->hem_step/2;
            const int height=ls_tray_bar_height(c,p->hem_at,along,full,strength);
            h->base[b]=base;
            h->tip[b]=clampi(base+height,0,p->travel && q ? glass_h-p->top : q);
            if (h->tip[b]>h->hi) h->hi=h->tip[b];
        }
        if (base>h->hi) h->hi=base;
        return;
    }
    if (p->fringe > 0) {                         /* the whole edge at once, a shallow arch: all of it moves as the finger does */
        const int least = p->fringe / 2, front = q - p->fringe;
        for (int b = 0; b < h->n; b++) {
            const int c = p->hem_from + b * p->hem_step + p->hem_step / 2;
            const int tip = front + least + ((p->fringe - least) * ls_slide_hill(c - along / 2, along * 9 / 16) + 128) / 256;
            h->base[b] = (int16_t)(front > 0 ? front : 0);
            h->tip[b] = (int16_t)(tip > 0 ? tip : 0);
            if (h->tip[b] > h->hi) h->hi = h->tip[b];
        }
        h->lo = (int16_t)(front > 0 ? front : 0);
        return;
    }
    for (int b = 0; b < h->n; b++) {
        const int c = p->hem_from + b * p->hem_step + p->hem_step / 2;
        const int front = q * (ls_slide_hill(c - mid, half) * (256 - f) + 256 * f) >> 16;
        const int len = (70 * (256 - f) + (10 + (24 * ls_slide_hill(c - along / 2, along * 27 / 64) >> 8)) * f) >> 8, held = len * (256 - f) >> 8;
        const int base = front > held ? front - held : 0, tip = base + (front < len ? front : len);
        h->base[b] = (int16_t)base;
        h->tip[b] = (int16_t)tip;
        if (!b || base < h->lo) h->lo = (int16_t)base;
        if (tip > h->hi) h->hi = (int16_t)tip;
    }
}

/* A pixel of a bar `in` px down that ends at `tip`, or of the app between two. */
static inline uint16_t hem_px(const ls_slide_pic_t *p, uint16_t app, int bar, int k,int in,int tip,bool settled)
{
    if (k < LS_HEM_GAP || k >= p->hem_step - LS_HEM_GAP)
        return p->tray?app:(uint16_t)shade(app,2,p->swell_ground-shade(p->swell_ground,2,0));
    if (p->tray && settled && p->tray_pages) {
        const int along=p->side>=LS_SLIDE_LEFT?p->h:p->w;
        const int center=(along/2-p->hem_from)/p->hem_step;
        const int chosen=center-p->tray_pages/2+p->tray_page;
        if (bar==chosen) return p->tray_mark;
    }
    const int cap=p->tray && settled ? 2 : LS_HEM_TIP;
    return in >= tip-cap ? p->swell_tip : p->swell_bar;
}

void ls_slide_hem_row(const ls_slide_pic_t *p, uint16_t *out, int y, const ls_hem_t *h, const ls_hem_t *was)
{
    const uint16_t *u = p->under + (size_t)y * p->w;
    const int shift=p->tray?p->extent-h->pos:0;
    const bool moving=p->tray && was && was->pos!=h->pos;
    int xoff = 0, yoff = 0, stride = p->w;
#if defined(LS_SWIPE_TRIAL)
    if (p->sheet_box.w) {
        xoff = p->sheet_box.x;
        yoff = p->sheet_box.y;
        stride = p->sheet_box.w;
    }
#endif
#define LESS(a, b) ((a) < (b) ? (a) : (b))
#define MORE(a, b) ((a) > (b) ? (a) : (b))
    if (p->side < LS_SLIDE_LEFT) {
        const int in = (p->side == LS_SLIDE_TOP ? y : p->h - 1 - y) - p->top;
        for (int b = 0; b < h->n; b++) {
            const int base = h->base[b], tip = h->tip[b], x = p->hem_from + b * p->hem_step;
            if (was && ((!moving && in < LESS(base, was->base[b])) || in >= MORE(tip, was->tip[b]))) continue;
            const int x0 = MORE(x, 0), x1 = LESS(x + p->hem_step, p->w);
            if (in < base && in >= 0) {
                const int sy=p->side==LS_SLIDE_TOP?y+shift:y-shift;
                const uint16_t *src = p->sheet + (sy - yoff) * stride + (x0 - xoff);
                for (int i = x0; i < x1; i++) out[i] = *src++;
            }
            else if (in < 0 || in >= tip) for (int i = x0; i < x1; i++) out[i] = u[i];
            else for (int i = x0; i < x1; i++) out[i] = hem_px(p,u[i],b,i-x,in,tip,h->pos==p->extent && !p->travel);
        }
        return;
    }
    /* The glass on its side: this row is one line down the reader's sheet. */
    const int b = clampi((y - p->hem_from) / p->hem_step, 0, h->n - 1), k = y - p->hem_from - b * p->hem_step;
    const int base = p->top + h->base[b], tip = p->top + h->tip[b];
    const int from=was && !moving?p->top+LESS(h->base[b],was->base[b]):0;
    const int to=LESS(was?p->top+MORE(h->tip[b],was->tip[b]):p->w,p->w);
    for (int i = from; i < to;) {
        const int end = LESS(i < p->top ? p->top : i < base ? base : i < tip ? tip : to, to), n = end - i;
        const int x = p->side == LS_SLIDE_LEFT ? i : p->w - end;
        if (i >= base && i < tip) for (int j = i; j < end; j++) {
            const int at = p->side == LS_SLIDE_LEFT ? j : p->w - 1 - j;
            out[at] = hem_px(p,u[at],b,k,j-p->top,tip-p->top,h->pos==p->extent && !p->travel);
        } else {
            const int sx=p->side==LS_SLIDE_LEFT?x+shift:x-shift;
            const uint16_t *src = i >= p->top && i < base ? p->sheet + (y - yoff) * stride + (sx - xoff) : u + x;
            memcpy(out + x, src, (size_t)n * sizeof(uint16_t));
        }
        i = end;
    }
#undef LESS
#undef MORE
}

/* One glass row as it should be with the sheet at p->pos. */
static void row(const ls_slide_pic_t *p, int y)
{
    if (p->hem) { ls_slide_hem_row(p, p->glass + (size_t)y * p->w, y, &p->hem[2], NULL); return; }
    if (p->swell) {
        int bx, by, bw, bh;
        ls_slide_swell_box(p, &bx, &by, &bw, &bh);
        const bool in = p->pos && y >= by && y < by + bh;
        put(p, p->under, 0, y, 0, y, in ? bx : p->w);
        if (!in) return;
        ls_slide_swell_row(p, p->glass + (size_t)y * p->w, y, p->pos);
        put(p, p->under, bx + bw, y, bx + bw, y, p->w - bx - bw);
        return;
    }
    if (p->push && (y < p->head || y >= p->h - p->foot)) {
        put(p, p->under, 0, y, 0, y, p->w);
        return;
    }
    if (p->push) {                               /* two pages side by side */
        if (p->side == LS_SLIDE_LEFT) {
            put(p, p->sheet, p->w - p->pos, y, 0, y, p->pos);
            put(p, p->under, 0, y, p->pos, y, p->w - p->pos);
        } else {
            put(p, p->under, p->pos, y, 0, y, p->w - p->pos);
            put(p, p->sheet, 0, y, p->w - p->pos, y, p->pos);
        }
        return;
    }
    const int off = p->extent - p->pos;
    const int past = !p->pos ? -1 : p->side == LS_SLIDE_TOP ? y - p->pos : p->side == LS_SLIDE_BOTTOM ? p->h - p->pos - 1 - y : -1;
    if (past >= 0 && past < p->shadow) {
        ls_slide_shadow(p->glass + (size_t)y * p->w, p->under + (size_t)y * p->w, p->w, past, p->shadow);
        return;
    }
    switch (p->side) {
    case LS_SLIDE_TOP:
        if (y < p->pos) lay(p, 0, y + off, 0, y, p->w, p->pos - 1 - y, 0);
        else put(p, p->under, 0, y, 0, y, p->w);
        break;
    case LS_SLIDE_BOTTOM:
        if (y >= p->h - p->pos) lay(p, 0, y - off, 0, y, p->w, y - (p->h - p->pos), 0);
        else put(p, p->under, 0, y, 0, y, p->w);
        break;
    case LS_SLIDE_LEFT:
        lay(p, off, y, 0, y, p->pos, p->pos - 1, -1);
        put(p, p->under, p->pos, y, p->pos, y, p->w - p->pos);
        beside(p, y);
        break;
    default:
        put(p, p->under, 0, y, 0, y, p->w - p->pos);
        beside(p, y);
        lay(p, p->w - p->extent, y, p->w - p->pos, y, p->pos, 0, 1);
        break;
    }
}

bool ls_slide_pic_move(ls_slide_pic_t *p, int pos, int *y0, int *y1)
{
    pos = clampi(pos, 0, p->extent);
    const int was = p->pos, reach = pos > was ? pos : was;
    /* A full pull can lose its swell on lift without moving the sheet. */
    if (pos == was && !(p->tray && p->hem && (p->travel || pos == p->extent))) return false;
    p->pos = pos;
    if (p->hem) {                                /* where a bar was or is: hem[1] is what the glass shows */
        ls_hem_t *before = &p->hem[1], *now = &p->hem[2];
        ls_slide_hem(p, now, pos);
        const int lo = p->top + (before->lo < now->lo ? before->lo : now->lo), hi = clampi(p->top + (before->hi > now->hi ? before->hi : now->hi), 0, p->h);
        *y0 = p->side == LS_SLIDE_TOP ? lo : p->side == LS_SLIDE_BOTTOM ? p->h - hi : 0;
        *y1 = p->side == LS_SLIDE_TOP ? hi : p->side == LS_SLIDE_BOTTOM ? p->h - lo : p->h;
        for (int y = *y0; y < *y1; y++) ls_slide_hem_row(p, p->glass + (size_t)y * p->w, y, now, before);
        *before = *now;
        return *y1 > *y0;
    }
    if (p->push) {
        *y0 = p->head;
        *y1 = p->h - p->foot;
        for (int y = *y0; y < *y1; y++) row(p, y);
        return true;
    }
    if (p->side == LS_SLIDE_TOP || p->side == LS_SLIDE_BOTTOM) {
        const int n = clampi(reach + p->shadow, 0, p->h);
        const int a = p->side == LS_SLIDE_TOP ? 0 : p->h - n;
        for (int y = a; y < a + n; y++) row(p, y);
        *y0 = a;
        *y1 = a + n;
        return true;
    }
    /* A side sheet: only the columns either position covers. */
    for (int y = 0; y < p->h; y++) {
        if (p->side == LS_SLIDE_LEFT) {
            lay(p, p->extent - pos, y, 0, y, pos, pos - 1, -1);
            put(p, p->under, pos, y, pos, y, reach - pos);
        } else {
            lay(p, p->w - p->extent, y, p->w - pos, y, pos, 0, 1);
            put(p, p->under, p->w - reach, y, p->w - reach, y, reach - pos);
        }
    }
    *y0 = 0;
    *y1 = p->h;
    return true;
}

void ls_slide_pic_rows(const ls_slide_pic_t *p, int y0, int y1)
{
    y0 = clampi(y0, 0, p->h);
    y1 = clampi(y1, 0, p->h);
    if (p->hem) ls_slide_hem(p, &p->hem[2], p->pos);
    for (int y = y0; y < y1; y++) row(p, y);
}

/* ------------------------------------------------------------- timing */

void ls_slide_ring_add(ls_slide_ring_t *r, int64_t us)
{
    const uint32_t v = us <= 0 ? 0 : us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
    r->us[r->n++ % LS_SLIDE_RING] = v;
    if (v > r->max) r->max = v;
}

uint32_t ls_slide_ring_pct(const ls_slide_ring_t *r, int p)
{
    uint32_t v[LS_SLIDE_RING];
    const unsigned n = r->n < LS_SLIDE_RING ? r->n : LS_SLIDE_RING;
    if (!n) return 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = i;
        const uint32_t x = r->us[i];
        for (; j && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
    return v[(n - 1) * (unsigned)clampi(p, 0, 100) / 100];
}
#endif
