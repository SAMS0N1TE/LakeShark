#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Both cell rows and moving pixel sheets use the same frame, tint and text. */
static inline uint16_t blend565(uint16_t fg, uint16_t bg, uint8_t a)
{
    if (a == 0)   return bg;
    if (a >= 252) return fg;
    uint32_t ia = 255u - a;
    uint32_t r = ((((fg >> 11) & 0x1F) * a + (((bg >> 11) & 0x1F) * ia)) + 128) >> 8;
    uint32_t g = ((((fg >> 5) & 0x3F) * a + (((bg >> 5) & 0x3F) * ia)) + 128) >> 8;
    uint32_t b = (((fg & 0x1F) * a + ((bg & 0x1F) * ia)) + 128) >> 8;
    if (r > 0x1F) r = 0x1F;
    if (g > 0x3F) g = 0x3F;
    if (b > 0x1F) b = 0x1F;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

typedef struct { uint16_t frame, paper, strip, name, value; } ls_key_ink_t;

static inline ls_key_ink_t ls_key_ink(uint16_t hue, uint16_t black, uint16_t white, bool lit)
{
    /* On: the full colour with dark letters, inside its frame. The owner's
       approved picture has LOCK ON this way. Off: black behind the letters. */
    return (ls_key_ink_t){hue, lit ? hue : blend565(hue, black, 46), lit ? hue : black,
                          lit ? black : hue, lit ? black : white};
}
