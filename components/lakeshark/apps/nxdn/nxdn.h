#ifndef LS_NXDN_H
#define LS_NXDN_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NXDN_FRAME_SYMS 192
#define NXDN_FSW_SYMS 10
#define NXDN_BODY_SYMS 182
#define NXDN_FSW 0xCDF59u
#define NXDN_VCW_DIBITS 36

enum { NXDN_RFCT_RCCH, NXDN_RFCT_RTCH, NXDN_RFCT_RDCH, NXDN_RFCT_RTCH_C };
enum { NXDN_USC_SACCH_NS, NXDN_USC_UDCH, NXDN_USC_SACCH_SS, NXDN_USC_SACCH_IDLE };
enum { NXDN_STEAL_FACCH, NXDN_STEAL_FACCH1_1, NXDN_STEAL_FACCH1_2, NXDN_STEAL_NONE };

enum {
    NXDN_MSG_VCALL = 0x01, NXDN_MSG_VCALL_IV = 0x03, NXDN_MSG_VCALL_ASSGN = 0x04,
    NXDN_MSG_TX_REL_EX = 0x07, NXDN_MSG_TX_REL = 0x08, NXDN_MSG_DCALL_HDR = 0x09,
    NXDN_MSG_HEAD_DLY = 0x0F, NXDN_MSG_IDLE = 0x10, NXDN_MSG_SITE_INFO = 0x18,
    NXDN_MSG_SRV_INFO = 0x19, NXDN_MSG_CCH_INFO = 0x1A, NXDN_MSG_ADJ_SITE_INFO = 0x1B
};

enum {
    NXDN_GOT_LICH = 1u, NXDN_GOT_SACCH = 2u, NXDN_GOT_FACCH = 4u, NXDN_GOT_CAC = 8u,
    NXDN_GOT_UDCH = 16u, NXDN_GOT_VOICE = 32u, NXDN_GOT_CALL = 64u, NXDN_GOT_SITE = 128u,
    NXDN_GOT_REL = 256u
};

typedef struct {
    uint8_t raw, rfct, fct, option, outbound;
} nxdn_lich_t;

typedef struct {
    uint8_t msg, call_type, cipher, key;
    uint16_t src, dst;
    bool group;
} nxdn_call_t;

typedef struct {
    uint32_t sys;
    uint16_t site;
    uint8_t cat;
    bool have;
} nxdn_site_t;

uint8_t nxdn_lich_parity(uint8_t lich7);
bool nxdn_lich_decode(const int8_t soft[16], nxdn_lich_t *out);
bool nxdn_scrambled(int dibit);
void nxdn_descramble_soft(int8_t *soft, int n_dibits);
void nxdn_descramble_dibits(uint8_t *dibits, int n);
int32_t nxdn_viterbi(const int8_t *soft, int steps, uint8_t *bits);
uint32_t nxdn_crc(const uint8_t *bits, int n, int width, uint32_t poly, uint32_t init);
uint16_t nxdn_cac_crc(const uint8_t *bits, int n);
bool nxdn_sacch_decode(const int8_t soft[60], uint8_t out[4]);
bool nxdn_facch1_decode(const int8_t soft[144], uint8_t out[10]);
bool nxdn_cac_decode(const int8_t soft[300], uint8_t out[19]);
bool nxdn_udch_decode(const int8_t soft[348], uint8_t out[23]);

bool nxdn_l3_call(const uint8_t *m, int len, nxdn_call_t *c);
bool nxdn_l3_site(const uint8_t *m, int len, nxdn_site_t *s);
const char *nxdn_msg_name(uint8_t msg);

typedef void (*nxdn_voice_fn)(void *ctx, const uint8_t dibits[NXDN_VCW_DIBITS]);

typedef struct {
    uint32_t frames, lich_bad, sacch_ok, sacch_bad, facch_ok, facch_bad;
    uint32_t cac_ok, cac_bad, udch_ok, udch_bad, superframes, voice_cw, calls;
    int16_t ran;
    uint8_t last_msg;
    nxdn_lich_t lich;
    nxdn_call_t call;
    bool call_live;
    nxdn_site_t site;
    int8_t sf_next;
    uint8_t sf_ran;
    uint8_t sf_buf[9];
    nxdn_voice_fn voice;
    void *ctx;
} nxdn_rx_t;

void nxdn_rx_reset(nxdn_rx_t *rx);
unsigned nxdn_rx_frame(nxdn_rx_t *rx, const int8_t soft[2 * NXDN_BODY_SYMS]);

#ifdef __cplusplus
}
#endif

#endif
