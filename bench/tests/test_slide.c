/* Slide controls: which finger is a slide, where the sheet goes when it is
   let go, and that the glass always holds exactly the right pixels. */
#include "ls_test.h"
#include "ls_slide.h"
#include "ls_sheet.h"

#include <string.h>

#define W 480
#define H 480

static ls_sg_ctx_t ctx(int open)
{
    ls_sg_ctx_t g = { .w = W, .h = H, .open = open };
    g.extent[LS_SLIDE_TOP] = 300;
    g.extent[LS_SLIDE_BOTTOM] = 240;
    g.extent[LS_SLIDE_LEFT] = 390;
    g.extent[LS_SLIDE_RIGHT] = 210;
    return g;
}

/* A finger from (x0,y0) to (x1,y1) in n steps of 10 ms, and what it was. */
static ls_sg_t run(ls_sg_ctx_t *g, int x0, int y0, int x1, int y1, int n, int stop_ms)
{
    int64_t t = 1000000;
    if (!ls_sg_down(g, x0, y0, t)) return LS_SG_IDLE;
    for (int i = 1; i <= n; i++) {
        t += 10000;
        if (ls_sg_move(g, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, t) == LS_SG_APP) return LS_SG_APP;
    }
    return ls_sg_up(g, t + stop_ms * 1000);
}

LS_CASE(test_edges)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    LS_CHECK(ls_sg_edge(&g, 240, 3) == LS_SLIDE_TOP);
    LS_CHECK(ls_sg_edge(&g, 240, 476) == LS_SLIDE_BOTTOM);
    LS_CHECK(ls_sg_edge(&g, 3, 240) == LS_SLIDE_LEFT);
    LS_CHECK(ls_sg_edge(&g, 476, 240) == LS_SLIDE_RIGHT);
    LS_CHECK(ls_sg_edge(&g, 240, 240) == LS_SLIDE_NONE);
    /* a map dragged from 40 px in is the map's */
    LS_CHECK(run(&g, 40, 240, 300, 240, 20, 0) == LS_SG_IDLE);
    LS_CHECK(run(&g, 240, 430, 240, 100, 20, 0) == LS_SG_IDLE);
    /* a full-screen app keeps all but a thin strip */
    g.full = true;
    LS_CHECK(ls_sg_edge(&g, 20, 240) == LS_SLIDE_NONE);
    LS_CHECK(ls_sg_edge(&g, 8, 240) == LS_SLIDE_LEFT);
}

/* A status bar 40 px high that is the front of the drop-down: a finger has
   hold of it where it lands, and "a third of the way" is past the bar. */
LS_CASE(test_bar_is_the_front)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    g.bar = 40;
    int64_t t = 1000000;
    LS_CHECK(ls_sg_down(&g, 240, 10, t));
    LS_CHECK(ls_sg_move(&g, 240, 40, t += 40000) == LS_SG_DRAG);
    LS_CHECK(g.pos >= 69 && g.pos <= 71);        /* 30 px of finger under a 40 px bar */
    LS_CHECK(ls_sg_edge(&g, 240, 46) == LS_SLIDE_TOP);           /* all of it can be taken hold of */
    LS_CHECK(ls_sg_edge(&g, 240, 50) == LS_SLIDE_NONE);
    LS_CHECK(ls_sg_move(&g, 240, 90, t += 40000) == LS_SG_DRAG);
    LS_CHECK(!ls_sg_far(&g));                    /* 80 of the 260 there are */
    LS_CHECK(ls_sg_move(&g, 240, 105, t += 40000) == LS_SG_DRAG);
    LS_CHECK(ls_sg_far(&g));
    LS_CHECK(ls_sg_up(&g, t + 400000) == LS_SG_OPEN);
    /* and without a bar it comes from the edge, as it did */
    g = ctx(LS_SLIDE_NONE);
    t = 1000000;
    LS_CHECK(ls_sg_down(&g, 240, 10, t));
    LS_CHECK(ls_sg_move(&g, 240, 40, t += 40000) == LS_SG_DRAG);
    LS_CHECK(g.pos <= 42);
}

/* A glass with more pixels to the finger has a wider edge, two thirds of it
   where the app has the whole screen. */
LS_CASE(test_side_zone)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    g.side_zone = 42;
    LS_CHECK(ls_sg_edge(&g, 38, 240) == LS_SLIDE_LEFT);
    LS_CHECK(ls_sg_edge(&g, 46, 240) == LS_SLIDE_NONE);
    g.full = true;
    LS_CHECK(ls_sg_edge(&g, 38, 240) == LS_SLIDE_NONE);
    LS_CHECK(ls_sg_edge(&g, 24, 240) == LS_SLIDE_LEFT);
    /* across it, up or down, is the app's */
    g.full = false;
    LS_CHECK(run(&g, 10, 100, 14, 300, 20, 0) == LS_SG_APP);
    /* wherever in the zone it lands, as far a way opens it: 25 of a hundred here */
    g.extent[LS_SLIDE_LEFT] = 200;
    g.reach = 25;
    for (int x = 2; x <= 40; x += 19) {
        LS_CHECK(run(&g, x, 240, x + 46, 240, 20, 300) == LS_SG_SHUT);
        LS_CHECK(run(&g, x, 240, x + 54, 240, 20, 300) == LS_SG_OPEN);
    }
}

LS_CASE(test_opens)
{
    static const int F[LS_SLIDE_SIDES][4] = { {240,3,240,250}, {240,476,240,280}, {3,240,300,240}, {476,240,300,240} };
    for (int i = 0; i < LS_SLIDE_SIDES; i++) {
        ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
        LS_CHECK(run(&g, F[i][0], F[i][1], F[i][2], F[i][3], 20, 0) == LS_SG_OPEN);
        LS_CHECK(g.side == i);
        /* and the other way shuts it, flicked or slow */
        g = ctx(i);
        LS_CHECK(run(&g, F[i][2], F[i][3], F[i][0], F[i][1], 20, 0) == LS_SG_SHUT);
        g = ctx(i);
        LS_CHECK(run(&g, F[i][2], F[i][3], F[i][0], F[i][1], 200, 500) == LS_SG_SHUT);
    }
}

LS_CASE(test_let_go)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    /* a short flick opens; the same distance crept and held does not */
    LS_CHECK(run(&g, 240, 3, 240, 60, 5, 0) == LS_SG_OPEN);
    LS_CHECK(run(&g, 240, 3, 240, 60, 60, 300) == LS_SG_SHUT);
    LS_CHECK(run(&g, 240, 3, 240, 160, 160, 300) == LS_SG_OPEN);
    /* pulled out, then flicked back: shut */
    int64_t t = 0;
    LS_CHECK(ls_sg_down(&g, 240, 3, t));
    for (int y = 20; y <= 260; y += 20) ls_sg_move(&g, 240, y, t += 10000);
    LS_CHECK(g.pos == 261);
    for (int y = 240; y >= 180; y -= 20) ls_sg_move(&g, 240, y, t += 10000);
    LS_CHECK(ls_sg_up(&g, t) == LS_SG_SHUT);
}

LS_CASE(test_not_a_slide)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    /* a tap; a finger wandering a little is still one */
    LS_CHECK(run(&g, 240, 470, 243, 467, 3, 0) == LS_SG_TAP);
    /* along the edge, not away from it: the app's */
    LS_CHECK(run(&g, 100, 20, 300, 22, 20, 0) == LS_SG_APP);
    /* the status row held still: its own long press */
    LS_CHECK(ls_sg_down(&g, 240, 10, 0));
    LS_CHECK(ls_sg_move(&g, 240, 11, 100000) == LS_SG_WAIT);
    LS_CHECK(ls_sg_move(&g, 240, 11, 260000) == LS_SG_APP);
    /* across an open sheet: a level, not a close */
    g = ctx(LS_SLIDE_TOP);
    LS_CHECK(run(&g, 100, 80, 300, 84, 20, 0) == LS_SG_SHEET);
    LS_CHECK(run(&g, 100, 80, 101, 81, 2, 0) == LS_SG_TAP);
}

LS_CASE(test_follows)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    LS_CHECK(ls_sg_down(&g, 4, 200, 0));
    for (int x = 12; x < 380; x += 9) {
        LS_CHECK(ls_sg_move(&g, x, 200, x * 1000) == LS_SG_DRAG);
        LS_CHECK(g.pos == x + 1);                /* the edge is at the finger */
    }
    LS_CHECK(ls_sg_move(&g, 470, 200, 500000) == LS_SG_DRAG && g.pos == 390);
    /* closing: the point held stays under the finger */
    g = ctx(LS_SLIDE_LEFT);
    LS_CHECK(ls_sg_down(&g, 200, 200, 0));
    LS_CHECK(ls_sg_move(&g, 188, 200, 10000) == LS_SG_DRAG && g.pos == 378);
    LS_CHECK(ls_sg_move(&g, 100, 200, 20000) == LS_SG_DRAG && g.pos == 290);
}

LS_CASE(test_settles_fast)
{
    for (int from = 0; from <= 480; from += 7)
        for (int to = 0; to <= 480; to += 480) {
            int p = from, n = 0;
            while (p != to && n < 20) { p = ls_sg_settle(p, to); n++; }
            LS_CHECK(p == to && n <= 6);         /* 48 ms at 8 ms a step */
        }
}

