/* METERS in Europe: Wireless M-Bus meters (EN 13757-4 modes S, T and C) heard
   on 868 MHz, each with its maker, type, security and signal.

   Both LoRa chips receive a fixed number of bytes, so the first frame of a
   session is read short, for its length field alone; the session then opens
   again at that size and counts whole frames whose every checksum holds.

   Only the link header is ever read. The complete address stays in RAM to
   tell meters apart, and a screen shows its last three digits; nothing here
   is written to the card.

   ls_wmbus.c is the store: pure, no clock, no lock, no radio.
   experiments/exp_wmbus.c is the receiver that fills the board's one. */

#ifndef LS_WMBUS_H
#define LS_WMBUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../../app-sdk/lib/lap_meter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LSW_MAX  64
#define LSW_HIST 12
#define LSW_NO_RSSI INT16_MIN

typedef struct {
    lap_meter_address_t address;
    lap_meter_metadata_t meta;
    int64_t last_s;                  /* the caller's clock */
    uint32_t frames;
    int16_t rssi;                    /* tenths of a dBm, or LSW_NO_RSSI */
    int16_t hist[LSW_HIST];          /* oldest first */
    uint8_t samples;
} lsw_meter_t;

typedef struct {
    uint8_t profile;                 /* lap_meter_profile_t */
    uint8_t bytes;                   /* the frame size listened for, 0 looking for one */
    bool too_long;                   /* a frame longer than the radio's buffer */
    uint32_t good, rejected;
    uint32_t seq;                    /* changes with every change */
    uint32_t session;                /* changes when the receiver has to open again */
    int count;
    lsw_meter_t m[LSW_MAX];          /* most recently heard first */
} lsw_store_t;

/* What one capture says. */
typedef enum { LSW_NOTHING, LSW_SIZE, LSW_TOO_LONG, LSW_FRAME, LSW_REJECTED } lsw_kind_t;
typedef struct {
    lsw_kind_t kind;
    uint8_t bytes;
    lap_meter_metadata_t meta;
    lap_meter_address_t address;
} lsw_event_t;

/* Empty, on `profile`, looking for a frame size. */
void lsw_reset(lsw_store_t *s, int profile);
/* Look for a frame size again; the meters stay. */
void lsw_find_size(lsw_store_t *s);
/* Read a capture of `n` bytes taken with this profile and size (0 the short
   one). Touches no store, so it runs outside the lock. */
void lsw_read(int profile, unsigned bytes, const uint8_t *data, size_t n, lsw_event_t *out);
/* File what lsw_read found. A full list drops the meter not heard longest. */
void lsw_file(lsw_store_t *s, const lsw_event_t *ev, int16_t rssi, int64_t now_s);

/* "S", "T", "C A", "C B"; and its frequency. */
const char *lsw_profile_name(int profile);
uint32_t lsw_profile_hz(int profile);

/* ------------------------------------- the board's receiver (exp_wmbus.c) -- */

struct ls_experiment;
extern const struct ls_experiment exp_wmbus;

typedef struct {
    uint8_t profile, bytes;
    bool open, too_long;             /* the radio is listening now */
    uint32_t good, rejected;
    int count;
    int16_t noise;                   /* the channel, while no meter is heard */
    int64_t noise_us;                /* when it was read, 0 never */
    uint32_t listened_s;
} exp_wmbus_live_t;

void exp_wmbus_live(exp_wmbus_live_t *out);
/* Copy the store when it has changed since `*seq`; true when it did. */
bool exp_wmbus_snapshot(lsw_store_t *out, uint32_t *seq);
/* Another mode starts an empty list. */
void exp_wmbus_set_profile(int profile);
void exp_wmbus_find_size(void);
void exp_wmbus_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_WMBUS_H */
