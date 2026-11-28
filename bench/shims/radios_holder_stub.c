/* scr_radios.c's two helpers for screens that wait on an SDR (FM, RF SURVEY,
   COMPASS), for host tests that draw those screens without RADIOS: nothing
   holds a dongle here, and RADIOS is not opened. */
#include <stdbool.h>
#include <stddef.h>
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) { (void)endpoint_id; (void)app; (void)n; return false; }
void ls_radios_open(void) {}
