/* Several LoRa channels on one radio, whatever it is. The LR2021 scans on its
   own (lr20xx_chip_lora_scan). An SX1262 is stepped through the list from
   here: it listens on a channel for the few symbols a preamble takes to show,
   stays when one does, and goes on. It hears one channel at a time, so of
   short preambles on a long list it misses some.

   The caller holds the mesh's radio. Both calls block until the sink returns
   false; packets and idle ticks reach it on the caller's task. The LoRa
   settings from before are back when they return. */
#ifndef LS_LORA_HOP_H
#define LS_LORA_HOP_H
#include "ls_lora_lr20xx.h"
#ifdef __cplusplus
extern "C" {
#endif
/* 1 to 32 channels of 150 to 960 MHz on an SX1262. A packet's data is NULL
   when its check sum failed there: the chip does not hand those out. */
esp_err_t ls_lora_multi_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_chip_scan_sink_t sink, void *ctx,
                             lr20xx_chip_scan_stats_t *stats);
/* The counters so far, only from the sink. */
esp_err_t ls_lora_multi_scan_counters(lr20xx_chip_scan_stats_t *stats);
bool ls_lora_multi_scan_ok(void);        /* the fitted radio can */
#ifdef __cplusplus
}
#endif
#endif
