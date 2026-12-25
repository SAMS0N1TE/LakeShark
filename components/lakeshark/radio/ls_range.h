/* Distance between two LR2021 radios, measured by the chip.

   One side asks, the other side's chip answers by itself a fixed time later,
   and the asking chip times the round trip. Both sides run the same session:
   between two questions a session answers the other side's. The number counts
   from a zero that belongs to the pair of boards, so a user sets it once with
   the two side by side. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

#define LS_RANGE_M_PER_COUNT 0.0732421875f   /* 150 / (4096 x 0.5 MHz) */

typedef struct {
    uint32_t hz;          /* 0: 915 MHz */
    uint32_t pair;        /* both sides use the same number */
    int8_t dbm;           /* at the chip */
    bool far;             /* SF10 instead of SF7: about 9 dB weaker signals, 40 ms instead of 10 */
} ls_range_cfg_t;

typedef struct {
    int32_t counts;       /* round trip, LS_RANGE_M_PER_COUNT each, not zeroed */
    float rssi_dbm;       /* the answer, here */
} ls_range_hit_t;

/* An LR2021 on the first radio, not in use by something exclusive. */
bool ls_range_supported(void);
/* Takes the radio (MESH pauses) and starts answering. */
esp_err_t ls_range_begin(const ls_range_cfg_t *cfg);
/* One question, 10 to 60 ms. ESP_ERR_TIMEOUT: nobody answered. */
esp_err_t ls_range_ask(ls_range_hit_t *out);
/* Questions answered since the last call; keeps the answering side going.
   Call it every 100 ms or so. */
unsigned ls_range_answered(void);
void ls_range_end(void);

#ifdef __cplusplus
}
#endif
