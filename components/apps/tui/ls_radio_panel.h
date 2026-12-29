#ifndef LS_RADIO_PANEL_H
#define LS_RADIO_PANEL_H
/* Shared receiver glass, frequency entry and touch control deck. */
#include "ls_tui_ui.h"
#include "iq_app_control.h"

typedef struct {
    bool lists, scan_choice;
    int selected, focus, slot;
    tui_rect list_area, previous, next;
    int visible[64], count, first;
    ls_btn_t buttons[6];
    int nbuttons;            /* how many of buttons[] the bar shows */
    char notice[64];
} ls_radio_panel_t;

typedef struct {
    bool fm;
    uint32_t frequency, standby;
    const char *mode;
    ls_iq_control_status_t receiver;
    float power;
    /* Quieting, 0 hiss to 1 fully quiet, and where the squelch opens on the
       same travel. The panel draws the meter and the gate from these so it
       stays a view and does not reach into any one receiver's state. */
    int   volume;
    float signal;
    float gate;
    bool  squelch_open;
    bool  has_squelch;
    /* A reading with no squelch behind it (data decoders): the
       meter and the trace still show it. */
    bool  has_signal;
    uint16_t tone_required;
    char detail[4][64];
    /* How this screen sets the two things you reach for while a scan runs.
       The panel is still a view: it reads volume and the gate from the fields
       above and hands a new value back through these, so it never learns
       which receiver it is driving. NULL leaves that control inert and drawn
       as unavailable - which is what a screen with no squelch wants. */
    void (*set_volume_pct)(int pct);
    void (*set_squelch_pct)(int pct);
    /* The same two while a finger is still dragging their travel: apply now,
       save nothing - the setter above runs once, when it lets go. NULL: the
       card follows the finger and the setter applies it at the lift. */
    void (*preview_volume_pct)(int pct);
    void (*preview_squelch_pct)(int pct);
    /* The receiver's radio job (ls_rsel_job_t), so the glass says NO
       RTL-SDR, with a tap onto the LoRa chip, when that is why it is
       offline (ls_radio_select.h). Unset: RECEIVER OFFLINE as before. */
    bool sdr_job_set;
    int  sdr_job;
} ls_radio_view_t;

void ls_radio_panel_draw(ls_radio_panel_t *, const ls_radio_view_t *, tui_surface *, tui_rect);
/* Shared block digits for counters and receiver frequencies; digits and dot only. */
void ls_radio_digits_draw(tui_surface *, tui_rect, int row, const char *text, uint8_t attr);
void ls_radio_frequency_draw(tui_surface *, tui_rect, int row, uint32_t hz,
                             uint8_t attr);
char ls_radio_panel_key(ls_radio_panel_t *, const ls_radio_view_t *, ls_tk_t, char);
char ls_radio_panel_touch(ls_radio_panel_t *, const ls_radio_view_t *, int, int);

/* Where the deck's controls landed in the last draw, so a test can press them
   the way a thumb does rather than guess at a screenshot - the same service
   ls_btn_rect_slot gives for the button bar.

   `card` is the deck card in draw order, or LS_RADIO_CARD_GATE for the
   squelch slider under the meter. `part` is which piece of it. Answers false
   when that control was not drawn, which is itself worth asserting: a pane
   too small for a card must say so rather than hide a live target. */
/* THE SHARED FACE.

   The scanner's glass and deck are drawn with these four, and so is P25's
   receiver page, so the two screens are one instrument rather than two houses
   with similar wallpaper. They are drawing only: no state is kept here, and
   every hit rect is handed back to the caller, which owns it. */

/* A ruled frame, heavier than a panel outline, with its title on the rule. */
void ls_radio_bezel(tui_surface *sf, tui_rect r, const char *title);

/* An annunciator: a lit field with a word on it. Answers where the next one
   starts, so a rail of them is a fold of calls. */
int ls_radio_chip(tui_surface *sf, tui_rect box, int x, int y, const char *text,
                  bool on, uint8_t hue);

/* A VFD bargraph: thin lit filaments every other column, green through amber
   to red, `rows` tall. `peak` >= 0 marks a held peak in white. Lines, not
   slabs - a filled block reads as one shape instead of a measurement. */
void ls_radio_bargraph(tui_surface *sf, tui_rect box, int x, int y, int w,
                       int rows, float frac, float peak);