/* SETTINGS > SCROLL: how far a slow pull goes, and how the rest of it looks. */
LS_CASE(test_reach_and_glide)
{
    static const struct { int reach, y, opens; } R[] = {
        { 0, 90, 0 }, { 0, 160, 1 }, { 18, 50, 0 }, { 18, 90, 1 }, { 55, 160, 0 }, { 55, 260, 1 } };
    for (unsigned i = 0; i < sizeof(R) / sizeof(R[0]); i++) {
        ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
        g.reach = R[i].reach;
        LS_CHECK((run(&g, 240, 3, 240, R[i].y, 160, 300) == LS_SG_OPEN) == R[i].opens);
        /* a flick opens it whatever the reach, and as far back shuts it */
        LS_CHECK(run(&g, 240, 3, 240, 60, 5, 0) == LS_SG_OPEN);
        g = ctx(LS_SLIDE_TOP);
        g.reach = R[i].reach;
        const int e = g.extent[LS_SLIDE_TOP], need = R[i].reach ? e * R[i].reach / 100 : e / 3;
        LS_CHECK(run(&g, 240, 300, 240, 300 - need - 12, 160, 300) == LS_SG_SHUT);
        LS_CHECK(run(&g, 240, 300, 240, 300 - need + 12, 160, 300) == LS_SG_OPEN);
    }
    for (int from = 0; from <= 1232; from += 11)
        for (int pace = 0; pace <= 2; pace++) {
            int p = from, n = 0;
            while (p != 1232 && n < 40) {
                const int to = ls_sg_glide(p, 1232, pace);
                LS_CHECK(to > p && to <= 1232);
                p = to; n++;
            }
            LS_CHECK(p == 1232 && n <= (pace == 0 ? 1 : pace == 1 ? 8 : 16));
        }
}

LS_CASE(test_turns_a_page)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_NONE);
    g.pager = true;
    g.extent[LS_SLIDE_LEFT] = g.extent[LS_SLIDE_RIGHT] = W;
    /* sideways from anywhere, either way; a tap and an up-down drag are HOME's */
    LS_CHECK(run(&g, 300, 240, 100, 250, 20, 0) == LS_SG_OPEN && g.side == LS_SLIDE_RIGHT);
    LS_CHECK(run(&g, 100, 240, 300, 230, 20, 0) == LS_SG_OPEN && g.side == LS_SLIDE_LEFT);
    LS_CHECK(run(&g, 470, 240, 380, 240, 5, 0) == LS_SG_OPEN && g.side == LS_SLIDE_RIGHT);
    LS_CHECK(run(&g, 240, 240, 245, 243, 4, 0) == LS_SG_TAP);
    LS_CHECK(run(&g, 240, 200, 244, 300, 20, 0) == LS_SG_APP);
    /* the page is exactly as far in as the finger went; back is back */
    LS_CHECK(ls_sg_down(&g, 300, 240, 0));
    LS_CHECK(ls_sg_move(&g, 280, 240, 10000) == LS_SG_DRAG && g.pos == 20);
    LS_CHECK(ls_sg_move(&g, 150, 240, 20000) == LS_SG_DRAG && g.pos == 150);
    LS_CHECK(ls_sg_move(&g, 330, 240, 30000) == LS_SG_DRAG && g.pos == 0);
    LS_CHECK(ls_sg_up(&g, 40000) == LS_SG_SHUT);
    /* a short way, crept: it goes back */
    LS_CHECK(run(&g, 300, 240, 200, 240, 100, 300) == LS_SG_SHUT);
    /* nothing that way: the finger moves nothing, and opens nothing under it */
    g.extent[LS_SLIDE_LEFT] = 0;
    LS_CHECK(run(&g, 100, 240, 400, 240, 10, 0) == LS_SG_SHUT && g.pos == 0);
    /* top and bottom are still the sheets */
    LS_CHECK(run(&g, 240, 3, 240, 250, 20, 0) == LS_SG_OPEN && g.side == LS_SLIDE_TOP);
}

static uint16_t s_glass[W * H], s_under[W * H], s_sheet[W * H];

