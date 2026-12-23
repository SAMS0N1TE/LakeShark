/* CHAT's line on HOME while its screen is closed (ls_chat_tile.c). */
#ifndef LS_CHAT_TILE_H
#define LS_CHAT_TILE_H
#include <stdint.h>
const char *ls_chat_tile_line(void);
void ls_chat_tile_tick(void);
void ls_chat_tile_read(uint32_t id);     /* the newest id read in the room that is open */
#endif
