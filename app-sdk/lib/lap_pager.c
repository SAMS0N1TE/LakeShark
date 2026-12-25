/* SPDX-License-Identifier: GPL-3.0-only
 * See lap_pager.h. POCSAG framing is a port of components/lakeshark/apps/fm/pocsag.c,
 * FLEX framing of flex.c there and of PAGER RECON's sync marker and mode codes.
 *
 * A pager sender is on one of two tones (four in fast FLEX) for the length of a
 * symbol, so that is what is asked here: how much of each tone was there during
 * that symbol. An FM detector needs the signal well above the noise of the whole
 * channel; a tone filter one symbol long only needs it above the noise of a few
 * hundred hertz. */
#include "lap_pager.h"
#include "lap_fft.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define POCSAG_FSC  0x7CD215D8u
enum { POC_BITS = 1792 };       /* 256 characters of 7 */
typedef struct {
    lap_pager_sink_fn sink;
    void *user;
    const lap_pager_signal_t *signal;
    int baud;
    bool have_addr;
    uint32_t addr;
    int func, nbits, fixed, qsum, qn;
    int good, poor;             /* words since the sync */
    uint8_t bits[POC_BITS];     /* 2 added: lost, 4 added: from a mended word */
} pager_poc_t;
static void poc_init(pager_poc_t *p, int baud, lap_pager_sink_fn sink, void *user, const lap_pager_signal_t *signal);
/* One codeword of a batch, slot 0..15. fixed < 0: it did not get through; cw is
   then what was heard. True: it was valid. */
static bool poc_word(pager_poc_t *p, uint32_t cw, int slot, int fixed, float quality);
static void poc_flush(pager_poc_t *p);
static void poc_cut(pager_poc_t *p);

enum { FLEX_WORDS = 88 };
typedef struct {
    lap_pager_sink_fn sink;
    void *user;
    lap_pager_signal_t *signal;
    int mode, bank;
    unsigned bit;
    float level[4][8][32];
    float qsum;
    int qn, fixed[4];
    uint32_t words[4][FLEX_WORDS];
    bool mended[4][FLEX_WORDS];
    bool reported[4][64];
} pager_flex_t;
typedef struct { uint16_t code, symbols; uint8_t levels, filter; } pager_flex_mode_t;
static const pager_flex_mode_t pager_flex_modes[5];
static void flex_init(pager_flex_t *f, lap_pager_sink_fn sink, void *user, lap_pager_signal_t *signal);
/* code 16, marker 32, code inverted 16. Returns the mode or -1; *polarity 1 or -1. */
static int flex_header(uint64_t sync, int filter, int *polarity);
static bool flex_info(const float *level);     /* the frame information word */
static void flex_begin(pager_flex_t *f, int mode);
/* sign: above 0 for the 1 of the first bit, inner: above 0 for the two middle
   tones. True after the last symbol of the frame. */
