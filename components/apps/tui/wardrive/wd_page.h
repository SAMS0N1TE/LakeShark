/* WARDRIVE's added pages, one file each, drawn by scr_wardrive.c in the
   area above its key bar (or under the 3D keys). HUNT: the targets and the
   vehicles; RADIO: the radio jobs; ATLAS: the routes and the memory. */
#ifndef WD_PAGE_H
#define WD_PAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../ls_tui_screen.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*draw)(tui_surface *sf, tui_rect a, uint32_t now);
    bool (*key)(ls_tk_t k, char ch, uint32_t now);      /* true: used */
    bool (*touch)(int x, int y, uint32_t now);          /* cell coordinates */
    void (*leave)(void);                                /* may be NULL */
} wd_page_t;

extern const wd_page_t wd_page_hunt, wd_page_radio, wd_page_atlas;
/* HUNT's alerts on any screen (an ls_notify probe); once, from WARDRIVE's enter. */
void wd_hunt_attach(void);
void wd_hunt_detach(void);
/* MAP with the whole atlas on it (scr_wardrive.c), from ATLAS's ON MAP. */
void wd_open_atlas_map(void);
/* The speed unit WARDRIVE shows (OPTIONS > UNITS, or mph in the US/UK): true mph. */
bool wd_units_mph(void);
/* Whether anything on this drive listens for the kind (scr_wardrive.c): a
   count of 0 says nothing where nobody listened. And all of them in words. */
bool wd_hears(int kind);
void wd_hears_text(char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
