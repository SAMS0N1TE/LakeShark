#pragma once
#include "lakeshark_app.h"
#include <stdlib.h>

/* Exclusive right edge for text or a grid crossing the sideways camera.
   The footer and other rows retain the full width of the glass. */
static inline int lap_text_right(int right, int y, int rows)
{
    char text[40], *p = text;
    if (!lap_value_text("ui.cutout", text, sizeof(text))) return right;
    int hole[4];
    for (int i = 0; i < 4; ++i) {
        hole[i] = (int)strtol(p, &p, 10);
        if (i < 3 && *p++ != ',') return right;
    }
    if (y >= hole[1] + hole[3] || y + rows <= hole[1] ||
        right <= hole[0] || right > hole[0] + hole[2] || hole[0] <= 0) return right;
    return hole[0];
}
