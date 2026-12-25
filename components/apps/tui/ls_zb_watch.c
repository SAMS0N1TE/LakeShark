#include "ls_zb_watch.h"

#include <stdio.h>
#include <string.h>

#define BROADCAST(a) ((a) >= 0xfff8u && (a) <= 0xffffu)

const char *ls_zb_role_name(ls_zb_role_t r)
{
    static const char *const N[] = { "device", "coordinator", "router", "end device" };
    return N[r <= LS_ZB_END ? r : 0];
}

void ls_zb_reset(ls_zb_watch_t *w) { const uint32_t s = w->serial; memset(w, 0, sizeof(*w)); w->serial = s + 1; }
uint32_t ls_zb_air_us(size_t len) { return (uint32_t)(6 + len) * 32; }
float ls_zb_busy(const ls_zb_chan_t *c)
{
    if (!c->listened_ms) return -1;
    const float p = c->air_us / 10.0f / (float)c->listened_ms;
    return p > 100 ? 100 : p;
}
int ls_zb_wifi_over(int ch) { return ch >= 11 && ch <= 14 ? 1 : ch >= 16 && ch <= 19 ? 6 : ch >= 21 && ch <= 24 ? 11 : 0; }
void ls_zb_listened(ls_zb_watch_t *w, uint8_t ch, uint32_t ms)
{
    if (ch >= LS_ZB_CH_LO && ch <= LS_ZB_CH_HI) w->chan[ch - LS_ZB_CH_LO].listened_ms += ms;
}
const ls_zb_frame_t *ls_zb_back(const ls_zb_watch_t *w, int k)
{
    return k < 0 || k >= w->nframe ? NULL : &w->frame[(w->head + 2 * LS_ZB_FRAMES - 1 - k) % LS_ZB_FRAMES];
}
int ls_zb_net_find(const ls_zb_watch_t *w, uint16_t pan, uint8_t ch)
{
    for (int i = 0; i < w->nnet; i++) if (w->net[i].pan == pan && w->net[i].ch == ch) return i;
    return -1;
}
int ls_zb_dev_find(const ls_zb_net_t *n, uint64_t a)
{
    for (int i = 0; i < n->ndev; i++) if (n->dev[i].addr == a || (a > 0xffff && n->dev[i].ext == a)) return i;
    return -1;
}
const char *ls_zb_stack_name(const ls_zb_net_t *n)
{
    return n->stack == LS_154_ZIGBEE ? "Zigbee" : n->stack == LS_154_THREAD ? "Thread" : n->stack == LS_154_6LOWPAN ? "6LoWPAN" : "802.15.4";
}
/* A better proof replaces a weaker one. */
static void proved(ls_zb_net_t *n, uint8_t stack)
{
    static const uint8_t SURE[] = { [LS_154_ZIGBEE] = 2, [LS_154_6LOWPAN] = 1, [LS_154_THREAD] = 3 };
    if (stack == LS_154_INTERPAN) stack = LS_154_ZIGBEE;
    if (stack < sizeof(SURE) && SURE[stack] > SURE[n->stack]) n->stack = stack;
    n->zigbee = n->stack == LS_154_ZIGBEE;
}

