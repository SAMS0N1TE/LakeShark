#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LSB_PAIRS 4
#define LSB_SEEN 64
#define LSB_TEXT 200
#define LSB_NAME 12
#define LSB_MINUTES 61

enum { LSB_MC = 0, LSB_MT = 1 };

typedef enum {
    LSB_RELAY = 0,
    LSB_OFF,
    LSB_SKIP,
    LSB_DROP_TAG,
    LSB_DROP_SEEN,
    LSB_LIMIT_RATE,
    LSB_LIMIT_DUTY,
} lsb_verdict_t;

typedef struct { uint8_t mc_chan, mt_chan; } lsb_pair_t;

typedef struct {
    uint32_t bw_hz;
    uint8_t sf, cr, preamble, duty_pct;
    uint16_t max_text, overhead;
    bool tx_on;
} lsb_link_t;

typedef struct {
    uint8_t burst;
    uint8_t duty_share_pct;
    uint32_t refill_ms;
    uint32_t seen_ms;
} lsb_limits_t;

typedef struct {
    uint8_t net;
    bool dm, mine;
    uint8_t chan;
    const char *from;
    const char *text;
} lsb_in_t;

typedef struct {
    uint8_t net, chan;
    uint32_t airtime_ms;
    char text[LSB_TEXT];
} lsb_out_t;

typedef struct { uint32_t relayed[2], dropped[2], limited[2]; } lsb_counts_t;

typedef struct { uint32_t hash, at; } lsb_seen_t;

typedef struct {
    uint16_t tokens;
    uint32_t refill_at;
    uint32_t air[LSB_MINUTES];
    uint32_t air_min[LSB_MINUTES];
} lsb_rate_t;

typedef struct {
    bool armed;
    uint8_t npair;
    uint8_t seen_head;
    lsb_pair_t pair[LSB_PAIRS];
    lsb_limits_t lim;
    lsb_link_t link[2];
    lsb_seen_t seen[LSB_SEEN];
    lsb_rate_t rate[2];
    lsb_counts_t n;
} lsb_t;

void lsb_init(lsb_t *b);
bool lsb_pair(lsb_t *b, uint8_t mt_chan, uint8_t mc_chan, bool on);
bool lsb_paired(const lsb_t *b, uint8_t net, uint8_t chan, uint8_t *other);
void lsb_link(lsb_t *b, int net, const lsb_link_t *l);
const char *lsb_arm(lsb_t *b, bool on, uint32_t now);
lsb_verdict_t lsb_offer(lsb_t *b, const lsb_in_t *in, uint32_t now, lsb_out_t *out);
void lsb_unsent(lsb_t *b, const lsb_out_t *out, uint32_t now);
const char *lsb_tagged(const char *text, int *net, char *from, int cap);
int lsb_tag(char *out, int cap, int src_net, const char *from, const char *text);
uint32_t lsb_hash(uint8_t net, const char *from, const char *text);
uint32_t lsb_budget_ms(const lsb_t *b, int net);
uint32_t lsb_used_ms(const lsb_t *b, int net, uint32_t now);
const char *lsb_verdict_name(lsb_verdict_t v);

#ifdef __cplusplus
}
#endif
