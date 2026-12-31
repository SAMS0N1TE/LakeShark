
#include "flex.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "ls_time.h"
#include "ls_decoded.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "ls_cold.h"

static const char *TAG = "flex";

/* The air format. A frame starts at 1600 symbols a second on two tones: the
   mode's 16 bits, the marker, the mode's bits turned round, 16 more bits and
   the frame information word. Then come 25 ms of dotting and 1.76 s of data at
   the mode's own speed: eleven blocks of eight words in each of one, two or
   four phases, every block interleaved. A word is BCH(31,21) with even parity,
   its 21 bits sent lowest first. */
#define FLEX_MARKER     0xA6C6AAAAu
#define FLEX_BCH_POLY   0x769u
#define SYNC_TOL        4      /* wrong bits accepted in the marker */
#define MODE_TOL        6      /* and in the two copies of the mode, 32 bits */
#define WORDS           88
#define BAD_WORD        UINT32_MAX
#define HEAD_BITS       64

static const struct { uint16_t code; uint8_t mode; } CODES[] = {
    {0x870C, LS_FLEX_MODE_1600_2}, {0x7B18, LS_FLEX_MODE_3200_2}, {0xB068, LS_FLEX_MODE_3200_4},
    {0xDEA0, LS_FLEX_MODE_6400_4}, {0x4C7C, LS_FLEX_MODE_6400_4},
};
static const int MODE_BIT_RATE[4] = { 1600, 3200, 3200, 6400 };
static const int MODE_SYM_RATE[4] = { 1600, 3200, 1600, 3200 };
static const int MODE_LEVELS  [4] = { 2, 2, 4, 4 };
#define HEAD_RATE 1600

typedef enum {
    ST_HUNT = 0,   /* the last 64 symbols against the header */
    ST_INFO,       /* 16 bits, then the frame information word */
    ST_SETTLE,     /* dotting at the mode's own speed */
    ST_DATA,
} fstate_t;

struct flex_ctx {
    fm_state_t    *out;
    flex_page_fn sink;
    void *sink_user;
    ls_flex_mode_t mode;

    /* Bit slicer / timing loop */
    float inc, acc;
    float sum;
    int   summed;
    float thr;
    int   prev_slice;
    int   idle_run;

    /* The hunt: bits and levels of the last 64 symbols */
    uint64_t sr;
    float    lvl[HEAD_BITS];
    uint8_t  lvl_at;
    int      near_min;

    /* The frame under way */
    fstate_t st;
    int      polarity;          /* 1: the higher tone is a one */
    float    dev;               /* the outer tones, beside thr */
    int      left;
    uint32_t reg;
    int      bit, bank;         /* bits done in each phase; 3200 symbols alternate two banks */
    uint32_t raw[4][8];         /* the block coming in, by phase and word */
    uint32_t words[4][WORDS];   /* 21 bits each */
    uint32_t told[4][3];        /* address words already given as a page */

    bool           synced;
    ls_flex_mode_t detected_mode;
    uint32_t       n_frames;
    uint32_t       n_pages;
    uint32_t       n_cwerr;
};

static int popcount32(uint32_t v)
{
    int n = 0; while (v) { v &= v - 1; n++; } return n;
}

/* Parity in bit 10, the BCH remainder below it: 0 for a codeword. */
static uint32_t syndrome(uint32_t cw)
{
    uint32_t reg = cw >> 1;
    for (int b = 30; b >= 10; b--)
        if (reg & (1u << b)) reg ^= (FLEX_BCH_POLY << (b - 10));
    return (reg & 0x3FFu) | (uint32_t)(popcount32(cw) & 1) << 10;
}

/* Puts up to two bits right, as far as the code reaches. */
static bool bch_fix(uint32_t *cw)
{
    const uint32_t s = syndrome(*cw);
    if (!s) return true;
    uint32_t one[32];
    for (int i = 0; i < 32; i++) {
        one[i] = syndrome(1u << i);
        if (one[i] == s) { *cw ^= 1u << i; return true; }
    }
    for (int i = 0; i < 32; i++)
        for (int k = i + 1; k < 32; k++)
            if ((one[i] ^ one[k]) == s) { *cw ^= 1u << i | 1u << k; return true; }
    return false;
}

static uint32_t payload(uint32_t cw)
{
    uint32_t v = 0;
    if (!bch_fix(&cw)) return BAD_WORD;
    for (int k = 0; k < 21; k++) v |= ((cw >> (31 - k)) & 1u) << k;
    return v;
}

static bool checksum(uint32_t word)
{
    if (word == BAD_WORD) return false;
    unsigned sum = 0;
    for (; word; word >>= 4) sum += word & 15;
    return (sum & 15) == 15;
}

