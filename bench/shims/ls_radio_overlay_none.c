/* Navigation fixtures have no hardware receiver or gain overlay. */
#include "ls_radios_stop.h"
#include "ls_rf_panel.h"

bool ls_radios_who(const char *owner, const char **app)
{
    (void)owner; (void)app;
    return false;
}

bool ls_radios_stop(const char *owner, const char **app)
{
    (void)owner; (void)app;
    return false;
}

tui_rect ls_rf_aux_begin(tui_rect area, int job, const void *owner)
{
    (void)job; (void)owner;
    return area;
}

void ls_rf_aux_draw(tui_surface *sf, tui_rect area)
{
    (void)sf; (void)area;
}

bool ls_rf_aux_touch(const void *owner, int col, int row)
{
    (void)owner; (void)col; (void)row;
    return false;
}

bool ls_rf_aux_key(const void *owner, ls_tk_t key, char ch)
{
    (void)owner; (void)key; (void)ch;
    return false;
}
