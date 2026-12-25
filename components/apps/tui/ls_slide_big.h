/* TRIAL (CONFIG_LS_SWIPE_TRIAL): slides on a tall panel, where a picture is
   three times the small square's. This moves a sheet or a page between
   finished pictures with the PPA or the CPU, straight into the scanned frame
   or into the spare one and flipped, and keeps the numbers that say how each
   way did. Everything here is in the panel's own (portrait) pixels. */
#ifndef LS_SLIDE_BIG_H
#define LS_SLIDE_BIG_H
#include "ls_slide.h"
#include "ls_tui.h"

#if defined(LS_SWIPE_TRIAL)
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    enum { LS_BIG_CPU, LS_BIG_PPA, LS_BIG_DMA } engine;   /* who copies */
    bool flip;     /* compose in the spare frame, show it at the next refresh */
    int  poll_ms;  /* touch reads while a finger drags, straight mode */
} ls_big_mode_t;
extern ls_big_mode_t ls_big_mode;

bool ls_big_start(void);
void ls_big_copy(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h);
/* The same, and back before it is done: the next copy waits for it, and so
   must anyone who reads or writes `dst` before then. */
void ls_big_copy_go(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h);
void ls_big_copy_wait(void);
/* ls_slide_ui.c: the switch, and the reader's coordinates to the panel's. */
extern volatile bool ls_slide_wanted;
void ls_slide_raw(int *x, int *y);
/* The spare frame is made the same as the glass, on its own, ahead of a begin. */
void ls_big_ahead(const ls_slide_pic_t *p);
/* A finger has a sheet or a page: p->pos is what the glass shows. `ahead`:
   ls_big_ahead was just called and nothing drew since. */
void ls_big_begin(const ls_slide_pic_t *p, tui_rect win, bool ahead);
void ls_big_place(ls_slide_pic_t *p, int pos);
/* An app or a sheet drew on the glass while a sheet was out: the spare frame
   is copied again before the next move. */
void ls_big_drew(void);
/* The move is over: the glass is the frame the apps draw in again. */
void ls_big_end(const ls_slide_pic_t *p);
/* Flip mode: sleep until it is time to read the finger for the next refresh. */
bool ls_big_pace(void);
void ls_big_sample(int64_t received);
/* The frame on the glass, held against the app behind a sheet that closes: it
   samples a few hundred pixels past the sheet. Two frames taking turns with
   different apps in them flash, and no screenshot is quick enough to say so. */
void ls_big_look(const ls_slide_pic_t *p);
extern uint32_t ls_big_looked, ls_big_stray;
void ls_big_reset(void);
void ls_big_print(void);
/* What a sheet's first touch went on, the slowest of each, us: the app's copy
   and the second frame's started, its blur, the band at its edge; then all of
   it drawn, while a finger has it, and the px that finger was ever held back. */
extern uint32_t ls_big_first[5];
#ifdef __cplusplus
}
#endif
#endif
#endif
