/* An ST25R3916 and the tags in front of it, on the bench: the chip as its SPI
   bytes show it (registers, FIFO, interrupts), the tags by the public
   standards. For test_nfc_tags.c and the simulator; one user per program. */
#ifndef NFC_CHIP_FAKE_H
#define NFC_CHIP_FAKE_H
#include "ls_nfc_suite.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    char tech;                          /* A B F V, 0: no tag */
    uint8_t uid[10], uid_len, sak;
    uint16_t atqa;
    uint8_t version[8];                 /* Type 2 GET_VERSION, all 0: it does not know it */
    unsigned pages, shut;               /* Type 2: pages, and from where on they are protected */
    uint8_t ats[20];
    bool pay, travel, type4, v1;
    uint8_t des[3];                     /* DESFire answers GetVersion: type, major, storage */
    uint8_t t4_write;                   /* capability container: write access */
    unsigned t4_room, mle;
    uint8_t app[4], proto[3];
    uint8_t pmm[8];
    uint16_t sys;
    unsigned kbit;
    uint8_t dsfid, afi, ic;
    unsigned blocks, bs;
    bool nosys, single;
    uint8_t lock[256];
    uint8_t mem[2100];
    /* its own state */
    uint8_t state, level, no, file, out[300], last[64];
    unsigned out_n, out_at, last_n, wtx;
    bool chain;
    uint8_t in[300];
    unsigned in_n;
} fake_tag_t;

static struct {
    uint8_t reg[2][64], fifo[600];
    unsigned nf, at;
    fake_tag_t *tag[8];
    unsigned calls, answers;            /* frames sent, frames that got an answer */
    unsigned torn, crc;                 /* this answer (counted from 1) comes torn, with a wrong check sum */
    unsigned lose;                      /* this call (counted from 1) nobody hears */
    unsigned leaves;                    /* after so many calls the tags are gone */
    unsigned wtx;                       /* chip cards ask for more time so often */
    unsigned ons, offs;                 /* the field */
    unsigned by_tech[5];
    bool foreign;                       /* another reader's field */
    bool dead;
} fake;

/* Its own check sums, so that the firmware's are not tested against themselves:
   0x6363 and nought at the end for NFC-A, ffff turned over for B and V. */
static uint16_t fake_low(const uint8_t *p, unsigned n, uint16_t c)
{
    for (unsigned i = 0; i < n * 8; i++) {
        const unsigned bit = (p[i / 8] >> i % 8 ^ c) & 1;
        c >>= 1;
        if (bit) c ^= 0x8408;
    }
    return c;
}
static uint16_t fake_crc_a(const uint8_t *p, unsigned n) { return fake_low(p, n, 0x6363); }
static uint16_t fake_crc_b(const uint8_t *p, unsigned n) { return (uint16_t)~fake_low(p, n, 0xffff); }
static uint16_t fake_crc_f(const uint8_t *p, unsigned n)
{
    uint32_t c = 0;
    for (unsigned i = 0; i < n * 8 + 16; i++) {             /* long division, 16 zero bits behind */
        const unsigned bit = i < n * 8 ? p[i / 8] >> (7 - i % 8) & 1u : 0;
        c = c << 1 | bit;
        if (c & 0x10000) c ^= 0x11021;
    }
    return (uint16_t)c;
}
static void fake_reset(void) { memset(&fake, 0, sizeof(fake)); }
static void fake_put(fake_tag_t *t) { for (int i = 0; i < 8; i++) if (!fake.tag[i]) { fake.tag[i] = t; return; } }
static void fake_field_lost(void) { for (int i = 0; i < 8; i++) if (fake.tag[i]) { fake.tag[i]->state = 0; fake.tag[i]->no = 0; fake.tag[i]->in_n = fake.tag[i]->out_n = 0; } }

