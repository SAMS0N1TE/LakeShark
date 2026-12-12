/* SPDX-License-Identifier: GPL-3.0-only
 * Port of components/lakeshark/apps/fm/pocsag.c. */
#include "decoder.h"
#include <stdio.h>
#include <string.h>

#define POCSAG_FSC      0x7CD215D8u
#define POCSAG_IDLE     0x7A89C197u
#define POCSAG_BCH_POLY 0x769u
#define SYNC_TOL        2
#define MSG_BITS_MAX    640

typedef enum { ST_HUNT = 0, ST_BATCH } pstate_t;

struct pocsag_ctx {
    pager_sink_fn sink;
    void *sink_user;
    int   baud;

    int sample_rate;
    bool active;
    int alternating, last_bit;
    float inc;
    float acc;
    float thr;
    int   prev_slice;
    float sum;

    uint32_t sr;
    pstate_t st;
    int      invert;
    uint32_t cw;
    int      cw_bits;
    int      cw_idx;
    int      idle_run;

    int      have_addr;
    uint32_t cur_addr;
    int      cur_func;
    uint8_t  bits[MSG_BITS_MAX];
    int      nbits;


};

static uint32_t bch_syndrome(uint32_t cw)
{

    uint32_t reg = cw >> 1;
    for (int b = 30; b >= 10; b--) {
        if (reg & (1u << b)) reg ^= (POCSAG_BCH_POLY << (b - 10));
    }
    return reg & 0x3FFu;
}

static int even_parity_bad(uint32_t cw)
{
    uint32_t v = cw;
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
    return (int)(v & 1u);
}

int pager_check_codeword(uint32_t *cwp)
{
    uint32_t cw = *cwp;
    if (bch_syndrome(cw) == 0 && !even_parity_bad(cw)) return 0;
    for (int i = 0; i < 32; i++) {
        uint32_t t = cw ^ (1u << i);
        if (bch_syndrome(t) == 0 && !even_parity_bad(t)) { *cwp = t; return 1; }
    }
    return -1;
}

static int popcount32(uint32_t v)
{
    int n = 0; while (v) { v &= v - 1; n++; } return n;
}

static const char NUM_MAP[16] = {
    '0','1','2','3','4','5','6','7','8','9','*','U',' ','-',')','('
};


#define NUM_CONFIDENT_PCT 85

static int pocsag_text_score(const char *s, int n)
{
    if (n <= 0) return 0;

    int letters = 0, digits = 0, spaces = 0, punct = 0, weird = 0;
    int run = 0, maxrun = 0;

    for (int i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch > 0x7e) return 0;      /* control byte: not text at all */

        if (ch == ' ')                                      { spaces++;  run = 0; }
        else if ((ch >= 'A' && ch <= 'Z') ||
                 (ch >= 'a' && ch <= 'z'))                  { letters++; run++;   }
        else if (ch >= '0' && ch <= '9')                    { digits++;  run++;   }
        else if (strchr(".,:;'\"-/()!?@#&%+=*<>[]_", (char)ch)) { punct++;  run++;  }
        else                                                { weird++;   run++;   }

        if (run > maxrun) maxrun = run;
    }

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

static void flush_message(struct pocsag_ctx *c)
{
    if (!c->have_addr) { c->nbits = 0; return; }

    if (!c->sink) { c->nbits = 0; c->have_addr = 0; return; }

    pager_page_t pg;
    memset(&pg, 0, sizeof(pg));
    pg.address  = c->cur_addr;
    pg.function = (uint8_t)c->cur_func;
    pg.protocol = PAGER_POCSAG;
    pg.levels   = 2;
    pg.baud     = (uint16_t)c->baud;

    if (c->nbits == 0) {
        pg.type = 'T';
        snprintf(pg.text, sizeof(pg.text), "(tone)");
    } else {

        char alpha[PAGER_TEXT_MAX]; int an = 0;
        for (int i = 0; i + 7 <= c->nbits && an < PAGER_TEXT_MAX - 1; i += 7) {
            int ch = 0;
            for (int k = 0; k < 7; k++) ch |= (c->bits[i + k] & 1) << k;
            if (ch == 0) continue;
            alpha[an++] = (char)ch;
        }
        alpha[an] = 0;

        char num[PAGER_TEXT_MAX]; int nn = 0;
        for (int i = 0; i + 4 <= c->nbits && nn < PAGER_TEXT_MAX - 1; i += 4) {
            int v = 0;
            for (int k = 0; k < 4; k++) v |= (c->bits[i + k] & 1) << k;
            num[nn++] = NUM_MAP[v & 0xf];
        }
        num[nn] = 0;

        int alpha_score = pocsag_text_score(alpha, an);
        int num_digits  = 0;
        for (int i = 0; i < nn; i++) if (num[i] >= '0' && num[i] <= '9') num_digits++;

        if (c->cur_func == 3 || alpha_score >= 70) {
            pg.type = 'A';
            snprintf(pg.text, sizeof(pg.text), "%s", alpha);
        } else if (nn > 0 && num_digits * 100 >= nn * NUM_CONFIDENT_PCT) {
            pg.type = 'N';
            snprintf(pg.text, sizeof(pg.text), "%s", num);
        } else {
            int alpha_letters = 0;
            for (int k = 0; k < an; k++) {
                const char ch2 = alpha[k];
                if ((ch2 >= 'A' && ch2 <= 'Z') || (ch2 >= 'a' && ch2 <= 'z'))
                    alpha_letters++;
            }
            const int alpha_pct = an > 0 ? (alpha_letters * 100 / an) : 0;
            const int num_pct   = nn > 0 ? (num_digits   * 100 / nn) : 0;
            pg.type = '?';
            snprintf(pg.text, sizeof(pg.text), "%s",
                     (alpha_pct > num_pct) ? alpha : num);
        }
    }

    c->sink(c->sink_user, &pg);
    c->nbits = 0;
    c->have_addr = 0;
}

