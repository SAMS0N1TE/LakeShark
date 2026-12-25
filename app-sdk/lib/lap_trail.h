/* One number over time in 140 bytes, however long it runs: the largest of each
   slot. It starts with a slot a second; when the 64 are full, two become one and a
   slot is twice as long, so a minute and a day both fit the picture.

       static lap_trail_t T;                              // zeroed is empty
       lap_trail_add(&T, lap_millis(), rssi);             // whenever one is heard

       lap_plot_begin(&P, x, y, w, h, -secs, 0, -100, -30);
       lap_trail_draw(&P, &T, lap_millis(), 0, green);    // seconds before now, across
       lap_plot_flush(&P);

   A slot nothing was heard in stays empty: the line crosses gaps of up to join_ms
   (at least two slots) and stops at longer ones. One heard alone is a thick point. */
#ifndef LAP_TRAIL_H
#define LAP_TRAIL_H
#include "lap_plot.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_TRAIL_N 64
#define LAP_TRAIL_NONE INT16_MIN
typedef struct {
    uint32_t t0, slot_ms;               /* slot_ms 0: empty */
    int16_t n, v[LAP_TRAIL_N];
} lap_trail_t;

void lap_trail_add(lap_trail_t *t, uint32_t now_ms, int v);
uint32_t lap_trail_secs(const lap_trail_t *t, uint32_t now_ms);         /* since the first, at least 1; 0 empty */
bool lap_trail_ends(const lap_trail_t *t, int *lo, int *hi);            /* the least and the most in it */
void lap_trail_draw(lap_plot_t *p, const lap_trail_t *t, uint32_t now_ms, uint32_t join_ms, uint8_t attr);

#ifdef __cplusplus
}
#endif
#endif