/* ---- chip cards ---- */
static unsigned fake_apdu(fake_tag_t *t, const uint8_t *c, unsigned n, uint8_t *o)
{
#define SW(a) (o[k] = (uint8_t)((a) >> 8), o[k + 1] = (uint8_t)(a), k + 2)
    unsigned k = 0;
    static const uint8_t TRAVEL[] = {0xa0, 0, 0, 2, 0x47, 0x10, 1}, NDEF[] = {0xd2, 0x76, 0, 0, 0x85, 1};
    if (t->des[0] && c[0] == 0x90) {
        if (c[1] == 0x60) t->level = 0;
        else if (c[1] != 0xaf) return SW(0x911c);
        const uint8_t v[7] = {4, t->des[0], 1, t->des[1], 0, t->des[2], 5};
        if (t->level < 2) { memcpy(o, v, 7); k = 7; t->level++; return SW(0x91af); }
        memset(o, 0x11, 14); k = 14;
        return SW(0x9100);
    }
    if (c[1] == 0xa4 && c[2] == 4) {
        t->file = 0;
        if (t->pay && c[4] == 14 && !memcmp(c + 5, "2PAY.SYS.DDF01", 14)) { memset(o, 0x6f, 40); k = 40; t->file = 9; return SW(0x9000); }
        if (t->travel && c[4] == 7 && !memcmp(c + 5, TRAVEL, 7)) { t->file = 9; return SW(0x9000); }
        if (t->type4 && c[4] == 7 && !memcmp(c + 5, NDEF, 6) && c[11] == !t->v1) { t->file = 1; return SW(0x9000); }
        return SW(0x6a82);
    }
    if (c[1] == 0xa4 && t->file && n >= 7) {
        t->file = c[5] == 0xe1 && c[6] == 3 ? 2 : c[5] == 0xe1 && c[6] == 4 ? 3 : 0;
        return SW(t->file ? 0x9000 : 0x6a82);
    }
    const unsigned at = c[2] << 8 | c[3];
    if (c[1] == 0xb0 && t->file == 2) {
        const uint8_t cc[15] = {0, 15, 0x20, (uint8_t)(t->mle >> 8), (uint8_t)t->mle, 0, 0x34, 4, 6, 0xe1, 4,
                                (uint8_t)(t->t4_room >> 8), (uint8_t)t->t4_room, 0, t->t4_write};
        if (at + c[4] > 15) return SW(0x6b00);
        memcpy(o, cc + at, k = c[4]);
        return SW(0x9000);
    }
    if (c[1] == 0xb0 && t->file == 3) { if (at + c[4] > t->t4_room || c[4] > t->mle) return SW(0x6700); memcpy(o, t->mem + at, k = c[4]); return SW(0x9000); }
    if (c[1] == 0xd6 && t->file == 3 && !t->t4_write) { if (at + c[4] > t->t4_room) return SW(0x6b00); memcpy(t->mem + at, c + 5, c[4]); return SW(0x9000); }
    return SW(0x6d00);
#undef SW
}
static unsigned fake_dep(fake_tag_t *t, const uint8_t *b, unsigned n, uint8_t *o)
{
    unsigned k = 0;
    if ((b[0] & 0xf6) == 0xb2) {                            /* NAK */
        if ((b[0] & 1) == t->no) { memcpy(o, t->last, t->last_n); return t->last_n; }
        o[0] = (uint8_t)(0xa2 | t->no); return 1;
    }
    if ((b[0] & 0xf7) == 0xf2) goto answer;
    if ((b[0] & 0xf6) == 0xa2) {                            /* go on with a long answer */
        if ((b[0] & 1) == t->no) { memcpy(o, t->last, t->last_n); return t->last_n; }
        t->no ^= 1;
        goto more;
    }
    if ((b[0] & 0xe2) != 2) return 0;
    if ((b[0] & 1) == t->no && t->last_n) { memcpy(o, t->last, t->last_n); return t->last_n; }
    t->no = b[0] & 1;
    memcpy(t->in + t->in_n, b + 1, n - 1);
    t->in_n += n - 1;
    if (b[0] & 0x10) { o[0] = (uint8_t)(0xa2 | t->no); memcpy(t->last, o, t->last_n = 1); return 1; }
    t->wtx = fake.wtx;
answer:
    if (t->wtx) { t->wtx--; o[0] = 0xf2; o[1] = 1; return 2; }
    t->out_n = fake_apdu(t, t->in, t->in_n, t->out);
    t->in_n = t->out_at = 0;
more:
    k = t->out_n - t->out_at > 61 ? 61 : t->out_n - t->out_at;
    o[0] = (uint8_t)(2 | t->no | (t->out_at + k < t->out_n ? 0x10 : 0));
    memcpy(o + 1, t->out + t->out_at, k);
    t->out_at += k;
    memcpy(t->last, o, t->last_n = k + 1);
    return k + 1;
}

