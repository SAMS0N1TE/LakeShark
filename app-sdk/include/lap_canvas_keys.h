#pragma once
#include "lap_tabs.h"
#include <stdio.h>

/* Canvas apps collect keys while composing the picture. Paint after the
   final blit so the picture never replaces the key ground or label. */
typedef struct {
    int x, y, w, h, id; /* hit rectangle in canvas dots */
    int left, width, count, index;
    char name[32];
    uint8_t hue;
    bool active;
} lap_canvas_key_t;

static inline void lap_canvas_key(lap_canvas_key_t *k, int x, int y, int w, int h,
                                  int count, int index, const char *name,
                                  int id, uint8_t hue, bool active)
{
    int dx, span;
    lap_ui_span(w, count, index, &dx, &span);
    *k = (lap_canvas_key_t){ .x = (x + dx) * 2, .y = y * 3, .w = span * 2,
        .h = h * 3, .id = id, .left = x, .width = w, .count = count,
        .index = index, .hue = hue, .active = active };
    snprintf(k->name, sizeof(k->name), "%s", name);
}

static inline void lap_canvas_show_keys(const lap_canvas_key_t *keys, int count)
{
    for (int i = 0; i < count; ++i) {
        const lap_canvas_key_t *k = &keys[i];
        if (k->count)
            lap_ui_face(k->left, k->y / 3, k->width, k->h / 3, k->count, k->index,
                        k->name, NULL, k->hue, k->active);
    }
}
