/* Who was there when: a lane for each sender, the last quarter of an hour or
   the last eight hours along it, newest at the right.

       static lap_lane_t L[20];
       once a second for each lane:   lap_lane_look(&L[i], lap_millis());
       something heard:               lap_lane_hit(&L[i], lap_millis(), 1);
       draw:                          lap_lane_draw(&L[i], x, y, w, lap_millis(), LAP_LANE_15MIN, green);
                                      lap_lane_axis(x, y + 1, w, LAP_LANE_15MIN, dim);

   A lane keeps time that was not listened apart from time that was quiet:
   the first stays empty, the second is a row of dots. */
#ifndef LAP_LANES_H
#define LAP_LANES_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_LANE_15MIN, LAP_LANE_8H, LAP_LANE_SPANS };
#define LAP_LANE_SLOTS 90                       /* 10 seconds, or 5 min 20 s each */

typedef struct {
    uint32_t at[LAP_LANE_SPANS];                /* the newest slot, counted from time 0 */
    uint8_t s[LAP_LANE_SPANS][LAP_LANE_SLOTS];  /* 0 not listened, 1 quiet, more: heard that often */
} lap_lane_t;

void lap_lane_clear(lap_lane_t *l);
void lap_lane_look(lap_lane_t *l, uint32_t now_ms);
void lap_lane_hit(lap_lane_t *l, uint32_t now_ms, unsigned times);
/* Listened slots of a span in percent of the span, and those of them with something heard. */
void lap_lane_share(const lap_lane_t *l, uint32_t now_ms, int span, int *listened, int *heard);
void lap_lane_draw(const lap_lane_t *l, int x, int y, int w, uint32_t now_ms, int span, uint8_t attr);
/* Only where something was heard, one mark a column: alerts over a lane of sightings. */
void lap_lane_mark(const lap_lane_t *l, int x, int y, int w, uint32_t now_ms, int span, char mark, uint8_t attr);
void lap_lane_axis(int x, int y, int w, int span, uint8_t attr);   /* "-15m ---- -8m ---- now" */
const char *lap_lane_span_name(int span);       /* "15 MIN", "8 HOURS" */

#ifdef __cplusplus
}
#endif
#endif
