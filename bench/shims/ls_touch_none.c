/* No finger on the glass, for suites that draw lists without touch. */
#include "ls_tui_touch.h"
#include <stddef.h>

bool ls_tui_touch_held(int *start_col, int *start_row, int *col, int *row)
{
    (void)start_col; (void)start_row; (void)col; (void)row;
    return false;
}

/* No keyboard modifiers either (the desk frame asks for Alt). */
uint8_t ls_tui_input_mods(void) { return 0; }
int ls_tui_touch_velocity(void) { return 0; }
bool ls_tui_touch_tap_px(int *x0,int *y0,int *x,int *y)
{
    (void)x0; (void)y0; (void)x; (void)y;
    return false;
}
