/* The receiver's modes and the settings its demodulators run with: one mode
   list (fm_rx_*) shared by the RECEIVER screen, FREQS, the console and the
   actions, each mode's filter width and tuning step, and the HF band plan
   with each band's mode and step.

   NFM and WFM are the FM app's LISTEN and WFM modes. The AM family - AM, SAM,
   USB, LSB, CW and DSB - is FM_MODE_AM with a demodulator chosen here, and on
   an SDR it all runs through hf_demod.c at any frequency the radio tunes
   (fm_hf_chain). The LR2021 keeps its own AM path and runs the rest of the
   family through hf_demod.c too (app_fm.c). So the RADIO picker, OPTIONS, the
   keypad and the console treat every one of them the same way.

   Pure state, no RTOS: the screen writes it on the UI task, the receive task
   reads it and watches fm_hf_generation() for changes. app_fm.c installs the
   hooks that persist it and retune. */
#ifndef FM_HF_H
#define FM_HF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Same numbering as hf_demod_mode_t (hf_demod.h). */
typedef enum {
    FM_HF_AM = 0, FM_HF_SAM, FM_HF_USB, FM_HF_LSB, FM_HF_CW, FM_HF_DSB, FM_HF_DEMOD_COUNT
} fm_hf_demod_t;

/* The receiver's modes, in the order every list shows them. The AM family
   follows fm_hf_demod_t, two along. */
typedef enum {
    FM_RX_NFM = 0, FM_RX_WFM, FM_RX_AM, FM_RX_SAM, FM_RX_USB, FM_RX_LSB,
    FM_RX_CW, FM_RX_DSB, FM_RX_COUNT
} fm_rx_mode_t;

#define FM_HF_RIT_MAX_HZ   2000    /* clarifier reach, either way          */
#define FM_HF_RIT_STEP_HZ    10
#define FM_HF_PITCH_MIN_HZ  400
#define FM_HF_PITCH_MAX_HZ 1000

typedef struct {
    uint8_t  demod;      /* fm_hf_demod_t                                  */
    uint8_t  narrow;     /* 1: the demod's filter is narrower than its own
                            default (what the v1 word keeps)               */
    uint8_t  agc;        /* hf_agc_t: 0 fast, 1 slow, 2 off                */
    uint8_t  nb;         /* hf_nb_t: 0 off, 1 low, 2 high                  */
    int16_t  rit_hz;     /* clarifier, 10 Hz steps                         */
    uint16_t pitch_hz;   /* CW BFO pitch                                   */
    uint32_t step_hz;    /* the AM family's chosen step for this demod; 0
                            follows the band (fm_rx_step_at)               */
    /* Each demod keeps its own filter: 0 its default, else 1 + an index
       into fm_rx_filter_at. */
    uint8_t  width[FM_HF_DEMOD_COUNT];
    uint8_t  cw_lower;   /* CW on the lower side (CW-L)                    */
    uint8_t  nfm_narrow; /* NFM's channel: 1 12.5 kHz, 0 25 kHz            */
    /* Each mode's tuning step: 0 automatic (the band or the mode's usual),
       else 1 + an index into fm_rx_step_table. */
    uint8_t  step[FM_RX_COUNT];
} fm_hf_settings_t;

typedef struct {
    void (*changed)(void);         /* a setting moved: persist, reconfigure */
    void (*tune)(uint32_t hz);     /* go to HF on this dial frequency       */
} fm_hf_hooks_t;

void fm_hf_install(const fm_hf_hooks_t *hooks);

const fm_hf_settings_t *fm_hf_get(void);
/* Moves on every change; the receive task compares it. */
uint32_t fm_hf_generation(void);

