#ifndef LS_MIXRF_H
#define LS_MIXRF_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "subghz_file.h"
#ifdef __cplusplus
extern "C" {
#endif
/* FIND slots claim separately so stopping one cannot release the other, and
   so do an SDK app's edge capture (APP) and its lap_mixrf_* radios (APP_2). */
typedef enum {
    LS_MIXRF_OWNER_NONE, LS_MIXRF_OWNER_MONITOR, LS_MIXRF_OWNER_REC,
    LS_MIXRF_OWNER_FIND, LS_MIXRF_OWNER_FIND_2, LS_MIXRF_OWNER_APP, LS_MIXRF_OWNER_APP_2
} ls_mixrf_owner_t;
static inline const char *ls_mixrf_owner_name(ls_mixrf_owner_t owner)
{
    return owner>=LS_MIXRF_OWNER_APP?"SDK app":owner==LS_MIXRF_OWNER_MONITOR?"MIX-RF MONITOR":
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
    ls_mixrf_owner_t cc_owner,scan_owner,nfc_owner;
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
    bool sweeping,packets,tag_busy;
    bool nfc_suite; /* The card workbench or an app's tag reader has the NFC chip. */
    char status[80];
} ls_mixrf_status_t;
/* Task context, nonblocking requests. One mode per chip, three chips may
   run together. Accepted does not mean completed. Poll status for failures.
   26 MHz nominal settings: 102/203/406/650 kHz and 1200/3800/9600/38400 bps. */
typedef struct { bool fsk; uint16_t bw_khz; uint32_t bps; } ls_mixrf_profile_t;
bool ls_mixrf_listen(uint32_t hz, bool pulses, ls_mixrf_profile_t profile);
bool ls_mixrf_sweep(uint32_t first_hz, uint32_t step_hz, uint8_t bins, ls_mixrf_profile_t profile);
bool ls_mixrf_packets(uint8_t channel, uint32_t address, uint8_t width, bool crc);
bool ls_mixrf_nfc_auto(bool on);
/* The same three for a named owner, saying why when refused. bins 0 listens,
   width 0 surveys the band, cards false only watches for a reader's field.
   release drops only what that owner holds. The calls above are these for
   MONITOR; nothing here takes a radio from another owner. */
typedef enum { LS_MIXRF_OK, LS_MIXRF_RANGE, LS_MIXRF_PROBING, LS_MIXRF_ABSENT, LS_MIXRF_BUSY } ls_mixrf_answer_t;
enum { LS_MIXRF_SUBGHZ=1, LS_MIXRF_24G=2, LS_MIXRF_NFC=4 };
ls_mixrf_answer_t ls_mixrf_cc_start(ls_mixrf_owner_t owner,uint32_t hz,uint32_t step_hz,uint8_t bins,
                                    bool pulses,ls_mixrf_profile_t profile);
ls_mixrf_answer_t ls_mixrf_nrf_start(ls_mixrf_owner_t owner,uint8_t channel,uint32_t address,uint8_t width,bool crc);
ls_mixrf_answer_t ls_mixrf_nfc_start(ls_mixrf_owner_t owner,bool cards);
void ls_mixrf_release(ls_mixrf_owner_t owner,unsigned radios);
/* One transaction of APP_2's own to a radio it is running (ls_mixrf_raw.h says
   which ones pass). A ticket, or 0 for all eight waiting, -1 not its radio.
   The result: its length once, 0 not yet, -1 gone or failed. */
#define LS_MIXRF_RAW_MAX 48
int ls_mixrf_raw(unsigned radio,const uint8_t *tx,unsigned n);
int ls_mixrf_raw_result(int ticket,uint8_t *rx,unsigned cap);
bool ls_mixrf_burst_send(int dbm); /* one complete burst, -10/0/5/10 dBm */
bool ls_mixrf_probe(void);
void ls_mixrf_stop(void); // release screen modes only
/* Copy-out, age 0 newest. ms is monotonic boot milliseconds modulo 2^32.
   dbm2 is twice dBm. us is signed (+high/-low), clipped applies to preview
   only. RPD hits are binary. CRC-off payloads are unverified candidates. */
typedef struct { uint32_t ms,hz; int16_t dbm2; } ls_mixrf_level_t;
typedef struct { uint32_t ms,first_hz,step_hz; uint8_t bins; int16_t dbm2[64]; } ls_mixrf_spectrum_t;
typedef struct { uint32_t ms,hz; bool fsk; uint16_t count; int32_t us[256]; uint16_t total; bool clipped; } ls_mixrf_burst_t;
typedef struct { uint32_t ms; uint8_t hit[LS_MIXRF_CHANNELS]; } ls_mixrf_row_t;
typedef struct { uint32_t ms; uint8_t channel,len,data[32]; bool crc; } ls_mixrf_packet_t;
typedef struct { uint32_t ms; bool card; uint8_t level,result; } ls_mixrf_nfc_point_t;
bool ls_mixrf_level(unsigned age, ls_mixrf_level_t *out); // 128
bool ls_mixrf_spectrum(ls_mixrf_spectrum_t *out); // latest complete
bool ls_mixrf_burst(ls_mixrf_burst_t *out); // latest prefix
bool ls_mixrf_row(unsigned age, ls_mixrf_row_t *out); // 32
bool ls_mixrf_packet(unsigned age, ls_mixrf_packet_t *out); // 16
bool ls_mixrf_nfc_point(unsigned age, ls_mixrf_nfc_point_t *out); // 64
typedef struct {
    uint32_t ms; uint16_t atqa,len,capacity; uint8_t uid[10],uid_len,sak;
    bool writable; char type[24],status[64]; uint8_t ndef[256];
} ls_mixrf_tag_t;
bool ls_mixrf_tag_read(void); // one selection, hold one tag at antenna
bool ls_mixrf_tag_write(const uint8_t *ndef, size_t len); // raw NDEF message, copied
bool ls_mixrf_tag(ls_mixrf_tag_t *out); // last result, even on error
/* A module's own search and its own work on one tag, both on the worker, which
   holds the chip. look replaces the card poll while it is set and answers like
   it: atqa any number that stays the same for a tag, 0 for nobody; it leaves
   operation control at 0x81. job runs once, tag_busy until it is back. */
typedef struct ls_nfc_suite_io ls_mixrf_nfc_io_t;
typedef bool (*ls_mixrf_look_t)(const ls_mixrf_nfc_io_t *io, uint16_t *atqa, bool *sent, bool *error, uint8_t *level);
typedef void (*ls_mixrf_job_t)(const ls_mixrf_nfc_io_t *io);
void ls_mixrf_nfc_look(ls_mixrf_look_t look); // NULL: the card poll
bool ls_mixrf_nfc_job(ls_mixrf_job_t job);
bool ls_mixrf_start(void);
/* Keyboard fitted: the T-MixRF powered and deselected, off the LoRa bus (issue 34). */
void ls_mixrf_park(void);
bool ls_mixrf_rail(bool on,int *readback);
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
int ls_mixrf_console(int argc,char **argv);
#ifdef __cplusplus
}
#endif
#endif
