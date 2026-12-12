#include "ls_extnodes.h"
#include "ls_nodes.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
#define LOCK()   portENTER_CRITICAL(&s_lock)
#define UNLOCK() portEXIT_CRITICAL(&s_lock)
#else
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
#define LOCK()
#define UNLOCK()
#endif

static EXT_RAM_BSS_ATTR ls_extnode_t s_marks[LS_EXTNODES_MAX];
static EXT_RAM_BSS_ATTR ls_node_t s_conv[LS_EXTNODES_MAX];
static int s_n;

bool ls_extnode_is_mark(const ls_extnode_t *n)
{
    return n && !strcmp(n->short_name, "WP") && !strncmp(n->name, "WP ", 3) &&
           n->rssi_tenths == INT16_MIN && n->snr_tenths == INT16_MIN;
}

static uint8_t net_of(const char *src)
{
    const uint8_t net = ls_node_net_from_tag(src);
    return net ? net : LS_NODE_NET_MESHTASTIC;
}

static void mark_put(const ls_extnode_t *n)
{
    LOCK();
    int at = -1, oldest = 0;
    for (int i = 0; i < s_n; i++) {
        if (s_marks[i].id == n->id && !strncmp(s_marks[i].src, n->src, sizeof(n->src))) { at = i; break; }
        if (s_marks[i].heard_us < s_marks[oldest].heard_us) oldest = i;
    }
    if (at < 0) at = s_n < LS_EXTNODES_MAX ? s_n++ : oldest;
    s_marks[at] = *n;
    s_marks[at].name[sizeof(n->name) - 1] = 0;
    s_marks[at].short_name[sizeof(n->short_name) - 1] = 0;
    s_marks[at].src[sizeof(n->src) - 1] = 0;
    UNLOCK();
}

void ls_extnode_put(const ls_extnode_t *in)
{
    if (!in) return;
    ls_extnode_t n = *in;
    n.name[sizeof(n.name) - 1] = 0;
    n.short_name[sizeof(n.short_name) - 1] = 0;
    n.src[sizeof(n.src) - 1] = 0;
    if (ls_extnode_is_mark(&n)) { mark_put(&n); return; }
    /* a source that is no mesh (the DOG COLLARS fix, GA) is a MAP mark, not a node */
    if (n.src[0] && !ls_node_net_from_tag(n.src)) { if (n.has_pos) mark_put(&n); return; }
    if (!n.id) return;
    ls_node_t r;
    ls_node_init(&r, net_of(n.src), n.id);
    memcpy(r.name, n.name, sizeof(n.name));
    memcpy(r.short_name, n.short_name, sizeof(n.short_name));
    if (n.has_pos && n.lat >= -90 && n.lat <= 90 && n.lon >= -180 && n.lon <= 180 && (n.lat != 0 || n.lon != 0)) {
        r.lat_e7 = (int32_t)(n.lat * 1e7 + (n.lat < 0 ? -0.5 : 0.5));
        r.lon_e7 = (int32_t)(n.lon * 1e7 + (n.lon < 0 ? -0.5 : 0.5));
        r.flags |= LS_NODE_F_POS;
    }
    r.rssi_tenths = n.rssi_tenths;
    r.snr_tenths = n.snr_tenths;
    r.hops = n.hops;
    r.via = 0;
    r.src = LS_NODE_SRC_APP;
    ls_nodes_heard(&r);
    if (!(r.flags & LS_NODE_F_POS)) ls_nodes_clear_pos(r.net, r.id);
}

int ls_extmarks(ls_extnode_t *out, int max)
{
    if (!out || max <= 0) return 0;
    LOCK();
    const int n = s_n < max ? s_n : max;
    memcpy(out, s_marks, sizeof(ls_extnode_t) * (size_t)n);
    UNLOCK();
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && out[j].heard_us > out[j - 1].heard_us; j--) {
            ls_extnode_t t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
        }
    return n;
}

int ls_extnodes(ls_extnode_t *out, int max)
{
    int k = ls_extmarks(out, max);
    const int n = ls_nodes_copy(s_conv, LS_EXTNODES_MAX, 0);
    for (int i = 0; i < n && k < max; i++) {
        const ls_node_t *r = &s_conv[i];
        if (r->net != LS_NODE_NET_MESHTASTIC) continue;
        ls_extnode_t *e = &out[k++];
        memset(e, 0, sizeof(*e));
        memcpy(e->src, "MT", 3);
        e->id = (uint32_t)r->id;
        memcpy(e->name, r->name, sizeof(e->name) - 1);
        memcpy(e->short_name, r->short_name, sizeof(e->short_name) - 1);
        e->has_pos = (r->flags & LS_NODE_F_POS) != 0;
        e->lat = r->lat_e7 / 1e7;
        e->lon = r->lon_e7 / 1e7;
        e->heard_us = r->heard_us;
        e->rssi_tenths = r->rssi_tenths;
        e->snr_tenths = r->snr_tenths;
        e->hops = r->hops;
    }
    return k;
}

void ls_extnodes_clear(const char *src)
{
    LOCK();
    int k = 0;
    for (int i = 0; i < s_n; i++)
        if (src && strncmp(s_marks[i].src, src, sizeof(s_marks[i].src))) s_marks[k++] = s_marks[i];
    s_n = k;
    UNLOCK();
    ls_nodes_clear(net_of(src));
}
