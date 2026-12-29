#ifndef LS_CAPTION_H
#define LS_CAPTION_H

#include "ls_tui.h"
#include <string.h>

/* Keep integer-cell hit boxes, including for words of the opposite parity.
   The ordinary UTF-8 path still handles translated text outside ASCII. */
static inline void ls_caption_offset(tui_surface *sf, tui_rect r, int y, const char *word, uint8_t ink, int quarter)
{
    const int n = (int)strlen(word);
    const int offset = (r.w - n)*2 + quarter;
    const int x = r.x + offset/4;
    const int phase = offset & 3;
    bool pair = n < r.w && phase;
    for (int i = 0; pair && i < n; ++i) pair = word[i] >= ' ' && word[i] <= '~';
    if (!pair) {
        tui_put_str(sf, r, x, y, word, ink);
        return;
    }
    if (y < r.y || y >= r.y + r.h || y < 0 || y >= sf->h) return;
    for (int i = 0; i <= n; ++i) {
        if (x + i < 0 || x + i >= sf->w) continue;
        int left = i ? word[i-1] - ' ' : 0, right = i < n ? word[i] - ' ' : 0;
        sf->back[y*sf->w + x+i] = (tui_cell){ (int16_t)(LS_FACE_PAIR + (phase-1)*LS_FACE_STEP + left*96 + right), ink };
    }
}

static inline void ls_caption(tui_surface *sf, tui_rect r, int y, const char *word, uint8_t ink)
{
    ls_caption_offset(sf, r, y, word, ink, 0);
}

#endif
