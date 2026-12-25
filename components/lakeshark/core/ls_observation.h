#pragma once
/* Nonblocking producer queue and carto-idle observation reducer. */
#include "../../../app-sdk/include/lap_observation.h"
#ifdef __cplusplus
extern "C" {
#endif
#define LS_OBS_CAP 64
typedef struct {
    lap_observation_t sample;
    uint32_t received_ms, count;
} ls_obs_point;
typedef struct {
    unsigned accepted, duplicate, invalid, full, unlocated, evicted, late;
} ls_obs_stats;
int ls_obs_put(const lap_observation_t *r, uint32_t ms);
void ls_obs_step(void);
int ls_obs_snapshot(ls_obs_point *out, unsigned *revision);
ls_obs_stats ls_obs_counts(void);
void ls_obs_replay(unsigned scene, uint32_t ms);
#ifdef __cplusplus
}
#endif