static ls_zb_net_t *net_for(ls_zb_watch_t *w, uint16_t pan, uint8_t ch, uint32_t ms)
{
    const int i = ls_zb_net_find(w, pan, ch);
    if (i >= 0) return &w->net[i];
    int at = w->nnet;
    if (at < LS_ZB_NETS) w->nnet++;
    else {                                  /* full: the one silent longest goes */
        at = 0;
        for (int k = 1; k < LS_ZB_NETS; k++) if (w->net[k].last_ms < w->net[at].last_ms) at = k;
    }
    ls_zb_net_t *n = &w->net[at];
    memset(n, 0, sizeof(*n));
    n->pan = pan;
    n->ch = ch;
    n->first_ms = ms;
    n->best_dbm = -128;
    return n;
}
static int dev_for(ls_zb_net_t *n, uint64_t a)
{
    const int i = ls_zb_dev_find(n, a);
    if (i >= 0) return i;
    if (n->ndev >= LS_ZB_DEVS) { n->more_devs++; return -1; }
    ls_zb_dev_t *d = &n->dev[n->ndev];
    memset(d, 0, sizeof(*d));
    d->addr = a;
    d->dbm = d->best_dbm = -128;
    if (a == 0) d->role = LS_ZB_COORDINATOR;
    return n->ndev++;
}
/* Two entries turned out to be one device: `keep` takes what `gone` had. */
static void joined(ls_zb_net_t *n, int keep, int gone)
{
    ls_zb_dev_t *d = &n->dev[keep];
    const ls_zb_dev_t *o = &n->dev[gone];
    if (!d->role) d->role = o->role;
    if (o->nsig && (o->last_ms > d->last_ms || !d->nsig)) { memcpy(d->sig, o->sig, sizeof(d->sig)); d->nsig = o->nsig; d->dbm = o->dbm; }
    if (o->last_ms > d->last_ms) d->last_ms = o->last_ms;
    if (o->best_dbm > d->best_dbm) d->best_dbm = o->best_dbm;
    d->heard |= o->heard;
    d->frames += o->frames;
    d->bytes += o->bytes;
    if (!d->counted && o->counted) { d->counted = true; d->ctr = o->ctr; d->ctr_ms = o->ctr_ms; d->ctr0 = o->ctr0; d->ctr0_ms = o->ctr0_ms; d->run0 = o->run0; d->run = o->run; }
    n->ndev--;
    memmove(&n->dev[gone], &n->dev[gone + 1], (size_t)(n->ndev - gone) * sizeof(n->dev[0]));
#define MOVED(x) (uint8_t)((x) == gone ? keep - (keep > gone) : (x) - ((x) > gone))
    int k = 0;
    for (int i = 0; i < n->nlink; i++) {
        ls_zb_link_t l = n->link[i];
        l.a = MOVED(l.a);
        l.b = MOVED(l.b);
        if (!l.to_all && l.a == l.b) continue;       /* with itself */
        int at = 0;
        while (at < k && (n->link[at].a != l.a || n->link[at].to_all != l.to_all || (!l.to_all && n->link[at].b != l.b))) at++;
        if (at == k) { n->link[k++] = l; continue; }
        n->link[at].frames += l.frames;
        if (l.last_ms > n->link[at].last_ms) n->link[at].last_ms = l.last_ms;
    }
#undef MOVED
    n->nlink = k;
}
/* A frame gave a device's short and long address together. */
static void same(ls_zb_net_t *n, uint64_t addr, uint64_t ext)
{
    if (BROADCAST(addr) || addr > 0xffff || !ext || ext == UINT64_MAX) return;
    const int a = ls_zb_dev_find(n, addr);
    int e = ls_zb_dev_find(n, ext);
    if (a >= 0 && a == e) return;
    if (e >= 0 && a < 0) {                           /* known by its long one only, or under an older short one */
        n->dev[e].addr = addr;
        n->dev[e].ext = ext;
        if (!addr) n->dev[e].role = LS_ZB_COORDINATOR;
        return;
    }
    const int d = a >= 0 ? a : dev_for(n, addr);
    if (d < 0) return;
    n->dev[d].ext = ext;
    if (e >= 0) joined(n, d, e);
}
static void is(ls_zb_net_t *n, uint64_t addr, ls_zb_role_t role)
{
    const int i = BROADCAST(addr) ? -1 : dev_for(n, addr);
    if (i >= 0 && n->dev[i].role == LS_ZB_UNKNOWN) n->dev[i].role = role;
}
/* Back, or further than the air could carry in the time: it restarted. */
static void counted(ls_zb_dev_t *d, uint32_t ctr, uint32_t ms)
{
    if (d->counted && ctr == d->ctr) return;         /* the same packet again */
    if (!d->counted || ctr < d->ctr || ctr - d->ctr > 100 + (ms - d->ctr_ms) / 4) {
        d->counted = true;
        d->ctr0 = ctr;
        d->ctr0_ms = ms;
        d->run = 0;
    }
    if (!d->run++) d->run0 = ctr;
    d->ctr = ctr;
    d->ctr_ms = ms;
}
int ls_zb_per_min(const ls_zb_dev_t *d)
{
    const uint32_t span = d->ctr_ms - d->ctr0_ms;
    if (!d->counted || span < 20000) return -1;
    return (int)(((uint64_t)(d->ctr - d->ctr0) * 60000u + span / 2) / span);
}
int ls_zb_heard(const ls_zb_dev_t *d)
{
    if (!d->run || d->ctr - d->run0 < 10) return -1;
    return (int)((uint64_t)d->run * 100u / (d->ctr - d->run0 + 1u));
}
void ls_zb_paused(ls_zb_watch_t *w)
{
    for (int i = 0; i < w->nnet; i++) for (int k = 0; k < w->net[i].ndev; k++) w->net[i].dev[k].run = 0;
}
static void sent(ls_zb_dev_t *d, uint32_t ms, int dbm, size_t len)
{
    d->heard = true;
    d->frames++;
    d->bytes += (uint32_t)len;
    d->last_ms = ms;
    if (dbm == LS_ZB_NO_DBM) return;
    d->dbm = (int8_t)dbm;
    if (dbm > d->best_dbm) d->best_dbm = (int8_t)dbm;
    d->sig[d->nsig++ % LS_ZB_SIG] = (int8_t)dbm;
    if (d->nsig >= 2 * LS_ZB_SIG) d->nsig -= LS_ZB_SIG;      /* stays full, keeps its place */
}
static void talked(ls_zb_net_t *n, int a, int b, bool all, uint32_t ms)
{
    if (a < 0 || (b < 0 && !all) || a == b) return;
    int at = -1, old = 0;
    for (int i = 0; i < n->nlink; i++) {
        const ls_zb_link_t *l = &n->link[i];
        if (l->a == a && l->to_all == all && (all || l->b == b)) { at = i; break; }
        if (l->last_ms < n->link[old].last_ms) old = i;
    }
    if (at < 0) {
        at = n->nlink < LS_ZB_LINKS ? n->nlink++ : old;
        n->link[at] = (ls_zb_link_t){ .a = (uint8_t)a, .b = (uint8_t)(all ? a : b), .to_all = all };
    }
    n->link[at].frames++;
    n->link[at].last_ms = ms;
}
static void green_power(ls_zb_watch_t *w, const ls_zb_frame_t *f)
{
    int at = 0;
    while (at < w->ngp && w->gp[at].id != f->h.gp_src) at++;
    if (at == w->ngp) {
        if (w->ngp < LS_ZB_GP) w->ngp++;
        else {
            at = 0;
            for (int k = 1; k < LS_ZB_GP; k++) if (w->gp[k].last_ms < w->gp[at].last_ms) at = k;
        }
        w->gp[at] = (ls_zb_gp_t){ .id = f->h.gp_src, .best_dbm = -128 };
    }
    ls_zb_gp_t *g = &w->gp[at];
    g->frames++;
    g->last_ms = f->ms;
    g->ch = f->ch;
    if (f->dbm != LS_ZB_NO_DBM && f->dbm > g->best_dbm) g->best_dbm = f->dbm;
}

void ls_zb_feed(ls_zb_watch_t *w, uint32_t ms, uint8_t ch, int dbm, bool fcs_ok, const uint8_t *psdu, size_t len)
{
    if (!w || !psdu || len > 127) return;
    if (dbm > 20) dbm = 20;
    if (dbm < -127) dbm = -127;
    w->serial++;
    w->total++;
    if (!fcs_ok) w->bad++;
    if (ch >= LS_ZB_CH_LO && ch <= LS_ZB_CH_HI) {
        ls_zb_chan_t *c = &w->chan[ch - LS_ZB_CH_LO];
        if (dbm != LS_ZB_NO_DBM && (c->best_dbm == LS_ZB_NO_DBM || dbm > c->best_dbm)) c->best_dbm = (int8_t)dbm;
        c->frames++;
        c->bad += !fcs_ok;
        c->last_ms = ms;
        c->air_us += ls_zb_air_us(len);
    }
    ls_zb_frame_t *f = &w->frame[w->head];
    w->head = (w->head + 1) % LS_ZB_FRAMES;
    if (w->nframe < LS_ZB_FRAMES) w->nframe++;
    memset(f, 0, sizeof(*f));
    f->ms = ms; f->ch = ch; f->len = (uint8_t)len; f->dbm = (int8_t)dbm; f->ok = fcs_ok; f->pan = 0xffff;
    memcpy(f->psdu, psdu, len);
    if (!fcs_ok || !ls_154_parse(psdu, len, &f->h)) return;
    f->parsed = true;
    const ls_154_header_t *h = &f->h;
    if (!h->dst.has_pan && !h->src.has_pan) return;
    /* one that asks to join has no network yet: the one it asks */
    f->pan = h->src.has_pan && h->src.pan != 0xffff ? h->src.pan : h->dst.has_pan ? h->dst.pan : 0xffff;
    if (h->kind == LS_154_GREEN_POWER) { green_power(w, f); return; }
    if (h->type == LS_ZB_ACK || f->pan == 0xffff) return;       /* names no network */

    ls_zb_net_t *n = net_for(w, f->pan, ch, ms);
    n->frames++;
    n->bytes += (uint32_t)len;
    n->last_ms = ms;
    n->air_us += ls_zb_air_us(len);
    n->kind[h->type]++;
    if (dbm != LS_ZB_NO_DBM && dbm > n->best_dbm) n->best_dbm = (int8_t)dbm;
    proved(n, h->kind);
    if (h->security || h->nwk_security) n->sealed = true;
    else if (h->type == LS_ZB_DATA) n->open_seen = true;

    /* Who is who first: a device can turn out to be one already known. The
       network's seal carries the long address of the hop's sender. */
    const bool sealed_hop = h->has_aux && h->aux_key_id == 1;
    if (h->src.addr_len == 2 && sealed_hop && h->has_aux_src) same(n, h->src.addr, h->aux_src);
    if (h->has_nwk_src_ext) same(n, h->nwk_src, h->nwk_src_ext);
    if (h->has_nwk_dst_ext) same(n, h->nwk_dst, h->nwk_dst_ext);
    if (h->has_cmd && h->cmd == LS_154_CMD_ASSOC_RSP && !h->assoc_status && h->dst.addr_len == 8) same(n, h->assoc_addr, h->dst.addr);

    /* The MAC addresses are the hop heard: who sent it, to whom. The network
       ones are the ends: the packet's maker and where it is going. */
    const int src = h->src.addr_len ? dev_for(n, h->src.addr) : -1;
    const bool mac_all = !h->dst.addr_len || (h->dst.addr_len == 2 && BROADCAST(h->dst.addr));
    const int dst = mac_all ? -1 : dev_for(n, h->dst.addr);
    if (src >= 0) sent(&n->dev[src], ms, dbm, len);
    if (src >= 0 && sealed_hop) counted(&n->dev[src], h->aux_counter, ms);
    if (h->has_nwk) {
        const int from = dev_for(n, h->nwk_src), to = BROADCAST(h->nwk_dst) ? -1 : dev_for(n, h->nwk_dst);
        if (from >= 0) {
            /* passed on: the sender of this hop is not the packet's maker */
            if (src >= 0 && from != src && h->src.addr_len == 2 && n->dev[src].role != LS_ZB_COORDINATOR) n->dev[src].role = LS_ZB_ROUTER;
            talked(n, from, to, to < 0, ms);
        }
        if (h->nwk_from_end_device) is(n, h->nwk_src, LS_ZB_END);
    } else talked(n, src, dst, mac_all, ms);

    if (h->has_cmd && h->cmd == LS_154_CMD_DATA_REQ && h->src.addr_len) {
        is(n, h->src.addr, LS_ZB_END);
        if (h->dst.addr_len) is(n, h->dst.addr, LS_ZB_ROUTER);      /* its parent */
    }
    if (h->has_cmd && h->cmd == LS_154_CMD_ASSOC_REQ && h->src.addr_len) is(n, h->src.addr, h->assoc_caps & 2 ? LS_ZB_ROUTER : LS_ZB_END);
    if (h->has_beacon) {
        n->beacon = true;
        n->joinable = h->permit_join;
        if (h->src.addr_len) is(n, h->src.addr, h->pan_coordinator ? LS_ZB_COORDINATOR : LS_ZB_ROUTER);
        if (h->has_epid) {
            n->ext_pan = h->epid;
            n->profile = h->stack_profile;
            memcpy(n->name, h->name, sizeof(n->name));
        }
    }
}