static bool flex_symbol(pager_flex_t *f, float sign, float inner, float quality);
static unsigned popcount32(uint32_t v)
{
    v -= v >> 1 & 0x55555555u;                  /* asked 100,000 times a second */
    v = (v & 0x33333333u) + (v >> 2 & 0x33333333u);
    return ((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u >> 24;
}

/* ---- the code and the letters ---- */
#define POCSAG_IDLE     0x7A89C197u
#define POCSAG_BCH_POLY 0x769u

static uint32_t bch_syndrome(uint32_t cw)
{
    uint32_t reg = cw >> 1;
    for (int b = 30; b >= 10; b--) {
        if (reg & (1u << b)) reg ^= (POCSAG_BCH_POLY << (b - 10));
    }
    return reg & 0x3FFu;
}

static int even_parity_bad(uint32_t v)
{
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
    return (int)(v & 1u);
}

int lap_pager_code_bits(uint32_t *cwp)
{
    uint32_t cw = *cwp;
    if (bch_syndrome(cw) == 0 && !even_parity_bad(cw)) return 0;
    for (int i = 0; i < 32; i++) {
        uint32_t t = cw ^ (1u << i);
        if (bch_syndrome(t) == 0 && !even_parity_bad(t)) { *cwp = t; return 1; }
    }
    return -1;
}

/* Bit 31 of the word is level[0]. The six weakest bits are tried both ways, and
   the code itself finds one more: that is as good as knowing every codeword
   down to the levels a page is worth reading at. */
int lap_pager_code(const float *level, uint32_t *out, float *cost)
{
    enum { WEAK = 6 };
    static uint16_t syn[32];
    static int8_t where[1024];
    if (!syn[1]) {
        memset(where, -1, sizeof(where));
        for (int b = 1; b < 32; ++b) { syn[b] = (uint16_t)bch_syndrome(1u << b); where[syn[b]] = (int8_t)b; }
    }
    uint32_t hard = 0;
    float mag[32], mean = 0;                               /* by bit number */
    for (int k = 0; k < 32; ++k) {
        const float v = level[k];
        if (v > 0) hard |= 1u << (31 - k);
        mean += mag[31 - k] = v < 0 ? -v : v;
    }
    mean /= 32;
    *out = hard;
    if (mean <= 0) return -1;
    int weak[WEAK], n = 0;
    for (int b = 0; b < 32; ++b) {
        int at = n < WEAK ? n++ : WEAK;
        while (at > 0 && mag[weak[at - 1]] > mag[b]) { if (at < WEAK) weak[at] = weak[at - 1]; --at; }
        if (at < WEAK) weak[at] = b;
    }
    const uint32_t s0 = bch_syndrome(hard);
    const int p0 = even_parity_bad(hard);
    float best = 1e30f;
    uint32_t word = 0;
    for (int m = 0; m < 1 << WEAK; ++m) {
        uint32_t s = s0, flip = 0;
        float c = 0;
        int p = p0;
        for (int i = 0; i < WEAK; ++i) if (m >> i & 1) {
            const int b = weak[i];
            flip |= 1u << b; c += mag[b]; p ^= 1;
            if (b) s ^= syn[b];
        }
        if (s) {
            const int b = where[s];
            if (b < 0 || flip >> b & 1) continue;
            flip |= 1u << b; c += mag[b]; p ^= 1;
        }
        if (p) {
            if (flip & 1u) continue;
            flip |= 1u; c += mag[0];
        }
        if (c < best) { best = c; word = hard ^ flip; }
    }
    if (best > 1e29f) return -1;
    *cost = best / mean;
    int n1 = 0;
    for (uint32_t d = word ^ hard; d; d &= d - 1) ++n1;
    *out = word;
    return n1;
}

static const char NUM_MAP[16] = {
    '0','1','2','3','4','5','6','7','8','9','*','U',' ','-',')','('
};

#define NUM_CONFIDENT_PCT 85

static int pocsag_text_score(const char *s, int n)
{
    if (n <= 0) return 0;

    int letters = 0, digits = 0, spaces = 0, punct = 0, weird = 0;
    int run = 0, maxrun = 0, gone = 0;

    for (int i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == LAP_PAGER_LOST) { ++gone; run = 0; continue; }
        if (ch < 0x20 || ch > 0x7e) return 0;      /* control byte: not text at all */

        if (ch == ' ')                                      { spaces++;  run = 0; }
        else if ((ch >= 'A' && ch <= 'Z') ||
                 (ch >= 'a' && ch <= 'z'))                  { letters++; run++;   }
        else if (ch >= '0' && ch <= '9')                    { digits++;  run++;   }
        else if (strchr(".,:;'\"-/()!?@#&%+=*<>[]_", (char)ch)) { punct++;  run++;  }
        else                                                { weird++;   run++;   }

        if (run > maxrun) maxrun = run;
    }

    if (gone == n) return 0;
    n -= gone;
    int score = (letters + digits + spaces + punct) * 100 / n;

    if (weird * 10 > n)         score -= 40;
    /* Anything long enough to be worth reading contains a space. */
    if (n >= 12 && spaces == 0) score -= 40;
    /* 24 characters with no break is not a word. */
    if (maxrun > 24)            score -= 25;

    /* Short strings offer no structure either way, so a "clean" 100 here is
       not evidence of text - it is absence of evidence. Cap below the 70
       accept threshold so the classifier falls through to the numeric branch
       when there is a plausible numeric reading. */
    if (n < 12 && score > 60)   score = 60;

    return score < 0 ? 0 : score;
}

static void poc_init(pager_poc_t *c, int baud, lap_pager_sink_fn sink, void *user, const lap_pager_signal_t *signal)
{
    memset(c, 0, sizeof(*c));
    c->baud = baud;
    c->sink = sink;
    c->user = user;
    c->signal = signal;
}

/* w bits a character, lowest first. Returns how many came out. */
static int spell(const pager_poc_t *c, int w, char *out, uint8_t *mended)
{
    int n = 0;
    for (int i = 0; i + w <= c->nbits && n < LAP_PAGER_TEXT - 1; i += w) {
        int v = 0;
        int how = 0;
        for (int k = 0; k < w; k++) { how |= c->bits[i + k]; v |= (c->bits[i + k] & 1) << k; }
        if (how & 4) mended[n >> 3] |= (uint8_t)(1u << (n & 7));
        if (how & 2) out[n++] = LAP_PAGER_LOST;
        else if (w == 4) out[n++] = NUM_MAP[v];
        else if (v) out[n++] = v == LAP_PAGER_LOST ? ' ' : (char)v;
    }
    out[n] = 0;
    return n;
}

static void poc_flush(pager_poc_t *c)
{
    /* a lone address among words that are none was no address */
    if (c->have_addr && !c->nbits && c->poor >= c->good) c->have_addr = false;
    if (!c->have_addr || !c->sink) { c->nbits = 0; c->have_addr = false; return; }

    lap_pager_page_t pg;
    memset(&pg, 0, sizeof(pg));
    pg.address  = c->addr;
    pg.function = (uint8_t)c->func;
    pg.protocol = LAP_PAGER_POCSAG;
    pg.levels   = 2;
    pg.baud     = (uint16_t)c->baud;
    pg.fixed    = (uint8_t)(c->fixed > 255 ? 255 : c->fixed);
    pg.quality  = (uint8_t)(c->qn ? c->qsum / c->qn : 0);
    if (c->signal) {
        pg.offset_hz = (int16_t)c->signal->offset_hz;
        pg.deviation_hz = (uint16_t)c->signal->deviation_hz;
    }

    if (c->nbits == 0) {
        pg.type = 'T';
        snprintf(pg.text, sizeof(pg.text), "(tone)");
    } else {
        char alpha[LAP_PAGER_TEXT], num[LAP_PAGER_TEXT];
        uint8_t am[LAP_PAGER_TEXT/8] = {0}, nm[LAP_PAGER_TEXT/8] = {0};
        const int an = spell(c, 7, alpha, am), nn = spell(c, 4, num, nm);
        const int alpha_score = pocsag_text_score(alpha, an);
        int digits = 0, here = 0, letters = 0, seen = 0;
        for (int i = 0; i < nn; i++) { digits += num[i] >= '0' && num[i] <= '9'; here += num[i] != LAP_PAGER_LOST; }
        for (int i = 0; i < an; i++) {
            letters += (alpha[i] >= 'A' && alpha[i] <= 'Z') || (alpha[i] >= 'a' && alpha[i] <= 'z');
            seen += alpha[i] != LAP_PAGER_LOST;
        }
        const char *say = alpha;
        if (c->func == 3 || alpha_score >= 70) pg.type = 'A';
        else if (here > 0 && digits * 100 >= here * NUM_CONFIDENT_PCT) { pg.type = 'N'; say = num; }
        else {
            pg.type = '?';
            if ((seen ? letters * 100 / seen : 0) <= (here ? digits * 100 / here : 0)) say = num;
        }
        int gone = 0;
        for (const char *t = say; *t; ++t) gone += *t == LAP_PAGER_LOST;
        pg.lost = (uint8_t)(gone > 255 ? 255 : gone);
        memcpy(pg.text, say, sizeof(pg.text));
        memcpy(pg.mended, say == num ? nm : am, sizeof(pg.mended));
    }
    c->sink(c->user, &pg);
    c->nbits = 0;
    c->have_addr = false;
}

/* The signal went away in the middle: whatever followed is missing. */
static void poc_cut(pager_poc_t *c)
{
    for (int k = 0; c->have_addr && c->nbits && k < 20 && c->nbits < POC_BITS; ++k) c->bits[c->nbits++] = 2;
    poc_flush(c);
}

static bool poc_word(pager_poc_t *c, uint32_t cw, int slot, int fixed, float quality)
{
    int off = 0;
    for (uint32_t d = cw ^ POCSAG_IDLE; d; d &= d - 1) ++off;
    if (!cw || cw == 0xFFFFFFFFu) fixed = -1;           /* a tone that stays is a codeword too, on paper */
    if (fixed < 0) ++c->poor; else ++c->good;
    if (off <= (fixed < 0 ? 5 : 0)) { poc_flush(c); return true; }
    if (!(cw & 0x80000000u)) {
        poc_flush(c);
        if (fixed < 0) return false;
        c->addr = ((cw >> 13) & 0x3FFFFu) << 3 | (uint32_t)(slot / 2);
        c->func = (int)((cw >> 11) & 3u);
        c->have_addr = true;
        c->fixed = c->qsum = c->qn = 0;
    } else {
        if (!c->have_addr) return fixed >= 0;
        for (int b = 30; b >= 11 && c->nbits < POC_BITS; b--)
            c->bits[c->nbits++] = (uint8_t)(fixed < 0 ? 2 : (fixed ? 4 : 0) | ((cw >> b) & 1u));
    }
    if (fixed > 0) c->fixed += fixed;
    c->qsum += (int)(quality * 100);
    ++c->qn;
    return fixed >= 0;
}


int lap_pager_same(lap_pager_page_t *a, const lap_pager_page_t *b)
{
    if (a->address != b->address || a->protocol != b->protocol || a->function != b->function || a->type != b->type) return -1;
    const int n = (int)strlen(a->text);
    if (n != (int)strlen(b->text)) return -1;
    int agree = 0;
    for (int i = 0; i < n; ++i) {
        const bool lost = a->text[i] == LAP_PAGER_LOST || b->text[i] == LAP_PAGER_LOST;
        if (lost) continue;
        if (a->text[i] == b->text[i]) ++agree;
        else if (!lap_pager_mended(a,i) && !lap_pager_mended(b,i)) return -1;
    }
    if (agree*2 < n) return -1;                         /* too little left to know them by */
    int filled = 0, gone = 0;
    for (int i = 0; i < n; ++i) {
        const bool sure = b->text[i] != LAP_PAGER_LOST && !lap_pager_mended(b,i);
        if (a->text[i] == LAP_PAGER_LOST && b->text[i] != LAP_PAGER_LOST) {
            a->text[i] = b->text[i];
            if (lap_pager_mended(b,i)) lap_pager_mend(a,i);
            ++filled;
        } else if (sure && lap_pager_mended(a,i)) {         /* the sure copy decides */
            a->text[i] = b->text[i];
            a->mended[i >> 3] &= (uint8_t)~(1u << (i & 7));
        }
        gone += a->text[i] == LAP_PAGER_LOST;
    }
    a->lost = (uint8_t)(gone > 255 ? 255 : gone);
    return filled;
}

/* ---- FLEX ---- */
#define WORDS FLEX_WORDS
#define BAD_WORD UINT32_MAX
static const pager_flex_mode_t pager_flex_modes[5] = {
    {0x870c,1600,2,LAP_PAGER_1600_2}, {0x7b18,3200,2,LAP_PAGER_3200_2},
    {0xb068,1600,4,LAP_PAGER_3200_4}, {0xdea0,3200,4,LAP_PAGER_6400_4},
    {0x4c7c,3200,4,LAP_PAGER_6400_4}
};

/* The first 21 bits on air are the payload, least significant bit first. */
static uint32_t payload(const float *level, float quality, int *fixed)
{
    uint32_t cw, value = 0;
    float cost = 0;
    const int n = lap_pager_code(level, &cw, &cost);
    if (n < 0 || cost > 2.0f || quality < 0.45f) return BAD_WORD;
    *fixed += n;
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
static bool message(lap_pager_page_t *p, const uint32_t *w, const bool *mended, int n, uint32_t v,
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
                for (int i = 0; i < 5; ++i) p->text[3+i] = extra == BAD_WORD ? LAP_PAGER_LOST : digits[(extra >> (4*i)) & 15];
                if (extra == BAD_WORD) p->lost = 5;
            }
        } else strcpy(p->text, "(tone)");
        return true;
    }
    if (type != 5 && type != 3 && type != 4 && type != 7) return false;
    int start = (v >> 7) & 127;
    int len = type == 5 ? (int)(v >> 14) : (int)((v >> 14) & 7) + 1;
    if (len <= 0 || start < vector+1 || start+len-extended > n) return false;
    int used = 0, bits = 0, digit = 0, gone = 0, good = 0;
    int skip = type == 7 ? 10 : 2;
    int fragment = 3;
    bool part = false;
    p->type = type == 5 ? 'A' : 'N';
    for (int i = 0; i < len; ++i) {
        uint32_t x = w[extended && !i ? vector+1 : start+i-extended];
        const int from = extended && !i ? vector+1 : start+i-extended;
        const bool bad = x == BAD_WORD;
        good += !bad;
        if (type == 5) {
            if (!i) { if (!bad) fragment = (x >> 11) & 3; continue; }
            for (int shift = (i == 1 && fragment == 3 ? 7 : 0); shift <= 14; shift += 7) {
                char ch = (x >> shift) & 127;
                if (bad) ch = LAP_PAGER_LOST;
                else if (ch == LAP_PAGER_LOST) ch = ' ';
                if (ch != 3 && ch && used < LAP_PAGER_TEXT-1) { if (mended[from] && !bad) lap_pager_mend(p, used); p->text[used++] = ch; gone += bad; }
            }
        } else {
            for (int j = 0; j < 21; ++j) {
                if (skip) { --skip; continue; }
                digit |= ((x >> j) & 1) << bits;
                part |= bad;
                if (mended[from]) lap_pager_mend(p, used);
                if (++bits == 4) {
                    p->text[used++] = part ? LAP_PAGER_LOST : digits[digit];
                    gone += part;
                    bits = digit = 0;
                    part = false;
                }
            }
        }
    }
    if (!good) return false;
    if (type != 5) while (used && p->text[used-1] == ' ') --used;
    p->text[used] = 0;
    p->lost = (uint8_t)(gone > 255 ? 255 : gone);
    return true;
}

