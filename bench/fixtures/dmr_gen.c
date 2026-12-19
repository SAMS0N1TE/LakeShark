#include "dmr_gen.h"

#include <string.h>

static void wr_bit(uint8_t *buf, unsigned int idx, int v)
{
    uint8_t mask = (uint8_t)(1u << (7u - (idx & 7u)));
    if (v) buf[idx >> 3] |= mask;
    else   buf[idx >> 3] &= (uint8_t)~mask;
}

static int rd_bit(const uint8_t *buf, unsigned int idx)
{
    return (buf[idx >> 3] >> (7u - (idx & 7u))) & 1u;
}

static void set_bits_msb(uint8_t *buf, unsigned first, unsigned count, uint32_t value)
{
    for (unsigned i = 0; i < count; i++) {
        unsigned bit = first + i;
        uint8_t mask = (uint8_t)(1u << (7u - (bit & 7u)));
        if ((value >> (count - 1 - i)) & 1u) buf[bit >> 3] |= mask;
        else                                  buf[bit >> 3] &= (uint8_t)~mask;
    }
}

void dmr_gen_lc_bits(const dmr_lc_t *lc, uint8_t bits96[12])
{
    memset(bits96, 0, 12);
    if (!lc) return;
    set_bits_msb(bits96,  0, 1, lc->protect_flag & 1u);
    /* bit 1 reserved */
    set_bits_msb(bits96,  2, 6, lc->flco & 0x3fu);
    set_bits_msb(bits96,  8, 8, lc->fid);
    set_bits_msb(bits96, 16, 8, lc->service_options);
    set_bits_msb(bits96, 24, 24, lc->destination & 0xffffffu);
    set_bits_msb(bits96, 48, 24, lc->source      & 0xffffffu);
    /* Bits 72..95 (RS parity) intentionally left zero. */
}

/* RS(12,9) parity over the nine LC bytes, masked by data type - the same
 * generator dmr_lc_decode() checks against. Without it the fixture produces
 * an LC that every receive path is right to refuse, so nothing could test
 * the path that accepts one. */
static uint8_t gf_multiply(uint8_t a, uint8_t b)
{
    uint8_t result = 0;
    while (b) {
        if (b & 1u) result ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80u) ? 0x1Du : 0u));
        b >>= 1;
    }
    return result;
}

static void lc_sign(uint8_t bits96[12], uint8_t data_type)
{
    if (data_type != 1 && data_type != 2) return;
    uint8_t parity[3] = { 0, 0, 0 };
    for (unsigned i = 0; i < 9; i++) {
        uint8_t feedback = (uint8_t)(bits96[i] ^ parity[2]);
        parity[2] = (uint8_t)(parity[1] ^ gf_multiply(14, feedback));
        parity[1] = (uint8_t)(parity[0] ^ gf_multiply(56, feedback));
        parity[0] = gf_multiply(64, feedback);
    }
    const uint8_t mask = data_type == 1 ? 0x96u : 0x99u;
    for (unsigned i = 0; i < 3; i++)
        bits96[9 + i] = (uint8_t)(parity[2 - i] ^ mask);
}

void dmr_gen_burst(uint8_t out_burst[33],
                   const uint8_t sync_pattern[6],
                   uint8_t colour_code,
                   uint8_t data_type,
                   const dmr_lc_t *lc)
{
    uint8_t lc_bits[12];
    dmr_gen_lc_bits(lc, lc_bits);
    lc_sign(lc_bits, data_type);
    dmr_gen_data_burst(out_burst, sync_pattern, colour_code, data_type, lc_bits);
}

void dmr_gen_lc_signed(const uint8_t lc9[9], uint8_t data_type, uint8_t bits96[12])
{
    memset(bits96, 0, 12);
    memcpy(bits96, lc9, 9);
    lc_sign(bits96, data_type);
}

void dmr_gen_voice_burst(uint8_t out_burst[33], const uint8_t *sync_pattern,
                         uint16_t emb, uint32_t fragment, unsigned fill)
{
    memset(out_burst, 0, 33);
    /* Something that looks like vocoder output and is not all one value. */
    uint32_t x = 0x9E3779B9u ^ (fill * 0x85EBCA6Bu);
    for (unsigned i = 0; i < DMR_BURST_BITS; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        wr_bit(out_burst, i, (int)(x & 1u));
    }
    for (unsigned i = 0; i < 48; i++) {
        int bit;
        if (sync_pattern) bit = (sync_pattern[i / 8] >> (7 - (i % 8))) & 1;
        else if (i < 8)   bit = (emb >> (15 - i)) & 1;
        else if (i < 40)  bit = (int)((fragment >> (31 - (i - 8))) & 1u);
        else              bit = (emb >> (7 - (i - 40))) & 1;
        wr_bit(out_burst, 108u + i, bit);
    }
}

void dmr_gen_voice_burst_ambe(uint8_t out_burst[33], const uint8_t *sync_pattern,
                              uint16_t emb, uint32_t fragment,
                              uint8_t frames[3][9])
{
    dmr_gen_voice_burst(out_burst, sync_pattern, emb, fragment, 0);
    for (unsigned i = 0; i < 72; i++)
        wr_bit(out_burst, i, rd_bit(frames[0], i));
    for (unsigned i = 0; i < 36; i++) {
        wr_bit(out_burst, 72u + i,  rd_bit(frames[1], i));
        wr_bit(out_burst, 156u + i, rd_bit(frames[1], 36u + i));
    }
    for (unsigned i = 0; i < 72; i++)
        wr_bit(out_burst, 192u + i, rd_bit(frames[2], i));
}

void dmr_gen_data_burst(uint8_t out_burst[33], const uint8_t sync_pattern[6],
                        uint8_t colour_code, uint8_t data_type,
                        const uint8_t block[12])
{
    uint8_t coded[DMR_BPTC_BITS / 8 + 1];

    memset(out_burst, 0, 33);
    dmr_bptc_encode(block, coded);

    /* Split the 196-bit BPTC block back into info1 (98 bits) + info2. */
    for (unsigned i = 0; i < 98; i++)
        wr_bit(out_burst, i, rd_bit(coded, i));
    for (unsigned i = 0; i < 98; i++)
        wr_bit(out_burst, 166u + i, rd_bit(coded, 98u + i));

    /* Slot Type: encode the 8-bit data field {colour code, data type} as a
     * Golay(20,8,7) codeword per ETSI TS 102 361-1 §B.3.4. The 20-bit
     * codeword is split around the sync: the top 10 bits go to burst
     * positions 98..107, the bottom 10 bits to 156..165. */
    uint8_t data8 = (uint8_t)(((colour_code & 0xfu) << 4) | (data_type & 0xfu));
    uint32_t st_cw = dmr_slot_type_encode(data8);
    for (unsigned i = 0; i < 10; i++)
        wr_bit(out_burst, 98u + i, (int)((st_cw >> (19u - i)) & 1u));
    for (unsigned i = 0; i < 10; i++)
        wr_bit(out_burst, 156u + i, (int)((st_cw >> (9u - i)) & 1u));

    /* Sync (48 bits) starting at 108. */
    for (unsigned i = 0; i < 48; i++) {
        int bit = (sync_pattern[i / 8] >> (7 - (i % 8))) & 1;
        wr_bit(out_burst, 108u + i, bit);
    }
}
