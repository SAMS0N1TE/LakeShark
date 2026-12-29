/* CHAT: anonymous text chat with everyone, on terminalbay.com's relay so nobody sees an address.
   Three rooms: #global, your country and your area (from the position). Handles are made by the
   server and each one keeps its own colour; yours is marked. Typing goes straight into the line
   at the bottom (a tap opens the keyboard), ENTER sends, and what the server says back (slow down,
   no links) lands under it. Nothing moves unless a message does. Polls only while open, unless
   LISTEN keeps a light once-a-minute poll after you leave. Network: core/ls_hub.h.
   ALL puts what came over the meshes in the same line of time, each marked with the way it came,
   and answers go back by that way. FIND keeps only the lines with a word in them. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_desk_appbar.h"
#include "../../ls_deskui.h"
#include "../../ls_keyboard.h"
#include "../../ls_app.h"
#include "../../ls_text.h"
#include "../../ls_slide.h"
#include "../../ls_drag_scroll.h"
#include "scr_sq_kit.h"
#include "board/ls_lora.h"
#include "../../ls_inbox.h"
#include "../../ls_chat_tile.h"
#include "ls_hub.h"
#include "ls_location.h"
#include "ls_nodes.h"
#include "ls_tz.h"
#include "../../ls_hills.h"
#include "../../ls_inbox.h"
#include "../../ls_inbox_mesh.h"
#include "../../ls_map.h"
#include "../../ls_xlate.h"

#include <ctype.h>
#include "ls_mesh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_timer.h"

#ifdef _WIN32
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif

enum { CH_GLOBAL, CH_CC, CH_AREA, CH_ALL, CH_N };   /* the relay's rooms, then every way together */
#define RELAY CH_ALL

EXT_RAM_BSS_ATTR static struct {
    int ch, up;                      /* the room shown; lines scrolled up from the newest */
    char cc[4], area[12];            /* the rooms for here, "" without a position */
    uint32_t seen[CH_N];             /* the newest id read in each room */
    uint32_t send_seq;
    int64_t send_at, here_at;
    bool sending;
    char draft[LS_CHAT_TEXT], why[72];
    int tab_x[CH_N], tab_w[CH_N], tab_y;
    tui_rect list, compose, side;    /* side: a square face's one key, SEND or WI-FI */
    ls_drag_scroll_t drag;
    int total, cache_w, cache_ch, n;
    uint32_t cache_seq, cache_mesh, cache_day;
    int way;                         /* ALL: only this way, 0 every one */
    int pick;                        /* ALL: the line picked (its inbox id), what is written answers it */
    ls_inbox_msg_t to;
    char find[24], said[72];
    int64_t said_at;
    tui_rect ways[4], card;
    ls_chat_msg_t m;
    char wrap[12][96];
    char room_v[12];
} C;

#define A(fg) TUI_ATTR((fg), TUI_BLACK)

/* Six hues a handle can be, never red: red says something is wrong. */
static uint8_t handle_hue(const char *h)
{
    static const uint8_t HUE[8] = {TUI_CYAN, TUI_GREEN, TUI_YELLOW, TUI_MAGENTA, TUI_BLUE | TUI_BRIGHT,
                                   TUI_CYAN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_MAGENTA | TUI_BRIGHT};
    uint32_t x = 2166136261u;
    for (; *h; h++) x = (x ^ (uint8_t)*h) * 16777619u;
    return HUE[x & 7];
}

static const char *room(int ch) { return ch == CH_CC ? C.cc : ch == CH_AREA ? C.area : ch == CH_ALL ? "all" : "global"; }
static const char *relay(void) { return ls_chat_channel()[0] ? ls_chat_channel() : "global"; }

/* A line of the conversation, wherever it came from: a slot in the relay's
   ring or in the mesh lines copied below, newest last. */
enum { W_WIFI = 1, W_MC, W_MT, W_PARTY };
typedef struct { uint32_t ts; uint8_t way, slot, lines, day; } item_t;
EXT_RAM_BSS_ATTR static item_t s_item[LS_CHAT_RING + LS_INBOX_MAX];
EXT_RAM_BSS_ATTR static ls_inbox_msg_t s_mesh[LS_INBOX_MAX];
EXT_RAM_BSS_ATTR static float s_hour[5][24];
static int s_by[5];
static const uint8_t WAY_HUE[5] = { TUI_WHITE, TUI_YELLOW, TUI_GREEN, TUI_CYAN, TUI_MAGENTA };
static const char *const WAY[5] = { "", "WI-FI", "MESHCORE", "MESHTASTIC", "PARTY" };
static const char *const WAY_TAG[5] = { "", "WF", "MC", "MT", "PA" };

static void here(void)
{
    char cc[4], area[12];
    C.here_at = esp_timer_get_time();
    if (ls_chat_here_names(cc, area)) { memcpy(C.cc, cc, sizeof(C.cc)); memcpy(C.area, area, sizeof(C.area)); }
    for (int i = 0; i < RELAY; i++) ls_chat_watch(i, room(i));
}

static bool no_place;                /* a square face: a room was asked for that needs a position */

static void go(int ch)
{
    no_place = ch >= 0 && ch < CH_N && !room(ch)[0];
    if (ch < 0 || ch >= CH_N || !room(ch)[0]) return;
    C.ch = ch;
    C.up = 0;
    C.cache_w = 0;
    C.pick = 0;
    if (ch < RELAY && strcmp(ls_chat_channel(), room(ch))) ls_chat_join(room(ch));
}

static void enter(void)
{
    here();
    if (!room(C.ch)[0]) C.ch = CH_GLOBAL;
    C.find[0] = 0;
    if (!ls_chat_channel()[0]) go(C.ch < RELAY ? C.ch : CH_GLOBAL);
    else if (C.ch < RELAY) for (int i = 0; i < RELAY; i++) if (room(i)[0] && !strcmp(room(i), ls_chat_channel())) C.ch = i;
    ls_chat_focus(true);
}

static void leave(void)
{
    ls_chat_focus(false);
    if (C.ch < RELAY) ls_chat_tile_read(C.seen[C.ch]);
    if (!ls_chat_background()) ls_chat_leave();     /* nothing polls after CHAT unless LISTEN is on */
}

/* ASCII only on this font: Cyrillic and accents as XLATE spells them when it
   is loaded, any other UTF-8 sequence one '?'. */
static void clean(char *s, size_t cap)
{
    const unsigned char *u = (const unsigned char *)s;
    while (*u && *u < 0x80) u++;
    if (*u && lap_xlate_ready() == 1) {
        static EXT_RAM_BSS_ATTR char t[LS_CHAT_TEXT];
        lap_xlate_screen(s, 0, t, sizeof(t));
        snprintf(s, cap, "%s", t);
    }
    char *o = s;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x80) *o++ = (char)(*p < ' ' ? ' ' : *p);
        else if (*p >= 0xC0) *o++ = '?';
    }
    *o = 0;
}

static int text_w(int w) { const int t = w >= 80 ? w - 28 - (C.ch == CH_ALL ? 3 : 0) : w - 2; return t > 95 ? 95 : t; }
static int way_of(int net) { return net == LS_NODE_NET_MESHCORE ? W_MC : net == LS_NODE_NET_MESHTASTIC ? W_MT : W_PARTY; }

/* A case-blind search; the place of the word or NULL. */
static const char *has(const char *s, const char *word)
{
    const size_t n = strlen(word);
    for (; *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)word[i])) i++;
        if (i == n) return s;
    }
    return NULL;
}

/* The item's line into C.m, whichever store holds it. */
static bool fetch(const item_t *it)
{
    if (it->way == W_WIFI) {
        if (!ls_chat_get(it->slot, &C.m)) return false;
    } else {
        const ls_inbox_msg_t *m = &s_mesh[it->slot];
        memset(&C.m, 0, sizeof(C.m));
        C.m.id = m->id;
        C.m.ts = it->ts;
        snprintf(C.m.handle, sizeof(C.m.handle), "%.*s", (int)sizeof(C.m.handle) - 1, m->name);
        snprintf(C.m.text, sizeof(C.m.text), "%s", m->text);
    }
    clean(C.m.text, sizeof(C.m.text));
    clean(C.m.handle, sizeof(C.m.handle));
    return true;
}

static uint32_t day_of(uint32_t ts)
{
    const time_t t = (time_t)ts;
    struct tm m;
    return ts > 1600000000u && localtime_r(&t, &m) ? (uint32_t)(m.tm_year * 366 + m.tm_yday) : 0;
}