static void set_rate(flex_ctx_t *c, int symbols)
{
    /* Symbols end at 0.5; a new speed starts at the same edge. */
    const float inc = (float)symbols / (float)FM_DEMOD_RATE;
    if (c->inc > 0) c->acc = 0.5f + (c->acc - 0.5f) * inc / c->inc;
    c->inc = inc;
}

static void reset_hunt(flex_ctx_t *c)
{
    c->st = ST_HUNT;
    c->sr = 0;
    c->synced = false;
    c->idle_run = 0;
    set_rate(c, HEAD_RATE);
}

/* The capcode of a short or a long address, 0 for neither. */
static uint32_t capcode(uint32_t a, uint32_t b)
{
    if (a >= 0x8001 && a <= 0x1E0000) return a - 0x8000;
    if (b == BAD_WORD) return 0;
    if (a >= 1 && a <= 0x8000) {
        if (b >= 0x1F7FFF && b < 0x1FFFFF) return 2068480u + a + (0x1FFFFFu - b) * 32768u;
        if (b >= 0x1E0001 && b <= 0x1F0000) return 2068480u + a + (b - 1933312u) * 32768u;
    }
    return 0;
}

/* One message by its vector word, from the n words read so far. False while
   words of it are missing. Lost characters show as '?'. */
static bool message(fm_page_t *p, const uint32_t *w, int n, int vector, bool extended)
{
    static const char DIGITS[] = "0123456789 U -][";
    const uint32_t v = w[vector];
    const unsigned type = (v >> 4) & 7;
    int used = 0, good = 0;
    if (type == 2) {                                    /* the vector is all there is */
        p->type = 'T';
        if (((v >> 7) & 3) != 0) { snprintf(p->text, sizeof(p->text), "(tone)"); return true; }
        p->type = 'N';
        for (int i = 0; i < 3; i++) p->text[used++] = DIGITS[(v >> (9 + 4*i)) & 15];
        for (int i = 0; extended && i < 5; i++)
            p->text[used++] = w[vector+1] == BAD_WORD ? '?' : DIGITS[(w[vector+1] >> (4*i)) & 15];
        return true;
    }
    if (type != 5 && type != 3 && type != 4 && type != 7) return false;
    const int start = (v >> 7) & 127;
    const int len = type == 5 ? (int)(v >> 14) : (int)((v >> 14) & 7) + 1;
    if (len <= 0 || start < vector + 1 || start + len - extended > n) return false;
    p->type = type == 5 ? 'A' : 'N';
    int skip = type == 7 ? 10 : 2, digit = 0, bits = 0;
    bool part = false, first = false;
    for (int i = 0; i < len; i++) {
        const uint32_t x = w[extended && !i ? vector + 1 : start + i - extended];
        const bool bad = x == BAD_WORD;
        good += !bad;
        if (type == 5) {
            if (!i) { first = bad || ((x >> 11) & 3) == 3; continue; }  /* a later fragment has no signature */
            for (int shift = i == 1 && first ? 7 : 0; shift <= 14; shift += 7) {
                const char ch = bad ? '?' : (char)((x >> shift) & 127);
                if (!ch || ch == 3 || used >= FM_PAGE_TEXT_MAX - 1) continue;
                p->text[used++] = ch < 0x20 || ch == 0x7F ? ' ' : ch;
            }
        } else for (int j = 0; j < 21; j++) {
            if (skip) { skip--; continue; }
            digit |= (int)((x >> j) & 1) << bits;
            part |= bad;
            if (++bits < 4) continue;
            if (used < FM_PAGE_TEXT_MAX - 1) p->text[used++] = part ? '?' : DIGITS[digit];
            bits = digit = 0;
            part = false;
        }
    }
    while (used && p->text[used-1] == ' ') used--;
    p->text[used] = 0;
    return used && good * 2 > len;
}

static void give(flex_ctx_t *c, fm_page_t *pg)
{
    pg->ts_us    = esp_timer_get_time();
    pg->ts_epoch = ls_time_is_synced() ? (int64_t)time(NULL) : 0;
    pg->protocol = FM_PAGE_PROTOCOL_FLEX;
    pg->baud     = (uint16_t)MODE_BIT_RATE[c->mode];
    c->n_pages++;
    if (c->sink) { c->sink(c->sink_user, pg); return; }
    fm_state_t *o = c->out;
    o->pages[o->page_head] = *pg;
    o->page_head = (o->page_head + 1) % FM_PAGE_LOG_MAX;
    if (o->page_count < FM_PAGE_LOG_MAX) o->page_count++;
    ESP_LOGI(TAG, "flex page RIC=%lu type=%c '%s'",
             (unsigned long)pg->address, pg->type, pg->text);
    ls_decoded_t ev = { .kind = LS_DECODED_PAGE, .address = pg->address, .at_us = pg->ts_us,
                        .freq_hz = o->freq_hz };
    snprintf(ev.from, sizeof(ev.from), "FLEX");
    snprintf(ev.text, sizeof(ev.text), "%s", pg->text);
    ls_decoded_publish(&ev);
}

