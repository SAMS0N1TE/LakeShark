/* The LoRa-socket radio on the base board: an SX1262 today, or an LR20xx
   (LR2021 class) part. ls_lora.c is a dispatcher; the chip is found at
   ls_lora_start() and everything below goes to whichever backend bound. */

#ifndef LS_LORA_H
#define LS_LORA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Which part answered. Only ls_lora_start() sets this; code that cares what a
   radio CAN DO should ask ls_lora_caps(), and the chip kind is for the
   console and diagnostics. */
typedef enum {
    LS_LORA_CHIP_NONE = 0,
    LS_LORA_CHIP_SX126X,
    LS_LORA_CHIP_LR20XX,
} ls_lora_chip_t;

/* What the bound driver implements today, not what the silicon could do
   (except the two silicon facts marked below). A bit that is clear means the
   matching calls return ESP_ERR_NOT_SUPPORTED. */
#define LS_LORA_CAP_LORA        (1u << 0)  /* LoRa packets: configure/receive/send/poll */
#define LS_LORA_CAP_FSK         (1u << 1)  /* ls_lora_fsk_* sessions                    */
#define LS_LORA_CAP_OOK_RX      (1u << 2)  /* OOK receive                               */
#define LS_LORA_CAP_MODES_RX    (1u << 3)  /* ls_lora_modes_*: receive-only Mode S      */
#define LS_LORA_CAP_WIDE_RX_BW  (1u << 4)  /* silicon: channel filter of 2 MHz or more  */
#define LS_LORA_CAP_RSSI_INST   (1u << 5)  /* ls_lora_rssi_inst while receiving         */
#define LS_LORA_CAP_BAND_1G5_2G5 (1u << 6) /* silicon: 1.5-2.5 GHz receive input        */
#define LS_LORA_CAP_RX_WIDE     (1u << 7)  /* sweeps and FSK listening past 960 MHz    */
#define LS_LORA_CAP_FSK_STREAM  (1u << 8)  /* ls_fsk_cfg_t.stream and its reads        */
#define LS_LORA_CAP_FSK_DETECT  (1u << 9)  /* ls_fsk_cfg_t.preamble_detect_bits        */
#define LS_LORA_CAP_RX_EXT      (1u << 10) /* LR2021: measured receive 84-2740 MHz     */
#define LS_LORA_CAP_CHIP_PROGRAMS (1u << 12) /* scan and sweep images match this ROM */
#define LS_LORA_CAP_FLRC        (1u << 11) /* LR2021: ls_fsk_cfg_t.flrc sessions        */

/* Where a receive-only sweep or an FSK listener may sit. Without
   LS_LORA_CAP_RX_WIDE that is 150-960 MHz, the range every sweep has always
   had. With it, 150-1100 MHz on the LF input, and with
   LS_LORA_CAP_BAND_1G5_2G5 as well, 1500-2500 MHz on the HF input. A sweep
   stays on one input: a band that crosses from one to the other is refused,
   because the gap between them is not a band the part can tune. Nothing in
   these ranges is a transmit permission; transmitting stops at 960 MHz
   whatever the part. */
#define LS_LORA_RX_MIN_HZ       150000000u
#define LS_LORA_RX_NARROW_MAX_HZ 960000000u
#define LS_LORA_RX_LF_MAX_HZ    1100000000u
#define LS_LORA_RX_HF_MIN_HZ    1500000000u
#define LS_LORA_RX_HF_MAX_HZ    2500000000u

/* The LR2021's measured receive range, past the datasheet bands: a signal
   tracks a retune continuously from 84 to 2740 MHz. SetRfFrequency stops at
   100 MHz, so below it the driver writes the synthesiser itself and checks
   its lock (LR20XX_ROM_TUNE_MIN_HZ); 50 of 50 cold starts locked at 84.0 MHz
   and none of 10 at 83.5, but on 12-31 the same board only did from 84.8, so
   the offer starts at 85. Above about 2750 MHz it does not lock either. The LF input serves everything below 1500 MHz (it beats the HF input
   from 960 to 1440 MHz), the HF input the rest. Receive only. */
#define LS_LORA_RX_EXT_MIN_HZ   85000000u
#define LS_LORA_RX_EXT_LF_MAX_HZ 1499999999u
#define LS_LORA_RX_EXT_MAX_HZ   2740000000u

