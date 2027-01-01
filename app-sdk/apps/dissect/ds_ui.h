/* DISSECT front ends: what main.c shares with the handheld screens
 * (ds_hand.c) and the desk window (ds_desk.c).
 */
#ifndef DS_UI_H
#define DS_UI_H

#include "ds_draw.h"

/* Saved with the core's settings (ds_ui_prefs). */
enum { UI_LAYOUT_AUTO = 0, UI_LAYOUT_HAND, UI_LAYOUT_DESK };
enum { PG_LISTEN = 0, PG_SIGNAL, PG_BITS, PG_SEND, PG_FILES, PG_COUNT };

typedef struct { int x, y, w, h; } ds_box_t;
bool ds_in(const ds_box_t *b, int col, int row);

typedef struct {
    uint8_t magic;              /* UI_PREFS_MAGIC when filled */
    uint8_t layout;             /* UI_LAYOUT_* */
    uint8_t view;               /* DS_VIEW_* */
    uint8_t trace;              /* DS_TR_*: the signal view */
    uint8_t diff;               /* fade what matches the reference row */
    uint8_t page;               /* handheld page */
    uint8_t wf;                 /* DS_WF_*: waterfalls in pixels or colour dots */
    uint8_t live;               /* UI_LIVE_*: what the listening pane shows */
    uint8_t sort;               /* PJ_BY_*: FILES */
} ui_prefs_t;
enum { UI_LIVE_WATERFALL = 0, UI_LIVE_SPECTRUM };
#define UI_PREFS_MAGIC 0xD5
ui_prefs_t *ui_prefs(void);

/* What the screens point at, shared so switching layout keeps the place. */
typedef struct {
    int msg;                    /* message of the selected capture, -1 none */
    int row;                    /* protocol table row */
    int32_t cursor;             /* aligned bit in the table, -1 none */
    int field;                  /* picked field of the protocol, -1 none */
    uint32_t col0;              /* first aligned bit shown in the table */
    int top;                    /* first table row shown */
    uint32_t zoom_first, zoom_last;  /* the trace's window, 0/0 = whole capture */
    int card;                   /* SEND page: picked field card */
    int32_t anchor;             /* aligned bit where a new field starts, -1 none */
} ui_focus_t;
extern ui_focus_t ui_at;

/* The layout this frame: true for the desk window layout. */
bool ui_desk(void);

/* Shared actions (main.c). Each opens the board's own list, keypad or text
   box and acts when the owner answers. */
void ui_pick_radio(void);       /* RADIO: listen radio, then a SEND ON row */
void ui_pick_send_radio(void);
void ui_pick_power(void);       /* POWER: the levels the sending radio takes (a numpad has no minus) */
void ui_pick_preset(void);
void ui_type_frequency(void);
void ui_type_gain(void);
void ui_options(void);
void ui_rename_capture(int c);
void ui_rename_protocol(int p);
void ui_name_field(int p, int f);
void ui_field_type(int p, int f);   /* the field's type, from a list */
void ui_type_field_value(int f);    /* SEND: a new value for edit field f */
void ui_pick_coding(int p);
void ui_pick_modulation(int c);
void ui_type_baud(int c);
/* A text box or a yes-or-no question; done gets the answer, and nothing when
   it is turned away. */
void ui_ask(const char *prompt, const char *now, int max, void (*done)(const char *text));
void ui_confirm(const char *question, void (*yes)(void));
bool ui_modal(void);            /* a list, keypad, text box or OPTIONS is up */
void ui_status_line(int x, int y, int w);   /* the core's note, with its way out */
int  ui_trigger_lift(void);     /* tenths of a dB AUTO TRIGGER has added, 0 none */
uint32_t ui_noise_skip(void);   /* us of blips AUTO TRIGGER skips, 0 none */
const char *ui_noise_hint(void);   /* a few words over the glass, or NULL */
uint8_t hand_hue(void);         /* the handheld page's colour (LAP_GREEN ...) */

/* Selection helpers. */
void ui_select_cap(int c);      /* selects, resets message/zoom/cursor */
void ui_step_cap(int d);        /* older (-1) / newer (+1) */
int  ui_cap_proto(void);        /* protocol of the selection, -1 */
/* The row of the protocol table that is capture c message m, or -1. */
int  ui_row_of(int p, int c, int m);

/* Front ends. */
void hand_draw(void);
bool hand_key(lap_key_t key, char ch);
bool hand_touch(int col, int row);
void desk_draw(void);
void desk_signal_view(void);
bool desk_key(lap_key_t key, char ch);
bool desk_touch(int col, int row);

#endif /* DS_UI_H */
