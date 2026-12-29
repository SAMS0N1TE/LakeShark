/* Remote ID over Wi-Fi, for DRONES and MAP. Off until it is asked for: it takes the Wi-Fi radio to channel 6, and the
 * board joins no network meanwhile. On a network it stays on that one's channel. Receive only. */
#ifndef LS_RID_WIFI_H
#define LS_RID_WIFI_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "ls_drone_watch.h"
typedef enum { LS_RID_WIFI_OFF, LS_RID_WIFI_ON, LS_RID_WIFI_HOME,       /* HOME: on the board's own network's channel */
               LS_RID_WIFI_OLD_C6, LS_RID_WIFI_BUSY, LS_RID_WIFI_NONE } ls_rid_wifi_t;
bool ls_rid_wifi_wanted(void);
void ls_rid_wifi_want(bool on);
typedef void (*ls_rid_gear_fn)(const uint8_t *, size_t, int, int64_t);
void ls_rid_wifi_step(int64_t now, ls_rid_gear_fn check);
void ls_rid_wifi_check_gear(const uint8_t *, size_t, int, int64_t);
ls_rid_wifi_t ls_rid_wifi_state(int *channel);
/* Networks and devices whose address a drone maker owns, by the signature table SWEEP and WARDRIVE use, while the Wi-Fi is
 * on: a drone, its controller, or a camera of the same maker. Drawn like the watch's own entries, with a source that is none
 * of its. */
#define LS_RID_GEAR 6
#define LS_DW_GEAR LS_DW_SOURCES
int ls_rid_wifi_gear(ls_drone_watch_entry_t *out, int cap, int64_t now);
#endif
