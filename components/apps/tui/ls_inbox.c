#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_inbox.h"
#include "ls_nodes.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_mtx;
static void lock(void)
{
    if (!s_mtx) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_init_mux);
        if (!s_mtx) { s_mtx = m; m = NULL; }
        portEXIT_CRITICAL(&s_init_mux);
        if (m) vSemaphoreDelete(m);
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_mtx); }
static uint32_t def_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
#else
#include <time.h>
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
static void lock(void) {}
static void unlock(void) {}
static uint32_t def_ms(void) { return (uint32_t)(clock() * 1000.0 / CLOCKS_PER_SEC); }
#endif

typedef struct {
    uint64_t peer, link_id;
    uint8_t kind, net, chan, link_net;
} ikey_t;

typedef struct {
    uint64_t peer;
    uint32_t token, at;
    double lat, lon;
    uint8_t used, net, kind, chan;
    char text[LS_INBOX_TEXT];
} out_t;

static EXT_RAM_BSS_ATTR ls_inbox_msg_t s_ring[LS_INBOX_MAX];
LS_PLAIN_STATIC(s_ring);
static EXT_RAM_BSS_ATTR out_t s_out[LS_INBOX_OUT];
static int s_head, s_n;
static uint32_t s_seq, s_stamp, s_tok;
static uint32_t s_take_ms[LS_NODE_NETS];
static bool s_tx_on[LS_NODE_NETS];
static ikey_t s_open;
static bool s_open_on;
static uint32_t (*s_ms)(void) = def_ms;

static uint32_t now_ms(void) { return s_ms(); }
void ls_inbox_clock(uint32_t (*ms)(void)) { s_ms = ms ? ms : def_ms; }
uint32_t ls_inbox_now(void)
{
    const time_t t = time(NULL);
    return t > 1735689600 ? (uint32_t)t : now_ms() / 1000u;
}
uint32_t ls_inbox_seq(void) { return s_seq; }

static ls_inbox_msg_t *at(int k) { return &s_ring[(s_head - s_n + k + 2 * LS_INBOX_MAX) % LS_INBOX_MAX]; }
static bool unread(const ls_inbox_msg_t *m) { return m->net && !(m->flags & (LS_INBOX_MINE | LS_INBOX_SEEN)); }
static uint8_t bit(uint8_t net) { return net < 8 ? (uint8_t)(1u << net) : 0; }

static ikey_t key_of(const ls_inbox_msg_t *m)
{
    ikey_t k;
    memset(&k, 0, sizeof(k));
    k.net = m->net;
    if (!(m->flags & LS_INBOX_DM)) {
        k.kind = LS_INBOX_T_CHAN;
        k.chan = m->chan;
        return k;
    }
    k.kind = LS_INBOX_T_DM;
    k.peer = m->peer;
    ls_node_t n;
    if (ls_nodes_get(m->net, m->peer, &n) && n.link_id && n.link_net && n.link_net != m->net) {
        if (n.link_net < m->net) {
            k.net = n.link_net;
            k.peer = n.link_id;
            k.link_net = m->net;
            k.link_id = m->peer;
        } else {
            k.link_net = n.link_net;
            k.link_id = n.link_id;
        }
    }
    return k;
}

static bool key_eq(const ikey_t *a, uint8_t kind, uint8_t net, uint64_t peer, uint8_t chan)
{
    if (kind == LS_INBOX_T_ALL) return true;
    if (a->kind != kind || a->net != net) return false;
    return kind == LS_INBOX_T_DM ? a->peer == peer : a->chan == chan;
}

static bool in_key(const ikey_t *t, const ls_inbox_msg_t *m)
{
    const ikey_t k = key_of(m);
    return key_eq(&k, t->kind, t->net, t->peer, t->chan);
}

