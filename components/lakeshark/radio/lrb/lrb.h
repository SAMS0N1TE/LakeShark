/* Radio B: a second LR2021 on its own SPI3 bus (CONFIG_LS_LRB).

   The main LoRa driver (board/ls_lora*.c) keeps SPI2 and the `pin set lora.*`
   pins; radio B runs on the vendored lr2021_iq driver with the Kconfig pins
   (CONFIG_LS_LRB_*). lrb_init() opens it at boot and refuses, with one log
   line, when its pins overlap the lora.* pins or a pin the board drives.

   Locking: lrb_lock() holds the radio for a run of commands; the HAL calls
   (hal->write, hal->read, ...) and the lrb_raw_* helpers expect it held. The
   library's own configure and open take the same recursive lock. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lr2021_iq.h"
#include "lr2021_iq_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LRB_IRQ_RX_DONE (1u << 18)
#define LRB_IRQ_TX_DONE (1u << 19)
#define LRB_IRQ_TIMEOUT (1u << 21)

/* Opens radio B. Call once, after ls_pins_load(). Returns 0 or an
   LR2021_IQ_* error; the reason is kept for lrb_status(). */
int  lrb_init(void);
bool lrb_ready(void);
/* "ready", "off: pins overlap lora.cs (GPIO47)", "open failed -3", ... */
const char *lrb_status(void);

void lrb_lock(void);
bool lrb_try_lock(void);
void lrb_unlock(void);
const lr2021_iq_hal *lrb_hal(void);
lr2021_iq_dev *lrb_dev(void);
/* Library receive configuration (takes the lock itself). */
int  lrb_configure(const lr2021_iq_rx *rx);

/* Raw frames that only wait for BUSY. The library's status check refuses
   replies taken in RX/TX or with an IRQ pending, which is the normal state of
   a packet session, so packet loops use these. Lock held. */
int lrb_raw_cmd(uint16_t op, const uint8_t *args, size_t n);          /* n <= 16 */
int lrb_raw_cmd_blind(uint16_t op, const uint8_t *args, size_t n);    /* no BUSY wait */
int lrb_raw_frame_blind(uint8_t *frame, size_t n);                    /* whole frame, any length, no BUSY wait */
int lrb_raw_read(uint16_t op, uint8_t *out, size_t m);                /* m <= 16 */
/* A read with argument bytes; *cyc (if given) gets the CPU cycle count just
   before the request frame (GetTimestampValue counts to its NSS edge). */
int lrb_raw_read_args(uint16_t op, const uint8_t *args, size_t n, uint8_t *out, size_t m, uint32_t *cyc);   /* m <= 80 */
int lrb_raw_fifo_read(uint8_t *data, size_t n);                       /* 1..1020 */
int lrb_raw_fifo_write(const uint8_t *data, size_t n);                /* 1..1020 */
/* GetIrqStatus as one word (raw read of 0x0117). */
int lrb_raw_irq(uint32_t *irq);
/* Register access by raw frames (lrb_irqpad.c): ReadRegMem32 and a full-mask
   WriteRegMemMask32. Lock held. */
int lrb_reg_read(uint32_t addr, uint32_t *v, unsigned n);
int lrb_reg_write(uint32_t addr, uint32_t v);

/* ---- interrupt line (lrb_irq.c, CONFIG_LS_LRB_IRQ; -1 = none) ------------- */

int      lrb_irq_init(void);             /* boot, after lrb_init(): pin, ISR, default routing */
int      lrb_irq_route(uint32_t mask);   /* lock held; 0 = DIO function none */
int      lrb_irq_route_default(void);    /* lock held; after a reset or a session's own mask */
int      lrb_irq_gpio(void);
int      lrb_irq_level(void);            /* -1 without a line */
uint32_t lrb_irq_edges(void);            /* rising edges since boot */
int64_t  lrb_irq_last_us(void);          /* esp_timer time of the last one, -1 never */
bool     lrb_irq_routed(void);           /* false after a radio B reset until routed again */
void     lrb_irq_note_reset(void);
/* The task to notify (xTaskNotifyGive) on each rising edge; NULL stops it. */
struct tskTaskControlBlock;
void     lrb_irq_notify(struct tskTaskControlBlock *task);

/* A Patch RAM program that writes its own TX FIFO clocks its SPI slave
   through its NSS/SCK/MOSI pads (Beal, pram-lora-tx.md). release lets go of
   those three P4 pins (inputs, no pulls); every frame fails until take puts
   SPI3 back on them. Lock held. */
int  lrb_pins_release(void);
int  lrb_pins_take(void);
bool lrb_pins_released(void);

/* ---- a program on B's own CPU (lrb_fmc.c, image FMC2) --------------------
   B plays int16 synthesizer-word offsets from a ring it fills from host
   frames while it runs, and pulses its interrupt line (FMC2 bell, bit 31)
   every `every` samples played. Lock held for all of it; stream_done resets
   B, gives back its receive setup and releases the lock. */