static inline uint32_t ls_lora_rx_min_hz(uint32_t caps)
{ return (caps & LS_LORA_CAP_RX_EXT) ? LS_LORA_RX_EXT_MIN_HZ : LS_LORA_RX_MIN_HZ; }
static inline uint32_t ls_lora_rx_lf_max_hz(uint32_t caps)
{
    return (caps & LS_LORA_CAP_RX_EXT) ? LS_LORA_RX_EXT_LF_MAX_HZ :
           (caps & LS_LORA_CAP_RX_WIDE) ? LS_LORA_RX_LF_MAX_HZ : LS_LORA_RX_NARROW_MAX_HZ;
}
static inline uint32_t ls_lora_rx_hf_max_hz(uint32_t caps)
{ return (caps & LS_LORA_CAP_RX_EXT) ? LS_LORA_RX_EXT_MAX_HZ : LS_LORA_RX_HF_MAX_HZ; }

/* Whether [min_hz, max_hz] is a range the radio with capabilities `caps`
   can sweep or listen across, as above. min_hz == max_hz asks about one
   frequency. Pure. */
static inline bool ls_lora_rx_range_ok(uint32_t caps, uint32_t min_hz, uint32_t max_hz)
{
    if (max_hz < min_hz || min_hz < ls_lora_rx_min_hz(caps)) return false;
    if (max_hz <= ls_lora_rx_lf_max_hz(caps)) return true;
    return (caps & LS_LORA_CAP_RX_WIDE) && (caps & LS_LORA_CAP_BAND_1G5_2G5) &&
           min_hz >= LS_LORA_RX_HF_MIN_HZ && max_hz <= ls_lora_rx_hf_max_hz(caps);
}

/* LoRa packet configuration: sub-GHz LF receive, plus two
   receive-only HF bands on the positively identified LR2021. The send
   backend independently refuses HF; this check grants no transmit access. */
static inline bool ls_lora_packet_rx_hz_ok(uint32_t caps, uint32_t hz)
{
    if (caps & LS_LORA_CAP_RX_EXT)
        return hz >= LS_LORA_RX_EXT_MIN_HZ && hz <= LS_LORA_RX_EXT_MAX_HZ;
    if (hz >= LS_LORA_RX_MIN_HZ && hz <= LS_LORA_RX_NARROW_MAX_HZ) return true;
    if ((caps & LS_LORA_CAP_BAND_1G5_2G5) && hz>LS_LORA_RX_NARROW_MAX_HZ && hz<1000000000u) return true;
    return (caps & LS_LORA_CAP_BAND_1G5_2G5) &&
           ((hz >= 1900000000u && hz <= 2200000000u) ||
            (hz >= 2400000000u && hz <= 2500000000u));
}

ls_lora_chip_t ls_lora_chip(void);
const char    *ls_lora_chip_name(void);   /* "none", "SX126x", "LR2021", ... */
uint32_t       ls_lora_caps(void);        /* 0 until a part has answered      */
/* The part that answered this boot, as the three above report it while it is
   bound, and still while the mesh has it parked (stopped, in reset): what is
   in the socket, for choosing a radio. A configure, or the start of an FSK,
   OOK, Mode S or sweep session, starts a parked part again. "none" / 0 until
   one answers, and again once a start finds the socket empty. */
ls_lora_chip_t ls_lora_fitted(void);
const char    *ls_lora_fitted_name(void);
uint32_t       ls_lora_fitted_caps(void);

/* Release reset, wait for the part, and identify it: an LR20xx first (GetStatus
   then GetVersion), then an SX126x. Returns ESP_ERR_NOT_FOUND when nothing
   answers as either, which includes all ones or all zeros on MISO (an absent
   or unpowered part on a bus that is otherwise healthy) and a status that is
   not an SX126x status. A part is never reported as an SX1262 unless it
   answered like one. */
esp_err_t ls_lora_start(void);
/* True when a part that can be used as a LoRa radio answered: an SX126x or an
   LR20xx (both have LS_LORA_CAP_LORA). An LR20xx transmits only below 1 GHz,
   on its LF path; anything at or above that is ESP_ERR_NOT_SUPPORTED. */
bool      ls_lora_present(void);

/* Forget the part. ls_lora_start() returns early once it has succeeded, so
   without this a radio that browns out, resets, or is powered down by the
   expander stays "present" forever and every later start is a no-op that
   reports success. Call this when the part's power or reset is touched by
   anything other than this driver. */
void      ls_lora_stop(void);
/* Request interruption of a bounded LR2021 IQ TX without waiting for the
   shared radio lock. A request made after send starts is observed at FIFO
   chunk/poll boundaries; a synchronous console send cannot process another
   console command while it runs. */
