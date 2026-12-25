#include "ls_inbox.h"
#include "ls_inbox_mesh.h"
#include "ls_mesh.h"
#include "ls_nodes.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"

static EXT_RAM_BSS_ATTR ls_mesh_msg_t s_buf[LS_MESH_MAX_MSGS];
static EXT_RAM_BSS_ATTR ls_mesh_chan_t s_chans[LS_MESH_MAX_CHANNELS];
static uint32_t s_seq, s_live;
static bool s_init;

static uint32_t hash_of(const ls_mesh_msg_t *m)
{
    uint32_t h = (2166136261u ^ m->t) * 16777619u;
    h = (h ^ m->chan ^ (m->direct ? 0x100u : 0u) ^ (m->mine ? 0x200u : 0u)) * 16777619u;
    for (const char *c = m->peer; *c; c++) h = (h ^ (uint8_t)(*c | 0x20)) * 16777619u;
    for (const char *c = m->sender; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    for (const char *c = m->text; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    h &= 0x7FFFFFFFu;
    return h ? h : 1u;
}

static uint8_t state_of(ls_mesh_msg_state_t s)
{
    switch (s) {
    case LS_MSG_SENDING: return LS_INBOX_SENDING;
    case LS_MSG_SENT: return LS_INBOX_SENT;
    case LS_MSG_HEARD: return LS_INBOX_HEARD;
    case LS_MSG_ACKED: return LS_INBOX_ACKED;
    case LS_MSG_QUEUED: return LS_INBOX_QUEUED;
    case LS_MSG_FAILED: return LS_INBOX_FAILED;
    default: return LS_INBOX_IN;
    }
}

static void convert(const ls_mesh_msg_t *m, int nchan, ls_inbox_msg_t *o)
{
    memset(o, 0, sizeof(*o));
    o->net = LS_NODE_NET_MESHCORE;
    o->id = hash_of(m);
    o->unix = m->t;
    o->state = state_of(m->state);
    o->hops = 255;
    if (m->mine) o->flags |= LS_INBOX_MINE;
    if (m->direct) {
        o->flags |= LS_INBOX_DM;
        o->peer = ls_node_id_from_hex(m->peer);
        if (!m->mine) o->from = o->peer;
    } else {
        o->chan = m->chan;
        if (m->chan < nchan && s_chans[m->chan].name[0])
            snprintf(o->chan_name, sizeof(o->chan_name), "%s", s_chans[m->chan].name);
        else if (!m->chan)
            snprintf(o->chan_name, sizeof(o->chan_name), "PUBLIC");
    }
    const char *body = m->text;
    if (m->sender[0]) {
        snprintf(o->name, sizeof(o->name), "%s", m->sender);
    } else {
        const char *colon = strstr(m->text, ": ");
        if (colon && colon - m->text < (int)sizeof(o->name)) {
            snprintf(o->name, sizeof(o->name), "%.*s", (int)(colon - m->text), m->text);
            body = colon + 2;
        }
    }
    if (m->mine && !o->name[0]) snprintf(o->name, sizeof(o->name), "%s", ls_mesh_name());
    snprintf(o->text, sizeof(o->text), "%s", body);
}

void ls_inbox_mesh_poll(void)
{
    ls_inbox_tick();
    const uint32_t seq = ls_mesh_msg_seq();
    const uint32_t live = ls_mesh_incoming_seq();
    if (s_init && seq == s_seq && live == s_live) return;
    const bool heard = s_init && live != s_live;
    s_init = true;
    s_seq = seq;
    s_live = live;
    const int n = ls_mesh_messages(s_buf, LS_MESH_MAX_MSGS);
    const int nchan = n ? ls_mesh_channels(s_chans, LS_MESH_MAX_CHANNELS) : 0;
    for (int i = 0; i < n; i++) {
        ls_inbox_msg_t o;
        convert(&s_buf[i], nchan, &o);
        if (!o.text[0]) continue;
        if (!heard) o.flags |= LS_INBOX_SEEN;
        ls_inbox_put(&o);
    }
}

const char *ls_inbox_answer(const ls_inbox_msg_t *to, const char *text, bool *ok)
{
    const bool dm = (to->flags & LS_INBOX_DM) != 0;
    const uint64_t who = to->peer ? to->peer : to->from;
    *ok = false;
    if (to->net != LS_NODE_NET_MESHCORE) {
        if (!ls_inbox_queue(to->net, LS_INBOX_OUT_TEXT, dm ? who : 0, dm ? 0 : to->chan, text, 0, 0)) return "Outbox full: try again";
        *ok = true;
        if (to->net == LS_NODE_NET_PARTY) return ls_inbox_live(to->net) ? "Handed to PARTY" : "Waits for PARTY to run";
        return ls_inbox_live(to->net) ? "Handed to MESHTASTIC" : "Waits for MESHTASTIC to run";
    }
    if (!ls_mesh_running()) return "MeshCore is not running: START it in MESH";
    esp_err_t e;
    if (dm) {
        char id[17];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)who);
        if (!ls_mesh_peer_known(id)) return "Not heard since the start: waiting for its advert";
        e = ls_mesh_send_dm_id(id, text);
    } else e = ls_mesh_send_text_on(to->chan, text);
    *ok = e == ESP_OK;
    return *ok ? "Queued on MeshCore" : e == ESP_ERR_NOT_ALLOWED ? "MeshCore has transmit off: arm it in MESH" : "Could not send it";
}
