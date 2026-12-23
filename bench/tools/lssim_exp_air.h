/* What there is to hear in the simulator when LSSIM_AIR is set: made-up
   transmitters, coded the way the real ones are, handed to the experiments
   as the bytes, chips and levels the radio would give them. Every decoder
   between here and the page is the firmware's own. The simulator only: no
   part of this is in any firmware. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"

bool  air_on(void);
/* Run `seconds` of radio time through the running experiment, off screen. */
void  air_skip(void);

void  air_fsk_begin(const ls_fsk_cfg_t *cfg);
void  air_fsk_retune(uint32_t hz);
int   air_fsk_poll(uint8_t *buf, size_t size, float *rssi);
int   air_stream(uint8_t *buf, size_t size, bool *restarted);
void  air_ook_begin(const ls_ook_cfg_t *cfg);
int   air_ook_poll(uint8_t *buf, size_t size, float *rssi);
void  air_end(void);
float air_level(void);                          /* at the open session's frequency */
void  air_scan_begin(uint32_t lo, uint32_t hi);
int   air_scan(float *dbm, int n);
void  air_engine_begin(int engine, unsigned preset, unsigned channel);
int   air_engine_poll(uint8_t *buf, size_t size, lr20xx_engine_packet_t *out);
/* DOPPLER RADAR's I/Q: the other board's tone and what moves in front of it. */
size_t air_radar(uint32_t tuned_hz, uint8_t *iq16, size_t pairs);
