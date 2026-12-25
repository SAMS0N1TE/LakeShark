/* What the ROUTINES service needs from the board. rt_board.c is the board;
   the bench has its own. */
#ifndef RT_PORT_H
#define RT_PORT_H

#include "rt_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

void     rt_port_lock(void);
void     rt_port_unlock(void);
rt_now_t rt_port_now(void);
bool     rt_port_card(void);                    /* the memory card is in and mounted */
/* Runs fn(ctx), which touches the card or the internal storage, on a stack
   that may. */
void     rt_port_files(bool card, void (*fn)(void *), void *ctx);
void     rt_port_start(void);                   /* the lock, the task and the hooks; once */
/* P25: asks for the profile and says how it went. 0 not yet, 1 in, -1 failed. */
int      rt_port_p25(const char *name, bool ask, char *why, size_t cap);
void     rt_port_sweep(int cats, bool on);      /* RT_CAT_ bits; -1, off: only what a rule started */
bool     rt_port_app(const char *id);           /* open an app, on the UI task */
void     rt_port_home(void);
/* Asks a user app for something it offered; false when it does not listen. */
bool rt_port_app_do(const char *app, const char *word);
void     rt_port_sound(bool ring, bool vibrate);
/* One line for the screen: why something isn't listening, "" when all is. */
void     rt_port_trouble(unsigned needs, char *out, size_t cap);
bool     rt_port_fix(double *lat, double *lon);
bool     rt_port_imperial(void);
bool     rt_port_h12(void);          /* the clock setting */

#ifdef __cplusplus
}
#endif
#endif
