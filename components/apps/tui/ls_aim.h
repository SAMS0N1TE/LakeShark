/* Aiming an antenna by a level: turn once on the spot and the page says
   which way the station came in best, how sure that is and how far to turn
   back. Where the board has no usable compass it goes by the clock instead:
   how far the level now is under the best of the last two minutes, and how
   long ago that was.

   The screen that opens it feeds the levels its own receiver measures;
   nothing here touches a radio. UI task only. */
#ifndef LS_AIM_H
#define LS_AIM_H

#include <stdint.h>
#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

void ls_aim_open(void);
void ls_aim_close(void);
void ls_aim_clear(void);
/* A level in dBm heard at heard_us (esp_timer). `serial` is any number that
   changes with a new reading; the same one again is not counted twice. */
void ls_aim_level(float dbm, int64_t heard_us, uint32_t serial);
/* `quality` is a line about what comes in ("2.3 % of packets lost"), or
   NULL; `none` says why there is no level while none came yet. */
void ls_aim_draw(tui_surface *sf, tui_rect r, const char *quality, const char *none);

#ifdef __cplusplus
}
#endif
#endif
