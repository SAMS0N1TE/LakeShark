/* M5Stack Tab5 bring-up diagnostics: boot lines on the USB-C port, a record
   of the last run that survives a reset, a boot watchdog and a heartbeat.
   Empty on other boards. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* First thing after ls_safe_boot_begin. */
void tab5_diag_boot(bool safe);
/* A boot step starts; kept for the next boot's report. */
void tab5_diag_mark(const char *what);
/* The boot finished; stops the boot watchdog. */
void tab5_diag_running(void);
/* Every 10 s from the UI stall watcher. */
void tab5_diag_beat(uint32_t ui_frames, const char *screen);
/* After the REPL starts: commands typed on the USB-C port run too. */
void tab5_diag_console(const char *prompt, uint32_t stack_bytes);
#ifdef __cplusplus
}
#endif
