#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/* Coordinates are visible panel pixels, before grid scaling or margins. */
/* How far in from the edge a swipe may land. LS_BACK_EDGE is 5 mm of the M5's
   glass and 2.4 mm of a T-Display's, which a quick thumb has crossed before
   the panel's first report: there it is LS_BACK_EDGE_FINE. A finger that rests
   in the part added is on a key and is given back. */
enum { LS_BACK_EDGE_FINE = 56, LS_BACK_REST_US = 300000 };
enum { LS_BACK_EDGE = 32, LS_BACK_DISTANCE = 32, LS_BACK_START = 4 };
enum {
    LS_BACK_SWELL_PITCH = 12, LS_BACK_SWELL_BAR = 6, LS_BACK_SWELL_TIP = 6,
    LS_BACK_SWELL_DEPTH = 72, LS_BACK_SWELL_HALF = 190, LS_BACK_SWELL_DRAG = 200,
    LS_BACK_SWELL_SAVE = 2 * (LS_BACK_SWELL_HALF + LS_BACK_SWELL_PITCH),
};
typedef enum {
    LS_BACK_PASS, LS_BACK_HOLD, LS_BACK_GIVE, LS_BACK_ACCEPT, LS_BACK_CANCEL
} ls_back_result_t;
typedef struct {
    int x, y, drag;
    int64_t since;
    bool held, forward, far;
} ls_back_path_t;

static inline ls_back_result_t ls_back_path_zone(ls_back_path_t *path, int edge,
    bool first, bool down, bool eligible, bool invalid, int x, int y, int64_t us)
{
    if (first) {
#ifdef __cplusplus
        *path = {};
#else
        *path = (ls_back_path_t){0};
#endif
        if (!eligible || invalid || x < 0 || x >= edge) return LS_BACK_PASS;
        path->x = x;
        path->y = y;
        path->since = us;
        path->held = true;
        return LS_BACK_HOLD;
    }
    if (!path->held) return LS_BACK_PASS;
    if (invalid || !eligible) {
        path->held = false;
        return LS_BACK_CANCEL;
    }

    const int dx = x - path->x;
    const int dy = abs(y - path->y);
    if (!down) {
        path->held = false;
        return path->far && us - path->since <= 2500000 ? LS_BACK_ACCEPT : LS_BACK_GIVE;
    }

    /* Overwhelming motion along the edge belongs to a scroll, and can be
       handed back right away. Allow a thumb to curve on its way in. */
    if (dx <= -2 * LS_BACK_START || (dy >= 16 && dy > 2 * dx) || us - path->since > 2500000 ||
        (path->x >= LS_BACK_EDGE && dx < LS_BACK_START && us - path->since > LS_BACK_REST_US)) {
        path->held = false;
        return LS_BACK_GIVE;
    }
    path->forward = dx >= LS_BACK_START && dx >= dy;
    path->far = dx >= LS_BACK_DISTANCE && dx >= dy;
    path->drag = dx;
    return LS_BACK_HOLD;
}

static inline ls_back_result_t ls_back_path_sample(ls_back_path_t *path,
    bool first, bool down, bool eligible, bool invalid, int x, int y, int64_t us)
{
    return ls_back_path_zone(path, LS_BACK_EDGE, first, down, eligible, invalid, x, y, us);
}

/* Native to visible coordinates. 1 and 2 are the two landscape postures. */
static inline void ls_back_upright(int turn, int w, int h, int *x, int *y)
{
    const int a = *x, b = *y;
    if (turn == 1) { *x = w - 1 - b; *y = a; }
    if (turn == 2) { *x = b; *y = h - 1 - a; }
}

typedef struct {
    int centre, turn, depth, half;
    bool lit;
} ls_back_swell_t;

typedef struct { int depth; bool bar; } ls_back_lane_t;
enum { LS_BACK_INK_GROUND, LS_BACK_INK_BAR, LS_BACK_INK_TIP };

static inline unsigned ls_back_cue(int along, int turn, int drag, bool lit)
{
    if (along < 0 || along >= 0xffff) return 0;
    const unsigned travel = drag > LS_BACK_SWELL_DRAG ? (unsigned)LS_BACK_SWELL_DRAG : drag > 0 ? (unsigned)drag : 0;
    return (unsigned)(along + 1) | (unsigned)turn << 16 | (unsigned)lit << 18 | travel << 19;
}

