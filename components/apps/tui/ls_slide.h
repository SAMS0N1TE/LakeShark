/* Slide controls: a sheet behind each edge of a small touch screen.

   The same edge does the same job in every app:
     top     STATUS    clock, battery, volume, brightness, lock
     bottom  CONTROLS  the open app's own keys, its OPTIONS and its help
     left    BACK      swiped in and let go: one step back
     right   YOURS     the action the user chose for it

   On HOME a finger going sideways anywhere turns the page instead: the page
   beside it comes in with the finger, the whole width of the glass.

   A sheet follows the finger from the first sample. The app and the sheet
   each keep a finished picture; moving the sheet only copies pixels between
   them, so it costs the same over a map as over an empty screen. No app
   draws, and nothing touches a radio or the card, while a finger moves.

   This file is the gesture and the picture. It knows no app, no task and no
   board; ls_slide_ui.c joins it to the TUI. */
#ifndef LS_SLIDE_H
#define LS_SLIDE_H

#include <stdbool.h>
#include <stdint.h>

#if defined(ESP_PLATFORM)
#include "ls_board.h"
#else
#undef LS_HAS_SLIDES
#define LS_HAS_SLIDES 1
#endif
/* After ls_board.h, which is where a board's build may switch the swipes on. */
#if defined(LS_SWIPE_TRIAL)
#include "tuilib/tui_core.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* A small square touch panel, the kind slide controls are for: as wide as a
   landscape strip is tall, so neither posture's layout fits it. A screen
   gives it thumb-sized keys, one job at a time, the rest on the bottom sheet. */
#if LS_HAS_SLIDES && defined(ESP_PLATFORM)
/* The board's glass is square whichever way it is held, or never is: a
   constant, so the layouts it has no use for fold away and leave their room
   in the image. */
#if defined(LS_SWIPE_TRIAL)
static inline bool ls_tui_is_square(void) { return false; }
#else
static inline bool ls_tui_is_square(void) { return true; }
#endif
#elif LS_HAS_SLIDES
bool ls_tui_is_square(void);
#else
static inline bool ls_tui_is_square(void) { return false; }
#endif

typedef enum { LS_SLIDE_TOP, LS_SLIDE_BOTTOM, LS_SLIDE_LEFT, LS_SLIDE_RIGHT, LS_SLIDE_SIDES } ls_slide_side_t;
#define LS_SLIDE_NONE (-1)

/* ------------------------------------------------------------- gesture */
typedef enum {
    LS_SG_IDLE,       /* no finger here */
    LS_SG_WAIT,       /* a finger that may become a slide; the app is not told yet */
    LS_SG_APP,        /* not a slide: the app gets the finger, from where it landed */
    LS_SG_DRAG,       /* .pos follows the finger */
    LS_SG_SHEET,      /* a finger on the open sheet, moving across it (a level) */
    LS_SG_TAP,        /* lifted without sliding */
    LS_SG_OPEN,       /* let go: the sheet goes the rest of the way in */
    LS_SG_SHUT,       /* let go: it goes back out */
} ls_sg_t;

#define LS_SG_HIST 6
typedef struct {
    int w, h;
    bool full;                       /* an app owns the whole screen: thin edges */
    bool pager;                      /* sideways anywhere turns a page (HOME) */
    bool turning;                    /* this finger may, or does */
    int extent[LS_SLIDE_SIDES];      /* px each sheet covers when open */
    int reach;                       /* percent of that a slow finger must pull to open it; 0: a third */
    int bar;                         /* px of the top sheet that show while it is shut: a finger there has hold of them */
    int side_zone;                   /* px from a side edge that are its, and only a finger's way from where it landed counts; 0: the usual */
    int open;                        /* the open side, or LS_SLIDE_NONE */
    /* the finger */
    ls_sg_t state;
    int side;
    bool closing;
    int x0, y0, x, y, pos, grab;
    int64_t t0;
    struct { int pos; int64_t t; } hist[LS_SG_HIST];
    unsigned hist_n;
} ls_sg_ctx_t;

/* A finger lands. True: this layer takes it (state WAIT). */
bool ls_sg_down(ls_sg_ctx_t *g, int x, int y, int64_t us);
ls_sg_t ls_sg_move(ls_sg_ctx_t *g, int x, int y, int64_t us);
ls_sg_t ls_sg_up(ls_sg_ctx_t *g, int64_t us);
/* The finger that just landed is on a fader: wherever it goes now, the sheet
   stays where it is (LS_SG_SHEET). */
void ls_sg_hold(ls_sg_ctx_t *g);
/* Let go now, standing still: would the sheet open? */
bool ls_sg_far(const ls_sg_ctx_t *g);
/* The edge a point is on, or LS_SLIDE_NONE. */
int ls_sg_edge(const ls_sg_ctx_t *g, int x, int y);
/* Where a sheet let go at `pos` is one step later on its way to `target`. */
int ls_sg_settle(int pos, int target);
/* The same at a pace of the owner's: 0 there at once, 1 as settle, 2 softer. */
int ls_sg_glide(int pos, int target, int pace);

/* ------------------------------------------------------------- picture */
/* A curtain's lower edge: per bar, px of the sheet it uncovers and px to the
   end of the bar that hangs from there. lo, hi: the least and the most of all. */