/* One control: its label and bracketed number on the header row, the travel
   under it with a key at each end. The caller fills everything
   above `down` and reads the four rects back out.

   THE TRAVEL AND THE NUMBER ARE DIFFERENT TARGETS. `bar` sets the value at
   the column pressed; `value_rect` is the only one that opens exact entry.
   They never overlap, and `bar` is empty when the control cannot be given a
   value outright - a slider that cannot set must not be drawn as one. */
typedef struct {
    const char *label;
    const char *value;
    float       frac;        /* 0..1, where the travel sits                 */
    uint8_t     hue;
    bool        live;        /* false: drawn unavailable, no target at all  */
    bool        settable;    /* false: steps only, no travel to press       */
    char        key_down, key_up; /* optional VFO header shortcut badge */
    bool        flash_down, flash_up;   /* key lit by a tap, caller's timer */
    tui_rect    down, up, value_rect, bar;   /* out */
} ls_radio_card_t;
void ls_radio_card_draw(tui_surface *sf, tui_rect box, ls_radio_card_t *card);
/* Shared N/K/H/X scanner actions; true when handled. */
bool ls_radio_scan_key(int key);
/* VFO style: value in title, travel below between - and +. */
void ls_radio_vfo_card_draw(tui_surface *sf, tui_rect box, ls_radio_card_t *card);
/* VFO only: +/- step, the bar is a slider (BAR), the title value opens exact
   entry (VALUE). Returns LS_RADIO_PART_DOWN/UP/BAR/VALUE, or -1 for a miss. */
int ls_radio_vfo_card_hit(tui_rect down, tui_rect up, tui_rect value,
                         tui_rect bar, int col, int row);
/* The fill a tap at `col` on a VFO card's bar asks for, 0..1. */
float ls_radio_vfo_card_bar_frac(tui_rect bar, int col);

/* LEVELS: volume, gain, squelch and the like, one control for every page.

   Tall panes get a card a level. Sideways, and in any pane too short for
   cards, the levels are names with their values and there is ONE slider, for
   the name that is lit: long enough for a finger, with a small - and + at
   its ends. A tap on another name gives it the slider, and so does a level
   that is changed any other way (a key, a knob, a phone). A tap on the lit
   name is VALUE, exact entry.

   Sideways with a keyboard fitted the - and + are not drawn and the strip is
   two rows: ls_tui_real_keys() is asked every frame, so plugging one in or
   out changes the page at once. A page leaves out its own on-screen copies
   of real keys (KEYBOARD, step, mode) on the same answer.

   The cards' rects come back as from ls_radio_vfo_card_draw and are hit with
   ls_radio_vfo_card_hit; the ones that are not lit have empty rects. Ask
   ls_levels_pick first. */
#define LS_LEVELS_MAX 4
typedef struct {
    int8_t   sel;                       /* the level that has the slider */
    bool     seen;
    float    was[LS_LEVELS_MAX];        /* slider positions last drawn */
    tui_rect name[LS_LEVELS_MAX];
} ls_levels_t;
/* The rows it wants in a pane this wide; more are welcome upright (cards). */
int  ls_levels_rows(int w);
void ls_levels_draw(ls_levels_t *s, tui_surface *sf, tui_rect a, ls_radio_card_t *c, int n);
bool ls_levels_pick(ls_levels_t *s, int col, int row);
/* Sideways with a keyboard: keys on the glass that it has too are not drawn. */
bool ls_tui_real_keys(void);

#define LS_RADIO_CARD_GATE (-1)
/* DOWN and UP step; BAR is the travel, which sets the value at the column
   pressed; VALUE is the bracketed number, the only thing that opens exact
   entry. BAR and VALUE never overlap - a slider that also types is a slider
   you cannot trust. */
enum { LS_RADIO_PART_DOWN = 0, LS_RADIO_PART_UP, LS_RADIO_PART_VALUE,
       LS_RADIO_PART_BAR };
bool ls_radio_panel_control_rect(int card, int part, int *x, int *y, int *w, int *h);

/* THE FREQUENCY KEYPAD: FM's VFO keypad, shared so every receiver that tunes
   inline draws the same keys. It replaces the caller's controls area (never a
   popup); the caller owns the entry text and the rects handed back. */
void ls_freq_key_draw(tui_surface *sf, tui_rect k, const char *cap, char badge,
                      uint8_t hue, bool strong);
void ls_freq_pad_draw(tui_surface *sf, tui_rect area, const char *entry,
                      bool invalid, uint32_t blink, tui_rect keys[12],
                      tui_rect actions[3]);