static void block_done(pager_flex_t *f, int phase, int n, float quality)
{
    uint32_t *w = f->words[phase];
    for (int i = 0; i < 8; ++i) {
        int fixed = 0;
        const int at = n-8+i;
        const uint32_t x = w[at] = payload(f->level[phase][i], quality, &fixed);
        ++f->signal->words;
        f->signal->lost += x == BAD_WORD;
        f->signal->repaired += fixed > 0;
        f->signal->bits_fixed += (uint32_t)fixed;
        f->mended[phase][at] = fixed > 0;
        f->fixed[phase] += fixed;
    }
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
        if (cap && !f->reported[phase][i] && checksum(w[vector]) && (!extended || vector+1 < n)) {
            const pager_flex_mode_t *m = &pager_flex_modes[f->mode];
            lap_pager_page_t page;
            memset(&page, 0, sizeof(page));
            page.address = cap;
            page.protocol = LAP_PAGER_FLEX;
            page.levels = m->levels;
            page.baud = (uint16_t)(m->symbols * (m->levels == 4 ? 2 : 1));
            page.fixed = (uint8_t)(f->fixed[phase] > 255 ? 255 : f->fixed[phase]);
            page.quality = (uint8_t)(quality * 100);
            page.offset_hz = (int16_t)f->signal->offset_hz;
            page.deviation_hz = (uint16_t)f->signal->deviation_hz;
            if (message(&page, w, f->mended[phase], n, w[vector], vector, extended)) {
                f->reported[phase][i] = true;
                if (f->sink) f->sink(f->user,&page);
            }
        }
        if (extended) ++i;
    }
}

