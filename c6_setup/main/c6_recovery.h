/* SPDX-License-Identifier: GPL-3.0-or-later
 * Result is a C6 app offset. Zero means both apps match. Any ambiguity
 * stops recovery, including failure while reading the apparently bad copy. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline uint32_t c6_recovery_target(bool layout,bool read_ok,
                                          bool low_good,bool high_good,uint32_t bytes)
{
    if(!layout || !read_ok || !bytes || bytes>0x1e0000 || (!low_good && !high_good))
        return UINT32_MAX;
    if(low_good && high_good)return 0;
    return low_good?0x1f0000:0x10000;
}
