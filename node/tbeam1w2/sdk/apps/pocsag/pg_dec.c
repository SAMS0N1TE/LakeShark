/* SPDX-License-Identifier: GPL-3.0-only
 * Port of components/lakeshark/apps/fm/pocsag.c, LakeShark contributors.
 * Native FIFO input supplies the clock. Score both message interpretations as
 * the bits arrive so metadata-only reception never accumulates a payload. */
#include "pg_dec.h"
#include <stdlib.h>
#include <string.h>

#define POCSAG_FSC      0x7CD215D8u
#define POCSAG_IDLE     0x7A89C197u
#define POCSAG_BCH_POLY 0x769u
#define SYNC_TOL        2
#define NUM_CONFIDENT_PCT 85
#define TEXT_MAX PG_TEXT_MAX

typedef struct {
    uint32_t addr, fixes, an, nn;
    int func, letters, digits, spaces, weird, run, maxrun;
    unsigned alpha_bits, alpha_ch, num_bits, num_ch;
    bool control, have_addr, capture;
    char alpha[TEXT_MAX], num[TEXT_MAX];
} message_t;

struct pocsag_ctx {
    pocsag_page_fn sink;
    void *user;
    pg_dec_stats_t stats;
    uint32_t sr, cw;
    int cw_bits, cw_idx;
    unsigned polarity;
    bool invert, text;
    message_t msg;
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

int pocsag_check_codeword(uint32_t *cwp)
{
    uint32_t cw = *cwp;
    uint32_t syndrome = bch_syndrome(cw);
    int odd = even_parity_bad(cw);
    if (!syndrome && !odd) return 0;
    /* The syndrome is linear. Generate each single-bit remainder once and
     * XOR pairs for even-parity errors, including bit zero (parity only). */
    uint32_t remainder[32] = {0, 1};
    for (int i = 1; i < 32; i++) {
        if (i > 1) {
            uint32_t r = remainder[i - 1] << 1;
            remainder[i] = r & 0x400 ? r ^ POCSAG_BCH_POLY : r;
        }
        if (odd && remainder[i] == syndrome) { *cwp = cw ^ (1u << i); return 1; }
        if (!odd) for (int j = 0; j < i; j++) {
            if ((remainder[i] ^ remainder[j]) == syndrome) {
                *cwp = cw ^ (1u << i) ^ (1u << j);
                return 2;
            }
        }
    }
    if (odd && !syndrome) { *cwp = cw ^ 1u; return 1; }
    return -1;
}

static int popcount32(uint32_t v)
{
    int n = 0; while (v) { v &= v - 1; n++; } return n;
}

static const char NUM_MAP[16] = {
    '0','1','2','3','4','5','6','7','8','9','*','U',' ','-',')','('
};

/* The FM classifier uses the first TEXT_MAX-1 characters of each reading.
 * Keep counting past the display limit for the page length. */
static void message_bit(message_t *m, unsigned bit)
{
    m->num_ch |= bit << m->num_bits++;
    if (m->num_bits == 4) {
        if (m->nn < TEXT_MAX - 1) {
            if (m->num_ch < 10) m->digits++;
            if (m->capture) m->num[m->nn] = NUM_MAP[m->num_ch];
        }
        m->nn++;
        m->num_bits = m->num_ch = 0;
    }
    m->alpha_ch |= bit << m->alpha_bits++;
    if (m->alpha_bits < 7) return;
    int ch = (int)m->alpha_ch;
    m->alpha_bits = m->alpha_ch = 0;
    if (!ch) return;
    if (m->an++ >= TEXT_MAX - 1) return;
    if (m->capture) m->alpha[m->an - 1] = (char)ch;
    if (ch < 0x20 || ch > 0x7e) m->control = true;
    if (ch == ' ') { m->spaces++; m->run = 0; return; }
    if (++m->run > m->maxrun) m->maxrun = m->run;
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) m->letters++;
    else if (!(ch >= '0' && ch <= '9') && !strchr(".,:;'\"-/()!?@#&%+=*<>[]_", ch)) m->weird++;
}

static int pocsag_text_score(const message_t *m, int n)
{
    if (!n || m->control) return 0;
    int score = (n - m->weird) * 100 / n;
    if (m->weird * 10 > n) score -= 40;
    if (n >= 12 && !m->spaces) score -= 40;
    if (m->maxrun > 24) score -= 25;
    if (n < 12 && score > 60) score = 60;
    return score < 0 ? 0 : score;
}

