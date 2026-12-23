#include "ls_zb_watch.h"

#include <stdio.h>
#include <string.h>

#define NWK_SECURED 0x0200u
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
int ls_zb_net_find(const ls_zb_watch_t *w, uint16_t pan)
{
    for (int i = 0; i < w->nnet; i++) if (w->net[i].pan == pan) return i;
    return -1;
}

static ls_zb_net_t *net_for(ls_zb_watch_t *w, uint16_t pan, uint32_t ms)
{
    const int i = ls_zb_net_find(w, pan);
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
    n->first_ms = ms;
    n->best_dbm = -128;
    return n;
}
static int dev_for(ls_zb_net_t *n, uint64_t a)
{
    for (int i = 0; i < n->ndev; i++) if (n->dev[i].addr == a) return i;
    if (n->ndev >= LS_ZB_DEVS) { n->more_devs++; return -1; }
    ls_zb_dev_t *d = &n->dev[n->ndev];
    memset(d, 0, sizeof(*d));
    d->addr = a;
    d->dbm = d->best_dbm = -128;
    if (a == 0) d->role = LS_ZB_COORDINATOR;
    return n->ndev++;
}
static void sent(ls_zb_dev_t *d, uint32_t ms, int dbm, size_t len)
{
    d->heard = true;
    d->frames++;
    d->bytes += (uint32_t)len;
    d->last_ms = ms;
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
static bool nwk_sealed(const ls_zb_frame_t *f)
{
    return f->h.has_nwk && (ls_154_le16(f->psdu + f->h.body) & NWK_SECURED);
}
/* Past the fixed eight bytes of the network header: the long addresses it
   may carry and a source route. Answers where the seal or the payload starts,
   0 when the frame ends first. */
static size_t nwk_end(const ls_zb_frame_t *f, uint64_t *src_ext)
{
    const uint16_t fc = ls_154_le16(f->psdu + f->h.body);
    const size_t end = f->len - 2u;
    size_t at = f->h.body + 8u;
    if (fc & 0x0800) at += 8;
    if (fc & 0x1000) {
        if (at + 8 > end) return 0;
        if (src_ext) for (int i = 0; i < 8; i++) *src_ext |= (uint64_t)f->psdu[at + (size_t)i] << (8 * i);
        at += 8;
    }
    if (fc & 0x0400) { if (at + 2 > end) return 0; at += 2 + 2u * f->psdu[at]; }
    return at <= end ? at : 0;
}
/* A beacon's own part: superframe word, then (non beacon-enabled networks
   have both empty) GTS and pending lists, then the network's payload. */
static const uint8_t *beacon_payload(const ls_zb_frame_t *f, size_t *left)
{
    size_t at = f->h.body, end = f->len - 2u;
    if (at + 4 > end) return NULL;
    at += 2;
    const uint8_t gts = f->psdu[at++] & 7;
    if (gts) at += 1 + 3u * gts;
    if (at >= end) return NULL;
    const uint8_t pend = f->psdu[at++];
    at += 2u * (pend & 7) + 8u * ((pend >> 4) & 7);
    if (at > end) return NULL;
    *left = end - at;
    return f->psdu + at;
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
        if (!c->frames || dbm > c->best_dbm) c->best_dbm = (int8_t)dbm;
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
    f->pan = h->src.has_pan ? h->src.pan : h->dst.pan;
    if (h->type == LS_ZB_ACK || f->pan == 0xffff) return;       /* names no network */

    ls_zb_net_t *n = net_for(w, f->pan, ms);
    n->ch = ch;
    n->frames++;
    n->bytes += (uint32_t)len;
    n->last_ms = ms;
    n->air_us += ls_zb_air_us(len);
    n->kind[h->type]++;
    if (dbm > n->best_dbm) n->best_dbm = (int8_t)dbm;
    if (h->has_nwk) n->zigbee = true;
    if (h->security || nwk_sealed(f)) n->sealed = true;
    else if (h->type == LS_ZB_DATA) n->open_seen = true;

    /* The MAC addresses are the hop heard: who sent it, to whom. The network
       ones are the ends: the packet's maker and where it is going. */
    const int src = h->src.addr_len ? dev_for(n, h->src.addr) : -1;
    const bool mac_all = !h->dst.addr_len || (h->dst.addr_len == 2 && BROADCAST(h->dst.addr));
    const int dst = mac_all ? -1 : dev_for(n, h->dst.addr);
    if (src >= 0) sent(&n->dev[src], ms, dbm, len);
    if (h->has_nwk) {
        const int from = dev_for(n, h->nwk_src), to = BROADCAST(h->nwk_dst) ? -1 : dev_for(n, h->nwk_dst);
        if (from >= 0) {
            uint64_t ext = 0;
            if (nwk_end(f, &ext) && ext) n->dev[from].ext = ext;
            /* passed on: the sender of this hop is not the packet's maker */
            if (src >= 0 && from != src && h->src.addr_len == 2 && n->dev[src].role != LS_ZB_COORDINATOR) n->dev[src].role = LS_ZB_ROUTER;
            talked(n, from, to, to < 0, ms);
        }
    } else talked(n, src, dst, mac_all, ms);

    if (h->type == LS_ZB_CMD && !h->security && h->body + 3u <= len) {
        const uint8_t cmd = psdu[h->body];
        if (cmd == 4 && src >= 0 && n->dev[src].role == LS_ZB_UNKNOWN) n->dev[src].role = LS_ZB_END;
    }
    if (h->type == LS_ZB_BEACON && h->body + 4u <= len) {
        const uint16_t sf = ls_154_le16(psdu + h->body);
        n->beacon = true;
        n->joinable = (sf & 0x8000) != 0;
        if (src >= 0 && n->dev[src].role == LS_ZB_UNKNOWN) n->dev[src].role = sf & 0x4000 ? LS_ZB_COORDINATOR : LS_ZB_ROUTER;
        size_t left = 0;
        const uint8_t *p = beacon_payload(f, &left);
        if (p && left >= 15 && p[0] == 0) {                      /* protocol 0: a Zigbee network's own */
            n->zigbee = true;
            n->profile = p[1] & 15;
            n->ext_pan = 0;
            for (int i = 0; i < 8; i++) n->ext_pan |= (uint64_t)p[3 + i] << (8 * i);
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
    case LS_ZB_CMD: return f->h.security || f->h.body + 3 > f->len ? "command, encrypted" : command(f->psdu[f->h.body]);
    default: break;
    }
    if (f->h.has_nwk) return f->h.nwk_type == 1 ? nwk_sealed(f) ? "network command, sealed" : "network command" : nwk_sealed(f) ? "data, encrypted" : "data, in the clear";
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
    if (h->has_seq) ROW("NUMBER", "%u%s", h->seq, h->pending ? ", more is waiting" : "");
    if (h->has_nwk) {
        ls_zb_addr(h->nwk_src, 2, s, sizeof(s)); ls_zb_addr(h->nwk_dst, 2, d, sizeof(d));
        ROW("MADE BY", "%s%s", s, h->src.addr_len == 2 && h->src.addr != h->nwk_src ? ", passed on" : "");
        ROW("GOING TO", "%s", d);
        ROW("HOPS LEFT", "%u", h->radius);
        ROW("PACKET", "number %u", h->nwk_seq);
        uint64_t ext = 0;
        const size_t at = nwk_end(f, &ext);
        if (ext) { ls_zb_addr(ext, 8, s, sizeof(s)); ROW("LONG NAME", "%s", s); }
        if (nwk_sealed(f) && at && at + 5 < f->len) ROW("SEAL", "counter %lu", (unsigned long)(ls_154_le16(f->psdu + at + 1) | ((uint32_t)ls_154_le16(f->psdu + at + 3) << 16)));
    }
    if (h->type == LS_ZB_BEACON && h->body + 4u <= f->len) {
        const uint16_t sf = ls_154_le16(f->psdu + h->body);
        ROW("JOINING", sf & 0x8000 ? "open: devices may join" : "closed");
        size_t left = 0;
        const uint8_t *p = beacon_payload(f, &left);
        if (p && left >= 15 && p[0] == 0) {
            uint64_t x = 0;
            for (int i = 0; i < 8; i++) x |= (uint64_t)p[3 + i] << (8 * i);
            ls_zb_addr(x, 8, s, sizeof(s));
            ROW("ZIGBEE", "%s, %d hops from the hub", (p[1] & 15) == 2 ? "PRO" : "older", (p[2] >> 3) & 15);
            ROW("LONG NAME", "%s", s);
        }
    }
    ROW("ON AIR", "%.1f ms, %u bytes", ls_zb_air_us(f->len) / 1000.0, f->len);
#undef ROW
    return n;
}
