/* What feeds the waterfall. */

#ifndef LS_WF_SOURCE_H
#define LS_WF_SOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "radio_choice.h"
#include "ls_waterfall.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LS_WF_SRC_AUTO = 0,   /* whichever receiver is actually running     */
    LS_WF_SRC_P25,
    LS_WF_SRC_FM,
    /* LR IQ for a narrow view or an existing IQ owner; swept RSSI for wide
       spans and radios without raw IQ. Works without a USB receiver. */
    LS_WF_SRC_LORA,
    /* The ESP32-C6 as a receiver: a module registers it
       (ls_wf_source_c6_register). Until then it is blocked. */
    LS_WF_SRC_C6,
    LS_WF_SRC__COUNT
} ls_wf_src_t;

/* WHAT A RADIO IS ASKED TO SHOW, the same question for every radio. */
typedef enum { LS_WF_VIEW_LIVE, LS_WF_VIEW_SWEEP } ls_wf_view_t;
/* LIVE: parked, lo..hi is centre -/+ half the span; the nearest span the
   source has is taken (ls_wf_source_live_spans). SWEEP: steps through lo..hi.
   False with *why (static text, under 40 characters) when the radio cannot,
   and nothing changes. `why` may be NULL. The view, its centre and span and
   the swept range are remembered per radio, also over a restart. */
bool ls_wf_source_set_view(ls_wf_src_t src, ls_wf_view_t view, uint32_t lo_hz, uint32_t hi_hz, const char **why);
void ls_wf_source_get_view(ls_wf_src_t src, ls_wf_view_t *view, uint32_t *lo_hz, uint32_t *hi_hz);
/* What the other view would show: the range SWEEP goes back to while LIVE,
   the centre and span LIVE goes back to while sweeping. */
void ls_wf_source_remembered(ls_wf_src_t src, ls_wf_view_t view, uint32_t *lo_hz, uint32_t *hi_hz);
/* Live spans this source has, widest first; count returned. */
int  ls_wf_source_live_spans(ls_wf_src_t src, uint32_t *hz, int max);
/* The stretches it tunes, as lo/hi pairs; count of pairs returned. */
int  ls_wf_source_limits(ls_wf_src_t src, uint32_t (*lohi)[2], int max);
/* True points across the picture as it is shown now, and Hz per point, for
   the readout. False while nothing has been measured. */
bool ls_wf_source_detail(uint32_t *points, uint32_t *hz_per_point);

/* The C6 view, from the module that has it. All on the UI task. pump pushes
   its rows itself, as LS_WF_OWNER_C6, and is false with nothing on the air
   (reason says why, static text). gain(-1) only asks. Any but start, pump
   and stop may be NULL. */
typedef struct {
    bool (*start)(ls_wf_view_t view, uint32_t lo_hz, uint32_t hi_hz, const char **why);
    bool (*pump)(void);
    void (*stop)(void);
    void (*view_get)(ls_wf_view_t *view, uint32_t *lo_hz, uint32_t *hi_hz);
    int  (*spans)(uint32_t *hz, int max);
    int  (*limits)(uint32_t (*lohi)[2], int max);
    int  (*gain)(int step);
    bool (*detail)(uint32_t *points, uint32_t *hz_per_point);
    const char *(*reason)(void);
} ls_wf_c6_ops_t;
/* NULL takes it away again, before the module goes: a running view stops. */
void ls_wf_source_c6_register(const ls_wf_c6_ops_t *ops);
int  ls_wf_source_c6_gain(int step);

/* FM's dongle at its full rate, from the module that has it: live views wider
   than FM's own 256 kHz, and the sweep. FM lets go of the dongle for as long
   and has it back after. All on the UI task; none of them waits. */
typedef struct {
    float db[LS_WF_BINS_MAX];            /* LR_CHIP_WF_EMPTY where nothing was measured yet */
    int n;
    uint32_t lo, hi, row_us, points;
    bool done;                           /* else the row as far as it is */
    const char *note;
} ls_wf_rtl_row_t;
typedef struct {
    /* What to show: every pump says it again. Gain in tenths, 0 automatic. */
    bool (*want)(uint32_t lo_hz, uint32_t hi_hz, int cols, int gain_tenths);
    int  (*row)(ls_wf_rtl_row_t *row);   /* 1 one, 0 none yet, -1 not running, and note says why */
    void (*stop)(void);
    int  (*status)(char *buf, int n);
} ls_wf_rtl_ops_t;
void ls_wf_source_rtl_register(const ls_wf_rtl_ops_t *ops);
/* Back from a wide view to FM's own, to hear it. */
void ls_wf_source_listen(void);

void        ls_wf_source_select(ls_wf_src_t src);
/* AUTO follows a running receiver, or LR IQ when no SDR is fitted. */
ls_wf_src_t ls_wf_source_get(void);

/* The short name of a source, for a chip or a label. Never NULL. */
const char *ls_wf_source_label(ls_wf_src_t src);

