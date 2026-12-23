/* The boot splash's globe: 360 by 180 one degree squares, north first from
   180 W, as runs of (length - 1) << 3 | continent, 0 for sea. A run never
   crosses a row. Continents count from 1 in the order MAP's chooser has them. */
#ifndef LS_SPLASH_WORLD_H
#define LS_SPLASH_WORLD_H
#include <stdint.h>

#define LS_SPLASH_WORLD_W 360
#define LS_SPLASH_WORLD_H_ 180
extern const uint8_t ls_splash_world[];

/* All of it, a continent a byte: LS_SPLASH_WORLD_W * LS_SPLASH_WORLD_H_. */
static inline void ls_splash_world_unpack(uint8_t *out)
{
    const int all = LS_SPLASH_WORLD_W * LS_SPLASH_WORLD_H_;
    const uint8_t *p = ls_splash_world;
    for (int i = 0; i < all; p++)
        for (int n = (*p >> 3) + 1; n && i < all; n--) out[i++] = *p & 7;
}

#endif
