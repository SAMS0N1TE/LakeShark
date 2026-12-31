/* See ls_notify.h. The banner, the count, and the polling behind them. */
#include "ls_notify.h"
#include "ls_i18n.h"

#include <stdio.h>
#include <string.h>

#include "ls_tui_ui.h"
#include "ls_slide.h"
#include "ls_key_face.h"
#ifdef ESP_PLATFORM
#include "ls_haptic.h"
#include "audio/speech.h"
#include "esp_timer.h"
#include "ls_gauge.h"
#include "ls_gps.h"
#include "ls_track_log.h"

/* Cache reads only. Keep monitoring a track after leaving GPS or MAP. */
static void field_alerts(void)
{
    static uint32_t last;
    static speech_field_t state;
    const int64_t us = esp_timer_get_time();
    const uint32_t now = (uint32_t)(us / 1000);
    if (now - last < 1000) return;
    last = now;
    const bool gps = speech_alert_enabled(SPEAK_GPS) && ls_gps_running();
    ls_gps_state_t g;
    if (gps) ls_gps_get(&g);
    const int change = speech_fix_change(&state, gps, gps && g.alive && ls_gps_fix_current(&g, us));
    if (change) speech_alert(SPEAK_GPS, SPEAK_NORMAL, change > 0 ? "GPS fix acquired." : "GPS fix lost.");
    const bool rec = ls_track_rec_running();
    if (rec != state.recording) {
        state.recording = rec;
        speech_alert(SPEAK_TRACK, SPEAK_NORMAL, rec ? "GPS track recording." :
                     ls_track_rec_error() == ESP_OK ? "Track recording stopped." : "Track recording failed.");
    }
    ls_gauge_t b;
    if (speech_alert_enabled(SPEAK_BATTERY) && ls_gauge_get(&b) && b.present) {
        const int level = speech_battery_change(&state, b.charging || b.plugged, b.percent);
        if (level) {
            char text[48];
            snprintf(text, sizeof(text), "Battery %s. %u percent.", level == 2 ? "critical" : "low", b.percent);
            speech_alert(SPEAK_BATTERY, level == 2 ? SPEAK_URGENT : SPEAK_NORMAL, text);
        }
    }
}
#endif

#define A(fg, bg) TUI_ATTR((fg), (bg))

extern int ls_inbox_unread(void) __attribute__((weak));
extern void ls_inbox_read_all(void) __attribute__((weak));
static int s_total;

#define DIM_FG LS_DIM_FG

/* Six seconds at 25 frames a second. Long enough to read a short message
   without looking up from what you were doing, short enough that it is not
   in the way of the screen it is covering. */
#define SHOW_FRAMES 150

/* Six sign in at boot, RECEIVER and MAP stay once opened, then WARDRIVE, PARTY
   and two of EXPERIMENTS: twelve. At eight the last ones were never asked. */
#define MAX_PROBES 16
static ls_notify_probe_t s_probe[MAX_PROBES];
static int               s_probes;

static ls_notice_t s_now;
static int         s_ttl;
/* Frames this banner was posted for: SHOW_FRAMES, or longer for a steady one
   whose body has to scroll. s_line is the body width the last draw had. */
static int         s_life = SHOW_FRAMES;
static int         s_line = 40;
static int         s_unread;
/* The screen the unread MESSAGES came from. A system notice (accent) replaces
   s_now for its few seconds but is not a message: it neither counts nor moves this. */
static int         s_unread_screen = -1;
static tui_rect    s_rect = { 0, -1, 0, 0 };
static tui_rect    s_close = { 0, -1, 0, 0 };
static int         s_split;      /* a square face: where the second key begins */

static bool s_ring = true;
static bool s_vibe = true;

/* A frame counter, free-running, for the unread badge.

   "Should be more attention grabbing, use cool animations for this." The
   banner has a life of its own to animate against - s_ttl says how far
   through it is - but the COUNT outlives it by design, and the count is the
   part that is still there when somebody looks up. It needs a clock that
   does not stop when the banner does. */
static uint32_t s_frame;

#define SLIDE_FRAMES 4

#define FLASH_FRAMES 25

/* ------------------------------------------------------------- sources -- */

