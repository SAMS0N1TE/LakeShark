/* Room in outside memory (PSRAM) for the app being opened.

   Some apps leave copies behind so that coming back is quick: MAP the cell
   catalogs and what its worker is still closing, the globe its outlines, closed
   apps their code and tables (ls_mod.h), TIME MACHINE the last minutes of radio. They are asked for them here, the ones
   that come back quickest first, and only until there is enough. Whoever holds
   a thing frees it, on the task that reads it: asking never frees another
   task's memory. A copy nobody has used for a minute goes by itself. */
#ifndef LS_PSRAM_ROOM_H
#define LS_PSRAM_ROOM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* An app is opened with less than this free: ask. HOME alone takes 4.1 MB. */
#define LS_PSRAM_OPEN (5u << 20)
/* Recorded radio cannot be had back: opening an app takes it only below this. */
#define LS_PSRAM_LAST (2u << 20)
#define LS_KEEP_MS 60000u

/* Asks the keepers in turn until `bytes` are free, and returns what is free
   then. May wait two seconds and more in all, when workers are slow. Any task. */
size_t ls_psram_make_room(size_t bytes);
/* The same for an app about to open: nothing at all while LS_PSRAM_OPEN is free.
   close_ms: how long to wait for a map that was just left to be closed. When
   it is not by then the others keep theirs, unless LS_PSRAM_LAST is not there.
   Zero requests cleanup without waiting for any keeper. */
void ls_psram_open(int close_ms);
/* For a page that is open and short of memory: asks the closed apps, and with radio_too
   TIME MACHINE as well, and comes back at once. What they give is there a moment later,
   so ask again until it is enough. Any task. */
void ls_psram_ask(bool radio_too);
/* Once a UI frame, on the UI task: what is due goes. */
void ls_psram_poll(void);

/* A copy last used at used_ms goes now (both on a 32-bit clock that wraps). */
static inline bool ls_keep_over(uint32_t now_ms, uint32_t used_ms, bool asked)
{
    return asked || now_ms - used_ms >= LS_KEEP_MS;
}

#ifdef __cplusplus
}
#endif
#endif
