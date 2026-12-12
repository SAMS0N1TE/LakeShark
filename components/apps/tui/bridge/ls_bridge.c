#include "ls_bridge.h"
#include "ls_bridge_region.h"
#include <stdio.h>
#include <string.h>

void lsb_init(lsb_t *b)
{
    memset(b, 0, sizeof(*b));
    b->lim.burst = 3;
    b->lim.refill_ms = 20000;
    b->lim.duty_share_pct = 50;
    b->lim.seen_ms = 600000;
    for (int d = 0; d < 2; d++) {
        b->link[d].max_text = LSB_TEXT - 1;
        b->link[d].duty_pct = 100;
    }
}

static int other(int net) { return net == LSB_MC ? LSB_MT : LSB_MC; }

static int find_pair(const lsb_t *b, uint8_t mt_chan, uint8_t mc_chan)
{
    for (int i = 0; i < b->npair; i++)
        if (b->pair[i].mt_chan == mt_chan && b->pair[i].mc_chan == mc_chan) return i;
    return -1;
}

bool lsb_pair(lsb_t *b, uint8_t mt_chan, uint8_t mc_chan, bool on)
{
    const int at = find_pair(b, mt_chan, mc_chan);
    if (!on) {
        if (at < 0) return false;
        memmove(&b->pair[at], &b->pair[at + 1], (size_t)(b->npair - at - 1) * sizeof(b->pair[0]));
        b->npair--;
        if (!b->npair) b->armed = false;
        return true;
    }
    if (at >= 0) return true;
    for (int i = 0; i < b->npair; i++)
        if (b->pair[i].mt_chan == mt_chan || b->pair[i].mc_chan == mc_chan) return false;
    if (b->npair >= LSB_PAIRS) return false;
    b->pair[b->npair++] = (lsb_pair_t){ .mc_chan = mc_chan, .mt_chan = mt_chan };
    return true;
}

bool lsb_paired(const lsb_t *b, uint8_t net, uint8_t chan, uint8_t *to)
{
    for (int i = 0; i < b->npair; i++) {
        const lsb_pair_t *p = &b->pair[i];
        if (net == LSB_MC && p->mc_chan == chan) { if (to) *to = p->mt_chan; return true; }
        if (net == LSB_MT && p->mt_chan == chan) { if (to) *to = p->mc_chan; return true; }
    }
    return false;
}

void lsb_link(lsb_t *b, int net, const lsb_link_t *l)
{
    if (net != LSB_MC && net != LSB_MT) return;
    b->link[net] = *l;
    if (!b->link[net].max_text || b->link[net].max_text > LSB_TEXT - 1) b->link[net].max_text = LSB_TEXT - 1;
    if (!b->link[net].duty_pct || b->link[net].duty_pct > 100) b->link[net].duty_pct = 100;
    if (!l->tx_on) b->armed = false;
}

const char *lsb_arm(lsb_t *b, bool on, uint32_t now)
{
    if (!on) { b->armed = false; return NULL; }
    if (!b->npair) return "pair a channel first";
    if (!b->link[LSB_MC].tx_on) return "MeshCore TX is off";
    if (!b->link[LSB_MT].tx_on) return "MESHTASTIC TX is off";
    if (!b->armed) {
        memset(&b->n, 0, sizeof(b->n));
        for (int d = 0; d < 2; d++) {
            b->rate[d].tokens = b->lim.burst;
            b->rate[d].refill_at = now;
        }
    }
    b->armed = true;
    return NULL;
}

