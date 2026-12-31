/* The waterfall. */

#ifndef LS_WATERFALL_H
#define LS_WATERFALL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "ls_tui.h"
#include "ls_tui_screen.h"
#include "ls_pixel_wf.h"

/* History is PSRAM and sized once. 256 bins is more than the widest panel has
   columns, so the display never interpolates upward; 128 rows is about two
   minutes of scroll at the slowest speed. */
/* How many controls the instrument's own bar carries. Named because three
   places size arrays from it and a mismatch between them is a stack write
   past the end, not a layout bug. */
#define LS_WF_BTNS      12

#define LS_WF_BINS_MAX  640      /* a point to a pixel on every upright plot */
#define LS_WF_ROWS_MAX  128
void ls_wf_prepare(int width, int height);
/* Pixels across the plot as last drawn, 0 when it is drawn in cells: how many
   points a source has use for. */
int ls_wf_plot_px(void);

typedef enum {
    LS_WF_OWNER_NONE = 0,
    LS_WF_OWNER_P25,
    LS_WF_OWNER_FM,
    LS_WF_OWNER_REC,
    /* The board's own LoRa radio, swept. A separate owner from the
       dongle's decoders because a claim change is what clears the history,
       and a 26 MHz swept survey and a 240 kHz FFT must never be read as one
       picture - the bins mean different widths and the rows different
       durations. */
    LS_WF_OWNER_LORA,
    LS_WF_OWNER_USER,
    LS_WF_OWNER_C6,       /* the ESP32-C6 receiving (ls_wf_source_c6_register) */
} ls_wf_owner_t;

typedef struct {
    uint32_t center_hz;
    uint32_t span_hz;
    float    floor_db;   /* what 0.0 means, for the readout                */
    float    top_db;     /* what 1.0 means                                 */
    bool     live;       /* source says this row describes the present     */
    const char *note;    /* short caption, e.g. "following voice"          */
    /* How long the source takes to make one row, in ms, when it can
       say; 0 when it cannot. A band sweep can, and it is seconds - see
       stall_after_ms in ls_waterfall.c for what reads it. */
    uint32_t period_ms;
    /* The bins already span floor_db..top_db the way the source means
       them to be seen, so the waterfall draws them through a fixed window
       instead of stretching its own around them. */
    bool     scaled;
    uint8_t  dark;       /* Scaled: the noise is here, 0..255. Colour starts
                            above it, the trace shows what is under it too. */
    bool     full_scale; /* A swept row in dB of full scale, not dBm (the W16). */
    bool     iq;        /* LR IQ levels are dBFS, not swept RSSI in dBm. */
    bool     gap;       /* Retain a capture-gap marker in this history row. */
    /* The tuned channel when it is not the centre (the LR wide span: LO in
       the middle, channel 144 kHz up). The marker lands on it when it first
       appears or moves; 0 leaves the marker alone. */
    uint32_t mark_hz;
    /* The bins are dB over each bin's own floor (ls_floor.h), not levels:
       the readout says "dB" and floor_db..top_db are relative to it. */
    bool     over_floor;
} ls_wf_feed_t;

typedef enum {
    LS_WF_PAL_HEAT = 0,  /* blue -> cyan -> green -> yellow -> white       */
    LS_WF_PAL_ICE,       /* deep blue -> white, calm, good in daylight     */
    LS_WF_PAL_PHOSPHOR,  /* one green, intensity only                      */
    LS_WF_PAL_NEON,      /* magenta -> cyan, the loud one                  */
    LS_WF_PAL__COUNT
} ls_wf_palette_t;

/* How the history is drawn. PIXEL is the panel's own pixels behind image
   cells (ls_pixel_wf.h), one bin to a pixel across and a few pixel rows to a
   history row; where a screen cannot host image cells (another picture owns
   them) it draws as SHADE, the shaded cells. The others are cell looks. */

typedef enum {
    LS_WF_GRAIN_PIXEL = 0,
    LS_WF_GRAIN_SHADE = LS_WF_GRAIN_PIXEL,
    LS_WF_GRAIN_ASCII,
    LS_WF_GRAIN_DENSE,
    LS_WF_GRAIN_BARS,
    /* Pixels again, drawn for looks: a steady scroll at the frame rate, the
       first half of a row blended from the one before, a continuous colour
       map. Never blended across the width: a point has hard edges. Same data
       as PIXEL, never more than one row behind it. */
    LS_WF_GRAIN_SMOOTH,
    LS_WF_GRAIN__COUNT
} ls_wf_grain_t;

