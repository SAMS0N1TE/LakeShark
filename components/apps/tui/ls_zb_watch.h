/* What a listener learns about the 802.15.4 networks round it from the frames
   it hears: the networks, their devices and what each does there, who talks to
   whom, how much air they use, and what is in one frame. Nothing here joins a
   network, sends, or opens an encrypted payload. Fed one frame at a time from
   any receiver; no screen, radio or card. Tests: bench/tests/test_zb_watch.c.

   Roles are what the frames show: address 0000 is the coordinator; a device
   that passes on another's packet is a router, and so is one asked for data;
   one that asks its parent for data sleeps between asks, so it is an end
   device; the rest are unknown.

   A network is a number on a channel: two homes can use the same number. A
   device is one entry however it is addressed, once a frame gave both its
   addresses. */
#ifndef LS_ZB_WATCH_H
#define LS_ZB_WATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ls_ieee802154.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_ZB_CH_LO 11
#define LS_ZB_CH_HI 26
#define LS_ZB_CHANS 16
#define LS_ZB_NETS 16
#define LS_ZB_DEVS 24
#define LS_ZB_LINKS 32
#define LS_ZB_FRAMES 96
#define LS_ZB_SIG 32
#define LS_ZB_GP 8
#define LS_ZB_NO_DBM 0        /* a level the receiver could not tell */

typedef enum { LS_ZB_BEACON, LS_ZB_DATA, LS_ZB_ACK, LS_ZB_CMD, LS_ZB_BAD, LS_ZB_KINDS } ls_zb_kind_t;
typedef enum { LS_ZB_UNKNOWN, LS_ZB_COORDINATOR, LS_ZB_ROUTER, LS_ZB_END } ls_zb_role_t;
const char *ls_zb_role_name(ls_zb_role_t r);

typedef struct {
    uint64_t addr;              /* short (under 0x10000) or extended */
    uint64_t ext;               /* a short one's extended address, once a packet gave it; 0 before */
    ls_zb_role_t role;
    uint32_t frames, bytes, last_ms;
    int8_t dbm, best_dbm;       /* of what it sent itself, not what was passed on */
    bool heard;                 /* false: only named by others so far */
    int8_t sig[LS_ZB_SIG];      /* its last levels, a ring */
    uint8_t nsig;
    /* Its frame counter goes in the clear and steps for every packet it sends,
       heard or not. Kept: the last, where the rate starts, and where hearing
       it without a pause started. */
    bool counted;
    uint32_t ctr, ctr_ms, ctr0, ctr0_ms, run0, run;
} ls_zb_dev_t;

typedef struct { uint8_t a, b; uint32_t frames, last_ms; bool to_all; } ls_zb_link_t;   /* a to b, places in dev[] */

typedef struct {
    uint16_t pan;
    uint8_t ch;
    bool zigbee;                /* a Zigbee network header read in it */
    uint8_t stack;              /* LS_154_ZIGBEE, _THREAD or _6LOWPAN once a frame proved it, else 0 */
    bool sealed, open_seen;     /* encrypted frames, and data that was not */
    bool joinable, beacon;      /* its last beacon let devices join */
    uint8_t profile;            /* the beacon's stack profile, 2 is Zigbee PRO */
    uint64_t ext_pan;           /* 0 until a Zigbee or Thread beacon named it */
    char name[17];              /* a Thread network's */
    uint32_t frames, bytes, last_ms, first_ms, air_us;
    uint32_t kind[LS_ZB_KINDS];
    int8_t best_dbm;
    int ndev, nlink;
    uint32_t more_devs;         /* that found no room */
    ls_zb_dev_t dev[LS_ZB_DEVS];
    ls_zb_link_t link[LS_ZB_LINKS];
} ls_zb_net_t;

typedef struct {
    uint32_t ms;
    uint8_t ch, len;
    int8_t dbm;
    bool ok, parsed;
    uint16_t pan;               /* 0xffff with none */
    ls_154_header_t h;
    uint8_t psdu[127];
} ls_zb_frame_t;

typedef struct {
    uint32_t frames, bad, last_ms, air_us, listened_ms;
    int8_t best_dbm;
} ls_zb_chan_t;

/* A Green Power switch or sensor: it sends to everyone and is in no network. */
typedef struct { uint32_t id, frames, last_ms; int8_t best_dbm; uint8_t ch; } ls_zb_gp_t;

typedef struct {
    uint32_t total, bad, serial;
    ls_zb_chan_t chan[LS_ZB_CHANS];
    int nnet;
    ls_zb_net_t net[LS_ZB_NETS];
    int ngp;
    ls_zb_gp_t gp[LS_ZB_GP];
    int nframe, head;
    ls_zb_frame_t frame[LS_ZB_FRAMES];
} ls_zb_watch_t;

void ls_zb_reset(ls_zb_watch_t *w);
/* One frame as received: its bytes with the two of the checksum. dbm is
   LS_ZB_NO_DBM when the receiver could not tell the level. */
void ls_zb_feed(ls_zb_watch_t *w, uint32_t ms, uint8_t ch, int dbm, bool fcs_ok, const uint8_t *psdu, size_t len);
/* The receiver was on `ch` for this long, whatever it heard. */
void ls_zb_listened(ls_zb_watch_t *w, uint8_t ch, uint32_t ms);
/* The receiver left the channel: what was not heard meanwhile says nothing. */
void ls_zb_paused(ls_zb_watch_t *w);
/* k frames back, 0 the newest; NULL past what is kept. */
const ls_zb_frame_t *ls_zb_back(const ls_zb_watch_t *w, int k);
int ls_zb_net_find(const ls_zb_watch_t *w, uint16_t pan, uint8_t ch);
/* By a short address or a long one; -1 none. */
int ls_zb_dev_find(const ls_zb_net_t *n, uint64_t addr);
const char *ls_zb_stack_name(const ls_zb_net_t *n);
/* From its frame counter: packets it sends a minute, and the percent of them
   heard since the receiver last changed channel. -1 not known yet. */
int ls_zb_per_min(const ls_zb_dev_t *d);
int ls_zb_heard(const ls_zb_dev_t *d);

/* On air, preamble to checksum: 32 us a byte at 250 kbit/s. */
uint32_t ls_zb_air_us(size_t psdu_len);
/* Percent of the time listened that frames filled; -1 when never listened. */
float ls_zb_busy(const ls_zb_chan_t *c);
/* The Wi-Fi channel (1, 6 or 11) lying over an 802.15.4 one, 0 for none. */
int ls_zb_wifi_over(int ch);

/* One frame in words, a line at a time: "Type", "data, asks for an answer".
   Answers the lines written. */
typedef struct { char name[12]; char value[44]; } ls_zb_field_t;
int ls_zb_explain(const ls_zb_frame_t *f, ls_zb_field_t *out, int max);
/* The same in one line for a list: "0000 > 4A1C  data, encrypted". */
void ls_zb_line(const ls_zb_frame_t *f, char *out, size_t n);
void ls_zb_addr(uint64_t addr, uint8_t len, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
