/* No LoRa radio, for a test whose screens ask only whether one is there. */
#include "ls_lora.h"
bool ls_lora_present(void) { return false; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_NONE; }
/* and no W16 on the USB port (ls_wf_source.h) */
bool ls_wf_source_w16(void) { return false; }
/* so nothing listens to the mesh for it either (ls_mesh.h) */
bool ls_mesh_listen_only(void) { return false; }
