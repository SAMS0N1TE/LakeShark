/* Talk's private ABI. Clear conventional P25 Phase 1 and DMR. The codec
 * has no access to the radio. The ordinary PTT lease owns transmission. */
#pragma once
#include <stdint.h>
enum { LAP_P25_RX=1, LAP_P25_TX, LAP_P25_PUSH, LAP_P25_PULL,
       LAP_P25_FINISH, LAP_P25_STATS, LAP_P25_STOP, LAP_P25_UNUSED_8,
       LAP_DMR_BENCH_ASK, LAP_DMR_BENCH_SEND,
       LAP_DMR_PTT_BEGIN, LAP_DMR_PTT_HOLD, LAP_DMR_PTT_FINISH, LAP_DMR_TTS_TAP,
       LAP_LINK_OPEN, LAP_LINK_SEND, LAP_LINK_READ, LAP_LINK_STATUS, LAP_LINK_CLOSE,
       LAP_WATCH_OPEN, LAP_WATCH_SET, LAP_WATCH_LINE, LAP_WATCH_READ, LAP_WATCH_CLOSE,
       LAP_LONG_OPEN, LAP_LONG_STATUS, LAP_LONG_TALK, LAP_LONG_PULL, LAP_LONG_CLOSE,
       LAP_LONG_PLACE };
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
/* Codec only, in the unit field of a config: no radio framing.
 * TX: PUSH 16 kHz PCM, PULL six int16 for every 20 ms (eleven bytes of clear
 * IMBE and one of padding). RX: PUSH those six, PULL 16 kHz PCM. A frame of
 * six LAP_CODEC_LOST words fades the last good one. */
#define LAP_CODEC_IMBE (1u<<26)
#define LAP_CODEC_LOST (-1)
/* A two-way packet session for voice on the LoRa socket. OPEN takes the radio
 * and listens (returns a handle). SEND queues one frame, up to eight deep, and
 * needs a held touch or the tap armed with lap_nfm_arm(LAP_NFM_TAP). READ
 * returns bytes, 0 for none. STATUS and CLOSE take the same struct. The app
 * owns framing, whitening and checksums: GFSK and FLRC frames are raw. */
/* A second receiver on a USB SDR, beside the onboard radio and running through
 * the app's own transmissions. It hears LAP_WATCH_SPAN around center at once:
 * LINE is the spectrum, READ the I/Q of one channel at 31250 S/s, tapped at
 * tap_hz (0 = none). The channel runs LAP_WATCH_DELAY_MS behind the spectrum,
 * so a tap moved to a channel that just opened still has the first word.
 * OPEN returns a handle and starts in the background. LINE and READ return 0
 * while there is nothing new and a negative LAP_RX_E* once the radio is gone. */
#define LAP_WATCH_SPAN 1000000u
#define LAP_WATCH_BINS 512
#define LAP_WATCH_DELAY_MS 164
typedef struct {
    int32_t h,gain;                             /* tenths of dB or LAP_GAIN_AUTO */
    uint32_t center,tap_hz;
} lap_watch_config_t;
typedef struct {
    int32_t h;
    uint32_t center,seq;
    int8_t db[LAP_WATCH_BINS];                  /* dBFS, lowest frequency first */
} lap_watch_line_t;
typedef struct {
    int32_t h,pairs;                            /* READ returns pairs */
    uint32_t tap_hz;                            /* what these samples are tuned to */
    int16_t iq[2*480];
} lap_watch_iq_t;
enum { LAP_LINK_LORA, LAP_LINK_GFSK, LAP_LINK_FLRC };
typedef struct {
    uint32_t hz,bitrate,deviation,bandwidth;    /* LoRa uses bandwidth only */
    int32_t radio,dbm;
    uint8_t kind,sf,cr,flrc,flrc_cr,bytes,pad[2]; /* bytes: GFSK, FLRC frame length */
} lap_link_config_t;
typedef struct {
    int32_t h;
    int16_t bytes,rssi,snr,last;                /* rssi dBm, snr dB or 127; last ends a tapped send */
    uint8_t data[256];
} lap_link_frame_t;
typedef struct {
    int32_t h,state;                            /* LAP_IO_*; negative: why it stopped */
    uint32_t sent,received,dropped;
    uint8_t queued,sending,pad[2];
} lap_link_status_t;
/* StarLight (LS-SL), long range voice: 700 bit/s speech on a hopping MSK carrier, 49 channels
 * from base up, spacing apart. The firmware owns the radio, modem and codec
 * from OPEN (which returns a handle and starts to listen) to CLOSE. TALK takes
 * up to 256 samples of 16 kHz speech and returns how many it took, 0 for wait;
 * the first needs a held touch or the tap armed with lap_nfm_arm(LAP_NFM_TAP).
 * TALK with count 0 ends the transmission: what was said still goes out. PULL
 * gives received speech at 16 kHz. STATUS takes the struct. Every
 * transmission names its sender. PLACE sets the location the next ones carry
 * as well; without it, or with on 0, they carry none. */
typedef struct {
    uint32_t base,spacing,id;                   /* id: 24 bits */
    int32_t radio,dbm;
    uint8_t home,sealed,pad[2];                 /* home: the channel calls start on; sealed: only calls under key */
    uint16_t group,pad2;                        /* others' groups stay silent */
    uint8_t key[32];                            /* AES-256, see lap_seal.h */
} lap_long_config_t;
/* How a received call was protected. */
enum { LAP_LONG_CLEAR, LAP_LONG_SEALED, LAP_LONG_JOINING, LAP_LONG_FOREIGN };
typedef struct { int32_t on,lat_e6,lon_e6; } lap_long_place_t;
typedef struct {
    int32_t state,lat_e6,lon_e6;                /* LAP_IO_*; negative: why it stopped */
    uint32_t id,blocks,lost,filled;             /* of this call; id 0 until it is known */
    uint32_t sent,late;                         /* slots of 59 ms sent, and too late to send */
    int16_t snr,offset,late_us;                 /* over the noise in 1 Hz, dB; Hz; the latest start of a slot */
    uint8_t receiving,sending,located,load;     /* load: voice worker, percent of a core */
    char marks[32];                             /* one a block, a ring: = heard, . lost */
    uint32_t hops;                              /* of the latest call or transmission, 59 ms apart */
    uint8_t out,run,seal,pad;                   /* out: it was ours; run: another one, another number; seal:
                                                   LAP_LONG_SEALED plays, JOINING waits for the call's own number
                                                   (3.5 s at most), FOREIGN is clean but another key or group */
    uint8_t trail[32];                          /* a ring, hop n at n%32: channel | how clean it was, 0 (lost, or
                                                   sent too late) to 3, times 64 */
} lap_long_status_t;
int lap_p25(int op,void *buf,int count);