static bool no_probe(ls_notice_t *n) { (void)n; return false; }
void ls_notify_add_probe(ls_notify_probe_t probe)
{
    if (!probe || s_probes >= MAX_PROBES) return;
    int at = s_probes;
    for (int i = 0; i < s_probes; i++) {
        if (s_probe[i] == probe) return;
        if (s_probe[i] == no_probe) at = i;
    }
    s_probe[at] = probe;
    if (at == s_probes) s_probes++;
}
void ls_notify_drop_probe(ls_notify_probe_t probe)
{
    for (int i = 0; probe && i < s_probes; i++)
        if (s_probe[i] == probe) s_probe[i] = no_probe;
}

static void post(const ls_notice_t *n, bool alert)
{
    if (!n) return;
    s_now = *n;
    s_life = (n->steady && (int)strlen(n->body) > s_line) ? 2 * SHOW_FRAMES : SHOW_FRAMES;
    s_ttl = s_life;
    if (!n->accent && !n->inbox) {
        if (s_unread < 999) s_unread++;
        s_unread_screen = n->screen;
    }
    if (alert && !n->quiet) {
        if (n->haptic_only) {
#ifdef ESP_PLATFORM
            if (s_vibe) ls_haptic_play(LS_HAPTIC_ALERT);
#else
            ls_notify_alert_hw(false, s_vibe);
#endif
        } else ls_notify_alert_hw(s_ring, s_vibe);
    }
    /* The banner covers rows the screen underneath already drew, and the
       cell renderer only blits what changed - so without this the first
       frame of a banner over a static screen would be the only one that
       reached the panel, and dismissing it would leave the banner painted.
       The same reason gives for the animation. */
    ls_tui_invalidate();
}

void ls_notify_post(const ls_notice_t *n) { post(n, true); }
void ls_notify_post_quiet(const ls_notice_t *n) { post(n, false); }
void ls_notify_post_hold(const ls_notice_t *n, int seconds)
{
    post(n, true);
    if (n && seconds > 0) {
        s_life = seconds * (SHOW_FRAMES / 6);
        s_ttl = s_life;
    }
}

void ls_seen_banner_poll(void);
#pragma weak ls_seen_banner_poll
void ls_notify_poll(int visible)
{
#ifdef ESP_PLATFORM
    field_alerts();
#endif
    if(ls_seen_banner_poll) ls_seen_banner_poll();
    s_frame++;
    if (s_ttl > 0) {
        s_ttl--;
        if (!s_ttl) {
            ls_tui_invalidate();
            /* A notice with nowhere to go is read when its banner ends, because there is no other way to read it. */

            if (!s_now.accent && s_now.screen < 0 && s_unread) s_unread = 0;
        }
    }

    /* AND A COUNT IS CLEARED BY LOOKING AT WHAT IT IS COUNTING. */

    if (s_unread && s_unread_screen >= 0 && s_unread_screen == visible) {
        s_unread = 0;
        ls_tui_invalidate();
    }
    const int total = ls_notify_unread();
    if (total != s_total) {
        s_total = total;
        ls_tui_invalidate();
    }

    for (int i = 0; i < s_probes; i++) {
        ls_notice_t n;
        memset(&n, 0, sizeof(n));
        n.screen = -1;
        if (!s_probe[i](&n)) continue;

        if (!n.notify_visible && n.screen >= 0 && n.screen == visible) continue;
        ls_notify_post(&n);
    }
}

bool ls_notify_showing(void) { return s_ttl > 0; }
int ls_notify_unread(void)
{
    const int n = s_unread + (ls_inbox_unread ? ls_inbox_unread() : 0);
    return n > 999 ? 999 : n;
}

void ls_notify_clear(void)
{
    if (s_unread || s_ttl) ls_tui_invalidate();
    s_unread = 0;
    if (ls_inbox_read_all) ls_inbox_read_all();
    s_ttl = 0;
}

/* -------------------------------------------------------------- alerts -- */

bool ls_notify_ring(void) { return s_ring; }
bool ls_notify_vibe(void) { return s_vibe; }

void ls_notify_set_alerts(bool ring, bool vibe) { s_ring = ring; s_vibe = vibe; }
void ls_notify_tone(void) { ls_notify_alert_hw(s_ring, false); }

#ifndef LS_NOTIFY_EXTERNAL_ALERT_HW
__attribute__((weak))
void ls_notify_alert_hw(bool ring, bool vibe) { (void)ring; (void)vibe; }
#endif