typedef struct {
    uint8_t split_pct;   /* spectrum's share of the pane: 0,25,50,75,100   */
    int8_t  ref;         /* shifts the floor, -8..+8 in sixteenths         */
    uint8_t range;       /* contrast window, 4..16 in sixteenths           */
    uint8_t palette;     /* ls_wf_palette_t                                */
    uint8_t avg;         /* rows averaged into one: 1,2,4,8                */
    uint8_t decim;       /* keep one row in N: slows the scroll            */
    bool    peak_hold;   /* spectrum keeps a decaying maximum              */
    uint8_t grain;       /* ls_wf_grain_t: how a history cell is filled    */
    bool    paused;
} ls_wf_cfg_t;

typedef struct {
    uint32_t draw_us;    /* the last ls_wf_draw                            */
    uint32_t worst_us;   /* since the last claim                           */
    uint32_t pushes;     /* rows accepted                                  */
    uint32_t dropped;    /* rows refused: wrong owner, paused, decimated   */
    uint32_t row_ms;     /* mean interval between accepted rows            */
    uint32_t age_ms;     /* since the last accepted row                    */
    int      bins;       /* columns on screen now                          */
    int      rows;       /* history rows on screen now                     */
    int      hist_rows;  /* history rows held                              */
    bool     ready;      /* the PSRAM history exists                       */

    uint8_t  scale_lo, scale_hi, scale_top;

    /* WHAT THE LAST ROW ACTUALLY LOOKED LIKE, as levels rather than as dBm.

       "The waterfall looks wrong" was being settled by reading a character
       dump and forming an opinion, which produced two wrong diagnoses and
       two bad changes in one afternoon. These are the numbers that make it
       a measurement: how many of the sixteen levels the row used, how many
       of its bins landed on the floor (drawn as nothing) and how many
       saturated. A row that is mostly at_floor with two or three levels in
       use IS the "black spots" complaint, and a row spread across a dozen
       levels is a picture whatever anyone thinks of it. */
    uint16_t at_floor;     /* bins rendering at level 0 - blank on screen   */
    uint16_t at_ceiling;   /* bins rendering at level 15 - saturated        */
    uint8_t  levels_used;  /* distinct levels in the row, 0..16             */
    uint8_t  level_lo, level_hi;   /* the extremes actually drawn           */
    uint16_t level_hist[16];       /* bins per level, newest row            */
    /* What the histogram counted: the row AS PUSHED. NOT `bins`, which is
       columns on screen - a source pushes its own bin count and the widget
       resamples. Printing one against the other produced "74 of 50 bins at
       floor", which is not a rounding error, it is two quantities in one
       sentence. */
    uint16_t row_bins;
    /* The pixel picture: updates handed to the panel and pixel lines drawn,
       both since boot, so `tui cost` can give them as rates. */
    uint32_t pix_updates;
    uint32_t pix_lines;
    uint32_t last_push_ms; /* uptime of last accepted row */
} ls_wf_stats_t;

/* Claim the instrument. A different owner clears the history, because two
   sources drawn as one picture is a lie about what was on the air. Cheap
   enough to call every frame; it only does work when the owner changes. */
void ls_wf_claim(ls_wf_owner_t owner, const char *label);
ls_wf_owner_t ls_wf_owner(void);
typedef bool (*ls_wf_tune_fn)(ls_wf_owner_t owner, uint32_t hz);
void ls_wf_set_tuner(ls_wf_tune_fn tuner);
/* A tuner may supply a short refusal reason during its callback. */
void ls_wf_tune_reason(const char *reason);

/* Push one spectrum row, values normalised 0..1 against feed->floor_db and
   feed->top_db. Refused, and counted as dropped, when the caller is not the
   current owner - so a background task cannot corrupt the visible picture. */
void ls_wf_push(ls_wf_owner_t owner, const float *bins, int n,
                const ls_wf_feed_t *feed);
/* Update the spectrum while a sweep is incomplete, without adding history. */
void ls_wf_preview(ls_wf_owner_t owner, const float *bins, int n,
                   const ls_wf_feed_t *feed);

/* The whole instrument: spectrum, waterfall, frequency scale, marker readout
   and the control bar. `area` is everything it may use. */
void ls_wf_draw(tui_surface *sf, tui_rect area);

typedef struct {
    uint32_t dial_hz;
    const char *mode;
    int level_pct;                  /* negative uses the waterfall peak */
    uint8_t level_colour;
    tui_rect *dial_hit;             /* optional keypad target */
} ls_wf_header_t;

void ls_wf_draw_header(tui_surface *sf, tui_rect area, const ls_wf_header_t *header);
/* Frequency already visible in the current header, or zero. */
uint32_t ls_wf_header_frequency(void);
/* FALLS' instrument. On the square, face_keys are the letters of the app
   keys drawn below it. Returns the touchable plot for drag tuning. */