void ls_zb_addr(uint64_t a, uint8_t len, char *out, size_t n)
{
    if (len == 2) { if (BROADCAST(a)) snprintf(out, n, "all"); else snprintf(out, n, "%04X", (unsigned)(a & 0xffff)); }
    else if (len == 8) snprintf(out, n, "%08lX%08lX", (unsigned long)(a >> 32), (unsigned long)(a & 0xffffffffu));
    else snprintf(out, n, "-");
}
static const char *command(uint8_t c)
{
    static const char *const N[] = { "", "asks to join", "join answer", "leaves", "asks its parent for data", "two networks, one number",
                                     "lost its parent", "asks who is there", "coordinator moved", "slot request" };
    return c && c < sizeof(N) / sizeof(N[0]) ? N[c] : "command";
}
static const char *what(const ls_zb_frame_t *f)
{
    if (!f->ok) return "damaged";
    if (!f->parsed) return "not 802.15.4 as we know it";
    switch (f->h.type) {
    case LS_ZB_BEACON: return "beacon";
    case LS_ZB_ACK: return "got it";
    case LS_ZB_CMD: return f->h.has_cmd ? command(f->h.cmd) : "command, encrypted";
    default: break;
    }
    if (f->h.kind == LS_154_GREEN_POWER) return "Green Power";
    if (f->h.kind == LS_154_INTERPAN) return "Touchlink, device to device";
    if (f->h.kind == LS_154_THREAD) return "Thread link message";
    if (f->h.has_nwk) return f->h.nwk_type == 1 ? f->h.nwk_security ? "network command, sealed" : "network command" : f->h.nwk_security ? "data, encrypted" : "data, in the clear";
    return f->h.security ? "data, encrypted" : f->h.body + 2 >= f->len ? "empty, no data waiting" : "data, in the clear";
}
/* An address for a line of text: a long one by its last four digits. */
static void brief(uint64_t a, uint8_t len, char *out, size_t n)
{
    if (len == 8) snprintf(out, n, "..%04X", (unsigned)(a & 0xffff)); else ls_zb_addr(a, len, out, n);
}
void ls_zb_line(const ls_zb_frame_t *f, char *out, size_t n)
{
    char s[20], d[20];
    if (!f->parsed) { snprintf(out, n, "%u bytes, %s", f->len, what(f)); return; }
    if (f->h.type == LS_ZB_ACK) { snprintf(out, n, "got number %u", f->h.seq); return; }
    if (f->h.kind == LS_154_GREEN_POWER) { snprintf(out, n, "%08lX > all  %s", (unsigned long)f->h.gp_src, what(f)); return; }
    if (f->h.has_nwk) { ls_zb_addr(f->h.nwk_src, 2, s, sizeof(s)); ls_zb_addr(f->h.nwk_dst, 2, d, sizeof(d)); }
    else { brief(f->h.src.addr, f->h.src.addr_len, s, sizeof(s)); brief(f->h.dst.addr, f->h.dst.addr_len, d, sizeof(d)); }
    if (f->h.type == LS_ZB_BEACON) snprintf(out, n, "%s  %s", s, what(f));
    else snprintf(out, n, "%s > %s  %s", s, d, what(f));
}

