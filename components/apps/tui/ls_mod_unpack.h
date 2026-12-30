#ifndef LS_MOD_UNPACK_H
#define LS_MOD_UNPACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "miniz.h"          /* the ROM's inflate */

/* Raw DEFLATE, both lengths supplied by the module table. The caller reads
   and verifies the stored bytes before expanding them. */
static inline bool ls_mod_unpack(tinfl_decompressor *state, const uint8_t *src, size_t stored,
                                 uint8_t *dst, size_t size)
{
    size_t in = stored, out = size;
    tinfl_init(state);
    return tinfl_decompress(state, src, &in, dst, dst, &out, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE &&
           in == stored && out == size;
}

#endif
