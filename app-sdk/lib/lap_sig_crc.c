#include "lap_sig_private.h"

/* GenericCRC.STANDARD_CHECKSUMS. */
const lap_sig_crc_t LAP_SIG_CRCS[LAP_SIG_NCRC] = {
    {"CRC32",           32, 0x04c11db7, UINT32_MAX, UINT32_MAX, 1, 1, 0},
    {"CRC16",           16, 0x8005, 0, 0, 1, 1, 0},
    {"CRC16 CCITT",     16, 0x1021, 0, 0, 1, 1, 0},
    {"CRC16 NRSC-5",    16, 0x080b, 0xffff, 0, 1, 1, 0},
    {"CRC16 CC1101",    16, 0x8005, 0xffff, 0, 0, 0, 0},
    {"CRC16 CDMA2000",  16, 0xc867, 0xffff, 0, 0, 0, 0},
    {"CRC8",             8, 0xd5, 0, 0, 0, 0, 0},
    {"CRC8 CCITT",       8, 0x07, 0, 0, 0, 0, 0},
    {"CRC8 Bluetooth",   8, 0xa7, 0, 0, 1, 1, 0},
    {"CRC8 DARC",        8, 0x39, 0, 0, 1, 1, 0},
    {"CRC8 NRSC-5",      8, 0x31, 0xff, 0, 0, 0, 0},
};

/* util.crc: reflected input processes whole bytes only. */
uint32_t lap_sig_crc(const lap_sig_crc_t *c, const uint8_t *bit, uint32_t n)
{
    if (!c || (!bit && n) || (c->order != 8 && c->order != 16 && c->order != 32))
        return 0;
    const uint32_t high = UINT32_C(1) << (c->order - 1);
    const uint32_t mask = high | (high - 1);
    uint32_t reg = c->init & mask;
    if (c->refin) n &= ~UINT32_C(7);
    for (uint32_t i = 0; i < n; ++i) {
        const bool feed = ((reg & high) != 0) != (bit[c->refin ? i ^ 7u : i] != 0);
        reg <<= 1;
        if (feed) reg ^= c->poly;
    }
    reg = (reg ^ c->xorout) & mask;
    if (c->refout) {
        uint32_t reflected = 0;
        for (unsigned i = 0; i < c->order; ++i) {
            reflected = (reflected << 1) | (reg & 1u);
            reg >>= 1;
        }
        reg = reflected;
    }
    if (c->little_endian) {
        uint32_t swapped = 0;
        for (unsigned i = 0; i < c->order; i += 8) {
            swapped = (swapped << 8) | (reg & 255u);
            reg >>= 8;
        }
        reg = swapped;
    }
    return reg;
}

/* GenericCRC.guess_all: prefer wider checksums, then less trailing junk. */
int lap_sig_crc_guess(const uint8_t *bit, uint32_t n, lap_sig_crc_hit_t *hit)
{
    if (!bit || !hit || n > UINT16_MAX) return LAP_SIG_EINVAL;
    for (unsigned begin = 0; begin < LAP_SIG_NCRC;) {
        const unsigned width = LAP_SIG_CRCS[begin].order;
        unsigned end = begin + 1;
        while (end < LAP_SIG_NCRC && LAP_SIG_CRCS[end].order == width) ++end;
        for (unsigned trash = 0; trash <= 6 && width + trash < n; ++trash) {
            uint32_t stop = n - width - trash;
            uint32_t wanted = (uint32_t)lap_sig_read_bits(bit + stop, width, false);
            for (unsigned k = begin; k < end; ++k) {
                const lap_sig_crc_t *c = LAP_SIG_CRCS + k;
                for (uint32_t start = 0; start < stop; ++start) {
                    if (lap_sig_crc(c, bit + start, stop - start) == wanted) {
                        *hit = (lap_sig_crc_hit_t){(int8_t)k, (uint16_t)start,
                            (uint16_t)stop, (uint16_t)stop, (uint8_t)trash};
                        return 1;
                    }
                }
            }
        }
        begin = end;
    }
    return 0;
}

int lap_sig_crc_fix(const lap_sig_field_t *f, uint8_t *bit, uint32_t n)
{
    if (!f || !bit || f->type != LAP_SIG_F_CHECKSUM || f->crc < 0 ||
        f->crc >= LAP_SIG_NCRC || f->end > n || f->start > f->end ||
        f->data_start > f->data_end || f->data_end > n) return LAP_SIG_EINVAL;
    const lap_sig_crc_t *c = LAP_SIG_CRCS + f->crc;
    if (f->end - f->start != c->order) return LAP_SIG_EINVAL;
    uint32_t value = lap_sig_crc(c, bit + f->data_start, f->data_end - f->data_start);
    for (unsigned i = 0; i < c->order; ++i)
        bit[f->start + i] = (uint8_t)((value >> (c->order - i - 1)) & 1u);
    return LAP_SIG_OK;
}
