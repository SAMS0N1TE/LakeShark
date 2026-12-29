#ifndef LS_AIR_LOG_H
#define LS_AIR_LOG_H
#include "../../../../app-sdk/lib/lap_air_log.h"
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef lap_air_frame_t air_frame_t;

/* Frames on their way from the receive task to the task that writes the card:
   one puts, one takes, nobody waits. `size` is a power of two. */
typedef struct {
    air_frame_t *at;
    uint32_t size, head, tail, dropped;
} air_ring_t;
void air_ring_init(air_ring_t *r, air_frame_t *room, uint32_t size);
bool air_ring_put(air_ring_t *r, const air_frame_t *f);
bool air_ring_take(air_ring_t *r, air_frame_t *f);

#ifdef __cplusplus
}
#endif
#endif
