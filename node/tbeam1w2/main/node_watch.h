#pragma once
#include "watch_core.h"

void watch_set_running(bool on);
bool watch_running(void);
void watch_observe(nc_match_t m, const uint8_t mac[6], unsigned radio, unsigned type, int8_t rssi);
unsigned watch_snapshot(watch_row_t *out, unsigned cap);
unsigned watch_take_notice(int8_t *best);   /* dispatch one queued alert on the OLED task */
void watch_sd_flush(void);          /* called under the SD bus lock after LR2021 idle */