/* What the glass must show at every pixel. */
static bool right_picture(const ls_slide_pic_t *p)
{
    const int off = p->extent - p->pos;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int sx = x, sy = y;
            bool on;
            if (p->push && (y < p->head || y >= H - p->foot)) {
                if (p->glass[y * W + x] != p->under[y * W + x]) return false;
                continue;
            }
            if (p->push) {                       /* a strip of two pages */
                const bool left = p->side == LS_SLIDE_LEFT;
                const int at = left ? x + W - p->pos : x + p->pos;
                const uint16_t *page = (at < W) == left ? p->sheet : p->under;
                if (p->glass[y * W + x] != page[y * W + at % W]) return false;
                continue;
            }
            switch (p->side) {
            case LS_SLIDE_TOP:    on = y < p->pos; sy = y + off; break;
            case LS_SLIDE_BOTTOM: on = y >= H - p->pos; sy = y - off; break;
            case LS_SLIDE_LEFT:   on = x < p->pos; sx = x + off; break;
            default:              on = x >= W - p->pos; sx = x - off; break;
            }
            if (p->glass[y * W + x] != (on ? p->sheet[sy * W + sx] : p->under[y * W + x])) return false;
        }
    return true;
}

LS_CASE(test_picture)
{
    for (int i = 0; i < W * H; i++) { s_under[i] = (uint16_t)(i * 7); s_sheet[i] = (uint16_t)(i * 13 + 1); }
    static const int STEP[] = { 1, 30, 29, 200, 300, 299, 310, 120, 121, 2, 0, 310, 0 };
    for (int k = 0; k < LS_SLIDE_SIDES + 4; k++) {   /* the four sheets, a page each way, and again with fixed rows */
        const bool push = k >= LS_SLIDE_SIDES;
        const int side = push ? LS_SLIDE_LEFT + (k & 1) : k;
        const bool fixed = k >= LS_SLIDE_SIDES + 2;
        memcpy(s_glass, s_under, sizeof(s_glass));
        ls_slide_pic_t p = { .glass = s_glass, .under = s_under, .sheet = s_sheet, .w = W, .h = H, .side = side, .push = push, .extent = push ? W : 310,
                             .head = fixed ? 27 : 0, .foot = fixed ? 21 : 0 };
        for (unsigned i = 0; i < sizeof(STEP) / sizeof(STEP[0]); i++) {
            int y0 = -1, y1 = -1;
            const int was = p.pos;
            LS_CHECK(ls_slide_pic_move(&p, STEP[i], &y0, &y1));
            LS_CHECK(p.pos == STEP[i] && right_picture(&p));
            const int reach = was > STEP[i] ? was : STEP[i];
            if (side == LS_SLIDE_TOP) LS_CHECK(y0 == 0 && y1 == reach);
            if (side == LS_SLIDE_BOTTOM) LS_CHECK(y0 == H - reach && y1 == H);
            if (push) LS_CHECK(y0 == p.head && y1 == H - p.foot);
            LS_CHECK(!ls_slide_pic_move(&p, STEP[i], &y0, &y1));
        }
        /* the app draws on while a sheet is half out */
        int y0, y1;
        LS_CHECK(ls_slide_pic_move(&p, 150, &y0, &y1));
        for (int i = 100 * W; i < 420 * W; i++) s_under[i] ^= 0x5555;
        ls_slide_pic_rows(&p, 100, 420);
        LS_CHECK(right_picture(&p));
        LS_CHECK(ls_slide_pic_move(&p, 0, &y0, &y1));
        LS_CHECK(!memcmp(s_glass, s_under, sizeof(s_glass)));
    }
}

/* A sheet of glass, worked out a channel at a time: the app in eighths of
   itself by distance from the moving edge, the rest the colour it dims to. */
static uint16_t dimmed(uint16_t u, uint16_t to, int keep)
{
    int out = 0;
    static const int AT[3] = { 11, 5, 0 }, MAX[3] = { 31, 63, 31 };
    for (int c = 0; c < 3; c++) {
        const int v = u >> AT[c] & MAX[c], t = to >> AT[c] & MAX[c];
        int sum = t;
        for (int b = 4, sh = 1; b; b >>= 1, sh++) if (keep & b) sum += (v >> sh) - (t >> sh);
        out += sum << AT[c];
    }
    return (uint16_t)out;
}

