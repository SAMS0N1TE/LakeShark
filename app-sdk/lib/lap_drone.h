/* SPDX-License-Identifier: GPL-3.0-or-later */
/* WATCH classification for an app's observations. A Basic ID is a claim
   by the sender. A maker address alone identifies no particular aircraft. */
#ifndef LAP_DRONE_H
#define LAP_DRONE_H
#include <stdbool.h>

typedef enum {
    LAP_DRONE_ELRS900, LAP_DRONE_ELRS24, LAP_DRONE_HOPPER900, LAP_DRONE_WIDE24,
    LAP_DRONE_ANALOG58, LAP_DRONE_RID, LAP_DRONE_GEAR, LAP_DRONE_VIDEO24
} lap_drone_source_t;
typedef enum { LAP_DRONE_IDENTIFIED, LAP_DRONE_PROBABLE, LAP_DRONE_UNKNOWN } lap_drone_group_t;

/* link is true when the corresponding radio's link rule passed. */
static inline lap_drone_group_t lap_drone_group(lap_drone_source_t src, bool basic_id, bool link)
{
    if (src == LAP_DRONE_RID) return basic_id ? LAP_DRONE_IDENTIFIED : LAP_DRONE_UNKNOWN;
    if (src == LAP_DRONE_GEAR) return LAP_DRONE_PROBABLE;
    if (src == LAP_DRONE_WIDE24 || (unsigned)src > LAP_DRONE_VIDEO24) return LAP_DRONE_UNKNOWN;
    return link ? LAP_DRONE_PROBABLE : LAP_DRONE_UNKNOWN;
}

/* six_channels applies to ELRS900, cadence to LoRa, narrow to wide sweeps. */
static inline const char *lap_drone_reason(lap_drone_source_t src, lap_drone_group_t group,
                                           bool six_channels, bool cadence, bool narrow)
{
    switch (src) {
    case LAP_DRONE_RID: return group == LAP_DRONE_IDENTIFIED ? "says who it is, unproven" : "waiting for a Basic ID";
    case LAP_DRONE_GEAR: return "drone, controller or camera";
    case LAP_DRONE_WIDE24: return narrow ? "narrower than 20 MHz Wi-Fi" : "wide, off Wi-Fi centres";
    default: break;
    }
    if (group == LAP_DRONE_UNKNOWN) return src == LAP_DRONE_ELRS24 ? "LoRa or Wi-Fi, not clear yet" : "no matching link pattern";
    if (cadence) return "LoRa, hopping at an even pace";
    switch (src) {
    case LAP_DRONE_ELRS900: return six_channels ? "LoRa on 6+ channels in 3 s" : "LoRa on 3 to 5 channels in 3 s";
    case LAP_DRONE_ELRS24: return "LoRa at one steady speed";
    case LAP_DRONE_HOPPER900: return "bursts hopping at an even pace";
    case LAP_DRONE_ANALOG58: return "line rate of a video picture";
    case LAP_DRONE_VIDEO24: return "15 kHz OFDM, as video links use";
    default: return "no matching link pattern";
    }
}
#endif