void      ls_lora_tx_cancel_request(void);
/* Bounded signed IQ8, 125 kS/s, <=32767 pairs; LR2021 ROM 1.24 only. */
esp_err_t ls_lora_iq_send(const uint8_t *data, size_t bytes, uint32_t hz, int dbm);
/* Optional call-local refusal reason; static string, NULL on success. */
esp_err_t ls_lora_iq_send_reason(const uint8_t *data, size_t bytes, uint32_t hz, int dbm, const char **reason);
/* Same bounded send and safety gates, caller-selected sample rate. */
esp_err_t ls_lora_iq_send_rate_reason(const uint8_t *data, size_t bytes, uint32_t hz, int dbm, uint32_t rate, const char **reason);
/* Hold reset after TX completes; return failures without claiming shutdown. */
esp_err_t ls_lora_park(void);

/* Raw status byte from GetStatus. SX126x: bits 6:4 are the chip mode, 3:1 the
   last command status; both being 0 or both being 7 means nothing is
   answering. LR20xx: Stat(7:0), bits 7:4 reset source, 2:0 chip mode. */
esp_err_t ls_lora_status(uint8_t *out);

/* SX126x only; ESP_ERR_NOT_SUPPORTED on an LR20xx. */
esp_err_t ls_lora_read_reg(uint16_t addr, uint8_t *buf, size_t len);

/* An FSK session. The caller must hold the MeshCore radio. */
typedef struct {
    uint32_t freq_hz;
    uint32_t bitrate;
    uint32_t deviation_hz;
    uint32_t bandwidth_hz;
    uint32_t sync_word;
    uint8_t payload_bytes;
    /* Preamble length in BITS. 0 means the 32 this session sent before the
       field existed, so a caller that only listens can leave it alone. A
       protocol whose receiver opens on preamble has to say what it wants -
       eight bytes of it is 64 - because the radio transmits exactly what it
       is told, and a preamble shorter than the far end waits for is a frame
       nobody ever hears. */
    uint16_t preamble_bits;
    /* Only read when the session transmits. -9..22 dBm, and 0 is a real
       level rather than a sentinel, so a listener's zeroed struct simply
       configures a power it never uses. */
    int8_t power_dbm;
    /* How much of sync_word the part must match, in bits. 0 means the 32
       this session always used, and 32 is also the most it will take: the
       part itself will match 64, but sync_word is a uint32_t and only four
       registers are written from it, so anything longer matches against a
       register nobody set.

       Short values are for discovery rather than reception: a receiver
       cannot be told to find an unknown sync word, because matching one is
       the only thing it does with it. Triggering on eight bits of the
       preamble instead puts whatever follows the preamble - which includes
       the real sync word - into the buffer where it can be read. */
    uint8_t sync_bits;
    /* Poll returns the RSSI latched at the sync word rather than the average
       over the packet, which a fixed length longer than the frame pulls down
       to the noise behind it. */
    bool rssi_at_sync;
    /* The receiver's preamble detector, in BITS: 0 (off, and what a zeroed
       struct means), 8, 16, 24 or 32. Receive only: a transmit inside the
       session always goes out with it off. With it on, the part only
       starts a packet on a sync word that follows a preamble, so a burst of
       frames behind one preamble yields its first. Parts without
       LS_LORA_CAP_FSK_DETECT return NOT_SUPPORTED for a nonzero value, and
       any other value is ESP_ERR_INVALID_ARG. */
    uint8_t preamble_detect_bits;
    /* Listen without packets: every bit after the sync word is handed over
       as it arrives, through ls_lora_fsk_stream_read, and payload_bytes is
       not used. The part ends a packet after 8191 bytes and the session
       starts the next at the following sync word, so a short sync word
       that matches often (8 bits) keeps the stream close to continuous.
       The bitrate may be a multiple of the signal's own, to sample it, so
       the filter is not checked against it. A stream session only listens:
       a send is ESP_ERR_INVALID_STATE. Needs LS_LORA_CAP_FSK_STREAM;
       without it the begin is ESP_ERR_NOT_SUPPORTED. */
    bool stream;
    /* Restore the stripped 32-bit hardware sync ahead of each new stream.
       FIFO loss marks a seam but must not fabricate a sync. LR20xx only. */
    bool stream_sync_prefix;
    /* LR20xx receive tuning, for experiments: the RX path's boost plus one
       (1..8 for boost 0..7; 0 keeps the band's default) and the GFSK pulse
       shape code (0 none). Other parts return NOT_SUPPORTED for either
       nonzero. */
    uint8_t rx_boost_step;
    uint8_t pulse_shape;
    /* LR20xx receive gain: 0 leaves it to the chip's AGC (and what a zeroed
       struct means), 1..13 holds a fixed step, 13 the most. Going back to 0
       after a session that held a step sends the AGC setting again. Other
       parts return NOT_SUPPORTED for a nonzero value. */
    uint8_t rx_gain_step;
    /* FLRC instead of GFSK (needs LS_LORA_CAP_FLRC; NOT_SUPPORTED without):
       the LR2021's bitrate_bw code plus one, LS_LORA_FLRC_*; 0 is GFSK and
       what a zeroed struct means. The session is otherwise the same: fixed
       length payload_bytes, the 32-bit sync_word, preamble_bits (4..32),
       power_dbm, poll/send/receive/end. bitrate, deviation_hz and
       bandwidth_hz are not used; the code sets both. No hardware CRC. */
    uint8_t flrc;
    bool raw_fsk_tx;          /* TX-only 2-FSK: data already contains the framing. */
    uint8_t flrc_cr;          /* LS_LORA_FLRC_CR_*: 0 is 1/2 */
} ls_fsk_cfg_t;

