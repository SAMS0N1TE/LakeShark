/* What was pressed, when and for how long: a line for each key, the last few
   seconds running past, now at the right. For anything that is on or off: keys,
   the directions of a stick, a relay, a squelch.

       static lap_held_t H;
       static const lap_held_line_t LINE[] = {{"1", LAP_CYAN | LAP_BRIGHT}, {"UP", LAP_GREEN}};
       every frame:  lap_held_put(&H, mask, lap_millis());       bit 0 is LINE[0]
       draw:         lap_held_draw(&H, x, y, w, h, LINE, 2, 5000, lap_millis());

   Only what was used gets a line, always in the order of LINE. When there are
   more than fit, the ones used last stay. The time at the right is that of the
   last press, bright while it lasts. */
#ifndef LAP_HELD_H
#define LAP_HELD_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_HELD_LINES 32
#define LAP_HELD_PRESSES 96                     /* ended ones that are kept, the oldest go first */
typedef struct { const char *name; uint8_t attr; } lap_held_line_t;
typedef struct {
    uint32_t mask, used;                        /* on now; ever on */
    uint32_t from[LAP_HELD_LINES], last_ms[LAP_HELD_LINES], count[LAP_HELD_LINES];
    struct { uint32_t from, to; uint8_t line; } past[LAP_HELD_PRESSES];
    int n;
} lap_held_t;

void lap_held_clear(lap_held_t *h);
void lap_held_put(lap_held_t *h, uint32_t mask, uint32_t now);
/* How long line i is on, or was the last time; *on says which. */
uint32_t lap_held_ms(const lap_held_t *h, int i, uint32_t now, bool *on);
/* Was line i on at any moment from a to b? */
bool lap_held_at(const lap_held_t *h, int i, uint32_t a, uint32_t b);
/* The lines to show in `rows` rows, in order; returns how many. */
int lap_held_pick(const lap_held_t *h, int n, int rows, uint8_t *out);
/* Rows drawn. span: milliseconds across the tape. */
int lap_held_draw(const lap_held_t *h, int x, int y, int w, int rows, const lap_held_line_t *line, int n, uint32_t span, uint32_t now);

#ifdef __cplusplus
}
#endif
#endif