bool ls_inbox_in(const ls_inbox_thread_t *t, const ls_inbox_msg_t *m)
{
    if (!t || !m || !m->net) return false;
    const ikey_t k = key_of(m);
    return key_eq(&k, t->kind, t->net, t->peer, t->chan);
}

static ls_inbox_msg_t *find(uint8_t net, uint32_t id)
{
    for (int k = s_n - 1; k >= 0; k--) {
        ls_inbox_msg_t *m = at(k);
        if (m->net == net && m->id == id) return m;
    }
    return NULL;
}

static bool put_locked(const ls_inbox_msg_t *in)
{
    ls_inbox_msg_t *m = find(in->net, in->id);
    if (m) {
        if (m->state != in->state) { m->state = in->state; s_seq++; }
        return false;
    }
    m = &s_ring[s_head];
    *m = *in;
    m->name[sizeof(m->name) - 1] = 0;
    m->chan_name[sizeof(m->chan_name) - 1] = 0;
    m->text[sizeof(m->text) - 1] = 0;
    m->seq = ++s_stamp;
    if (!m->unix) m->unix = ls_inbox_now();
    if (m->flags & LS_INBOX_MINE) m->flags |= LS_INBOX_SEEN;
    else if (s_open_on && in_key(&s_open, m)) m->flags |= LS_INBOX_SEEN;
    s_head = (s_head + 1) % LS_INBOX_MAX;
    if (s_n < LS_INBOX_MAX) s_n++;
    s_seq++;
    return true;
}

bool ls_inbox_put(const ls_inbox_msg_t *m)
{
    if (!m || !m->net || m->net >= LS_NODE_NETS || !m->text[0]) return false;
    lock();
    const bool fresh = put_locked(m);
    unlock();
    return fresh;
}

static bool drop_locked(uint8_t net, uint32_t id)
{
    ls_inbox_msg_t *m = find(net, id);
    if (!m) return false;
    m->net = 0;
    s_seq++;
    return true;
}

bool ls_inbox_drop(uint8_t net, uint32_t id)
{
    lock();
    const bool ok = net && drop_locked(net, id);
    unlock();
    return ok;
}

void ls_inbox_clear(void)
{
    lock();
    memset(s_ring, 0, sizeof(s_ring));
    memset(s_out, 0, sizeof(s_out));
    memset(s_take_ms, 0, sizeof(s_take_ms));
    s_head = s_n = 0;
    s_seq++;
    unlock();
}

