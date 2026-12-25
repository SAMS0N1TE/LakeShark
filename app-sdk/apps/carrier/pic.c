#include "pic.h"

void pic_edges(l3_scene *sc, uint8_t line, uint8_t rim) {
    uint8_t *d = l3_dots(sc);
    int w, h;
    l3_size(sc, &w, &h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t *o = &d[y * w + x];
            if (*o != PIC_EDGE) continue;
            *o = line;
            if (l3_pick(sc, x, y) == PIC_HULL && ((y > 0 && l3_pick(sc, x, y - 1) != PIC_HULL) || (x > 0 && l3_pick(sc, x - 1, y) != PIC_HULL)))
                *o = rim;
        }
}
