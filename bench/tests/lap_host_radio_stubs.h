#pragma once

#include "ls_lap_sys.h"
#include "ls_rf_panel.h"
#include "ls_rid.h"

/* The loader fixtures have no radio sessions, gain tray or Remote ID feed. */
void ls_lap_sys_close_radios(void) {}

tui_rect ls_rf_aux_begin(tui_rect area, int job, const void *owner)
{
    (void)job;
    (void)owner;
    return area;
}

void ls_rf_aux_draw(tui_surface *sf, tui_rect area)
{
    (void)sf;
    (void)area;
}

bool ls_rf_aux_key(const void *owner, ls_tk_t key, char ch)
{
    (void)owner;
    (void)key;
    (void)ch;
    return false;
}

bool ls_rf_aux_touch(const void *owner, int col, int row)
{
    (void)owner;
    (void)col;
    (void)row;
    return false;
}

size_t ls_rid_snapshot(ls_rid_drone_t *out, size_t cap, int64_t now_us)
{
    (void)out;
    (void)cap;
    (void)now_us;
    return 0;
}
