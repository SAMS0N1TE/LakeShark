/* What feeds the waterfall. */

#ifndef LS_WF_SOURCE_H
#define LS_WF_SOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
    LS_WF_SRC__COUNT
} ls_wf_src_t;

void        ls_wf_source_select(ls_wf_src_t src);
/* AUTO follows a running receiver, or LR IQ when no SDR is fitted. */
ls_wf_src_t ls_wf_source_get(void);

/* The short name of a source, for a chip or a label. Never NULL. */
const char *ls_wf_source_label(ls_wf_src_t src);

const char *ls_wf_source_blocked(ls_wf_src_t src);

/* Start whatever this source needs, and select it. */

bool ls_wf_source_start(ls_wf_src_t src);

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
