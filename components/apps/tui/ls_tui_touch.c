/* Touch, expressed as the same events a key produces. */

#include "ls_tui_touch.h"

#include "ls_tui.h"
#include "ls_tui_screen.h"
#include "ls_touch.h"
#include "ls_input_ev.h"
#include <string.h>
#include <stdatomic.h>
extern bool ls_input_post(const ls_input_ev_t *) __attribute__((weak));
/* The board driver's: the press now lifting was a resting contact set aside. */
extern bool ls_touch_cancel_take(void) __attribute__((weak));
#if !defined(ESP_PLATFORM)
extern int ls_tui_screen_current(void) __attribute__((weak));
extern bool ls_tui_screen_direct_back(void) __attribute__((weak));
extern bool ls_tui_router_edge_back(int, int, int, int) __attribute__((weak));
#endif
static ls_touch_contact_t previous_contacts[5];
static unsigned previous_count;
static atomic_uint sequence, pair_xy[2], fingers;
unsigned ls_tui_touch_fingers(void) { return atomic_load(&fingers); }
static void sample_pair(const ls_touch_contact_t *p,unsigned n)
{
    atomic_fetch_add(&sequence,1);
    if(n==2) for(unsigned i=0;i<2;i++)
        atomic_store(&pair_xy[i],p[i].x | (uint32_t)p[i].y<<16);
    atomic_store(&fingers,n);
    atomic_fetch_add(&sequence,1);
}
void ls_touch_frame(const ls_touch_contact_t *next,unsigned n) {
    sample_pair(next,n);
    if(!ls_input_post || n>5)return;
    for(unsigned pass=0;pass<2;pass++) {
        unsigned count=pass?(unsigned)n:previous_count;
        for(unsigned i=0;i<count;i++) {
            const ls_touch_contact_t *p=pass?next+i:previous_contacts+i;
            unsigned j=0,other=pass?previous_count:(unsigned)n;
            while(j<other && (pass?previous_contacts[j].id:next[j].id)!=p->id)j++;
            if(!pass && j<other)continue;
            if(pass && j<other && previous_contacts[j].x==p->x && previous_contacts[j].y==p->y)continue;
            ls_input_ev_t e={.kind=!pass?LS_IEV_CONTACT_UP:j==other?LS_IEV_CONTACT_DOWN:LS_IEV_CONTACT_MOVE,
                .source=LS_ISRC_LOCAL,.device=0x20000,.classes=8,.contact=p->id,.px=p->x,.py=p->y,.native_pixels=true};
            ls_input_post(&e);
        }
    }
    memcpy(previous_contacts,next,(size_t)n*sizeof(*next));previous_count=n;
}

#include <stdint.h>
#include "esp_attr.h"
#include "esp_timer.h"

static int limit_row, drag_row;
void ls_tui_touch_limit(int row) { limit_row=row; }
static bool s_down, s_claimed, s_chord, s_tray, s_tap, s_sample;
static bool s_invalid_contact;
#if !defined(ESP_PLATFORM)
static int s_back_from;
#endif
static ls_touch_motion_t s_motion;
static int64_t s_guard;
static int tap_xy[4];
static volatile int64_t s_r_us;

void ls_tui_touch_motion(ls_touch_motion_t motion) { s_motion=motion; s_sample=true; }
void ls_tui_touch_tray(bool enabled) { s_tray=enabled; s_tap=false; }
void ls_tui_touch_changed(void)
{
    s_guard=esp_timer_get_time()+200000;
    if (s_down) s_chord=true;
}
int ls_tui_touch_velocity(void)
{
    int x0,y0,x,y;
    ls_tui_pixel_to_grid(0,0,&x0,&y0);
    ls_tui_pixel_to_grid(s_motion.vx,s_motion.vy,&x,&y);
    return y-y0;
}
bool ls_tui_touch_tap_px(int *x0,int *y0,int *x,int *y)
{
    if (!s_tap) return false;
    *x0=tap_xy[0]; *y0=tap_xy[1]; *x=tap_xy[2]; *y=tap_xy[3];
    return true;
}
void ls_tui_touch_claim(void) { if (s_down) s_claimed = true; }
void ls_tui_touch_discard(void)
{
    s_down = s_claimed = s_chord = s_invalid_contact = s_tap = false;
#if !defined(ESP_PLATFORM)
    s_back_from = -1;
#endif
}
static int  s_start_col, s_start_row;
static int  s_start_x, s_start_y;       /* where the press landed, in panel px */
static ls_tui_touch_src_fn s_source;

/* A tap is the cell the finger went DOWN on, within a slop - not the cell it happened to come back up on. */

#define TAP_SLOP_PX 32

/* The last position the finger was actually at. */

