/* Board-private: what ls_lora.c (the dispatcher) shares with its two backends,
   ls_lora_sx126x.c and ls_lora_lr20xx.c. Nothing outside board/ includes this. */

#ifndef LS_LORA_PRIV_H
#define LS_LORA_PRIV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/spi_master.h"
#include "esp_err.h"

#include "ls_lora.h"
#include "ls_sx_slope.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One entry per public ls_lora_* call that depends on the part. A backend that
   does not implement a call still fills the slot, with a function that returns
   ESP_ERR_NOT_SUPPORTED (or the matching neutral value). Never NULL except
   `stop`, `fsk_retune`, `rx_retune`, `fsk_stream_read`, the modes_* slots, the ook_* slots and the cw_* slots. A backend must never send another family's opcodes. */
typedef struct {
    ls_lora_chip_t kind;
    const char *name;                       /* default name; see name_fn */
    uint32_t (*caps)(void);
    esp_err_t (*status)(uint8_t *out);
    esp_err_t (*read_reg)(uint16_t addr, uint8_t *buf, size_t len);
    esp_err_t (*configure)(const ls_lora_cfg_t *cfg);
    const ls_lora_cfg_t *(*cfg)(void);
    esp_err_t (*receive)(void);
    bool      (*is_receiving)(void);
    bool      (*is_transmitting)(void);
    esp_err_t (*send)(const uint8_t *data, size_t len);
    bool      (*send_done)(void);
    int       (*poll)(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db);
    int       (*activity)(float *rssi_dbm);
    esp_err_t (*rssi_inst)(float *dbm);
    uint32_t  (*airtime_ms)(int len);
    esp_err_t (*fsk_begin)(const ls_fsk_cfg_t *cfg);
    int       (*fsk_poll)(uint8_t *buf, size_t size, float *rssi_dbm);
    esp_err_t (*fsk_send)(const uint8_t *data, size_t len);
    /* NULL where the part has no OOK transmitter. */
    esp_err_t (*ook_send)(const uint8_t *chips, size_t len, uint32_t chip_bps);
    /* An unmodulated carrier until cw_end; NULL where there is none. The
       dispatcher has checked band and power (ls_lora_cw_allowed). */
    esp_err_t (*ook_edges)(uint32_t hz, int dbm, const int32_t *edges, size_t count);
    esp_err_t (*cw_begin)(uint32_t hz, int dbm);
    esp_err_t (*cw_end)(void);
    esp_err_t (*fsk_receive)(void);
    esp_err_t (*fsk_end)(void);
    bool      (*fsk_active)(void);
    /* NULL where the part cannot move a session in place: the dispatcher
       answers ESP_ERR_NOT_SUPPORTED. */
    esp_err_t (*fsk_retune)(uint32_t freq_hz);
    /* The same for LoRa receive (ls_lora_rx_retune); NULL where it cannot. */
    esp_err_t (*rx_retune)(uint32_t freq_hz);
    bool      (*rx_no_crc)(void);     /* ls_lora_rx_no_crc; RAM only, no bus */
    int       (*rx_peek)(void);
    esp_err_t (*rx_hop)(const ls_lora_cfg_t *cfg);
    /* NULL where the part has no stream sessions: the dispatcher answers -1. */
    int       (*fsk_stream_read)(uint8_t *buf, size_t size, bool *restarted);
    esp_err_t (*scan_begin)(uint32_t min_hz, uint32_t max_hz);
    int       (*scan_sweep)(float *dbm, int n);
    int       (*scan_pass)(float *dbm, int n, bool *row_done);
    esp_err_t (*scan_end)(void);
    bool      (*scanning)(void);
    void      (*scan_profile)(ls_lora_scan_prof_t *out);
    /* The Mode S frame source. NULL where the part has none: the dispatcher
       answers ESP_ERR_NOT_SUPPORTED. */
    esp_err_t (*modes_begin)(uint32_t freq_hz, int gain_step);
    int       (*modes_poll)(uint8_t *buf, size_t size, float *rssi_dbm);
    esp_err_t (*modes_set_gain)(int gain_step);
    esp_err_t (*modes_end)(void);
    bool      (*modes_active)(void);
    /* Live tuning of the session; NULL where the part has none. */
    esp_err_t (*modes_tuning)(ls_lora_modes_tuning_t *out);
    esp_err_t (*modes_set_boost)(int boost);
    esp_err_t (*modes_set_bw)(uint32_t hz, uint32_t *chosen_hz);
    esp_err_t (*modes_set_thresh)(int level_db, bool automatic);
    esp_err_t (*modes_read_thresh)(int *raw);
    /* The OOK session with the numbers left open; NULL where there is none. */
    esp_err_t (*ook_begin)(const ls_ook_cfg_t *cfg);
    int       (*ook_poll)(uint8_t *buf, size_t size, float *rssi_dbm);
    esp_err_t (*ook_end)(void);
    bool      (*ook_active)(void);
    void      (*diagnostics)(void);         /* after a successful start */
    void      (*stop)(void);                /* drop backend state; may be NULL */
    const char *(*name_fn)(void);           /* optional refinement of name */
} ls_lora_ops_t;

