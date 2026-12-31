/* The guard of one network, your own: its access points, the devices on it,
   when each was there, and what is new about it. Pure: frames in, events out. */
#ifndef GUARD_H
#define GUARD_H
#include "lap_dot11.h"
#include "lap_lanes.h"

#define G_APS 8
#define G_DEVS 40
#define G_LEARN_S 600           /* listened seconds in which what is there counts as yours */
#define G_GONE_MS 120000u       /* an access point this long unheard is gone */

typedef struct {
    uint8_t mac[6];
    uint8_t known, sec, channel;
    bool here;                  /* heard since the app opened */
    bool gone_said;
    int8_t rssi;                /* 0: never heard sending itself */
    uint32_t frames, last_ms;
    uint32_t first_ms;          /* 0 not heard since the app opened */
    lap_lane_t lane;
    uint32_t lev_at;            /* the loudest in each 10 s of the lane; 0 none */
    int8_t lev[LAP_LANE_SLOTS];
} guard_row_t;

/* dBm `ago` ten-second steps back, 0 where nothing of it was heard. */
int guard_level(const guard_row_t *r, uint32_t now, int ago);

typedef struct {
    char ssid[33];              /* "" no network chosen */
    int learn_s;                /* seconds of listening left in which it learns */
    guard_row_t ap[G_APS], dev[G_DEVS];
    int naps, ndevs;
    uint32_t over;              /* devices that found no room */
    uint32_t kicks, kick_ms;    /* deauthentication and disassociation frames at this network */
    lap_lane_t kick_lane;
} guard_t;

enum { G_NONE, G_NEW_AP, G_NEW_DEV, G_GONE, G_BACK };

/* What is kept between runs. */
#define GUARD_MAGIC 0x32445747u
typedef struct {
    uint32_t magic;
    char ssid[33];
    uint8_t naps, ndevs, pad;
    int16_t learn_s;
    uint8_t ap[G_APS][8], dev[G_DEVS][8];       /* address, protection, known */
} guard_save_t;

void guard_set(guard_t *g, const char *ssid);   /* another network: everything anew */
/* One frame, already read. Returns G_NEW_AP or G_NEW_DEV once for each that is
   not yours, with *who the row. */
int guard_frame(guard_t *g, const lap_dot11_t *f, int8_t rssi, uint8_t channel, uint32_t now, const guard_row_t **who);
/* Once a second while listening. Returns G_GONE or G_BACK for an access point. */
int guard_second(guard_t *g, uint32_t now, const guard_row_t **who);
void guard_accept(guard_t *g, guard_row_t *r);  /* this one is yours; NULL: all of them */
void guard_forget(guard_t *g, guard_row_t *r);
int guard_strangers(const guard_t *g);          /* rows that are not yours and were heard this time */
void guard_pack(const guard_t *g, guard_save_t *s);
bool guard_unpack(guard_t *g, const guard_save_t *s, size_t len);
#endif