void fm_hf_set_demod(int demod);
void fm_hf_set_narrow(bool narrow);
void fm_hf_set_agc(int agc);
void fm_hf_set_nb(int nb);
/* Rounded to 10 Hz and held to +-FM_HF_RIT_MAX_HZ. */
void fm_hf_set_rit(int hz);
void fm_hf_rit_step(int direction);
void fm_hf_set_pitch(int hz);
void fm_hf_set_step(uint32_t hz);
/* The next of the HF raster: 10, 50, 100, 500 Hz, 1, 5, 9, 10 kHz. */
uint32_t fm_hf_step_next(uint32_t hz);
/* The VFO step in force at `hz`: the chosen one, or the band's. */
uint32_t fm_hf_step_at(uint32_t hz);

/* The filter width the demod runs: its own choice from fm_rx_filter_at, by
   default AM/SAM 8 kHz, SSB 2.8 kHz, CW 500 Hz, DSB 6 kHz. fm_hf_set_narrow
   picks 6 kHz, 2.4 kHz, 250 Hz or 4 kHz (the old two-way FILTER). */
uint32_t fm_hf_filter_hz(const fm_hf_settings_t *s);
void fm_hf_set_cw_lower(bool lower);

const char *fm_hf_demod_label(int demod);       /* "AM" "SAM" "USB" ... */
/* am sam usb lsb cw dsb, and "ssb" for the sideband the band plan expects. */
bool fm_hf_demod_parse(const char *text, uint32_t hz, int *demod);
const char *fm_hf_agc_label(int agc);
const char *fm_hf_nb_label(int nb);

/* Whether AM mode runs the HF demodulators on an SDR: always, at any
   frequency. (Plain AM above 30 MHz used to keep a centre-tuned envelope
   detector of its own, with no filter to choose and the dongle's DC spike in
   the channel.) `hz` and `demod` stay for the callers that ask. */
static inline bool fm_hf_chain(bool am_mode, uint32_t hz, int demod)
{
    (void)hz; (void)demod;
    return am_mode;
}

/* ------------------------------------------------- the receiver's modes -- */

static inline int fm_rx_demod(int rx)
{
    return rx >= FM_RX_AM && rx < FM_RX_COUNT ? rx - FM_RX_AM : -1;
}
static inline int fm_rx_of_demod(int demod)
{
    return demod >= 0 && demod < FM_HF_DEMOD_COUNT ? demod + FM_RX_AM : -1;
}
/* "NFM" "WFM" "AM" "SAM" "USB" "LSB" "CW" "DSB"; "?" for none. */
const char *fm_rx_label(int rx);
/* The same, with CW's side when it is the lower one: "CW-L". */
const char *fm_rx_label_now(int rx);
/* A mode word as an operator or another tool spells it: nfm fm nbfm wfm
   wbfm am sam am-sync usb lsb ssb (the band plan's side at `hz`) cw cwu
   cw-u cwl cw-l cwr dsb. `cw_lower` (may be NULL) is set to 0 or 1 when the
   word names CW's side, else left alone. False for anything else. */
bool fm_rx_parse(const char *text, uint32_t hz, int *rx, int *cw_lower);

/* Filters. Each mode has its own short list, narrowest first; WFM has one. */
int fm_rx_filter_count(int rx);
uint32_t fm_rx_filter_at(int rx, int i);
/* The width the mode runs now, and its place in the list. */
uint32_t fm_rx_filter_hz(int rx);
int fm_rx_filter_index(int rx);
void fm_rx_set_filter_index(int rx, int i);
/* One along the list, held at its ends (a level: < > never wrap). */
void fm_rx_filter_move(int rx, int direction);
/* The list's nearest width to `hz` (a FREQS entry's bandwidth). */
void fm_rx_set_filter_hz(int rx, uint32_t hz);
/* "2.8k" "500Hz" "12.5k" "WIDE". */
void fm_rx_filter_label(uint32_t hz, char *out, size_t n);
/* "10Hz" "6.25k" "100k" "1M". */
void fm_rx_step_label(uint32_t hz, char *out, size_t n);

/* Tuning steps: one table every mode picks from. */
#define FM_RX_STEPS 15
uint32_t fm_rx_step_table(int i);
/* The step in force for `rx` at `hz`: the one chosen, else automatic - the
   HF band plan's, else the mode's usual (NFM 12.5k, WFM 100k, SSB 100 Hz,
   CW 50 Hz, AM 5k on HF and 25k above it, 10k on CB). */
