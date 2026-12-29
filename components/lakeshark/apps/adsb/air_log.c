#include "air_log.h"

void air_ring_init(air_ring_t *r, air_frame_t *room, uint32_t size)
{
    *r = (air_ring_t){ .at = room, .size = room ? size : 0 };
}
bool air_ring_put(air_ring_t *r, const air_frame_t *f)
{
    const uint32_t h = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    if (h - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) >= r->size) { __atomic_fetch_add(&r->dropped, 1, __ATOMIC_RELAXED); return false; }
    r->at[h & (r->size - 1)] = *f;
    __atomic_store_n(&r->head, h + 1, __ATOMIC_RELEASE);
    return true;
}
bool air_ring_take(air_ring_t *r, air_frame_t *f)
{
    const uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    if (t == __atomic_load_n(&r->head, __ATOMIC_ACQUIRE)) return false;
    *f = r->at[t & (r->size - 1)];
    __atomic_store_n(&r->tail, t + 1, __ATOMIC_RELEASE);
    return true;
}
