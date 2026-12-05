#include "bits_mod.h"
#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846

static unsigned bit(const uint8_t *bits, unsigned n)
{
    return (bits[n / 8] >> (7 - n % 8)) & 1u;
}

size_t bits_mod_pairs(uint32_t rate, uint32_t bitrate, uint32_t nbits)
{
    if (!bitrate || rate < bitrate || !nbits)
        return 0;
    uint64_t pairs = ((uint64_t)rate * nbits + bitrate - 1) / bitrate;
    return pairs <= SIZE_MAX / 2 ? (size_t)pairs : 0;
}

size_t bits_mod_iq(const bits_mod_t *c, const uint8_t *bits, uint32_t nbits,
                    int8_t *iq, size_t capacity)
{
    size_t pairs = bits_mod_pairs(c->rate, c->bitrate, nbits);
    if (!pairs || pairs > capacity || c->amplitude > 127 ||
        c->modulation < BITS_MOD_FSK || c->modulation > BITS_MOD_OOK)
        return 0;
    double phase = 0;
    const double step = 2 * PI / c->rate;
    const double gaussian = sqrt(2.0 / log(2.0)) * PI *
                            (c->bt_tenths ? c->bt_tenths : 5) / 10;
    for (size_t i = 0; i < pairs; ++i) {
        uint64_t ticks = (uint64_t)i * c->bitrate;
        unsigned at = (unsigned)(ticks / c->rate);
        double symbol = bit(bits, at) ? 1 : -1;
        int amplitude = c->amplitude;
        if (c->modulation == BITS_MOD_OOK) {
            if (symbol < 0)
                amplitude = 0;
            symbol = 0;
        } else if (c->modulation == BITS_MOD_GFSK) {
            /* Integrate the Gaussian over each NRZ symbol. Extend the end bits. */
            double frac = (double)(ticks % c->rate) / c->rate;
            double edge = 1;
            symbol = 0;
            for (int rel = -4; rel <= 4; ++rel) {
                int64_t index = (int64_t)at + rel;
                unsigned nearest = index < 0 ? 0 : index >= nbits ? nbits - 1 : (unsigned)index;
                double next = rel == 4 ? -1 : erf(gaussian * (frac - rel - 1));
                symbol += (bit(bits, nearest) ? 1 : -1) * (edge - next) * 0.5;
                edge = next;
            }
        }
        iq[2 * i] = (int8_t)lround(amplitude * cos(phase));
        iq[2 * i + 1] = (int8_t)lround(amplitude * sin(phase));
        phase += step * (c->offset + c->deviation * symbol);
        if (phase >= PI || phase < -PI)
            phase = remainder(phase, 2 * PI);
    }
    return pairs;
}

uint8_t bits_mod_sync_len(uint32_t nbits)
{
    return nbits < 8 ? nbits : 8 + nbits % 8;
}

size_t bits_mod_split(const uint8_t *bits, uint32_t nbits, uint8_t sync_bits,
                      uint32_t *sync, uint8_t *payload)
{
    if (sync_bits > 32 || sync_bits > nbits || (nbits - sync_bits) % 8)
        return 0;
    *sync = 0;
    for (unsigned i = 0; i < sync_bits; ++i)
        *sync |= (uint32_t)bit(bits, i) << (31 - i);
    size_t bytes = (nbits - sync_bits) / 8;
    for (size_t i = 0; i < bytes; ++i) {
        uint8_t v = 0;
        for (unsigned j = 0; j < 8; ++j)
            v = (uint8_t)((v << 1) | bit(bits, sync_bits + 8 * i + j));
        payload[i] = v;
    }
    return bytes;
}

void bits_mod_lr_sync(uint32_t prefix, uint8_t sync_bits, uint8_t out[9])
{
    memset(out, 0, 9);
    if (sync_bits && sync_bits <= 32) {
        prefix >>= 32 - sync_bits;
        for (unsigned i = 0; i < (sync_bits + 7u) / 8; ++i)
            out[7 - i] = (uint8_t)(prefix >> (8 * i));
        out[8] = 0x80 | sync_bits;
    }
}
