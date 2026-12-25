#pragma once
/* The simulator's LR2021: nothing on the air unless LSSIM_LR_AIR is set. */
#include <stdbool.h>
#include <stdint.h>
typedef struct { int64_t timestamp_us; int16_t rssi_half_dbm; uint8_t lqi_quarter_db, channel, length; bool fcs_ok; uint8_t psdu[127]; } lr20xx_zb_frame_t;
int lr20xx_zb_start(unsigned channel);
int lr20xx_zb_hop(unsigned channel);
int lr20xx_zb_stop(void);
bool lr20xx_zb_read(lr20xx_zb_frame_t *f);
/* The channel-activity scan: true when it has packets to hand over. */
typedef void (*lssim_lr_heard_t)(int ch, const uint8_t *data, int len, float rssi, float snr, int32_t fei, bool crc);
bool lssim_lr_scan(lssim_lr_heard_t heard);
