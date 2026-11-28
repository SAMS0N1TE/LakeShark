/* For a screen test that links ls_deskui.c (a desk menu bar) without the
   router: no modifier keys held, no screen switching. */
#include <stdint.h>

uint8_t ls_tui_input_mods(void) { return 0; }
int ls_tui_screen_current(void) { return 0; }