static void flex_init(pager_flex_t *f, lap_pager_sink_fn sink, void *user, lap_pager_signal_t *signal)
{
    memset(f,0,sizeof(*f));
    f->sink = sink;
    f->user = user;
    f->signal = signal;
}

static int flex_header(uint64_t sync, int filter, int *polarity)
{
    unsigned distance = popcount32((uint32_t)(sync >> 16) ^ 0xa6c6aaaau);
    if (distance > 4 && distance < 28) return -1;
    *polarity = distance <= 4 ? 1 : -1;
    uint64_t s = *polarity > 0 ? sync : ~sync;
    unsigned hi = (unsigned)(s >> 48), lo = (unsigned)~s & 65535;
    /* the code comes twice: both halves count, 32 bits in all */
    int best = -1;
    unsigned least = 7;
    for (int i = 0; i < 5; ++i) {
        const unsigned off = popcount32(hi ^ pager_flex_modes[i].code) + popcount32(lo ^ pager_flex_modes[i].code);
        if (off < least) { least = off; best = i; }
    }
    return best >= 0 && (filter == LAP_PAGER_ALL || filter == pager_flex_modes[best].filter) ? best : -1;
}

static bool flex_info(const float *level)
{
    int fixed = 0;
    return checksum(payload(level, 1.0f, &fixed));
}

static void flex_begin(pager_flex_t *f, int mode)
{
    f->mode = mode;
    f->bit = 0;
    f->bank = f->qn = 0;
    f->qsum = 0;
    memset(f->fixed,0,sizeof(f->fixed));
    memset(f->reported,0,sizeof(f->reported));
    for (int p = 0; p < 4; ++p) for (int i = 0; i < WORDS; ++i) f->words[p][i] = BAD_WORD;
}

static bool flex_symbol(pager_flex_t *f, float sign, float inner, float quality)
{
    const pager_flex_mode_t *m = &pager_flex_modes[f->mode];
    const bool fast = m->symbols == 3200;
    const int lane = fast && f->bank ? 2 : 0, w = f->bit & 7, b = (f->bit >> 3) & 31;
    f->level[lane][w][b] = sign;
    if (m->levels == 4) f->level[lane+1][w][b] = inner;
    f->qsum += quality;
    ++f->qn;
    f->bank ^= fast;
    if (f->bank) return false;
    if ((f->bit & 255) == 255) {
        const float q = f->qsum / f->qn;
        const int n = (int)(f->bit/256)*8 + 8;
        f->signal->quality = q;
        for (int p = 0; p < (fast ? 4 : 2); ++p) if (!(p & 1) || m->levels == 4) block_done(f, p, n, q);
        f->qsum = 0;
        f->qn = 0;
    }
    return ++f->bit == WORDS*32;
}

/* ---- from samples to bits ---- */
enum { TAPS = 49, FIR = 64, BLOCK = 512, SPEC = 256, CUM = 2048, PHASES = 8, STEP = 8 };
#define Q16 65536
typedef int64_t tick_t;                 /* samples after the filter, 16 bits behind the point; a bit fits 32 bits, and to
                                           or from float goes through those: the board exports no 64-bit conversion */

typedef struct {                        /* one speed being listened for */
    tick_t next, bit;                   /* the next look; the length of a bit */
    uint64_t sr[PHASES];
    int phase, wait;
    float best;
    tick_t best_at;
    int mode, polarity;
    unsigned alternating;
} hunt_t;

struct lap_pager {
    bool open;
    int filter;
    unsigned rate, step, pos, phase;
    float fs;
    float mix_c, mix_s, mix_dc, mix_ds;  /* turns the lane's offset to the middle */
    bool mixed;
    float dc_i, dc_q, dc_gain;
    float taps[TAPS], fi[2*FIR], fq[2*FIR];
    float block[2][2*BLOCK];
    int cur, fill;
    bool have;                          /* the other block is waiting for its turn */
    float spec[SPEC];
    float c, d;                         /* middle and deviation in Hz */
    float turn_c[4], turn_s[4], step_c[4], step_s[4];   /* high, low, inner high, inner low */
    bool four;
    uint32_t acc[4][2], cum[4][2][CUM];
    uint32_t count;
    hunt_t poc[3], flex;
    /* in a batch */
    int batch;                          /* 1 + the speed, 0 for none */
    tick_t at;
    int bitno, slot, bad, invert;
    float level[32], tone, early, late;
    /* in a frame */
    int frame;                          /* 0 none, 1 the information word, 2 data */
    int symbol;
    pager_poc_t poc_text[3];
    pager_flex_t flex_text;
    lap_pager_signal_t signal;
    bool active;
};
typedef struct lap_pager lane_t;