/* The lines shown, in order, and the rows each takes at this width: kept until
   a store, the room, the search or the width changes. */
static void layout(int w)
{
    const uint32_t mesh = ls_inbox_seq(), now = (uint32_t)time(NULL);
    if (C.cache_w == w && C.cache_seq == ls_chat_seq() && C.cache_ch == C.ch && (C.ch != CH_ALL || C.cache_mesh == mesh)) return;
    C.cache_w = w;
    C.cache_seq = ls_chat_seq();
    C.cache_mesh = mesh;
    C.cache_ch = C.ch;
    C.total = C.n = 0;
    memset(s_by, 0, sizeof(s_by));
    memset(s_hour, 0, sizeof(s_hour));
    const int nr = ls_chat_count() > LS_CHAT_RING ? LS_CHAT_RING : ls_chat_count();
    int nm = 0;
    if (C.ch == CH_ALL) {
        ls_inbox_thread_t all;
        memset(&all, 0, sizeof(all));
        nm = ls_inbox_msgs(&all, s_mesh, LS_INBOX_MAX);          /* newest first */
    }
    const uint32_t mesh_now = ls_inbox_now();
    for (int i = 0; i < nr + nm; i++) {
        item_t it = { 0 };
        if (i < nr) { it.way = W_WIFI; it.slot = (uint8_t)i; }
        else {
            it.slot = (uint8_t)(nm - 1 - (i - nr));
            it.way = (uint8_t)way_of(s_mesh[it.slot].net);
            it.ts = now - (mesh_now - s_mesh[it.slot].unix);
        }
        if (!fetch(&it)) continue;
        if (it.way == W_WIFI) it.ts = C.m.ts;
        s_by[it.way]++;
        if (it.ts <= now && now - it.ts < 86400u) s_hour[it.way][23 - (now - it.ts) / 3600u]++;
        if (C.ch == CH_ALL && C.way && it.way != C.way) continue;
        if (C.find[0] && !has(C.m.text, C.find) && !has(C.m.handle, C.find)) continue;
        int k = C.n++;
        while (k > 0 && s_item[k - 1].ts > it.ts) { s_item[k] = s_item[k - 1]; k--; }
        s_item[k] = it;
    }
    uint32_t last = 0;
    for (int i = 0; i < C.n; i++) {
        item_t *it = &s_item[i];
        fetch(it);
        int k = ls_wrap_text(C.m.text, text_w(w), C.wrap[0], sizeof(C.wrap[0]), 12);
        if (k < 1) k = 1;
        const uint32_t d = day_of(it->ts);
        it->day = d && d != last;                /* a new day begins above this line */
        if (d) last = d;
        it->lines = (uint8_t)(k + (w >= 80 ? 0 : 1) + it->day);
        C.total += it->lines;
    }
}

static int unread(int ch)
{
    if (ch == C.ch) return 0;
    if (ch == CH_ALL) return ls_inbox_unread();
    const uint32_t last = ls_chat_last_id(ch);
    if (!last) return 0;
    if (!C.seen[ch]) C.seen[ch] = last;          /* counted from when CHAT first looked */
    return last > C.seen[ch] ? (int)(last - C.seen[ch]) : 0;
}

/* ---------------------------------------------------------------- draw -- */

static void draw_tabs(tui_surface *sf, tui_rect r)
{
    static const uint8_t HUE[CH_N] = {TUI_CYAN, TUI_GREEN, TUI_YELLOW, TUI_MAGENTA};
    tui_fill(sf, r, ' ', TUI_DEFAULT_ATTR);
    C.tab_y = r.y;
    int x = r.x;
    for (int c = 0; c < CH_N; c++) {
        char t[24];
        const int u = unread(c);
        const char *nm = c == CH_AREA ? "area" : room(c);
        if (!room(c)[0]) snprintf(t, sizeof(t), " #%s ", c == CH_CC ? "country" : "area");
        else if (u) snprintf(t, sizeof(t), " #%s %d ", nm, u > 99 ? 99 : u);
        else snprintf(t, sizeof(t), " #%s ", nm);
        if (c == CH_ALL) { if (u) snprintf(t, sizeof(t), " ALL %d ", u > 99 ? 99 : u); else snprintf(t, sizeof(t), " ALL "); }
        const int w = (int)strlen(t);
        const bool on = c == C.ch;
        uint8_t at = on ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, HUE[c] | TUI_BRIGHT)) : A(HUE[c]);
        if (!room(c)[0]) at = LS_ATTR_FAINT;
        tui_put_str(sf, r, x, r.y, t, at);
        if (u && !on) tui_put_char(sf, r, x + w - 1, r.y, '*', ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)));
        C.tab_x[c] = x;
        C.tab_w[c] = w;
        x += w + 1;
    }
}

/* Who spoke in the room's held history, the last one first: worked out again
   only when the ring changes. */
#define VOICES 16
EXT_RAM_BSS_ATTR static struct { uint32_t seq, oldest; int n, msgs; struct { char h[24]; uint32_t last; int times; } v[VOICES]; struct { uint32_t ts; int8_t who; } m[LS_CHAT_RING]; } V;
static void voices(void)
{
    if (V.seq == ls_chat_seq() && V.msgs) return;
    memset(&V, 0, sizeof(V));
    V.seq = ls_chat_seq();
    const int n = ls_chat_count();
    for (int i = n - 1; i >= 0; i--) {
        if (!ls_chat_get(i, &C.m) || !C.m.handle[0]) continue;
        int k = 0;
        while (k < V.n && strcmp(V.v[k].h, C.m.handle)) k++;
        if (k == V.n) {
            if (V.n == VOICES) continue;
            snprintf(V.v[V.n].h, sizeof(V.v[0].h), "%s", C.m.handle);
            V.v[V.n++].last = C.m.ts;
        }
        V.v[k].times++;
        if (V.msgs < LS_CHAT_RING) { V.m[V.msgs].ts = C.m.ts; V.m[V.msgs++].who = (int8_t)k; }
        if (!V.oldest || C.m.ts < V.oldest) V.oldest = C.m.ts;
    }
}

/* Two speech bubbles and who you are. */
static void draw_head(tui_surface *sf, tui_rect r)
{
    static const char *const ART[4] = {" .---.         ", "( hi! )  .---. ", " '-.-'  ( ... )", "   '     '-.-' "};
    tui_fill(sf, r, ' ', TUI_DEFAULT_ATTR);
    const bool art = r.w >= 44;
    if (art)
        for (int y = 0; y < 4; y++)
            for (int x = 0; ART[y][x]; x++) {
                const char ch = ART[y][x];
                const bool right = x >= 8;
                uint8_t at = A(right ? TUI_MAGENTA : TUI_CYAN);
                if (ch >= 'a' && ch <= 'z') at = A(TUI_WHITE | TUI_BRIGHT);
                else if (ch == '!' || (ch == '.' && y == 2 && right && x > 9 && x < 13)) at = A(TUI_YELLOW | TUI_BRIGHT);
                tui_put_char(sf, r, r.x + 1 + x, r.y + y, ch, at);
            }
    const tui_rect in = tui_rect_make(r.x + (art ? 18 : 0), r.y, r.w - (art ? 18 : 0), r.h);
    char t[64];
    const char *h = ls_chat_handle();
    snprintf(t, sizeof(t), "#%s", ls_chat_channel()[0] ? ls_chat_channel() : room(C.ch));
    tui_put_str(sf, in, in.x, in.y, t, ls_ink(LS_INK_STRONG, A(TUI_WHITE | TUI_BRIGHT)));
    if (C.ch == CH_AREA && C.area[0]) tui_put_str(sf, in, in.x + (int)strlen(t) + 1, in.y, "(about 600 km)", LS_ATTR_DIM);
    tui_put_str(sf, in, in.x, in.y + 1, "you are", LS_ATTR_DIM);
    tui_put_str(sf, in, in.x + 8, in.y + 1, h[0] ? h : "(once you join)", h[0] ? A(handle_hue(h) | TUI_BRIGHT) : LS_ATTR_FAINT);
    voices();
    snprintf(t, sizeof(t), "%d message%s, %d voice%s", V.msgs, V.msgs == 1 ? "" : "s", V.n, V.n == 1 ? "" : "s");
    tui_put_str(sf, in, in.x, in.y + 2, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), "%s  listen %s", ls_hub_online() ? "online" : "NO WI-FI", ls_chat_background() ? "on" : "off");
    tui_put_str(sf, in, in.x, in.y + 3, t, ls_ink_hue(A(ls_hub_online() ? TUI_GREEN : TUI_YELLOW | TUI_BRIGHT)));
}

