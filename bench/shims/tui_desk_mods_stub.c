/* No modifier keys held: for a test that links the desk kit (ls_deskui.c) without
   ls_tui_touch.c or ls_touch_none.c. Added by the rule at the end of bench/CMakeLists.txt. */
#include <stdint.h>

uint8_t ls_tui_input_mods(void) { return 0; }