/* ---- one tag, one frame: bytes answered without check sum; *bits when less, *bare without one ---- */
static unsigned fake_a(fake_tag_t *t, const uint8_t *f, unsigned n, unsigned bits, uint8_t *o, unsigned *few, bool *bare)
{
    if (bits == 7) { t->state = 1; t->level = 0; o[0] = (uint8_t)t->atqa; o[1] = (uint8_t)(t->atqa >> 8); *bare = true; return 2; }
    if (t->state == 1 && f[0] == 0x93 + 2 * t->level) {
        uint8_t id[5];
        const unsigned levels = t->uid_len == 4 ? 1 : t->uid_len == 7 ? 2 : 3;
        const bool more = t->level + 1u < levels;
        if (more) { id[0] = 0x88; memcpy(id + 1, t->uid + 3 * t->level, 3); } else memcpy(id, t->uid + 3 * t->level, 4);
        id[4] = id[0] ^ id[1] ^ id[2] ^ id[3];
        if (f[1] == 0x20) { memcpy(o, id, 5); *bare = true; return 5; }
        if (f[1] != 0x70 || n != 9 || memcmp(f + 2, id, 5)) { t->state = 0; return 0; }
        if (more) { t->level++; o[0] = 4; return 1; }
        t->state = 2; t->no = 1; t->last_n = 0;
        o[0] = t->sak;
        return 1;
    }
    if (t->state == 3) return fake_dep(t, f, n - 2, o);
    if (t->state != 2) return 0;
    if (t->sak & 0x20) {
        if (f[0] == 0xe0) { t->state = 3; memcpy(o, t->ats, t->ats[0]); return t->ats[0]; }
        t->state = 0;
        return 0;
    }
    if (f[0] == 0x60 && t->version[1]) { memcpy(o, t->version, 8); return 8; }
    if (f[0] == 0x3c && t->version[1]) { memset(o, 0x5a, 32); return 32; }
    if (f[0] == 0x30 && f[1] < t->pages && (!t->shut || f[1] < t->shut)) {
        for (unsigned i = 0; i < 16; i++) o[i] = t->mem[(f[1] * 4 + i) % (t->pages * 4)];
        return 16;
    }
    *few = 4;
    *bare = true;
    if (f[0] == 0xa2 && f[1] < t->pages) { memcpy(t->mem + f[1] * 4, f + 2, 4); o[0] = 0x0a; return 1; }
    o[0] = 0;
    t->state = 0;
    return 1;
}
static unsigned fake_b(fake_tag_t *t, const uint8_t *f, unsigned n, uint8_t *o)
{
    if (t->state == 3) return fake_dep(t, f, n - 2, o);
    if (f[0] == 5) { o[0] = 0x50; memcpy(o + 1, t->uid, 4); memcpy(o + 5, t->app, 4); memcpy(o + 9, t->proto, 3); return 12; }
    if (f[0] == 0x1d && !memcmp(f + 1, t->uid, 4)) { t->state = 3; t->no = 1; t->last_n = 0; o[0] = 0; return 1; }
    return 0;
}
static unsigned fake_f(fake_tag_t *t, const uint8_t *f, uint8_t *o)
{
    const uint16_t sys = (uint16_t)(f[2] << 8 | f[3]);
    if (f[1] == 0) {
        if (sys != 0xffff && sys != t->sys && !(sys == 0x12fc && t->blocks)) return 0;
        o[0] = 20; o[1] = 1; memcpy(o + 2, t->uid, 8); memcpy(o + 10, t->pmm, 8);
        o[18] = (uint8_t)(t->sys >> 8); o[19] = (uint8_t)t->sys;
        return 20;
    }
    if (f[1] != 6 || memcmp(f + 2, t->uid, 8) || f[11] != 0x0b) return 0;
    const unsigned c = f[13];
    o[1] = 7; memcpy(o + 2, t->uid, 8); o[10] = o[11] = 0; o[12] = (uint8_t)c;
    for (unsigned i = 0; i < c; i++) memcpy(o + 13 + 16 * i, t->mem + 16 * f[15 + 2 * i], 16);
    return o[0] = (uint8_t)(13 + 16 * c);
}
static unsigned fake_v(fake_tag_t *t, const uint8_t *f, unsigned n, uint8_t *o)
{
    o[0] = 0;
    if (f[0] & 4) {
        for (unsigned i = 0; i < f[2]; i++) if ((f[3 + i / 8] ^ t->uid[i / 8]) >> i % 8 & 1) return 0;
        o[1] = t->dsfid;
        memcpy(o + 2, t->uid, 8);
        return 10;
    }
    if (memcmp(f + 2, t->uid, 8)) return 0;
    const unsigned at = f[10], more = f[1] == 0x23 || f[1] == 0x2c ? f[11] + 1u : 1;
    if (f[1] == 0x2b && !t->nosys) {
        o[1] = 0x0f; memcpy(o + 2, t->uid, 8); o[10] = t->dsfid; o[11] = t->afi;
        o[12] = (uint8_t)(t->blocks - 1); o[13] = (uint8_t)(t->bs - 1); o[14] = t->ic;
        return 15;
    }
    if (at + more <= t->blocks) {
        if (f[1] == 0x20 || (f[1] == 0x23 && !t->single)) { memcpy(o + 1, t->mem + at * t->bs, more * t->bs); return 1 + more * t->bs; }
        if (f[1] == 0x2c && !t->nosys) { memcpy(o + 1, t->lock + at, more); return 1 + more; }
        if (f[1] == 0x21 && !t->lock[at] && n == 11 + t->bs + 2) { memcpy(t->mem + at * t->bs, f + 11, t->bs); return 1; }
    }
    o[0] = 1; o[1] = 0x0f;
    return 2;
}