/* A block of eight words is in: read them, then give every message that is
   whole now. The first word says where the addresses and their vectors are. */
static void block_done(flex_ctx_t *c, int phase, int n)
{
    uint32_t *w = c->words[phase];
    for (int i = 0; i < 8; i++) {
        w[n - 8 + i] = payload(c->raw[phase][i]);
        c->n_cwerr += w[n - 8 + i] == BAD_WORD;
    }
    if (!checksum(w[0])) return;
    const int first = 1 + ((w[0] >> 8) & 3), vectors = (w[0] >> 10) & 63;
    if (vectors < first || 2*vectors - first > WORDS) return;
    for (int i = first; i < vectors; i++) {
        const uint32_t a = w[i];
        const int vector = vectors + i - first;
        if (vector >= n || a == BAD_WORD) break;        /* its size is unknown, so is the next one's place */
        const bool extended = a <= 0x8000 || a > 0x1E0000;
        const uint32_t cap = capcode(a, extended && i + 1 < vectors ? w[i+1] : BAD_WORD);
        if (cap && !(c->told[phase][i >> 5] >> (i & 31) & 1) && checksum(w[vector]) &&
            (!extended || vector + 1 < n)) {
            fm_page_t pg;
            memset(&pg, 0, sizeof(pg));
            pg.address = cap;
            if (message(&pg, w, n, vector, extended)) {
                c->told[phase][i >> 5] |= 1u << (i & 31);
                give(c, &pg);
            }
        }
        if (extended) i++;
    }
}

LS_COLD flex_ctx_t *flex_create(fm_state_t *out, ls_flex_mode_t mode)
{
    /* Four contexts run in parallel for rate/level detection. Their slicer
       and 256-bit deinterleave state are ordinary task data, never DMA/ISR
       data, so keep the set out of scarce internal RAM. */
    flex_ctx_t *c = heap_caps_calloc(1, sizeof(*c),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c) c = heap_caps_calloc(1, sizeof(*c),
                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!c) return NULL;
    c->out = out;
    flex_set_mode(c, mode);
    flex_reset(c);
    return c;
}

flex_ctx_t *flex_create_sink(flex_page_fn sink, void *user, ls_flex_mode_t mode) {
    flex_ctx_t *c = flex_create(NULL,mode);
    if (c) { c->sink=sink; c->sink_user=user; }
    return c;
}

void flex_destroy(flex_ctx_t *c) { if (c) heap_caps_free(c); }

void flex_set_mode(flex_ctx_t *c, ls_flex_mode_t mode)
{
    if ((int)mode < 0 || (int)mode >= 4) mode = LS_FLEX_MODE_1600_2;
    c->mode = mode;
}

void flex_seam(flex_ctx_t *c)
{
    c->inc = c->acc = c->thr = c->sum = 0.0f;
    c->prev_slice = c->summed = 0;
    reset_hunt(c);
}

void flex_reset(flex_ctx_t *c)
{
    flex_seam(c);
    c->near_min = 32;
    c->detected_mode = c->mode;
    c->n_frames = 0; c->n_pages = 0; c->n_cwerr = 0;
}

bool           flex_synced       (const flex_ctx_t *c) { return c && c->synced; }
ls_flex_mode_t flex_detected_mode(const flex_ctx_t *c) { return c ? c->detected_mode : LS_FLEX_MODE_1600_2; }
uint32_t       flex_n_frames     (const flex_ctx_t *c) { return c ? c->n_frames : 0; }
uint32_t       flex_n_pages      (const flex_ctx_t *c) { return c ? c->n_pages  : 0; }
uint32_t       flex_n_cwerr      (const flex_ctx_t *c) { return c ? c->n_cwerr  : 0; }
int            flex_near_min     (const flex_ctx_t *c) { return c ? c->near_min : 32; }

/* Two tones in the last 64 symbols that read as the header of this decoder's
   mode. The four modes run beside each other, each takes its own frames. */