int ls_zb_explain(const ls_zb_frame_t *f, ls_zb_field_t *out, int max)
{
    int n = 0;
    char s[20], d[20];
#define ROW(label, ...) do { if (n < max) { snprintf(out[n].name, sizeof(out[n].name), "%s", label); \
        snprintf(out[n].value, sizeof(out[n].value), __VA_ARGS__); n++; } } while (0)
    ROW("WHAT", "%s", what(f));
    if (!f->parsed) { ROW("LENGTH", "%u bytes", f->len); return n; }
    const ls_154_header_t *h = &f->h;
    if (h->type == LS_ZB_ACK) { ROW("ANSWERS", "frame number %u", h->seq); return n; }
    if (f->pan != 0xffff) ROW("NETWORK", "%04X", f->pan);
    if (h->src.addr_len) { ls_zb_addr(h->src.addr, h->src.addr_len, s, sizeof(s)); ROW("SENT BY", "%s", s); }
    ls_zb_addr(h->dst.addr, h->dst.addr_len, d, sizeof(d));
    if (h->dst.addr_len) ROW("TO", "%s%s", d, h->ack_request ? ", wants an answer" : "");
    if (h->kind == LS_154_GREEN_POWER) ROW("SWITCH", "or sensor %08lX, in no network", (unsigned long)h->gp_src);
    if (h->has_seq) ROW("NUMBER", "%u%s", h->seq, h->pending ? ", more is waiting" : "");
    if (h->has_nwk) {
        ls_zb_addr(h->nwk_src, 2, s, sizeof(s)); ls_zb_addr(h->nwk_dst, 2, d, sizeof(d));
        ROW("MADE BY", "%s%s", s, h->src.addr_len == 2 && h->src.addr != h->nwk_src ? ", passed on" : "");
        ROW("GOING TO", "%s", d);
        ROW("HOPS LEFT", "%u", h->radius);
        ROW("PACKET", "number %u", h->nwk_seq);
        if (h->has_nwk_src_ext) { ls_zb_addr(h->nwk_src_ext, 8, s, sizeof(s)); ROW("LONG NAME", "%s", s); }
        if (h->has_aux) ROW("SEAL", "counter %lu", (unsigned long)h->aux_counter);
        if (h->has_aux && h->aux_key_id == 1) ROW("KEY", "the network's, number %u", h->aux_key_seq);
    }
    if (h->has_beacon) {
        ROW("JOINING", h->permit_join ? "open: devices may join" : "closed");
        if (h->has_epid) {
            if (h->kind == LS_154_THREAD) ROW("THREAD", "%s", h->name);
            else ROW("ZIGBEE", "%s, %d hops from the hub", h->stack_profile == 2 ? "PRO" : "older", h->depth);
            ls_zb_addr(h->epid, 8, s, sizeof(s));
            ROW("LONG NAME", "%s", s);
        }
    }
    ROW("ON AIR", "%.1f ms, %u bytes", ls_zb_air_us(f->len) / 1000.0, f->len);
#undef ROW
    return n;
}