static float hann[SPEC];
static lap_fft_t fft;
static const int bauds[3] = {512, 1200, 2400};
#define PI 3.14159265f

static void make_taps(float *taps, unsigned rate)
{
    const float fc = fminf(8000.0f / rate, 0.42f);
    float sum = 0;
    for (int k = 0; k < TAPS; ++k) {
        const int n = k - TAPS/2;
        const float v = n ? sinf(2*PI*fc*n)/(PI*n) : 2*fc;
        taps[k] = v * (0.54f - 0.46f*cosf(2*PI*k/(TAPS-1)));
        sum += taps[k];
    }
    for (int k = 0; k < TAPS; ++k) taps[k] /= sum;
    if (fft.n == SPEC) return;
    for (int k = 0; k < SPEC; ++k) hann[k] = 0.5f - 0.5f*cosf(2*PI*k/SPEC);
    lap_fft_init(&fft, SPEC);
}

static void set_tones(lane_t *l)
{
    const float hz[4] = { l->c + l->d, l->c - l->d, l->c + l->d/3, l->c - l->d/3 };
    for (int t = 0; t < 4; ++t) {
        l->step_c[t] = cosf(2*PI*hz[t]/l->fs);
        l->step_s[t] = -sinf(2*PI*hz[t]/l->fs);
    }
    l->signal.offset_hz = l->c;
    l->signal.deviation_hz = l->d;
}

static void hunt_from(lane_t *l, tick_t at)
{
    for (int i = 0; i < 4; ++i) {
        hunt_t *h = i < 3 ? &l->poc[i] : &l->flex;
        const int baud = i < 3 ? bauds[i] : 1600;
        const tick_t bit = (int32_t)(l->fs * Q16 / baud + 0.5f);
        memset(h, 0, sizeof(*h));
        h->bit = bit;
        h->next = at + bit;
    }
}

size_t lap_pager_bytes(void) { return sizeof(lane_t); }
const lap_pager_signal_t *lap_pager_signal(const lap_pager_t *l) { return &l->signal; }

void lap_pager_init(lap_pager_t *l, unsigned rate, int offset_hz, int mode, lap_pager_sink_fn sink, void *user)
{
    memset(l, 0, sizeof(*l));
    for (int i = 0; i < 3; ++i) poc_init(&l->poc_text[i], bauds[i], sink, user, &l->signal);
    flex_init(&l->flex_text, sink, user, &l->signal);
    if (rate < 16000) return;
    make_taps(l->taps, rate);
    l->open = true;
    l->filter = mode;
    l->rate = rate;
    l->step = rate / 31250 ? rate / 31250 : 1;
    l->fs = (float)rate / l->step;
    l->dc_gain = 16.0f / rate;
    l->mixed = offset_hz != 0;
    l->mix_c = 1;
    l->mix_dc = cosf(2*PI*offset_hz/rate);
    l->mix_ds = -sinf(2*PI*offset_hz/rate);
    l->d = 4600;                                            /* until one is measured */
    for (int t = 0; t < 4; ++t) l->turn_c[t] = 1;
    set_tones(l);
    l->signal.offset_hz = l->signal.deviation_hz = 0;
    hunt_from(l, 0);
}

/* ---- where the two tones are ---- */
static void find_tones(lane_t *l, const float *z)
{
    static float re[SPEC], im[SPEC], p[SPEC], hump[SPEC];
    for (int k = 0; k < SPEC; ++k) l->spec[k] *= 0.6f;
    for (int at = 0; at + SPEC <= BLOCK; at += SPEC) {
        for (int k = 0; k < SPEC; ++k) { re[k] = z[2*(at+k)]*hann[k]; im[k] = z[2*(at+k)+1]*hann[k]; }
        lap_fft_run(&fft, re, im);
        for (int k = 0; k < SPEC; ++k) l->spec[k] += re[k]*re[k] + im[k]*im[k];
    }
    const float hz = l->fs / SPEC;
    const int half = (int)(600 / hz) + 1, edge = (int)(8000 / hz);
    float total = 0;
    int cells = 0;
    for (int k = -edge; k <= edge; ++k) { p[k + edge] = l->spec[k & (SPEC-1)]; total += p[k + edge]; ++cells; }
    if (total <= 0) { l->signal.carrier = false; return; }
    for (int k = 0; k < cells; ++k) {                       /* a hump as wide as the keying makes it */
        float s = 0;
        for (int j = -half; j <= half; ++j) if (k+j >= 0 && k+j < cells) s += p[k+j] * (float)(half + 1 - (j < 0 ? -j : j));
        hump[k] = s;
    }
    const int cmax = (int)(3000 / hz), dmin = (int)(2000 / hz), dmax = (int)(5400 / hz);
    float best = 0;
    int bc = 0, bd = 0;
    const float wider = 0.25f/(dmax - dmin), aside = 0.1f/cmax;
    for (int c = -cmax; c <= cmax; ++c) for (int d = dmin; d <= dmax; ++d) {
        if (edge + c - d < 0 || edge + c + d >= cells) continue;
        const float a = hump[edge + c - d], b = hump[edge + c + d];
        /* both must be there; the outer pair of four tones, and the nearer middle, win a tie */
        const float s = (a < b ? a + 0.2f*b : b + 0.2f*a) * (1 + wider*(d - dmin)) * (1 - aside*(c < 0 ? -c : c));
        if (s > best) { best = s; bc = c; bd = d; }
    }
    if (!bd) return;
    float at[2], in = 0;
    for (int side = 0; side < 2; ++side) {
        const int mid = edge + bc + (side ? -bd : bd);
        float sum = 0, mom = 0;
        for (int j = -half; j <= half; ++j) if (mid+j >= 0 && mid+j < cells) { sum += p[mid+j]; mom += p[mid+j]*(mid+j-edge); }
        at[side] = mom / (sum > 0 ? sum : 1) * hz;
        in += sum;
    }
    const int wide = 2*(2*half + 1);
    l->signal.carrier = in * (cells - wide) > 2.2f * wide * (total - in);
    if (!l->signal.carrier) return;
    const float c = (at[0] + at[1])/2, d = (at[0] - at[1])/2;
    const bool near = fabsf(c - l->c) < 350 && fabsf(d - l->d) < 350;
    if ((l->batch || l->frame) && !near) return;
    const float g = l->batch || l->frame ? 0.05f : near ? 0.4f : 1.0f;
    l->c += g*(c - l->c);
    l->d += g*(d - l->d);
    set_tones(l);
}

