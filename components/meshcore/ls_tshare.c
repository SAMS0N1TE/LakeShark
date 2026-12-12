#include "ls_tshare.h"

#include <string.h>

uint32_t ls_tshare_loss_us(uint32_t preamble_us, uint32_t detect_us, uint32_t away_us)
{
    const int64_t l = (int64_t)away_us + 2 * (int64_t)detect_us - (int64_t)preamble_us;
    return l > 0 ? (uint32_t)l : 0;
}

void ls_tshare_plan(const ls_lora_cfg_t *mc, const ls_lora_cfg_t *mt, uint32_t hop_us, uint8_t detect_syms,
                    ls_tshare_plan_t *out)
{
    const ls_lora_cfg_t *c[LS_TSHARE_SLOTS] = { mc, mt };
    int32_t k[LS_TSHARE_SLOTS], lo[LS_TSHARE_SLOTS];
    if (!detect_syms) detect_syms = LS_TSHARE_DETECT_SYMS;
    for (int i = 0; i < LS_TSHARE_SLOTS; i++) {
        const uint32_t ts = ls_tshare_symbol_us(c[i]), pre = ts * (c[i] ? c[i]->preamble : 0), det = ts * detect_syms;
        k[i] = (int32_t)(2u * hop_us + LS_TSHARE_STEP_US + 2u * det) - (int32_t)pre;
        lo[i] = (int32_t)(det + ts);
        out->wait_us[i] = pre + 12u * ts;
        out->hold_us[i] = ls_tshare_toa_us(c[i], 255) + 4u * ts;
    }
    int32_t l = lo[0] + k[1];
    if (lo[1] + k[0] > l) l = lo[1] + k[0];
    if (l < 0) l = 0;
    for (int i = 0; i < LS_TSHARE_SLOTS; i++) {
        const int32_t d = l - k[i ^ 1];
        out->dwell_us[i] = d > (int32_t)LS_TSHARE_MAX_DWELL_US ? LS_TSHARE_MAX_DWELL_US : (uint32_t)d;
    }
    const uint32_t cyc = out->dwell_us[0] + out->dwell_us[1] + 2u * hop_us;
    for (int i = 0; i < LS_TSHARE_SLOTS; i++) {
        const int32_t m = (int32_t)out->dwell_us[i ^ 1] + k[i];
        out->expect_pm[i] = (uint16_t)(1000u - (m <= 0 ? 0u : (uint32_t)m >= cyc ? 1000u : (uint32_t)m * 1000u / cyc));
    }
    out->detect_syms = detect_syms;
}

void ls_tshare_begin(ls_tshare_t *s, uint8_t mode, uint8_t slot, int64_t now)
{
    const ls_tshare_plan_t plan = s->plan;
    memset(s, 0, sizeof(*s));
    s->plan = plan;
    s->mode = mode;
    s->slot = slot < LS_TSHARE_SLOTS ? slot : LS_TSHARE_MC;
    s->since = s->began = now;
    s->st[s->slot].visits = 1;
}

uint8_t ls_tshare_target(const ls_tshare_t *s)
{
    if (s->mode == LS_TSHARE_PIN_MC) return LS_TSHARE_MC;
    if (s->mode == LS_TSHARE_PIN_MT) return LS_TSHARE_MT;
    return (uint8_t)(s->slot ^ 1);
}

ls_tshare_act_t ls_tshare_step(ls_tshare_t *s, int64_t now, int flags)
{
    if (s->mode == LS_TSHARE_OFF) return LS_TSHARE_STAY;
    if (flags < 0) flags = 0;
    if (flags & LS_LORA_END) return LS_TSHARE_FETCH;
    if (!s->spent && (flags & (LS_LORA_PREAMBLE | LS_LORA_HEADER))) {
        if (!s->holding) {
            s->holding = 1;
            s->hold_until = now + s->plan.wait_us[s->slot];
            s->st[s->slot].holds++;
        }
        if ((flags & LS_LORA_HEADER) && s->holding == 1) {
            s->holding = 2;
            s->hold_until = now + s->plan.hold_us[s->slot];
        }
    }
    if (s->holding) {
        if (now < s->hold_until) return LS_TSHARE_STAY;
        s->holding = 0;
        s->spent = 1;
        s->st[s->slot].lost++;
    }
    if (s->mode == LS_TSHARE_ON)
        return now - s->since >= (int64_t)s->plan.dwell_us[s->slot] ? LS_TSHARE_HOP : LS_TSHARE_STAY;
    return ls_tshare_target(s) == s->slot ? LS_TSHARE_STAY : LS_TSHARE_HOP;
}

