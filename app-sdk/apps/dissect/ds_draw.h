/* DISSECT drawing parts both front ends use: inks by meaning, numbers as
 * text, the burst trace, the bit rows of the protocol table, the spectrum,
 * the level meter and the activity strip. Drawing calls work inside draw().
 */
#ifndef DS_DRAW_H
#define DS_DRAW_H

#include "ds_core.h"
#include "lakeshark_ui.h"

#define DS_A(fg)    LAP_ATTR((fg), LAP_BLACK)
#define DS_INV(bg)  LAP_ATTR(LAP_BLACK, (bg))
#define DS_TEXT     DS_A(LAP_WHITE | LAP_BRIGHT)
#define DS_DIM      DS_A(LAP_WHITE)
#define DS_FAINT    DS_A(LAP_BLACK | LAP_BRIGHT)
#define DS_FRAME    DS_A(LAP_CYAN)
#define DS_LIVE     DS_A(LAP_GREEN | LAP_BRIGHT)
#define DS_VALUE    DS_A(LAP_YELLOW | LAP_BRIGHT)
#define DS_WARN     DS_A(LAP_YELLOW | LAP_BRIGHT)
#define DS_ALARM    DS_A(LAP_RED | LAP_BRIGHT)
#define DS_GOOD     DS_A(LAP_GREEN | LAP_BRIGHT)
#define DS_CURSOR   LAP_ATTR(LAP_BLACK, LAP_WHITE | LAP_BRIGHT)
#define DS_EDITED   LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT)
#define DS_PICKED   LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE)

enum { DS_VIEW_HEX = 0, DS_VIEW_BIT, DS_VIEW_ASC, DS_VIEWS };

/* Signal views (ui_prefs.trace), the way URH's Analog, Demodulated and
   Spectrogram views go: the three lap_sig traces, then raw I/Q and the
   burst's own waterfall. Stepped in the order I/Q, ENVELOPE, FREQUENCY,
   DEMOD, WATERFALL. */
enum {
    DS_TR_ENV = LAP_SIG_TRACE_ENV, DS_TR_FREQ = LAP_SIG_TRACE_FREQ, DS_TR_DEMOD = LAP_SIG_TRACE_DEMOD,
    DS_TR_IQ, DS_TR_WF, DS_TR_LAST = DS_TR_WF,
};
const char *ds_trace_name(int kind);    /* "I/Q", "ENVELOPE", "FREQUENCY", "DEMOD", "WATERFALL" */
int ds_trace_step(int kind, int dir);   /* the next (+1) or previous (-1) view */
/* How a waterfall is drawn (ui_prefs.wf): the board's pixel rendering, or
   colour dots that also work over a text-only terminal. */
enum { DS_WF_HQ = 0, DS_WF_DOTS };
const char *ds_wf_name(int style);      /* "HQ", "DOTS" */

/* ---- inks and names ------------------------------------------------------ */

uint8_t ds_field_ink(uint8_t type);     /* colour (fg only) of a field type, white unlabelled */
uint8_t ds_mod_ink(uint8_t mod);        /* OOK amber, FSK cyan, ASK magenta, PSK blue, chirp green */
const char *ds_mod_name(uint8_t mod);   /* "OOK" .. "CHIRP", "?" */
uint8_t ds_note_ink(uint8_t level);     /* DS_NOTE_* -> attr */
const char *ds_view_name(int view);     /* "HEX", "BITS", "ASCII" */
const char *ds_stage_name(uint8_t stage);
const char *ds_field_label(const ds_proto_t *p, int f);  /* its own name, else the type's */

/* ---- text ---------------------------------------------------------------- */

/* printf clipped to w cells at x, y; returns the cells drawn. */
int  ds_put(int x, int y, int w, uint8_t attr, const char *fmt, ...);
/* The same, right aligned so the text ends at column xr - 1. */
int  ds_put_r(int xr, int y, int w, uint8_t attr, const char *fmt, ...);
/* Numbers as text, from a small ring of buffers (valid for a few calls). */
const char *ds_mhz(uint64_t hz);        /* "433.9200" */
const char *ds_baud(float baud);        /* "9600", "38.4k", "100k" */
const char *ds_hzs(float hz, bool sign);/* "+3.1k", "24.8k", "950" */
const char *ds_dur(uint32_t pairs, uint32_t rate_hz);   /* "12.4ms", "1.20s" */
const char *ds_db(int16_t tenths);      /* "-41.5" */
/* One list line for capture i: "#7 12:04:31 OOK  2400  64b -41", fitted to w. */
const char *ds_cap_line(int i, int w);

/* ---- pictures ------------------------------------------------------------- */

/* The DISSECT mark: the name, then the newest capture's envelope in braille
   across the rest of w (one row). Flat when there is none yet. */