uint32_t fm_rx_step_at(int rx, uint32_t hz);
/* The chosen step, 0 while automatic. */
uint32_t fm_rx_step_chosen(int rx);
/* 0 goes back to automatic; anything not in the table is refused. */
void fm_rx_set_step(int rx, uint32_t hz);
/* One along the table from the step in force, held at its ends. */
void fm_rx_step_move(int rx, uint32_t hz, int direction);
/* The '/' key: the next of the mode's own short list, wrapping. */
void fm_rx_step_cycle(int rx, uint32_t hz);

/* The HF signal meter: channel power from FM_HF_METER_FLOOR_DB (empty) over
   FM_HF_METER_SPAN_DB (full), 0..1. HF levels span far more than AM's linear
   carrier scale can show (8-bit direct sampling sits near -75 dBFS in a
   2.4 kHz channel), so the meter is in dB. AM's squelch setting, 0..100,
   is a point on this same travel, so its gate mark lands where it opens. */
#define FM_HF_METER_FLOOR_DB (-110.0f)
#define FM_HF_METER_SPAN_DB   (90.0f)
static inline float fm_hf_meter(float dbfs)
{
    const float m = (dbfs - FM_HF_METER_FLOOR_DB) / FM_HF_METER_SPAN_DB;
    return m < 0.0f ? 0.0f : m > 1.0f ? 1.0f : m;
}
/* The level a squelch setting opens at, in dBFS. */
static inline float fm_hf_squelch_dbfs(int squelch)
{
    return FM_HF_METER_FLOOR_DB + FM_HF_METER_SPAN_DB * (float)squelch / 100.0f;
}

/* Settings to and from one versioned word for NVS. Unpack rejects anything
   out of range and leaves *s alone. */
uint32_t fm_hf_pack(const fm_hf_settings_t *s);
bool fm_hf_unpack(uint32_t word, fm_hf_settings_t *s);
/* The per-mode part (filters, CW side, NFM channel, steps) in a second,
   64-bit word. A v1-only unit has none saved: unpack of 0 is refused and
   what fm_hf_unpack restored (the v1 narrow choice) stands. */
uint64_t fm_hf_pack_rx(const fm_hf_settings_t *s);
bool fm_hf_unpack_rx(uint64_t word, fm_hf_settings_t *s);
/* Load without notifying (boot). */
void fm_hf_load(const fm_hf_settings_t *s);

/* The band plan. */
typedef enum {
    FM_HF_KIND_BROADCAST = 0, FM_HF_KIND_HAM, FM_HF_KIND_CB, FM_HF_KIND_TIME,
} fm_hf_kind_t;

typedef struct {
    const char *name;
    uint32_t lo_hz, hi_hz;   /* equal for a single station */
    uint32_t dial_hz;        /* where choosing the band goes */
    uint8_t  demod;          /* fm_hf_demod_t the band is used in */
    uint8_t  kind;           /* fm_hf_kind_t */
    uint32_t step_hz;
} fm_hf_band_t;

int fm_hf_band_count(void);
const fm_hf_band_t *fm_hf_band(int i);
/* The band `hz` is in, -1 for none. A single station matches within 5 kHz. */
int fm_hf_band_find(uint32_t hz);
/* Point the receiver at band `i`: its demod and step, then its dial through
   the tune hook. False for no such band. */
bool fm_hf_band_apply(int i);
/* Go to HF on `hz` in `demod` (FM_HF_DEMOD_COUNT: the band plan's choice). */
void fm_hf_tune(uint32_t hz, int demod);

/* The demod the band plan uses at `hz`: the band's own, else AM. */
int fm_hf_auto_demod(uint32_t hz);
/* The sideband amateurs use at `hz`: LSB below 10 MHz except 60 m. */
int fm_hf_auto_sideband(uint32_t hz);

#ifdef __cplusplus
}
#endif

#endif