/* FLRC rate codes for ls_fsk_cfg_t.flrc (datasheet Table 18-1, plus one). */
#define LS_LORA_FLRC_2600 1   /* 2.6 Mbps, 2.666 MHz */
#define LS_LORA_FLRC_2080 2
#define LS_LORA_FLRC_1300 3   /* 1.3 Mbps, 1.333 MHz */
#define LS_LORA_FLRC_1040 4
#define LS_LORA_FLRC_650  5   /* 650 kbps, 740 kHz   */
#define LS_LORA_FLRC_520  6
#define LS_LORA_FLRC_325  7
#define LS_LORA_FLRC_260  8   /* 260 kbps, 307 kHz   */
#define LS_LORA_FLRC_CR_1_2  0
#define LS_LORA_FLRC_CR_3_4  1
#define LS_LORA_FLRC_CR_NONE 2
#define LS_LORA_FLRC_CR_2_3  3

/* The raw bit rate of an ls_fsk_cfg_t.flrc code in kbps, 0 for none. */
static inline uint32_t ls_lora_flrc_kbps(uint8_t flrc)
{
    static const uint16_t k[8] = { 2600, 2080, 1300, 1040, 650, 520, 325, 260 };
    return flrc >= 1 && flrc <= 8 ? k[flrc - 1] : 0;
}

/* Air time of one fixed-length FLRC frame in microseconds, datasheet 18.3:
   the preamble, the 21-bit timing preamble and a 32-bit sync word uncoded,
   then payload and the 6-bit tail through the coding rate. */
static inline uint32_t ls_lora_flrc_airtime_us(uint8_t flrc, uint8_t cr, uint16_t preamble_bits, size_t len)
{
    const uint32_t kbps = ls_lora_flrc_kbps(flrc);
    static const uint8_t num[4] = { 6, 9, 12, 8 };   /* CR as n/12 */
    if (!kbps || cr > 3) return 0;
    const uint32_t tail = cr == LS_LORA_FLRC_CR_NONE ? 0 : 6;
    const uint32_t coded = (uint32_t)((12u * (len * 8u + tail) + num[cr] - 1) / num[cr]);
    const uint32_t bits = (preamble_bits ? preamble_bits : 32) + 21u + 32u + coded;
    return (bits * 1000u + kbps - 1) / kbps;
}

/* The nearest receive bandwidth the part actually has, at or above `hz`.

   The filter is a ladder of fixed rungs, not a continuous setting, and a
   value between two of them is refused outright - which surfaces as a
   session that will not start, with nothing on screen saying why. Anything
   choosing a bandwidth from a rate and a deviation should come through here
   first. The ladder is the SX126x's, or the LR20xx's own while one is bound;
   an LR20xx session also takes an in-between value as the rung above it. */
uint32_t ls_lora_fsk_bw_snap(uint32_t hz);

esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *cfg);
int       ls_lora_fsk_poll(uint8_t *buf, size_t size, float *rssi_dbm);

