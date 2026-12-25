/* lap_lay: a made-up sensor's packets, with a counter, a temperature, a flag, noise and each kind of checksum. */
#include "../lib/lap_lay.h"
#include <stdio.h>
#include <string.h>
static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static uint8_t d[40][16]; static const uint8_t *p[40]; static lap_lay_t L;
static uint32_t x = 7;
static uint8_t any(void) { x = x * 1103515245u + 12345u; return (uint8_t)(x >> 16); }
static unsigned c16(const uint8_t *b, int n, unsigned init, unsigned poly) { unsigned c = init; for (int i = 0; i < n; i++) { c ^= (unsigned)b[i] << 8; for (int k = 0; k < 8; k++) c = (c & 0x8000 ? c << 1 ^ poly : c << 1) & 0xFFFF; } return c; }
static unsigned c16r(const uint8_t *b, int n, unsigned init, unsigned poly) { unsigned c = init; for (int i = 0; i < n; i++) { c ^= b[i]; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ poly : c >> 1; } return c; }
static void make(int how) {
    uint8_t t = 118, count = 250;
    for (int i = 0; i < 40; i++) {
        uint8_t *b = d[i];
        p[i] = b;
        count = (uint8_t)(count + (i == 20 ? 3 : 1));           /* two of them were not heard */
        t = (uint8_t)(t + (int)(any() % 7) - 3);
        const uint8_t v[8] = {0xAA, 0x17, count, t, (uint8_t)(i / 9 % 2 ? 0x80 : 0), any(), 0x55, 3};
        memcpy(b, v, 8);
        unsigned c = how == 0 ? c16(b, 8, 0x1D0F, 0x1021) : how == 1 ? c16r(b + 1, 7, 0xFFFF, 0xA001) : 0;
        if (how == 0) { b[8] = (uint8_t)(c >> 8); b[9] = (uint8_t)c; }
        if (how == 1) { b[8] = (uint8_t)c; b[9] = (uint8_t)(c >> 8); }
        if (how >= 2) { uint8_t s = 0, q = 0; b[8] = any(); for (int k = 0; k < 9; k++) { s = (uint8_t)(s + b[k]); q ^= b[k]; } b[9] = how == 2 ? s : how == 3 ? q : how == 4 ? (uint8_t)-s : any(); }
    }
}
int main(void)
{
    make(0); lap_lay_look(&L, p, 40, 10);
    OK(L.n == 40 && L.b[0].kind == LAP_LAY_SAME && L.b[1].kind == LAP_LAY_SAME && L.b[2].kind == LAP_LAY_COUNTS && L.b[2].step == 1 && L.lost == 2);
    OK(L.b[3].kind == LAP_LAY_SLOW && L.b[4].kind == LAP_LAY_FEW && L.b[5].kind == LAP_LAY_JUMPS);
    OK(L.check_len == 2 && L.check_at == 8 && !strcmp(L.check, "CRC-16 1021") && L.b[9].kind == LAP_LAY_CHECK);
    make(1); lap_lay_look(&L, p, 40, 10);
    OK(L.check_len == 2 && !strcmp(L.check, "CRC-16 8005 turned"));
    make(2); lap_lay_look(&L, p, 40, 10); OK(L.check_len == 1 && !strcmp(L.check, "SUM"));
    make(3); lap_lay_look(&L, p, 40, 10); OK(L.check_len == 1 && !strcmp(L.check, "XOR"));
    make(4); lap_lay_look(&L, p, 40, 10); OK(L.check_len == 1 && !strcmp(L.check, "SUM, negative"));
    make(5); lap_lay_look(&L, p, 40, 10); OK(!L.check_len && L.b[9].kind == LAP_LAY_JUMPS);
    /* one packet over and over says nothing but itself; three are too few */
    for (int i = 0; i < 10; i++) p[i] = d[0];
    lap_lay_look(&L, p, 10, 10); OK(L.n == 1 && L.b[2].kind == LAP_LAY_OPEN && !L.check_len);
    for (int i = 0; i < 3; i++) p[i] = d[i];
    lap_lay_look(&L, p, 3, 10); OK(L.b[2].kind == LAP_LAY_OPEN && L.b[0].kind == LAP_LAY_SAME && L.lost == -1);
    lap_lay_look(&L, p, 0, 0); lap_lay_look(&L, p, 3, 1);
    if (!bad) puts("lay ok");
    return bad;
}