/* '0'-'9' '.', 'd' delete, 'c' clear, 'x' cancel, 't' tune; 0 for a miss. */
char ls_freq_pad_hit(const tui_rect keys[12], const tui_rect actions[3],
                     int col, int row);
void ls_freq_entry_add(char *entry, size_t cap, char c);
void ls_freq_entry_delete(char *entry);
bool ls_freq_entry_hz(const char *entry, uint32_t *out);
/* The same with its own floor: FM takes HF down to 500 kHz. */
bool ls_freq_entry_hz_min(const char *entry, uint32_t min_hz, uint32_t *out);
void ls_radio_filament(tui_surface *, tui_rect, int x, int y, int rows, uint8_t hue);

/* Receiver glass: fixed per-screen state, no acquisition or allocation.
   Put instances in PSRAM; motion only follows a frequency or mode change. */
#define LS_RADIO_TRACE_N 112
typedef struct {
    uint32_t dial_hz, dial_target;
    int dial_frames, wipe_frames, mode;
    bool mode_known;
    uint8_t trace[LS_RADIO_TRACE_N];
    int trace_head, trace_n;
    float hold;
} ls_radio_glass_t;
uint32_t ls_radio_glass_tick(ls_radio_glass_t *, uint32_t hz);
void ls_radio_glass_bezel(tui_surface *, tui_rect, const char *title);
int ls_radio_glass_chip(tui_surface *, tui_rect, int x, int y,
                        const char *text, bool on, uint8_t hue);
typedef struct { const char *text; bool on; uint8_t hue; } ls_radio_chip_t;
/* Left chips fold from x; optional right chips retain fixed positions. */
void ls_radio_glass_rail(tui_surface *, tui_rect, int x, int y, int width,
                         const ls_radio_chip_t *left, int left_n,
                         const ls_radio_chip_t *right, int right_n);
/* Starts below the chip rail; returns the first row below the figures. */
int ls_radio_glass_frequency(ls_radio_glass_t *, tui_surface *, tui_rect,
                             int y, uint32_t hz, const char *entry,
                             uint32_t blink, bool wide);
/* The block figures are this many rows tall. */
#define LS_RADIO_FIG_H 5
/* The same, with the blank row over the figures optional: without it five
   rows hold them, which is what lets a short landscape glass have them. */
int ls_radio_glass_figures(ls_radio_glass_t *, tui_surface *, tui_rect,
                           int y, uint32_t hz, const char *entry,
                           uint32_t blink, bool wide, bool gap);
/* The block figures alone, for a number that is not a frequency. */
int ls_radio_glass_number_w(const char *s, int xs);
void ls_radio_glass_number(tui_surface *, tui_rect, int x, int y,
                           const char *s, int xs, uint8_t lit, const char *pad);
void ls_radio_glass_wipe(ls_radio_glass_t *, tui_surface *, tui_rect, int first_y, int end_y, int mode);
/* The same, shading only blank cells: for a page change, behind its text. */
void ls_radio_glass_wipe_behind(ls_radio_glass_t *, tui_surface *, tui_rect, int first_y, int end_y, int mode);
void ls_radio_glass_sample(ls_radio_glass_t *, float signal);
void ls_radio_glass_trace(const ls_radio_glass_t *, tui_surface *, tui_rect,
                          int x, int y, int w, int h, float threshold);
void ls_radio_glass_meter(ls_radio_glass_t *, tui_surface *, tui_rect,
                          int x, int y, int w, int rows, float signal,
                          bool available, bool open, bool gate_row,
                          float threshold, const char *gate_label);

/* Shared VFO TUNE/SCAN card: fixed hit storage belongs in PSRAM. */
typedef struct {
    uint32_t (*step)(void);
    uint32_t (*frequency)(void);
    void (*cycle)(void);
    bool (*tune)(int direction);
    void (*seek)(int direction);
    tui_rect keys[5];
} ls_radio_tune_t;
void ls_radio_tune_draw(ls_radio_tune_t *, tui_surface *, tui_rect);
int ls_radio_tune_hit(const ls_radio_tune_t *, int col, int row);
bool ls_radio_tune_touch(ls_radio_tune_t *, int col, int row);
bool ls_radio_tune_key(ls_radio_tune_t *, ls_tk_t, char);
uint32_t ls_radio_tune_step_next(uint32_t hz);
void ls_radio_tune_step_label(uint32_t hz, char *out, size_t n);

#endif
