/* Once a second, on the map's worker: what the receivers have, into the log. */
#include "mk.h"
#include "esp_timer.h"
#include "ls_gps.h"
#include "ls_nodes.h"
#include "ls_mesh.h"
#include "../ls_extnodes.h"
#include "../ls_rid.h"
#include "../experiments/rs41_store.h"
#include "apps/adsb/adsb_state.h"
#include "apps/fm/ais_store.h"
#include "apps/fm/aprs_store.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

mk_log *mk_book;
static atomic_flag held = ATOMIC_FLAG_INIT;
bool mk_hold(void) { return !atomic_flag_test_and_set(&held); }
void mk_drop(void) { atomic_flag_clear(&held); }
uint32_t mk_now(void) { return MK_EPOCH + (uint32_t)(esp_timer_get_time() / 1000000); }

static uint32_t hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}
static uint32_t sec(int64_t us) { return us > 0 ? MK_EPOCH + (uint32_t)(us / 1000000) : 0; }
static int feet(int ft) { return (int)lround(ft * 0.3048); }

static bool room(void)
{
    if (mk_book) return true;
    static uint32_t again;
    if (mk_now() < again) return false;
    again = mk_now() + 30;
#ifdef ESP_PLATFORM
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 3u * 1024 * 1024) return false;
    mk_book = heap_caps_calloc(1, sizeof(mk_log), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    mk_book = calloc(1, sizeof(mk_log));
#endif
    return mk_book != NULL;
}

/* The simulator's: a past for what the seeds put on the map, made up and
   only there. The strip and the cards say SIMULATED while it is in use. */
static int wanted;
void mk_seed(int minutes) { wanted = minutes; }
#ifndef ESP_PLATFORM
bool mk_made_up;
static void seed_step(void)
{
    /* MAP says who is on it. An app that draws no map has no MAP to ask: after
       three seconds the receivers' own lists do. */
    static int waited;
    if (!wanted || (!mk_h && ++waited < 3)) return;
    const mk_host *host = mk_h;
    const int air = host ? host->air_max() : ADSB_MAX_TRACKED;
    if (!air || !mk_hold()) return;
    const uint32_t now = mk_now(), span = (uint32_t)wanted * 60;
    wanted = 0;
    mk_made_up = true;
    memset(mk_book, 0, sizeof *mk_book);
    static ais_vessel_t ship[AIS_VESSELS]; /* mod-lint: ok the simulator only, no board has this */
    int nodes = 0;
    static ls_node_t own[64]; /* mod-lint: ok the simulator only, no board has this */
    const ls_node_t *node = host ? host->list(MK_NODE, &nodes) : own;
    if (!host) nodes = ls_nodes_copy(own, 64, LS_NODE_F_POS);
    const int ships = ais_store_snapshot(ship, AIS_VESSELS, esp_timer_get_time());
    for (uint32_t back = span; back > 3; back -= 3) {
        const uint32_t t = now - back;
        for (int i = 0; i < air; i++) {
            const adsb_aircraft_t *a = host ? host->air(i) : adsb_state_get(i);
            const uint32_t life = 300 + (uint32_t)(i * 977 % 2400);
            if (!a || !a->active || !a->pos_valid || back > life) continue;
            /* Backwards along its heading, with a turn some way back. */
            const double v = a->velocity * .5144, b1 = back < 240 ? back : 240, b2 = back - b1;
            const double h = a->heading * M_PI / 180, h2 = h + (i % 5 - 2) * .35;
            const double north = -(cos(h) * b1 + cos(h2) * b2) * v, east = -(sin(h) * b1 + sin(h2) * b2) * v;
            double up = a->altitude * .3048 - (a->vert_rate ? a->vert_rate : (i % 3 - 1) * 600) * .00508 * (back < 900 ? back : 900);
            if (up < 150) up = 150;
            if (up > 12000) up = 12000;
            mk_log_put(mk_book, MK_AIR, 0, adsb_state_key(a), a->callsign, t, a->lat + north / 111195,
                       a->lon + east / 111195 / cos(a->lat * M_PI / 180), (int)up, MK_NO);
        }
        for (int i = 0; i < ships; i++) if (ship[i].position) {
            const double v = ship[i].sog < 1023 ? ship[i].sog * .05144 : 0, h = ship[i].cog * M_PI / 1800;
            mk_log_put(mk_book, MK_SHIP, 0, ship[i].mmsi, ship[i].name, t, ship[i].lat - cos(h) * v * back / 111195,
                       ship[i].lon - sin(h) * v * back / 111195 / cos(ship[i].lat * M_PI / 180),
                       (int)(ship[i].sog * (1 + .1 * sin(back * .004 + i))), MK_NO);
        }
        for (int i = 0; i < nodes; i++) {
            const ls_node_t *p = &node[i];
            if ((back / 3 + i * 7) % (60 + i % 5 * 40)) continue;
            const int base = p->rssi_tenths == LS_NODE_SIG_UNKNOWN ? -900 : p->rssi_tenths;
            mk_log_put(mk_book, MK_NODE, p->net, p->id, p->name, t, p->lat_e7 * 1e-7, p->lon_e7 * 1e-7, MK_NO,
                       base + (int)(60 * sin(back * .0013 + i) + 25 * sin(back * .009)));
        }
    }
    mk_drop();
}
#else
static void seed_step(void) { }
#endif

