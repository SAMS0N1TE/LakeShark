#include "flex_gen.h"
#include "ls_test.h"

#include <stdbool.h>
#include <string.h>

#define DEMOD_RATE 32000
#define BCH_POLY   0x769u

/* The marker in the middle of the header, behind 16 bits that say the mode. */
const uint32_t FLEX_SYNC_A = 0xA6C6AAAAu;
const uint16_t FLEX_MODE_CODES[FLEX_MODE_COUNT] = { 0x870C, 0x7B18, 0xB068, 0xDEA0 };

static int popcount32(uint32_t v)
{
    int n = 0;
    while (v) { v &= v - 1; n++; }
    return n;
}

static const int MODE_BIT_RATE[FLEX_MODE_COUNT] = { 1600, 3200, 3200, 6400 };
static const int MODE_SYM_RATE[FLEX_MODE_COUNT] = { 1600, 3200, 1600, 3200 };
static const int MODE_LEVELS  [FLEX_MODE_COUNT] = { 2, 2, 4, 4 };

int flex_mode_bit_rate(flex_mode_t m)
{
    return (m >= 0 && m < FLEX_MODE_COUNT) ? MODE_BIT_RATE[m] : 0;
}
int flex_mode_sym_rate(flex_mode_t m)
{
    return (m >= 0 && m < FLEX_MODE_COUNT) ? MODE_SYM_RATE[m] : 0;
}
int flex_mode_levels(flex_mode_t m)
{
    return (m >= 0 && m < FLEX_MODE_COUNT) ? MODE_LEVELS[m] : 0;
}

void flex_tx_defaults(flex_tx_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode          = FLEX_MODE_1600_2;
    cfg->level         = 1.0f;
    cfg->preamble_bits = 64;
    cfg->seed          = 0xC0FFEEu;
}

/* BCH(31,21) + even parity, same generator polynomial as POCSAG.  21 data
   bits land at cw[30..10], the 10 BCH parity bits at cw[9..0], then the whole
   thing shifts up one for the even-parity bit at cw[0]. */
uint32_t flex_encode_cw(uint32_t data21)
{
    data21 &= 0x1FFFFFu;
    uint32_t reg = data21 << 10;
    for (int b = 30; b >= 10; b--)
        if (reg & (1u << b)) reg ^= (BCH_POLY << (b - 10));
    uint32_t cw31 = (data21 << 10) | (reg & 0x3FFu);
    uint32_t cw = cw31 << 1;
    cw |= (uint32_t)(popcount32(cw) & 1);
    return cw;
}

/* 8x32 block interleaver, column-first.  bit at row r, col c goes to
   transmission position c*8 + r.  This is what protects the block from a
   burst of consecutive bit errors - a burst of up to 8 bits corrupts at most
   1 bit per codeword, and BCH(31,21) can fix that in every one of them. */
void flex_interleave(const uint32_t *cw8, uint8_t *bits256)
{
    for (int c = 0; c < 32; c++)
        for (int r = 0; r < 8; r++)
            bits256[c * 8 + r] = (uint8_t)((cw8[r] >> (31 - c)) & 1);
}

void flex_deinterleave(const uint8_t *bits256, uint32_t *cw8)
{
    for (int r = 0; r < 8; r++) cw8[r] = 0;
    for (int c = 0; c < 32; c++)
        for (int r = 0; r < 8; r++)
            if (bits256[c * 8 + r]) cw8[r] |= (1u << (31 - c));
}

/* A word on the air: 21 bits lowest first, then BCH and parity. */
static uint32_t word_of(uint32_t v)
{
    uint32_t r = 0;
    for (int i = 0; i < 21; i++) r |= ((v >> i) & 1u) << (20 - i);
    return flex_encode_cw(r);
}

/* The 4-bit sum over the word's nibbles that makes 15. */
static uint32_t checked(uint32_t v)
{
    unsigned sum = 0;
    for (int i = 0; i < 21; i += 4) sum += (v >> i) & 15u;
    return v | (15u - sum % 16u);
}

enum { WORDS = 88 };

/* The 88 words of the phase that carries the page: block information, the
   address, its vector, the message, and idle words after it. */
