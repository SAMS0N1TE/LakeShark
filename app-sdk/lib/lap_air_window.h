#ifndef LAP_AIR_WINDOW_H
#define LAP_AIR_WINDOW_H

#include <stdbool.h>
#include <stdint.h>

/* Feed each CRC-accepted frame once. Zero means no usable ICAO address.
   Use one writer and serialize access if another task reads the window. */
typedef struct {
    int64_t start_us;
    uint32_t duration_us, good, distinct;
    bool overflow;
    uint32_t address[128];
} lap_air_window_t;

static inline void lap_air_window_start(lap_air_window_t *w, int64_t now_us, uint32_t duration_us)
{
    w->start_us = now_us;
    w->duration_us = duration_us;
    w->good = w->distinct = 0;
    w->overflow = false;
}

static inline void lap_air_window_add(lap_air_window_t *w, int64_t now_us, uint32_t icao)
{
    if ((uint64_t)now_us - (uint64_t)w->start_us >= w->duration_us) return;
    ++w->good;
    if (!icao || icao > 0xffffffu || w->overflow) return;
    for (uint32_t i = 0; i < w->distinct; ++i)
        if (w->address[i] == icao) return;
    if (w->distinct == sizeof(w->address) / sizeof(w->address[0])) {
        w->overflow = true;
        return;
    }
    w->address[w->distinct++] = icao;
}
#endif
