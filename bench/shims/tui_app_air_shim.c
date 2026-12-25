/* What SWEEP's square face asks of the radios and of SUB-GHZ, for tests that
   link the TUI apps without them. */
#include "ls_lora.h"
#include "ls_wireless.h"
#include <string.h>
uint32_t ls_lora_caps(void) { return 0; }
void ls_wireless_get(ls_wireless_snapshot_t *out) { memset(out, 0, sizeof(*out)); }
bool ls_scr_subghz_open(int page) { (void)page; return false; }

/* REPORT's saved boot log. */
#include "../../components/lakeshark/core/ls_bootlog.h"
bool ls_bootlog_save(const char *dir) { (void)dir; return false; }
