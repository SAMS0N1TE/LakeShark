/* What a sheet pulled in from an edge is made of: frosted glass over the app
   and one-colour marks. Pixels only: it knows no key, no app
   and no board. ls_slide_ui.c lays them out. */
#ifndef LS_SHEET_H
#define LS_SHEET_H
#include <stdbool.h>
#include <stdint.h>
#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A panel's picture as the reader holds it: his (x,y) is px[o + x*sx + y*sy]. */
typedef struct ls_sheet {
    uint16_t *px;
    int pw, ph;                      /* the panel */
    int w, h;                        /* the glass, as it is held */
    int o, sx, sy;
} ls_sheet_t;
/* turned: 0 upright, 1 and 2 the two ways on its side (ls_tui_turned). */
void ls_sheet_aim(ls_sheet_t *s, uint16_t *px, int pw, int ph, int turned);
tui_rect ls_sheet_panel(const ls_sheet_t *s, tui_rect r);

void ls_sheet_fill(const ls_sheet_t *s, tui_rect r, uint16_t ink);

/* The app behind, out of focus: its colours come through, its words and lines
   do not. One value for every 8 x 8 pixels, filled in smoothly. */
#define LS_FROST_STEP 8
typedef struct {
    uint32_t *v, *was;               /* room() words each; was: the last one shown */
    int cols, rows;
    tui_rect r;                      /* the part of the panel it covers */
    bool light;                      /* a light theme: what comes through darkens white glass */
} ls_frost_t;
/* Words for each of v and was; v needs the same again behind it to work in. */
static inline int ls_frost_room(int w, int h) { return ((w + 7) / LS_FROST_STEP) * ((h + 7) / LS_FROST_STEP); }
/* From `app`, a picture of the panel. `tint`: what black glass looks like.
   Answers whether it differs enough from the last one shown to be worth it. */
bool ls_frost_take(ls_frost_t *f, const uint16_t *app, int pw, int ph, tui_rect r, uint16_t tint);
/* `keep` eighths of its light: 8 the glass, less a key let into it. */
void ls_frost_fill(const ls_frost_t *f, const ls_sheet_t *s, tui_rect r, int keep);

/* The marks, made of bars, LS_BARS_W x LS_BARS_H of them and the air between;
   `low` where the glass has no rows to spare: a half as high. */
typedef enum {
    LS_MARK_NONE, LS_MARK_SOUND, LS_MARK_MUTED, LS_MARK_MOON, LS_MARK_LOCK, LS_MARK_THEME,
    LS_MARK_ANTENNA, LS_MARK_HOME, LS_MARK_MESH, LS_MARK_RADIO, LS_MARK_GEAR, LS_MARK_GRID,
    LS_MARK_EDGE, LS_MARK_TURN, LS_MARK_HELP, LS_MARKS
} ls_mark_t;
#define LS_BARS_W(low) ((low) ? 36 : 60)
#define LS_BARS_H(low) ((low) ? 32 : 64)
void ls_bars_put(const ls_sheet_t *s, ls_mark_t mark, int x, int y, uint16_t ink, bool low);
/* a 32nds of ink over a colour */
uint16_t ls_sheet_mix(uint16_t under, uint16_t ink, int a);

#ifdef __cplusplus
}
#endif
#endif
