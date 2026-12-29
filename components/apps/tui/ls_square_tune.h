/* The square glass's receiver parts (ls_tui_is_square), shared by the apps
   that tune: the frequency pad that takes the whole app, and the row of keys
   along the bottom. The caller owns the entry, the rects and the actions. */
#ifndef LS_SQUARE_TUNE_H
#define LS_SQUARE_TUNE_H

#include "ls_tui_ui.h"
#include "ls_square_list.h"
#include "ls_radio_panel.h"

/* The entry in big figures over a pad that fills the rest; the rule on top
   says what the receiver is still on. `keys` and `actions` go to
   ls_freq_pad_hit. */
void ls_sq_pad_draw(tui_surface *sf, tui_rect a, uint32_t tuned_hz, const char *entry, bool invalid,
                    uint32_t blink, tui_rect keys[12], tui_rect actions[3]);

/* STEP << < > >>, or the scan's NEXT SKIP HOLD STOP while one runs. The rects
   go into t->keys, so ls_radio_tune_touch presses them. */
void ls_sq_tune_draw(ls_radio_tune_t *t, tui_surface *sf, tui_rect r);

/* The whole waterfall instrument with outlined keys: ZOOM, HOLD, COLOR and
   TUNE, or FALLS' `mine` under its display settings. Each
   key's id is the letter ls_wf_key takes. While a finger drags the picture the
   readout says where letting go would put the dial. */
typedef struct { tui_rect plot, bar; ls_sq_key_t k[5]; int n; } ls_sq_falls_t;
void ls_sq_scope_keys(ls_sq_falls_t *f, tui_surface *sf, tui_rect bar, const ls_sq_key_t *mine, int n);
void ls_sq_falls_draw(ls_sq_falls_t *f, tui_surface *sf, tui_rect area, const ls_sq_key_t *mine, int n,
                      uint32_t dial_hz, uint32_t step);
/* The letter of the key under a tap, or 0. */
char ls_sq_falls_hit(const ls_sq_falls_t *f, int col, int row);
/* Where a drag of `dx` cells on the picture puts the dial. */
int64_t ls_sq_falls_drag(const ls_sq_falls_t *f, uint32_t dial_hz, int dx, uint32_t step);

/* The glass's top edge: what is received and on which radio at the left, and
   at the right only what is switched on. Words, not keys. */
void ls_sq_rail(tui_surface *sf, tui_rect r, int x0, int y, int iw, const ls_radio_chip_t *left, int left_n,
                const ls_radio_chip_t *right, int right_n);

/* The band as it was last heard. ls_sq_band_keep once a frame while the
   receiver runs; ls_sq_band_last, with no receiver, draws that one trace dim
   with its age and says whether there was one. */
void ls_sq_band_keep(void);
bool ls_sq_band_last(tui_surface *sf, tui_rect r);

#endif /* LS_SQUARE_TUNE_H */
