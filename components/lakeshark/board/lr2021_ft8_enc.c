/* Text to the 79 FT8 channel tones, for the LR2021 FT8 transmitter
 * (lr2021_ft8tx.inc, `lora lrft8 send`).
 *
 * This is DIGI's encoder: the 77-bit packer (apps/digi/digi_msg.c), the
 * CRC-14, LDPC (174,91) and tone map of digi_ftx.c, and its code tables
 * (digi_ftx_tables.c). Where DIGI is a firmware module (CONFIG_LS_APP_MODULES,
 * apps/modules/modules.json) its sources are not in the image, so the packer
 * and the tables are compiled in here again under lrft8_ names, which keeps
 * them apart from the module's own copy; elsewhere DIGI's functions are
 * called as they are. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool lrft8_encode(const char *text, uint8_t tones[79], char *echo, size_t cap);

#if defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES
/* digi_msg.c prints two of its decode texts through the text pack, whose
   ids exist only for the sources the firmware build packs: plain snprintf. */
#include "ls_textpack.h"
#undef LS_SNPRINTF
#define LS_SNPRINTF(id, b, n, fmt, ...) snprintf(b, n, fmt, __VA_ARGS__)
#define digi_hash22      lrft8_hash22
#define digi_hash_init   lrft8_hash_init
#define digi_hash_save   lrft8_hash_save
#define digi_call_align6 lrft8_call_align6
#define digi_grid4_valid lrft8_grid4_valid
#define digi_msg_pack    lrft8_msg_pack
#define digi_msg_unpack  lrft8_msg_unpack
#define digi_ft8_costas  lrft8_ft8_costas
#define digi_ft4_costas  lrft8_ft4_costas
#define digi_ft8_gray    lrft8_ft8_gray
#define digi_ft4_gray    lrft8_ft4_gray
#define digi_ft4_xor     lrft8_ft4_xor
#define digi_ldpc_gen    lrft8_ldpc_gen
#define digi_ldpc_nm     lrft8_ldpc_nm
#define digi_ldpc_mn     lrft8_ldpc_mn
#define digi_ldpc_nrw    lrft8_ldpc_nrw
#include "../apps/digi/digi_msg.c"
#include "../apps/digi/digi_ftx_tables.c"

/* digi_ftx.c: the CRC over the message zero-extended to 82 bits, then 14
   zero bits, through the shift register. */
static uint16_t ft8_crc(const uint8_t a91[12])
{
    uint8_t t[12];
    memcpy(t, a91, 12);
    t[9] &= 0xF8; t[10] = 0; t[11] = 0;
    uint16_t r = 0;
    for (int i = 0; i < 96; ++i) {
        const int bit = (t[i / 8] >> (7 - i % 8)) & 1;
        const int top = (r >> 13) & 1;
        r = (uint16_t)(((r << 1) | (uint16_t)bit) & 0x3FFF);
        if (top) r ^= 0x2757;
    }
    return r;
}

static int ft8_parity8(uint8_t x) { x ^= x >> 4; x ^= x >> 2; x ^= x >> 1; return x & 1; }
static int ft8_cw_bit(const uint8_t cw[22], int i) { return (cw[i / 8] >> (7 - i % 8)) & 1; }

static void ft8_tones(const uint8_t payload[10], uint8_t tones[79])
{
    uint8_t a91[12], cw[22];
    memset(a91, 0, sizeof a91);
    memcpy(a91, payload, 10);
    a91[9] &= 0xF8;
    const uint16_t c = ft8_crc(a91);
    a91[9] |= (uint8_t)(c >> 11);
    a91[10] = (uint8_t)(c >> 3);
    a91[11] = (uint8_t)(c << 5);
    memset(cw, 0, sizeof cw);
    memcpy(cw, a91, 12);
    cw[11] &= 0xE0;
    for (int i = 0; i < DIGI_LDPC_M; ++i) {
        int p = 0;
        for (int k = 0; k < DIGI_LDPC_K_BYTES; ++k) p ^= ft8_parity8(a91[k] & digi_ldpc_gen[i][k]);
        const int b = DIGI_LDPC_K + i;
        if (p) cw[b / 8] |= (uint8_t)(0x80u >> (b % 8));
    }
    int b = 0;
    for (int i = 0; i < 79; ++i) {
        if (i < 7) tones[i] = digi_ft8_costas[i];
        else if (i >= 36 && i < 43) tones[i] = digi_ft8_costas[i - 36];
        else if (i >= 72) tones[i] = digi_ft8_costas[i - 72];
        else {
            const int v = ft8_cw_bit(cw, b) << 2 | ft8_cw_bit(cw, b + 1) << 1 | ft8_cw_bit(cw, b + 2);
            b += 3;
            tones[i] = digi_ft8_gray[v];
        }
    }
}
#else
#include "digi_ftx.h"
#include "digi_msg.h"
static void ft8_tones(const uint8_t payload[10], uint8_t tones[79]) { (void)digi_ftx_tones(DIGI_FT8, payload, tones); }
#endif

/* false: the text has no 77-bit form. echo gets the message as decoded. */
bool lrft8_encode(const char *text, uint8_t tones[79], char *echo, size_t cap)
{
    uint8_t payload[10];
    if (!text || !digi_msg_pack(text, payload, NULL)) return false;
    if (echo && cap && !digi_msg_unpack(payload, echo, cap, NULL, NULL)) snprintf(echo, cap, "%s", text);
    ft8_tones(payload, tones);
    return true;
}
#endif /* ESP_PLATFORM */
