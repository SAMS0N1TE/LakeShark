#include "nxdn_vcw.h"

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define NXDN_WORK EXT_RAM_BSS_ATTR
#else
#define NXDN_WORK
#endif

static const uint8_t MAP[72] = {
    23, 5, 42, 67, 22, 4, 41, 66, 21, 3, 40, 65,
    20, 2, 39, 64, 19, 1, 38, 109, 18, 0, 37, 108,
    17, 54, 36, 107, 16, 53, 35, 106, 15, 52, 34, 105,
    14, 51, 33, 104, 13, 50, 32, 103, 12, 49, 74, 102,
    11, 48, 73, 101, 10, 47, 72, 100, 9, 46, 71, 99,
    8, 45, 70, 98, 7, 44, 69, 97, 6, 43, 68, 96
};

static NXDN_WORK uint32_t s_fix[2048];
static bool s_ready;

static uint32_t syndrome(uint32_t p)
{
    for (int i = 22; i >= 11; i--)
        if (p & (1u << i)) p ^= 0xC75u << (i - 11);
    return p;
}

static void put(uint32_t e)
{
    s_fix[syndrome(e)] = e;
}

static void build(void)
{
    put(0);
    for (int i = 0; i < 23; i++) {
        put(1u << i);
        for (int j = i + 1; j < 23; j++) {
            put(1u << i | 1u << j);
            for (int k = j + 1; k < 23; k++) put(1u << i | 1u << j | 1u << k);
        }
    }
    s_ready = true;
}

static uint32_t golay23(uint32_t cw, int *errs)
{
    const uint32_t e = s_fix[syndrome(cw & 0x7FFFFFu)];
    *errs = __builtin_popcount(e);
    return ((cw ^ e) >> 11) & 0xFFFu;
}

int nxdn_vcw_decode(const uint8_t dibits[NXDN_VCW_DIBITS], int b[9], int *e0, int *e1)
{
    if (!s_ready) build();
    uint32_t c[4] = {0, 0, 0, 0};
    for (int k = 0; k < 72; k++) {
        const uint32_t bit = (dibits[k >> 1] >> (k & 1 ? 0 : 1)) & 1u;
        c[MAP[k] >> 5] |= bit << (MAP[k] & 31);
    }
    int u[4];
    u[0] = (int)golay23(c[0] >> 1, e0);
    uint32_t pr = 16u * (uint32_t)u[0], m1 = 0;
    for (int n = 0; n < 23; n++) {
        pr = (173u * pr + 13849u) & 0xFFFFu;
        m1 = (m1 << 1) | (pr >> 15);
    }
    u[1] = (int)golay23(c[1] ^ m1, e1);
    u[2] = (int)c[2];
    u[3] = (int)c[3];
    b[0] = ((u[0] >> 5) & 0x78) + ((u[3] >> 9) & 0x7);
    b[1] = ((u[0] >> 3) & 0x1e) + ((u[3] >> 13) & 0x1);
    b[2] = ((u[0] << 1) & 0x1e) + ((u[3] >> 12) & 0x1);
    b[3] = ((u[1] >> 3) & 0x1fe) + ((u[3] >> 8) & 0x1);
    b[4] = ((u[1] << 3) & 0x78) + ((u[3] >> 5) & 0x7);
    b[5] = ((u[2] >> 6) & 0x1e) + ((u[3] >> 4) & 0x1);
    b[6] = ((u[2] >> 3) & 0x0e) + ((u[3] >> 3) & 0x1);
    b[7] = (u[2] & 0x0e) + ((u[3] >> 2) & 0x1);
    b[8] = ((u[2] << 2) & 0x04) + (u[3] & 0x3);
    return *e0 + *e1;
}