/* ---- how much of a tone there was ---- */
static inline float upto(const uint32_t *a, uint32_t from, tick_t t)
{
    const uint32_t i = (uint32_t)(t >> 16), x = a[i & (CUM-1)];
    return (float)(int32_t)(x - from) + (float)(int32_t)(a[(i+1) & (CUM-1)] - x) * ((float)(t & 65535) * (1.0f/65536));
}
static float tone(const lane_t *l, int k, tick_t end, tick_t len)
{
    const tick_t begin = end - len;
    if (begin < 0) return 0;
    const uint32_t i0 = l->cum[k][0][(begin >> 16) & (CUM-1)], q0 = l->cum[k][1][(begin >> 16) & (CUM-1)];
    const float i = upto(l->cum[k][0], i0, end) - upto(l->cum[k][0], i0, begin);
    const float q = upto(l->cum[k][1], q0, end) - upto(l->cum[k][1], q0, begin);
    return sqrtf(i*i + q*q);
}
/* Which of the two was stronger, to whole samples: enough to look for a sync word,
   and that is asked 46,000 times a second. */
static inline bool higher(const lane_t *l, tick_t end, tick_t len)
{
    const uint32_t e = (uint32_t)((end + Q16/2) >> 16) & (CUM-1), b = (uint32_t)((end - len + Q16/2) >> 16) & (CUM-1);
    const float hi = (float)(int32_t)(l->cum[0][0][e] - l->cum[0][0][b]), hq = (float)(int32_t)(l->cum[0][1][e] - l->cum[0][1][b]);
    const float li = (float)(int32_t)(l->cum[1][0][e] - l->cum[1][0][b]), lq = (float)(int32_t)(l->cum[1][1][e] - l->cum[1][1][b]);
    return hi*hi + hq*hq > li*li + lq*lq;
}
/* Above 0: more of the high tone. all: both together. */
static float lean(const lane_t *l, tick_t end, tick_t len, float *all)
{
    const float a = tone(l, 0, end, len), b = tone(l, 1, end, len);
    *all = a + b;
    return a - b;
}
/* How well n bits up to `end` go with a pattern, -1..1. */
static float match(const lane_t *l, tick_t end, tick_t bit, uint64_t pattern, int n)
{
    float with = 0, all = 0;
    for (int k = 0; k < n; ++k) {
        float t;
        const float v = lean(l, end - k*bit, bit, &t);
        with += pattern >> k & 1 ? v : -v;
        all += t;
    }
    return all > 0 ? with / all : 0;
}

static void put_symbol(lane_t *l, float v)
{
    v *= 127;
    l->signal.symbol[l->signal.symbols++ % LAP_PAGER_SYMBOLS] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : v);
}

/* Looks eight times a bit, keeps the eight rows of bits apart, and takes the sync
   word where it fits best. True when it is time to take it. */
enum { SURE_POC = 58, SURE_FLEX = 50 };                    /* percent of a perfect match */
static bool hunt(lane_t *l, hunt_t *h, int which, tick_t now)
{
    while (h->next <= now) {
        uint64_t *sr = &h->sr[h->phase];
        *sr = *sr << 1 | higher(l, h->next, h->bit);
        float fit = 0;
        if (which < 3) {
            const uint32_t w = (uint32_t)*sr;
            const int off = (int)popcount32(w ^ POCSAG_FSC);
            if (off <= 4 || off >= 28) {
                fit = match(l, h->next, h->bit, off <= 4 ? POCSAG_FSC : (uint32_t)~POCSAG_FSC, 32);
                /* bits as clear as these are not wrong: something else that looks alike */
                const int wrong = off <= 4 ? off : 32 - off;
                if (fit * 100 < SURE_POC || (fit > 0.80f && wrong > 1) || (fit > 0.70f && wrong > 2)) fit = 0;
                if (fit > h->best) h->polarity = off <= 4;
            } else if (!l->active) {
                const unsigned odd = popcount32(w ^ 0xAAAAAAAAu);
                if ((odd <= 1 || odd >= 31) && match(l, h->next, h->bit, w, 32) * 100 >= SURE_POC) l->active = true;
            }
        } else {
            int pol;
            const int mode = flex_header(~*sr, l->filter, &pol);
            if (mode >= 0) {
                fit = match(l, h->next, h->bit, *sr, 64);
                if (fit * 100 < SURE_FLEX) fit = 0;
                if (fit > h->best) { h->polarity = pol; h->mode = mode; }
            }
        }
        if (fit > h->best) { h->best = fit; h->best_at = h->next; h->wait = PHASES/2; }
        h->phase = (h->phase + 1) % PHASES;
        h->next += h->bit / PHASES;
        if (h->best > 0 && --h->wait <= 0) return true;
    }
    return false;
}

/* A step to the side where the symbols are clearer. */
static tick_t nudge(lane_t *l, tick_t bit, float all)
{
    float by = all > 0 ? 0.15f * (l->late - l->early) / all : 0;
    l->late = l->early = 0;
    by = by > 0.05f ? 0.05f : by < -0.05f ? -0.05f : by;
    return (int32_t)(by * (float)(int32_t)bit);
}

