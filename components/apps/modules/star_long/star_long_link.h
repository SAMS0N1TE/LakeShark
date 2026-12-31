/* SPDX-License-Identifier: GPL-3.0-only
 * What the radio task and the voice worker of a long range session share. */
#pragma once
#include "../../../../app-sdk/include/lap_p25.h"
#include "star_long.h"
#include "star_long_voice.h"
#include <stdatomic.h>
enum { SLK_IQ=16384, SLK_MIC=16384, SLK_OUT=32768, SLK_HOPS=16, SLK_LEAD=3200 };
typedef struct { uint8_t bits[SL_HOP_BYTES],channel; uint32_t slot; } slk_hop_t;
typedef struct {
    lap_long_config_t c; lap_long_place_t place;
    uint8_t draw[24];                                    /* random, new for every transmission */
    sl_band_t band;
    uint32_t tx_hz[SL_CHANNELS]; float trim[SL_CHANNELS];
    atomic_int state; int error;
    atomic_bool quit;                                    /* the radio task has let go of everything */
    /* receive: 31250 pairs a second in, 16 kHz speech out */
    int16_t iq[2*SLK_IQ]; atomic_uint iq_w,iq_r;
    int16_t out[SLK_OUT]; atomic_uint out_w,out_r;
    /* Where slot 0 began, in pairs. The one in use is plan[plan_seq&1]; a new
       one goes into the other, so a reader that outranks the writer never
       waits for it. */
    atomic_uint plan_seq; struct { bool on; double at; } plan[2];
    /* send: 16 kHz speech in, slots out */
    int16_t mic[SLK_MIC]; atomic_uint mic_w,mic_r;
    slk_hop_t hop[SLK_HOPS]; atomic_uint hop_w,hop_r;
    atomic_uint talk;                                    /* number of this transmission, 0 none */
    atomic_uint asked;                                   /* the last one the worker was given */
    atomic_int worker;                                   /* 1 ready, -1 no memory */
    atomic_bool finish,hop_end,encoding,cut;             /* cut: ended by us, until the app says so too */
    atomic_uint sent,late; atomic_int late_us;
    atomic_uint pushed_ms;
    /* what the app shows */
    atomic_uint stat_seq; lap_long_status_t stat;
    /* The latest hops, for the app's picture. The worker writes them while it
       receives, the radio task while it sends. */
    atomic_uint hops; atomic_uchar trail[32],run; atomic_bool outward;
} slk_t;
/* The channel for this pair of the stream: the call's own, or home. */
int slk_channel(slk_t *s,uint64_t pair);
/* clean: 0 lost, 1 weak, 2 fair, 3 clean. */
static inline void slk_trail(slk_t *s,int channel,int clean) {
    const unsigned at=atomic_load(&s->hops);
    atomic_store(&s->trail[at%32],(unsigned char)(channel|clean<<6));atomic_store(&s->hops,at+1);
}
static inline void slk_trail_start(slk_t *s,bool outward) {
    atomic_store(&s->hops,0);atomic_store(&s->outward,outward);atomic_fetch_add(&s->run,1);
}
/* The voice worker's two jobs. Both return when there is nothing to do; idle()
   is called whenever the first has to wait. */
bool slk_worker_open(slk_t *s);
void slk_worker_close(void);
void slk_receive_reset(slk_t *s);
bool slk_receive(slk_t *s);                              /* false: no samples */
void slk_send(slk_t *s,unsigned talk,void (*idle)(void));
