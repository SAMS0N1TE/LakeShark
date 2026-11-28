/* No screen router: for a test that links the desk kit (ls_deskui.c) without
   ls_tui_screen.c. Added by the rule at the end of bench/CMakeLists.txt. */
int ls_tui_screen_current(void) { return 0; }