const char *ls_wf_source_blocked(ls_wf_src_t src);

/* Start whatever this source needs, and select it. */

bool ls_wf_source_start(ls_wf_src_t src);
void ls_wf_source_sdr(ls_rsel_radio_t radio);
bool ls_wf_source_wide_sdr(void);
bool ls_wf_source_sdr_lent(void);          /* FALLS runs a receiver on a dongle of its own choice */

/* WHERE to point the radio, which is a different question per radio. */

int         ls_wf_preset_count(ls_wf_src_t src);

/* Valid until the next call - the picker copies what it is given. */
const char *ls_wf_preset_label(ls_wf_src_t src, int i);
const char *ls_wf_preset_detail(ls_wf_src_t src, int i);

/* Point the radio at preset `i`. False when there is no such preset. */
bool        ls_wf_preset_apply(ls_wf_src_t src, int i);
void        ls_wf_fm_sweep(bool on);

/* What the radio is pointed at now, for a button face. Never NULL. */
const char *ls_wf_preset_current(ls_wf_src_t src);

/* Why the list is empty, or NULL when it is not. */
const char *ls_wf_preset_none(ls_wf_src_t src);

/* The band a LoRa sweep covers. Defaults to the 902-928 MHz ISM
   band this board's mesh lives in; the console can move it anywhere the part
   tunes, which is 150 to 960 MHz. */
/* LR WIDE SPAN: while the LR session runs its wide route, LR I/Q rows show
   the whole 576 kHz around the LO, the channel marked 144 kHz above the
   middle, instead of the 125 kHz channel. Narrow runs keep the channel view.
   Saved by the LR FRONT END row (settings_set_lr_span), applied here. */
void ls_wf_source_lr_span(bool on);
bool ls_wf_source_lr_span_get(void);
/* What ls_wf_set_zoomer is given: the source in use looks `factor` times closer
   round `hz`. False where it has nothing finer. */
bool ls_wf_source_zoom(ls_wf_owner_t owner, unsigned factor, uint32_t hz);
/* The standalone LR view from the radio's own FFT (on by default where the
   firmware has it); off uses the I/Q session. A program verification error
   waits for an explicit restart or a new view. */
void ls_wf_source_lr_chip(bool on);
bool ls_wf_source_lr_chip_get(void);
/* App-specific narrow view; cleared on release. Zero follows the radio. */
void ls_wf_source_view(uint32_t center_hz);
void ls_wf_source_lora_band(uint32_t min_hz, uint32_t max_hz);
void ls_wf_source_lora_band_get(uint32_t *min_hz, uint32_t *max_hz);

typedef enum {
    LS_WF_IDLE_NONE, LS_WF_IDLE_STARTING, LS_WF_IDLE_BUSY,
    LS_WF_IDLE_WAITING, LS_WF_IDLE_FAILED, LS_WF_IDLE_CHIP_FAILED
} ls_wf_idle_t;
ls_wf_idle_t ls_wf_source_idle(void);
const char *ls_wf_source_idle_reason(void);

/* The `wf` console's two WFSRC lines into buf (snprintf rules; returns the
   length it wanted). A NULL reason - no pump has set one, the waterfall has
   not run this boot - reads "-": %s of a NULL faults on the P4's newlib. */
size_t ls_wf_source_format_status(char *buf, size_t n, uint32_t stops, uint32_t row_ms,
                                  uint32_t pumps, uint32_t asks, uint32_t granted,
                                  const char *reason);
/* The same with this boot's counters and idle reason. */
/* UI task. Full sweep passes through the last completed row and its uptime. */
uint32_t ls_wf_source_visits(uint32_t *last_ms);
size_t ls_wf_source_status(char *buf, size_t n);

/* The LORA source here is the Meshnology W16 on the USB port, by its own
   survey (w16_spec.h): a board with no LoRa radio of its own. */
bool ls_wf_source_w16(void);
void ls_wf_source_w16_use(bool on);   /* sweep with it although the board has a radio */

/* Name of the source actually feeding right now, which under AUTO is not
   necessarily the one that was selected. "none" when nothing is. */
const char *ls_wf_source_name(void);
const char *ls_wf_source_progress(void);

/* Enable the feed if needed, read one frame, push it. Call once per frame
   from a screen that is drawing a waterfall. */
void ls_wf_source_pump(void);

/* Turn the feed off. A spectrum nobody is looking at costs FFTs and PSRAM
   bandwidth on the path already competing for it, so leaving is not
   optional. */
bool ls_wf_owns_iq(void);
void ls_wf_source_release(void);
bool ls_wf_source_close_pending(void);
bool ls_wf_source_finish_close(void);   /* receiver worker only */
/* Yield a chip FFT or RSSI sweep for a direct LR listen. */
bool ls_wf_source_yield_lr_sweep(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_WF_SOURCE_H */