/* The SX126x LoRa bandwidth ladder, shared by the sweep plan (ls_lora.c) and
   the SX126x backend. */
typedef struct { uint32_t hz; uint8_t code; } ls_lora_bw_rung_t;
extern const ls_lora_bw_rung_t ls_lora_sx126x_bw_ladder[];
extern const int ls_lora_sx126x_bw_ladder_n;

/* ---- hardware the dispatcher owns (fitted boards only) ------------------- */

spi_device_handle_t ls_lora_hw_dev(void);

/* The one lock over the SPI device. Every transaction sequence takes it: a
   whole command, including both frames of an LR20xx read and the BUSY waits
   between them, since another task's frame between the halves is read as the
   answer. The dispatcher takes it in each public entry point that reaches the
   chip, and the backends take it again around the commands they issue, so a
   helper reached from anywhere is covered. It is recursive: the same task may
   hold it several times over. Task context only. Keep a hold to one command
   sequence; never across a wait that is not a single command's BUSY wait. */
void ls_lora_hw_lock(void);
/* Cold-path admission for experimental TX control; never block behind an
   existing capture or radio owner. Nested calls by the current owner succeed. */
bool ls_lora_hw_try_lock(void);
/* The same with a limit, for every way in from a screen, the console or a
   timer: false when the lock did not come free, and nothing is held then.
   lock_wait picks the limit: a holder that marked itself a session keeps the
   lock for minutes, any other for one command, at most a 10 s OOK envelope. */
#define LS_LORA_WAIT_SLICE_MS   50u
#define LS_LORA_WAIT_SESSION_MS 1500u
#define LS_LORA_WAIT_MS         12000u
#define LOCKED_BUSY_int (-1)
#define LOCKED_BUSY_esp_err_t ESP_ERR_TIMEOUT
bool ls_lora_hw_lock_for(uint32_t ms);
bool ls_lora_hw_lock_wait(void);
bool ls_lora_hw_lock_live(void);         /* lock_wait for the live I/Q sessions themselves */
void ls_lora_hw_session(bool on);
bool ls_lora_hw_session_active(void);
void ls_lora_hw_unlock(void);
/* Whether the calling task holds it. */
bool ls_lora_hw_locked_by_me(void);
/* spi_device_transmit on the socket's device, and the only way a backend
   reaches it. Called without the lock held it still serialises that one
   transaction, and counts the call: the host bench asserts the count stays
   zero, because a sequence that reaches here unguarded is one a second task
   can interleave with. */
esp_err_t ls_lora_hw_transmit(spi_transaction_t *t);
/* Modulo byte count of attempted wire transfers; caller holds radio lock. */
uint32_t ls_lora_hw_spi_bytes(void);
/* Capture-only selectable 16/26.67 MHz transfers (IDF >=5.5). Caller must hold the
   radio lock throughout and disable before unlocking. The next transfer
   after disabling restores the normal 2 MHz device clock. */
esp_err_t ls_lora_hw_capture_fast(bool enable);
/* If acquired, release with ls_lora_hw_capture_fast(false) under the same lock. */
bool ls_lora_hw_pram_begin(void);
/* Before one short command with a start time: the next transfers go from the
   CPU registers and never wait for a cache sync. End as for capture_fast. */
bool ls_lora_hw_launch_begin(void);
/* LR2021 only: the same, at 8 MHz, for commands that have to be quick. */
bool ls_lora_hw_load_begin(void);
bool ls_lora_hw_stream_begin(void);
void ls_lora_hw_stream_write(uint32_t first, uint32_t second, unsigned bytes);
bool ls_lora_hw_stream_busy(void);          /* BUSY, for that interrupt */
void ls_lora_hw_stream_end(void);
bool ls_lora_hw_capture_active(void);
uint32_t ls_lora_hw_capture_hz(void);
esp_err_t ls_lora_hw_capture_set_hz(uint32_t hz);
/* One of the I/Q bus clocks (26.67, 20, 16, 13.33, 10, 8 MHz), and the next
   one down from hz (0 at the bottom or for a clock not on the list). */
