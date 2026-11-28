/* SPDX-License-Identifier: GPL-3.0-only
 * FM flex.c supplies the integrate-and-dump clock, adaptive slicer, BCH
 * correction and eight-word block deinterleaver. PAGER RECON supplies the
 * over-air sync marker and mode codes. See README for framing references. */
#include "decoder.h"
#include <string.h>
#include <math.h>

#define WORDS 88
#define BAD_WORD UINT32_MAX
enum stage { HUNT, FIW, SYNC2, DATA };
static const struct { unsigned code, symbols, levels; int filter; } modes[] = {
    {0x870c,1600,2,PAGER_1600_2}, {0x7b18,3200,2,PAGER_3200_2},
    {0xb068,1600,4,PAGER_3200_4}, {0xdea0,3200,4,PAGER_6400_4},
    {0x4c7c,3200,4,PAGER_6400_4}
};

typedef struct {
    uint32_t words[WORDS];
    bool reported[64];
} phase_t;

static struct {
    enum stage stage;
    int mode, polarity, count, prev_slice;
    unsigned bit_index;
    uint64_t sync;
    uint32_t fiw;
    float rate, acc, sum, thr, inc, peak;
    phase_t phase[4];
    pager_sink_fn sink;
    void *user;
} f;

static unsigned popcount32(uint32_t v)
{
    unsigned n = 0;
    while (v) { v &= v-1; ++n; }
    return n;
}

/* Incoming codewords shift MSB-first into the FM BCH representation.
   On air the first 21 bits are the payload, least significant bit first. */
static uint32_t payload(uint32_t cw)
{
    if (pager_check_codeword(&cw) < 0) return BAD_WORD;
    uint32_t value = 0;
    for (int k = 0; k < 21; ++k) value |= ((cw >> (31-k)) & 1u) << k;
    return value;
}

static bool checksum(uint32_t word)
{
    if (word == BAD_WORD) return false;
    unsigned sum = 0;
    for (; word; word >>= 4) sum += word & 15;
    return (sum & 15) == 15;
}

static uint64_t address(uint32_t a, uint32_t b)
{
    if (a >= 0x8001 && a <= 0x1e0000) return a - 0x8000;
    if (b == BAD_WORD) return 0;
    if (a >= 1 && a <= 0x8000) {
        if (b >= 0x1f7fff && b < 0x1fffff)
            return 2068480ull + a + (0x1fffffu-b)*32768ull;
        if (b >= 0x1e0001 && b <= 0x1f0000)
            return 2068480ull + a + (b-1933312u)*32768ull;
    }
    if (a >= 2064383 && a < 2097151 && b >= 0x1e0001 && b <= 0x1e8000) {
        uint64_t cap = 2068479ull + a-2064383u + (b-1867776u)*32768ull;
        if (cap >= 3223326721ull && cap <= 4297068542ull) return cap;
    }
    return 0;
}

static const char digits[] = "0123456789 U -][";
static bool message(pager_page_t *p, const uint32_t *w, int n, uint32_t v,
                    int vector, bool extended)
{
    unsigned type = (v >> 4) & 7;
    p->function = type; /* FLEX vector type, unlike POCSAG's two function bits */
    if (type == 2) {
        p->type = 'T';
        if (((v >> 7) & 3) == 0) {
            p->type = 'N';
            for (int i = 0; i < 3; ++i) p->text[i] = digits[(v >> (9+4*i)) & 15];
            if (extended) {
                uint32_t extra = w[vector+1];
                if (extra == BAD_WORD) return false;
                for (int i = 0; i < 5; ++i) p->text[3+i] = digits[(extra >> (4*i)) & 15];
            }
        } else strcpy(p->text, "(tone)");
        return true;
    }
    if (type != 5 && type != 3 && type != 4 && type != 7) return false;
    int start = (v >> 7) & 127;
    int len = type == 5 ? (int)(v >> 14) : (int)((v >> 14) & 7) + 1;
    if (len <= 0 || start < vector+1 || start+len-extended > n) return false;
    int used = 0, bits = 0, digit = 0;
    int skip = type == 7 ? 10 : 2;
    int fragment = 0;
    p->type = type == 5 ? 'A' : 'N';
    for (int i = 0; i < len; ++i) {
        uint32_t x = w[extended && !i ? vector+1 : start+i-extended];
        if (x == BAD_WORD) return false;
        if (type == 5) {
            if (!i) { fragment = (x >> 11) & 3; continue; }
            for (int shift = (i == 1 && fragment == 3 ? 7 : 0); shift <= 14; shift += 7) {
                char ch = (x >> shift) & 127;
                if (ch != 3 && ch && used < PAGER_TEXT_MAX-1) p->text[used++] = ch;
            }
        } else {
            for (int j = 0; j < 21; ++j) {
                if (skip) { --skip; continue; }
                digit |= ((x >> j) & 1) << bits;
                if (++bits == 4) {
                    p->text[used++] = digits[digit];
                    bits = digit = 0;
                }
            }
        }
    }
    if (type != 5) while (used && p->text[used-1] == ' ') --used;
    p->text[used] = 0;
    return true;
}