static int start_per(int h) { const int p = V.n ? (h - 1) / V.n : 1; return p > 3 ? 3 : p < 1 ? 1 : p; }
/* Above the oldest message, when the held history does not fill the window:
   who is around, a lane each on one clock, and when they spoke last. */
static void draw_start(tui_surface *sf, tui_rect r)
{
    voices();
    if (!V.n || r.h < 4) return;
    const uint32_t now = (uint32_t)time(NULL);
    if (now < V.oldest || !V.oldest) return;
    const uint32_t from = V.oldest - 1, span = now - from > 60 ? now - from : 60;
    const int per = start_per(r.h);
    const int name = r.w >= 90 ? 24 : 19, lx = r.x + name, lw = r.w - name - 10;
    if (lw < 6) return;
    char t[48], age[8];
    const char *me = ls_chat_handle();
    ls_age_str(age, sizeof(age), V.oldest, now);
    tui_put_str(sf, r, r.x, r.y, "WHO SPOKE", ls_ink(LS_INK_CAPTION, A(TUI_CYAN | TUI_BRIGHT)));
    tui_hline(sf, r, lx, r.y, lw, '-', LS_ATTR_FAINT);
    tui_put_str(sf, r, lx, r.y, age, LS_ATTR_DIM);
    tui_put_str(sf, r, lx + lw - 3, r.y, "now", LS_ATTR_DIM);
    tui_put_str(sf, r, r.x + r.w - 9, r.y, " N   LAST", LS_ATTR_DIM);
    static float b[240];
    const int bins = lw * 2 < 240 ? lw * 2 : 240;
    for (int k = 0; k < V.n && 1 + (k + 1) * per <= r.h; k++) {
        const int y = r.y + 1 + k * per;
        const uint8_t hue = handle_hue(V.v[k].h) | TUI_BRIGHT;
        const bool mine = me[0] && !strcmp(V.v[k].h, me);
        snprintf(t, sizeof(t), "%.*s", name - 1, V.v[k].h);
        tui_put_str(sf, r, r.x, y, t, mine ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, hue)) : A(hue));
        memset(b, 0, sizeof(b));
        for (int i = 0; i < V.msgs; i++) if (V.m[i].who == k) {
            const int at = (int)((uint64_t)(V.m[i].ts - from) * (unsigned)(bins - 1) / span);
            for (int d = -1; d <= 0; d++) if (at + d >= 0 && at + d < bins) b[at + d]++;
        }
        const int lh = per > 1 ? 2 : 1;
        for (int x = lx; x < lx + lw; x += 2) tui_put_char(sf, r, x, y + lh - 1, '.', LS_ATTR_FAINT);
        for (int x = 0; x < lw; x++) {
            const float f = b[x * 2] > b[x * 2 + 1 < bins ? x * 2 + 1 : x * 2] ? b[x * 2] : b[x * 2 + 1 < bins ? x * 2 + 1 : x * 2];
            if (f > 0) ls_hills(sf, tui_rect_make(lx + x - (x == lw - 1), y, 2, lh), b + (x == lw - 1 ? x - 1 : x) * 2, NULL, 4, 0, lh, A(hue));
        }
        ls_age_str(age, sizeof(age), V.v[k].last, now);
        snprintf(t, sizeof(t), "%2d %6s", V.v[k].times, age);
        tui_put_str(sf, r, r.x + r.w - (int)strlen(t), y, t, LS_ATTR_DIM);
    }
}

/* The word looked for, lit where it stands in a line just written. */
static void light(tui_surface *sf, tui_rect r, int x, int y, const char *s)
{
    if (!C.find[0]) return;
    const int n = (int)strlen(C.find);
    for (const char *p = s; (p = has(p, C.find)); p += n) {
        char t[24];
        snprintf(t, sizeof(t), "%.*s", n, p);
        tui_put_str(sf, r, x + (int)(p - s), y, t, ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)));
    }
}

static void day_line(tui_surface *sf, tui_rect r, int y, uint32_t ts, uint32_t now)
{
    char t[32];
    const time_t at = (time_t)ts;
    struct tm m;
    localtime_r(&at, &m);
    if (day_of(ts) == day_of(now)) snprintf(t, sizeof(t), " TODAY ");
    else if (day_of(ts) == day_of(now - 86400u)) snprintf(t, sizeof(t), " YESTERDAY ");
    else strftime(t, sizeof(t), " %A %d %B ", &m);
    tui_hline(sf, r, r.x, y, r.w, '-', LS_ATTR_FAINT);
    tui_put_str(sf, r, r.x + (r.w - (int)strlen(t)) / 2, y, t, ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)));
}

static void draw_msgs(tui_surface *sf, tui_rect r)
{
    tui_fill(sf, r, ' ', TUI_DEFAULT_ATTR);
    C.list = r;
    layout(r.w);
    const int n = C.n;
    if (!n) {
        ls_hub_status_t st;
        ls_hub_status(&st);
        if (C.find[0]) { char t[48]; snprintf(t, sizeof(t), "No line has \"%s\"", C.find); ls_panel_notice(sf, r, "NOTHING FOUND", t, ""); }
        else if (C.ch == CH_ALL && C.way > W_WIFI) ls_panel_notice(sf, r, "NOTHING YET", C.way == W_MC ? "MESH keeps MeshCore's lines" : C.way == W_MT ? "MESHTASTIC hands its lines over" : "PARTY hands its lines over", "while it runs.");
        else if (!ls_hub_online()) ls_panel_notice(sf, r, "NO WI-FI", "Connect Wi-Fi in Settings", "to talk with everyone.");
        else if (st.state == LS_HUB_BUSY && !strcmp(st.what, "chat")) ls_panel_notice(sf, r, "JOINING", "Opening the room...", "");
        else ls_panel_notice(sf, r, "QUIET HERE", "Nobody has said anything yet.", "Say hello.");
        return;
    }
    const bool wide = r.w >= 80, all = C.ch == CH_ALL;
    const int tag = wide && all ? 3 : 0;
    if (C.up > C.total - r.h) C.up = C.total - r.h;
    if (C.up < 0) C.up = 0;
    const uint32_t now = (uint32_t)time(NULL);
    const char *me = ls_chat_handle();
    /* A history that does not fill the window stands under who spoke. */
    int start = 0;
    if (!all && !C.find[0] && !C.up && r.h - C.total >= 8) {
        voices();
        if (V.n) start = 2 + V.n * start_per(r.h - C.total - 1);
        if (start > r.h - C.total) start = r.h - C.total;
    }
    int y = start ? r.y + start + C.total : r.y + r.h + C.up;     /* the row under the newest message's last line */
    int i;
    for (i = n - 1; i >= 0 && y > r.y; i--) {
        const item_t *it = &s_item[i];
        y -= it->lines;
        if (y >= r.y + r.h) continue;           /* below the window: scrolled past */
        if (!fetch(it)) continue;
        const ls_inbox_msg_t *mm = it->way == W_WIFI ? NULL : &s_mesh[it->slot];
        const bool mine = mm ? (mm->flags & LS_INBOX_MINE) != 0 : me[0] && !strcmp(C.m.handle, me);
        const uint8_t hue = handle_hue(C.m.handle);
        const uint8_t way = ls_ink_hue(A(WAY_HUE[it->way] | TUI_BRIGHT));
        char age[8];
        ls_age_str(age, sizeof(age), now > 1600000000u ? it->ts : 0, now);
        const int k = ls_wrap_text(C.m.text, text_w(r.w), C.wrap[0], sizeof(C.wrap[0]), 12);
        int ty = y;
        if (it->day) { if (ty >= r.y) day_line(sf, r, ty, it->ts, now); ty++; }
        const bool pick = mm && C.pick == (int)mm->id;
        if (pick) ls_fill_dither(sf, tui_rect_intersect(tui_rect_make(r.x, ty, r.w, it->lines - it->day), r), LS_DITHER_LIGHT, WAY_HUE[it->way]);
        if (wide) {                             /* IRC: age, way, handle column, text */
            tui_put_str(sf, r, r.x, ty, age, LS_ATTR_FAINT);
            if (all) tui_put_str(sf, r, r.x + 5, ty, WAY_TAG[it->way], way);
            tui_put_str(sf, r, r.x + 5 + tag, ty, mine ? ">" : " ", A(TUI_WHITE | TUI_BRIGHT));
            tui_rect hc = tui_rect_make(r.x + 6 + tag, ty, 21, 1);
            tui_put_str(sf, tui_rect_intersect(hc, r), hc.x, ty, C.m.handle, A(hue | (mine ? TUI_BRIGHT : 0)));
            light(sf, tui_rect_intersect(hc, r), hc.x, ty, C.m.handle);
        } else {                                /* narrow: the handle over its words */
            if (mine) tui_put_str(sf, r, r.x, ty, "you", ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT)));
            tui_put_str(sf, r, r.x + (mine ? 4 : 0), ty, C.m.handle, A(hue | TUI_BRIGHT));
            light(sf, r, r.x + (mine ? 4 : 0), ty, C.m.handle);
            tui_put_str(sf, r, r.x + r.w - 4, ty, age, LS_ATTR_FAINT);
            if (all) {                          /* the way it came, and the channel or that it was private */
                char t[24];
                if (!mm) snprintf(t, sizeof(t), "#%.10s WF", relay());
                else snprintf(t, sizeof(t), "%.12s %s", mm->flags & LS_INBOX_DM ? "to you" : mm->chan_name, WAY_TAG[it->way]);
                if (mm && mine && (mm->flags & LS_INBOX_DM)) snprintf(t, sizeof(t), "private %s", WAY_TAG[it->way]);
                tui_put_str(sf, r, r.x + r.w - 5 - (int)strlen(t), ty, t, way);
            }
            ty++;
        }
        for (int l = 0; l < k && ty < r.y + r.h; l++, ty++)
            if (ty >= r.y) {
                const int x = wide ? r.x + 28 + tag : r.x + 2;
                tui_put_str(sf, r, x, ty, C.wrap[l], ls_ink(LS_INK_TEXT, A(mine ? TUI_WHITE | TUI_BRIGHT : TUI_WHITE)));
                light(sf, r, x, ty, C.wrap[l]);
            }
    }
    /* the whole history shown and room above it: who is around */
    if (start && i < 0) draw_start(sf, tui_rect_make(r.x, r.y, r.w, start - 1));
    if (all) { if (!C.up && !C.find[0] && !C.way && ls_inbox_unread()) ls_inbox_read_all(); return; }
    /* scrolled up: how many arrived below */
    if (ls_chat_get(ls_chat_count() - 1, &C.m)) {
        if (!C.up) C.seen[C.ch] = C.m.id;
        else if (C.m.id > C.seen[C.ch]) {
            char t[24];
            snprintf(t, sizeof(t), " v %lu new ", (unsigned long)(C.m.id - C.seen[C.ch]));
            tui_put_str(sf, r, r.x + r.w - (int)strlen(t), r.y + r.h - 1, t, ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)));
        }
    }
}