void mk_feed(void)
{
    static uint32_t did;
    static uint32_t seq;
    static EXT_RAM_BSS_ATTR union {
        ls_node_t node[16];
        ais_vessel_t ship[AIS_VESSELS];
        aprs_packet_t aprs[8];
        rs41_sonde_t sonde;
        ls_rid_drone_t drone[LS_RID_MAX];
        ls_gps_state_t gps;
        ls_extnode_t heard[LS_EXTNODES_MAX];
        ls_mesh_peer_t peer[LS_MESH_MAX_PEERS];
    } u;
    const uint32_t now = mk_now();
    if (now == did || !room()) return;
    did = now;
    seed_step();
    const int64_t us = esp_timer_get_time();
    if (!mk_hold()) return;
    for (int i = 0; i < ADSB_MAX_TRACKED && !adsb_state_replay(); i++) {
        const adsb_aircraft_t *a = adsb_state_get(i);
        if (!a || !a->active || !a->pos_valid || a->pos_ts_us <= 0) continue;
        mk_log_put(mk_book, MK_AIR, 0, adsb_state_key(a), a->callsign, sec(a->pos_ts_us), a->lat, a->lon,
                   a->altitude_valid || a->altitude ? feet(a->altitude) : MK_NO, MK_NO);
    }
    mk_drop();
    for (int turn = 0; turn < 4; turn++) {
        const int n = ls_nodes_since(seq, u.node, 16, &seq);
        if (n > 0 && mk_hold()) {
            for (int i = 0; i < n; i++) {
                const ls_node_t *p = &u.node[i];
                if ((p->flags & LS_NODE_F_POS) && p->src != LS_NODE_SRC_LOAD)
                    mk_log_put(mk_book, MK_NODE, p->net, p->id, p->name[0] ? p->name : p->short_name, sec(p->heard_us),
                               p->lat_e7 * 1e-7, p->lon_e7 * 1e-7, p->flags & LS_NODE_F_ALT ? p->alt_m : MK_NO, p->rssi_tenths);
            }
            mk_drop();
        }
        if (n < 16) break;
    }
    static uint32_t told[LS_MESH_MAX_PEERS];
    const int peers = ls_mesh_peers_snapshot(u.peer, LS_MESH_MAX_PEERS);
    if (peers > 0 && mk_hold()) {
        const uint32_t clock = ls_mesh_now();
        for (int i = 0; i < peers; i++) {
            const ls_mesh_peer_t *p = &u.peer[i];
            if (!p->has_loc || !p->last_heard || p->last_heard > clock || clock - p->last_heard > now || told[i] == p->last_heard) continue;
            told[i] = p->last_heard;
            mk_log_put(mk_book, MK_NODE, LS_NODE_NET_MESHCORE, ls_node_id_from_hex(p->id), p->name, now - (clock - p->last_heard),
                       p->lat_e6 * 1e-6, p->lon_e6 * 1e-6, MK_NO, (int)lroundf(p->rssi * 10));
        }
        mk_drop();
    }
    int n = ais_store_snapshot(u.ship, AIS_VESSELS, us);
    if (n > 0 && mk_hold()) {
        for (int i = 0; i < n; i++) {
            const ais_vessel_t *p = &u.ship[i];
            if (p->position) mk_log_put(mk_book, MK_SHIP, 0, p->mmsi, p->name, sec(p->position_us), p->lat, p->lon, p->sog < 1023 ? p->sog : MK_NO, MK_NO);
        }
        mk_drop();
    }
    static EXT_RAM_BSS_ATTR aprs_packet_t packet;
    for (int i = 0; i < APRS_STATIONS && aprs_store_get(i, us, &packet); i++) {
        if (!packet.position || !mk_hold()) continue;
        mk_log_put(mk_book, MK_APRS, 0, hash(packet.call), packet.call, sec(packet.position_us), packet.lat, packet.lon,
                   packet.temperature_valid ? packet.temperature_f * 10 : MK_NO, MK_NO);
        mk_drop();
    }
    for (int i = 0; i < RS41_SONDES; i++) {
        if (!rs41_store_copy(i, &u.sonde, us) || !u.sonde.fix_us || !mk_hold()) continue;
        mk_log_put(mk_book, MK_SONDE, 0, hash(u.sonde.report.serial), u.sonde.report.serial, sec(u.sonde.fix_us),
                   u.sonde.report.lat, u.sonde.report.lon, (int)u.sonde.report.alt, MK_NO);
        mk_drop();
    }
    n = (int)ls_rid_snapshot(u.drone, LS_RID_MAX, us);
    if (n > 0 && mk_hold()) {
        for (int i = 0; i < n; i++) {
            const ls_rid_drone_t *p = &u.drone[i];
            if (p->position_valid) mk_log_put(mk_book, MK_DRONE, 0, p->serial, p->uas_id, sec(p->location_us), p->lat, p->lon,
                                              p->height_m > -999 && p->height_m < 9999 ? (int)p->height_m : MK_NO, p->rssi * 10);
        }
        mk_drop();
    }
    n = ls_extmarks(u.heard, LS_EXTNODES_MAX);
    if (n > 0 && mk_hold()) {
        for (int i = 0; i < n; i++) {
            const ls_extnode_t *p = &u.heard[i];
            if (p->has_pos) mk_log_put(mk_book, MK_HEARD, (uint8_t)p->src[0], p->id, p->name[0] ? p->name : p->short_name, sec(p->heard_us),
                                       p->lat, p->lon, MK_NO, p->rssi_tenths);
        }
        mk_drop();
    }
    ls_gps_get(&u.gps);
    if (u.gps.fix && u.gps.last_fix_us > 0 && us - u.gps.last_fix_us < 5000000 && mk_hold()) {
        mk_log_put(mk_book, MK_ME, 0, 1, "YOU", sec(u.gps.last_fix_us), u.gps.lat_deg, u.gps.lon_deg, (int)u.gps.alt_m, MK_NO);
        mk_drop();
    }
}