#define LS_HEM_BARS 180
typedef struct { int16_t n, lo, hi, pos, base[LS_HEM_BARS], tip[LS_HEM_BARS]; } ls_hem_t;
#define LS_HEM_PAST 40               /* extra background for non-tray sheets */
#define LS_HEM_GAP  2                /* px a bar leaves free at either side of its step */
#define LS_HEM_TIP  6

/* The same soft-ended hump for a curtain and an edge confined to a grid row. */
static inline int ls_slide_hill(int d, int half)
{
    if (d <= -half || d >= half) return 0;
    const int u = d * 256 / half, b = (65536 - u * u) >> 8;
    return b * b >> 8;
}

/* HOME and the receiver must request the same footprint. The eight-pixel
   resting seam is not a limit on how far the moving bars reach into the app. */
static inline int ls_tray_rise(int height) { return (height*7+30)/60; }
static inline int ls_tray_bar_height(int at,int finger,int width,int full,int strength)
{
    const int radius=at<finger ? finger : width-finger;
    const int hill=strength ? ls_slide_hill(at-finger,radius) : 0;
    const int sides=(full+2)/4;
    const int rise=sides+((full-sides)*hill+128)/256;
    return (8*(256-strength)+rise*strength+128)/256;
}

typedef struct {
    uint16_t *glass;                 /* what the panel scans */
    const uint16_t *under, *sheet;   /* the app, and the sheet where it lies when open */
    int w, h, side, extent;
    int pos;                         /* px of the sheet on the glass now */
    bool push;                       /* a page: the app moves out as it comes in */
    int head, foot;                  /* rows of glass a page leaves alone, above and below it */
    /* A sheet of glass: where it holds `clear` the app shows, more of it
       at the moving edge; where it holds `smoke`, behind the words, less.
       The side tabs are clearer than the top and bottom sheets. `clear` is the colour it darkens towards. */
    bool see;
    uint16_t clear, smoke;
    int shadow;                      /* px of the app darkened past a top or bottom sheet's edge */
    /* No sheet at all: the edge itself swells towards the finger, a hill of
       bars as solid as the glass's frame. `sheet` is not looked at. */
    int swell;                       /* px it is deep at the most; 0: a sheet */
    int swell_at, swell_half;        /* its middle, along the edge, and px to either side of that */
    uint16_t swell_ground, swell_bar, swell_tip;      /* a hem's too */
    /* A curtain: the sheet stands still and bars hanging from the edge uncover
       it, a hump under the finger first, then along its whole width. For two
       frames, what each one shows, and room for the next; NULL: no curtain. */
    ls_hem_t *hem;
    int tray_page, tray_pages;
    uint16_t tray_mark;
    bool tray;                       /* an opaque tray that moves under its thin bars */
    int travel;
    int fringe;                      /* 0: that. Else a glass with no rows to spare: bars this long at the most, within
                                        the extent, each of one length from first to last and level with the finger */
    int top;                         /* px at the edge that are not its own: the status bar */
    int hem_at, hem_from, hem_step;  /* the finger, the first bar and from one to the next, along the edge */
#if defined(LS_SWIPE_TRIAL)
    tui_rect sheet_box;              /* native bounds of a packed sheet, or empty for a full frame */
    bool fixed_under;                /* the spare panel frame holds the app and cannot be flipped */
#endif
} ls_slide_pic_t;

void ls_slide_hem(const ls_slide_pic_t *p, ls_hem_t *h, int pos);
/* One of the panel's rows with the curtain at `h`. `was`: what `out` shows of
   it now, so only what differs is written; NULL: all of the row. */
void ls_slide_hem_row(const ls_slide_pic_t *p, uint16_t *out, int y, const ls_hem_t *h, const ls_hem_t *was);

/* How deep the swell is `along` px down the edge with a finger `pos` px in. */
int ls_slide_swell(const ls_slide_pic_t *p, int along, int pos);
/* The part of the glass it can touch, and one row of that as it should be. */
void ls_slide_swell_box(const ls_slide_pic_t *p, int *x, int *y, int *w, int *h);
void ls_slide_swell_row(const ls_slide_pic_t *p, uint16_t *out, int y, int pos);

/* Move the sheet to `pos`. Answers the rows that changed; false for none. */
bool ls_slide_pic_move(ls_slide_pic_t *p, int pos, int *y0, int *y1);
/* The app's pixels d px past the edge of a sheet, as its shadow leaves them. */
void ls_slide_shadow(uint16_t *out, const uint16_t *app, int n, int d, int depth);
/* The app or the sheet changed rows y0..y1-1: bring them to the glass. */
void ls_slide_pic_rows(const ls_slide_pic_t *p, int y0, int y1);

/* ------------------------------------------------------------- timing */
/* Finger sample read to pixels written back, and the gaps between moves. */
#define LS_SLIDE_RING 128
typedef struct {
    uint32_t us[LS_SLIDE_RING];
    unsigned n;
    uint32_t max;
} ls_slide_ring_t;
void ls_slide_ring_add(ls_slide_ring_t *r, int64_t us);
/* p in 0..100 over the ring; 0 with nothing in it. */
uint32_t ls_slide_ring_pct(const ls_slide_ring_t *r, int p);

#ifdef __cplusplus
}
#endif
#endif