LS_CASE(test_see_through)
{
    static const uint16_t CLEAR[] = { 0x0000, 0xFFFF, 0x2104 };
    for (int c = 0; c < 3; c++) for (int side = 0; side < LS_SLIDE_SIDES; side++) {
        const uint16_t clear = CLEAR[c], smoke = clear ^ 0x0020;
        for (int i = 0; i < W * H; i++) {
            s_under[i] = (uint16_t)(i * 2654435761u >> 9);
            const int k = i * 7 % 11;                  /* glass, smoke and ink in every pairing */
            s_sheet[i] = k < 6 ? clear : k < 9 ? smoke : 0xF81F;
        }
        memcpy(s_glass, s_under, sizeof(s_glass));
        ls_slide_pic_t p = { .glass = s_glass, .under = s_under, .sheet = s_sheet, .w = W, .h = H, .side = side,
                             .extent = 310, .see = true, .clear = clear, .smoke = smoke };
        static const int STEP[] = { 1, 29, 310, 121, 40 };
        for (unsigned i = 0; i < sizeof(STEP) / sizeof(STEP[0]); i++) {
            int y0, y1, bad = 0;
            const int pos = STEP[i];
            ls_slide_pic_move(&p, pos, &y0, &y1);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                const int d = side == LS_SLIDE_TOP ? pos - 1 - y : side == LS_SLIDE_BOTTOM ? y - (H - pos)
                            : side == LS_SLIDE_LEFT ? pos - 1 - x : x - (W - pos);
                const int sx = side == LS_SLIDE_LEFT ? x + 310 - pos : side == LS_SLIDE_RIGHT ? x - (W - pos) + W - 310 : x;
                const int sy = side == LS_SLIDE_TOP ? y + 310 - pos : side == LS_SLIDE_BOTTOM ? y - (310 - pos) : y;
                const uint16_t u = s_under[y * W + x];
                uint16_t want = u;
                if (d >= 0) {
                    want = s_sheet[sy * W + sx];
                    const bool tab = side >= LS_SLIDE_LEFT;
                    const int keep = tab ? (d < 24 ? 7 - d / 6 : 3) : d < 12 ? 4 - d / 4 : 0;
                    if (want == clear) want = dimmed(u, clear, keep);
                    else if (want == smoke) want = dimmed(u, clear, tab ? 1 : 0);
                }
                bad += s_glass[y * W + x] != want;
            }
            if (bad) printf("side %d pos %d clear %04X: %d wrong\n", side, pos, clear, bad);
            LS_CHECK(!bad);
        }
        int y0, y1;
        ls_slide_pic_move(&p, 0, &y0, &y1);
        LS_CHECK(!memcmp(s_glass, s_under, sizeof(s_glass)));
    }
}

LS_CASE(test_ring)
{
    ls_slide_ring_t r = {0};
    LS_CHECK(ls_slide_ring_pct(&r, 50) == 0);
    for (int i = 100; i > 0; i--) ls_slide_ring_add(&r, i);
    LS_CHECK(ls_slide_ring_pct(&r, 50) == 50 && ls_slide_ring_pct(&r, 95) == 95 && ls_slide_ring_pct(&r, 100) == 100);
    for (int i = 0; i < 200; i++) ls_slide_ring_add(&r, 5);
    LS_CHECK(ls_slide_ring_pct(&r, 95) == 5 && r.max == 100);
}

/* A finger that lands on a fader moves the fader, never the sheet. */
LS_CASE(test_fader_keeps_the_sheet)
{
    ls_sg_ctx_t g = ctx(LS_SLIDE_TOP);
    LS_CHECK(ls_sg_down(&g, 420, 250, 1000000));
    ls_sg_hold(&g);
    for (int i = 1; i <= 20; i++) LS_CHECK(ls_sg_move(&g, 420, 250 - i * 12, 1000000 + i * 10000) == LS_SG_SHEET);
    LS_CHECK(ls_sg_up(&g, 1300000) == LS_SG_SHEET);
    /* the same finger anywhere else pushes the sheet away */
    g = ctx(LS_SLIDE_TOP);
    LS_CHECK(run(&g, 240, 250, 240, 10, 20, 0) == LS_SG_SHUT);
}

/* The app is darkest right under a sheet's edge, itself again past the shadow,
   and back as it was once the sheet has gone. */
LS_CASE(test_shadow)
{
    static uint16_t under[W * H], sheet[W * H], glass[W * H];
    for (int side = LS_SLIDE_TOP; side <= LS_SLIDE_BOTTOM; side++) {
        for (int i = 0; i < W * H; i++) { under[i] = glass[i] = 0xFFFF; sheet[i] = 0x1234; }
        ls_slide_pic_t p = { .under = under, .sheet = sheet, .glass = glass, .w = W, .h = H, .side = side, .extent = 300, .shadow = 14 };
        int y0, y1;
        for (int pos = 0; pos <= 300; pos += 25) ls_slide_pic_move(&p, pos, &y0, &y1);
#define ROW(d) glass[(side == LS_SLIDE_TOP ? 300 + (d) : H - 1 - 300 - (d)) * W + 240]
        LS_CHECK(ROW(-1) == 0x1234);
        LS_CHECK((ROW(0) >> 11) < 12);
        for (int d = 1; d < 14; d++) LS_CHECK((ROW(d) >> 11) >= (ROW(d - 1) >> 11));
        LS_CHECK(ROW(14) == 0xFFFF && ROW(60) == 0xFFFF);
        for (int pos = 280; pos >= 0; pos -= 40) ls_slide_pic_move(&p, pos, &y0, &y1);
        ls_slide_pic_move(&p, 0, &y0, &y1);
        int left = 0;
        for (int i = 0; i < W * H; i++) left += glass[i] != 0xFFFF;
        LS_CHECK(left == 0);
#undef ROW
    }
}

