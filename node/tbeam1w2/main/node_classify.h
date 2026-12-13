/* GPL-3.0-or-later. Receive-only signatures from LakeShark P4 SWEEP,
 * WARDRIVE and PARTY. Addresses are in display order. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { NC_OTHER, NC_FLOCK, NC_POLICE, NC_TRACKER, NC_DRONE, NC_SKIMMER, NC_VEHICLE,
       NC_CAMERA, NC_SENSOR, NC_HACKTOOL, NC_WEARABLE };
enum { NC_UNKNOWN, NC_NEAR, NC_SEPARATED };
enum { NC_FINDMY = 1, NC_TILE, NC_SMARTTAG, NC_CHIPOLO, NC_FINDHUB, NC_APPLE,
       NC_MSFT, NC_SAMSUNG, NC_GOOGLE, NC_FASTPAIR, NC_BEACON, NC_GENERIC_SENSOR,
       NC_HID, NC_AUDIO, NC_DULT, NC_RID };

typedef struct { uint8_t id, owner; bool hint; } nc_match_t;

nc_match_t nc_ble(const uint8_t mac[6], bool random, const uint8_t *ad, size_t len,
                  char *name, size_t cap);
nc_match_t nc_wifi(const uint8_t mac[6], const char *ssid);
const char *nc_label(uint8_t id);
const char *nc_token(uint8_t id);
unsigned nc_category(uint8_t id);
bool nc_upgrade(uint8_t previous, bool previous_hint, nc_match_t next);
