/* CHAT's line on HOME, "3 new" while LISTEN keeps a room open. In the
   firmware, because CHAT's screen is a module (ls_mod.h) that is not loaded
   until somebody opens it. */
#include "ls_chat_tile.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "ls_app.h"
#include "ls_hub.h"

static char s_tile[16] = "talk";
static uint32_t s_read;
void ls_chat_tile_read(uint32_t id) { s_read = id; }
/* A fixed buffer: the app table keeps the pointer. */
const char *ls_chat_tile_line(void) { return s_tile; }
void ls_chat_tile_tick(void)
{
    EXT_RAM_BSS_ATTR static ls_chat_msg_t m;
    const ls_app_t *cur = ls_app_current();
    const int n = ls_chat_count();
    if (!ls_chat_background() || !ls_chat_channel()[0] || !n || (cur && !strcmp(cur->id, "chat"))) { snprintf(s_tile, sizeof(s_tile), "talk"); return; }
    if (!ls_chat_get(n - 1, &m)) return;
    if (s_read && m.id > s_read) snprintf(s_tile, sizeof(s_tile), "%lu new", (unsigned long)(m.id - s_read));
    else snprintf(s_tile, sizeof(s_tile), "listening");
}