bool ls_lora_hw_capture_hz_valid(uint32_t hz);
/* Issue 34 diagnostics, RAM only: fast-mode frames by CPU registers or IDF
   polled transactions; weak pulls on the radio bus pins. */
void ls_lora_hw_set_fast_cpu(bool on);
bool ls_lora_hw_fast_cpu(void);
esp_err_t ls_lora_hw_set_bus_pulls(bool on);
bool ls_lora_hw_bus_pulls(void);
uint32_t ls_lora_hw_capture_hz_below(uint32_t hz);
/* Long FIFO frames by DMA (true) or CPU registers. DMA syncs the cache, and
   esp_cache_msync holds one global mutex for the whole sync: a big display
   framebuffer sync on another task stalled a top-priority capture read for
   about 2 ms. */
void ls_lora_hw_capture_set_dma(bool dma);
/* DMA asked for and its buffers held: what FIFO reads really use. */
bool ls_lora_hw_capture_dma_ready(void);
bool ls_lora_hw_capture_dma(void);
/* io must have 1024 bytes of padded internal storage; RX FIFO frames only. */
esp_err_t ls_lora_hw_capture_frame(uint8_t *io, size_t n);
/* Command lock must cover fill, transfer and reply copy. */
esp_err_t ls_lora_hw_transfer_bytes(const uint8_t *tx, uint8_t *rx, size_t n);
unsigned  ls_lora_hw_unguarded(void);
/* One word-aligned internal DMA buffer, reserved before probing and retained
   across stop/start. Holds 259 wire bytes plus alignment padding. NULL until
   allocation succeeds; access is protected by the command lock. */
uint8_t *ls_lora_hw_pkt(void);
/* BUSY low within `timeout_ms`, spinning briefly and then yielding. */
bool ls_lora_hw_wait_not_busy(int timeout_ms);
/* BUSY waits block on a falling-edge interrupt instead of polling, for the
   lock holder only; for sessions whose radio answers slowly but which have
   no microsecond deadline of their own (the chip down-converter). */
esp_err_t ls_lora_hw_busy_sleep(bool on);
/* The radio's interrupt line (port irq_gpio) as a wake-up: while on, each
   rising edge counts and gives the calling task a notification. */
esp_err_t ls_lora_hw_irq_wake(bool on);
uint32_t  ls_lora_hw_irq_edges(void);
int  ls_lora_hw_busy_level(void);
#if LS_BOARD_DEVIATION
bool ls_lora_hw_slope_shared(void);
esp_err_t sx_deviation_begin(uint32_t hz, int dbm);
esp_err_t sx_freq_begin(uint32_t hz, int dbm);              /* ls_freq_tx.h; cleans up after itself when it fails */
esp_err_t sx_freq_send(const int16_t *values, size_t n, int64_t end_us);
esp_err_t sx_deviation_feed(const uint8_t *data, size_t len, int64_t end_us);
esp_err_t sx_deviation_finish(int64_t end_us);
esp_err_t sx_deviation_status(bool *done);
esp_err_t sx_deviation_end(void);
esp_err_t lr_deviation_begin(uint32_t hz, int dbm);
esp_err_t lr_deviation_feed(const uint8_t *data, size_t len, int64_t end_us);
esp_err_t lr_deviation_finish(int64_t end_us);
esp_err_t lr_deviation_end(void);
/* One hopping packet: ls_hop_radio.h. */
esp_err_t sx_hop_open(uint32_t hz, int dbm);
esp_err_t sx_hop_load(uint32_t hz, const uint8_t *bits);
esp_err_t lr_hop_open(uint32_t hz, int dbm);
esp_err_t lr_hop_load(uint32_t hz, const uint8_t *bits);
#endif
/* A pulse on the part's NRESET and the wait for it to come back up, for a
   backend whose part has stopped taking commands. The part then holds none of
   what it was told; the backend reprograms it. Takes the lock itself. */
esp_err_t ls_lora_hw_reset(void);
esp_err_t ls_lora_hw_reset_long(unsigned low_ms, unsigned settle_ms);
void ls_lora_hw_bus_snapshot(char *out, size_t n);

/* ---- SX126x backend ------------------------------------------------------ */

extern const ls_lora_ops_t ls_lora_sx126x_ops;
/* SetStandby then GetStatus. The status byte is not judged here. */
esp_err_t ls_lora_sx126x_probe(uint8_t *status);

/* ---- LR20xx backend ------------------------------------------------------ */

extern const ls_lora_ops_t ls_lora_lr20xx_ops;

#ifdef __cplusplus
}
#endif

#endif /* LS_LORA_PRIV_H */
