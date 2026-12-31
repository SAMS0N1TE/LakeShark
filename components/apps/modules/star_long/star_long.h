/* SPDX-License-Identifier: GPL-3.0-only
 * Long range voice modem. MSK at 5308 symbols/s, heard coherently through
 * scattered pilots, polar code (1024,184) with a 16 bit check.
 *
 * Time runs in slots of 312 symbols (58.8 ms). The radio is silent for the
 * first 16, which is when both ends change frequency. A call opens with four
 * sync slots on the home channel. After the last one it repeats 48 data slots
 * on 48 other channels and one sync slot at home, 2.88 s in all, so a
 * receiver that missed the start or lost its way gets in at the next pass.
 * Four data slots are a group. A block, 21 bytes of voice, is woven into two
 * groups, half in its own and half in the next: eight hops carry it, and once
 * it is read, half the symbols of the next block's first hops are known. Four
 * more bits ride on the signs of a group's pilots and cost nothing. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../../../../app-sdk/include/lap_seal.h"
enum { SL_BITRATE=31850, SL_SUB=6,                       /* FSK bits a second, bits a symbol */
       SL_DEV_HZ=1465,                                   /* twelve steps of the LR2021's synthesizer */
       SL_HOPS=4, SL_HOP=312, SL_GUARD=16, SL_AIR=SL_HOP-SL_GUARD, SL_WORD=SL_AIR/4,
       SL_HOP_BYTES=SL_AIR*SL_SUB/8, SL_TAGS=16, SL_PILOTS=40,
       SL_N=1024, SL_K=184, SL_CRC=16, SL_BITS=SL_K-SL_CRC, SL_BYTES=SL_BITS/8, SL_LIST=8,
       SL_BLOCKS=12, SL_SLOTS=SL_BLOCKS*SL_HOPS+1, SL_OPEN=4, SL_CHANNELS=SL_SLOTS,
       SL_FS=31250, SL_RING=32768,
       SL_PARTS=37, SL_PART=8 };                         /* a hop's channel is followed in parts of eight symbols */
/* What a block is, told by its check. The first and the last carry a note. */
enum { SL_VOICES, SL_LAST, SL_FIRST, SL_KINDS };
#define SL_RATE (SL_BITRATE/(float)SL_SUB)
#define SL_SLOT_US 58775.51                              /* 2.88 s / 49 */
#define SL_SPAN (SL_FS*(double)SL_HOP*SL_SUB/SL_BITRATE)   /* samples in a slot */
typedef struct { float re,im; } sl_c;
typedef struct { float hz,spread,snr_db,share[SL_HOPS]; int tries; uint8_t tag,kind; } sl_info_t;   /* share: of a hop's power that is the call */
/* A group as heard: symbols after the matched filter, at even power and in tune. */
typedef struct { sl_c z[SL_HOPS][SL_HOP]; float power[SL_HOPS],hz,tuned; uint32_t first; uint8_t tag; } sl_heard_t;
/* The check of a block, one value for each kind. at: its place in the pass. */
typedef struct { unsigned group; const lap_seal_t *seal; } sl_gate_t;

void sl_init(void);
/* Sending: a block becomes symbols, two of them in turn make a group. */
void sl_block(const uint8_t *data,const sl_gate_t *gate,int at,int kind,int8_t code[SL_N]);
void sl_weave(const int8_t *before,const int8_t *now,int tag,int8_t sym[SL_HOPS][SL_HOP]);   /* NULL: nothing there */
void sl_sync(int left,int8_t sym[SL_HOP]);               /* left: sync slots still to come */
/* One slot as FSK bits, its centre moved by hz (at most 130 either way). */
void sl_hop_bits(const int8_t *sym,float hz,uint8_t out[SL_HOP_BYTES]);
/* A group just heard: tuning within span of 0, tag and power. */
void sl_hear(sl_heard_t *g,float span);
/* The block of group a, which ends in group b. before: the block before, when known. */
bool sl_decode(sl_heard_t *a,const sl_heard_t *b,const int8_t *before,const sl_gate_t *gate,int at,uint8_t *data,int8_t *code,sl_info_t *info);

/* 49 channels, spacing apart, home among them. */
typedef struct { uint32_t base,spacing; uint8_t home; } sl_band_t;
static inline uint32_t sl_band_hz(const sl_band_t *b,int channel) { return b->base+(uint32_t)channel*b->spacing; }
/* Slot 0 is the last sync of the opening, 1..48 data, 49 sync again. */
int sl_channel(const sl_band_t *b,uint32_t slot);

/* Receiving, 31250 I/Q pairs a second. */
enum { SL_NOTHING, SL_LOCK, SL_VOICE, SL_HOLE, SL_END, SL_LOST };
typedef struct {
    sl_band_t band; sl_gate_t gate;
    int16_t ring[2*SL_RING];
    uint32_t now;                                        /* samples taken */
    /* search */
    sl_c half[1024],like[4*SL_WORD],sum,anew; uint32_t steps,at,looked; float part,level,bar; int seen;
    struct { float score; double at; float hz; int left; uint32_t step; } hit;
    /* call */
    bool locked,sure; double start; float hz,doubt; uint32_t slot,run; int missed;
    sl_heard_t heard[2]; int8_t code[2][SL_N],known; unsigned groups;   /* code[known]: the block before, -1 for none */
    /* last result */
    uint32_t block; int place; uint8_t data[SL_BYTES]; sl_info_t info; float score;   /* block: its first slot, place: 0 to 11 in the pass */
          /* score: of the last sync slot, see WEAKEST */
} sl_rx_t;
void sl_rx_init(sl_rx_t *r,const sl_band_t *band,const sl_gate_t *gate);
/* Feed at most 512 pairs, then call sl_rx_step until it says SL_NOTHING. */
void sl_rx_push(sl_rx_t *r,const int16_t *iq,int pairs);
int sl_rx_step(sl_rx_t *r);
/* First sample of a slot of this call. */
static inline double sl_rx_when(const sl_rx_t *r,uint32_t slot) { return r->start+slot*SL_SPAN; }
