/* For bench targets without the compass and the field worker: the live half
   of the bearing map (ls_bearing_live.c) as a board with no compass. */
#include <math.h>
#include <string.h>

#include "ls_bearing.h"

void ls_brg_live_begin(void) {}
void ls_brg_live_end(void) {}
void ls_brg_live(ls_brg_live_t *out)
{
    memset(out, 0, sizeof(*out));
    out->head = (ls_brg_head_t){ LS_BRG_HEAD_NONE, NAN, 180.0f, "NO COMPASS" };
}
int ls_brg_command(int argc, char **argv) { (void)argc; (void)argv; return 1; }
