/* A page of its own for an experiment. The decoder (exp_<id>.c) knows
   nothing of the screen: it answers a copy of what it holds, and a
   page_<name>.c here draws it and offers what can be done with it. An
   experiment without a page still gets its readout lines (ls_experiments.h).

   All of it runs on the UI task. */
#ifndef LS_EXP_PAGE_H
#define LS_EXP_PAGE_H

#include <stdio.h>

#include "../ls_experiments.h"
#include "../ls_tui_screen.h"
#include "exp_ui.h"

/* A part of a page. The UI task has 8 KB of stack, and inlined into draw()
   the parts would all hold theirs at once. */
#define XP_PART static __attribute__((noinline)) void

typedef struct {
    const char *id;                                    /* the experiment's */
    uint8_t hue;
    void (*enter)(void);                               /* opened, or come back to */
    void (*draw)(tui_surface *sf, tui_rect in, bool running);
    int  (*keys)(ls_btn_t *out, uint8_t *hues, int max); /* its own keys, up to 4 */
    void (*act)(char k);                               /* one of them pressed */
    bool (*key)(ls_tk_t k, char ch);                   /* arrows and the like */
    bool (*touch)(int x, int y);
    const ls_opt_ctx_t *(*options)(void);              /* its second view's own list; NULL for the usual one */
    bool (*back)(void);                                /* leave a second view; false on the first */
    uint32_t (*finds)(char *name, size_t n);           /* how many it has found so far, and the last one's name */
    int  (*csv)(FILE *f);                              /* rows written, header not counted */
} exp_page_t;

const exp_page_t *exp_page_of(const ls_experiment_t *e);

/* ---- what pages may do ---- */
void xp_say(const char *f, ...) __attribute__((format(printf, 1, 2)));  /* the line over the keys */
/* Where this board is: its GPS or HOME. False when it does not know. */
bool xp_here(double *lat, double *lon);
void xp_map(double lat, double lon, const char *name);
void xp_compass(double lat, double lon, const char *name);
void xp_tune(uint32_t hz, const char *mode, const char *name);
void xp_save(uint32_t hz, const char *mode, const char *name, const char *app);
/* The one that is open is running, as against merely shown. */
bool xp_running(const char *id);
void xp_restart(const char *id);                       /* a changed setting, applied to a running one */
/* "0:42" since it was started; "" when it is not running. */
void xp_listened(char *out, size_t n);

extern const exp_page_t exp_page_offset, exp_page_radar, exp_page_aviation, exp_page_uat, exp_page_wisun, exp_page_zwave, exp_page_loramon, exp_page_atemos, exp_page_p25site, exp_page_survey, exp_page_rs41, exp_page_dfm17, exp_page_pagers, exp_page_lr433;

#endif
