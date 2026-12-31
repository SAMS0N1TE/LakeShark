/* A radio dial and a pending destination both live in Hz. The view can
   move without either of them moving, even when the finger lifts between frames. */
#pragma once
#include "ls_tui_touch.h"
#include "ls_wf_drag.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "ls_pixel_wf.h"

static inline void scope_pixels(ls_pwf_t *p, int dial, int mark)
{
    int d = dial < 0 ? -1 : dial + 1;
    if (d != p->dial1) { p->dial1 = d; p->redraw = true; }
    ls_pwf_mark(p, mark, 0xfe00);
}

typedef struct {
    uint32_t dial, mark, seen;
    int offset, origin, pinch;
    bool ready, dragging, chord;
} ls_scope_t;

static inline int scope_col(uint32_t hz, uint32_t center, uint32_t span, int w)
{
    const int64_t d = (int64_t)hz - center + span / 2;
    return hz && d >= 0 && d < span ? (int)(d * w / span) : -1;
}

static inline uint32_t scope_pick(uint32_t center, uint32_t span, int w, int x,
                                  uint32_t dial, uint32_t step)
{
    int64_t hz = (int64_t)center - span / 2 + (int64_t)span * (2*x + 1) / (2*w);
    if (step) hz = dial + ls_wf_steps(hz - dial, step) * step;
    return hz > 0 && hz <= UINT32_MAX ? (uint32_t)hz : 0;
}

static inline bool scope_return(ls_scope_t *s, tui_rect arrow, int x, int y)
{
    if (!tui_rect_contains(arrow,x,y)) return false;
    s->offset=0; s->mark=0; s->dragging=false;
    return true;
}

static inline tui_rect scope_arrow(tui_surface *sf, tui_rect r, uint32_t dial,
                                   uint32_t center, uint32_t width, bool muted)
{
    if (!dial || !width || r.w<18 || scope_col(dial,center,width,r.w)>=0)
        return tui_rect_make(0,-1,0,0);
    char label[32];
    const bool left = dial<center;
    snprintf(label,sizeof(label),"%s%u.%06u%s%s",left?"< ":"",(unsigned)(dial/1000000),
             (unsigned)(dial%1000000),left?"":" >",muted?" MUTED":"");
    int n=(int)strlen(label);
    tui_rect hit=tui_rect_make(left?r.x:r.x+r.w-n,r.y,n,3);
    tui_put_str(sf,r,hit.x,hit.y,label,TUI_ATTR(TUI_BLACK,TUI_YELLOW|TUI_BRIGHT));
    return hit;
}

/* Work in signed 64-bit Hz before clipping either band end. */
static inline int scope_follow(ls_scope_t *s, tui_rect plot, uint32_t dial, uint32_t span, int limit)
{
    int x, y, x0, y0, cw, ch, xy[4];
    const uint32_t end = ls_tui_touch_drags(&x0, &y0, &x, &y);
    if (!s->ready || dial != s->dial)
        *s = (ls_scope_t){.dial=dial, .ready=true, .seen=end};
    const bool lifted = s->seen != end;
    s->seen = end;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0 || plot.w <= 0 || !span) return 0;
    unsigned n = ls_tui_touch_pair(xy);
    if (n >= 2 || s->chord) {
        s->dragging = false;
        s->chord = n != 0;
        if (!n) s->pinch = 0;
        if (n != 2 || (!s->pinch && (!tui_rect_contains(plot, xy[0]/cw, xy[1]/ch) ||
                                      !tui_rect_contains(plot, xy[2]/cw, xy[3]/ch)))) return 0;
        const int distance = abs(xy[2]-xy[0]) + abs(xy[3]-xy[1]);
        if (!s->pinch) s->pinch = distance;
        if (distance > 32 && distance * 2 > s->pinch * 3) { s->pinch = distance; return 1; }
        if (distance > 16 && distance * 3 < s->pinch * 2) { s->pinch = distance; return -1; }
        return 0;
    }
    const bool down = !lifted && ls_tui_touch_px(&x, &y, &x0, &y0, NULL);
    if ((down || lifted) && tui_rect_contains(plot, x0/cw, y0/ch)) {
        const int dx = x - x0;
        if (!s->dragging && abs(dx) >= 10 && abs(dx) > abs(y-y0)) {
            s->origin = s->offset;
            s->dragging = true;
        }
        if (s->dragging) {
            if (down) ls_tui_touch_claim();
            int64_t off = s->origin - (int64_t)dx * span / (cw * plot.w);
            if (off < -limit) off = -limit;
            if (off > limit) off = limit;
            if (off < 500000LL-dial) off = 500000LL-dial;
            /* The dongle's end; a dial above it is a 2.4 GHz radio's. */
            if (dial <= 1766000000 && off > 1766000000LL-dial) off = 1766000000LL-dial;
            s->offset = (int)off;
        }
    }
    if (!down) s->dragging = false;
    return 0;
}

static inline void scope_overlay(tui_surface *sf, tui_rect plot, int px, int cw, int mark)
{
    if (cw<1) return;
    int dial=px<0 ? -1 : px/cw;
    for (int i = 0; i < plot.h; ++i) {
        if (dial >= 0) {
            tui_put_char(sf, plot, plot.x + dial, plot.y + i, ':',
                         TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            int x=plot.x+dial, y=plot.y+i;
            if (x>=0 && x<sf->w && y>=0 && y<sf->h)
                sf->back[y*sf->w+x].face=TUI_DIAL|(px%cw);
        }
        if (mark >= 0 && (mark != dial || (i & 1)))
            tui_put_char(sf, plot, plot.x + mark, plot.y + i, '|',
                         TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
}

static inline void scope_lines(tui_surface *sf, tui_rect plot, uint32_t hz,
                               uint32_t center, uint32_t span, int mark)
{
    int cw=0;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (cw<1) return;
    int px=scope_col(hz,center,span,plot.w*cw);
    scope_overlay(sf,plot,px,cw,mark);
}
