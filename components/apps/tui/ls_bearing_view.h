/* The bearing map, drawn: a compass rose in braille with what each direction
   hears as a coloured lobe, the directions heard ticked on the rim, the
   answer as a line coloured by its confidence, where the board points, blips
   where hits were heard, and a level bubble. Nothing on it moves unless a
   level arrives or the heading changes. A heading the screen cannot trust
   draws no needle and says why; turning the map heading-up then falls back
   to north up. UI task only. */

#ifndef LS_BEARING_VIEW_H
#define LS_BEARING_VIEW_H

#include <stdbool.h>
#include <stdint.h>
#include "ls_bearing.h"
#include "ls_compass_art.h"
#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const ls_brg_map_t *map;
    const ls_brg_fix_t *fix;
    const ls_brg_head_t *head;
    float pitch, roll;          /* for the bubble */
    bool bubble;                /* draw the level bubble in the middle */
    bool heading_up;            /* the board's top up, when the heading can be used */
    bool frozen;
    const ls_compass_blip_t *blips; int blip_count;
    int64_t now_us;
} ls_brg_view_t;

/* The scope inside `in` (no frame). */
void ls_brg_draw(tui_surface *sf, tui_rect in, const ls_brg_view_t *v);

/* The words under a scope, three rows from y: the answer and its
   confidence, HOTTER / COLDER with a cold-hot bar, and the heading's state
   with the motion. Returns the rows used. */
int ls_brg_readout(tui_surface *sf, tui_rect clip, int x, int y, int w,
                   const ls_brg_fix_t *f, const ls_brg_live_t *l, const char *unit);

#ifdef __cplusplus
}
#endif
#endif