static int s_last_x, s_last_y;

/* Where the finger is now, while it is down, for controls that follow it. */
static int s_cur_col = -1, s_cur_row = -1;

/* The remote mouse's finger, in grid px: written by the terminal's task,
   read by the UI's. A torn pair is one frame's wobble. */
static volatile bool s_r_down;
static volatile int s_r_x, s_r_y, s_r_x0, s_r_y0;
static volatile int s_r_col, s_r_row, s_r_col0, s_r_row0;
static uint32_t s_drags;
static int s_drag[4];

void ls_tui_touch_remote(int col, int row, int gx, int gy, bool down)
{
    if (down && !s_r_down) {
        s_r_x0 = gx;
        s_r_y0 = gy;
        s_r_col0 = col;
        s_r_row0 = row;
        s_r_us = esp_timer_get_time();
    }
    if (!down && s_r_down && (col != s_r_col0 || row != s_r_row0 || s_tray)) {
        drag_row=s_r_row0;
        s_drag[0] = s_r_x0; s_drag[1] = s_r_y0; s_drag[2] = gx; s_drag[3] = gy;
        s_drags++;
    }
    s_r_x = gx;
    s_r_y = gy;
    s_r_col = col;
    s_r_row = row;
    s_r_down = down;
}

static bool remote_held(void) { return !s_down && s_r_down; }

bool ls_tui_touch_blocked(void)
{
    if (remote_held()) return s_r_us<s_guard;
    return s_chord || s_motion.since<s_guard;
}
int ls_tui_touch_excursion(void)
{
    if (remote_held()) {
        int dx=s_r_x-s_r_x0,dy=s_r_y-s_r_y0;
        return dx*dx+dy*dy;
    }
    return s_motion.excursion;
}

bool ls_tui_touch_input_held(int *start_col, int *start_row, int *col, int *row)
{
    if (remote_held()) {
        if (start_col) *start_col = s_r_col0;
        if (start_row) *start_row = s_r_row0;
        if (col)       *col = s_r_col;
        if (row)       *row = s_r_row;
        return true;
    }
    if (!s_down || s_chord || s_start_col < 0 || s_cur_col < 0) return false;
    if (start_col) *start_col = s_start_col;
    if (start_row) *start_row = s_start_row;
    if (col)       *col = s_cur_col;
    if (row)       *row = s_cur_row;
    return true;
}

static int64_t s_down_us;

bool ls_tui_touch_input_px(int *x, int *y, int *x0, int *y0, int64_t *since_us)
{
    if (remote_held()) {
        if (x) *x = s_r_x;
        if (y) *y = s_r_y;
        if (x0) *x0 = s_r_x0;
        if (y0) *y0 = s_r_y0;
        if (since_us) *since_us = s_r_us;
        return true;
    }
    if (!s_down || s_chord) return false;
    int gx = 0, gy = 0, sx = 0, sy = 0;
    ls_tui_pixel_to_grid(s_last_x, s_last_y, &gx, &gy);
    ls_tui_pixel_to_grid(s_start_x, s_start_y, &sx, &sy);
    if (x) *x = gx;
    if (y) *y = gy;
    if (x0) *x0 = sx;
    if (y0) *y0 = sy;
    if (since_us) *since_us = s_down_us;
    return true;
}

/* UI-owned app finger. In particular, glass samples and the terminal's raw
   finger remain available to the desktop after translating this one. */