/* ALL's head: the ways a line can come, how many came by each and when over
   the last day. A tap keeps one of them. */
static void draw_ways(tui_surface *sf, tui_rect r)
{
    const int w = r.w / 4;
    float top = 1;
    for (int k = 1; k < 5; k++) for (int h = 0; h < 24; h++) if (s_hour[k][h] > top) top = s_hour[k][h];
    for (int k = 1; k < 5; k++) {
        const tui_rect t = tui_rect_make(r.x + (k - 1) * w, r.y, w - 1, r.h);
        const bool on = C.way == k;
        const bool live = k == W_WIFI ? ls_hub_online() : k == W_MC ? ls_inbox_live(LS_NODE_NET_MESHCORE) || ls_inbox_tx(LS_NODE_NET_MESHCORE) : ls_inbox_live(k == W_MT ? LS_NODE_NET_MESHTASTIC : LS_NODE_NET_PARTY);
        const uint8_t hue = WAY_HUE[k];
        char s[16];
        C.ways[k - 1] = t;
        if (r.h >= 3) ls_fill_dither(sf, t, on ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, live || s_by[k] ? hue : TUI_BLUE);
        snprintf(s, sizeof(s), t.w >= 13 ? " %s " : "%s", WAY[k]);
        tui_put_str(sf, t, t.x, t.y, s, on ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT)) : ls_ink_hue(A(hue | TUI_BRIGHT)));
        snprintf(s, sizeof(s), " %d ", s_by[k]);
        if (r.h < 3) { tui_put_str(sf, t, t.x + (int)strlen(WAY[k]) + 1, t.y, s, A(TUI_WHITE | TUI_BRIGHT)); continue; }
        if (s_by[k]) ls_hills(sf, tui_rect_make(t.x, t.y + 1, t.w, t.h - 2), s_hour[k], NULL, 24, 0, top, ls_ink_hue(A(hue | TUI_BRIGHT)));
        tui_put_str(sf, t, t.x, t.y + t.h - 1, s, A(TUI_WHITE | TUI_BRIGHT));
        const char *st = live ? " ON " : " OFF ";
        tui_put_str(sf, t, t.x + t.w - (int)strlen(st), t.y + t.h - 1, st, live ? ls_ink_hue(A(TUI_GREEN | TUI_BRIGHT)) : LS_ATTR_DIM);
    }
}

/* A place written in a line as "28.54, -81.38", or the sender's last one. */
static bool place(double *lat, double *lon, bool *said_it)
{
    for (const char *p = C.to.text; *p; p++) {
        if (*p != '-' && !isdigit((unsigned char)*p)) continue;
        char *e, *f;
        const double a = strtod(p, &e);
        if (e - p >= 5 && memchr(p, '.', (size_t)(e - p))) {
            while (*e == ' ') e++;
            if (*e == ',') e++;
            const double b = strtod(e, &f);
            if (f - e >= 5 && memchr(e, '.', (size_t)(f - e)) && a >= -90 && a <= 90 && b >= -180 && b <= 180) { *lat = a; *lon = b; *said_it = true; return true; }
        }
        while (p[1] && (isdigit((unsigned char)p[1]) || p[1] == '.')) p++;
    }
    ls_node_t n;
    *said_it = false;
    if (!ls_nodes_get(C.to.net, C.to.from ? C.to.from : C.to.peer, &n) || !(n.flags & LS_NODE_F_POS)) return false;
    *lat = n.lat_e7 / 1e7; *lon = n.lon_e7 / 1e7;
    return true;
}

static void card_map(void)
{
    double lat, lon;
    bool in_text;
    if (!place(&lat, &lon, &in_text)) return;
    ls_map_center(lat, lon);
    ls_app_open_id("map");
}

/* The line picked: who sent it, how it was heard and where they are. */
static void draw_card(tui_surface *sf, tui_rect r)
{
    const int way = way_of(C.to.net);
    char t[96];
    snprintf(t, sizeof(t), "%.23s / %s", C.to.name, WAY[way]);
    ls_panel_box(sf, r, t, WAY_HUE[way]);
    const tui_rect c = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    int x = c.x;
    if (C.to.hops != 255 && !(C.to.flags & LS_INBOX_MINE)) {
        if (C.to.hops) snprintf(t, sizeof(t), "%d HOP%s", C.to.hops, C.to.hops == 1 ? "" : "S"); else snprintf(t, sizeof(t), "DIRECT");
        tui_put_str(sf, c, x, c.y, t, ls_ink_hue(A(TUI_GREEN | TUI_BRIGHT)));
        x += (int)strlen(t) + 2;
    }
    if (C.to.rssi_tenths) {
        snprintf(t, sizeof(t), "%d dBm  %d.%d dB SNR", C.to.rssi_tenths / 10, C.to.snr_tenths / 10, abs(C.to.snr_tenths % 10));
        tui_put_str(sf, c, x, c.y, t, A(TUI_WHITE));
        const float q = (C.to.rssi_tenths / 10.0f + 125.0f) / 75.0f;
        x += (int)strlen(t) + 2;
        if (c.x + c.w - x >= 8) ls_meter_ascii(sf, c, x, c.y, c.x + c.w - x, q < 0 ? 0 : q > 1 ? 1 : q, TUI_GREEN | TUI_BRIGHT);
    }
    double lat, lon;
    double me[2];
    bool in_text;
    if (!place(&lat, &lon, &in_text)) { tui_put_str(sf, c, c.x, c.y + 1, "NO POSITION HEARD", LS_ATTR_DIM); return; }
    snprintf(t, sizeof(t), in_text ? "PLACE IN THE LINE" : "LAST POSITION");
    if (ls_location_here(&me[0], &me[1]) != LS_LOC_SRC_NONE) {
        const float km = ls_location_km(me[0], me[1], lat, lon);
        const size_t at = strlen(t);
        if (ls_units_imperial()) snprintf(t + at, sizeof(t) - at, "  %.1f mi away", (double)(km * 0.62137f));
        else snprintf(t + at, sizeof(t) - at, "  %.1f km away", (double)km);
    }
    tui_put_str(sf, c, c.x, c.y + 1, t, A(TUI_WHITE | TUI_BRIGHT));
    tui_put_str(sf, c, c.x + c.w - 8, c.y + 1, " ON MAP ", ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT)));
    C.card = r;
}