/* ---------------------------------------------------------------- draw -- */

/* The cell at step `i` of the way round the box's edge, clockwise from the
   top-left corner, and the character the box has there. */
static void edge_at(tui_rect r, int i, int *x, int *y, char *ch)
{
    const int w = r.w, h = r.h;
    const int top = w - 1, right = h - 1, bottom = w - 1;
    if (i < top)                      { *x = r.x + i;               *y = r.y; }
    else if (i < top + right)         { *x = r.x + w - 1;           *y = r.y + (i - top); }
    else if (i < top + right + bottom){ *x = r.x + w - 1 - (i - top - right); *y = r.y + h - 1; }
    else                              { *x = r.x;                   *y = r.y + h - 1 - (i - top - right - bottom); }
    const bool corner = (*x == r.x || *x == r.x + w - 1) && (*y == r.y || *y == r.y + h - 1);
    *ch = corner ? '+' : (*y == r.y || *y == r.y + h - 1) ? '-' : '|';
}

/* Break msg into at most maxl (1..3) rows of `width` columns, at spaces where
   one is near. Returns the row count; row i is msg[st[i] .. st[i]+ln[i]). */
static int wrap_lines(const char *msg, int width, int maxl, int *st, int *ln)
{
    if (maxl > 3) maxl = 3;
    if (maxl < 1) maxl = 1;
    if (width < 8) width = 8;
    const int len = (int)strlen(msg);
    int pos = 0, n = 0;
    while (n < maxl) {
        while (pos < len && msg[pos] == ' ') pos++;
        st[n] = pos;
        int take = len - pos;
        if (take > width && n < maxl - 1) {
            int k = width;
            while (k > width / 2 && msg[pos + k] != ' ') k--;
            take = (k > width / 2) ? k : width;
        } else if (take > width) take = width;
        ln[n++] = take;
        pos += take;
        if (pos >= len) break;
    }
    return n ? n : 1;
}