/* ---- the air: everybody's answer, and what the chip makes of it ---- */
static unsigned fake_halves(const uint8_t *p, unsigned n, uint8_t *out)
{
    unsigned k = 0;
    memset(out, 0, 600);
#define HB(v) do { if (v) out[k / 8] |= (uint8_t)(1u << k % 8); k++; } while (0)
    HB(1); HB(1); HB(1); HB(0); HB(1);
    for (unsigned i = 0; i < n * 8; i++) { const bool one = p[i / 8] >> i % 8 & 1; HB(!one); HB(one); }
    HB(1); HB(0); HB(1); HB(1); HB(1); HB(0); HB(0); HB(0);
#undef HB
    return (k + 7) / 8;
}
/* Sets the interrupts and the FIFO after a frame. */
static void fake_air(const uint8_t *f, unsigned bits)
{
    uint8_t *main_irq = &fake.reg[0][0x1a], *timer = &fake.reg[0][0x1b], *error = &fake.reg[0][0x1c];
    const uint8_t om = fake.reg[0][3] & 0x78, rate = fake.reg[0][4];
    const char tech = om == 0x08 && !rate ? 'A' : om == 0x10 && !rate ? 'B' : om == 0x18 ? 'F' : om == 0x70 && fake.reg[0][9] == 0x38 ? 'V' : 0;
    uint8_t plain[80], got[300], mix[600];
    unsigned n = bits / 8, heard = 0, total = 0;
    bool clash = false;
    fake.calls++;
    fake.by_tech[tech == 'A' ? 0 : tech == 'B' ? 1 : tech == 'F' ? 2 + (rate == 0x22) : 4]++;
    fake.nf = fake.at = 0;
    fake.reg[0][0x1f] = 0;
    *main_irq |= 8;
    if (fake.leaves && fake.calls > fake.leaves) memset(fake.tag, 0, sizeof(fake.tag));
    if (tech == 'V') {
        /* one out of four back into bytes: a sender that is wrong is not heard */
        if (n < 6 || f[0] != 0x21 || f[n - 1] != 4 || (n - 2) % 4) goto nobody;
        n = (n - 2) / 4;
        for (unsigned i = 0; i < n; i++) {
            plain[i] = 0;
            for (unsigned k = 0; k < 4; k++) {
                const uint8_t c = f[1 + 4 * i + k];
                const unsigned v = c == 2 ? 0 : c == 8 ? 1 : c == 0x20 ? 2 : c == 0x80 ? 3 : 9;
                if (v == 9) goto nobody;
                plain[i] |= (uint8_t)(v << 2 * k);
            }
        }
        f = plain;
    }
    if (!(fake.reg[0][2] & 8) || !(fake.reg[0][2] & 0x40) || fake.calls == fake.lose) goto nobody;
    if (tech == 'B' || tech == 'V') { if (n < 3 || fake_crc_b(f, n - 2) != (f[n - 2] | f[n - 1] << 8)) goto nobody; }
    if (tech == 'F' && (n < 3 || f[0] != n - 2 || fake_crc_f(f, n - 2) != (f[n - 2] << 8 | f[n - 1]))) goto nobody;
    if (tech == 'A' && bits > 16 && fake_crc_a(f, n - 2) != (f[n - 2] | f[n - 1] << 8)) goto nobody;
    for (int i = 0; i < 8; i++) {
        fake_tag_t *t = fake.tag[i];
        if (!t || t->tech != tech || (tech == 'F' && t->kbit != (rate == 0x22 ? 424u : 212u))) continue;
        unsigned few = 0;
        bool bare = false;
        unsigned k = tech == 'A' ? fake_a(t, f, n, bits, got, &few, &bare) : tech == 'B' ? fake_b(t, f, n, got) : tech == 'F' ? fake_f(t, f, got) : fake_v(t, f, n, got);
        if (!k) continue;
        if (!heard) fake.answers++;
        if (!bare) {
            uint16_t c = tech == 'A' ? fake_crc_a(got, k) : tech == 'F' ? fake_crc_f(got, k) : fake_crc_b(got, k);
            if (tech == 'F') c = (uint16_t)(c << 8 | c >> 8);
            if (fake.answers == fake.crc) c ^= 0x10;
            got[k++] = (uint8_t)c;
            got[k++] = (uint8_t)(c >> 8);
        }
        if (tech == 'V') { static uint8_t h[600]; k = fake_halves(got, k, h); if (!heard) memset(mix, 0, sizeof(mix)); for (unsigned j = 0; j < k; j++) mix[j] |= h[j]; if (k > total) total = k; }
        else if (!heard) { memcpy(mix, got, total = k); fake.reg[0][0x1f] = (uint8_t)(few << 1); }
        else {
            unsigned same = 0;
            while (same < k && mix[same] == got[same]) same++;
            if (same < k) { clash = tech == 'A'; if (tech == 'A') total = same + 1; for (unsigned j = same; j < k; j++) mix[j] |= got[j]; }
        }
        heard++;
    }
    if (!heard) goto nobody;
    if (fake.answers == fake.torn) total = total > 1 ? total / 2 : total;
    memcpy(fake.fifo, mix, fake.nf = total);
    *main_irq |= clash ? 0x24 : 0x30;
    if (fake.answers == fake.torn && tech != 'V') *error |= 0x10;
    fake.reg[0][0x2d] = 0xb0;
    return;
nobody:
    *timer |= 0x40;
}
static bool fake_bytes(const uint8_t *tx, uint8_t *rx, unsigned n)
{
    uint8_t zero[80];
    if (!rx) rx = zero;
    memset(rx, 0, n);
    if (fake.dead) return false;
    if (tx[0] == 0x80) { if (fake.nf + n - 1 > 512) return false; memcpy(fake.fifo + fake.nf, tx + 1, n - 1); fake.nf += n - 1; return true; }
    if (tx[0] == 0x9f) { for (unsigned i = 1; i < n; i++) rx[i] = fake.at < fake.nf ? fake.fifo[fake.at++] : 0; return true; }
    if (tx[0] >= 0xc0 && tx[0] != 0xfb) {
        if (tx[0] == 0xc2 || tx[0] == 0xdb) fake.nf = fake.at = 0;
        if (tx[0] == 0xc5 || tx[0] == 0xc6) {
            uint8_t f[512];
            const unsigned bits = tx[0] == 0xc6 ? 7 : (unsigned)fake.reg[0][0x22] << 8 | fake.reg[0][0x23];
            if (tx[0] == 0xc5 && bits / 8 != fake.nf) return false;
            memcpy(f, fake.fifo, fake.nf);
            fake_air(f, bits);
        }
        return true;
    }
    const unsigned b = tx[0] == 0xfb, reg = tx[b] & 0x3f;
    if (reg == 0x1e || (reg < 0x1e && reg + n - b > 0x1f)) fake.reg[0][0x1e] = (uint8_t)fake.nf, fake.reg[0][0x1f] = (uint8_t)((fake.reg[0][0x1f] & 0x0f) | (fake.nf >> 8) << 6);
    fake.reg[0][0x31] = (uint8_t)(0x10 | (fake.foreign ? 0x40 : 0));
    for (unsigned i = b + 1; i < n; i++) {
        uint8_t *r = &fake.reg[b][(reg + i - b - 1) & 63];
        const unsigned which = b ? 99 : (unsigned)(r - fake.reg[0]);
        if (tx[b] & 0x40) { rx[i] = *r; if (which >= 0x1a && which <= 0x1d) *r = 0; }
        else {
            if (which == 2 && (*r & 8) != (tx[i] & 8)) { if (tx[i] & 8) fake.ons++; else { fake.offs++; fake_field_lost(); } }
            *r = tx[i];
        }
    }
    return true;
}
static void fake_end(void) { const uint8_t off[] = {2, 0x80}; fake_bytes(off, NULL, 2); }
static bool fake_begin(void)
{
    if (fake.dead) return false;
    fake_end();
    memset(fake.reg, 0, sizeof(fake.reg));
    fake.reg[0][3] = 0x08; fake.reg[0][2] = 0x80;
    if (fake.foreign) { fake.reg[0][2] = 0xc1; return false; }
    const uint8_t on[] = {2, 0xc9};
    return fake_bytes(on, NULL, 2);
}
/* The base's own exchange, as ls_mixrf.c does it: bits, check sums the caller's. */
static int fake_exchange(const uint8_t *tx, unsigned bits, uint8_t *rx, unsigned cap, unsigned *received, bool raw)
{
    (void)raw;
    *received = 0;
    memset(&fake.reg[0][0x1a], 0, 4);
    fake_air(tx, bits);
    const uint8_t irq = fake.reg[0][0x1a];
    if (!(irq & 0x10)) return 2;
    if ((irq & 4) || fake.reg[0][0x1c] || fake.nf > cap) return 3;
    memcpy(rx, fake.fifo, fake.nf);
    const unsigned few = fake.reg[0][0x1f] >> 1 & 7;
    *received = few ? (fake.nf - 1) * 8 + few : fake.nf * 8;
    return 0;
}
static const ls_nfc_suite_io_t FAKE_IO = {fake_begin, fake_end, fake_exchange, fake_bytes};