/* The line under a finger becomes the one answered; again lets it go. */
static void pick_at(int row)
{
    int y = C.list.y + C.list.h + C.up;
    for (int i = C.n - 1; i >= 0; i--) {
        y -= s_item[i].lines;
        if (row < y) continue;
        if (s_item[i].way == W_WIFI) { C.pick = 0; return; }
        const ls_inbox_msg_t *m = &s_mesh[s_item[i].slot];
        if (C.pick == (int)m->id) C.pick = 0;
        else { C.pick = (int)m->id; C.to = *m; }
        return;
    }
}

static void say_in(char *t, size_t n, const char *in)
{
    if (C.pick) snprintf(t, n, "TO %.18s BY %s", (C.to.flags & LS_INBOX_DM) || !C.to.chan_name[0] ? C.to.name : C.to.chan_name, WAY[way_of(C.to.net)]);
    else if (C.ch == CH_ALL) snprintf(t, n, "%s #%.12s", in, relay());
    else snprintf(t, n, "%s #%.12s", in, room(C.ch)[0] ? (C.ch == CH_AREA ? "area" : room(C.ch)) : "global");
}

static void draw_compose(tui_surface *sf, tui_rect r)
{
    char t[40], lines[2][96];
    say_in(t, sizeof(t), "SAY IN");
    ls_panel_box(sf, r, t, C.sending ? TUI_GREEN : TUI_CYAN);
    const int len = (int)strlen(C.draft);
    snprintf(t, sizeof(t), " %d/280 ", len);
    tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), r.y, t, ls_ink_hue(A(len > 260 ? TUI_YELLOW | TUI_BRIGHT : TUI_WHITE)));
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    C.compose = r;
    if (!len) { tui_put_str(sf, in, in.x, in.y, ls_tui_keyboard_mode() ? "Type, ENTER sends." : "Tap here to type.", LS_ATTR_FAINT); return; }
    /* the end of what is being typed, where the cursor is */
    const int w = in.w, rows = in.h < 2 ? in.h : 2;
    const char *s = C.draft;
    if (len > w * rows - 1) s += len - (w * rows - 1);
    for (int i = 0; i < rows; i++) {
        snprintf(lines[i], sizeof(lines[i]), "%.*s", w, (int)strlen(s) > i * w ? s + i * w : "");
        tui_put_str(sf, in, in.x, in.y + i, lines[i], C.sending ? LS_ATTR_DIM : ls_ink(LS_INK_TEXT, A(TUI_WHITE | TUI_BRIGHT)));
    }
    const int cl = (int)strlen(s);
    if (!C.sending && cl / w < rows) tui_put_char(sf, in, in.x + cl % w, in.y + cl / w, '_', A(TUI_CYAN | TUI_BRIGHT));
}

/* What became of the last line handed to a mesh, for a while. */
static bool said(void) { return C.said[0] && esp_timer_get_time() - C.said_at < 6000000; }

/* The line under it all: why the last one did not go. */
static const char *message(const ls_hub_status_t *st, char *t, size_t n, uint8_t *at)
{
    *at = ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT));
    if (C.why[0]) { snprintf(t, n, "Not sent: %s", C.why); return t; }
    if (said()) return C.said;
    if (!strcmp(st->what, "chat") && st->state == LS_HUB_FAIL) return st->text;
    return "";
}

#if LS_TUI_HAS_COMPACT
/* The desk window: Chat and Room menus over one toolbar. Letters are the
   message being typed, so every menu row and key is a command of its own. */
enum { DC_TYPE, DC_SEND, DC_NEXT, DC_LISTEN, DC_PREV, DC_NEWEST, DC_ROOM = 10 };
static bool key(ls_tk_t k, char ch);
static void send(void);
static void type(void);
static void room_next(int d);
static void listen_toggle(void);
static void desk_cmd(int id)
{
    switch (id) {
    case DC_TYPE: type(); break;
    case DC_SEND: send(); break;
    case DC_NEXT: room_next(1); break;
    case DC_PREV: room_next(-1); break;
    case DC_LISTEN: listen_toggle(); break;
    case DC_NEWEST: C.up = 0; break;
    default: if (id >= DC_ROOM && id < DC_ROOM + CH_N && room(id - DC_ROOM)[0]) go(id - DC_ROOM); break;
    }
}
static const char *const DESK_MENUS[] = { "Chat", "Room" };
static void desk_fill(int menu, ls_dui_menu_t *m)
{
    if (menu == 0) {
        ls_dui_menu_item(m, "Send", "Enter", LS_DAB_CMD(DC_SEND), !C.draft[0] || C.sending ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "On-screen keyboard...", NULL, LS_DAB_CMD(DC_TYPE), C.sending ? LS_DUI_OFF : 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Listen in the background", NULL, LS_DAB_CMD(DC_LISTEN), ls_chat_background() ? LS_DUI_CHECK : 0);
    } else {
        for (int c = 0; c < CH_N; c++) {
            char t[24];
            snprintf(t, sizeof(t), c == CH_ALL ? "All" : "#%s", room(c)[0] ? (c == CH_AREA ? "area" : room(c)) : c == CH_CC ? "country" : "area");
            ls_dui_menu_item(m, t, NULL, LS_DAB_CMD(DC_ROOM + c), (room(c)[0] ? 0 : LS_DUI_OFF) | (c == C.ch ? LS_DUI_CHECK : 0));
        }
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Next room", "Tab", LS_DAB_CMD(DC_NEXT), 0);
        ls_dui_menu_item(m, "Previous room", "Left", LS_DAB_CMD(DC_PREV), 0);
        ls_dui_menu_item(m, "Newest messages", "End", LS_DAB_CMD(DC_NEWEST), 0);
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 2, desk_fill, key, desk_cmd, TUI_CYAN };
#endif

/* A desk window: the rooms are tabs over a page with the talk in a white
   well and the line being typed in a sunken edit under it. */
static void draw_desk(tui_surface *sf, tui_rect area, const ls_hub_status_t *st, const ls_btn_t *btn, int nb)
{
    tui_fill(sf, area, ' ', TUI_DEFAULT_ATTR);
    const tui_rect whole = area;
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        (void)btn; (void)nb;
        char rv[16];
        snprintf(rv, sizeof(rv), "#%.8s", C.ch == CH_AREA ? "area" : room(C.ch));
        const ls_btn_t db[] = {
            { "Send", NULL, 0, false, !C.draft[0] || C.sending, false },
            { "Keyboard", NULL, 0, false, C.sending, false },
            { "Next room", NULL, 0, false, false, false },
            { "Listen", ls_chat_background() ? "on" : "off", 0, ls_chat_background(), false, false },
        };
        static const int ids[] = { LS_DAB_CMD(DC_SEND), LS_DAB_CMD(DC_TYPE), LS_DAB_CMD(DC_NEXT), LS_DAB_CMD(DC_LISTEN) };
        area = ls_dab_frame_ids(sf, area, &DAB, db, ids, 4, rv);
        area = tui_rect_make(area.x, area.y - 1, area.w, area.h + 1);   /* the tab strip below takes the next row */
    } else
#endif
    ls_btn_bar_raised_row(sf, tui_rect_make(area.x, area.y, area.w, 1), btn, nb, -1);
    char names[CH_N][24];
    const char *np[CH_N];
    for (int c = 0; c < CH_N; c++) {
        const int u = unread(c);
        const char *nm = c == CH_AREA ? "area" : room(c);
        if (!room(c)[0]) snprintf(names[c], sizeof(names[c]), "#%s", c == CH_CC ? "country" : "area");
        else if (u) snprintf(names[c], sizeof(names[c]), "#%s %d", nm, u > 99 ? 99 : u);
        else snprintf(names[c], sizeof(names[c]), "#%s", nm);
        if (c == CH_ALL) { if (u) snprintf(names[c], sizeof(names[c]), "All %d", u > 99 ? 99 : u); else snprintf(names[c], sizeof(names[c]), "All"); }
        np[c] = names[c];
    }
    int16_t tx[CH_N], tw[CH_N];
    const tui_rect tabs = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    tui_rect page = ls_dui_tabs(sf, tabs, np, CH_N, C.ch, tx, tw);
    C.tab_y = tabs.y;
    for (int c = 0; c < CH_N; c++) { C.tab_x[c] = tx[c] >= 0 ? tx[c] : -100; C.tab_w[c] = tw[c]; }
    const char *h = ls_chat_handle();
    if (h[0] && area.w >= 60) {          /* who you are, beside the tabs */
        tui_put_str(sf, tabs, tabs.x + tabs.w - (int)strlen(h) - 1, tabs.y + 1, h, A(handle_hue(h) | TUI_BRIGHT));
        tui_put_str(sf, tabs, tabs.x + tabs.w - (int)strlen(h) - 9, tabs.y + 1, "you are", ls_ink(LS_INK_TEXT, LS_ATTR_DIM));
    }
    if (page.w < 20 || page.h < 8) return;
    page = tui_rect_make(page.x + 1, page.y, page.w - 2, page.h);
    if (page.h >= 30) {                 /* tall: the bubbles and the room's particulars */
        const tui_rect g = ls_dui_group(sf, tui_rect_make(page.x, page.y, page.w, 6), "Room");
        draw_head(sf, tui_rect_make(g.x + 1, g.y, g.w - 1, g.h));
        page.y += 6;
        page.h -= 6;
    }
    char t[40], lines[2][96];
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        /* the talk in a well, the line being typed in one sunken edit field */
        const tui_rect mr = ls_dui_well(sf, tui_rect_make(page.x, page.y, page.w, page.h - 2), NULL);
        draw_msgs(sf, tui_rect_make(mr.x + 1, mr.y, mr.w - 1, mr.h));
        const int fy = page.y + page.h - 1;
        say_in(t, sizeof(t) - 1, "Say in");
        strcat(t, ":");
        tui_put_str(sf, page, page.x, fy, t, ls_ink(LS_INK_TEXT, TUI_DEFAULT_ATTR));
        const int len = (int)strlen(C.draft);
        char cnt[12];
        snprintf(cnt, sizeof(cnt), "%d/280", len);
        const int fx = page.x + (int)strlen(t) + 1, fw = page.w - (fx - page.x) - (int)strlen(cnt) - 1;
        tui_put_str(sf, page, page.x + page.w - (int)strlen(cnt), fy, cnt, ls_ink_hue(A(len > 260 ? TUI_YELLOW | TUI_BRIGHT : TUI_WHITE)));
        const tui_rect in = ls_dui_field(sf, page, fx, fy, fw);
        C.compose = tui_rect_make(fx, fy, fw, 1);
        if (!len) tui_put_str(sf, in, in.x, in.y, LS_KEYS("Type here; Enter sends.", "Tap here to type."), LS_ATTR_DIM);
        else {
            const char *s = C.draft;
            if (len > in.w - 1) s += len - (in.w - 1);
            tui_put_str(sf, in, in.x, in.y, s, C.sending ? LS_ATTR_DIM : ls_ink(LS_INK_TEXT, A(TUI_WHITE | TUI_BRIGHT)));
            if (!C.sending) tui_put_char(sf, in, in.x + (int)strlen(s), in.y, ' ', ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)));
        }
        uint8_t at;
        char mt[96];
        ls_tui_status_set(message(st, mt, sizeof(mt), &at), NULL);
        ls_dab_end(sf, whole, &DAB);
        return;
    }
