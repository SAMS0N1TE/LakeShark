#ifndef BH_WINDOW_H
#define BH_WINDOW_H

#include <stdbool.h>
#include <stdint.h>

/* The caller owns the BLE lease. The window owns only its LR scanner. */
const char *bh_window_open(const uint8_t addr[6], uint8_t type, int capture, int scan);
void bh_window_poll_radio(void);
void bh_window_advert(const uint8_t addr[6], uint8_t type, uint64_t timestamp_us);
bool bh_window_visible(void);
void bh_window_frame(void);
void bh_window_close(void);
void bh_window_repeat(void);
void bh_window_other_dwell(void);
void bh_window_toggle_timing(void);
void bh_window_log_status(void);
bool bh_window_touch(int col, int row);

#endif