/* Frosted glass: a black app and a white one both end up dark and even enough
   to read white words on, and still tell each other apart. */
static int light(uint16_t p) { return (p >> 11) * 2 + (p >> 5 & 63) + (p & 31) * 2; }
LS_CASE(test_frost)
{
    static uint16_t app[W * H], out[W * H];
    static uint32_t v[2 * 60 * 60], was[60 * 60];
    int mean[2];
    for (int k = 0; k < 2; k++) for (int turned = 0; turned < 3; turned++) {
        /* letters: one pixel in four lit */
        for (int i = 0; i < W * H; i++) app[i] = k && (i & 3) == 0 ? 0xFFFF : 0;
        memset(out, 0, sizeof(out));
        ls_sheet_t s;
        ls_sheet_aim(&s, out, W, H, turned);
        ls_frost_t f = { .v = v, .was = was };
        const tui_rect r = tui_rect_make(0, 0, W, 300), n = ls_sheet_panel(&s, r);
        LS_CHECK(ls_frost_take(&f, app, W, H, n, 0x2104));
        LS_CHECK(!ls_frost_take(&f, app, W, H, n, 0x2104));      /* nothing moved: no work */
        ls_frost_fill(&f, &s, r, 8);
        int lo = 999, hi = 0, outside = 0;
        long sum = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const uint16_t p = out[y * W + x];
            if (!tui_rect_contains(n, x, y)) { outside += p != 0; continue; }
            const int l = light(p);
            sum += l; if (l < lo) lo = l; if (l > hi) hi = l;
        }
        LS_CHECK(outside == 0);
        mean[k] = (int)(sum / (W * 300));
        LS_CHECK(hi - lo <= 8);                                  /* the letters are gone */
        LS_CHECK(hi < 80);                                       /* of 187: white stands on it */
    }
    LS_CHECK(mean[0] > 4 && mean[1] > mean[0] + 4);
}

/* The marks stand in their box and no further, tall or low, and none is empty. */
LS_CASE(test_marks)
{
    static uint16_t out[W * H];
    ls_sheet_t s;
    ls_sheet_aim(&s, out, W, H, 0);
    for (int low = 0; low < 2; low++) for (int m = LS_MARK_NONE + 1; m < LS_MARKS; m++) {
        memset(out, 0, sizeof(out));
        ls_bars_put(&s, (ls_mark_t)m, 20, 20, 1, low);
        const int w = LS_BARS_W(low), h = LS_BARS_H(low);
        int ink = 0, past = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (out[y * W + x]) {
            if (x >= 20 && x < 20 + w && y >= 20 && y < 20 + h) ink++; else past++;
        }
        LS_CHECK(ink > w * h / 20 && ink < w * h * 3 / 4);
        LS_CHECK(past == 0);
    }
}

/* The left edge's swell, whichever edge of the panel that is: solid, only in
   its own box, deeper with the finger, and gone without a trace. */
LS_CASE(test_swell)
{
    enum { SW = 120, SH = 160 };
    static uint16_t glass[SW * SH], under[SW * SH];
    for (int i = 0; i < SW * SH; i++) under[i] = (uint16_t)(1000 + i % 251);
    for (int side = 0; side < LS_SLIDE_SIDES; side++) {
        const bool beside = side >= LS_SLIDE_LEFT;
        ls_slide_pic_t p = { .glass = glass, .under = under, .w = SW, .h = SH, .side = side, .extent = 100,
                             .swell = 30, .swell_at = beside ? 80 : 60, .swell_half = 40, .swell_ground = 1, .swell_bar = 2, .swell_tip = 3 };
        const int long_ = beside ? SH : SW;
        int was = 0;
        for (int pos = 0; pos <= 100; pos += 10) {
            const int deep = ls_slide_swell(&p, p.swell_at, pos);
            LS_CHECK(deep >= was && deep <= p.swell);
            was = deep;
            p.pos = pos;
            ls_slide_pic_rows(&p, 0, SH);
            for (int y = 0; y < SH; y++)
                for (int x = 0; x < SW; x++) {
                    const int along = beside ? y : x;
                    const int in = side == LS_SLIDE_TOP ? y : side == LS_SLIDE_BOTTOM ? SH - 1 - y : side == LS_SLIDE_LEFT ? x : SW - 1 - x;
                    const uint16_t got = glass[y * SW + x];
                    if (in < ls_slide_swell(&p, along, pos)) LS_CHECK(got >= 1 && got <= 3);
                    else LS_CHECK(got == under[y * SW + x]);
                }
        }
        LS_CHECK(was >= p.swell - 1);
        LS_CHECK(ls_slide_swell(&p, p.swell_at + p.swell_half + 12, 100) == 0);
        LS_CHECK(ls_slide_swell(&p, p.swell_at - p.swell_half - 12, 100) == 0);
        /* one that starts in a corner stays on the glass */
        p.swell_at = 3;
        int x, y, w, h;
        ls_slide_swell_box(&p, &x, &y, &w, &h);
        LS_CHECK(x >= 0 && y >= 0 && x + w <= SW && y + h <= SH && (beside ? h : w) < long_);
        ls_slide_pic_rows(&p, 0, SH);
        p.pos = 0;
        ls_slide_pic_rows(&p, 0, SH);
        LS_CHECK(!memcmp(glass, under, sizeof(glass)));
    }
}

