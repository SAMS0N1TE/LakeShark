/* What the board's services say, turned into the engine's events. Each takes
   the service's own data and gives an event or refuses it: no radio, no
   clock and no allocation here, so the bench feeds them real adverts, scan
   rows and decodes. */
#ifndef RT_FEED_H
#define RT_FEED_H

#include "apps/fm/aprs.h"
#include "apps/fm/same.h"
#include "core/ls_decoded.h"
#include "rt_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The devices heard lately: their names (many adverts leave it out), what
   they were taken for, and when each was last passed on. */
#define RT_DEVS 96
typedef struct {
    uint8_t  mac[6];                /* most significant octet first */
    uint8_t  src, cats, hits;       /* src: RT_EV_BLE or RT_EV_WIFI + 1; 0 free */
    int8_t   rssi;
    char     name[33];
    int64_t  ms, logged_ms;
} rt_dev_t;
/* The mesh nodes heard, for the time each was silent. */
#define RT_MESH 32
typedef struct { uint32_t id, heard; char name[24]; int64_t ms; } rt_node_t;
/* What user apps say they can report and do. */
#define RT_OFFERS 24
typedef struct { char word[48], label[32]; bool act; } rt_offer_t;
typedef struct {
    rt_dev_t   dev[RT_DEVS];
    rt_node_t  node[RT_MESH];
    int64_t    mesh_ms;             /* the first look at the mesh; 0 not yet */
    char       alert[SAME_HEADER_MAX];
    bool       alert_seen;
    char       station[12];         /* whose air pressure is followed */
    int64_t    station_us;
    rt_offer_t offer[RT_OFFERS];
    uint8_t    offers;
} rt_feed_t;

/* A Bluetooth advert as the radio gave it (address least significant octet
   first). False when this device was passed on less than 2 s ago and the
   advert says nothing new. */
bool rt_feed_advert(rt_feed_t *f, int64_t ms, const uint8_t addr[6], uint8_t type, int rssi,
                    const uint8_t *data, size_t len, rt_event_t *ev);
/* One network of a scan. */
bool rt_feed_ap(rt_feed_t *f, int64_t ms, const uint8_t bssid[6], const char *ssid, int rssi, rt_event_t *ev);
/* A decode off the shared timeline: P25 calls, pages, mesh messages. */
bool rt_feed_decoded(const ls_decoded_t *d, rt_event_t *ev);
/* A node of the mesh's list: `heard` is the time the mesh gives for it, in
   whatever clock, only watched for change. True when it was heard since the
   last look, with how long it was silent (since the first look at most). */
bool rt_feed_node(rt_feed_t *f, int64_t ms, uint32_t id, const char *name, uint32_t heard, rt_event_t *ev);
/* The newest weather radio alert, NULL when there is none. True once each,
   for a real one that suits the user's own FM settings. */
bool rt_feed_alert(rt_feed_t *f, const same_alert_t *a, const same_options_t *o, rt_event_t *ev);
/* Air pressure out of the weather stations heard: one station is followed as
   long as it is heard, else the nearest one. */
bool rt_feed_press(rt_feed_t *f, const aprs_packet_t *p, int n, bool fix, double lat, double lon, int64_t now_us, rt_event_t *ev);
/* A user app's message (app-sdk/lib/lap_rules.h). True with an event to pass
   on; an offer is only kept. */
bool rt_feed_said(rt_feed_t *f, const char *app, uint32_t type, const char *data, size_t len, rt_event_t *ev);
/* What a sighting is, as RT_CAT_ bits, from the shared signature table. */
uint8_t rt_feed_cats(bool wifi, const uint8_t mac[6], uint8_t type, const char *name, const uint8_t *ad, size_t len);
/* Whether the day's log needs this sighting: the first two, then one every
   20 s, which is enough for the dry run to fire where the day did. */
bool rt_feed_log(rt_feed_t *f, const rt_event_t *ev, int64_t ms);
/* The nearest devices of one kind for the editor, strongest first. */
int rt_feed_near(const rt_feed_t *f, int64_t ms, uint8_t kind, const rt_dev_t **out, int cap);

#ifdef __cplusplus
}
#endif
#endif