static void batch(lane_t *l, tick_t now)
{
    const int k = l->batch - 1;
    const tick_t bit = l->poc[k].bit, side = bit/7;
    while (l->batch && l->at + bit + side <= now) {
        l->at += bit;
        float all, un;
        const float v = lean(l, l->at, bit, &all);
        l->early += fabsf(lean(l, l->at - side, bit, &un));
        l->late += fabsf(lean(l, l->at + side, bit, &un));
        l->level[l->bitno] = l->invert ? -v : v;
        l->tone += all;
        put_symbol(l, all > 0 ? v/all : 0);
        if (++l->bitno < 32) continue;
        l->bitno = 0;
        float sum = 0, cost = 0;
        for (int i = 0; i < 32; ++i) sum += fabsf(l->level[i]);
        const float q = l->tone > 0 ? sum/l->tone : 0;
        l->signal.quality = q;
        l->at += nudge(l, bit, sum);
        if (l->slot == 16) {
            float with = 0;
            for (int i = 0; i < 32; ++i) with += POCSAG_FSC >> (31-i) & 1 ? l->level[i] : -l->level[i];
            l->slot = 0;
            if (l->tone > 0 && with/l->tone >= 0.42f) l->active = true;
            else { if (q >= 0.5f) poc_cut(&l->poc_text[k]); else poc_flush(&l->poc_text[k]); l->batch = 0; }
        } else {
            uint32_t cw;
            int fixed = lap_pager_code(l->level, &cw, &cost);
            /* a new address is only believed when it came through nearly clean */
            if (q < 0.45f || cost > (cw >> 31 ? 2.0f : 1.2f)) {
                fixed = -1;
                cw = 0;
                for (int i = 0; i < 32; ++i) cw |= (uint32_t)(l->level[i] > 0) << (31-i);
            }
            const bool good = poc_word(&l->poc_text[k], cw, l->slot++, fixed, q);
            ++l->signal.words;
            if (good) {
                l->active = true;
                l->bad = 0;
                if (fixed > 0) { ++l->signal.repaired; l->signal.bits_fixed += (uint32_t)fixed; }
            } else {
                ++l->signal.lost;
                if (++l->bad >= 3 && (q < 0.45f || !l->poc_text[k].good)) { poc_cut(&l->poc_text[k]); l->batch = 0; }
            }
        }
        l->tone = 0;
        if (!l->batch) hunt_from(l, l->at);
    }
}

static void frame(lane_t *l, tick_t now)
{
    const pager_flex_mode_t *m = &pager_flex_modes[l->flex.mode];
    while (l->frame) {
        const tick_t bit = l->frame == 1 ? l->flex.bit : (int32_t)(l->fs * Q16 / m->symbols + 0.5f), side = bit/7;
        if (l->at + bit + side > now) return;
        l->at += bit;
        float all, un;
        if (l->frame == 1) {                                /* 16 bits of marker, 32 of information */
            const float v = -lean(l, l->at, bit, &all) * l->flex.polarity;
            put_symbol(l, all > 0 ? -v*l->flex.polarity/all : 0);
            if (l->symbol >= 16) l->level[l->symbol - 16] = -v;
            if (++l->symbol < 48) continue;
            if (!flex_info(l->level)) { l->frame = 0; hunt_from(l, l->at); return; }
            l->active = true;
            l->frame = 2;
            l->symbol = 0;
            l->early = l->late = l->tone = 0;
            l->at += (int32_t)(l->fs * Q16 / 40);            /* 25 ms at the new speed to settle on */
            flex_begin(&l->flex_text, l->flex.mode);
            continue;
        }
        const float hi = tone(l, 0, l->at, bit), lo = tone(l, 1, l->at, bit);
        float sign, inner = 0, sure;
        if (m->levels == 4) {
            const float hi2 = tone(l, 2, l->at, bit), lo2 = tone(l, 3, l->at, bit);
            const float up = hi > hi2 ? hi : hi2, down = lo > lo2 ? lo : lo2;
            sign = up - down;
            inner = (hi2 > lo2 ? hi2 : lo2) - (hi > lo ? hi : lo);
            all = hi + lo + hi2 + lo2;
            const float top = up > down ? up : down;
            sure = all > 0 ? (top*4/all - 1)/3 : 0;
            sure = 0.45f + 0.55f*(sure - 0.33f)/0.67f;      /* on the scale of two tones */
            put_symbol(l, top > 0 ? (top == hi ? 0.9f : top == hi2 ? 0.3f : top == lo2 ? -0.3f : -0.9f) + 0.25f*(all - top)/all*(sign > 0 ? -1 : 1) : 0);
        } else {
            sign = hi - lo;
            all = hi + lo;
            sure = all > 0 ? fabsf(sign)/all : 0;
            put_symbol(l, all > 0 ? sign/all : 0);
        }
        l->early += fabsf(lean(l, l->at - side, bit, &un));
        l->late += fabsf(lean(l, l->at + side, bit, &un));
        l->tone += fabsf(hi - lo);
        if (++l->symbol >= 64) { l->at += nudge(l, bit, l->tone); l->symbol = 0; l->tone = 0; }
        if (flex_symbol(&l->flex_text, sign * l->flex.polarity, inner, sure)) {
            l->frame = 0;
            l->four = false;
            hunt_from(l, l->at);
        }
    }
}

static void take(lane_t *l, int which)
{
    hunt_t *h = which < 3 ? &l->poc[which] : &l->flex;
    l->active = true;
    l->at = h->best_at;
    /* between two of the looks */
    const float a = match(l, l->at - h->bit/PHASES, h->bit, which < 3 ? (h->polarity ? POCSAG_FSC : (uint32_t)~POCSAG_FSC) : 0, which < 3 ? 32 : 0);
    const float b = match(l, l->at + h->bit/PHASES, h->bit, which < 3 ? (h->polarity ? POCSAG_FSC : (uint32_t)~POCSAG_FSC) : 0, which < 3 ? 32 : 0);
    const float bend = 2*h->best - a - b;
    if (which < 3 && bend > 0) l->at += (int32_t)(0.5f/PHASES * (b - a) / bend * (float)(int32_t)h->bit);
    if (which < 3) l->poc_text[which].good = l->poc_text[which].poor = 0;
    l->bitno = l->slot = l->bad = l->symbol = 0;
    l->early = l->late = l->tone = 0;
    l->signal.protocol = which < 3 ? LAP_PAGER_POCSAG : LAP_PAGER_FLEX;
    h->best = 0;
    if (which < 3) {
        l->batch = which + 1;
        l->invert = !h->polarity;
        l->signal.baud = bauds[which];
        l->signal.levels = 2;
    } else {
        const pager_flex_mode_t *m = &pager_flex_modes[h->mode];
        l->frame = 1;
        l->four = m->levels == 4;
        l->signal.levels = m->levels;
        l->signal.baud = m->symbols * (m->levels == 4 ? 2 : 1);
    }
}

