#ifndef LS_TSHARE_H
#define LS_TSHARE_H
#include <stdbool.h>
#include <stdint.h>
#include "ls_lora.h"
#include "tx_protection.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { LS_TSHARE_MC = 0, LS_TSHARE_MT = 1, LS_TSHARE_SLOTS = 2 };
enum { LS_TSHARE_OFF = 0, LS_TSHARE_ON = 1, LS_TSHARE_PIN_MC = 2, LS_TSHARE_PIN_MT = 3 };
typedef enum { LS_TSHARE_STAY = 0, LS_TSHARE_FETCH = 1, LS_TSHARE_HOP = 2 } ls_tshare_act_t;

#define LS_TSHARE_DETECT_SYMS 4u
#define LS_TSHARE_HOP_US      1000u
#define LS_TSHARE_STEP_US     1000u
#define LS_TSHARE_MAX_DWELL_US 250000u

typedef struct {
    uint32_t dwell_us[LS_TSHARE_SLOTS];
    uint32_t wait_us[LS_TSHARE_SLOTS];
    uint32_t hold_us[LS_TSHARE_SLOTS];
    uint16_t expect_pm[LS_TSHARE_SLOTS];
    uint8_t detect_syms;
} ls_tshare_plan_t;

typedef struct {
    uint32_t frames, bad, holds, lost, visits;
    uint64_t on_us;
} ls_tshare_stats_t;

typedef struct {
    ls_tshare_plan_t plan;
    ls_tshare_stats_t st[LS_TSHARE_SLOTS];
    int64_t since, hold_until, began;
    uint32_t hop_fail;
    uint8_t mode, slot, holding, spent;
} ls_tshare_t;

static inline uint32_t ls_tshare_symbol_us(const ls_lora_cfg_t *c)
{
    return c && c->bw_hz && c->sf <= 12 ? (uint32_t)(((uint64_t)1000000u << c->sf) / c->bw_hz) : 0;
}

static inline uint32_t ls_tshare_toa_us(const ls_lora_cfg_t *c, int len)
{
    return c && len >= 0 ? ls_tx_lora_airtime((unsigned)len, c->sf, c->bw_hz, c->cr, c->preamble, c->crc_on,
                                               c->implicit_rx_bytes != 0)
                         : 0;
}

void ls_tshare_plan(const ls_lora_cfg_t *mc, const ls_lora_cfg_t *mt, uint32_t hop_us, uint8_t detect_syms,
                   ls_tshare_plan_t *out);
uint32_t ls_tshare_loss_us(uint32_t preamble_us, uint32_t detect_us, uint32_t away_us);

void ls_tshare_begin(ls_tshare_t *s, uint8_t mode, uint8_t slot, int64_t now);
uint8_t ls_tshare_target(const ls_tshare_t *s);
ls_tshare_act_t ls_tshare_step(ls_tshare_t *s, int64_t now, int flags);
void ls_tshare_at(ls_tshare_t *s, uint8_t slot, int64_t now);
void ls_tshare_hopped(ls_tshare_t *s, int64_t now, bool ok);
void ls_tshare_got(ls_tshare_t *s, int n);
bool ls_tshare_holding(const ls_tshare_t *s);
uint32_t ls_tshare_permille(const ls_tshare_t *s, uint8_t slot, int64_t now);

typedef struct {
    uint32_t dest, from, id;
    uint8_t hop_limit, hop_start, want_ack, chash;
} ls_tshare_mt_hdr_t;

bool ls_tshare_mt_header(const uint8_t *b, int n, ls_tshare_mt_hdr_t *h);
bool ls_tshare_mc_frame(const uint8_t *b, int n, uint32_t *from, uint32_t *id, uint8_t *type);

#define LS_TSHARE_SENDERS 8

typedef struct {
    uint32_t from, id;
    uint8_t net;
} ls_tshare_rec_t;

typedef struct {
    uint32_t from, last, uniq, dup;
    uint8_t net;
} ls_tshare_sender_t;

typedef struct {
    ls_tshare_sender_t who[LS_TSHARE_SENDERS];
    uint32_t uniq[LS_TSHARE_SLOTS], dup[LS_TSHARE_SLOTS];
} ls_tshare_log_t;

bool ls_tshare_log_add(ls_tshare_log_t *l, const ls_tshare_rec_t *r);
bool ls_tshare_mt_preset(const char *name, ls_lora_cfg_t *out);

#ifdef __cplusplus
}
#endif
#endif