tui_rect ls_wf_draw_falls(tui_surface *sf, tui_rect area, const char *face_keys);
tui_rect ls_wf_draw_falls_header(tui_surface *sf, tui_rect area, const ls_wf_header_t *header);
/* UI frame marker: a full instrument was drawn, rather than a mini preview. */
uint32_t ls_wf_full_draw_sequence(void);
/* Mark an embedded full instrument even when it is showing an idle notice.
   Layout density must not fluctuate with the availability of RF samples. */
void ls_wf_note_full_view(void);

/* A spectrum and waterfall with no chrome and no controls, for a screen that
   wants one among other panels. Same history, same settings. */
tui_rect ls_wf_draw_live(tui_surface *sf, tui_rect area, const ls_wf_header_t *header, bool footer);
void ls_wf_draw_mini(tui_surface *sf, tui_rect area);

/* The palette slot level 0..15 is drawn in, for scale `palette`
   (ls_wf_palette_t), on a dark ground or a light one. The draw asks the
   blitter which ground it has; this is the table itself, so the bench can
   hold the light scales to running from light to dark. */
uint8_t ls_wf_level_colour(int palette, int level, bool light_ground);
/* SMOOTH's continuous colour map for `palette` on the dark ground, the
   screen's own black first: eight stops, for another screen's pixel
   waterfall to read in the same colours as this one. */
int ls_wf_smooth_stops(int palette, ls_pwf_stop_t out[8]);

/* Controls. The key path and the touch path reach the same actions; neither
   is the real one. Both return true when they consumed the input. */
bool ls_wf_key(ls_tk_t key, char ch);

/* The strip's display settings as an OPTIONS list (ls_options.h), each row
   doing what its button does, for a screen where the waterfall is the app. */
struct ls_opt_ctx_s;
const struct ls_opt_ctx_s *ls_wf_options(void);
void ls_wf_clear_hits(void);
bool ls_wf_touch(int col, int row);

/* Marker frequency, or 0 when there is no marker or no known span. */
uint32_t ls_wf_marker_hz(void);

/* Display zoom: 1, 2, 4, and up to 32 where the source zooms for real.
   A zoomer computes a narrower span from its IQ, centred on `hz`, so the
   bins get finer; 1 puts the whole span back. It returns false when this
   owner cannot, and the display then crops its bins instead (to 4x). */
uint8_t ls_wf_zoom(void);
typedef bool (*ls_wf_zoom_fn)(ls_wf_owner_t owner, unsigned factor, uint32_t hz);
void ls_wf_set_zoomer(ls_wf_zoom_fn zoomer);
/* The source can no longer zoom (a sweep started, the radio changed). */
void ls_wf_zoom_drop(void);
/* Another view was asked for: the mark and the drag of the old one are gone. */
void ls_wf_scope_drop(void);

#ifndef ESP_PLATFORM
/* For the host: what the last draw put on the glass, read back from the
   trace's and the picture's own pixels. Columns are pixels from the plot's
   left edge, -1 where there is none. */
typedef struct {
    int box[4], px;              /* the plot in cells, and its width         */
    double left, width;          /* the band across it, Hz                   */
    int bins, trace, fall;       /* points across it; the highest and the brightest column     */
    int dial, mark; uint32_t dial_hz, mark_hz;
    int noise, level;            /* ls_wf_noise_at                           */
    int gaps;                    /* columns the newest line left empty       */
    int lines, stray;            /* lines on the glass, and those whose
                                    brightest column is somewhere else       */
    float peak_db;
} ls_wf_probe_t;
bool ls_wf_probe(ls_wf_probe_t *out);
bool ls_wf_probe_band(ls_wf_probe_t *out);      /* the RECEIVER's own strip, fm_band.c */
#endif

/* How many rows have ever been accepted. */

uint32_t ls_wf_seq(void);

/* The newest row as pushed, 0 to 1 a bin, with the band it covers and its
   ls_wf_seq number: for a screen that draws the feed its own way. False with
   no row, or when `n` is not the row's own bin count. */
bool ls_wf_newest(float *bins, int n, uint32_t *center_hz, uint32_t *span_hz, uint32_t *seq);

/* Set before each interactive RF draw. The pending mark survives a zoom. */
void ls_wf_scope(uint32_t dial, uint32_t step, int bottom);
bool ls_wf_window(uint32_t *left, uint32_t *width);
uint32_t ls_wf_pending(void);
void ls_wf_stats(ls_wf_stats_t *out);

/* Why there is nothing to draw, or NULL when there is. */

const char *ls_wf_idle_reason(void);
const ls_wf_cfg_t *ls_wf_cfg(void);
void ls_wf_cfg_set(const ls_wf_cfg_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* LS_WATERFALL_H */
