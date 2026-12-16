/* The screensaver: an installed app that says LAP_SCREENSAVER(), opened
   from HOME once nobody has touched the board for the time chosen in
   SETTINGS > DISPLAY.

   It opens only from HOME, so a decoder or a call on screen is never
   covered. A touch or a key in the app closes it (the app's own lap_exit)
   and HOME is back. When the screen would have gone dark (auto-dim's screen
   off, a power mode) the board closes the app and goes dark as before, so a
   PIN lock still locks. Preview opens the chosen one now and comes back to
   SETTINGS. */
#ifndef LS_SAVER_H
#define LS_SAVER_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The frame loop, after the auto-dim clock: opens, returns and times out. */
void ls_saver_tick(void);

/* SETTINGS > DISPLAY rows. */
void ls_saver_show(char *b, size_t n);
void ls_saver_step(int dir);
void ls_saver_next(void);
void ls_saver_after_show(char *b, size_t n);
void ls_saver_after_step(int dir);
void ls_saver_after_next(void);
void ls_saver_preview_show(char *b, size_t n);
void ls_saver_preview(void);
/* True with no screensaver chosen: its other rows hide. */
bool ls_saver_none(void);
int  ls_saver_on(void);

/* 'saver' on the console. */
void ls_saver_console_register(void);

#ifdef __cplusplus
}
#endif

#endif
