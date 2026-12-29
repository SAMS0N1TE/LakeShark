/* SPDX-License-Identifier: GPL-3.0-or-later
   The Wi-Fi coprocessor as a receiver: LS_RADIO_ENDPOINT_COPROCESSOR in the
   radio registry, for looks (LS_RADIO_RX_IQ_LOOKS), see c6_sdr_wire.h.

   While it runs it has the coprocessor's radio for itself. Bluetooth
   listening (Remote ID, SWEEP, WARDRIVE) pauses and the Wi-Fi station waits.
   The coprocessor gives its radio back by itself when this side goes quiet.

   Gain: the coprocessor has table steps without a dB scale. gain_tenths_db
   in the shared calls is ten times the step here, and look->gain_step says
   what ran. Do not print it as dB. */
#ifndef LS_C6_SDR_H
#define LS_C6_SDR_H
#include "c6_sdr_wire.h"
#include "radio_endpoint.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LS_C6_SDR_FREE = 0,
    LS_C6_SDR_ASK,      /* somebody listens in the background: a person has to say yes */
    LS_C6_SDR_NO,       /* hotspot, transfer, update, connected keyboard: not now */
} ls_c6_sdr_claim_t;

/* The board around the driver. main/ls_hosted_sdr.c on a board, a made-up
   coprocessor in bench/tests/c6_sdr_sim.h. */
typedef struct {
    void *ctx;
    bool (*send)(void *, const void *msg, size_t bytes);
    /* Two sleepers, 0 the reader and 1 a control call: sleep until its wake,
       or ms. A wake before the wait must not be lost. */
    void (*wait)(void *, int who, uint32_t ms);
    void (*wake)(void *, int who);
    uint64_t (*now_us)(void *);
    /* who: at most 31 characters, for "in use by ..." */
    ls_c6_sdr_claim_t (*claim)(void *, char who[32]);
    bool (*pause)(void *);               /* Bluetooth listening, Wi-Fi reconnects */
    void (*resume)(void *);
} ls_c6_sdr_board_t;

typedef struct {
    bool answers, registered, running, trial;
    bool older, newer;                   /* the coprocessor image, when the versions do not fit */
    uint32_t boot, looks, lost, skipped, bad_pieces, restarts;
    uint32_t pieces, reads, transfer_us;
    uint64_t paused_us;                  /* since when the listeners pause; 0: they do not */
    char image[24], why[48];             /* why: the last refusal or end, plain words */
} ls_c6_sdr_status_t;

void ls_c6_sdr_init(const ls_c6_sdr_board_t *board);
/* Every message with number LS_C6SDR_TO_P4. Any task. */
void ls_c6_sdr_rx(const void *data, size_t len);
/* Service task, every second or slower: asks who is there, brings the
   endpoint in and takes it out. Never starts a run. */
void ls_c6_sdr_tick(void);
/* A person said yes to pausing whoever listens in the background. Good for
   one start within 30 s. Only ever call it from a key or a tap. */
void ls_c6_sdr_consent(void);
/* Worker with the registry lease. Never retry TX after a lost answer. */
ls_radio_err_t ls_c6_sdr_send(const ls_c6sdr_wave_t *p, ls_c6sdr_report_t *r,
    int16_t *iq, ls_radio_look_t *look, const uint32_t *cancel, uint32_t token);
void ls_c6_sdr_interrupt(void);
/* True while a run keeps the Bluetooth listeners from hearing anything. */
bool ls_c6_sdr_pausing(void);
void ls_c6_sdr_status(ls_c6_sdr_status_t *out);
/* Worker task, no run active. LS_RADIO_OK or why not. */
ls_radio_err_t ls_c6_sdr_memory(ls_c6sdr_memory_t *out);
ls_radio_err_t ls_c6_sdr_stats(ls_c6sdr_stats_t *out);
/* For the console while it owns a configured, stopped C6 endpoint. */
ls_radio_err_t ls_c6_sdr_limit(unsigned pairs, unsigned looks);
ls_radio_err_t ls_c6_sdr_confirm(void);

#ifdef __cplusplus
}
#endif
#endif
