#include "vdl2_air.h"

#include <stdatomic.h>

#include "esp_attr.h"

EXT_RAM_BSS_ATTR static vdl2_heard_t s_log[VDL2_AIR_MAX];
static atomic_uint s_head;       /* frames ever noted; the entry below it is the newest */
static atomic_uint s_from;       /* what a clear left behind                            */

void vdl2_air_note(uint32_t src, uint8_t src_type, uint32_t dst, uint8_t dst_type, uint8_t c, int len, int64_t us)
{
    const unsigned h = atomic_load_explicit(&s_head, memory_order_relaxed);
    s_log[h % VDL2_AIR_MAX] = (vdl2_heard_t){
        .us = us, .src = src, .dst = dst, .len = (uint16_t)(len > 0 ? len : 0),
        .src_type = src_type, .dst_type = dst_type,
        .kind = !(c & 1u) ? VDL2_K_DATA : (c & 3u) == 1u ? VDL2_K_ACK : ((c >> 2) & 0x3b) == 0x2b ? VDL2_K_LINK : VDL2_K_OTHER};
    atomic_store_explicit(&s_head, h + 1u, memory_order_release);
}
uint32_t vdl2_air_total(void)
{
    return atomic_load_explicit(&s_head, memory_order_acquire) - atomic_load_explicit(&s_from, memory_order_relaxed);
}
bool vdl2_air_at(int back, vdl2_heard_t *out)
{
    const unsigned h = atomic_load_explicit(&s_head, memory_order_acquire), n = h - atomic_load_explicit(&s_from, memory_order_relaxed);
    /* The oldest few may be written over while they are read. */
    if (back < 0 || (unsigned)back >= n || back >= VDL2_AIR_MAX - 8) return false;
    *out = s_log[(h - 1u - (unsigned)back) % VDL2_AIR_MAX];
    return true;
}
void vdl2_air_clear(void)
{
    atomic_store_explicit(&s_from, atomic_load_explicit(&s_head, memory_order_acquire), memory_order_relaxed);
}
