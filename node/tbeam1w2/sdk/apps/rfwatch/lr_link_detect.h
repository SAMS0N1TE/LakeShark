#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LR_LINK_CHANNELS = 52, LR_LINK_RATES = 3 };
typedef enum { LR_LINK_QUIET, LR_LINK_ACTIVITY, LR_LINK_FIXED, LR_LINK_HOPPING } lr_link_kind_t;
typedef struct {
    uint32_t hits[LR_LINK_CHANNELS], probes[LR_LINK_CHANNELS];
    int64_t last_us, channel_us[LR_LINK_CHANNELS];
    unsigned last_channel, changes, intervals, matches[LR_LINK_RATES], hop_matches[LR_LINK_RATES];
    unsigned cycle_gcd[LR_LINK_RATES];
    uint16_t rates[LR_LINK_RATES];
    unsigned blank_us;
} lr_link_detect_t;
typedef enum { LR_LINK_UNKNOWN, LR_LINK_ELRS_CAD, LR_LINK_ELRS_BURST, LR_LINK_CROSSFIRE_BURST } lr_link_type_t;
typedef struct {
    lr_link_kind_t kind;
    lr_link_type_t type;
    unsigned confidence, rate_hz, channels, hits, cadence_percent;
} lr_link_result_t;

/* sf=0 uses carrier bursts. Other profiles use 500 kHz LoRa CAD. */
void lr_link_init(lr_link_detect_t *s, unsigned sf);
void lr_link_hit(lr_link_detect_t *s, unsigned channel, int64_t us);
lr_link_result_t lr_link_result(const lr_link_detect_t *s);

/* A new channel starts disarmed until the first quiet sample. */
typedef struct { bool armed; int64_t start_us; } lr_burst_t;
bool lr_link_burst(lr_burst_t *b, float dbm, int64_t us, int64_t *edge_us);

#ifdef __cplusplus
}
#endif