void ls_tshare_at(ls_tshare_t *s, uint8_t slot, int64_t now)
{
    if (now > s->since) s->st[s->slot].on_us += (uint64_t)(now - s->since);
    s->slot = slot < LS_TSHARE_SLOTS ? slot : LS_TSHARE_MC;
    s->since = now;
    s->holding = 0;
    s->spent = 0;
    s->st[s->slot].visits++;
}

void ls_tshare_hopped(ls_tshare_t *s, int64_t now, bool ok)
{
    if (ok) {
        ls_tshare_at(s, ls_tshare_target(s), now);
        return;
    }
    s->hop_fail++;
    s->since = now;
}

void ls_tshare_got(ls_tshare_t *s, int n)
{
    if (n > 0) s->st[s->slot].frames++;
    else if (n < 0) s->st[s->slot].bad++;
    s->holding = 0;
    s->spent = 0;
}

bool ls_tshare_holding(const ls_tshare_t *s) { return s->holding != 0; }

uint32_t ls_tshare_permille(const ls_tshare_t *s, uint8_t slot, int64_t now)
{
    if (slot >= LS_TSHARE_SLOTS || now <= s->began) return 0;
    uint64_t on = s->st[slot].on_us;
    if (slot == s->slot) on += (uint64_t)(now - s->since);
    return (uint32_t)((on * 1000u) / (uint64_t)(now - s->began));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool ls_tshare_mt_header(const uint8_t *b, int n, ls_tshare_mt_hdr_t *h)
{
    if (!b || !h || n < 16) return false;
    h->dest = le32(b);
    h->from = le32(b + 4);
    h->id = le32(b + 8);
    h->hop_limit = (uint8_t)(b[12] & 7u);
    h->want_ack = (uint8_t)((b[12] >> 3) & 1u);
    h->hop_start = (uint8_t)((b[12] >> 5) & 7u);
    h->chash = b[13];
    return h->from != 0 && h->from != 0xFFFFFFFFu;
}

bool ls_tshare_mc_frame(const uint8_t *b, int n, uint32_t *from, uint32_t *id, uint8_t *type)
{
    if (!b || n < 2) return false;
    const uint8_t route = b[0] & 3u;
    const int po = route == 0 || route == 3 ? 5 : 1;
    if (po >= n) return false;
    const int at = po + 1 + (b[po] & 63) * ((b[po] >> 6) + 1);
    if (at > n) return false;
    const uint8_t t = (uint8_t)((b[0] >> 2) & 15u);
    uint32_t h = 2166136261u ^ t;
    for (int i = at; i < n; i++) h = (h ^ b[i]) * 16777619u;
    if (id) *id = h;
    if (from) *from = t == 4 && n - at >= 4 ? le32(b + at) : 0;
    if (type) *type = t;
    return true;
}

bool ls_tshare_log_add(ls_tshare_log_t *l, const ls_tshare_rec_t *r)
{
    if (!l || !r || r->net >= LS_TSHARE_SLOTS) return false;
    int k = 0;
    while (k < LS_TSHARE_SENDERS && l->who[k].uniq && !(l->who[k].net == r->net && l->who[k].from == r->from)) k++;
    ls_tshare_sender_t *w = k < LS_TSHARE_SENDERS ? &l->who[k] : NULL;
    if (w && w->uniq && w->last == r->id) {
        w->dup++;
        l->dup[r->net]++;
        return false;
    }
    if (w) {
        w->net = r->net;
        w->from = r->from;
        w->last = r->id;
        w->uniq++;
    }
    l->uniq[r->net]++;
    return true;
}


static const struct { const char *name; uint32_t hz, bw; uint8_t sf, cr; } PRESETS[] = {
    { "LongFast", 906875000, 250000, 11, 5 },   { "MediumFast", 913125000, 250000, 9, 5 },
    { "MediumSlow", 914875000, 250000, 10, 5 }, { "LongMod", 902687500, 125000, 11, 8 },
    { "LongSlow", 905312500, 125000, 12, 8 },   { "ShortFast", 918875000, 250000, 7, 5 },
    { "ShortSlow", 920625000, 250000, 8, 5 },   { "ShortTurbo", 926750000, 500000, 7, 5 },
};

static bool same_name(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if ((*a | 0x20) != (*b | 0x20)) return false;
    return !*a && !*b;
}

bool ls_tshare_mt_preset(const char *name, ls_lora_cfg_t *out)
{
    if (!name || !out) return false;
    for (unsigned i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        if (!same_name(name, PRESETS[i].name)) continue;
        out->freq_hz = PRESETS[i].hz;
        out->sf = PRESETS[i].sf;
        out->bw_hz = PRESETS[i].bw;
        out->cr = PRESETS[i].cr;
        out->preamble = 16;
        out->sync_word = 0x2B;
        out->crc_on = true;
        out->invert_iq = false;
        out->implicit_rx_bytes = 0;
        return true;
    }
    return false;
}