static struct {
    bool active, down;
    int col, row, col0, row0, x, y, x0, y0;
    int64_t since;
} s_client;
void ls_tui_touch_client(int col, int row, int gx, int gy, bool down)
{
    if (down && !s_client.down) {
        s_client.col0=col; s_client.row0=row; s_client.x0=gx; s_client.y0=gy;
        s_client.since=esp_timer_get_time();
    }
    if (!down && s_client.down && (col!=s_client.col0 || row!=s_client.row0)) {
        s_drag[0]=s_client.x0; s_drag[1]=s_client.y0; s_drag[2]=gx; s_drag[3]=gy;
        s_drags++;
    }
    s_client.active=true; s_client.down=down;
    s_client.col=col; s_client.row=row; s_client.x=gx; s_client.y=gy;
}
void ls_tui_touch_client_clear(void) { s_client.active=s_client.down=false; }
/* Pocket lock (ls_tui_screen.c): apps see no finger while it is on. */
extern bool ls_tui_pocket_locked(void) __attribute__((weak));
static bool pocket(void)
{
    return (ls_tui_pocket_locked && ls_tui_pocket_locked()) ||
           (limit_row && (remote_held() ? s_r_row0 : s_start_row)>=limit_row);
}
unsigned ls_tui_touch_pair(int xy[4])
{
    static unsigned last;
    static int saved[4];
    if(pocket() || s_client.active) return 0;
    unsigned start=atomic_load(&sequence), n=atomic_load(&fingers);
    unsigned p[2]={atomic_load(&pair_xy[0]),atomic_load(&pair_xy[1])};
    /* A preempted sampler cannot stall the UI. */
    if(!(start&1) && start==atomic_load(&sequence)) {
        last=n;
        if(n==2) for(int i=0;i<2;i++)
            if(!ls_tui_pixel_to_grid(p[i]&65535,p[i]>>16,&saved[2*i],&saved[2*i+1])) last=3;
    }
    memcpy(xy,saved,sizeof saved);
    return last;
}
bool ls_tui_touch_held_raw(int *sc, int *sr, int *c, int *r)
{
    if (!s_client.active) return ls_tui_touch_input_held(sc,sr,c,r);
    if (!s_client.down) return false;
    if (sc) *sc=s_client.col0;
    if (sr) *sr=s_client.row0;
    if (c) *c=s_client.col;
    if (r) *r=s_client.row;
    return true;
}
bool ls_tui_touch_held(int *sc, int *sr, int *c, int *r)
{
    if (pocket()) return false;
    if (!s_client.active) return ls_tui_touch_input_held(sc,sr,c,r);
    if (!s_client.down) return false;
    if (sc) *sc=s_client.col0;
    if (sr) *sr=s_client.row0;
    if (c) *c=s_client.col;
    if (r) *r=s_client.row;
    return true;
}
bool ls_tui_touch_px(int *x, int *y, int *x0, int *y0, int64_t *since)
{
    if (pocket()) return false;
    if (!s_client.active) return ls_tui_touch_input_px(x,y,x0,y0,since);
    if (!s_client.down) return false;
    if (x) *x=s_client.x;
    if (y) *y=s_client.y;
    if (x0) *x0=s_client.x0;
    if (y0) *y0=s_client.y0;
    if (since) *since=s_client.since;
    return true;
}
/* What key() and touch() do not carry, for the event being delivered. */
static uint8_t s_input_mods, s_input_clicks;
void ls_tui_input_now(uint8_t mods, uint8_t clicks) { s_input_mods=mods; s_input_clicks=clicks; }
uint8_t ls_tui_input_mods(void) { return s_input_mods; }
uint8_t ls_tui_input_clicks(void) { return s_input_clicks; }
static int s_pointer_col=-1, s_pointer_row=-1;
void ls_tui_pointer_set(int col, int row) { s_pointer_col=col; s_pointer_row=row; }
bool ls_tui_pointer_cell(int *col, int *row)
{
    if (s_pointer_col<0 || s_pointer_row<0) return false;
    if (col) *col=s_pointer_col;
    if (row) *row=s_pointer_row;
    return true;
}

uint32_t ls_tui_touch_drags(int *x0, int *y0, int *x1, int *y1)
{
    if (limit_row) {
        if (drag_row>=limit_row) {
            if (x0) *x0=-1;
            if (y0) *y0=-1;
            if (x1) *x1=-1;
            if (y1) *y1=-1;
            return s_drags;
        }
    }
    if (x0) *x0 = s_drag[0];
    if (y0) *y0 = s_drag[1];
    if (x1) *x1 = s_drag[2];
    if (y1) *y1 = s_drag[3];
    return s_drags;
}

void ls_tui_touch_set_source(ls_tui_touch_src_fn fn) { s_source = fn; }

/* Counters for the diagnostics screen; see the header. */
static uint32_t s_reads, s_taps;
static int      s_last_col = -1, s_last_row = -1;

void ls_tui_touch_stats(uint32_t *reads, uint32_t *taps,
                        int *last_col, int *last_row)
{
    if (reads)    *reads    = s_reads;
    if (taps)     *taps     = s_taps;
    if (last_col) *last_col = s_last_col;
    if (last_row) *last_row = s_last_row;
}

/* The last few touches as they were judged, for 'tui touch'. A key that
   "does not work" is either missed by the grid or refused as a drag, and
   only the press and release positions tell which. */
#define TOUCH_LOG 16
EXT_RAM_BSS_ATTR static ls_tui_touch_event_t s_log[TOUCH_LOG];
static unsigned s_log_n;

static void log_touch(int x, int y, bool tap)
{
    ls_tui_touch_event_t *e = &s_log[s_log_n++ % TOUCH_LOG];
    e->x0 = s_start_x; e->y0 = s_start_y; e->x1 = x; e->y1 = y;
    e->col = s_start_col; e->row = s_start_row; e->tap = tap;
}

