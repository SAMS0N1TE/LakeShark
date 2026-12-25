/* LORA LABS' LR2021 modes beyond the field worker's: each draws the whole
   area under LABS, keeps its own keys, and hands 'm' back to LABS as MODE. */
#ifndef LABS_MODES_H
#define LABS_MODES_H

#include <stdbool.h>
#include <stddef.h>
#include "../../ls_tui_screen.h"

/* ZIGBEE: 802.15.4 networks on 2.4 GHz (labs_zigbee.c). */
void labs_zb_enter(void);
void labs_zb_leave(void);
void labs_zb_draw(tui_surface *sf, tui_rect area);
bool labs_zb_key(ls_tk_t k, char ch);
char labs_zb_touch(int col, int row);
void labs_zb_summary(char *out, size_t n);
bool labs_zb_mini(tui_surface *sf, tui_rect r);     /* its channels in a few rows; false with nothing heard */

/* HUNT: every LoRa packet on up to 32 channels at once (labs_hunt.c). */
void labs_hunt_enter(void);
void labs_hunt_leave(void);
void labs_hunt_draw(tui_surface *sf, tui_rect area);
bool labs_hunt_key(ls_tk_t k, char ch);
char labs_hunt_touch(int col, int row);
void labs_hunt_summary(char *out, size_t n);
bool labs_hunt_mini(tui_surface *sf, tui_rect r);

#endif
