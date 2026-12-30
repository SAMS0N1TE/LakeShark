/* FLRC over FSK against frames an LR2021 and an SX1262 exchanged on air. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "ls_flrc_fsk.h"
static uint8_t work[8 * 255 + 6][16];
static unsigned hex(const char *s, uint8_t *o) {
    unsigned n = 0, v;
    for (; sscanf(s, "%2x", &v) == 1 && *s; s += 2) o[n++] = (uint8_t)v;
    return n;
}
int main(void) {
    uint8_t a[300], b[300], c[300];
    assert(ls_flrc_wire_sync(0xD391A6C5u) == 0x6F0C20F2u);
    unsigned n = hex("48656C6C6F2C204C52323032", a), w = ls_flrc_encode(b, 255, 0xD391A6C5u, 0, a, n);
    unsigned k = hex("6F0C20F2F9CB485EBE84C66CC665230A6ADED9E76F323F371F3C149716F555", c);
    assert(w == k && !memcmp(b, c, w));
    hex("f9e76f30d148e5bde7b377a2494f9201c81ef1763d2b55acf557", b);
    ls_flrc_decode(a, 12, 0xD391A6C5u, 0, b, work);
    hex("4C5379009DC2E70C31567BA0", c);
    assert(!memcmp(a, c, 12));
    srand(4);
    for (unsigned cr = 0; cr < 4; cr++) {
        int good[7] = {0};
        for (unsigned errors = 0; errors < 7; errors++)
            for (int t = 0; t < 200; t++) {
                const unsigned len = cr ? 132 : 100;
                for (unsigned i = 0; i < len; i++) a[i] = (uint8_t)rand();
                w = ls_flrc_encode(b, 255, 0x5C93A6E1u, cr, a, len);
                assert(w);
                for (unsigned e = 0; e < errors; e++) {
                    const unsigned at = 32 + rand() % (8 * (w - 5) - 8);
                    b[at >> 3] ^= 0x80 >> (at & 7);
                }
                memset(c, 0xff, sizeof c);
                ls_flrc_decode(c, len, 0x5C93A6E1u, cr, b + 4, work);
                good[errors] += !memcmp(a, c, len);
            }
        printf("cr %u:", cr);
        for (int e = 0; e < 7; e++) printf(" %d", good[e]);
        puts(" of 200 with 0..6 wrong bits");
        assert(good[0] == 200 && (cr == 2 || good[3] > 170));
    }
    return 0;
}