typedef struct { uint32_t played, frames, bad, maxk, underruns, pulses, bytes, late, late_max; bool no_tick; } lrb_fmc_stats_t;
#define LRB_FMC_TICK 0xF22024u   /* B's free-running 32 MHz count (on with the timestamp block) */
/* B reset, image in. tick_addr != 0: samples paced by that hardware count,
   tick_per counts apart, instead of the counted delay `cyc`; guard != 0:
   interrupts off for the last `guard` counts before each write. */
int  lrb_fmc_stream_load(unsigned every, uint32_t tick_addr, uint32_t tick_per, uint32_t guard);
int  lrb_fmc_stream_play(uint32_t cyc);                                /* bell routed, IRQ cleared, runs */
int  lrb_fmc_stream_frame(const int16_t *v, unsigned k, uint8_t seq);  /* k <= 124, a multiple of 4; no BUSY wait */
int  lrb_fmc_stream_end(uint8_t seq, lrb_fmc_stats_t *st);             /* end frame, BUSY low, stats */
void lrb_fmc_stream_done(const lr2021_iq_rx *saved);

/* FM transmit engine (lrb_fmtx.c): true = B's own CPU plays every FM
   transmission (APRS, P25, gateway) on its 32 MHz count (the default);
   false = the P4's timer interrupt. RAM only, `lrb fmtx engine`. */
bool lrb_fmtx_engine_cpu(void);
void lrb_fmtx_set_engine_cpu(bool on);
/* The FMC3 path takes the heat model's drift off the carrier (on by
   default); a caller with its own fix turns it off for its run. */
void lrb_fmtx_set_heatfix(bool on);

/* ---- a radio's crystal warms while it sends (lrb_heat.c) -----------------
   One model a radio (0 = A, 1 = B), shared by every transmitter on it. Call
   lrb_heat_key() at each key-up and when the radio goes back to receive;
   lrb_heat_hz() is how far the carrier has climbed at hz, now (0 when the
   model is off). Each heat state cools with its heating time constant
   (B, 12-04 HackRF), unless lrb_heat_set_cool() says otherwise. */
#define LRB_HEAT_N 3
typedef struct {
    bool on, keyed;
    float a_hz[LRB_HEAT_N];       /* amplitudes at the hz asked (0: state unused) */
    float tau[LRB_HEAT_N];        /* heating time constants, s */
    float c[LRB_HEAT_N];          /* cooling time constants, s */
    float x[LRB_HEAT_N];          /* heat now, 0 cold .. 1 settled */
    float idle_s;                 /* since it last sent, -1 keyed or never */
    float hz;                     /* drift now (keyed) or at a key-up now */
} lrb_heat_info_t;
void  lrb_heat_key(int radio, bool keyed);
float lrb_heat_hz(int radio, uint32_t hz);
/* n (1..3) states, Hz at hz; the rest are cleared; cooling = heating */
void  lrb_heat_fit(int radio, uint32_t hz, int n, const float *a_hz, const float *tau);
void  lrb_heat_get(int radio, uint32_t hz, lrb_heat_info_t *out);
void  lrb_heat_set_cool(int radio, int state, float c);
int   lrb_heat_command(int argc, char **argv);
/* The tune that puts an LR2021 transmit on the 122.07 Hz grid line nearest
   hz; *line_hz (may be NULL) gets that line. */
uint32_t lrb_tx_grid(uint32_t hz, double *line_hz);

/* ---- UAT on radio B (lrb_uat.c) ------------------------------------------ */

#define LRB_UAT_HZ        978000000u
#define LRB_UAT_DOWN_LEN  48u
#define LRB_UAT_UP_LEN    552u

/* GFSK packet setup for UAT (1.041667 Mbit/s, 312.5 kHz deviation, 36-bit
   sync, fixed length) and continuous receive. Lock held, frequency set. */
int lrb_uat_rx_begin(bool uplink);
/* One receive step: drains the FIFO into buf/have and, on RX_DONE, returns
   1 with the frame length in *have (and the packet RSSI), then rearms the
   receiver. 0 when no frame finished, negative on an error. Lock held. */
int lrb_uat_rx_step(bool uplink, uint8_t *buf, size_t cap, size_t *have, float *rssi);

typedef struct {
    uint16_t len;          /* 48 downlink, 552 uplink */
    bool     uplink;
    int16_t  rssi_tenths;
    int64_t  t_us;
    uint8_t  data[LRB_UAT_UP_LEN];
} lrb_uat_frame_t;

typedef struct {
    uint32_t down, up, dropped, errors, restarts;
    bool     running;
} lrb_uat_stats_t;

/* The background receiver for AIR: downlink continuously, or alternating
   with uplink about every 2 s when `alternate`. Frames go into a small queue
   that lrb_uat_pop() drains from the consumer's own thread. */
bool lrb_uat_start(bool alternate);
void lrb_uat_stop(void);
bool lrb_uat_running(void);
bool lrb_uat_pop(lrb_uat_frame_t *out);
void lrb_uat_stats(lrb_uat_stats_t *out);
/* The `alternate` AIR asks for (console `lrb air up|down`). RAM only. */
bool lrb_uat_air_alternate(void);
void lrb_uat_set_air_alternate(bool on);

/* Console: `lrb ...` and `radios`. */
void lrb_console_register(void);

#ifdef __cplusplus
}
#endif
