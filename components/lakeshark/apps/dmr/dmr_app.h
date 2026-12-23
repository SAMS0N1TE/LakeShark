/* DMR voice on the speaker: what turns decoded frames into sound.
 *
 * dmr_watch.c does the decoding and hands frames to whatever sink is
 * bound. This is that sink, plus the one policy decision above it - which
 * of the two slots to listen to - which dmr_listen.h already answers from
 * the call state and the user's filters.
 */
#ifndef LS_DMR_APP_H
#define LS_DMR_APP_H

#include <stdbool.h>

#include "dmr_listen.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The voice switch. Set from any task; the receive task carries it out on
 * its next dmr_app_tick(). Off at boot; the P25 app then sets it as it was
 * last left (settings_get_dmr_voice). */
bool dmr_app_voice(void);
void dmr_app_set_voice(bool on);

/* The filter the slot choice is made with, copied in. The UI owns what is
 * in it; the receive task takes its own copy each time it chooses. */
void dmr_app_set_filter(const dmr_listen_t *filter);

/* Choose the slot and keep the sink bound. Called from the receive loop
 * on every pass, fed or not: it only does real work a few times a second,
 * and a pass with no DMR samples is what ages a call out and closes its
 * recording. Only ever from the receive task. */
void dmr_app_tick(void);

/* The receive task is ending: stop synthesising and close any recording.
 * From the receive task, as its last word on DMR. */
void dmr_app_stop(void);

/* The slot being synthesised, or 0. */
unsigned dmr_app_slot(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_DMR_APP_H */
