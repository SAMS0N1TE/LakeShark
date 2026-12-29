/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the DRONES page adds to the watch's list while it is open: wide 2.4 GHz signals of a shape Wi-Fi cannot have
 * (app-sdk/lib/lap_wide.h), from the sweeps the watch has kept. They are no alert and no drone by themselves. */
#ifndef LS_DRONE_WIDE_H
#define LS_DRONE_WIDE_H
#include "ls_drone_watch.h"
#define LS_DRONE_WIDES 4
/* The entries of the last minute. link_hits holds the LAP_WIDE_ kind. Call it at every drawing: it looks at each round
 * of sweeps once. */
int ls_drone_wide(ls_drone_watch_entry_t *out, int cap, int64_t now);
/* A new level of an entry the page keeps itself: strength, peak, a history of one a second and whether it comes closer. */
void ls_drone_level(ls_drone_watch_entry_t *e, float dbm, int64_t now);
#endif