#endif
    (void)whole;
    const tui_rect comp = tui_rect_make(page.x, page.y + page.h - 4, page.w, 4);
    const tui_rect mr = ls_dui_well(sf, tui_rect_make(page.x, page.y, page.w, page.h - 4), NULL);
    draw_msgs(sf, tui_rect_make(mr.x + 1, mr.y, mr.w - 1, mr.h));
    say_in(t, sizeof(t), "Say in");
    const tui_rect in0 = ls_dui_well(sf, comp, t);
    const tui_rect in = tui_rect_make(in0.x + 1, in0.y, in0.w - 2, in0.h);
    C.compose = comp;
    const int len = (int)strlen(C.draft);
    snprintf(t, sizeof(t), " %d/280 ", len);
    tui_put_str(sf, comp, comp.x + comp.w - 1 - (int)strlen(t), comp.y, t, ls_ink_hue(A(len > 260 ? TUI_YELLOW | TUI_BRIGHT : TUI_WHITE)));
    if (!len) tui_put_str(sf, in, in.x, in.y, LS_KEYS("Type, ENTER sends.", "Tap here to type."), LS_ATTR_DIM);
    else {
        const int w = in.w, rows = in.h < 2 ? in.h : 2;
        const char *s = C.draft;
        if (len > w * rows - 1) s += len - (w * rows - 1);
        for (int i = 0; i < rows; i++) {
            snprintf(lines[i], sizeof(lines[i]), "%.*s", w, (int)strlen(s) > i * w ? s + i * w : "");
            tui_put_str(sf, in, in.x, in.y + i, lines[i], C.sending ? LS_ATTR_DIM : ls_ink(LS_INK_TEXT, A(TUI_WHITE | TUI_BRIGHT)));
        }
        const int cl = (int)strlen(s);
        if (!C.sending && cl / w < rows) tui_put_char(sf, in, in.x + cl % w, in.y + cl / w, ' ', ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)));
    }
    uint8_t at;
    char mt[96];
    const char *m = message(st, mt, sizeof(mt), &at);
    ls_tui_status_set(m, NULL);
}

#pragma weak ls_mesh_get_stats
#pragma weak ls_mesh_peers
/* Rooms are out of reach, the mesh is not: how the W16 is set and what it heard. */
static int draw_ears(tui_surface *sf, tui_rect r, int y)
{
    if (!ls_mesh_listen_only() || !ls_mesh_get_stats || !ls_mesh_peers) return y;
    EXT_RAM_BSS_ATTR static ls_mesh_peer_t peer[LS_MESH_MAX_PEERS];
    ls_mesh_stats_t st;
    ls_mesh_get_stats(&st);
    char t[40];
    sq_rule(sf, r, y, "MESH", !st.running ? "OFF" : st.receiving ? "LISTENING" : "TUNING", TUI_YELLOW);
    const struct { const char *what; unsigned long n; uint8_t hue; } R[2] = {
        { "packets heard", (unsigned long)st.rx_packets, TUI_GREEN },
        { "nodes known", (unsigned long)ls_mesh_peers(peer, LS_MESH_MAX_PEERS), TUI_MAGENTA } };
    for (int i = 0; i < 2; i++) {
        tui_put_str(sf, r, r.x + 1, y + 2 + 2 * i, ls_tr(R[i].what), SQ_INK(TUI_WHITE));
        snprintf(t, sizeof(t), "%lu", R[i].n);
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y + 2 + 2 * i, t, SQ_BRIGHT(R[i].hue));
    }
    return y + 7;
}

/* No room to read: what the radio brought in last, who by and when. */
static void draw_radio(tui_surface *sf, tui_rect r, bool module)
{
    EXT_RAM_BSS_ATTR static ls_inbox_thread_t th[LS_INBOX_THREADS];
    tui_put_str(sf, r, r.x + 1, r.y + 1, module ? "NO WI-FI ADD-ON" : "NO WI-FI", SQ_BRIGHT(TUI_YELLOW));
    const int top = module ? draw_ears(sf, r, r.y + 3) : r.y + 3, n = ls_inbox_threads(th, LS_INBOX_THREADS);
    if (n < 1) return;
    char t[64], when[16];
    snprintf(t, sizeof(t), "%d", n);
    sq_rule(sf, r, top, "LAST BY RADIO", t, TUI_GREEN);
    const uint32_t now = ls_inbox_now();
    for (int i = 0, y = top + 1; i < n && y + 1 < r.y + r.h; i++, y += 3) {
        if (!th[i].last[0]) { y -= 3; continue; }
        const char *who = th[i].name[0] ? th[i].name : "everyone";
        tui_put_str(sf, r, r.x + 1, y, who, SQ_BRIGHT(handle_hue(who)));
        when[0] = 0;
        if (th[i].unix && now >= th[i].unix) {
            const uint32_t s = now - th[i].unix;
            snprintf(when, sizeof(when), s < 3600 ? "%lum" : s < 86400 ? "%luh" : "%lud", (unsigned long)(s < 3600 ? s / 60 : s < 86400 ? s / 3600 : s / 86400));
        }
        snprintf(t, sizeof(t), "%.8s %s", ls_inbox_net_tag(th[i].nets), when);
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y, t, LS_ATTR_DIM);
        snprintf(t, sizeof(t), "%.*s", r.w - 4, th[i].last);
        tui_put_str(sf, r, r.x + 3, y + 1, t, SQ_INK(TUI_WHITE));
    }
}

