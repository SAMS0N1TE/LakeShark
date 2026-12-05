/* DISSECT panes: the parts the handheld pages and the desk window are both
 * made of. Each draws inside the box it is given and keeps where its pieces
 * landed, so the next tap or click finds them again. Layout, keys and the
 * pointer stay with the front ends (ds_hand.c, ds_desk.c).
 */
#ifndef DS_PANE_H
#define DS_PANE_H

#include "ds_ui.h"
#include "lap_scroll.h"

typedef struct { int x, y, w, h; } ds_box_t;
bool ds_in(const ds_box_t *b, int col, int row);
/* Two centred lines for an empty pane: what is missing, and the way on. */
void pane_empty(int x, int y, int w, int h, const char *what, const char *how);
/* The same with a colour picture over the words: kind 0 a waveform
   (SIGNAL), 1 bit rows in field colours (BITS), 2 a sender (SEND). */
void pane_empty_art(int x, int y, int w, int h, int kind, const char *what, const char *how);

/* ---- LISTEN ---------------------------------------------------------------- */

const char *pane_listen_state(void);    /* "LISTENING", "OFF", "NO RADIO", ... */
/* The receiver's glass: radio and state on the bezel, the frequency, the
   annunciators, the waterfall or the spectrum (ui_prefs.live), the level
   against the trigger, the last minute of bursts. */
void pane_glass(int x, int y, int w, int h);
/* True when col, row is on the glass's waterfall or spectrum. */
bool pane_glass_live_hit(int col, int row);

typedef struct { ds_box_t rows; int top; lap_scroll_t drag; } pane_list_t;
/* The captures, newest first, in a box titled CAPTURES n drawn in frame. */
void pane_captures(pane_list_t *L, int x, int y, int w, int h, uint8_t frame);
/* The capture under col, row; -1 an empty row of the list, -2 not the list. */
int  pane_captures_hit(const pane_list_t *L, int col, int row);

/* ---- SIGNAL ---------------------------------------------------------------- */

/* The trace's window on capture c (whole when not zoomed). */
void sig_window(const ds_cap_t *c, uint32_t *first, uint32_t *last);
/* ZOOM: whole capture, the message, a quarter of it, a sixteenth, whole. */
void sig_zoom_step(void);
void sig_zoom_to(uint32_t first, uint32_t last);
/* The wheel: in (dir < 0) or out around sample pair, which stays put. */
void sig_zoom_wheel(uint32_t pair, int dir);
/* Move the window by cells of a trace width cells wide. */
void sig_pan(int cells, int width);

typedef struct { ds_box_t trace, bar; } pane_trace_t;
/* The trace (trace_rows), its bits under it, and where the window sits in
   the whole capture: trace_rows + 2 rows. */
void pane_trace(pane_trace_t *T, int x, int y, int w, int trace_rows);
uint32_t pane_trace_pair(const pane_trace_t *T, int col);
int  pane_trace_msg(const pane_trace_t *T, int col);    /* message under col, -1 */
/* Sample pair the window bar's column stands for. */
uint32_t pane_bar_pair(const pane_trace_t *T, int col);
const char *pane_trace_title(void);     /* "ENVELOPE  0 .. 12.4ms" */
/* "#7 garage 433.9200 OOK 2400  64 bits 3 msg" on one row. */
void pane_signal_title(int x, int y, int w);
/* What was measured; grid: aligned columns, else it flows. Rows used. */
int  pane_estimate(const ds_cap_t *c, int x, int y, int w, int h, bool grid);

typedef struct {
    ds_box_t rows;
    bool chips;
    int n;
    int16_t cx[DS_MSG_MAX], cy[DS_MSG_MAX], cw[DS_MSG_MAX];
} pane_msgs_t;
/* The messages of c: a row each, or chips that flow. */
void pane_messages(pane_msgs_t *M, const ds_cap_t *c, int x, int y, int w, int h, bool chips);
int  pane_messages_hit(const pane_msgs_t *M, int col, int row);  /* message, -1 */

/* ---- the protocol table ---------------------------------------------------- */

typedef struct {
    ds_box_t rows;              /* the message rows, labels and checks included */
    ds_box_t bits;              /* the bit cells */
    int band_y, lab;
    bool still;                 /* no finger scrolling: the desk drags over bits instead */
    lap_scroll_t drag;
} pane_table_t;
/* "garage OOK 2400 manchester 12 rows 5 fields" */
void pane_table_title(int x, int y, int w);
/* The field band, then a row a message, aligned and coloured by field;
   a field being marked (ui_at.anchor) lit. */
void pane_table(pane_table_t *T, int x, int y, int w, int h);
/* The field under the cursor, in words. */
void pane_field_line(int x, int y, int w);
/* A field's value as its `show` says (hex, decimal, bits, text); value is
   the number, read with the field's byte order, for decimal. */
void field_text(const lap_sig_field_t *fd, const uint8_t *bits, uint32_t n, uint64_t value, char *out, size_t cap);
/* Every field of the picked row: name, bits, value; the picked field lit.
   Tapping a line picks that field (pane_row_fields_hit). */
void pane_row_fields(int x, int y, int w, int h);
int  pane_row_fields_hit(int col, int row);     /* field, -1 */
/* The picked row as a hex dump: offset, bytes in their field's colour, and
   the text they spell. Rows used. */
int  pane_row_bytes(int x, int y, int w, int h);
/* A click on the table: its row and aligned bit (-1 off the bits). */
bool pane_table_hit(const pane_table_t *T, int col, int row, int *r, int32_t *bit);
/* A click on the band: the field, -1 none there, -2 not the band. */
int  pane_band_hit(const pane_table_t *T, int col, int row);
/* The aligned bit under col of the table's bit cells, clamped. */
int32_t pane_table_bit(const pane_table_t *T, int col);

void tbl_move(int drow, int dbits);
void tbl_pick(int r, int32_t bit);      /* row r, cursor at bit (-1 keeps it) */
/* FIELD: picks the field under the cursor, its type when picked again, or
   starts marking a new one; the second press makes it. */
void tbl_field_key(void);
void tbl_make_field(int32_t from, int32_t to);  /* aligned bits, either order */
int  tbl_field_at_cursor(void);

/* ---- SEND ------------------------------------------------------------------ */

const ds_proto_t *send_proto(void);     /* protocol of the message being edited */
bool send_numeric(const lap_sig_field_t *f);
void send_field_text(const ds_proto_t *p, int f, char *out, size_t cap);
void send_field_step(int f, int d);
bool send_busy(void);
void send_go(void);                     /* SEND, or CANCEL while on the air */
bool send_edit_row(void);               /* edit the table's picked row */
void pane_edit_title(int x, int y, int w);
/* The bits as they will go, edits lit, in the picked view; then, when the
   rest fits, the same bits one by one (or in hex when bits is the view).
   Rows used. */
int  pane_edit_bits(int x, int y, int w, int hmax);
/* The fields the edit changed, heard value then the one to send; rows used
   (none when nothing changed). */
int  pane_edit_changes(int x, int y, int w, int hmax);
void pane_tx_line(int x, int y, int w);
/* What was sent and what the second radio heard. */
void pane_verdict(int x, int y, int w, int h);
/* What goes on the air, from the message itself: its fields as a strip, the
   first bits as a level trace, the tones (FSK) or carrier. A box h tall;
   parts drop off from the bottom when it is short. */
void pane_air(int x, int y, int w, int h);

#endif /* DS_PANE_H */