static void build_words(uint32_t *f, uint32_t address, flex_msg_type_t type, const char *text)
{
    for (int i = 0; i < WORDS; i++) f[i] = i & 1 ? 0u : 0xFFFFFFFFu;
    const bool page = address != 0;
    f[0] = word_of(checked(2u << 10 | (page ? 0u : 1u << 8)));
    if (!page) return;
    f[1] = word_of(address + 0x8000u);
    uint32_t v[WORDS] = {0}, vector;
    int n = 0;
    if (!text || !*text) vector = 2u << 4 | 1u << 7;
    else if (type == FLEX_MSG_NUMERIC) {
        int at = 2;                                     /* two bits of check sum first */
        for (const char *p = text; *p; p++)
            for (int k = 0; k < 4; k++, at++) v[at / 21] |= (uint32_t)((*p - '0') >> k & 1) << (at % 21);
        while (at % 21)                                 /* spaces to the end of the word */
            for (int k = 0; k < 4 && at % 21; k++, at++) v[at / 21] |= (uint32_t)(12 >> k & 1) << (at % 21);
        n = at / 21;
        vector = 3u << 4 | 3u << 7 | (uint32_t)(n - 1) << 14;
    } else {
        v[n++] = 3u << 11;                              /* the only fragment */
        int slot = 1;                                   /* a signature stands in the first */
        for (const char *p = text; *p; p++, slot++) v[1 + slot / 3] |= (uint32_t)(*p & 0x7F) << 7 * (slot % 3);
        while (slot % 3) { v[1 + slot / 3] |= 3u << 7 * (slot % 3); slot++; }
        n = 1 + slot / 3;
        vector = 5u << 4 | 3u << 7 | (uint32_t)n << 14;
    }
    f[2] = word_of(checked(vector));
    for (int i = 0; i < n && 3 + i < WORDS; i++) f[3 + i] = word_of(v[i]);
}

typedef struct {
    const flex_tx_cfg_t *cfg;
    ls_rng_t rng;
    float *out;
    size_t n, cap;
    double t, end;
} render_t;

static void put(render_t *r, int symbols, float level)
{
    r->end += (double)DEMOD_RATE / ((double)symbols * (1.0 + r->cfg->baud_err_ppm * 1e-6));
    if (r->cfg->invert) level = -level;
    while (r->t < r->end) {
        if (r->out && r->n < r->cap) {
            float s = level * r->cfg->level + r->cfg->dc;
            if (r->cfg->noise > 0.0f) s += ls_rng_noise(&r->rng) * (r->cfg->noise / 0.29f);
            r->out[r->n] = s;
        }
        r->n++;
        r->t += 1.0;
    }
}

static void put_bits(render_t *r, uint32_t w, int bits, float one)
{
    for (int b = bits - 1; b >= 0; b--) put(r, 1600, (w >> b) & 1u ? one : -one);
}

size_t flex_tx_page(const flex_tx_cfg_t *cfg, uint32_t address,
                    flex_msg_type_t msg_type, const char *text,
                    float *out, size_t out_cap)
{
    static uint32_t page[WORDS], idle[WORDS];
    render_t r = { .cfg = cfg, .out = out, .cap = out_cap };
    ls_rng_seed(&r.rng, cfg->seed);
    build_words(page, address, msg_type, text);
    for (int i = 0; i < WORDS; i++) idle[i] = i & 1 ? 0u : 0xFFFFFFFFu;

    /* The header goes out upside down: a one is the lower tone. */
    for (int i = 0; i < cfg->preamble_bits; i++) put(&r, 1600, i & 1 ? 1.0f : -1.0f);
    const uint32_t code = FLEX_MODE_CODES[cfg->mode];
    put_bits(&r, code, 16, -1.0f);
    put_bits(&r, FLEX_SYNC_A, 32, -1.0f);
    put_bits(&r, ~code & 0xFFFFu, 16, -1.0f);
    put_bits(&r, 0x5939u, 16, -1.0f);
    put_bits(&r, word_of(checked(0x100)), 32, 1.0f);

    /* 25 ms to settle at the mode's own speed, then eleven blocks. The page
       sits in the last phase the mode has. */
    const int symbols = flex_mode_sym_rate(cfg->mode), banks = symbols / 1600;
    const bool four = flex_mode_levels(cfg->mode) == 4;
    const int target = banks * (four ? 2 : 1) - 1;
    for (int i = 0; i < symbols / 40; i++) put(&r, symbols, i & 1 ? -1.0f : 1.0f);
    for (int pos = 0; pos < WORDS * 32; pos++) {
        const int w = pos / 256 * 8 + pos % 8, b = 31 - pos / 8 % 32;
        for (int bank = 0; bank < banks; bank++) {
            const int p = bank * (four ? 2 : 1);
            const float sign = (p == target ? page : idle)[w] >> b & 1u ? 1.0f : -1.0f;
            const bool inner = four && ((p + 1 == target ? page : idle)[w] >> b & 1u);
            put(&r, symbols, inner ? sign / 3 : sign);
        }
    }
    for (int i = 0; i < 16; i++) put(&r, symbols, i & 1 ? -1.0f : 1.0f);
    return out && r.n > out_cap ? out_cap : r.n;
}

size_t flex_tx_idle(const flex_tx_cfg_t *cfg, float *out, size_t out_cap)
{
    return flex_tx_page(cfg, 0, FLEX_MSG_ALPHA, NULL, out, out_cap);
}
