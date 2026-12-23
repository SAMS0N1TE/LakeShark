/* SETTINGS asks whether the screen slides; these tests have one that does not. */
#include "ls_slide_ui.h"

bool ls_slide_on(void) { return false; }
ls_slide_opts_t ls_slide_opts(void) { return (ls_slide_opts_t){ 0 }; }
void ls_slide_opts_set(ls_slide_opts_t o) { (void)o; }
uint32_t ls_slide_lag_us(void) { return 0; }
