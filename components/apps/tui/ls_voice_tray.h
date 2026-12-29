#ifndef LS_VOICE_TRAY_H
#define LS_VOICE_TRAY_H
#include "ls_options.h"

#define VOICE_TRY_TEXT "Receiver ready. Radar contact N123AB, bearing 045 degrees."

/* The picker owns the callbacks. Only this small state survives a module unload. */
typedef struct {
    const char *(*voice)(int);
    void (*sample)(const char *);
    const ls_opt_t *options;
    int count, at, focus;
    bool list, drawn, keyboard;
    uint32_t drag;
    tui_rect hit[9];
} voice_tray_t;
bool ls_voice_tray(voice_tray_t *, tui_surface *, tui_rect, ls_tk_t, char, int, int);
#endif