/* A stream session's bytes since the last read, first bit in the top of
   the first byte: at most `size` (256 or more), and never from two packets
   at once. *restarted is set when the bytes do not continue the ones read
   before: the first of a packet after a new sync word, or the first after
   bytes were lost because the part's 256-byte buffer filled. Returns the
   count, 0 when nothing has arrived, and -1 with no stream session or on a
   fault. At 19200 bps the buffer fills in about 100 ms, so read more often
   than that. */
int       ls_lora_fsk_stream_read(uint8_t *buf, size_t size, bool *restarted);

/* Transmit one frame inside the running session and return immediately; poll
   ls_lora_send_done() for the end of it.

   The preamble and the sync word belong to the session and the radio emits
   them itself, so `data` is only what follows them, not the whole frame.
   Handing over bytes the sync word already covers puts them on air twice.

   The part is left in standby afterwards; ls_lora_fsk_receive() listens
   again. */
esp_err_t ls_lora_fsk_send(const uint8_t *data, size_t len);
/* On/off keying, once, inside an FSK session (which set the frequency and
   the power): `chips` MSB first, one bit per chip at `chip_bps`, 1 is
   carrier. LR20xx only; completion is ls_lora_send_done(). */
esp_err_t ls_lora_ook_send(const uint8_t *chips, size_t len, uint32_t chip_bps);

/* Blocking SX1262 envelope replay. Signed run durations are in microseconds. */
esp_err_t ls_lora_ook_edges(uint32_t hz, int dbm, const int32_t *edges, size_t count);

/* A plain unmodulated carrier, the Doppler radar's light. Low power in an ISM
   band only: 902-928 MHz or 433.05-434.79 MHz, LS_LORA_CW_MIN_DBM to
   LS_LORA_CW_MAX_DBM (under the US Part 15.249 field strength for a whip).
   It runs until ls_lora_cw_end; nothing else uses the radio meanwhile.
   SX126x only today: ESP_ERR_NOT_SUPPORTED elsewhere. */
#define LS_LORA_CW_MIN_DBM (-9)
#define LS_LORA_CW_MAX_DBM (-3)
bool ls_lora_cw_allowed(uint32_t hz, int dbm);
/* limited: the tone is charged to the transmitter protection at its power,
   a second ahead, by ls_lora_cw_keep. false: no limit at all, the caller
   ends it. */
esp_err_t ls_lora_cw_begin(uint32_t hz, int dbm, bool limited);
/* Call often while a limited tone runs. ESP_OK keeps it on; anything else
   means the protection refused the next second and the tone is off. */
esp_err_t ls_lora_cw_keep(void);
esp_err_t ls_lora_cw_end(void);
bool ls_lora_cw_supported(void);

/* Re-arm continuous receive, restoring the session's payload length. */
esp_err_t ls_lora_fsk_receive(void);

/* Move a running FSK session to `freq_hz` and listen there, keeping every
   other setting: for a listener that hops between a few channels, where
   ending the session and beginning another would hand the part back to LoRa
   in between. The new frequency must be on the same input as the old one
   (ls_lora_rx_range_ok). ESP_ERR_INVALID_STATE with no session or during a
   transmit, ESP_ERR_INVALID_ARG for a frequency it cannot reach, and
   ESP_ERR_NOT_SUPPORTED on a part without it (the SX126x). */
esp_err_t ls_lora_fsk_retune(uint32_t freq_hz);

/* Move LoRa receive to `freq_hz` and listen there, keeping every other
   setting and whoever holds the radio: for a scanner stepping through a list,
   where configuring afresh at each step costs a full calibration. Image or
   front-end calibration runs only when the step leaves the stretch the last
   one covered. ESP_ERR_INVALID_STATE without a configured LoRa receiver, or
   while an FSK session, a sweep or a transmit has the part; INVALID_ARG for a
   frequency it cannot reach this way (on the LR20xx, the other input). */
esp_err_t ls_lora_rx_retune(uint32_t freq_hz);

esp_err_t ls_lora_fsk_end(void);
bool      ls_lora_fsk_active(void);

/* ---- Mode S (1090 MHz) frame source ------------------------------------ */

/* A receive-only session that hands over Mode S frames the part found itself,
   as the 224 OOK chips (28 bytes, MSB first, two chips per bit) that follow the
   preamble. There is no magnitude stream behind it, only frames. Needs
   LS_LORA_CAP_MODES_RX; every call is ESP_ERR_NOT_SUPPORTED without it. The
   caller must hold the MeshCore radio, as for an FSK session, and nothing in
   this session can transmit.

   freq_hz is 1080..1100 MHz. gain_step is 0 for the part's AGC, or 1..13 for a
   fixed gain with 13 the most. The part is left in standby if begin fails. */
