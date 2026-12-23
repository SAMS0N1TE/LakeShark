/* lssim's live side for LakeShark Studio (ls_lap_hot.c). */
#ifndef LS_LAP_HOT_H
#define LS_LAP_HOT_H
#include <stdbool.h>
#include <stddef.h>
#include "lakeshark_app.h"
typedef const lap_app_t *(*ls_lap_sim_main_fn)(void);
void ls_lap_hot_image(void *module);                 /* an app DLL was loaded */
bool ls_lap_hot_owns(const void *p, size_t n);       /* inside any of them, the replaced ones too */
bool ls_lap_hot_line(const char *line);              /* one line from Studio; false: not for here */
void ls_lap_hot_frame(void (*frame)(int));
void ls_lap_hot_beat(void);           /* one frame, watched */
const char *ls_lap_sim_refuses(const lap_app_t *app); /* why it cannot go on from this one, or NULL */
extern bool ls_lap_hot_tracing;                      /* this frame's drawing calls are being written down */
void ls_lap_hot_drew(const char *call, int x, int y, int w, int h);
void ls_lap_sim_swapped(const lap_app_t *app, void *module, size_t size);   /* ls_lap_screen.c */
#endif
