/* No finger held, for suites that link the lists but never touch one and
   stub the rest of the touch themselves. */
#include "ls_tui_touch.h"

bool ls_tui_touch_held(int *start_col, int *start_row, int *col, int *row)
{
    (void)start_col; (void)start_row; (void)col; (void)row;
    return false;
}