/* A curtain drawn move by move, only where it differs, is the one drawn whole;
   above it the bar is the app's, below it the app, and all the way out it has
   uncovered all of its sheet. */
LS_CASE(test_tray_swell_follows_and_restores)
{
    enum { SW=480, SH=1232 };
    static uint16_t glass[SW*SH], whole[SW*SH], under[SW*SH], sheet[SW*SH];
    static ls_hem_t hem[3], ref[3];
    for(int i=0;i<SW*SH;i++){ under[i]=(uint16_t)(200+i%197); sheet[i]=(uint16_t)(800+i%503); }
    for(int side=0;side<LS_SLIDE_SIDES;side++) {
        memcpy(glass,under,sizeof glass);
        ls_slide_pic_t p={.w=SW,.h=SH,.glass=glass,.sheet=sheet,.under=under,.side=side,
            .extent=280,.tray=true,.fringe=8,.hem=hem,.hem_step=10,.hem_from=-5,
            .swell_tip=1,.swell_bar=2,.tray_pages=2,.tray_mark=3};
        ls_slide_hem(&p,&hem[1],0);
        const int way[]={16,80,80,180,48,12,0,160,280,280,220,0};
        for(unsigned i=0;i<sizeof way/sizeof way[0];i++) {
            int first,last,depth=way[i];
            p.hem_at=i==2?370:90;
            p.travel=i==9?0:depth>40?40:depth;
            LS_CHECK(ls_slide_pic_move(&p,depth,&first,&last));
            if(i==1 || i==2) {
                const int k=i==2?37:9;
                LS_EQ_INT(hem[1].tip[k]-hem[1].base[k],ls_tray_rise(side<LS_SLIDE_LEFT?SH:SW));
                LS_CHECK(hem[1].tip[k]>hem[1].tip[i==2?9:37]);
            }
            ls_slide_pic_t q=p; q.hem=ref; q.glass=whole;
            ls_slide_pic_rows(&q,0,SH);
            LS_CHECK(!memcmp(glass,whole,sizeof glass));
            if(!depth) LS_CHECK(!memcmp(glass,under,sizeof glass));
        }
    }
}

LS_CASE(test_hem)
{
    enum { SW = 140, SH = 180 };
    static uint16_t part[SW * SH], whole[SW * SH], under[SW * SH], sheet[SW * SH];
    static ls_hem_t hem[3], was;
    static const int WAY[] = { 0, 22, 25, 60, 41, 90, 120, 120, 70, 21, 20, 3, 0 };
    for (int i = 0; i < SW * SH; i++) { under[i] = (uint16_t)(1000 + i % 251); sheet[i] = (uint16_t)(5000 + i % 241); }
    for (int side = 0; side < LS_SLIDE_SIDES; side++) {
        const bool beside = side >= LS_SLIDE_LEFT;
        const int along = beside ? SH : SW;
        ls_slide_pic_t p = { .glass = whole, .under = under, .sheet = sheet, .w = SW, .h = SH, .side = side, .extent = 120, .top = 20,
                             .hem = hem, .hem_from = -4, .hem_step = 10, .swell_ground = 1, .swell_bar = 2, .swell_tip = 3 };
        memcpy(part, under, sizeof(part));
        ls_slide_hem(&p, &was, 0);
        for (unsigned k = 0; k < sizeof(WAY) / sizeof(WAY[0]); k++) {
            p.pos = WAY[k];
            p.hem_at = 15 + (int)k * 10;                 /* the finger wanders */
            ls_slide_pic_rows(&p, 0, SH);
            const ls_hem_t now = hem[2];
            for (int y = 0; y < SH; y++) ls_slide_hem_row(&p, part + y * SW, y, &now, &was);
            was = now;
            LS_CHECK(!memcmp(part, whole, sizeof(part)));
            LS_CHECK(now.lo >= 0 && now.hi <= p.extent - p.top + LS_HEM_PAST);
            for (int y = 0; y < SH; y++)
                for (int x = 0; x < SW; x++) {
                    const int in = side == LS_SLIDE_TOP ? y : side == LS_SLIDE_BOTTOM ? SH - 1 - y : side == LS_SLIDE_LEFT ? x : SW - 1 - x;
                    const uint16_t got = whole[y * SW + x];
                    if (in < p.top || in >= p.top + now.hi || p.pos <= p.top) LS_CHECK(got == under[y * SW + x]);
                    else if (p.pos == p.extent && in < p.extent) LS_CHECK(got == sheet[y * SW + x]);
                }
        }
        LS_CHECK(was.n * 10 >= along && was.hi == 0);
    }
}