static void hunt(flex_ctx_t *c, float win)
{
    c->lvl[c->lvl_at] = win;
    c->lvl_at = (c->lvl_at + 1) % HEAD_BITS;
    c->sr = c->sr << 1 | (win > 0.0f);
    /* A sender the right way round has its header upside down: a one is the lower tone. */
    const int off = popcount32((uint32_t)(c->sr >> 16) ^ ~FLEX_MARKER);
    const int near = off < 32 - off ? off : 32 - off;
    if (near < c->near_min) c->near_min = near;
    if (near > SYNC_TOL) return;
    const uint64_t head = off < 16 ? ~c->sr : c->sr;
    const uint32_t code = (uint32_t)(head >> 48) << 16 | (~(uint32_t)head & 0xFFFFu);
    int best = MODE_TOL + 1, mode = -1;
    for (int i = 0; i < (int)(sizeof(CODES) / sizeof(CODES[0])); i++) {
        const int d = popcount32(code ^ (CODES[i].code * 0x10001u));
        if (d < best) { best = d; mode = CODES[i].mode; }
    }
    if (mode != (int)c->mode) return;

    float hi = 0, lo = 0;
    int nh = 0;
    for (int i = 0; i < HEAD_BITS; i++) {
        if (c->lvl[i] > 0) { hi += c->lvl[i]; nh++; } else lo += c->lvl[i];
    }
    if (!nh || nh == HEAD_BITS) return;
    hi /= (float)nh; lo /= (float)(HEAD_BITS - nh);
    c->thr += (hi + lo) / 2;
    c->dev = (hi - lo) / 2;
    c->polarity = off < 16;
    c->synced = true;
    c->detected_mode = c->mode;
    c->n_frames++;
    c->st = ST_INFO;
    c->left = 48;
    c->reg = 0;
}

/* One symbol, `win` its mean beside the middle of the two tones. */
static void symbol(flex_ctx_t *c, float win)
{
    if (c->st == ST_HUNT) { hunt(c, win); return; }
    const uint32_t one = (win > 0.0f) == (c->polarity != 0);
    if (c->st == ST_INFO) {
        c->reg = c->reg << 1 | one;
        if (--c->left) return;
        if (!checksum(payload(c->reg))) { reset_hunt(c); return; }
        set_rate(c, MODE_SYM_RATE[c->mode]);
        c->st = ST_SETTLE;
        c->left = MODE_SYM_RATE[c->mode] / 40;
        return;
    }
    if (c->st == ST_SETTLE) {
        if (--c->left) return;
        c->st = ST_DATA;
        c->bit = c->bank = 0;
        memset(c->told, 0, sizeof(c->told));
        memset(c->words, 0xFF, sizeof(c->words));
        return;
    }
    const bool fast = MODE_SYM_RATE[c->mode] == 3200, four = MODE_LEVELS[c->mode] == 4;
    const int lane = c->bank ? 2 : 0, word = c->bit & 7;
    c->raw[lane][word] = c->raw[lane][word] << 1 | one;
    if (four) c->raw[lane+1][word] = c->raw[lane+1][word] << 1 | (fabsf(win) < c->dev * (2.0f/3));
    if (fast) { c->bank ^= 1; if (c->bank) return; }
    if ((++c->bit & 255) == 0)
        for (int p = 0; p < (fast ? 4 : 2); p++)
            if (four || !(p & 1)) block_done(c, p, c->bit / 32);
    if (c->bit == WORDS * 32) reset_hunt(c);
}

void flex_process(flex_ctx_t *c, const float *demod, int n)
{
    for (int i = 0; i < n; i++) {
        const float x = demod[i];
        const bool hunting = c->st == ST_HUNT;

        if (hunting) c->thr += 0.0015f * (x - c->thr);
        const float dev = x - c->thr;
        const int slice = dev > 0;
        /* Four tones are read off the middle of the symbol, where the filter
           before has settled. The symbol runs from 0.5 to 1.5. */
        if (c->st != ST_DATA || MODE_LEVELS[c->mode] == 2 || c->acc >= 0.7f || c->acc < 0.3f) {
            c->sum += dev;
            c->summed++;
        }

        if (slice == c->prev_slice) {
            if (++c->idle_run > FM_DEMOD_RATE / 4) reset_hunt(c);
        } else {
            c->idle_run = 0;
            c->acc -= (c->st == ST_DATA ? 0.04f : 0.10f) * (c->acc - 0.5f);
        }
        c->prev_slice = slice;

        const float old = c->acc;
        c->acc += c->inc;
        /* Transitions are pulled to 0.5, so the sum spans exactly one symbol. */
        if (old < 0.5f && c->acc >= 0.5f) {
            const float win = c->summed ? c->sum / (float)c->summed : 0;
            c->sum = 0.0f;
            c->summed = 0;
            symbol(c, win);
        }
        if (c->acc >= 1.0f) c->acc -= 1.0f;
    }
}