static void flush_message(pocsag_ctx_t *c)
{
    message_t *m = &c->msg;
    if (!m->have_addr) return;
    pg_dec_page_t pg = {.capcode=m->addr, .func=m->func, .fixes=m->fixes, .kind='T'};
    if (m->nn) {
        int an = m->an < TEXT_MAX ? (int)m->an : TEXT_MAX - 1;
        int nn = m->nn < TEXT_MAX ? (int)m->nn : TEXT_MAX - 1;
        int num_pct = m->digits * 100 / nn;
        bool alpha = m->func == 3 || pocsag_text_score(m, an) >= 70;
        if (alpha) pg.kind = 'A';
        else if (num_pct >= NUM_CONFIDENT_PCT) pg.kind = 'N';
        else {
            pg.kind = '?';
            alpha = an && m->letters * 100 / an > num_pct;
        }
        pg.len = alpha ? m->an : m->nn;
        if (m->capture) pg.text = alpha ? m->alpha : m->num;
    }
    if (c->sink) c->sink(c->user, &pg);
    memset(m, 0, sizeof(*m));
}

static void process_codeword(pocsag_ctx_t *c, uint32_t cw, int idx)
{
    int result = pocsag_check_codeword(&cw);
    c->stats.codewords++;
    if (result < 0) { c->stats.bad++; return; }
    if (result) c->stats.fixed++;
    if (cw == POCSAG_IDLE) { flush_message(c); return; }
    message_t *m = &c->msg;
    if ((cw & 0x80000000u) == 0) {
        flush_message(c);
        uint32_t addr18 = (cw >> 13) & 0x3FFFFu;
        m->addr = (addr18 << 3) | (uint32_t)(idx / 2);
        m->func = (cw >> 11) & 3u;
        m->have_addr = true;
        m->capture = c->text;
    } else {
        if (!m->have_addr) return;
        for (int b = 30; b >= 11; b--) message_bit(m, (cw >> b) & 1u);
    }
    m->fixes += result;
}

pocsag_ctx_t *pocsag_create_sink(pocsag_page_fn sink, void *user)
{
    pocsag_ctx_t *c = malloc(sizeof(*c));
    if (c) { memset(c, 0, sizeof(*c)); c->sink = sink; c->user = user; }
    return c;
}

void pocsag_destroy(pocsag_ctx_t *c) { free(c); }
const pg_dec_stats_t *pocsag_stats(const pocsag_ctx_t *c) { return &c->stats; }

void pocsag_text(pocsag_ctx_t *c, bool on)
{
    c->text = on;
    if (!on) {
        c->msg.capture = false;
        memset(c->msg.alpha, 0, sizeof(c->msg.alpha));
        memset(c->msg.num, 0, sizeof(c->msg.num));
    }
}

void pocsag_seam(pocsag_ctx_t *c)
{
    c->sr = c->cw = 0;
    c->cw_bits = c->cw_idx = 0;
    c->stats.synced = c->invert = false;
    memset(&c->msg, 0, sizeof(c->msg));
}

void pocsag_polarity(pocsag_ctx_t *c, unsigned polarity) { c->polarity = polarity; }

void pocsag_end_burst(pocsag_ctx_t *c)
{
    if (c->stats.synced && c->cw_idx == 16 && c->cw_bits == 0) flush_message(c);
    pocsag_seam(c);
}

static void handle_bit(pocsag_ctx_t *c, int raw_bit)
{
    if (!c->stats.synced) {
        c->sr = (c->sr << 1) | (uint32_t)(raw_bit & 1);
        int d0 = popcount32(c->sr ^ POCSAG_FSC);
        int d1 = popcount32((~c->sr) ^ POCSAG_FSC);
        if (d0 <= SYNC_TOL && c->polarity != 2) c->invert = false;
        else if (d1 <= SYNC_TOL && c->polarity != 1) c->invert = true;
        else return;
        c->cw = 0; c->cw_bits = 0; c->cw_idx = 0;
        c->stats.synced = true;
        c->stats.syncs++;
        return;
    }

    int b = c->invert ? (raw_bit ^ 1) : raw_bit;
    c->cw = (c->cw << 1) | (uint32_t)(b & 1);
    if (++c->cw_bits < 32) return;
    c->cw_bits = 0;
    uint32_t cw = c->cw; c->cw = 0;
    if (c->cw_idx < 16) {
        process_codeword(c, cw, c->cw_idx);
        if (++c->cw_idx == 16) c->stats.batches++;
    } else if (popcount32(cw ^ POCSAG_FSC) <= SYNC_TOL) {
        c->cw_idx = 0;
        c->stats.syncs++;
    } else {
        flush_message(c);
        c->sr = c->invert ? ~cw : cw;
        c->stats.synced = false;
    }
}

void pocsag_process_bits(pocsag_ctx_t *c, const uint8_t *data, size_t n)
{
    if (!c || !data) return;
    for (size_t i = 0; i < n; i++)
        for (int b = 7; b >= 0; b--) handle_bit(c, (data[i] >> b) & 1);
}
