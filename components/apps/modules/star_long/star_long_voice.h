/* SPDX-License-Identifier: GPL-3.0-only
 * Speech for the long range modem: Codec 2 700C, 28 bits every 40 ms, six
 * slices a block. Every other slice waits for the next block, so a lost block
 * leaves holes with a neighbour on both sides, and the holes are filled along
 * the curve between those neighbours. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "star_long.h"
enum { SLV_SLICE=320, SLV_SLICES=6, SLV_PCM=SLV_SLICE*SLV_SLICES, SLV_PARAMS=22 };
/* What the last block of a call says about its sender. */
typedef struct { uint32_t id; bool located; int32_t lat_e6,lon_e6; } slv_who_t;
struct CODEC2;
typedef struct { struct CODEC2 *codec; uint32_t late[SLV_SLICES/2]; } slv_tx_t;
bool slv_tx_open(slv_tx_t *t);
void slv_tx_close(slv_tx_t *t);
void slv_tx_block(slv_tx_t *t,const int16_t *pcm,uint8_t *out);   /* 240 ms at 8 kHz */
/* The microphone before the coder, 8 kHz, in place. 16 ms late. */
enum { SLV_MIC_FFT=256 };
typedef struct {
    struct kiss_fftr_state *fwd,*inv;
    float win[SLV_MIC_FFT],in[SLV_MIC_FFT],out[SLV_MIC_FFT],low[2][2];
    float smooth[SLV_MIC_FFT/2+1],least[SLV_MIC_FFT/2+1],noise[SLV_MIC_FFT/2+1],was[SLV_MIC_FFT/2+1];
    float t[SLV_MIC_FFT],f[SLV_MIC_FFT/2+1][2];
    float gain,next,peak; bool voice; int frames,at;
} slv_mic_t;
bool slv_mic_open(slv_mic_t *m);
void slv_mic_close(slv_mic_t *m);
void slv_mic_start(slv_mic_t *m);                /* before each transmission */
void slv_mic_run(slv_mic_t *m,int16_t *pcm,int n);
/* The first block has no slices of an earlier one to carry. Those 84 bits hold
 * a note instead; reading it leaves the block without it. */
enum { SLV_NOTE=11 };
void slv_note(uint8_t *block,uint8_t note[SLV_NOTE],bool put);
void slv_note_who(const slv_who_t *who,uint8_t note[SLV_NOTE]);
void slv_note_read(const uint8_t note[SLV_NOTE],slv_who_t *who);
void slv_tx_last(slv_tx_t *t,const slv_who_t *who,uint8_t *out);
typedef struct {
    struct CODEC2 *codec; float early[SLV_SLICES/2][SLV_PARAMS],last[SLV_PARAMS]; bool have_early,started; int run;
    unsigned filled,silent;
} slv_rx_t;
bool slv_rx_open(slv_rx_t *r);
void slv_rx_close(slv_rx_t *r);
void slv_rx_start(slv_rx_t *r);                          /* a new call */
/* Block or NULL for a lost one. Gives the 240 ms before it: 0 or SLV_PCM samples. */
int slv_rx_block(slv_rx_t *r,const uint8_t *data,bool end,int16_t *pcm,slv_who_t *who);
/* Twelve four-bit tags of one repetition: who is talking and where, in turns. */
void slv_ping(const slv_who_t *who,bool place,uint8_t *tag);
bool slv_ping_read(const uint8_t *tag,slv_who_t *who);