static void decide(lane_t *l)
{
    const tick_t now = ((tick_t)l->count - 1) * Q16;
    if (l->batch) batch(l, now);
    else if (l->frame) frame(l, now);
    else {
        for (int i = 0; i < 4; ++i) {
            if (i < 3 ? l->filter != LAP_PAGER_ALL && l->filter != LAP_PAGER_512 + i : l->filter != LAP_PAGER_ALL && l->filter < LAP_PAGER_1600_2) continue;
            if (hunt(l, i < 3 ? &l->poc[i] : &l->flex, i, now)) { take(l, i); break; }
        }
    }
    l->signal.locked = l->batch || l->frame;
}

static void demodulate(lane_t *l, const float *z, int n)
{
    const int tones = l->four ? 4 : 2;
    for (int at = 0; at < n; at += STEP) {
        const int m = n - at < STEP ? n - at : STEP;
        for (int t = 0; t < 4; ++t) {
            if (t >= 2 && !l->four && tones == 2) break;
            float c = l->turn_c[t], s = l->turn_s[t];
            const float dc = l->step_c[t], ds = l->step_s[t];
            uint32_t i = l->acc[t][0], q = l->acc[t][1];
            for (int k = 0; k < m; ++k) {
                const float re = z[2*(at+k)], im = z[2*(at+k)+1];
                i += (uint32_t)(int32_t)(re*c - im*s);
                q += (uint32_t)(int32_t)(re*s + im*c);
                const uint32_t to = (l->count + 1 + (uint32_t)k) & (CUM-1);
                l->cum[t][0][to] = i;
                l->cum[t][1][to] = q;
                const float n1 = c*dc - s*ds;
                s = c*ds + s*dc;
                c = n1;
            }
            const float fix = 1.5f - 0.5f*(c*c + s*s);
            l->turn_c[t] = c*fix;
            l->turn_s[t] = s*fix;
            l->acc[t][0] = i;
            l->acc[t][1] = q;
        }
        l->count += (uint32_t)m;
        decide(l);
    }
}

static void block(lane_t *l)
{
    find_tones(l, l->block[l->cur]);
    if (l->have) demodulate(l, l->block[!l->cur], BLOCK);
    l->have = true;
    l->cur = !l->cur;
    l->fill = 0;
}

bool lap_pager_iq(lap_pager_t *l, const int16_t *iq, int pairs)
{
    if (!l->open) return false;
    l->active = false;
    float c = l->mix_c, s = l->mix_s;
    for (int p = 0; p < pairs; ++p) {
        float re = iq[2*p], im = iq[2*p+1];
        l->dc_i += (re - l->dc_i) * l->dc_gain;
        l->dc_q += (im - l->dc_q) * l->dc_gain;
        re -= l->dc_i;
        im -= l->dc_q;
        if (l->mixed) {
            const float r = re*c - im*s, n1 = c*l->mix_dc - s*l->mix_ds;
            im = re*s + im*c;
            re = r;
            s = c*l->mix_ds + s*l->mix_dc;
            c = n1;
        }
        l->fi[l->pos] = l->fi[l->pos + FIR] = re;
        l->fq[l->pos] = l->fq[l->pos + FIR] = im;
        l->pos = (l->pos + 1) & (FIR-1);
        if (++l->phase < l->step) continue;
        l->phase = 0;
        const float *a = &l->fi[l->pos + FIR - TAPS], *b = &l->fq[l->pos + FIR - TAPS];
        re = l->taps[TAPS/2] * a[TAPS/2];
        im = l->taps[TAPS/2] * b[TAPS/2];
        for (int k = 0; k < TAPS/2; ++k) {          /* the same from both ends */
            re += l->taps[k] * (a[k] + a[TAPS-1-k]);
            im += l->taps[k] * (b[k] + b[TAPS-1-k]);
        }
        float *z = &l->block[l->cur][2*l->fill];
        z[0] = re * 64;                                     /* room for 61 of them in 31 bits */
        z[1] = im * 64;
        if (++l->fill == BLOCK) block(l);
    }
    const float fix = 1.5f - 0.5f*(c*c + s*s);
    l->mix_c = c*fix;
    l->mix_s = s*fix;
    return l->active;
}

void lap_pager_cut(lap_pager_t *l)
{
    if (l->batch) poc_cut(&l->poc_text[l->batch - 1]);
    l->batch = l->frame = 0;
    l->four = l->have = l->active = l->signal.locked = false;
    l->pos = l->phase = 0;
    l->fill = 0;
    memset(l->fi, 0, sizeof(l->fi));
    memset(l->fq, 0, sizeof(l->fq));
    memset(l->cum, 0, sizeof(l->cum));
    memset(l->acc, 0, sizeof(l->acc));
    l->count = 0;
    hunt_from(l, 0);
}

bool lap_pager_batch(lap_pager_t *l, const uint8_t *bytes, int n, int baud, bool inverted)
{
    bool active = false;
    for (int i = 0; i < 3; ++i) {
        if (bauds[i] != baud) continue;
        pager_poc_t *c = &l->poc_text[i];
        c->good = c->poor = 0;
        for (int w = 0; w < n / 4 && w < 16; ++w) {
            uint32_t cw = (uint32_t)bytes[4*w] << 24 | (uint32_t)bytes[4*w+1] << 16 | (uint32_t)bytes[4*w+2] << 8 | bytes[4*w+3];
            if (inverted) cw = ~cw;
            const int fixed = lap_pager_code_bits(&cw);
            active |= poc_word(c, cw, w, fixed, fixed < 0 ? 0.0f : 1.0f);
        }
    }
    return active;
}

void lap_pager_flush(lap_pager_t *l)
{
    if (!l->open) {
        for (int i = 0; i < 3; ++i) poc_flush(&l->poc_text[i]);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        memset(&l->block[l->cur][2*l->fill], 0, sizeof(float)*2*(size_t)(BLOCK - l->fill));
        block(l);
    }
}