uint32_t lsb_hash(uint8_t net, const char *from, const char *text)
{
    uint32_t h = (2166136261u ^ net) * 16777619u;
    for (const char *c = from ? from : ""; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    h = (h ^ 0x1Fu) * 16777619u;
    for (const char *c = text ? text : ""; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    return h ? h : 1;
}

static const char *tag_at(const char *text, int *net, char *from, int cap)
{
    while (*text == ' ') text++;
    if (text[0] != '[' || text[1] != 'M' || (text[2] != 'C' && text[2] != 'T') || text[3] != ' ') return NULL;
    const char *end = strchr(text + 4, ']');
    if (!end || end == text + 4 || end - (text + 4) > 24 || end[1] != ' ') return NULL;
    if (from && cap > 0) snprintf(from, (size_t)cap, "%.*s", (int)(end - (text + 4)), text + 4);
    if (net) *net = text[2] == 'C' ? LSB_MC : LSB_MT;
    return end + 2;
}

const char *lsb_tagged(const char *text, int *net, char *from, int cap)
{
    if (!text) return NULL;
    const char *r = tag_at(text, net, from, cap);
    if (r) return r;
    const char *colon = strstr(text, ": ");
    if (!colon || colon - text > 32) return NULL;
    return tag_at(colon + 2, net, from, cap);
}

static int utf8_cut(const char *s, int n)
{
    while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    return n;
}

int lsb_tag(char *out, int cap, int src_net, const char *from, const char *text)
{
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    char name[LSB_NAME + 1];
    int k = 0;
    for (const char *c = from ? from : ""; *c; c++) {
        const uint8_t u = (uint8_t)*c;
        const int need = u >= 0xF0 ? 4 : u >= 0xE0 ? 3 : u >= 0xC0 ? 2 : 1;
        if ((u & 0xC0) != 0x80 && k + need > LSB_NAME) break;
        const char ch = *c == '[' ? '(' : *c == ']' ? ')' : *c;
        if (ch == ' ' && (k == 0 || name[k - 1] == ' ')) continue;
        name[k++] = ch;
    }
    while (k > 0 && name[k - 1] == ' ') k--;
    name[k] = 0;
    if (!k) snprintf(name, sizeof(name), "?");
    const int head = snprintf(out, (size_t)cap, "[%s %s] ", src_net == LSB_MC ? "MC" : "MT", name);
    if (head < 0 || head >= cap - 1) { out[0] = 0; return 0; }
    const int len = (int)strlen(text ? text : "");
    if (head + len < cap) {
        memcpy(out + head, text, (size_t)len + 1);
        return head + len;
    }
    int keep = utf8_cut(text, cap - 1 - head - 3);
    if (keep < 0) keep = 0;
    memcpy(out + head, text, (size_t)keep);
    memcpy(out + head + keep, "...", 4);
    return head + keep + 3;
}

static bool seen(const lsb_t *b, uint32_t h, uint32_t now)
{
    for (int i = 0; i < LSB_SEEN; i++)
        if (b->seen[i].hash == h && now - b->seen[i].at < b->lim.seen_ms) return true;
    return false;
}

static void remember(lsb_t *b, uint32_t h, uint32_t now)
{
    for (int i = 0; i < LSB_SEEN; i++)
        if (b->seen[i].hash == h) { b->seen[i].at = now; return; }
    b->seen[b->seen_head] = (lsb_seen_t){ .hash = h, .at = now };
    b->seen_head = (uint8_t)((b->seen_head + 1) % LSB_SEEN);
}

static void refill(lsb_t *b, int d, uint32_t now)
{
    lsb_rate_t *r = &b->rate[d];
    if (!b->lim.refill_ms) { r->tokens = b->lim.burst; r->refill_at = now; return; }
    const uint32_t k = (now - r->refill_at) / b->lim.refill_ms;
    if (!k) return;
    const uint32_t t = r->tokens + k;
    if (t >= b->lim.burst) { r->tokens = b->lim.burst; r->refill_at = now; }
    else { r->tokens = (uint16_t)t; r->refill_at += k * b->lim.refill_ms; }
}

uint32_t lsb_budget_ms(const lsb_t *b, int net)
{
    if (net != LSB_MC && net != LSB_MT) return 0;
    return (uint32_t)(3600000ull * b->link[net].duty_pct * b->lim.duty_share_pct / 10000u);
}

uint32_t lsb_used_ms(const lsb_t *b, int net, uint32_t now)
{
    if (net != LSB_MC && net != LSB_MT) return 0;
    const uint32_t m = now / 60000u;
    uint32_t sum = 0;
    for (int i = 0; i < LSB_MINUTES; i++)
        if (m - b->rate[net].air_min[i] < LSB_MINUTES) sum += b->rate[net].air[i];
    return sum;
}

static void charge(lsb_t *b, int d, uint32_t air, uint32_t now)
{
    const uint32_t m = now / 60000u;
    lsb_rate_t *r = &b->rate[d];
    const int s = (int)(m % LSB_MINUTES);
    if (r->air_min[s] != m) { r->air_min[s] = m; r->air[s] = 0; }
    r->air[s] += air;
}

lsb_verdict_t lsb_offer(lsb_t *b, const lsb_in_t *in, uint32_t now, lsb_out_t *out)
{
    if (!b->armed) return LSB_OFF;
    if (!in || (in->net != LSB_MC && in->net != LSB_MT) || in->dm || in->mine || !in->text || !in->text[0]) return LSB_SKIP;
    uint8_t to_chan;
    if (!lsb_paired(b, in->net, in->chan, &to_chan)) return LSB_SKIP;
    const int src = in->net, dst = other(src);
    char who[32];
    int tnet = src;
    const char *rest = lsb_tagged(in->text, &tnet, who, sizeof(who));
    if (rest) {
        remember(b, lsb_hash((uint8_t)tnet, who, rest), now);
        b->n.dropped[src]++;
        return LSB_DROP_TAG;
    }
    const uint32_t h = lsb_hash((uint8_t)src, in->from, in->text);
    if (seen(b, h, now)) { b->n.dropped[src]++; return LSB_DROP_SEEN; }
    const lsb_link_t *l = &b->link[dst];
    if (!l->tx_on) { b->armed = false; return LSB_OFF; }
    lsb_out_t o = { .net = (uint8_t)dst, .chan = to_chan };
    const int cap = l->max_text + 1 < (int)sizeof(o.text) ? l->max_text + 1 : (int)sizeof(o.text);
    const int len = lsb_tag(o.text, cap, src, in->from, in->text);
    if (!len) { b->n.dropped[src]++; return LSB_DROP_TAG; }
    o.airtime_ms = mt_scan_airtime_ms(l->bw_hz, l->sf, l->cr, l->preamble, len + l->overhead);
    refill(b, dst, now);
    if (!b->rate[dst].tokens) { b->n.limited[src]++; return LSB_LIMIT_RATE; }
    if (lsb_used_ms(b, dst, now) + o.airtime_ms > lsb_budget_ms(b, dst)) { b->n.limited[src]++; return LSB_LIMIT_DUTY; }
    b->rate[dst].tokens--;
    charge(b, dst, o.airtime_ms, now);
    remember(b, h, now);
    b->n.relayed[src]++;
    if (out) *out = o;
    return LSB_RELAY;
}

void lsb_unsent(lsb_t *b, const lsb_out_t *out, uint32_t now)
{
    if (!out || (out->net != LSB_MC && out->net != LSB_MT)) return;
    const int dst = out->net, src = other(dst);
    if (b->n.relayed[src]) b->n.relayed[src]--;
    b->n.dropped[src]++;
    if (b->rate[dst].tokens < b->lim.burst) b->rate[dst].tokens++;
    const uint32_t m = now / 60000u;
    lsb_rate_t *r = &b->rate[dst];
    const int s = (int)(m % LSB_MINUTES);
    if (r->air_min[s] == m) r->air[s] = r->air[s] > out->airtime_ms ? r->air[s] - out->airtime_ms : 0;
}

const char *lsb_verdict_name(lsb_verdict_t v)
{
    static const char *const N[] = { "relayed", "off", "not paired", "dropped: tagged", "dropped: seen",
                                     "limited: rate", "limited: duty" };
    return (unsigned)v < sizeof(N) / sizeof(N[0]) ? N[v] : "?";
}
