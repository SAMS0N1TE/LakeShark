/* The LR2021's receivers for the simulator: silent and refusing unless
   LSSIM_LR2021 is set, which puts made-up networks round it, their frames and
   packets built byte by byte and read by the apps' own parsers. */
#ifndef LABS_SIM_RADIO_H
#define LABS_SIM_RADIO_H
#include <stdbool.h>
#include <stdint.h>
typedef struct { int64_t timestamp_us; int16_t rssi_half_dbm; uint8_t lqi_quarter_db, channel, length; bool fcs_ok; uint8_t psdu[127]; } lr20xx_zb_frame_t;
bool labs_sim_radio(void);
int  lr20xx_zb_start(unsigned ch);
int  lr20xx_zb_hop(unsigned ch);
int  lr20xx_zb_stop(void);
bool lr20xx_zb_read(lr20xx_zb_frame_t *f);
int  lr20xx_get_rssi_inst(float *dbm);
/* DECT: `n` bytes of the carrier's bits from bit `from` of its time; its level. */
void  labs_sim_dect_bits(uint32_t hz, int64_t from, uint8_t *d, size_t n);
float labs_sim_dect_level(uint32_t hz, int64_t us);
#include "ls_lora_watch.h"
typedef struct { uint32_t hz, bw_hz; uint8_t sf; } lr20xx_chip_chan_t;
/* The next packet due on one of these channels (`only` >= 0: that one). */
bool labs_sim_packet(const lr20xx_chip_chan_t *ch, int n, uint8_t sync, int only, ls_lw_packet_t *out);
#endif