/* The same profile as ls_slide_swell, including on compact builds without slides. */
static inline ls_back_swell_t ls_back_swell(unsigned cue)
{
    const int t = 256 - (int)(cue >> 19) * 256 / LS_BACK_SWELL_DRAG;
    const ls_back_swell_t shape = {
        (int)(cue & 0xffff) - 1, (int)(cue >> 16 & 3),
        LS_BACK_SWELL_DEPTH * (65536 - t * t) >> 16,
        LS_BACK_SWELL_HALF * (65536 - t * t / 2) >> 16, (cue >> 18 & 1) != 0,
    };
    return shape;
}

static inline ls_back_lane_t ls_back_swell_lane(ls_back_swell_t shape, int along)
{
    const int d = along - shape.centre + LS_BACK_SWELL_PITCH / 2;
    int pitch = d % LS_BACK_SWELL_PITCH;
    if (pitch < 0) pitch += LS_BACK_SWELL_PITCH;
    const int bar = d - pitch;
    int depth = 0;
    if (shape.depth && abs(bar) < shape.half) {
        const int u = bar * 256 / shape.half;
        const int bell = (65536 - u * u) >> 8;
        depth = shape.depth * bell * bell >> 16;
    }
    const int margin = (LS_BACK_SWELL_PITCH - LS_BACK_SWELL_BAR) / 2;
    const ls_back_lane_t lane = {depth, pitch >= margin && pitch < margin + LS_BACK_SWELL_BAR};
    return lane;
}

static inline unsigned ls_back_swell_ink(ls_back_lane_t lane, int in)
{
    if (!lane.bar || in >= lane.depth - 2) return LS_BACK_INK_GROUND;
    return in >= lane.depth - 2 - LS_BACK_SWELL_TIP ? LS_BACK_INK_TIP : LS_BACK_INK_BAR;
}

static inline void ls_back_native(int turn, int w, int h, int in, int along, int *x, int *y)
{
    *x = turn == 1 ? along : turn == 2 ? w - 1 - along : in;
    *y = turn == 1 ? h - 1 - in : turn == 2 ? in : along;
}

typedef struct { ls_back_swell_t shape; uint16_t ink[3]; } ls_back_paint_t;

/* Paints `self` into the frame, or takes it off, keeping what it covers in
   `saved`. `other` is the one before it or after it: what both have is written
   once. A pixel with the cue's own colour counts as the cue, so an app must
   not draw while it is on: take it off first (touch_back_lift). */
static inline void ls_back_pixels(uint16_t *pixels, int w, int h, const ls_back_paint_t *self,
                                  const ls_back_paint_t *other, uint16_t (*saved)[LS_BACK_SWELL_DEPTH],
                                  bool paint, int *low, int *high)
{
    const ls_back_swell_t shape = self->shape;
    if (!shape.depth) return;
    const int along = shape.turn ? w : h, deepest = shape.turn ? h : w;
    const int span = shape.half + LS_BACK_SWELL_PITCH / 2;
    const int first = shape.centre > span ? shape.centre - span : 0;
    const int last = shape.centre + span + 1 < along ? shape.centre + span + 1 : along;
    const int dy = shape.turn == 1 ? -1 : shape.turn == 2 ? 1 : 0, stride = dy ? dy * w : 1;
    for (int at = first; at < last; at++) {
        const ls_back_lane_t lane = ls_back_swell_lane(shape, at);
        ls_back_lane_t peer = lane;
        if (shape.turn == other->shape.turn) peer = ls_back_swell_lane(other->shape, at);
        else peer.depth = 0;
        const int depth = lane.depth < deepest ? lane.depth : deepest;
        const int shared = depth < peer.depth ? depth : peer.depth;
        const int begin = paint ? 0 : shared;
        if (begin == depth) continue;
        int x, y;
        ls_back_native(shape.turn, w, h, begin, at, &x, &y);
        uint16_t *pixel = pixels + y * w + x, *kept = saved[at % LS_BACK_SWELL_SAVE];
        for (int in = begin; in < depth; in++, y += dy) {
            const uint16_t ink = self->ink[ls_back_swell_ink(lane, in)];
            uint16_t value = ink;
            if (paint) {
                if (in >= shared || *pixel != other->ink[ls_back_swell_ink(peer, in)]) kept[in] = *pixel;
            } else value = *pixel == ink ? kept[in] : *pixel;
            if (*pixel != value) {
                *pixel = value;
                if (y < *low) *low = y;
                if (y + 1 > *high) *high = y + 1;
            }
            if (in + 1 < depth) pixel += stride;
        }
    }
}
