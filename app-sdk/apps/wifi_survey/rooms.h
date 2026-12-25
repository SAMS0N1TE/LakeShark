/* How well one Wi-Fi network reaches each room. Stand in a room, measure for
   a few seconds, and every access point of that network has its level there.
   Measured again, a room keeps the last result beside the new one, so moving
   an access point shows as so many dB in each room. No drawing, no radio:
   tested in bench/tests/test_wifi_rooms.c. */
#ifndef ROOMS_H
#define ROOMS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ROOMS_N 12
#define ROOMS_AP 8                  /* access points of the network, lettered A to H */
#define ROOMS_NAME 14
#define ROOMS_MS 12000u             /* how long one measurement listens */
#define ROOMS_NONE (-128)

typedef struct { uint8_t mac[6], channel, has_mac; } rooms_ap_t;
typedef struct {
    char name[ROOMS_NAME];
    int8_t dbm[ROOMS_AP], before[ROOMS_AP];     /* ROOMS_NONE: not heard */
    uint8_t spread[ROOMS_AP], was_spread[ROOMS_AP];     /* dB the readings of each scattered by */
    uint8_t measured;               /* 0 never, 1 once, 2 there is a before */
} rooms_room_t;
typedef struct {
    char ssid[33];
    int32_t naps, nrooms;
    rooms_ap_t ap[ROOMS_AP];
    rooms_room_t room[ROOMS_N];
} rooms_kept_t;
typedef struct {
    rooms_kept_t k;
    int at;                         /* the room being measured, -1 none */
    uint32_t t0;
    int32_t sum[ROOMS_AP], sq[ROOMS_AP];
    uint16_t n[ROOMS_AP];
} rooms_t;

void rooms_clear(rooms_t *r, const char *ssid);
/* Which letter an access point has, -1 none. mac NULL: a scan result, which
   knows only the channel; it counts only where one alone can be meant. */
int rooms_ap(rooms_t *r, const uint8_t *mac, uint8_t channel, bool add);
int rooms_add(rooms_t *r, const char *name);            /* a new room, -1 when full */
bool rooms_remove(rooms_t *r, int room);
void rooms_begin(rooms_t *r, int room, uint32_t now);
void rooms_sample(rooms_t *r, int ap, int rssi);
void rooms_stop(rooms_t *r);                            /* drop it: the room stays as it was */
/* True once when the time is up and the room has its new levels. heard: the
   radio took in anything at all, whoever it was from. */
bool rooms_tick(rooms_t *r, uint32_t now, bool heard);
int rooms_level(const rooms_t *r, int ap);              /* of the running measurement */

int rooms_best(const int8_t dbm[ROOMS_AP]);             /* the strongest one's letter, -1 */
/* dB better (+) or worse (-) than the time before, ROOMS_NONE when there is no telling. */
int rooms_change(const rooms_room_t *m);
/* That change is no larger than what the readings scattered by both times. */
bool rooms_same(const rooms_room_t *m);
int rooms_worst(const rooms_t *r);                      /* the room with the weakest best, -1 */
int rooms_served(const rooms_t *r, int ap);             /* rooms where this one is the strongest */
bool rooms_unpack(rooms_t *r, const rooms_kept_t *k, size_t n);
#endif