void ds_mark(int x, int y, int w);
/* Capture c between pairs first and last in the box x, y, w, h, in braille:
   each column's min and max as a bright outline over a dotted fill, so a
   dense burst still reads as a shape. kind DS_TR_ENV / _FREQ / _DEMOD /
   _IQ (DS_TR_WF goes to ds_waterfall). Inks by meaning: ENVELOPE in the
   ink of the field each sample belongs to (preamble, sync, data ...),
   FREQUENCY above the centre in cyan (1) and below in magenta (0), DEMOD
   the demodulated values faint with the sliced bits drawn over them in
   their fields' inks, I/Q as an I lane (cyan) over a Q lane (magenta).
   Message hi is bright, the others plain, noise faint; FREQUENCY and DEMOD
   draw the slicer threshold as a red dotted line. */
void ds_trace(int x, int y, int w, int h, int c, uint32_t first, uint32_t last, int kind, int hi);
/* Capture c's waterfall between pairs first and last: time across like the
   traces, frequency up with the capture's centre in the middle, the
   strongest bins hottest. style DS_WF_HQ draws pixels (lap_image) on a
   smooth ramp of the board's HEAT colours; DS_WF_DOTS draws colour dots
   (lap_dots) in the board waterfall's 16 HEAT steps. Worked out a slice a
   frame; when the window moves, what was worked out moves with it. */
void ds_waterfall(int x, int y, int w, int h, int c, uint32_t first, uint32_t last, int style);
/* The columns it works out for a box w cells wide: a window that moves by
   whole ones keeps what is already drawn. */
int  ds_waterfall_cols(int w, int style);
/* The listening waterfall. ds_live_push hands it each new spectrum line
   (dB, low frequency first); ds_live_waterfall draws the history newest on
   top: HQ through the board's own waterfall instrument (its palettes,
   contrast and pixel rendering, set under its display settings), DOTS in
   colour dots. */
void ds_live_push(const float *db, int bins, uint64_t center_hz, uint32_t span_hz, float lo_db, float hi_db);
void ds_live_waterfall(int x, int y, int w, int h, int style);
/* Frees the waterfalls' buffers (leave). */
void ds_view_free(void);
/* The raw bits under a trace row, each at its sample position, when they
   are at least a cell apart; otherwise a tick a message. */
void ds_bit_ruler(int x, int y, int w, int c, uint32_t first, uint32_t last, int hi);
/* The spectrum in braille between lo_db and hi_db, each row in the heat of
   its height; top (NULL: none) hangs a dot where each bin was loudest, and
   the trigger is a dotted magenta line. */
void ds_draw_spectrum(int x, int y, int w, int h, const float *db, const float *top, int bins, float lo_db, float hi_db,
                 float trig_db);
/* The whole of capture c small, the fields in their inks: pairs a..b lit
   between two posts, the rest faint. False when it has no samples. */
bool ds_shape(int x, int y, int w, int h, int c, uint32_t a, uint32_t b);
/* How long the pulses are: us[] in microseconds, + high and - low, heaped
   by width in a lane each, over a scale in symbols (sym_us, 0 unknown).
   most is where the scale ends (ds_heaps_span). high_low: the lanes are HIGH
   and LOW, else 1 and 0. */
void ds_heaps(int x, int y, int w, int h, const int32_t *us, int n, int32_t most, float sym_us, bool high_low);
int32_t ds_heaps_span(const int32_t *us, int n);
/* Which bits move: moved[b] of `of` rows differ at aligned bit b, a bar a
   bit in its field's ink across the whole width; cursor -1 none. */
void ds_moves(int x, int y, int w, int h, const uint16_t *moved, uint32_t n, int of, const ds_proto_t *p, uint32_t align,
              int32_t cursor);
/* One-row meter: [====|=====>----:------] floor '|', trigger ':', level '>'. */
void ds_level_meter(int x, int y, int w, const lap_burst_status_t *st, int16_t trig_tenths);
/* The captures of the last span_ms as spikes by peak level, newest at the
   right; the selection marked. */
void ds_activity(int x, int y, int w, int h, uint32_t span_ms);

/* ---- bits ----------------------------------------------------------------- */

typedef struct {
    int view;                   /* DS_VIEW_* */
    uint32_t col0;              /* first aligned bit shown */
    int32_t cursor;             /* aligned bit under the cursor, -1 none */
    const uint8_t *diff;        /* aligned columns that differ from the reference; NULL: no fading */
    uint32_t ndiff;
    const uint8_t *changed;     /* message bits edited, NULL none */
    uint32_t nchanged;
    int pick;                   /* field drawn picked, -1 none */
    bool marking;               /* aligned bits mark_a..mark_b are being made a field */
    uint32_t mark_a, mark_b;
} ds_bitview_t;
int  ds_bits_per_cell(int view);        /* 1, 4 or 8 */
/* Which field of p covers decoded bit b, or -1. */
int  ds_field_at(const ds_proto_t *p, uint32_t b);
/* One message: bits shifted right by align, each cell in its field's ink
   (unchanged columns faint when v->diff is given). Returns the aligned bit
   just past the last one drawn (n + align when it all fit). */
uint32_t ds_bits_row(int x, int y, int w, const uint8_t *bits, uint32_t n, uint32_t align,
                     const ds_proto_t *p, const ds_bitview_t *v);
/* The field names over the columns, for a table header, at alignment align. */
void ds_field_band(int x, int y, int w, const ds_proto_t *p, uint32_t align, const ds_bitview_t *v);

#endif /* DS_DRAW_H */