static void block_done(phase_t *ph, int n)
{
    uint32_t *w = ph->words;
    for (int i = n-8; i < n; ++i) w[i] = payload(w[i]);
    if (!checksum(w[0])) return;
    int first = 1 + ((w[0] >> 8) & 3), vectors = (w[0] >> 10) & 63;
    if (vectors < first || 2*vectors-first > WORDS) return;
    for (int i = first; i < vectors; ++i) {
        int vector = vectors+i-first;
        if (vector >= n) break;
        uint32_t a = w[i];
        bool extended = a <= 0x8000 || a > 0x1e0000;
        if (a == BAD_WORD) break; /* cannot tell how many address words to skip */
        uint32_t b = extended && i+1 < vectors ? w[i+1] : BAD_WORD;
        uint64_t cap = address(a,b);
        if (cap && !ph->reported[i] && checksum(w[vector]) && (!extended || vector+1 < n)) {
            pager_page_t page = {.address=cap,.protocol=PAGER_FLEX,.levels=modes[f.mode].levels};
            page.baud = modes[f.mode].symbols * (page.levels == 4 ? 2 : 1);
            if (message(&page, w, n, w[vector], vector, extended)) {
                ph->reported[i] = true;
                if (f.sink) f.sink(f.user,&page);
            }
        }
        if (extended) ++i;
    }
}

static void hunt(void)
{
    f.stage = HUNT;
    f.sync = 0;
    f.inc = 1600.0f/f.rate;
}

void pager_flex_reset(float rate, pager_sink_fn sink, void *user)
{
    memset(&f,0,sizeof(f));
    f.rate = rate;
    f.sink = sink;
    f.user = user;
    hunt();
}

static bool header(int bit, int filter)
{
    f.sync = (f.sync << 1) | (unsigned)bit;
    uint32_t diff = (uint32_t)(f.sync >> 16) ^ 0xa6c6aaaau;
    unsigned distance = popcount32(diff);
    if (distance > 3 && distance < 29) return false;
    f.polarity = distance <= 3 ? 1 : -1;
    uint64_t s = f.polarity > 0 ? f.sync : ~f.sync;
    unsigned hi = s >> 48, lo = (unsigned)~s & 65535;
    if (popcount32(hi ^ lo) > 3) return false;
    for (unsigned i = 0; i < sizeof(modes)/sizeof(modes[0]); ++i) {
        if ((filter == PAGER_ALL || filter == modes[i].filter) && popcount32(hi ^ modes[i].code) <= 2) {
            f.mode = (int)i;
            f.stage = FIW;
            f.count = 0;
            f.fiw = 0;
            return true;
        }
    }
    return false;
}

static bool symbol(float win, int filter)
{
    if (f.stage == HUNT) return header(win < 0, filter);
    win *= f.polarity;
    if (f.stage == FIW) {
        if (++f.count > 16) f.fiw = (f.fiw << 1) | (win > 0);
        if (f.count != 48) return false;
        if (!checksum(payload(f.fiw))) { hunt(); return false; }
        f.inc = modes[f.mode].symbols / f.rate;
        f.peak = 0;
        f.stage = SYNC2;
        f.count = 0;
        return true;
    }

    float aw = fabsf(win);
    if (aw > f.peak) f.peak += 0.5f*(aw-f.peak);
    else f.peak *= 0.9995f;
    if (f.stage == SYNC2) {
        if (++f.count == (int)modes[f.mode].symbols/40) {
            memset(f.phase, 0, sizeof(f.phase));
            f.stage = DATA;
            f.bit_index = 0;
            f.count = 0;
        }
        return false;
    }
    bool fast = modes[f.mode].symbols == 3200;
    int lane = fast && (f.count++ & 1) ? 2 : 0;
    int index = (f.bit_index/256)*8 + (f.bit_index & 7);
    int levels = modes[f.mode].levels;
    for (int i = 0; i < (levels == 4 ? 2 : 1); ++i) {
        phase_t *ph = &f.phase[lane+i];
        int bit = i ? aw < f.peak*(2.0f/3.0f) : win > 0;
        ph->words[index] = (ph->words[index] << 1) | bit;
        if ((f.bit_index & 255) == 255) block_done(ph, index+1);
    }
    if ((!fast || lane == 2) && ++f.bit_index == WORDS*32) hunt();
    return false;
}

bool pager_flex_feed(const float *audio, int n, int filter)
{
    if (filter != PAGER_ALL && filter < PAGER_1600_2) return false;
    bool active = false;
    for (int i = 0; i < n; ++i) {
        float x = audio[i];
        if (f.stage == HUNT) f.thr += 0.0015f*(x-f.thr);
        float dev = x - f.thr;
        f.sum += dev;
        int slice = dev > 0;
        if (slice != f.prev_slice) f.acc -= 0.10f*(f.acc-0.5f);
        f.prev_slice = slice;
        float old = f.acc;
        f.acc += f.inc;
        if (old < 0.5f && f.acc >= 0.5f) {
            active |= symbol(f.sum, filter);
            f.sum = 0;
        }
        if (f.acc >= 1.0f) f.acc -= 1.0f;
    }
    return active;
}