static void process_codeword(struct pocsag_ctx *c, uint32_t cw, int idx)
{
    const int result = pager_check_codeword(&cw);
    if (result >= 0) c->active = true;
    if (result < 0) return;

    if (cw == POCSAG_IDLE) { flush_message(c); return; }

    if ((cw & 0x80000000u) == 0) {

        flush_message(c);
        uint32_t addr18 = (cw >> 13) & 0x3FFFFu;
        int func        = (int)((cw >> 11) & 0x3u);
        int frame       = idx / 2;
        c->cur_addr  = (addr18 << 3) | (uint32_t)frame;
        c->cur_func  = func;
        c->have_addr = 1;
        c->nbits     = 0;
    } else {

        if (!c->have_addr) return;
        for (int b = 30; b >= 11 && c->nbits < MSG_BITS_MAX; b--)
            c->bits[c->nbits++] = (uint8_t)((cw >> b) & 1u);
    }
}

static void handle_bit(struct pocsag_ctx *c, int raw_bit)
{

    c->alternating = raw_bit != c->last_bit ? c->alternating + 1 : 0;
    c->last_bit = raw_bit;
    if (c->alternating >= 24) { c->active = true; c->alternating = 0; }
    c->sr = (c->sr << 1) | (uint32_t)(raw_bit & 1);

    if (c->st == ST_HUNT) {
        uint32_t d0 = popcount32(c->sr ^ POCSAG_FSC);
        uint32_t d1 = popcount32((~c->sr) ^ POCSAG_FSC);
        if (d0 <= SYNC_TOL) {
            c->invert = 0; c->st = ST_BATCH;
        } else if (d1 <= SYNC_TOL) {
            c->invert = 1; c->st = ST_BATCH;
        } else {
            return;
        }
        c->cw = 0; c->cw_bits = 0; c->cw_idx = 0;
        c->active = true;
        return;
    }

    int b = c->invert ? (raw_bit ^ 1) : raw_bit;
    c->cw = (c->cw << 1) | (uint32_t)(b & 1);
    if (++c->cw_bits < 32) return;
    c->cw_bits = 0;
    uint32_t cw = c->cw; c->cw = 0;

    if (c->cw_idx < 16) {
        process_codeword(c, cw, c->cw_idx);
        c->cw_idx++;
    } else {

        if (popcount32(cw ^ POCSAG_FSC) <= SYNC_TOL) {
            c->cw_idx = 0;
            c->active = true;
        } else {
            flush_message(c);
            c->st = ST_HUNT;
        }
    }
}

static void pocsag_process(struct pocsag_ctx *c, const float *demod, int n)
{
    for (int i = 0; i < n; i++) {
        float x = demod[i];
        c->thr += 0.0015f * (x - c->thr);
        int slice = (x > c->thr) ? 1 : 0;
        float dev = x - c->thr;

        c->sum += dev;

        if (slice == c->prev_slice) {
            if (++c->idle_run > c->sample_rate / 4) {
                if (c->st == ST_BATCH) { flush_message(c); }
                c->st = ST_HUNT; c->idle_run = 0;
            }
        } else {
            c->idle_run = 0;

            float err = c->acc - 0.5f;
            c->acc -= 0.10f * err;
        }
        c->prev_slice = slice;

        float old = c->acc;
        c->acc += c->inc;

        /* Integrate between transition-aligned sampling strobes. */

        if (old < 0.5f && c->acc >= 0.5f) {
            int bit = (c->sum > 0.0f) ? 1 : 0;
            c->sum = 0.0f;
            handle_bit(c, bit);
        }

        if (c->acc >= 1.0f) {
            c->acc -= 1.0f;
        }
    }
}

static struct pocsag_ctx lanes[3];
static const int bauds[] = {512, 1200, 2400};

void pager_poc_reset(float rate, pager_sink_fn sink, void *user)
{
    memset(lanes, 0, sizeof(lanes));
    for (int i = 0; i < 3; ++i) {
        lanes[i].sink = sink;
        lanes[i].sink_user = user;
        lanes[i].baud = bauds[i];
        lanes[i].sample_rate = (int)rate;
        lanes[i].inc = bauds[i] / rate;
    }
}

bool pager_poc_batch(const uint8_t *bytes, int n, int baud, bool inverted)
{
    for (int i = 0; i < 3; ++i) {
        if (bauds[i] != baud) continue;
        struct pocsag_ctx *c = &lanes[i];
        c->active = false;
        c->st = ST_BATCH;
        c->invert = inverted;
        c->cw = 0; c->cw_bits = 0; c->cw_idx = 0;
        for (int b = 0; b < n * 8; ++b) handle_bit(c, (bytes[b >> 3] >> (7 - (b & 7))) & 1);
        return c->active;
    }
    return false;
}

void pager_poc_flush(void)
{
    for (int i = 0; i < 3; ++i) flush_message(&lanes[i]);
}

bool pager_poc_feed(const float *audio, int n, int mode)
{
    bool active = false;
    for (int i = 0; i < 3; ++i) {
        if (mode != PAGER_ALL && mode != PAGER_512 + i) continue;
        lanes[i].active = false;
        pocsag_process(&lanes[i], audio, n);
        active |= lanes[i].active;
    }
    return active;
}
