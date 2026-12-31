/* See ls_dect.h. */
#include "ls_dect.h"

uint32_t ls_dect_hz(bool eu, int c)
{
    return eu ? 1897344000u - (uint32_t)c * 1728000u : 1921536000u + (uint32_t)c * 1728000u;
}

/* ETSI EN 300 175-3 6.2.5.2: x^16 + x^10 + x^8 + x^7 + x^3 + 1, the last bit
   inverted. The plain form never matched on air (0 of 905). */
uint16_t ls_dect_rcrc(uint64_t a48)
{
    uint16_t c = 0;
    for (int i = 47; i >= 0; i--) {
        const unsigned fb = ((c >> 15) & 1u) ^ (unsigned)((a48 >> i) & 1u);
        c = (uint16_t)(c << 1);
        if (fb) c ^= 0x0589u;
    }
    return c ^ 1u;
}

static int ones(uint32_t v)
{
    int n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

void ls_dect_feed(ls_dect_sr_t *s, const uint8_t *d, size_t n, ls_dect_a_fn got, void *ctx)
{
    uint32_t w = s->w;
    for (size_t i = 0; i < n; i++) {
        const unsigned byte = d[i];
        for (int k = 7; k >= 0; k--) {
            const unsigned bit = (byte >> k) & 1u;
            if (s->need) {
                s->a = (s->a << 1) | bit;
                if (--s->need == 0) got(ctx, s, i * 8 + (size_t)(8 - k));
                continue;
            }
            w = (w << 1) | bit;
            /* The two words are inverses, and with one wrong bit at least one
               half is whole: only then are the wrong bits counted. */
            const uint32_t x = w ^ LS_DECT_S_RFP, lo = x & 0xFFFFu, hi = x >> 16;
            if (lo && hi && lo != 0xFFFFu && hi != 0xFFFFu) continue;
            const int e = ones(x);
            if (e > 1 && e < 31) continue;
            s->pp = e >= 31;
            if (s->pp) s->pps++; else s->rfps++;
            s->a = 0;
            s->need = 64;
            w = 0;
        }
    }
    s->w = w;
}

/* EN 300 175-6: E, the class (3), then per class. */
ls_dect_id_t ls_dect_id(uint64_t r)
{
    const unsigned arc = (unsigned)(r >> 36) & 7u;
    ls_dect_id_t id = { arc < 5 ? (char)('A' + arc) : '?', (uint16_t)(r >> 20), 0, (uint8_t)r, 8 };
    if (arc == 0) { id.number = (uint32_t)(r >> 3) & 0x1FFFFu; id.part = (uint8_t)(r & 7u); id.part_bits = 3; }
    else if (arc <= 2) id.number = (uint32_t)(r >> 8) & 0xFFFu;
    else { id.maker = 0; id.number = (uint32_t)(r >> 8) & 0xFFFFFFFu; }
    return id;
}

/* EN 300 175-3 7.2.3.2: head(4) SN(4) SP(2) ESC(1) Txs(2) Ext(1) RF-cars(10)
   spare(2) CN(6) spare(2) PSCN(6). Head 1 is the other half of the frame. */
bool ls_dect_static(uint64_t t, int *slot, unsigned *cars, int *cn)
{
    const unsigned head = (unsigned)(t >> 36), sn = (unsigned)(t >> 32) & 15u;
    if (head > 1 || sn > 11) return false;
    *slot = (int)(sn + 12 * head);
    *cars = (unsigned)(t >> 16) & 0x3FFu;
    *cn = (int)((t >> 8) & 63u);
    return true;
}
