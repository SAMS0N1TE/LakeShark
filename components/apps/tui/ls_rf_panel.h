/* The receiver and FALLS build the rows from their live controls. */
#pragma once
#include "ls_tui_ui.h"
#include "ls_tray.h"
uint32_t ls_rf_dial(void);
const char *ls_rf_note(void);
typedef struct {
    const char *label;
    char value[18];
    char id;
    uint8_t split, hue;
    bool on, level, dim;
    uint8_t slot, span;
    tui_rect box;
} ls_rf_key_t;
typedef struct {
    int job, radio, count, index, setting, applied;
    int steps[80];
    int peak, noise, clips, lna, vga, amp, read_step, levelpm, noisepm;
    bool automatic, live;
    uint32_t refresh;
} ls_gain_t;

int ls_gain_text(int job, char *out, size_t size);
bool ls_gain_read(ls_gain_t *g, int job);
void ls_gain_set(ls_gain_t *g, int index, bool save);
const char *ls_gain_command(const char *command);
typedef struct {
    ls_rf_key_t keys[44];
    ls_gain_t gain;
    int64_t repeat, released;
    int origin, preview, dir, shift, center, pixels, finger;
    int travel, release_pixels, release_travel;
    char level_id;
    bool adjusting, has_gain, positioned, more;
    int count, rows, depth, height, first, focus, start, top, bottom;
    ls_tray_grid_t grid;
    uint32_t seen;
    int pages, width, boundary;
    bool enabled, open, moving, turning, changed, settling, lit;
    bool solo;              /* the tray holds the gain alone: the slider has its width */
} ls_rf_panel_t;

void ls_rf_gain(ls_rf_panel_t *p, int job);
void ls_rf_add(ls_rf_panel_t *p, char id, const char *label, const char *value, uint8_t hue, bool on, bool level);
void ls_rf_display(ls_rf_panel_t *p);
void ls_rf_band_display(ls_rf_panel_t *p);
void ls_rf_buttons(ls_btn_t *b, char values[][12]);
void ls_rf_receiver(ls_rf_panel_t *p, bool falls);
void ls_rf_adjust(char id, int dir);
bool ls_rf_owns_bottom(void);
void ls_rf_begin(ls_rf_panel_t *p, tui_rect a, bool enabled, int limit);
typedef void (*ls_rf_action_t)(char id, int dir);
void ls_rf_draw(ls_rf_panel_t *p, tui_surface *sf, tui_rect a, ls_rf_action_t fire);
bool ls_rf_touch(ls_rf_panel_t *p, int col, int row, ls_rf_action_t fire);
bool ls_rf_key(ls_rf_panel_t *p, ls_tk_t key, char ch, ls_rf_action_t fire);

/* Private adapters for services with a dedicated capture task. */
enum { LS_GAIN_FIND = 32, LS_GAIN_FOX, LS_GAIN_SURVEY, LS_GAIN_DRONE, LS_GAIN_CATCH,
       LS_GAIN_SURVEY_LR, LS_GAIN_LAP, LS_GAIN_C6 };
/* One small overlay for receiver views without a tray of their own. */
tui_rect ls_rf_aux_begin(tui_rect area,int job,const void *owner);
void ls_rf_aux_draw(tui_surface *sf,tui_rect area);
bool ls_rf_aux_key(const void *owner, ls_tk_t key, char ch);
bool ls_rf_aux_touch(const void *owner, int col, int row);
bool ls_rf_aux_swipe(const void *owner, int row);
