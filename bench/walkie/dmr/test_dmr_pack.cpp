/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_ambe.h"
#include "p25p2_vf.h"
#include <cassert>
#include <cstdio>

int main()
{
    p25p2_vf oracle;
    uint32_t seed = 341;
    for (int n = 0; n < 32768; ++n) {
        int b[9];
        const unsigned widths[] = {7,5,5,9,7,5,4,4,3};
        for (int k = 0; k < 9; ++k) {
            seed = seed * 1664525u + 1013904223u;
            b[k] = (int)(seed >> (32 - widths[k]));
        }
        b[0] = n % 122;
        if (b[0] >= 120) b[0] += 4;
        star_dmr_codeword_t encoded;
        assert(star_dmr_ambe_pack(b, &encoded));
        uint8_t dibits[36];
        oracle.encode_vcw(dibits, b);
        for (unsigned i = 0; i < 36; ++i)
            assert(((encoded.bytes[i/4] >> (6 - 2*(i%4))) & 3) == dibits[i]);
    }
    puts("DMR clear VCW: 32768 exact wire comparisons");
}