/* A square face: the rooms and who you are on one row, the talk, and the line
   to type on with the one key it needs beside it. */
static void draw_square(tui_surface *sf, tui_rect a, const ls_hub_status_t *st)
{
    const bool all = C.ch == CH_ALL;         /* mesh and rooms on one line: a reply needs no Wi-Fi */
    const bool rooms = all || ls_hub_online() || ls_chat_count() || ls_inbox_seq() || !sq_no_wifi_module();
    const int th = rooms ? SQ_TAB_ROWS : 0;
    char t[80];
    if (rooms) {
        tui_rect hit[CH_N];
        tui_rect row = tui_rect_make(a.x, a.y, a.w, SQ_TAB_ROWS);
        for (int c = 0; c < CH_N; c++) {
            const int u = c == C.ch ? 0 : unread(c);
            const char *r = !room(c)[0] ? c == CH_CC ? "country" : "area" : c == CH_AREA ? "area" : room(c);
            char label[16], count[8] = "";
            hit[c] = ls_key_slot(row, CH_N, c);
            snprintf(label, sizeof(label), "#%s", r);
            if (u) snprintf(count, sizeof(count), "%d", u > 99 ? 99 : u);
            ls_key_paint(sf, hit[c], label, count, c == C.ch ? TUI_GREEN : TUI_CYAN,
                         c == C.ch, "page", ls_key_split(row.w, CH_N, c));
        }
        C.tab_y = a.y;
        for (int c = 0; c < CH_N; c++) C.tab_x[c] = hit[c].x, C.tab_w[c] = hit[c].w;
    }
    const bool online = all || ls_hub_online();
    const bool module = !online && sq_no_wifi_module();
    const bool deaf = module && !C.draft[0] && !ls_lora_present() && ls_lora_fitted() == LS_LORA_CHIP_NONE;     /* nothing here can say a word */
    const int cy = a.y + a.h - (deaf && !ls_mesh_listen_only() ? 1 : 4);
    tui_rect mr = tui_rect_make(a.x + 1, a.y + (th ? th : 1), a.w - 2, cy - a.y - (th ? th : 1));
    C.card = tui_rect_make(0, 0, 0, 0);
    if (all) {
        layout(mr.w);
        draw_ways(sf, tui_rect_make(a.x, mr.y, a.w, 4));
        mr.y += 4; mr.h -= 4;
        if (C.pick && mr.h >= 9) {
            draw_card(sf, tui_rect_make(a.x, mr.y + mr.h - 4, a.w, 4));
            mr.h -= 4;
        }
    }
    if (all || ls_chat_count()) {                  /* a finger carries the talk a line per row */
        layout(mr.w);
        const int last = C.total > mr.h ? C.total - mr.h : 0;
        int first = last - (C.up > last ? last : C.up);
        if (ls_drag_scroll(&C.drag, mr, 1, &first, C.total, mr.h)) C.up = last - first;
    }
    const bool bare = !all && !online && !ls_chat_count();
    if (bare) draw_radio(sf, mr, module); else draw_msgs(sf, mr);
    C.compose = C.side = (tui_rect){0};
    if (deaf && ls_mesh_listen_only()) {        /* no Wi-Fi, but the W16 hears the mesh */
        C.side = tui_rect_make(a.x + 1, a.y + a.h - 4, a.w - 2, 4);
        sq_key(sf, a, C.side, "OPEN MESH", "the W16 listens", TUI_YELLOW, false);
    }
    if (deaf) return;
    /* what went wrong, for as long as it is so, in the rule over the line */
    uint8_t at;
    const char *m = message(st, t, sizeof(t), &at);
    const int kw = !online || C.draft[0] ? 10 : 0;
    const tui_rect c = tui_rect_make(a.x, cy, a.w - kw, 4);
    ls_rframe(sf, a, c, '-', SQ_BRIGHT(C.sending ? TUI_GREEN : online ? TUI_CYAN : TUI_BLACK));
    C.compose = c;
    const tui_rect in = tui_rect_make(c.x + 2, c.y + 1, c.w - 4, 2);
    const int len = (int)strlen(C.draft);
    if (!len) {
        char to[40];
        say_in(to, sizeof(to), "");
        snprintf(t, sizeof(t), "%s ", to[0] == ' ' ? to + 1 : to);
        tui_put_str(sf, in, in.x, in.y, t, online ? SQ_INK(TUI_CYAN) : LS_ATTR_DIM);
        if (online) tui_put_char(sf, in, in.x + (int)strlen(t), in.y, '_', SQ_BRIGHT(TUI_GREEN));
        const char *h = ls_chat_handle();
        if (rooms && h[0]) tui_put_str(sf, in, in.x + in.w - (int)strlen(h), in.y + 1, h, A(handle_hue(h) | TUI_BRIGHT));
    } else {
        const char *s = C.draft + (len > in.w * 2 ? len - in.w * 2 : 0);
        for (int i = 0; i < 2 && (int)strlen(s) > i * in.w; i++) {
            char line[64];
            snprintf(line, sizeof(line), "%.*s", in.w < 63 ? in.w : 63, s + i * in.w);
            tui_put_str(sf, in, in.x, in.y + i, line, C.sending ? LS_ATTR_DIM : SQ_BRIGHT(TUI_WHITE));
        }
        char n[16];
        snprintf(n, sizeof(n), " %d/280 ", len);
        tui_put_str(sf, c, c.x + c.w - 2 - (int)strlen(n), c.y + 3, n, SQ_INK(len > 260 ? TUI_YELLOW : TUI_WHITE));
    }
    if (no_place && !C.why[0]) { m = "That room needs a place: SET HOME in MAP"; at = SQ_BRIGHT(TUI_YELLOW); }
    if (at != A(TUI_CYAN) && (online || no_place)) {
        char w[48];
        snprintf(w, sizeof(w), " %.*s ", c.w - 4 < 45 ? c.w - 4 : 45, m);
        tui_put_str(sf, c, c.x + 2, c.y, w, at);
    }
    C.side = tui_rect_make(a.x + a.w - kw, cy, kw, kw ? 4 : 0);
    if (!online) sq_key(sf, a, C.side, module ? "MESH" : "WI-FI", module ? "by radio" : "not on", TUI_YELLOW, false);
    else if (kw) sq_key(sf, a, C.side, C.sending ? "SENDING" : "SEND", "to all", TUI_GREEN, C.sending);
}

static int buttons(ls_btn_t *b)
{
    int n = 0;
    b[n++] = (ls_btn_t){.label = "TYPE", .value = "KEYS"};
    b[n++] = (ls_btn_t){.label = "SEND", .value = C.sending ? "..." : "ENTER", .dim = !C.draft[0] || C.sending};
    snprintf(C.room_v, sizeof(C.room_v), C.ch == CH_ALL ? "ALL" : "#%.8s", C.ch == CH_AREA ? "area" : room(C.ch));
    b[n++] = (ls_btn_t){.label = "ROOM", .value = C.room_v};
    b[n++] = (ls_btn_t){.label = "FIND", .value = C.find[0] ? C.find : NULL, .on = C.find[0] != 0};
    b[n++] = (ls_btn_t){.label = "LISTEN", .value = ls_chat_background() ? "ON" : "OFF", .on = ls_chat_background()};
    return n;
}

