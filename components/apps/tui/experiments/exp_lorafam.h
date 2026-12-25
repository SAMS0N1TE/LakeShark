/* Shared bounded node table for the three header monitors. */
#ifndef EXP_LORAFAM_H
#define EXP_LORAFAM_H
#include "../ls_experiments.h"
#include "ls_lora_lr20xx.h"
#include "lorafam_decode.h"
#include "exp_views.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <string.h>
/* A refused start: the chip that is not an LR2021 gets the shared sentence. */
static inline void lf_start_fail(char *why, size_t n, const char *what, esp_err_t err)
{
    if (err == ESP_ERR_NOT_SUPPORTED) snprintf(why, n, "%s", LS_EXP_NEEDS_LR2021);
    else snprintf(why, n, "%s: %s", what, esp_err_to_name(err));
}
#define LF_NODES 12
typedef struct { uint32_t network, id, count; uint16_t types; float rssi; uint8_t kind; } lf_node_t;
typedef struct {
    uint32_t frames, errors, bad, large, phr_count;
    unsigned preset, channel, fec;
    lr20xx_engine_packet_t packet;
    lorafam_mesh_t mesh;
    lorafam_zwave_t zwave;
    lorafam_phr_t phr;
    uint8_t protocol, mac_type;
    bool phr_ok, mac_ok;
    lf_node_t nodes[LF_NODES];
} lf_view_t;
static inline unsigned lf_node_add(lf_view_t *v, uint32_t network, uint32_t id, uint8_t kind,
                               uint8_t type, float rssi)
{
    unsigned slot = LF_NODES;
    for (unsigned i = 0; i < LF_NODES; i++) {
        if (v->nodes[i].count && v->nodes[i].network == network && v->nodes[i].id == id && v->nodes[i].kind == kind) { slot = i; break; }
        if (!v->nodes[i].count && slot == LF_NODES) slot = i;
    }
    if (slot == LF_NODES) {
        slot = 0;
        for (unsigned i = 1; i < LF_NODES; i++) if (v->nodes[i].count < v->nodes[slot].count) slot = i;
        memset(&v->nodes[slot], 0, sizeof(v->nodes[slot]));
    }
    lf_node_t *n = &v->nodes[slot];
    n->network = network; n->id = id; n->kind = kind; n->count++; n->rssi = rssi;
    n->types |= (uint16_t)(1u << (type & 15));
    return slot;
}
/* What only the page shows: air time, when, and the last packets. Beside the
   view, which the console copies to its stack. Under the experiment's lock. */
_Static_assert(EXP_NET_NODES == LF_NODES, "the page's nodes");
typedef struct {
    int64_t t0;
    uint32_t n[4], ms[4], types[16], logged;
    struct { uint32_t ms; int64_t last_us; uint8_t slot; char name[20]; } node[LF_NODES];
    exp_net_pkt_t log[EXP_NET_LOG];
    exp_rate_t rate;
} lf_more_t;
/* One packet heard; `at` is its sender's place in the view, -1 unknown. */
static inline void lf_heard(lf_more_t *m, const lf_view_t *v, int at, unsigned slot, uint8_t type, uint32_t ms, const char *name, bool ok)
{
    const int64_t now = esp_timer_get_time();
    slot &= 3;
    m->n[slot]++;
    m->ms[slot] += ms;
    m->types[type & 15]++;
    exp_rate_add(&m->rate, now, 10000000, 1);
    exp_net_pkt_t *p = &m->log[m->logged++ % EXP_NET_LOG];
    *p = (exp_net_pkt_t){ .us = now, .rssi = v->packet.rssi_dbm, .snr = v->packet.snr_db, .len = v->packet.length,
                          .type = type, .slot = (uint8_t)slot, .ok = ok, .known = at >= 0 };
    if (at < 0) return;
    const lf_node_t *n = &v->nodes[at];
    p->network = n->network; p->id = n->id; p->kind = n->kind;
    if (n->count == 1) memset(&m->node[at], 0, sizeof(m->node[at]));
    m->node[at].ms += ms;
    m->node[at].last_us = now;
    m->node[at].slot = (uint8_t)slot;
    if (name && name[0]) snprintf(m->node[at].name, sizeof(m->node[at].name), "%s", name);
}
static inline void lf_net(exp_net_t *o, const lf_view_t *v, const lf_more_t *m)
{
    o->t0 = m->t0;
    o->frames = v->frames; o->bad = v->bad; o->errors = v->errors; o->large = v->large;
    memcpy(o->slot_n, m->n, sizeof(o->slot_n));
    memcpy(o->slot_ms, m->ms, sizeof(o->slot_ms));
    memcpy(o->types, m->types, sizeof(o->types));
    o->rate = m->rate;
    for (int i = 0; i < LF_NODES; i++) {
        const lf_node_t *n = &v->nodes[i];
        if (!n->count) continue;
        exp_net_node_t *d = &o->node[o->n++];
        *d = (exp_net_node_t){ .network = n->network, .id = n->id, .count = n->count, .air_ms = m->node[i].ms, .last_us = m->node[i].last_us,
                               .rssi = n->rssi, .types = n->types, .kind = n->kind, .slot = m->node[i].slot };
        memcpy(d->name, m->node[i].name, sizeof(d->name));
    }
    while (o->n_log < EXP_NET_LOG && (uint32_t)o->n_log < m->logged) { o->log[o->n_log] = m->log[(m->logged - 1 - (uint32_t)o->n_log) % EXP_NET_LOG]; o->n_log++; }
}
#endif