#define LS_LORA_MODES_FRAME_BYTES 28
#define LS_LORA_MODES_GAIN_MAX    13

esp_err_t ls_lora_modes_begin(uint32_t freq_hz, int gain_step);
/* Non-blocking. LS_LORA_MODES_FRAME_BYTES with a frame in `buf` (`size` at
   least that), 0 when none is waiting, negative on a bus or protocol failure
   the session did not recover from. `rssi_dbm`, which may be NULL, gets the
   level of the frame's high chips, or NAN when it is not known. Call it from a
   task about once a millisecond: the part holds nine frames. */
int       ls_lora_modes_poll(uint8_t *buf, size_t size, float *rssi_dbm);
esp_err_t ls_lora_modes_set_gain(int gain_step);

/* Live tuning of a running Mode S session, for working out why a receiver
   triggers on noise. Runtime only: nothing is stored, and the next
   ls_lora_modes_begin starts from the defaults again (the gain asked for,
   boost 7, the widest filter, the part's own detection threshold). Each call
   is under the socket's lock: the part goes to standby, the one setting is
   reprogrammed, and Rx is armed again, with no other task's command in
   between. ESP_ERR_INVALID_STATE with no session, ESP_ERR_NOT_SUPPORTED
   without LS_LORA_CAP_MODES_RX. Setting what is already in force sends
   nothing. */
typedef struct {
    int      gain_step;        /* 0 is the part's AGC, 1..13 fixed               */
    int      boost;            /* receive boost 0..7                             */
    uint32_t rx_bw_hz;         /* the filter rung in use                         */
    bool     thresh_override;  /* a detection threshold of ours is in force      */
    int      thresh_level;     /* its level in dB, when thresh_override          */
} ls_lora_modes_tuning_t;
esp_err_t ls_lora_modes_tuning(ls_lora_modes_tuning_t *out);
esp_err_t ls_lora_modes_set_boost(int boost);                  /* 0..7 */
/* The filter rung nearest `hz`; `chosen_hz` (may be NULL) says which. */
esp_err_t ls_lora_modes_set_bw(uint32_t hz, uint32_t *chosen_hz);
/* Override the part's automatic OOK detection threshold, level_db -64..63, or
   hand it back to the part with automatic = true. */
esp_err_t ls_lora_modes_set_threshold(int level_db, bool automatic);
/* The threshold field as the part holds it now, raw 0..127 (level = raw - 64),
   read over SPI. */
esp_err_t ls_lora_modes_read_threshold(int *raw);

/* Back to standby with the part's interrupts and FIFO cleared. */
esp_err_t ls_lora_modes_end(void);
bool      ls_lora_modes_active(void);

/* ---- OOK receive session, any pulse train --------------------------------- */

/* The Mode S session's machinery with the numbers left open: OOK at a bit
   rate of the caller's choosing, the part's detector looking for `pattern`
   (bit 0 is the first on air, as Mode S's 0x0285 is its preamble), and then
   `frame_bytes` of decisions handed over, MSB first, one per bit period.
   Run faster than the pulses it is listening for, it is a sampler: what comes
   out is the on/off waveform at a fixed rate. Receive-only, like Mode S, and
   the same hardware: it needs LS_LORA_CAP_MODES_RX, and it and a Mode S
   session cannot run at once. The caller must hold the MeshCore radio. */
#define LS_LORA_OOK_FRAME_MAX 252

typedef struct {
    uint32_t freq_hz;       /* 150..1213 MHz LF; >1100 sensitivity unverified  */
    uint32_t bitrate;       /* decisions a second, 600..2000000               */
    uint32_t bandwidth_hz;  /* the narrowest filter rung at or above this     */
    uint16_t pattern;       /* detector pattern, bit 0 first on air           */
    uint8_t  pattern_bits;  /* 1..16                                          */
    uint8_t  repeats;       /* how many more times the pattern must come, 0..31 */
    uint8_t  frame_bytes;   /* 1..LS_LORA_OOK_FRAME_MAX                       */
    uint8_t  gain_step;     /* 0 the part's AGC, 1..13 fixed                  */
    int8_t   boost;         /* receive boost 0..7, or -1 for the part's default */
} ls_ook_cfg_t;

esp_err_t ls_lora_ook_begin(const ls_ook_cfg_t *cfg);
/* Non-blocking. frame_bytes with a frame in `buf`, 0 when none is waiting,
   negative on a failure the session did not recover from. `rssi_dbm` (may be
   NULL) gets the level of the frame's high decisions, or NAN. */
