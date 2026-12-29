/* StarLight private ABI. Clear conventional P25 Phase 1 and DMR. The codec
 * has no access to the radio. The ordinary PTT lease owns transmission. */
#pragma once
#include <stdint.h>
enum { LAP_P25_RX=1, LAP_P25_TX, LAP_P25_PUSH, LAP_P25_PULL,
       LAP_P25_FINISH, LAP_P25_STATS, LAP_P25_STOP, LAP_P25_SX_FILTER,
       LAP_DMR_BENCH_ASK, LAP_DMR_BENCH_SEND,
       LAP_DMR_PTT_BEGIN, LAP_DMR_PTT_HOLD, LAP_DMR_PTT_FINISH, LAP_DMR_TTS_TAP };
/* TAP accepts a single clip in the foreground touch callback. On return
 * 1, close RX and poll SEND with dialog = -1 and identical settings. */
/* Private T-Display development test. ASK returns a confirmation handle.
 * SEND polls that handle with the identical request, returning 0 while
 * pending, a TX handle once, or a negative error. Local simplex origin
 * only. Clip must be freshly prepared onboard and at most ten seconds. */
typedef struct {
    uint32_t hz,source,destination;
    int32_t radio,clip,dbm,cc,individual,delay_us,dialog;
} lap_dmr_bench_t;
static inline int lap_dmr_config_valid(const lap_dmr_bench_t *b) {
    return b && b->radio>=0 && b->hz>=150003600 && b->hz<=959996400 &&
           b->source && b->source<=0xffffff && b->destination && b->destination<=0xffffff &&
           b->dbm>=-9 && b->dbm<=22 && b->cc>=0 && b->cc<=15 &&
           (b->individual==0 || b->individual==1) && b->delay_us>=0 && b->delay_us<=800;
}
static inline int lap_dmr_bench_valid(const lap_dmr_bench_t *b) {
    return lap_dmr_config_valid(b) && b->clip>0;
}
/* BEGIN requires a held touch and a voice mic handle. The firmware drains
 * that mic until FINISH. HOLD refreshes the physical hold each draw.
 * BEGIN returns a TX handle. Set tx for HOLD/FINISH, which return 1 on
 * success. After FINISH close mic and poll lap_tx_status until done.
 * lap_tx_cancel is immediate. The worker owns no card pointers. */
typedef struct {
    lap_dmr_bench_t config;
    int32_t mic,gain,tx;
} lap_dmr_ptt_t;
static inline int lap_dmr_ptt_valid(const lap_dmr_ptt_t *p) {
    return p && lap_dmr_config_valid(&p->config) && !p->config.clip && !p->config.dialog &&
           p->mic>0 && p->gain>=0 && p->gain<=400;
}
/* The active SX receiver owner can select a digital slope bandwidth and
 * offset in Hz. Zero bandwidth restores the analog acquisition path. */
typedef struct { int32_t rx,bw,offset; } lap_p25_sx_filter_t;
typedef struct { uint16_t nac,tg; uint32_t unit; } lap_p25_config_t;
/* RX only. Unit IDs occupy 24 bits. This flag never goes on air. */
#define LAP_P25_RX_FIXED_CLOCK (1u<<24)
/* Set in unit for DMR receive. The low 24 bits are the destination (0 for
 * any). The nac field holds color code in bits 0–3, with bit 4 selecting
 * slot 2, bit 5 accepting any color code, and bit 6 accepting either slot. */
#define LAP_DMR_RX (1u<<25)
#define LAP_DMR_SLOT_2   (1u<<4)
#define LAP_DMR_ANY_CC   (1u<<5)
#define LAP_DMR_ANY_SLOT (1u<<6)
/* DMR stats use sync for syncs, nid for voice headers, ldu for voice bursts,
 * clear for clear bursts and frames for 20 ms of PCM each. unit is the
 * source, hdu is the destination, nac is the color code and duid is the slot
 * (1 or 2). alg has this marker with a nonzero low field for unsupported voice. */
#define LAP_DMR_STATS_MARKER 0x80u
typedef struct {
    uint32_t sync,nid,hdu,ldu,clear,frames,fixed,muted,errors,unit;
    uint16_t nac,tg;
    int16_t offset;
    uint8_t duid,alg;
} lap_p25_stats_t;
/* RX/TX: config bytes. PUSH/PULL: up to 256 int16 samples. TX in
 * 16 kHz PCM, out 16 kHz deviation (+-2500 Hz at full scale). RX in
 * signed Hz at 15625, out 16 kHz PCM. STATS: struct bytes. */
#define LAP_P25_DRAINED (-7150)
int lap_p25(int op,void *buf,int count);