static void draw(tui_surface *sf, tui_rect area)
{
    ls_hub_status_t st;
    ls_hub_status(&st);
    if (C.sending && esp_timer_get_time() - C.send_at > 30000000) { C.sending = false; snprintf(C.why, sizeof(C.why), "no answer from the hub"); }
    if (C.sending && st.seq != C.send_seq && !strcmp(st.what, "chat") && st.state != LS_HUB_BUSY) {
        C.sending = false;
        if (st.state == LS_HUB_OK) { C.draft[0] = 0; C.why[0] = 0; C.up = 0; }
        else snprintf(C.why, sizeof(C.why), "%s", st.text);    /* slow down, links, language: the words stay */
    }
    if ((!C.cc[0] || !C.area[0]) && esp_timer_get_time() - C.here_at > 5000000) here();
    ls_btn_t btn[5];
    const int nb = buttons(btn);
    if (ls_tui_compact()) { draw_desk(sf, area, &st, btn, nb); return; }
    if (ls_tui_is_square()) {
        draw_square(sf, area, &st);
        ls_btn_bar_raised(sf, tui_rect_make(area.x, area.y, area.w, 0), btn, nb, -1);
        return;
    }
    const int bar_h = ls_btn_raised_height(area, nb);
    const tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    const tui_rect msg = tui_rect_make(area.x, bar.y - 1, area.w, 1);
    const tui_rect comp = tui_rect_make(area.x, msg.y - 4, area.w, 4);
    const int head_h = area.h >= 40 ? 4 : 0;
    if (head_h && C.ch != CH_ALL) draw_head(sf, tui_rect_make(area.x, area.y, area.w, head_h));
    const tui_rect tabs = tui_rect_make(area.x, area.y + (C.ch == CH_ALL ? 0 : head_h + (head_h ? 1 : 0)), area.w, 1);
    draw_tabs(sf, tabs);
    if (!head_h && ls_chat_handle()[0] && area.w >= 60) {     /* no room for the header: who you are, on the tab row */
        const char *h = ls_chat_handle();
        tui_put_str(sf, tabs, tabs.x + tabs.w - (int)strlen(h) - 1, tabs.y, h, A(handle_hue(h) | TUI_BRIGHT));
        tui_put_str(sf, tabs, tabs.x + tabs.w - (int)strlen(h) - 9, tabs.y, "you are", LS_ATTR_DIM);
    }
    tui_hline(sf, area, area.x, tabs.y + 1, area.w, '-', ls_ink(LS_INK_RULE, LS_ATTR_FAINT));
    tui_rect mr = tui_rect_make(area.x + 1, tabs.y + 2, area.w - 2, comp.y - tabs.y - 2);
    C.card = tui_rect_make(0, 0, 0, 0);
    if (C.ch == CH_ALL) {
        const int wh = head_h ? 5 : area.h >= 20 ? 4 : 1;
        layout(mr.w);
        draw_ways(sf, tui_rect_make(area.x, mr.y, area.w, wh));
        mr.y += wh; mr.h -= wh;
        if (C.pick && mr.h >= 9) {
            draw_card(sf, tui_rect_make(area.x, mr.y + mr.h - 4, area.w, 4));
            mr.h -= 4;
        }
    }
    tui_rect hole;                       /* a landscape camera hole at the edge: the text wraps short of it */
    if (ls_tui_cutout(&hole) && hole.x > mr.x && hole.x < mr.x + mr.w && hole.y < mr.y + mr.h && hole.y + hole.h > mr.y)
        mr.w = hole.x - 1 - mr.x;
    draw_msgs(sf, mr);
    draw_compose(sf, comp);
    tui_fill(sf, msg, ' ', TUI_DEFAULT_ATTR);
    if (C.why[0]) {
        char t[96];
        snprintf(t, sizeof(t), "Not sent: %s", C.why);
        ls_safe_line(sf, msg, msg.y, t, ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)));
    } else if (said()) ls_safe_line(sf, msg, msg.y, C.said, ls_ink_hue(A(TUI_GREEN | TUI_BRIGHT)));
    else if (!strcmp(st.what, "chat") && st.state == LS_HUB_FAIL) ls_safe_line(sf, msg, msg.y, st.text, ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)));
    ls_btn_bar_raised_row(sf, bar, btn, nb, -1);
}

/* --------------------------------------------------------------- input -- */

static void send(void)
{
    if (!C.draft[0] || C.sending) return;
    C.why[0] = 0;
    if (C.pick) {
        bool ok;
        const char *t = ls_inbox_answer(&C.to, C.draft, &ok);
        if (ok) { snprintf(C.said, sizeof(C.said), "%s", t); C.said_at = esp_timer_get_time(); C.draft[0] = 0; C.up = 0; }
        else snprintf(C.why, sizeof(C.why), "%s", t);
        return;
    }
    if (!ls_chat_send(C.draft)) { snprintf(C.why, sizeof(C.why), "%s", ls_hub_online() ? "still joining" : "no Wi-Fi"); return; }
    ls_hub_status_t st;
    ls_hub_status(&st);
    C.send_seq = st.seq;
    C.send_at = esp_timer_get_time();
    C.sending = true;
}

/* With no keyboard but the glass, its OK is the ENTER that sends. */
static void typed(const char *t) { snprintf(C.draft, sizeof(C.draft), "%s", t); if (ls_tui_is_square()) send(); }

static void type(void) { if (!C.sending) ls_keyboard_open_plain("SAY SOMETHING", C.draft, LS_CHAT_TEXT - 1, typed); }

static void room_next(int d)
{
    for (int k = 1; k <= CH_N; k++) {
        const int c = (C.ch + d * k + CH_N * 2) % CH_N;
        if (room(c)[0]) { go(c); return; }
    }
}

static void found(const char *t) { snprintf(C.find, sizeof(C.find), "%s", t ? t : ""); C.cache_w = 0; C.up = 0; }
static void find(void) { if (C.find[0]) found(""); else ls_keyboard_open_plain("FIND A WORD OR A NAME", "", (int)sizeof(C.find) - 1, found); }

static void listen_toggle(void) { ls_chat_set_background(!ls_chat_background()); }

static bool key(ls_tk_t k, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_key(&DAB, k, ch)) return true;
#endif
    const int len = (int)strlen(C.draft);
    switch (k) {
    case LS_TK_UP:         C.up++; return true;
    case LS_TK_DOWN:       C.up--; return true;
    case LS_TK_WHEEL_UP:   C.up += 3; return true;
    case LS_TK_WHEEL_DOWN: C.up -= 3; return true;
    case LS_TK_PGUP:       C.up += C.list.h - 1; return true;
    case LS_TK_PGDN:       C.up -= C.list.h - 1; return true;
    case LS_TK_END:        C.up = 0; return true;
    case LS_TK_ESC:                              /* out of an answer, then of a search */
        if (C.pick) { C.pick = 0; return true; }
        if (C.find[0]) { found(""); return true; }
        return false;
    case LS_TK_LEFT:       room_next(-1); return true;
    case LS_TK_RIGHT: case LS_TK_TAB: room_next(1); return true;
    /* On the desk a keyboard types straight into the field: an Enter on the
       empty line just sent is not a request for the on-screen keyboard. */
    case LS_TK_ENTER:
        if (len) send();
#if LS_TUI_HAS_COMPACT
        else if (ls_tui_compact()) return true;
#endif
        else type();
        return true;
    case LS_TK_BACKSPACE:
        if (!len || C.sending) return false;
        C.draft[len - 1] = 0;
        return true;
    case LS_TK_CHAR:
        if (C.sending || ch < ' ' || ch > '~' || len >= LS_CHAT_TEXT - 1) return true;
        C.draft[len] = ch;
        C.draft[len + 1] = 0;
        C.why[0] = 0;
        return true;
    default: return false;
    }
}

static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_touch(&DAB, col, row)) return true;
#endif
    ls_btn_t btn[5];
    const int nb = buttons(btn);
    const int b = ls_btn_hit(col, row);
    if (b == 0) type();
    else if (b == 1) send();
    else if (b == 2) room_next(1);
    else if (b == 3) find();
    else if (b == 4) listen_toggle();
    if (b >= 0 && b < nb) return true;
    if (row == C.tab_y || row == C.tab_y + 1 || (ls_tui_is_square() && row >= C.tab_y && row < C.tab_y + SQ_TAB_ROWS))
        for (int c = 0; c < CH_N; c++)
            if (col >= C.tab_x[c] && col < C.tab_x[c] + C.tab_w[c]) { go(c); return true; }
    if (ls_tui_is_square() && C.side.h > 0 && tui_rect_contains(C.side, col, row)) {
        if (C.ch == CH_ALL || ls_hub_online()) send(); else ls_app_open_id(sq_no_wifi_module() ? "mesh" : "link");
        return true;
    }
    if (tui_rect_contains(C.compose, col, row)) { type(); return true; }
    if (C.ch == CH_ALL) {
        for (int w = 0; w < 4; w++)
            if (tui_rect_contains(C.ways[w], col, row)) { C.way = C.way == w + 1 ? 0 : w + 1; C.cache_w = 0; C.up = 0; return true; }
        if (tui_rect_contains(C.card, col, row)) { card_map(); return true; }
        if (tui_rect_contains(C.list, col, row)) { pick_at(row); return true; }
    }
    return tui_rect_contains(C.list, col, row);
}

/* Sideways is the next room. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx) return false;
    room_next(dx < 0 ? 1 : -1);
    return true;
}

const ls_tui_screen_t ls_scr_chat = {
    .name = "CHAT", .hint = "type to talk  ENTER send  left/right room  up/down scroll  END newest",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe, .diff_switch = true, .wheel = true,
};
