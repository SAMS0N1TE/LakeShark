/* WARDRIVE's 3D page: the drive over MAP's own streets, a small road sign at
   the kerb where each find was heard loudest (shape and colour: what it is),
   the board as an arrow. The camera rides behind the board; a still view is
   not drawn again. */
#ifndef WD_VIEW3D_H
#define WD_VIEW3D_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../ls_tui_screen.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Draws into `a`; false when the scene could not be made (memory). */
bool wd3d_draw(tui_surface *sf, tui_rect a, uint32_t now_ms);
/* LEFT/RIGHT turn, UP/DOWN tilt, + and - zoom, F follow, A all, C chase, L light map. */
bool wd3d_key(ls_tk_t k, char ch, uint32_t now_ms);
/* A tap picks the sign there; beside every sign it clears the pick. */
bool wd3d_tap(int col, int row, tui_rect a, uint32_t now_ms);
/* The view's controls; the screen lays them out (a D-pad: UP/DOWN tilt,
   LEFT/RIGHT turn, FOLLOW in the middle). SHOW is the chip on the top row,
   TILT the T key's cycle. A turn while following keeps following, turned
   that much from the heading; CHASE puts the camera behind again. */
enum { WD3D_LEFT, WD3D_RIGHT, WD3D_TILT, WD3D_OUT, WD3D_IN, WD3D_FIT, WD3D_FOLLOW, WD3D_CHASE, WD3D_SHOW,
       WD3D_UP, WD3D_DOWN, WD3D_LIGHT, WD3D_N };
void wd3d_act(int k);
const char *wd3d_label(int k, char *buf, size_t n);
bool wd3d_lit(int k);
/* What the view shows: WD3D_SHOW steps through these. */
#define WD3D_SHOWS 8
extern const char *const wd3d_show_names[WD3D_SHOWS];
int wd3d_show(void);
void wd3d_show_set(int v);
/* "FOLLOW", "ORBIT", "LOOK" or "REST", for the HUD. */
const char *wd3d_mode(void);
/* The engine's last frame: ms and dots redrawn (for the P key readout). */
void wd3d_stats(unsigned *us, unsigned *dots);
/* Off screen: the scene's memory goes back. */
void wd3d_leave(void);
/* SHOW ATLAS: every place the atlas holds and every device in it, framed
   once they are in (ATLAS > ON MAP). Whether SHOW is on ATLAS. */
void wd3d_show_atlas(void);
bool wd3d_atlas(void);

#ifdef __cplusplus
}
#endif
#endif
