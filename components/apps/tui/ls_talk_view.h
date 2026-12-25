/* The talk log (ls_talk.h) as a page: a lane for every talkgroup, radio or
   channel on one clock, and the transmissions themselves under it. P25, DMR
   and NXDN draw it; it lives in the "talk" module. */
#ifndef LS_TALK_VIEW_H
#define LS_TALK_VIEW_H

#include "ls_talk.h"
#include "ls_tui_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned sys;                          /* LS_TALK_P25 ...                    */
    const char *(*name)(uint32_t tg);      /* a talkgroup's name, or NULL        */
    void (*hold)(uint32_t tg);             /* stay on this talkgroup; 0 lets go  */
    void (*lockout)(uint32_t tg);          /* never stop on it                   */
    uint32_t held;
    uint32_t control_hz;                   /* P25: the control channel, or 0     */
} ls_talk_ask_t;

/* False: the module is not on the board. */
bool ls_talk_draw(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask);
bool ls_talk_key(ls_tk_t k, char ch, const ls_talk_ask_t *ask);
bool ls_talk_touch(int col, int row, const ls_talk_ask_t *ask);
/* The site as a board of its channels, each lit while someone is on it;
   answers the rows it took. */
int ls_talk_site(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask);
/* DMR's two time slots as two lanes on one clock; `sel` is the slot being
   listened to. Fills r and answers its rows, 0 when it is too small. */
int ls_talk_slots(tui_surface *sf, tui_rect r, const void *watch, const void *filter, unsigned sel);
/* Where that puts a lane, and the key in it that holds its talkgroup. */
static inline bool ls_talk_slots_boxed(tui_rect r) { return r.h >= 11; }
static inline tui_rect ls_talk_slot_rect(tui_rect r, unsigned slot)
{
    if (ls_talk_slots_boxed(r)) r = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    const int one = r.h / 2;
    return slot == 1 ? tui_rect_make(r.x, r.y, r.w, one) : tui_rect_make(r.x, r.y + one + 1, r.w, r.h - one - 1);
}
static inline tui_rect ls_talk_slot_hold(tui_rect lane) { return tui_rect_make(lane.x + lane.w - 9, lane.y, 9, lane.h); }
/* The talkgroup picked in the lanes, or 0. */
uint32_t ls_talk_picked(void);

/* One turn on a lane: `x`,`w` cells for `span_ms` back from now. Shared with
   the slot cards and the NXDN page. */
void ls_talk_lane(tui_surface *sf, tui_rect r, unsigned sys, int slot, uint32_t span_ms);

#ifdef __cplusplus
}
#endif
#endif
