#pragma once

#include "../../ls_tui_screen.h"

void ls_locker_page_enter(bool send, void (*options)(void));
void ls_locker_page_options(void);
void ls_locker_page_draw(tui_surface *sf, tui_rect area);
bool ls_locker_page_key(ls_tk_t key, char ch);
bool ls_locker_page_touch(int col, int row);
int ls_locker_page_tab(int col, int row);   /* square: 0 SENT, 1 RECEIVED, -1 neither */
