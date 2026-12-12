#include "nxdn.h"

#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define NXDN_WORK EXT_RAM_BSS_ATTR
#else
#define NXDN_WORK
#endif

#define VIT_MAX 203

static const uint8_t SCRAMBLE[23] = {
    0x27, 0x2A, 0xC3, 0x7A, 0x6E, 0x45, 0x0A, 0xD3, 0xF6, 0x49, 0x6F, 0xC9,
    0xA9, 0x98, 0x0C, 0x65, 0x1A, 0x5F, 0xD1, 0x63, 0xAC, 0xB3, 0xC4
};

static NXDN_WORK int8_t s_deperm[348];
static NXDN_WORK int8_t s_depunc[2 * VIT_MAX];
static NXDN_WORK uint8_t s_bits[VIT_MAX];
static NXDN_WORK uint16_t s_dec[VIT_MAX];

bool nxdn_scrambled(int dibit)
{
    return dibit >= 0 && dibit < NXDN_BODY_SYMS && (SCRAMBLE[dibit >> 3] & (0x80u >> (dibit & 7)));
}

void nxdn_descramble_soft(int8_t *soft, int n_dibits)
{
    for (int i = 0; i < n_dibits && i < NXDN_BODY_SYMS; i++)
        if (nxdn_scrambled(i)) soft[2 * i] = (int8_t)-soft[2 * i];
}

void nxdn_descramble_dibits(uint8_t *dibits, int n)
{
    for (int i = 0; i < n && i < NXDN_BODY_SYMS; i++)
        if (nxdn_scrambled(i)) dibits[i] ^= 2u;
}

uint8_t nxdn_lich_parity(uint8_t lich7)
{
    return (uint8_t)(((lich7 >> 6) ^ (lich7 >> 5) ^ (lich7 >> 4) ^ (lich7 >> 3)) & 1u);
}

bool nxdn_lich_decode(const int8_t soft[16], nxdn_lich_t *out)
{
    uint8_t v = 0;
    for (int i = 0; i < 8; i++) v = (uint8_t)((v << 1) | (soft[2 * i] > 0 ? 1u : 0u));
    const uint8_t lich = (uint8_t)(v >> 1);
    if ((v & 1u) != nxdn_lich_parity(lich)) return false;
    if (out) {
        out->raw = lich;
        out->rfct = (uint8_t)(lich >> 5);
        out->fct = (uint8_t)((lich >> 3) & 3u);
        out->option = (uint8_t)((lich >> 1) & 3u);
        out->outbound = (uint8_t)(lich & 1u);
    }
    return true;
}

static int parity5(unsigned v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (int)(v & 1u);
}

int32_t nxdn_viterbi(const int8_t *soft, int steps, uint8_t *bits)
{
    if (steps <= 0 || steps > VIT_MAX) return INT32_MIN;
    int32_t m[16], nm[16];
    for (int s = 0; s < 16; s++) m[s] = s ? -(1 << 24) : 0;
    for (int t = 0; t < steps; t++) {
        const int s0 = soft[2 * t], s1 = soft[2 * t + 1];
        uint16_t d = 0;
        for (int ns = 0; ns < 16; ns++) {
            int32_t best = 0;
            unsigned bx = 0;
            for (unsigned x = 0; x < 2; x++) {
                const unsigned reg = (unsigned)ns | (x << 4);
                const int bm = (parity5(reg & 0x19u) ? s0 : -s0) + (parity5(reg & 0x17u) ? s1 : -s1);
                const int32_t v = m[reg >> 1] + bm;
                if (!x || v > best) { best = v; bx = x; }
            }
            nm[ns] = best;
            d |= (uint16_t)(bx << ns);
        }
        s_dec[t] = d;
        memcpy(m, nm, sizeof(m));
    }
    unsigned s = 0;
    for (int t = steps - 1; t >= 0; t--) {
        bits[t] = (uint8_t)(s & 1u);
        const unsigned x = (s_dec[t] >> s) & 1u;
        s = (s | (x << 4)) >> 1;
    }
    return m[0];
}

uint32_t nxdn_crc(const uint8_t *bits, int n, int width, uint32_t poly, uint32_t init)
{
    const uint32_t top = 1u << (width - 1), mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
    uint32_t r = init & mask;
    for (int i = 0; i < n; i++) {
        const uint32_t fb = ((r & top) ? 1u : 0u) ^ (bits[i] & 1u);
        r = (r << 1) & mask;
        if (fb) r ^= poly;
    }
    return r;
}

uint16_t nxdn_cac_crc(const uint8_t *bits, int n)
{
    uint32_t crc = 0xC3EEu;
    for (int i = 0; i < n; i++) {
        crc = ((crc << 1) | (bits[i] & 1u)) & 0x1FFFFu;
        if (crc & 0x10000u) crc = (crc & 0xFFFFu) ^ 0x1021u;
    }
    return (uint16_t)((crc ^ 0xFFFFu) & 0xFFFFu);
}

static uint32_t take(const uint8_t *bits, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 1) | (bits[i] & 1u);
    return v;
}

static void pack(const uint8_t *bits, int n, uint8_t *out)
{
    memset(out, 0, (size_t)(n + 7) / 8);
    for (int i = 0; i < n; i++)
        if (bits[i]) out[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
}

static int channel(const int8_t *soft, int cols, int rows, int group, uint16_t erase)
{
    const int n = cols * rows;
    for (int i = 0; i < n; i++) s_deperm[(i % cols) * rows + i / cols] = soft[i];
    const int k = group - __builtin_popcount(erase);
    int o = 0, i = 0;
    for (int g = 0; g < n / k; g++)
        for (int j = 0; j < group; j++)
            s_depunc[o++] = ((erase >> j) & 1u) ? 0 : s_deperm[i++];
    const int steps = o / 2;
    nxdn_viterbi(s_depunc, steps, s_bits);
    return steps - 4;
}

bool nxdn_sacch_decode(const int8_t soft[60], uint8_t out[4])
{
    channel(soft, 5, 12, 12, (1u << 5) | (1u << 11));
    if (nxdn_crc(s_bits, 26, 6, 0x27u, 0x3Fu) != take(s_bits + 26, 6)) return false;
    pack(s_bits, 26, out);
    return true;
}

bool nxdn_facch1_decode(const int8_t soft[144], uint8_t out[10])
{
    channel(soft, 9, 16, 4, 1u << 1);
    if (nxdn_crc(s_bits, 80, 12, 0x80Fu, 0xFFFu) != take(s_bits + 80, 12)) return false;
    pack(s_bits, 80, out);
    return true;
}

bool nxdn_cac_decode(const int8_t soft[300], uint8_t out[19])
{
    channel(soft, 25, 12, 14, (1u << 3) | (1u << 11));
    if (nxdn_cac_crc(s_bits, 171)) return false;
    pack(s_bits, 152, out);
    return true;
}

bool nxdn_udch_decode(const int8_t soft[348], uint8_t out[23])
{
    channel(soft, 29, 12, 14, (1u << 3) | (1u << 11));
    if (nxdn_crc(s_bits, 184, 15, 0x4CC5u, 0x7FFFu) != take(s_bits + 184, 15)) return false;
    pack(s_bits, 184, out);
    return true;
}