/* A small square's fringe: shallow, level with the finger all along the edge,
   never past it nor past the sheet, and it stands still when the finger does.
   What the board does, one frame moved in place, is what a whole one shows. */
LS_CASE(test_fringe)
{
    enum { SW = 480, SH = 480, LETTERS = 17, LIP = 36, EXT = 280, FRINGE = 25 };
    static uint16_t glass[SW * SH], whole[SW * SH], under[SW * SH], sheet[SW * SH];
    static ls_hem_t hem[3], first, other[3];
    for (int i = 0; i < SW * SH; i++) { under[i] = (uint16_t)(1000 + i % 251); sheet[i] = (uint16_t)(5000 + i % 241); }
    for (int side = LS_SLIDE_TOP; side <= LS_SLIDE_BOTTOM; side++) {
        const int top = side == LS_SLIDE_TOP ? LIP : 0;
        ls_slide_pic_t p = { .glass = glass, .under = under, .sheet = sheet, .w = SW, .h = SH, .side = side, .extent = EXT, .top = top, .fringe = FRINGE,
                             .hem = hem, .hem_from = -5, .hem_step = 10, .swell_ground = 1, .swell_bar = 2, .swell_tip = 3 };
        memcpy(glass, under, sizeof(glass));
        ls_slide_hem(&p, &hem[1], 0);
        LS_CHECK(hem[1].hi == 0 && hem[1].lo == 0);
        ls_hem_t was = hem[1];
        /* down with a finger, let go past half and settled open, then all the way back */
        int way[200], n = 0;
        for (int at = top + 3; at < EXT * 2 / 3; at += 7) way[n++] = at;
        const int let_go = n;
        for (int at = way[n - 1]; at != EXT;) way[n++] = at = ls_sg_settle(at, EXT);
        const int opened = n;
        for (int at = EXT; at;) way[n++] = at = ls_sg_settle(at, 0);
        for (int k = 0; k < n; k++) {
            int y0, y1;
            LS_CHECK(ls_slide_pic_move(&p, way[k], &y0, &y1) || (k && way[k] == way[k - 1]) || (way[k] <= top && !was.hi));
            const ls_hem_t now = hem[1];
            const int q = way[k] > top ? way[k] - top : 0;
            LS_CHECK(now.hi <= q && now.hi <= EXT - top);        /* never past the finger, never past the sheet */
            LS_CHECK(now.hi >= q - 1);
            LS_CHECK(now.hi - now.lo <= 2 * LETTERS);
            for (int b = 0; b < now.n; b++) {
                LS_CHECK(now.tip[b] - now.base[b] <= FRINGE);
                LS_CHECK(!b || abs(now.tip[b] - now.tip[b - 1]) <= 3);     /* a shallow line of ends, no teeth */
                if (k && q > FRINGE && was.lo > 0) LS_CHECK(now.tip[b] - was.tip[b] == now.lo - was.lo);   /* all of it as one */
                if (k < opened) LS_CHECK(now.tip[b] >= was.tip[b]);        /* no swing back on the way in */
                else LS_CHECK(now.tip[b] <= was.tip[b]);
            }
            ls_slide_pic_t q2 = p;
            q2.glass = whole; q2.hem = other;
            ls_slide_pic_rows(&q2, 0, SH);
            LS_CHECK(!memcmp(glass, whole, sizeof(glass)));
            /* the finger wanders sideways: nothing follows it */
            ls_slide_hem(&q2, &first, way[k]);
            q2.hem_at = 400;
            ls_slide_hem(&q2, &other[0], way[k]);
            LS_CHECK(!memcmp(&first, &other[0], sizeof(first)));
            was = now;
        }
        LS_CHECK(let_go > 10 && opened - let_go < 8);            /* it does not dawdle home */
        LS_CHECK(!memcmp(glass, under, sizeof(glass)));
    }
}
