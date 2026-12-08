#ifndef LS_MIXRF_H
#define LS_MIXRF_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "subghz_file.h"
#ifdef __cplusplus
extern "C" {
#endif
/* FIND slots claim separately so stopping one cannot release the other. */
typedef enum {
    LS_MIXRF_OWNER_NONE, LS_MIXRF_OWNER_MONITOR, LS_MIXRF_OWNER_REC,
    LS_MIXRF_OWNER_FIND, LS_MIXRF_OWNER_FIND_2, LS_MIXRF_OWNER_APP
} ls_mixrf_owner_t;
static inline const char *ls_mixrf_owner_name(ls_mixrf_owner_t owner)
{
    return owner==LS_MIXRF_OWNER_APP?"SDK app":owner==LS_MIXRF_OWNER_MONITOR?"MIX-RF MONITOR":
        owner==LS_MIXRF_OWNER_REC?"REC/SUB-GHZ WATCH":
        (owner==LS_MIXRF_OWNER_FIND || owner==LS_MIXRF_OWNER_FIND_2)?"COMPASS FIND":"none";
}
#define LS_MIXRF_CHANNELS 84
#define LS_MIXRF_CARD_HISTORY 32
/* Arrivals require an observed absent -> present transition. The first
   sample establishes a baseline; starting a detector is not an arrival. */
typedef struct { bool known, present; } ls_mixrf_field_edge_t;
static inline bool ls_mixrf_field_arrival(ls_mixrf_field_edge_t *edge, bool present)
{
    bool arrival=edge->known && !edge->present && present;
    edge->known=true;edge->present=present;
    return arrival;
}
typedef struct {
    bool ready,busy,keyboard,power,cc,nrf,nfc,receiving;
    bool transmitting; /* Replay owns the CC1101 until the worker completes. */
    uint8_t cc_version,nfc_identity,nrf_address_width;
    uint32_t frequency,samples;
    bool capturing,capture_requested;
    ls_mixrf_owner_t cc_owner,scan_owner;
    uint32_t raw_captures, raw_overflows;
    float rssi;
    bool scanning;
    bool scan_requested,receive_requested,nfc_requested,nfc_watching,nfc_field;
    uint8_t channel,occupancy[LS_MIXRF_CHANNELS];
    uint32_t sweeps,energy_hits;
    uint32_t nfc_samples,nfc_events;
    bool card_requested,card_scanning,card_present;
    uint16_t card_atqa;
    uint32_t card_polls,card_hits,card_tx,card_errors;
    /* Bounded probe history: raw AM RSSI, outcome 0 idle / 1 noise / 2 reply / 3 confirmed. */
    uint8_t card_level[LS_MIXRF_CARD_HISTORY],card_result[LS_MIXRF_CARD_HISTORY];
    uint8_t card_head,card_count;
    char status[80];
} ls_mixrf_status_t;
bool ls_mixrf_start(void);
/* Keyboard fitted: the T-MixRF powered and deselected, off the LoRa bus (issue 34). */
void ls_mixrf_park(void);
void ls_mixrf_snapshot(ls_mixrf_status_t *out);
bool ls_mixrf_receive_owned(ls_mixrf_owner_t owner,bool on,uint32_t frequency);
bool ls_mixrf_scan_owned(ls_mixrf_owner_t owner,bool on);
bool ls_mixrf_receive(bool on,uint32_t frequency);
bool ls_mixrf_capture(bool on,uint32_t frequency);
/* Blocking, bounded one-shot on the mixrf worker; caller retains pulses.
   Refuses competing receive/probe work. Nominal power: -10, 0, 5, 10 dBm. */
void ls_mixrf_replay_cancel_request(void);
bool ls_mixrf_replay(uint32_t frequency, const int32_t *pulses, size_t count, int dbm);
/* Same timing and ownership contract; continuous 2-FSK, PA entry zero. */
bool ls_mixrf_replay_fsk(uint32_t frequency, const int32_t *pulses, size_t count,
                         int dbm, const subghz_cc_fsk_t *mod);
bool ls_mixrf_scan(bool on);
bool ls_mixrf_nfc_watch(bool on);
bool ls_mixrf_card_scan(bool on);
void ls_mixrf_diagnostics(void);
#ifdef __cplusplus
}
#endif
#endif
