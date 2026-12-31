/* For experiment hosts without a radio list: what is fitted is what is bound. */
#include "ls_lora.h"
ls_lora_chip_t ls_lora_fitted(void) { return ls_lora_chip(); }
