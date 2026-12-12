#ifndef LS_NXDN_WATCH_H
#define LS_NXDN_WATCH_H

#include <stdbool.h>
#include <stdint.h>

#include "nxdn.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t symbols, syncs, frames, flywheel, unlocks, audio, muted;
    uint16_t rate;
    bool locked, inverted, live;
    uint32_t call_ms, quiet_ms;
    nxdn_rx_t rx;
} nxdn_watch_t;

typedef void (*nxdn_pcm_fn)(const uint8_t dibits[NXDN_VCW_DIBITS], bool clear, void *ctx);

void nxdn_watch_reset(void);
void nxdn_watch_samples(const int16_t *samples, int count);
bool nxdn_watch_get(nxdn_watch_t *out);
void nxdn_watch_on_voice(nxdn_pcm_fn fn, void *ctx);
int nxdn_watch_format(const nxdn_watch_t *w, char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif
