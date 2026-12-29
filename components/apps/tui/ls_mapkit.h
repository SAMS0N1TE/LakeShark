/* What sits over MAP and is about the things on it: what is known of each,
   where it has been, how far two are apart, and the map as it was a while
   ago. A module (mapkit/); MAP works without it and then shows no cards. */
#ifndef LS_MAPKIT_H
#define LS_MAPKIT_H
#include "ls_tui.h"
#include "ls_map_overlay.h"

/* What a thing is, and with `id` which one. NODE: sub is LS_NODE_NET_*.
   PEER, MARK and LINE are MAP's own selections, `index` in its lists. */
enum { MK_NONE, MK_AIR, MK_PEER, MK_NODE, MK_HEARD, MK_SHIP, MK_APRS, MK_SONDE, MK_DRONE, MK_WX,
       MK_MARK, MK_LINE, MK_PLACE, MK_ME, MK_KINDS };
typedef struct { uint8_t kind, sub; uint16_t index; uint64_t id; double lat, lon; } mk_ref;

/* What MAP lends: its own frame, copied lists and ways to act. */
typedef struct {
    const void *(*air)(int slot);                       /* adsb_aircraft_t, or NULL */
    int  (*squawk)(int slot);
    int  (*air_max)(void);
    bool (*air_at)(int slot, double *lat, double *lon); /* where it is drawn now */
    const void *(*list)(int kind, int *n);              /* the frame's copy: ls_mesh_peer_t, ls_node_t, ls_extnode_t ... */
    bool (*here)(double *lat, double *lon, bool *live);
    bool (*dot)(double lat, double lon, int *dx, int *dy); /* true: on the map */
    /* The same, for hundreds: the middle and the dots a degree east and a
       degree's worth north. False when the map is too far out for it. */
    bool (*view)(double *lat, double *lon, float *kx, float *ky);
    void (*place)(int col, int row, double *lat, double *lon);
    ls_weather_label label;
    void (*say)(const char *text);
    void (*go)(double lat, double lon);
    void (*mark)(double lat, double lon, const char *name);
    void (*home)(double lat, double lon);
    void (*fit)(double south, double west, double north, double east);
} mk_host;
typedef struct { const char *label; char cmd; } mk_key;
typedef struct {
    void (*tick)(void);                                 /* the map's worker */
    void (*bind)(const mk_host *host);
    /* The frame, in this order. `above` is how much of the map's top is
       spoken for; the card and the strip answer where they will be. */
    void (*begin)(tui_surface *sf, tui_rect body, int foot, const mk_ref *sel, bool hide_card, tui_rect *card, tui_rect *strip);
    void (*canvas)(void);
    void (*text)(void);
    void (*finish)(void);
    bool (*past)(void);                                 /* the map shows an earlier moment */
    const char *(*title)(void);                         /* what the keys are about, or NULL */
    int  (*keys)(const mk_ref *sel, mk_key *out, int max);
    bool (*key)(char cmd, const mk_ref *sel);
    /* A tap on the map. True when it is taken: `sel` is then the selection,
       changed or not. `hit` is what the map found there, or a PLACE. */
    bool (*tap)(int col, int row, const mk_ref *hit, mk_ref *sel);
    bool (*where)(const mk_ref *ref, double *lat, double *lon);
    void (*seed)(int minutes);                          /* the simulator's made-up past, for the next tick */
    /* For apps: lap_map_things and lap_map_track, arguments already checked. */
    int  (*things)(void *out, int max, unsigned kinds);
    int  (*track)(int kind, uint64_t id, void *out, int max);
    bool (*crossing)(char *out,size_t cap);
    unsigned (*photo)(unsigned,int,double,double,double,int,int,const uint16_t *,uint16_t *,uint16_t,unsigned);
} ls_mapkit;
const ls_mapkit *ls_mapkit_bind(void);
extern const ls_mapkit *ls_mapkit_now;
static inline const ls_mapkit *ls_kit(void) { return __atomic_load_n(&ls_mapkit_now, __ATOMIC_ACQUIRE); }
#endif
