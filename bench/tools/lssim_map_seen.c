/* What the simulator's map views held. A view of bare ground compares equal to every other one, so a map
 * test over an empty place passes whatever the engine does: the last line of each run says how many views
 * had a road, a shore or a name in them. tests/map_seen.py reads it. */
#include "cartocore/render.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned s_views, s_filled;

static void report(void)
{
    printf("map views: %u drawn, %u with something in them\n", s_views, s_filled);
}

int __real_cc_render(cc_renderer *, const cc_ctile *, unsigned, int64_t, int64_t, cc_mode, int, cc_cell *);
int __wrap_cc_render(cc_renderer *r, const cc_ctile *map, unsigned z, int64_t left, int64_t top,
                     cc_mode mode, int labels, cc_cell *cells)
{
    int ok = __real_cc_render(r, map, z, left, top, mode, labels, cells);
    if (!s_views++) atexit(report);
    s_filled += ok && r->scene.features;
    return ok;
}
