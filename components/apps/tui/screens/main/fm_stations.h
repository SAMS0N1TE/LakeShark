#pragma once
#include "../../ls_tui_screen.h"

bool fm_stations_draw(tui_surface *sf, tui_rect area);
bool fm_stations_input(bool touch, int x, int y);