int       ls_lora_ook_poll(uint8_t *buf, size_t size, float *rssi_dbm);
esp_err_t ls_lora_ook_end(void);
bool      ls_lora_ook_active(void);

/* ---- packet path ------------------------------------------------------- */

typedef struct {
    uint32_t freq_hz;
    uint8_t  sf;          /* 5..12                                          */
    uint32_t bw_hz;       /* 7810..500000, snapped to the chip's ladder     */
    uint8_t  cr;          /* 5..8, meaning 4/5..4/8                         */
    int8_t   power_dbm;   /* -9..22                                         */
    uint16_t preamble;    /* symbols                                        */
    uint8_t  sync_word;   /* 0x12 private, 0x34 public                      */
    bool     crc_on;
    bool     invert_iq;
    uint8_t  implicit_rx_bytes; /* 0 explicit; nonzero fixed-length RX only */
    uint16_t cal_min_mhz; /* image calibration band, 902/928 for US915      */
    uint16_t cal_max_mhz;
} ls_lora_cfg_t;

/* The defaults this board ships with, US915. Fill a struct from this and
   change only what you mean to change. */
void      ls_lora_cfg_default(ls_lora_cfg_t *out);

/* Standby, calibrate, set modulation and packet parameters, then park in
   standby. Safe to call again to retune. */
esp_err_t ls_lora_configure(const ls_lora_cfg_t *cfg);
const ls_lora_cfg_t *ls_lora_cfg(void);

/* Put the part in continuous receive. Idempotent. */
esp_err_t ls_lora_receive(void);
bool      ls_lora_is_receiving(void);
/* Cached driver state; does not poll or clear chip interrupts. */
bool      ls_lora_is_transmitting(void);

/* Start a transmit; returns immediately. ESP_ERR_INVALID_STATE if a transmit
   is already in flight, ESP_ERR_INVALID_SIZE above 255 bytes. */
esp_err_t ls_lora_send(const uint8_t *data, size_t len);

/* True once the in-flight transmit has finished (or timed out). Poll it. */
bool      ls_lora_send_done(void);
/* Burst mode: the radio's BUSY waits spin instead of sleeping a scheduler
   tick (packet senders that care about the gap between packets). Off by
   default; the caller turns it off again. */
void      ls_lora_set_burst_mode(bool on);
uint32_t  ls_lora_busy_tick_waits(void);   /* BUSY waits that slept a tick, since boot */

/* Non-blocking receive. Returns the packet length, 0 when nothing arrived,
   negative on a CRC or header error. `rssi_dbm` and `snr_db` are filled on a
   good packet and may be NULL.

   On an SX126x this is the function that reads DIO1 over the expander, so it
   carries the ~10 ms latency floor the file header describes; an LR20xx is
   asked over SPI instead, one GetStatus a call. Call it from a task, never
   from an ISR - it does I2C or SPI. */
int       ls_lora_poll(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db);
/* True when the packet the last ls_lora_poll returned came with a header that
   says it carries no checksum: the chip then has nothing to check and calls it
   good, damaged or not. A protocol that always sends a checksum drops these; a
   listening tool shows them marked. False with implicit headers, where the
   chip has no header to read. */
bool      ls_lora_rx_no_crc(void);

/* Receive-only activity poll. Caller holds the radio lease. No payload or TX.
 * Latched IRQ observations are lower bounds, not decoded/identified drones. */
enum { LS_LORA_PREAMBLE=1, LS_LORA_HEADER=2, LS_LORA_END=4 };
int ls_lora_activity(float *rssi_dbm); /* flags, 0 quiet, -1 bus/session failure */
int ls_lora_rx_peek(void);
esp_err_t ls_lora_rx_hop(const ls_lora_cfg_t *cfg);
/* Instantaneous channel RSSI while receiving, for a noise floor estimate. */
esp_err_t ls_lora_rssi_inst(float *dbm);

/* Air time in ms for a payload of `len` under the current configuration.
   The Semtech time-on-air formula, not an approximation: a duty-cycle budget
   computed from a guess is a licence violation waiting to happen. */
uint32_t  ls_lora_airtime_ms(int len);

/* THE RADIO AS AN INSTRUMENT, not only as a modem. */

/* Take the radio for a sweep of [min_hz, max_hz]. */

/* Only the task that successfully begins a scan may retune, pass or end it. */
esp_err_t ls_lora_scan_begin(uint32_t min_hz, uint32_t max_hz);