static void cut(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void thread_name(ls_inbox_thread_t *t, const ls_inbox_msg_t *m)
{
    ls_node_t n;
    if (t->kind == LS_INBOX_T_CHAN) {
        if (m->chan_name[0]) cut(t->name, sizeof(t->name), m->chan_name);
        else if (!t->chan) snprintf(t->name, sizeof(t->name), "PUBLIC");
        else snprintf(t->name, sizeof(t->name), "CH %u", (unsigned)t->chan);
    } else if ((ls_nodes_get(t->net, t->peer, &n) && n.name[0]) ||
               (t->link_net && ls_nodes_get(t->link_net, t->link_id, &n) && n.name[0])) {
        cut(t->name, sizeof(t->name), n.name);
    } else if (!(m->flags & LS_INBOX_MINE) && m->name[0]) {
        cut(t->name, sizeof(t->name), m->name);
    } else {
        snprintf(t->name, sizeof(t->name), "%08llX", (unsigned long long)(t->peer & 0xFFFFFFFFull));
    }
}

static void tally(ls_inbox_thread_t *t, const ls_inbox_msg_t *m)
{
    if (!t->count) {
        t->newest = m->seq;
        t->unix = m->unix;
        cut(t->last, sizeof(t->last), m->text);
    }
    t->count++;
    if (unread(m)) t->unread++;
    if (!t->reply_net && !(m->flags & LS_INBOX_MINE)) t->reply_net = m->net;
    t->nets |= bit(m->net);
}

int ls_inbox_threads(ls_inbox_thread_t *out, int max)
{
    if (!out || max < 1) return 0;
    lock();
    int n = 0;
    for (int k = s_n - 1; k >= 0; k--) {
        const ls_inbox_msg_t *m = at(k);
        if (!m->net) continue;
        if (!n) {
            memset(&out[0], 0, sizeof(out[0]));
            out[0].kind = LS_INBOX_T_ALL;
            snprintf(out[0].name, sizeof(out[0].name), "ALL");
            n = 1;
        }
        tally(&out[0], m);
        const ikey_t key = key_of(m);
        int i = 1;
        while (i < n && !key_eq(&key, out[i].kind, out[i].net, out[i].peer, out[i].chan)) i++;
        if (i == n) {
            if (n >= max) continue;
            ls_inbox_thread_t *t = &out[n++];
            memset(t, 0, sizeof(*t));
            t->kind = key.kind;
            t->net = key.net;
            t->chan = key.chan;
            t->peer = key.peer;
            t->link_net = key.link_net;
            t->link_id = key.link_id;
            thread_name(t, m);
            if (key.link_net) t->nets = bit(key.net) | bit(key.link_net);
        }
        tally(&out[i], m);
    }
    unlock();
    return n;
}

static ikey_t key_from(const ls_inbox_thread_t *t)
{
    ikey_t k;
    memset(&k, 0, sizeof(k));
    k.kind = t->kind;
    k.net = t->net;
    k.chan = t->chan;
    k.peer = t->peer;
    return k;
}

int ls_inbox_msgs(const ls_inbox_thread_t *t, ls_inbox_msg_t *out, int max)
{
    if (!t || !out || max < 1) return 0;
    const ikey_t key = key_from(t);
    lock();
    int got = 0, first = s_n;
    for (int k = s_n - 1; k >= 0 && got < max; k--) {
        const ls_inbox_msg_t *m = at(k);
        if (m->net && in_key(&key, m)) { got++; first = k; }
    }
    int j = 0;
    for (int k = first; k < s_n && j < got; k++) {
        const ls_inbox_msg_t *m = at(k);
        if (m->net && in_key(&key, m)) out[j++] = *m;
    }
    unlock();
    return j;
}

int ls_inbox_read(const ls_inbox_thread_t *t)
{
    if (!t) return 0;
    const ikey_t key = key_from(t);
    int changed = 0;
    lock();
    for (int k = 0; k < s_n; k++) {
        ls_inbox_msg_t *m = at(k);
        if (unread(m) && in_key(&key, m)) { m->flags |= LS_INBOX_SEEN; changed++; }
    }
    if (changed) s_seq++;
    unlock();
    return changed;
}

int ls_inbox_seen(uint8_t net, uint64_t peer, uint8_t chan)
{
    int changed = 0;
    lock();
    for (int k = 0; k < s_n; k++) {
        ls_inbox_msg_t *m = at(k);
        const bool dm = (m->flags & LS_INBOX_DM) != 0;
        if (unread(m) && m->net == net && dm == (peer != 0) && (dm ? m->peer == peer : m->chan == chan)) {
            m->flags |= LS_INBOX_SEEN;
            changed++;
        }
    }
    if (changed) s_seq++;
    unlock();
    return changed;
}

void ls_inbox_read_all(void)
{
    ls_inbox_thread_t all;
    memset(&all, 0, sizeof(all));
    ls_inbox_read(&all);
}

void ls_inbox_set_open(const ls_inbox_thread_t *t)
{
    lock();
    s_open_on = t != NULL;
    if (t) s_open = key_from(t);
    unlock();
}

int ls_inbox_unread_net(uint8_t net)
{
    int n = 0;
    lock();
    for (int k = 0; k < s_n; k++) {
        const ls_inbox_msg_t *m = at(k);
        if (unread(m) && (!net || m->net == net)) n++;
    }
    unlock();
    return n;
}

int ls_inbox_unread(void) { return ls_inbox_unread_net(0); }

uint32_t ls_inbox_queue(uint8_t net, uint8_t kind, uint64_t peer, uint8_t chan, const char *text,
                        double lat, double lon)
{
    if (!net || net >= LS_NODE_NETS || (kind == LS_INBOX_OUT_TEXT && (!text || !text[0]))) return 0;
    lock();
    out_t *o = NULL;
    for (int i = 0; i < LS_INBOX_OUT && !o; i++)
        if (!s_out[i].used) o = &s_out[i];
    uint32_t tok = 0;
    if (o) {
        memset(o, 0, sizeof(*o));
        tok = 0x80000000u | (++s_tok & 0x7FFFFFFFu);
        o->used = 1;
        o->net = net;
        o->kind = kind;
        o->chan = chan;
        o->peer = peer;
        o->token = tok;
        o->at = now_ms();
        o->lat = lat;
        o->lon = lon;
        if (text) cut(o->text, sizeof(o->text), text);
        if (kind == LS_INBOX_OUT_TEXT) {
            ls_inbox_msg_t m;
            memset(&m, 0, sizeof(m));
            m.net = net;
            m.id = tok;
            m.peer = peer;
            m.chan = chan;
            m.flags = LS_INBOX_MINE | (peer ? LS_INBOX_DM : 0);
            m.state = LS_INBOX_WAITING;
            m.rssi_tenths = m.snr_tenths = INT16_MIN;
            memcpy(m.text, o->text, sizeof(m.text));
            put_locked(&m);
        }
    }
    unlock();
    return tok;
}

bool ls_inbox_take(uint8_t net, ls_inbox_out_t *out)
{
    if (!net || net >= LS_NODE_NETS || !out) return false;
    lock();
    const uint32_t t = now_ms();
    s_take_ms[net] = t ? t : 1u;
    out_t *o = NULL;
    for (int i = 0; i < LS_INBOX_OUT; i++)
        if (s_out[i].used && s_out[i].net == net && (!o || (int32_t)(s_out[i].at - o->at) < 0)) o = &s_out[i];
    if (o) {
        memset(out, 0, sizeof(*out));
        out->peer = o->peer;
        out->token = o->token;
        out->net = o->net;
        out->kind = o->kind;
        out->chan = o->chan;
        out->lat = o->lat;
        out->lon = o->lon;
        memcpy(out->text, o->text, sizeof(out->text));
        o->used = 0;
        drop_locked(net, o->token);
    }
    unlock();
    return o != NULL;
}

bool ls_inbox_live(uint8_t net)
{
    if (!net || net >= LS_NODE_NETS || !s_take_ms[net]) return false;
    return now_ms() - s_take_ms[net] <= LS_INBOX_LIVE_MS;
}

void ls_inbox_tx_note(uint8_t net, bool on)
{
    if (net && net < LS_NODE_NETS) s_tx_on[net] = on;
}

bool ls_inbox_tx(uint8_t net)
{
    return ls_inbox_live(net) && s_tx_on[net];
}

uint32_t ls_inbox_ms(void) { return now_ms(); }

void ls_inbox_tick(void)
{
    lock();
    const uint32_t t = now_ms();
    for (int i = 0; i < LS_INBOX_OUT; i++) {
        out_t *o = &s_out[i];
        if (!o->used || t - o->at <= LS_INBOX_OUT_TTL_MS) continue;
        o->used = 0;
        ls_inbox_msg_t *m = find(o->net, o->token);
        if (m) { m->state = LS_INBOX_FAILED; s_seq++; }
    }
    unlock();
}

const char *ls_inbox_net_tag(uint8_t nets)
{
    const bool mc = nets & bit(LS_NODE_NET_MESHCORE), mt = nets & bit(LS_NODE_NET_MESHTASTIC);
    return mc && mt ? "MC+MT" : mc ? "MC" : mt ? "MT" : "";
}
