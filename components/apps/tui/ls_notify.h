/* Something happened while you were looking at something else. */

#ifndef LS_NOTIFY_H
#define LS_NOTIFY_H

#include <stdbool.h>
#include <stdint.h>

#include "ls_tui.h"
#include "ls_tui_screen.h"
#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_NOTIFY_TITLE 20
#define LS_NOTIFY_BODY  128

typedef struct {
    char    title[LS_NOTIFY_TITLE];  /* who: "MESH", "N0CALL"          */
    char    body[LS_NOTIFY_BODY];    /* what: the message, or a summary */
    uint8_t hue;                     /* the source app's colour         */
    /* Which screen to open when the banner is tapped, or -1 for none.
       A notice you cannot act on is a notice you have to remember. */
    void (*open)(uint32_t item); /* optional action after screen opens */
    uint32_t item;
    int     screen;
    /* A system notice, not a message: a TUI_* colour the banner is drawn in
       instead of the mesh red, and its body is shown whole, not split into
       "FROM name". It is kept out of the unread count and the MSG badge.
       0 for a message. */
    uint8_t accent;
    bool quiet;                    /* banner only, such as a routine test */
    bool haptic_only;              /* vibrate without speaker output */
    bool steady;                   /* event banner: no decorative motion (slide, pulse, light); stays up longer if its body scrolls */
    bool notify_visible;           /* alert even while its source is open */
    bool inbox;                    /* a message the inbox already counts (ls_inbox.h) */
    /* Firmware-owned actionable app notices; never app code pointers. */
    char actions[2][16];
    void (*activate)(uint32_t item, int action); /* -1 body, 0/1 action */
} ls_notice_t;

/* Report a notice, or return false when nothing has happened. Called once a
   frame from the draw path, so it must be cheap and must not block. */
typedef bool (*ls_notify_probe_t)(ls_notice_t *out);

/* Up to 16 sources. Installing the same probe twice is ignored, so a
   caller that runs its setup more than once cannot double up the notices. */
void ls_notify_add_probe(ls_notify_probe_t probe);
void ls_notify_drop_probe(ls_notify_probe_t probe);   /* its code is about to go */

void ls_notify_poll(int visible);

/* Post one directly. For anything that is not a polled source. */
void ls_notify_post(const ls_notice_t *n);
/* Banner only: the caller supplies its own alert policy. */
void ls_notify_post_quiet(const ls_notice_t *n);
/* A banner that stays up about `seconds` (ESC or a tap closes it sooner):
   for something read once that must not be missed, such as update notes. */
void ls_notify_post_hold(const ls_notice_t *n, int seconds);
void ls_notify_dismiss_action(uint32_t item, void (*activate)(uint32_t, int));

/* True while a banner is on screen. */
bool ls_notify_showing(void);

/* How many notices have arrived and not been looked at. Drawn in the status
   row, and it is the half that persists: the banner is a few seconds and the
   count is until you go and read them. */
int  ls_notify_unread(void);

/* Whether the unread badge should be drawn inverted this frame. */

bool ls_notify_badge_inverted(void);
void ls_notify_clear(void);

/* The router draws the banner last, over the screen's own area, and gives it
   input first. Both return true when the banner consumed the input. A tap on
   the banner opens the screen it came from; a tap on its X, or ESC, or
   letting it time out, dismisses it. */
void ls_notify_draw(tui_surface *sf, tui_rect area);
bool ls_notify_touch(int col, int row);
bool ls_notify_key(ls_tk_t key);

/* Alerts, and what they are honestly worth today. */

bool ls_notify_ring(void);
bool ls_notify_vibe(void);
void ls_notify_set_alerts(bool ring, bool vibe);

void ls_notify_alert_hw(bool ring, bool vibe);
/* The notification sound alone, as the ring setting allows; TUI task. */
void ls_notify_tone(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_NOTIFY_H */
