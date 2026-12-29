/* The four sheets of the slide controls, and their life on the glass.
   UI task only. The caller owns the finger's samples and the waiting:

     press     ls_slide_down   true: this layer has the finger
     move      ls_slide_move   LS_SG_APP: hand the finger to the app instead
     lift      ls_slide_up     LS_SG_APP: the same, as a tap
     after     ls_slide_step   until it answers false, one step a panel frame
     frame     ls_slide_tick   once after each ordinary frame                */
#ifndef LS_SLIDE_UI_H
#define LS_SLIDE_UI_H
#include "ls_slide.h"
#include "ls_slide_big.h"
#ifdef __cplusplus
extern "C" {
#endif

/* The grid has just begun: controls on, every sheet in. False where there is
   no room for them or no memory. */
bool ls_slide_start(void);
/* Before the grid ends. */
void ls_slide_stop(void);
bool ls_slide_on(void);
void ls_slide_sampler_back(bool enabled);

/* SETTINGS > SCROLL. All zero is as shipped. */
typedef struct {
    bool no_pages;                   /* HOME's pages do not follow the finger */
    bool no_drop;                    /* nothing comes from the top */
    bool hide_keys;                  /* the apps' buttons go to a sheet from below */
    bool show_tabs;                  /* HOME, MESH, RADIOS and SET stay on the glass, not on the drop-down only */
    bool no_back;                    /* the left edge does not go back */
    uint8_t reach;                   /* how far opens it: 0 a third, 1 short, 2 long */
    uint8_t pace;                    /* the rest of the way: 0 quick, 1 soft, 2 at once */
} ls_slide_opts_t;
ls_slide_opts_t ls_slide_opts(void);
/* Saved, and in force from the next frame. */
void ls_slide_opts_set(ls_slide_opts_t o);
/* How long the last swipes took from the finger to the glass, us; 0: none yet. */
uint32_t ls_slide_lag_us(void);

bool ls_slide_down(int x, int y, int64_t us);
ls_sg_t ls_slide_move(int x, int y, int64_t us);
ls_sg_t ls_slide_up(int64_t us);
bool ls_slide_step(void);
/* A sheet is drawn from its moving edge inwards while a finger already has it;
   false once all of it is. The UI task's, between ls_slide_down and the end. */
bool ls_slide_more(void);
/* The same work split for a task that outranks the UI's, so a slide keeps up
   whatever the UI task is doing. Between ls_slide_down and the sheet at rest
   the UI task leaves the slide layer alone: follow() moves the sheet and says
   when the finger is not a slide after all (SHEET, APP: the UI task's again),
   lift() is true for a slide let go, glide() is one step home, false there.
   The UI task then calls ls_slide_step once to finish. */
ls_sg_t ls_slide_follow(int x, int y, int64_t us);
bool ls_slide_lift(int64_t us);
bool ls_slide_glide(void);
void ls_slide_tick(void);

/* Open a side without a finger, or LS_SLIDE_NONE to shut: then step. */
void ls_slide_go(int side);
/* A key on the page asks for a side: it comes out after this frame. */
#if !defined(ESP_PLATFORM)
void ls_slide_print_controls(void);
#endif
/* The side that is out, or LS_SLIDE_NONE. */
int ls_slide_side(void);
int ls_slide_extent(int side);
#ifdef __cplusplus
}
#endif
#endif
