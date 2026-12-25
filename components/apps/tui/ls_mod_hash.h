/* How a module's import finds its address in the firmware: by a 32-bit hash
   of the name (FNV-1a). The names themselves were 28 KB of the image.

   modules/build_modules.py writes ls_mod_hashes sorted, ls_mod_exports in the
   same order, and stops the build when two names share a hash. The module
   files still carry the names, so a missing one is reported by its name. */
#pragma once
#include <stdint.h>

static inline uint32_t ls_mod_hash(const char *name)
{
    uint32_t h = 2166136261u;
    while (*name) h = (h ^ (uint8_t)*name++) * 16777619u;
    return h;
}

/* Place of the name in the sorted hashes, or -1. */
static inline int ls_mod_find(const uint32_t *hashes, uint32_t count, const char *name)
{
    const uint32_t want = ls_mod_hash(name);
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (hashes[mid] < want) lo = mid + 1;
        else hi = mid;
    }
    return lo < count && hashes[lo] == want ? (int)lo : -1;
}