/* ---- the tags ---- */
static unsigned fake_ndef(uint8_t *m, const char *url)
{
    const unsigned n = (unsigned)strlen(url);
    m[0] = 0xd1; m[1] = 1; m[2] = (uint8_t)(n + 1); m[3] = 'U'; m[4] = 4;
    memcpy(m + 5, url, n);
    return n + 5;
}
/* By name, as LSSIM_MIXRF and the tests ask for them. False: no such tag. */
static bool fake_make(fake_tag_t *t, const char *name)
{
    memset(t, 0, sizeof(*t));
    static const uint8_t SEVEN[7] = {0x04, 0xa1, 0x5c, 0x32, 0x7b, 0x1e, 0x80};
    t->tech = 'A';
    t->atqa = 0x0044; t->uid_len = 7;
    memcpy(t->uid, SEVEN, 7);
    const bool n213 = !strcmp(name, "ntag213"), n215 = !strcmp(name, "ntag215"), n216 = !strcmp(name, "ntag216"), ul = !strcmp(name, "ultralight"), ev = !strcmp(name, "ulev1");
    if (n213 || n215 || n216 || ul || ev) {
        const uint8_t v[8] = {0, 4, ev ? 3 : 4, ev ? 1 : 2, 1, 0, n213 ? 0x0f : n215 ? 0x11 : n216 ? 0x13 : 0x0b, 3};
        if (!ul) memcpy(t->version, v, 8);
        t->pages = n213 ? 45 : n215 ? 135 : n216 ? 231 : ev ? 20 : 16;
        uint8_t *m = t->mem;
        memcpy(m, SEVEN, 3); m[3] = 0x88 ^ m[0] ^ m[1] ^ m[2]; memcpy(m + 4, SEVEN + 3, 4); m[8] = m[4] ^ m[5] ^ m[6] ^ m[7]; m[9] = 0x48;
        m[12] = 0xe1; m[13] = 0x10; m[14] = n213 ? 0x12 : n215 ? 0x3e : n216 ? 0x6d : 6;
        const unsigned n = fake_ndef(m + 18, ul || ev ? "example.com/dock" : "example.com/trail/north-lake");
        m[16] = 3; m[17] = (uint8_t)n; m[18 + n] = 0xfe;
        if (n213) { m[40 * 4 + 3] = 0xbd; m[41 * 4] = 4; m[41 * 4 + 3] = 0xff; }
        return true;
    }
    if (!strncmp(name, "classic", 7)) { t->atqa = name[7] == '4' ? 2 : 4; t->sak = name[7] == '4' ? 0x18 : 8; t->uid_len = 4; memcpy(t->uid, "\x9a\x31\x4c\xd2", 4); return true; }
    static const uint8_t ATS[] = {6, 0x75, 0x77, 0x81, 0x02, 0x80};
    memcpy(t->ats, ATS, 6);
    t->sak = 0x20; t->atqa = 0x0344; t->mle = 0x3b; t->t4_room = 256;
    if (!strncmp(name, "desfire", 7)) { t->des[0] = 1; t->des[1] = name[7] == '1' ? 1 : name[7] == '2' ? 0x12 : 0x33; t->des[2] = 0x18; return true; }
    if (!strcmp(name, "type4") || !strcmp(name, "ntag424")) {
        t->type4 = true;
        if (name[0] == 'n') { t->des[0] = 4; t->des[1] = 0x30; t->des[2] = 0x11; }
        const unsigned n = fake_ndef(t->mem + 2, "example.com/boat-ramp/hours");
        t->mem[1] = (uint8_t)n;
        return true;
    }
    if (!strcmp(name, "payment")) { t->pay = true; t->atqa = 4; t->uid_len = 4; return true; }
    if (!strcmp(name, "travelb") || !strcmp(name, "typeb") || !strcmp(name, "plainb")) {
        t->tech = 'B'; t->uid_len = 4; memcpy(t->uid, "\x51\x7e\x02\xc4", 4);
        memcpy(t->app, "\x00\x00\x00\x00", 4); memcpy(t->proto, name[0] == 'p' ? "\x00\x50\x71" : "\x00\x81\x71", 3);
        t->travel = name[1] == 'r';
        return true;
    }
    if (!strcmp(name, "travel")) { t->travel = true; t->atqa = 0x0008; t->uid_len = 4; t->uid[0] = 8; return true; }
    if (!strcmp(name, "felica") || !strcmp(name, "type3") || !strcmp(name, "felica424")) {
        t->tech = 'F'; t->uid_len = 8; t->kbit = name[6] == '4' ? 424 : 212;
        memcpy(t->uid, "\x01\x2e\x4c\xe8\x91\x5f\x03\x7a", 8);
        memcpy(t->pmm, name[0] == 't' ? "\x00\xf1\x00\x00\x00\x01\x43\x00" : "\x01\x20\x22\x04\x27\x67\x4e\xff", 8);
        t->sys = name[0] == 't' ? 0x88b4 : 0x0003;
        if (name[0] == 't') {
            const unsigned n = fake_ndef(t->mem + 16, "example.com/lighthouse/tour-and-times-of-the-boats-in-summer-and-winter-on-the-north-pier");
            t->blocks = 14;
            const uint8_t a[14] = {0x10, 4, 1, 0, 13, 0, 0, 0, 0, 0, 1, 0, 0, (uint8_t)n};
            memcpy(t->mem, a, 14);
            unsigned s = 0;
            for (int i = 0; i < 14; i++) s += a[i];
            t->mem[14] = (uint8_t)(s >> 8); t->mem[15] = (uint8_t)s;
        }
        return true;
    }
    if (!strncmp(name, "iso15693", 8) || !strcmp(name, "type5")) {
        t->tech = 'V'; t->uid_len = 8; memcpy(t->uid, "\x6b\x2f\x91\x04\x50\x01\x04\xe0", 8);
        t->blocks = 28; t->bs = 4; t->ic = 1;
        if (name[0] == 't') {
            uint8_t *m = t->mem;
            m[0] = 0xe1; m[1] = 0x40; m[2] = 13; m[3] = 1;
            const unsigned n = fake_ndef(m + 6, "example.com/buoy/17");
            m[4] = 3; m[5] = (uint8_t)n; m[6 + n] = 0xfe;
        }
        return true;
    }
    t->tech = 0;
    return false;
}
#endif
