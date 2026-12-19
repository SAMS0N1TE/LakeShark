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

bool dmr_app_voice(void);
void dmr_app_set_voice(bool on);

/* The filter the slot choice is made with. The UI owns what is in it; the
 * audio path only reads it. */
dmr_listen_t *dmr_app_filter(void);

/* Choose the slot and keep the sink bound. Called from the receive loop
 * after the samples have gone to dmr_watch_samples(); it only does real
 * work a few times a second, so the loop can call it as often as it likes. */
void dmr_app_tick(void);

/* The slot being synthesised, or 0. */
unsigned dmr_app_slot(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_DMR_APP_H */