int ls_tui_touch_history(ls_tui_touch_event_t *out, int max)
{
    int n = s_log_n < TOUCH_LOG ? (int)s_log_n : TOUCH_LOG;
    if (n > max) n = max;
    for (int i = 0; i < n; i++)               /* oldest first */
        out[i] = s_log[(s_log_n - n + i) % TOUCH_LOG];
    return n;
}

bool ls_tui_touch_poll(ls_tui_touch_t *out)
{
    int x = s_last_x, y = s_last_y;
    bool pressed = false;

    s_tap=s_sample=false;
    if (s_source) {
        if (!s_source(&x, &y, &pressed)) return false;
    } else {
        uint16_t rx = (uint16_t)x, ry = (uint16_t)y;
        if (!ls_touch_read(&rx, &ry, &pressed)) return false;
        x = rx;
        y = ry;
    }
    s_reads++;
    /* A pinch can leave its first fingertip exactly where it landed.
       Never turn that lift into a tap on the map or its controls. */
    if (pressed && !s_down) s_chord=s_invalid_contact=false;
    if (pressed && atomic_load(&fingers)>1) s_chord=s_invalid_contact=true;
    if (pressed || s_down) {
        if (!s_sample) {
            static ls_touch_path_t path;
            ls_touch_track(&path,!s_down,x,y,esp_timer_get_time());
            s_motion=path.motion;
        }
        if (s_motion.cancelled) s_chord=s_invalid_contact=true;
    }
    if (pressed) { s_last_x = x; s_last_y = y; }

    int col = 0, row = 0;
    bool on_grid = ls_tui_pixel_to_cell(x, y, &col, &row);
    if (pressed && on_grid) { s_cur_col = col; s_cur_row = row; }

    if (pressed && !s_down) {
        s_down = true;
        s_claimed = false;
        s_start_col = on_grid ? col : -1;
        s_start_row = on_grid ? row : -1;
        s_start_x = x;
        s_start_y = y;
        s_down_us = s_motion.since;
#if !defined(ESP_PLATFORM)
        s_back_from = ls_tui_screen_current && ls_tui_screen_direct_back &&
            ls_tui_screen_direct_back() ? ls_tui_screen_current() : -1;
#endif
        return false;              /* nothing fires on the way down */
    }
    if (!pressed && s_down) {
        s_down = false;
        /* A contact that rested until the driver set it aside: no tap, no
           drag. Only the board's touch driver sets this (the Tab5's). */
#if defined(ESP_PLATFORM)
        const bool read_driver = !s_source;
#else
        const bool read_driver = true;
#endif
        if ((read_driver && ls_touch_cancel_take && ls_touch_cancel_take()) || s_invalid_contact) {
            log_touch(x, y, false);
            return false;
        }
#if !defined(ESP_PLATFORM)
        /* A list redraw can cancel its own touch while the outer edge gesture
           still belongs to this screen. Use the raw endpoints before dropping
           the control's canceled contact. */
        if (s_back_from >= 0 && s_back_from == ls_tui_screen_current() && ls_tui_router_edge_back) {
            int x0, y0, x1, y1;
            if (ls_tui_pixel_to_grid(s_start_x, s_start_y, &x0, &y0) &&
                ls_tui_pixel_to_grid(x, y, &x1, &y1) &&
                ls_tui_router_edge_back(x0, y0, x1, y1)) {
                log_touch(x, y, false);
                return false;
            }
        }
#endif
        if (s_chord) {
            log_touch(x, y, false);
            return false;
        }

        const int dx = x > s_start_x ? x - s_start_x : s_start_x - x;
        const int dy = y > s_start_y ? y - s_start_y : s_start_y - y;
        const bool tap = !s_claimed && s_start_col >= 0 &&
            (!s_guard || s_motion.since>=s_guard) &&
            (s_tray ? on_grid && s_motion.excursion < 100
                    : dx <= TAP_SLOP_PX && dy <= TAP_SLOP_PX);
        log_touch(x, y, tap);
        if (!tap && !pocket()) {
            drag_row=s_start_row;
            ls_tui_pixel_to_grid(s_start_x, s_start_y, &s_drag[0], &s_drag[1]);
            ls_tui_pixel_to_grid(x, y, &s_drag[2], &s_drag[3]);
            s_drags++;
        }
        if (tap) {
            s_tap=s_tray;
            ls_tui_pixel_to_grid(s_start_x,s_start_y,tap_xy,tap_xy+1);
            ls_tui_pixel_to_grid(x,y,tap_xy+2,tap_xy+3);
            s_taps++;
            s_last_col = s_start_col;
            s_last_row = s_start_row;
            if (out) { out->col = s_start_col; out->row = s_start_row; }
            return true;
        }
    }
    return false;
}