/* One complete row. Fills `n` bins with dBm, oldest business first: bin 0 is
   min_hz and bin n-1 is max_hz. Returns how many were filled. Takes every
   look the plan asks for before returning, so on a band wider than the
   filter can cover it costs that many passes - the console wants that; the
   waterfall uses ls_lora_scan_pass. */
int ls_lora_scan_sweep(float *dbm, int n);

/* Advance a bounded batch (20ms budget, checked between bins).
   Returns n while the plan is progressing, 0 on failure. Only row_done
   declares all bins/looks complete. Keep the same buffer until then.
   The first look replaces values; subsequent looks retain each bin's peak. */
int ls_lora_scan_pass(float *dbm, int n, bool *row_done);

/* Give it back, restoring what was configured before the sweep began. */
esp_err_t ls_lora_scan_end(void);

bool ls_lora_scanning(void);

/* Where a sweep's time actually goes, in microseconds per bin.

   Added because the first measurement was 8.4 ms a bin against an estimate
   of 0.4, and an estimate that wrong is not fixed by a better estimate. Each
   field is the last pass's total for that phase divided by the bins in it,
   so the four of them add up to what the console prints as the per-bin cost
   and the largest one is the thing to work on. */
typedef struct {
    uint32_t standby_us;   /* SetStandby, including its BUSY wait   */
    uint32_t tune_us;      /* SetRfFrequency                        */
    uint32_t rx_us;        /* SetRx                                 */
    uint32_t settle_us;    /* the deliberate wait before reading    */
    uint32_t rssi_us;      /* GetRssiInst                           */
} ls_lora_scan_prof_t;

void ls_lora_scan_profile(ls_lora_scan_prof_t *out);

uint32_t ls_lora_scan_bin_hz(uint32_t min_hz, uint32_t max_hz, int n, int i);

/* How long after SetRx a reading through a `bw_hz` filter is believed: the
   measured 300 us at 500 kHz, held for the same number of filter samples as
   the filter narrows, and no shorter for a wider one. Pure. */
uint32_t ls_lora_scan_settle_us(uint32_t bw_hz);
/* SX1262 sweeps: settling after a step taken without leaving receive (0 turns
   those steps off), and how far from the last full start they may go. */
void ls_lora_sx_hop(uint32_t us, uint32_t span_hz);

/* How a band is swept: which filter, how long to wait before the
   RSSI is believed, and how many readings each bin is the peak of. Pure, and
   decided from the spacing between bin centres; ls_lora.c has the reasoning
   beside the arithmetic. */
typedef struct {
    uint32_t bw_hz;      /* receive bandwidth, exactly one rung of the ladder */
    uint32_t settle_us;  /* SetRx to a GetRssiInst worth believing           */
    int      looks;      /* readings per bin, spread across its slice        */
} ls_lora_scan_plan_t;

/* The bin count ls_lora_scan_begin plans for. The waterfall sweeps exactly
   this many, so it never pays for a second plan; a caller that asks for a
   different count gets one replan on its first pass. */
#define LS_LORA_SCAN_BINS       64

#define LS_LORA_SCAN_LOOKS_MAX  32

void ls_lora_scan_plan(uint32_t min_hz, uint32_t max_hz, int n,
                       ls_lora_scan_plan_t *out);

/* Where look `k` of `looks` for bin `i` is taken. With one look it
   is ls_lora_scan_bin_hz exactly; with more they tile the bin's slice, one
   filter width each, and never leave [min_hz, max_hz]. */
uint32_t ls_lora_scan_look_hz(uint32_t min_hz, uint32_t max_hz, int n, int i,
                              int looks, int k);

uint32_t ls_lora_freq_steps(uint32_t hz);

/* Console helper: bring it up if needed and describe what answered. */
void ls_lora_diagnostics(void);

/* Protect a cold diagnostic task-stack snapshot from the time-critical live
   LR20xx IQ capture. Non-LoRa boards admit the snapshot as a no-op. Always
   pair a successful begin with end; do not hold across waits or output. */
bool ls_lora_diagnostic_try_begin(void);
void ls_lora_diagnostic_try_end(void);

/* `lora sxprobe`: receive-only SX126x tuning and RSSI survey at any
   frequency the synthesiser register can express, outside the app gates.
   Never transmits and puts the configured LoRa receive back afterwards.
   Returns -1 when argv is not an sxprobe command, else a console status. */
int ls_lora_sx126x_probe_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* LS_LORA_H */
