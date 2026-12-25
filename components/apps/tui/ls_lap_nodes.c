#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_extnodes.h"
#include "ls_nodes.h"
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define ROWS_ALLOC(b) heap_caps_malloc((b), MALLOC_CAP_SPIRAM)
#else
#define ROWS_ALLOC(b) malloc(b)
#endif

_Static_assert(sizeof(lap_node_t) == 112, "lap_node_t is app ABI");

#if defined(ESP_PLATFORM) || defined(LS_CARTOCORE_HOST)
#include "ls_lap_context.h"
#include "ls_lap_api.h"
#include "ls_lap_radio.h"
#include "ls_observation.h"
int lap_observe_v1(const lap_observation_t *in)
{
    if(!ls_lap_api_inside() || !ls_lap_api_readable(in,sizeof(*in))) return LAP_RX_EINVAL;
    if(!(ls_lap_granted() & LAP_CAP_RADIO_RX)) return LAP_RX_EACCES;
    if(!in || in->size!=sizeof(*in) ||
       (in->source!=LAP_OBS_MT && in->source!=LAP_OBS_BEAM)) return LAP_RX_EINVAL;
    lap_observation_t r=*in;
    /* An app cannot confer owner-site trust on itself. */
    r.flags=(r.flags & ~LAP_OBS_FIXED) | LAP_OBS_UNVERIFIED;
    return ls_obs_put(&r,(uint32_t)(esp_timer_get_time()/1000));
}
#endif

int lap_map_node(const lap_map_node_t *node)
{
    if (!node || node->size < sizeof(lap_map_node_t) || node->version != 1) return LAP_RX_EINVAL;
    ls_extnode_t n;
    memset(&n, 0, sizeof(n));
    memcpy(n.src, "MT", 3);
    n.id = node->id;
    memcpy(n.name, node->name, sizeof(n.name) - 1);
    memcpy(n.short_name, node->short_name, sizeof(n.short_name) - 1);
    n.has_pos = node->has_pos && node->lat >= -90 && node->lat <= 90 && node->lon >= -180 && node->lon <= 180;
    n.lat = node->lat;
    n.lon = node->lon;
    n.rssi_tenths = node->rssi_tenths;
    n.snr_tenths = node->snr_tenths;
    n.hops = node->hops;
    n.heard_us = esp_timer_get_time();
    ls_extnode_put(&n);
    return 0;
}

static int32_t e7(double d) { return (int32_t)(d * 1e7 + (d < 0 ? -0.5 : 0.5)); }

int lap_node_put(const lap_node_t *in)
{
    if (!in || in->size < sizeof(lap_node_t) || in->version != 1 || !in->id) return LAP_RX_EINVAL;
    if (in->net != LAP_NET_MESHTASTIC && in->net != LAP_NET_LORAWAN) return LAP_RX_EINVAL;
    if (in->flags & LAP_NODE_FORGET) { ls_nodes_forget(in->net, in->id); return 0; }
    ls_node_t r;
    ls_node_init(&r, in->net, in->id);
    memcpy(r.name, in->name, sizeof(r.name) - 1);
    memcpy(r.short_name, in->short_name, sizeof(r.short_name) - 1);
    if (in->flags & LAP_NODE_KEY) { memcpy(r.key_fp, in->key, sizeof(r.key_fp)); r.flags |= LS_NODE_F_KEY; }
    if ((in->flags & LAP_NODE_POS) && in->lat >= -90 && in->lat <= 90 && in->lon >= -180 && in->lon <= 180 &&
        (in->lat != 0 || in->lon != 0)) {
        r.lat_e7 = e7(in->lat);
        r.lon_e7 = e7(in->lon);
        r.fix_unix = in->fix_unix;
        r.flags |= LS_NODE_F_POS;
        if (in->flags & LAP_NODE_ALT) { r.alt_m = in->alt_m; r.flags |= LS_NODE_F_ALT; }
    }
    r.role = in->role <= LAP_NODE_GATEWAY ? in->role : 0;
    r.hops = in->hops;
    r.rssi_tenths = in->rssi_tenths;
    r.snr_tenths = in->snr_tenths;
    r.via = in->radio;
    r.src = LS_NODE_SRC_APP;
    r.heard_unix = in->heard_unix;
    ls_node_t probe = r;
    probe.seq = 0;
    const uint32_t age = in->heard_unix ? ls_nodes_age_s(&probe) : 0;
    if ((in->flags & LAP_NODE_SAVED) || age == UINT32_MAX || age > 60) ls_nodes_restore(&r);
    else ls_nodes_heard(&r);
    return 0;
}

int lap_nodes(lap_node_t *out, int max, size_t size, uint32_t want)
{
    if (!out || max <= 0 || size < sizeof(lap_node_t)) return LAP_RX_EINVAL;
    if (max > LS_NODES_MAX) max = LS_NODES_MAX;
    ls_node_t *rows = (ls_node_t *)ROWS_ALLOC(sizeof(ls_node_t) * (size_t)max);
    if (!rows) return LAP_RX_EINVAL;
    const int n = ls_nodes_copy(rows, max, (want & LAP_NODES_POS) ? LS_NODE_F_POS : 0);
    for (int i = 0; i < n; i++) {
        const ls_node_t *r = &rows[i];
        lap_node_t o;
        memset(&o, 0, sizeof(o));
        o.size = sizeof(o);
        o.version = 1;
        o.net = r->net;
        o.role = r->role;
        o.flags = r->flags & (LAP_NODE_POS | LAP_NODE_ALT | LAP_NODE_KEY | LAP_NODE_FAV);
        o.hops = r->hops;
        o.id = r->id;
        o.link_id = r->link_id;
        o.link_net = r->link_net;
        o.radio = r->via;
        memcpy(o.name, r->name, sizeof(o.name));
        memcpy(o.short_name, r->short_name, sizeof(o.short_name));
        memcpy(o.key, r->key_fp, sizeof(o.key));
        o.lat = r->lat_e7 / 1e7;
        o.lon = r->lon_e7 / 1e7;
        o.alt_m = r->alt_m;
        o.fix_unix = r->fix_unix;
        o.heard_unix = r->heard_unix;
        o.age_s = ls_nodes_age_s(r);
        o.rssi_tenths = r->rssi_tenths;
        o.snr_tenths = r->snr_tenths;
        memcpy((uint8_t *)out + (size_t)i * size, &o, sizeof(o));
    }
    free(rows);
    return n;
}