/* A square face has no rows to give: two, under the status bar. What happened, and the keys with it. */
static void draw_strip(tui_surface *sf, tui_rect area, const char *title, const char *body)
{
    const uint8_t hue = s_now.accent ? s_now.accent : TUI_RED;
    /* under the status bar: at the foot it lay on the page's own keys */
    const tui_rect r = tui_rect_make(area.x, area.y, area.w, 2);
    s_rect = r;
    tui_fill(sf, r, ' ', A(TUI_WHITE, TUI_BLACK));
    for (int i = 0; i < r.w; i++) tui_put_char(sf, r, r.x + i, r.y, '-', A(hue, TUI_BLACK));
    const int in = 2, tl = (int)strlen(title);
    tui_put_char(sf, r, r.x + in - 1, r.y, ' ', A(hue, TUI_BLACK));
    tui_put_str(sf, r, r.x + in, r.y, title, A(hue | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, r, r.x + in + tl, r.y, ' ', A(hue, TUI_BLACK));
    s_close = tui_rect_make(r.x + r.w - 7, r.y, 7, 2);
    tui_put_str(sf, r, s_close.x + 2, r.y + 1, "[X]", A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (s_now.activate && s_now.actions[0][0]) {
        /* the keys have the second row: the news follows its title when all of it fits */
        const int bx = r.x + in + tl + 2, bl = (int)strlen(body);
        if (bl && bx + bl < r.x + r.w) {
            tui_put_char(sf, r, bx - 1, r.y, ' ', A(hue, TUI_BLACK));
            tui_put_str(sf, r, bx, r.y, body, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            tui_put_char(sf, r, bx + bl, r.y, ' ', A(hue, TUI_BLACK));
        }
        int x = r.x + in;
        for (int i = 0; i < 2 && s_now.actions[i][0]; i++) {
            char k[LS_NOTIFY_TITLE + 4];
            snprintf(k, sizeof(k), "[ %s ]", ls_tr(s_now.actions[i]));
            tui_put_str(sf, r, x, r.y + 1, k, A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
            x += (int)strlen(k) + 2;
            if (!i) s_split = x - 1;
        }
    } else {
        char line[LS_NOTIFY_BODY];
        const int room = r.w - in - 9;
        snprintf(line, sizeof(line), (int)strlen(body) > room ? "%.*s..." : "%.*s", (int)strlen(body) > room ? room - 3 : room, body);
        tui_put_str(sf, r, r.x + in, r.y + 1, line, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
}

void ls_notify_draw(tui_surface *sf, tui_rect area)
{
    s_rect = tui_rect_make(0, -1, 0, 0);
    s_close = tui_rect_make(0, -1, 0, 0);
    area = ls_key_clear_camera(area);
    if (s_ttl <= 0 || area.w < 20 || area.h < 5) return;
#if LS_TUI_HAS_COMPACT
    /* A desk window: a box in its lower right corner, clear of the menu bar
       and the toolbar, which a full width banner covered for as long as the
       alert was up. */
    const bool corner = ls_tui_compact();
    if (corner) {
        const int w = area.w - 2 < 64 ? area.w - 2 : 64;
        area = tui_rect_make(area.x + area.w - w - 1, area.y, w, area.h - 1);
    }
#else
    const bool corner = false;
#endif

    /* Four rows at the TOP of the screen's area, under the chrome: that is
       where every device anyone has held puts one, and the bottom of this
       interface is where the controls are. Small, and made to stand out by
       moving: a light runs round its red edge for as long as it is up.

       A steady notice (an event, not a message) is this same banner without
       the decoration: full height from the first frame, no pulse, no light.
       Its body wraps. */
    /* The message wraps onto as many rows as it needs (three at most, the
       last cut short with "..."); nothing slides, so a notice that is not
       changing lets the screen go to the slow tick. */
    const char *body = ls_tr(s_now.body), *title = ls_tr(s_now.title);
    if (ls_tui_is_square()) { draw_strip(sf, area, title, body); return; }
    const char *msg = body;
    char head[LS_NOTIFY_TITLE + LS_NOTIFY_BODY + 8];
    const char *colon = strstr(body, ": ");
    if (!s_now.accent && colon && colon - body < 40) {
        snprintf(head, sizeof(head), ls_tr("%s  FROM %.*s"), title, (int)(colon - body), body);
        msg = colon + 2;
    } else {
        snprintf(head, sizeof(head), "%s", title);
    }
    int pad0 = 0;
    for (int y = area.y; y < area.y + 7; y++) { const int p = ls_tui_corner_pad(y); if (p > pad0) pad0 = p; }
    const int width = area.w - 2 * pad0 - 4;
    int ls_[3], ln_[3], nl = wrap_lines(msg, width, area.h - 4 - (s_now.activate && s_now.actions[0][0] ? 1 : 0), ls_, ln_);
    const int full = 3 + nl + (s_now.activate && s_now.actions[0][0] ? 1 : 0);
    const bool still = s_now.steady;

    const int age = s_life - s_ttl;
    int h = full;
    if (!still) {
        if (age < SLIDE_FRAMES)   h = 1 + age;
        if (s_ttl < SLIDE_FRAMES) h = s_ttl;
        if (h > full) h = full;
        if (h < 1) h = 1;
    }

    /* The rounded glass takes the corners of the rows the box covers, so the
       whole box stands off them, as the rest of the chrome does. */
    int pad = 0;
    for (int y = area.y; y < area.y + full; y++) {
        const int p = ls_tui_corner_pad(y);
        if (p > pad) pad = p;
    }
    int x0 = area.x, x1 = area.x + area.w;
    if (sf) {
        const int cols = tui_surface_rect(sf).w;
        if (x0 < pad) x0 = pad;
        if (x1 > cols - pad) x1 = cols - pad;
    }
    if (x1 - x0 < 20) return;

    tui_rect r = tui_rect_make(x0, corner ? area.y + area.h - h : area.y, x1 - x0, h);
    s_rect = r;

    /* Messages are red; a system notice (UPDATE) brings its own colour. */
    const uint8_t hue = s_now.accent ? s_now.accent : TUI_RED;
    tui_fill(sf, r, ' ', A(TUI_WHITE, TUI_BLACK));
    ls_panel_box(sf, r, NULL, hue | TUI_BRIGHT);

    if (h == full) {
        /* The bar pulses red and white for its first two seconds. */
        const bool pulse = !still && age < FLASH_FRAMES * 2 && ((age / 5) & 1);
        const uint8_t bar = pulse ? A(hue, TUI_WHITE | TUI_BRIGHT)
                                  : A(TUI_WHITE | TUI_BRIGHT, hue);
        tui_fill(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, 1), ' ', bar);
        tui_put_str(sf, r, r.x + 2, r.y + 1, head, bar);
        tui_put_str(sf, r, r.x + r.w - 5, r.y + 1, ls_tr("[X]"), bar);

        s_line = r.w - 4;
        for (int i = 0; i < nl; i++) {
            char line[LS_NOTIFY_BODY];
            const bool cut = (i == nl - 1) && (ls_[i] + ln_[i] < (int)strlen(msg));
            snprintf(line, sizeof(line), "%.*s%s", cut ? ln_[i] - 3 : ln_[i], msg + ls_[i], cut ? "..." : "");
            tui_put_str(sf, r, r.x + 2, r.y + 2 + i, line, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        }
        if (s_now.activate && s_now.actions[0][0]) {
            int aw = (r.w - 9) / 2;
            for (int i=0;i<2;i++) if (s_now.actions[i][0]) {
                char label[20]; snprintf(label,sizeof(label),"[%.*s]",aw-2,s_now.actions[i]);
                tui_put_str(sf,r,r.x+2+i*aw,r.y+2+nl,label,A(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
            }
        }

        /* The light: sixteen heavy cells travelling round the edge, white
           at the head, yellow behind it (the notice's own colour for a system
           notice). */
        const uint8_t tail = s_now.accent ? (uint8_t)(hue | TUI_BRIGHT) : (uint8_t)(TUI_YELLOW | TUI_BRIGHT);
        const int perim = 2 * (r.w - 1) + 2 * (r.h - 1);
        const int head_at = (age * 3) % perim;
        for (int k = 0; k < 16 && !still; k++) {
            int x, y;
            char ch;
            edge_at(r, (head_at - k + perim) % perim, &x, &y, &ch);
            ch = ch == '-' ? '=' : '#';
            tui_put_char(sf, r, x, y, ch,
                         A(k < 5 ? (TUI_WHITE | TUI_BRIGHT) : tail, TUI_BLACK));
        }
    }

    /* A dismiss target of its own, so tapping the banner can mean "take me
       there" without that being the only thing a tap can mean. */
    s_close = tui_rect_make(r.x + r.w - 7, r.y, 7, r.h);
}

/* The badge, blinking, for as long as anything is unread. */

bool ls_notify_badge_inverted(void)
{
    return false;   /* steady while unread: the count is the news, a blink was a clock */
}

/* --------------------------------------------------------------- input -- */

bool ls_notify_touch(int col, int row)
{
    if (s_ttl <= 0 || s_rect.h <= 0) return false;
    /* two rows are thin for a thumb: the row below them counts too. Above them
       is the status bar, where a tap must not answer the question. */
    const bool strip = ls_tui_is_square(), keys = s_rect.h >= 5 && s_now.activate && s_now.actions[0][0];
    if (row < s_rect.y || row >= s_rect.y + s_rect.h + (strip || keys)) return false;
    if (col < s_rect.x || col >= s_rect.x + s_rect.w) return false;

    const bool close = (s_close.h > 0 && col >= s_close.x &&
                        col < s_close.x + s_close.w);
    const int go = s_now.screen;
    s_ttl = 0;
    ls_tui_invalidate();
    if (!close && s_now.activate) {
        int action=-1;
        if (strip) action = s_now.actions[0][0] ? (col >= s_split && s_now.actions[1][0] ? 1 : 0) : -1;
        else if (keys && row>=s_rect.y+s_rect.h-2) {    /* its line, the frame and one more: a finger's height */
            int aw=(s_rect.w-9)/2;
            action=col>=s_rect.x+2+aw?1:0;
            if (!s_now.actions[action][0]) action=-1;
        }
        s_now.activate(s_now.item,action);
    } else if (!close && go >= 0 && go < ls_tui_screen_count()) {
        if (!s_now.accent) s_unread = 0;
        ls_tui_screen_show(go);
        if(s_now.open) s_now.open(s_now.item);
    }
    return true;
}

bool ls_notify_key(ls_tk_t key)
{
    if (s_ttl <= 0) return false;

    if (key != LS_TK_ESC) return false;
    s_ttl = 0;
    ls_tui_invalidate();
    return true;
}

void ls_notify_dismiss_action(uint32_t item, void (*activate)(uint32_t, int)) {
    if (s_now.item==item && s_now.activate==activate) { s_ttl=0; ls_tui_invalidate(); }
}
