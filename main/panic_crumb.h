#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tui/ls_ui_perf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Moves the previous boot's panic record out of RTC memory; call early. */
void panic_crumb_boot(void);
void panic_crumb_register_command(void);
/* The run before's crumbs as text for the error log: a line per core that
   entered the panic handler, then the ticks. True when a core entered it. */
bool panic_crumb_text(char *out, size_t n);
/* Where the core's registers lie since it entered the panic handler, 0 before. */
uintptr_t panic_crumb_frame(int core);
/* The tick hook also notes who had each core, under this frame number (0 not
   at all). The two tables, one a core. */
void panic_crumb_who_frame(uint32_t frame);
const ls_ui_who_t *panic_crumb_who(void);

#ifdef __cplusplus
}
#endif
