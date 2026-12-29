#ifndef LS_ADSB_APP_H
#define LS_ADSB_APP_H

#include "adsb_source.h"
#include "uat_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

int adsb_app_register(void);
void adsb_uat_stats(uat_stats_t *out);
bool adsb_uat_start(void);
void adsb_uat_stop(void);
void adsb_uat_use_picker(void);
void uat_console_register(void);
void adsb_request_gain(int gain_tenths_db);
int adsb_requested_gain(void);
int adsb_lr_applied_gain(void);

/* The mini map's FOLLOW mode as the screen numbers it (ls_follow.h), or -1
   when none has been chosen. A RAM read: it is loaded from NVS with the gain,
   at registration, and a change is saved as the gain is. */
int adsb_map_follow(void);
void adsb_set_map_follow(int mode);

/* Which receiver is feeding the decoder now: an IQ receiver, the LoRa
   socket's chip, or none. The name is for the status line. */
adsb_source_t adsb_active_source(void);
const char *adsb_active_source_name(void);
const char *adsb_receiver_status(void);

/* Plays an air log (air_tape.h) instead of the radio: the radio is given back,
   the table starts empty and adsb_state_replay() is true until adsb_replay_stop,
   also after the log's end. For a screen's task. */
bool adsb_replay_start(const char *path);
void adsb_replay_stop(void);
bool adsb_replay_wanted(void);

#ifdef __cplusplus
}
#endif

#endif
