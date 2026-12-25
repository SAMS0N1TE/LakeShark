/* REPORT's saved boot log and HOME's LoRa question, for the screen dump. */
#include "../../components/lakeshark/core/ls_bootlog.h"
#include "ls_lora.h"
bool ls_bootlog_save(const char *dir) { (void)dir; return false; }
bool ls_lora_present(void) { return true; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_NONE; }
bool ls_wf_source_w16(void) { return false; }
bool ls_mesh_listen_only(void) { return false; }
