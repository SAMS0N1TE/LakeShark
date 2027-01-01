/* MESH: a messaging app for the MeshCore node. */

#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_i18n.h"
#include "../../ls_text.h"

#include <stdio.h>
#include "ls_textpack.h"
/* strtol and strtod, for the frequency and location fields. Implicit before
   this: the firmware build gets stdlib.h through an IDF header and never
   complained, so strtod was declared to return int and a typed latitude
   would have been truncated. The host bench compiles this file on its own
   and said so. */
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <string.h>
#include "../../ls_key_face.h"

#include "../../ls_tui_ui.h"
#include "../../ls_hills.h"
#include "../../ls_icons.h"
/* The typed-text overlay. A router concern, opened from here. */
#include "../../ls_keyboard.h"
#include "../../ls_numpad.h"
#include "../../ls_picker.h"
#include "../../ls_options.h"
#include "../../ls_radio_select.h"
#include "../../ls_voice_opts.h"
/* How far away a node that advertises a position is. */
#include "../../ls_geo.h"
/* What this screen reports to the rest of the unit. */
#include "../../ls_notify.h"
/* Where a node with a location goes when you ask to see it. */
#include "../../ls_app.h"
#include "../../ls_map.h"
#include "../../ls_map_share_ui.h"
#include "../../ls_mesh_tell.h"
#include "../../ls_drag_scroll.h"
#include "scr_sq_kit.h"

#include "core/settings.h"
#include "audio/audio_events.h"
#include "ls_gps.h"
#include "core/ls_tz.h"
#include "ls_mesh.h"
#include "ls_lora.h"
#include "esp_attr.h"
#include "scr_mesh_desk.h"
#include "../../ls_inbox.h"
#include "../../../../../app-sdk/lib/ls_textbuf.h"
#include "../../ls_inbox_mesh.h"
#include "../../bridge/ls_bridge_run.h"
#include "../../ls_xlate.h"
#include "../../xlate/mt_xlate.h"
#include "ls_nodes.h"

/* ------------------------------------------------------------------ state */

typedef enum { PAGE_CHAT = 0, PAGE_NODES, PAGE__COUNT } mesh_page_t;

/* A square face stacks, as portrait does: a side rail took a third of it. */
static bool mesh_wide(void) { return ls_tui_is_wide() && !ls_tui_is_square(); }

static mesh_page_t s_page;

static tui_rect s_page_bar;
static int    s_sel;               /* peer cursor on NODES                  */

static bool     s_detail;
static bool     s_inspect_page;
static int      s_inspect_scroll;
static ls_inspect_state_t s_inspect_notice;
EXT_RAM_BSS_ATTR static ls_inspect_tracker_t s_inspect_view;
static const ls_opt_ctx_t CTX_INSPECT;
static tui_rect s_inspect_buttons, s_inspect_content;
static char     s_detail_id[17];
static tui_rect s_node_rect;       /* where the list was drawn, for taps    */
/* NODES: the first row shown. A finger dragged on the rows moves it alone
   and the cursor stays put; a key or a tap that moves the cursor puts the
   window back on it. */
static int      s_node_top;
static ls_slide_pick_t s_node_drag, s_thr_drag;
static bool     s_node_free;
#define DETAIL_ACTS 4
static tui_rect s_act_rect[DETAIL_ACTS];

/* Portrait CHAT: where the "write something" target was drawn. */
static tui_rect s_compose_rect;
static tui_rect s_feed_rect;
static int s_feed_back;
static ls_drag_scroll_t s_feed_drag;
static char s_feed_text[LS_MESH_MSG_LEN + LS_MESH_PEER_NAME + 2];
static char s_feed_line[LS_MESH_MSG_LEN + LS_MESH_PEER_NAME + 2];
/* Where the destination chip was drawn, for the tap that clears it. */
static tui_rect s_lock_chip;

/* The chat can be held on one node. */

static char s_lock_id[17];
static char s_lock_name[LS_MESH_PEER_NAME];

static bool chat_locked(void) { return s_lock_id[0] != 0; }

static const char *lock_label(void)
{
    return s_lock_name[0] ? s_lock_name : s_lock_id;
}

static void chat_lock_to(const char *id, const char *name)
{
    snprintf(s_lock_id, sizeof(s_lock_id), "%s", id ? id : "");
    snprintf(s_lock_name, sizeof(s_lock_name), "%s", name ? name : "");
}

static void chat_unlock(void)
{
    s_lock_id[0] = 0;
    s_lock_name[0] = 0;
}

/* Portrait: where the arm/disarm control was drawn. */
static tui_rect s_tx_rect;
static int    s_field;             /* the field an edit is applied to       */
/* Which field the text overlay is editing, or -1. */

static int    s_edit_field = -1;

#define COMPOSE_MAX 64
static char s_compose[COMPOSE_MAX];
static int  s_compose_len;

#define EDIT_MAX 48   /* base64 of 32 bytes is 44 + NUL () */
static char s_edit[EDIT_MAX];

static uint32_t s_seen_msg;        /* last message sequence drawn           */
static uint32_t s_seen_ev;
static int      s_pulse;
static int      s_blink;           /* cursor blink, counts frames           */
static char     s_flash[128];       /* transient result line                 */
static int      s_flash_ttl;

static int      s_air_frames;      /* frames of animation left               */
static int      s_air_total;       /* what it started at, for the bar        */

static void flash(const char *m)
{
    m = ls_tr(m);
    snprintf(s_flash, sizeof(s_flash), "%s", m); s_flash_ttl = 50;
    if (ls_picker_active()) ls_picker_note(m);

}

static void post_result(void)
{
    ls_notice_t note = {.title = "MESH RESULT", .hue = TUI_YELLOW,
        .screen = -1, .accent = TUI_YELLOW, .quiet = true, .notify_visible = true};
    snprintf(note.body, sizeof(note.body), "%s", s_flash);
    ls_notify_post_quiet(&note);
}
static void option_flash(const char *m) { flash(m); post_result(); }

/* Scratch buffers, and they are NOT on the stack. */

EXT_RAM_BSS_ATTR static ls_mesh_msg_t  s_msg_buf[LS_MESH_MAX_MSGS];
EXT_RAM_BSS_ATTR static ls_mesh_peer_t s_peer_buf[LS_MESH_MAX_PEERS];
EXT_RAM_BSS_ATTR static float          s_scope_buf[LS_MESH_SCOPE_N];

EXT_RAM_BSS_ATTR static ls_mesh_event_t s_ev_buf[LS_MESH_MAX_EVENTS];
EXT_RAM_BSS_ATTR static ls_mesh_chan_t  s_chan_buf[LS_MESH_MAX_CHANNELS];

#define IN_MAX 40
#define XL_CACHE 48
EXT_RAM_BSS_ATTR static ls_inbox_msg_t s_ibuf[IN_MAX];
EXT_RAM_BSS_ATTR static ls_inbox_thread_t s_thr[LS_INBOX_THREADS];
EXT_RAM_BSS_ATTR static struct { uint32_t id; uint8_t net; char g[96]; } s_xlc[XL_CACHE];
static int s_nthr, s_tsel, s_thr_top, s_xlc_next, s_xl_budget, s_ib_n;
static uint32_t s_ib_seq;
static ls_inbox_thread_t s_ib_thr;
static uint32_t s_thr_seq, s_thr_rev = UINT32_MAX;
static unsigned s_xl_set;
static ls_inbox_thread_t s_topen;
static uint8_t s_pick;
static bool s_xl = true;
static tui_rect s_thr_rect, s_strip_rect;

/* ----------------------------------------------------------- conversation */

/* Where a typed line goes when the chat is not held on a node: the channel
   slot a private message moved the conversation to, or -1 for SEND ON. */
static int      s_conv_chan = -1;
static uint32_t s_conv_seq;        /* message sequence last looked at        */
static uint32_t s_conv_mark;       /* the newest incoming message, hashed    */

static bool thr_same(const ls_inbox_thread_t *a, const ls_inbox_thread_t *b)
{
    return a->kind == b->kind && a->net == b->net && a->peer == b->peer && a->chan == b->chan;
}

static void thr_refresh(void)
{
    const uint32_t seq = ls_inbox_seq(), rev = ls_nodes_rev();
    if (seq == s_thr_seq && rev == s_thr_rev) return;
    s_thr_seq = seq;
    s_thr_rev = rev;
    s_nthr = ls_inbox_threads(s_thr, LS_INBOX_THREADS);
    s_tsel = 0;
    for (int i = 1; i < s_nthr; i++)
        if (thr_same(&s_thr[i], &s_topen)) { s_tsel = i; break; }
}

static bool thr_multi(void)
{
    return s_nthr > 1 && (s_thr[0].nets & (s_thr[0].nets - 1));
}

static uint8_t dest_net(void)
{
    if (s_tsel <= 0 || s_tsel >= s_nthr) return LS_NODE_NET_MESHCORE;
    const ls_inbox_thread_t *t = &s_thr[s_tsel];
    return t->link_net && (s_pick == t->net || s_pick == t->link_net) ? s_pick : t->net;
}

static const char *net_tag(uint8_t net)
{
    return net == LS_NODE_NET_MESHTASTIC ? "MT" : net == LS_NODE_NET_LORAWAN ? "LW" : "MC";
}

static uint8_t net_hue(uint8_t net)
{
    return net == LS_NODE_NET_MESHTASTIC ? TUI_GREEN : net == LS_NODE_NET_LORAWAN ? TUI_MAGENTA : TUI_CYAN;
}

static uint8_t nets_hue(const ls_inbox_thread_t *t)
{
    if (t->kind == LS_INBOX_T_ALL) return TUI_WHITE;
    return (t->nets & (t->nets - 1)) ? TUI_MAGENTA : net_hue(t->net);
}

static void conv_leave(void);
static void thr_open(int i)
{
    if (i < 0 || i >= s_nthr) i = 0;
    s_tsel = i;
    if (s_nthr) {
        s_topen = s_thr[i];
        s_pick = s_thr[i].reply_net ? s_thr[i].reply_net : s_thr[i].net;
    } else {
        memset(&s_topen, 0, sizeof(s_topen));
    }
    s_feed_back = 0;
    if (i) conv_leave();
}

static int conv_chan(void)
{
    return s_conv_chan >= 0 ? s_conv_chan : ls_mesh_channel_active();
}

static bool conv_private(void) { return chat_locked() || conv_chan() != 0; }

/* Back to SEND ON: ESC, /pub and a tap on the chip. */
static void conv_leave(void)
{
    chat_unlock();
    s_conv_chan = -1;
}

/* A reply goes where the conversation is. A private message - a DM, or a
   channel other than the public one - moves the conversation to it, but
   only out of the public channel and never under an open draft: a private
   reply must not drift back to the public channel by itself, nor a DM to
   another node, nor a line change destination while it is being typed. */
static void conv_follow(void)
{
    const uint32_t seq = ls_mesh_msg_seq();
    if (seq == s_conv_seq) return;
    if (s_tsel) { s_conv_seq = seq; return; }
    if (s_compose_len > 0 || ls_keyboard_active()) return;   /* after the draft */
    s_conv_seq = seq;

    const int n = ls_mesh_messages(s_msg_buf, LS_MESH_MAX_MSGS);
    int k = n - 1;
    while (k >= 0 && s_msg_buf[k].mine) k--;
    if (k < 0) return;
    const ls_mesh_msg_t *m = &s_msg_buf[k];
    const uint32_t mark = ls_mesh_tell_mark(m);
    if (mark == s_conv_mark) return;
    s_conv_mark = mark;

    if (conv_private()) return;
    if (m->direct && m->peer[0]) {
        const char *name = "";
        const int pn = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
        for (int i = 0; i < pn; i++)
            if (!strcasecmp(s_peer_buf[i].id, m->peer)) { name = s_peer_buf[i].name; break; }
        chat_lock_to(m->peer, name);
        flash(LS_TEXT(t_scr_mesh_dm_replies_go_to, "DM - replies go to its sender"));
    } else if (!m->direct && m->chan != 0) {
        s_conv_chan = m->chan;
        flash(LS_TEXT(t_scr_mesh_replies_go_on_that, "replies go on that channel"));
    }
}

/* The feed box is titled by where a typed line goes. */
static void conv_title(char *out, size_t n)
{
    if (chat_locked()) { snprintf(out, n, "DM %s", lock_label()); return; }
    const int c = conv_chan();
    if (c == 0) { snprintf(out, n, "PUBLIC CHANNEL"); return; }
    const int cn = ls_mesh_channels(s_chan_buf, LS_MESH_MAX_CHANNELS);
    if (c < cn && s_chan_buf[c].name[0]) snprintf(out, n, "%s CHANNEL", s_chan_buf[c].name);
    else                                 snprintf(out, n, "CHANNEL %d", c);
}

/* --------------------------------------------------------------- fragments */

static uint8_t A(uint8_t fg, uint8_t bg) { return TUI_ATTR(fg, bg); }

/* Two greys, and the difference matters. */

#define DIM_FG    TUI_WHITE
#define FAINT_FG  (TUI_BLACK | TUI_BRIGHT)

static bool mesh_here(double *lat, double *lon)
{
    ls_gps_state_t g;
    ls_gps_get(&g);
    if (g.fix) { *lat = g.lat_deg; *lon = g.lon_deg; return true; }
    float hlat, hlon;
    if (settings_get_home(&hlat, &hlon)) {
        *lat = (double)hlat; *lon = (double)hlon; return true;
    }
    return false;
}

static const char *state_word(const ls_mesh_stats_t *st)
{
    if (!st->running)   return ls_tr("OFFLINE");
    if (st->held) return ls_tr(st->ears ? "W16 LISTENS" : "RADIO HELD");
    if (st->on_air) return ls_tr("ON AIR");
    if (ls_mesh_listen_only() && !st->receiving && !st->rx_fault) return ls_tr("TUNING");   /* the W16 is on its way */
    if (st->rx_fault || !st->receiving) return ls_tr("RX FAULT");
    if (st->tx_enabled) return ls_tr("ARMED");
    return ls_tr("LISTENING");
}

static uint8_t state_hue(const ls_mesh_stats_t *st)
{
    if (!st->running)   return DIM_FG;   /* offline still has to be legible */
    if (st->tx_enabled) return TUI_RED;
    return TUI_GREEN;
}

/* Shared, since the P25 talkgroup panel wants the same column. This
   was the original and is now one line over ls_age_str, which also carries
   the day suffix this stopped at - a peer last heard yesterday read "26h". */
static void age_str(char *out, size_t cap, uint32_t then, uint32_t now)
{
    ls_age_str(out, cap, then, now);
}

static uint32_t screen_now(void) { return ls_mesh_now(); }

/* A signal meter in `cells` cells, drawn as rising eighth-height
   traces. -120 dBm is what this radio measures as its floor and -20 is a
   neighbour on the desk, so that is the span worth resolving. Bars rather
   than a number because the question is "can I reach them", not "what
   exactly is the level". */
static void sigmeter(tui_surface *sf, tui_rect clip, int x, int y,
                     int cells, float dbm, uint8_t hue)
{
    float v = (dbm + 120.0f) / 100.0f;
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    for (int i = 0; i < cells; i++) {
        /* Each cell's own threshold, so the meter fills left to right and
           each bar is taller than the one before it. */
        const float t = (float)(i + 1) / (float)cells;
        const int   h = 2 + (i * 6) / (cells > 1 ? cells - 1 : 1);   /* 2..8 */
        const bool  lit = v >= t - (0.5f / (float)cells);
        tui_put_char(sf, clip, x + i, y, LS_TUI_TRACE(h),
                     A(lit ? (hue | TUI_BRIGHT) : FAINT_FG, TUI_BLACK));
    }
}

static bool bridge_line(char *out, size_t n, bool small, uint8_t *attr)
{
    ls_bridge_status_t b;
    if (!ls_bridge_status(&b) || (!b.armed && !b.npair)) return false;
    const unsigned long r = (unsigned long)(b.relayed[0] + b.relayed[1]);
    const unsigned long d = (unsigned long)(b.dropped[0] + b.dropped[1]);
    const unsigned long l = (unsigned long)(b.limited[0] + b.limited[1]);
    if (small) snprintf(out, n, "BRIDGE %s R%lu D%lu L%lu", b.armed ? "ON" : "OFF", r, d, l);
    else snprintf(out, n, "BRIDGE %s  relayed %lu  dropped %lu  limited %lu", b.armed ? "ON" : "OFF", r, d, l);
    *attr = b.armed ? A(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK) : A(DIM_FG, TUI_BLACK);
    return true;
}

static void header(tui_surface *sf, tui_rect r, const ls_mesh_stats_t *st)
{
    const uint8_t hue = state_hue(st);
    tui_rect band = tui_rect_make(r.x, r.y, r.w, 1);
    tui_fill(sf, band, LS_TUI_SHADE_25, A(hue, TUI_BLACK));

    char left[64];
    snprintf(left, sizeof(left), " %s  %.8s ",
             ls_mesh_name(), st->running ? st->self_id : "--------");
    tui_put_str(sf, r, r.x + 1, r.y, left, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));

    const char *w = state_word(st);
    const int wx = r.x + r.w - (int)strlen(w) - 7;
    tui_put_str(sf, r, wx, r.y, w, A(hue | TUI_BRIGHT, TUI_BLACK));
    if (st->running && st->rx_packets)
        sigmeter(sf, r, r.x + r.w - 5, r.y, 4, st->last_rssi, hue);
    char br[64];
    uint8_t ba;
    const int room = wx - (r.x + 1 + (int)strlen(left)) - 2;
    if (bridge_line(br, sizeof(br), false, &ba)) {
        if ((int)strlen(br) > room) bridge_line(br, sizeof(br), true, &ba);
        if ((int)strlen(br) <= room) tui_put_str(sf, r, wx - 2 - (int)strlen(br), r.y, br, ba);
    }
}

/* The activity ring, kept from the first version because it earns its place:
   a mesh node is silent most of the time and a counter cannot say "alive". */
static void pulse_at(tui_surface *sf, tui_rect r, int cx, int cy)
{
    if (s_pulse <= 0) return;
    static const int8_t CX[12] = { 8, 7, 4, 0, -4, -7, -8, -7, -4, 0, 4, 7 };
    static const int8_t CY[12] = { 0, 4, 7, 8, 7, 4, 0, -4, -7, -8, -7, -4 };
    const int step = 8 - s_pulse;
    const uint8_t c = A(s_pulse > 4 ? (TUI_CYAN | TUI_BRIGHT) : TUI_CYAN, TUI_BLACK);
    for (int i = 0; i < 12; i++) {
        const int x = cx + (CX[i] * step) / 8;
        const int y = cy + (CY[i] * step) / 16;
        if (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h) continue;
        tui_put_char(sf, r, x, y, LS_TUI_QUAD(1, 1, 0, 0), c);
    }
}

static void draw_scope(tui_surface *sf, tui_rect r)
{
    ls_panel_box(sf, r, "CHANNEL", TUI_GREEN);
    ls_ink_keep(tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2));   /* a scope stays on black in any scheme */
    const int w = r.w - 2, h = r.h - 2;
    if (w < 4 || h < 1) return;

    int n = ls_mesh_scope(s_scope_buf, w < LS_MESH_SCOPE_N ? w : LS_MESH_SCOPE_N);
    if (n <= 0) return;

    /* Fixed scale, not auto-ranging: -130 to -30 dBm is the whole span this
       radio reports, and a scope that rescales itself makes a quiet channel
       look identical to a busy one. */
    for (int i = 0; i < n; i++) {
        const float dbm = s_scope_buf[i];
        if (dbm == 0.0f) continue;                 /* never sampled */
        float v = (dbm + 130.0f) / 100.0f;
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;

        const int total = h * 8;
        int eighths = (int)(v * total + 0.5f);
        if (eighths < 1) eighths = 1;

        const int x = r.x + 1 + i;
        for (int cell = 0; cell < h; cell++) {
            const int y = r.y + r.h - 2 - cell;    /* build upward */
            const int here = eighths - cell * 8;
            if (here <= 0) break;
            const uint8_t c = A(v > 0.55f ? (TUI_YELLOW | TUI_BRIGHT)
                                          : (TUI_GREEN | TUI_BRIGHT), TUI_BLACK);
            tui_put_char(sf, r, x, y,
                         here >= 8 ? LS_TUI_BLOCK_FULL : LS_TUI_TRACE(here), c);
        }
    }
}

/* Who we are and what the channel is doing: its level over the last samples,
   the counts, and the last packet's signal. */
static void draw_on_air(tui_surface *sf, tui_rect r, const ls_mesh_stats_t *st)
{
    const uint8_t dim = A(DIM_FG, TUI_BLACK), val = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    char t[64];
    ls_panel_box(sf, r, ls_mesh_name(), state_hue(st));
    snprintf(t, sizeof(t), " %s ", ls_tr(state_word(st)));
    tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y, t, A(state_hue(st) | TUI_BRIGHT, TUI_BLACK));
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 3);
    const int n = st->running ? ls_mesh_scope(s_scope_buf, in.w * 2 < LS_MESH_SCOPE_N ? in.w * 2 : LS_MESH_SCOPE_N) : 0;
    if (n > 1) {
        for (int i = 0; i < n; i++) if (s_scope_buf[i] == 0.0f) s_scope_buf[i] = -130.0f;   /* never sampled */
        ls_hills(sf, tui_rect_make(in.x, in.y, in.w, in.h), s_scope_buf, NULL, n, -130.0f, -40.0f, 0);
    } else
        tui_put_str(sf, in, in.x, in.y + in.h - 1, ls_tr(st->running ? st->self_id : "OPTIONS starts it"), dim);
    const int y = r.y + r.h - 2;
    int x = r.x + 2;
    const struct { const char *name; uint32_t v; } COUNT[] = { {"HEARD", st->rx_packets}, {"SENT", st->tx_packets} };
    for (int i = 0; i < 2; i++) {
        tui_put_str(sf, r, x, y, ls_tr(COUNT[i].name), dim);
        x += (int)strlen(ls_tr(COUNT[i].name)) + 1;
        snprintf(t, sizeof(t), "%lu", (unsigned long)COUNT[i].v);
        tui_put_str(sf, r, x, y, st->running ? t : "--", val);
        x += (int)strlen(t) + 2;
    }
    uint8_t at;
    if (st->running && st->rx_packets) {
        snprintf(t, sizeof(t), "%.0f dBm  SNR %.1f", (double)st->last_rssi, (double)st->last_snr);
        tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, t, A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }
    if (bridge_line(t, sizeof(t), r.w < 46, &at)) tui_put_str(sf, r, r.x + 2, r.y + r.h - 1, t, at);
    else if (st->running) { snprintf(t, sizeof(t), " %s ", st->self_id); tui_put_str(sf, r, r.x + 2, r.y + r.h - 1, t, dim); }
    pulse_at(sf, r, r.x + r.w - 6, r.y + 3);
}

/* Everyone heard, stood where their signal puts them: faint on the left,
   loud on the right, dim once they have gone quiet for an hour. */
static void draw_ladder(tui_surface *sf, tui_rect r, uint32_t now)
{
    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    char t[48];
    ls_panel_box(sf, r, "WHO IS AROUND", TUI_MAGENTA);
    int heard = 0;
    for (int i = 0; i < n; i++) heard += s_peer_buf[i].last_heard != 0;
    snprintf(t, sizeof(t), " %d ", heard);
    tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y, t, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    const int rows = in.h - 1, base = in.y + rows;
    tui_hline(sf, in, in.x, base, in.w, '-', LS_ATTR_FAINT);
    for (int dbm = -120; dbm <= -40; dbm += 20) {
        snprintf(t, sizeof(t), "%d", dbm);
        int x = in.x + (dbm + 130) * (in.w - 1) / 100;
        if (x + (int)strlen(t) > in.x + in.w) x = in.x + in.w - (int)strlen(t);
        tui_put_str(sf, in, x, base, t, A(DIM_FG, TUI_BLACK));
    }
    if (!heard) {
        ls_mesh_radio_t rc;
        ls_mesh_get_radio(&rc);
        snprintf(t, sizeof(t), ls_tr("nobody yet on %.3f MHz SF%d"), rc.freq_hz / 1e6, (int)rc.sf);
        tui_put_str(sf, in, in.x, in.y + rows / 2, t, A(DIM_FG, TUI_BLACK));
        return;
    }
    /* Loudest first, each on the lowest row its name is clear of the others. */
    uint8_t order[LS_MESH_MAX_PEERS];
    int k = 0, left[8];
    for (int i = 0; i < n; i++) if (s_peer_buf[i].last_heard) {
        int j = k++;
        for (; j > 0 && s_peer_buf[order[j - 1]].rssi < s_peer_buf[i].rssi; j--) order[j] = order[j - 1];
        order[j] = (uint8_t)i;
    }
    for (int i = 0; i < 8; i++) left[i] = in.x + in.w + 1;
    for (int q = 0; q < k; q++) {
        const ls_mesh_peer_t *p = &s_peer_buf[order[q]];
        float f = (p->rssi + 130.0f) / 100.0f;
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        const int at = in.x + (int)(f * (in.w - 1) + 0.5f);
        snprintf(t, sizeof(t), "%.12s", p->name[0] ? p->name : p->id);
        const int len = (int)strlen(t);
        for (int row = 0; row < rows && row < 8; row++) {
            /* The mark stands on the signal, the name to its left; hard
               against the left edge it goes to the right. */
            const int x = at - len < in.x ? at + 1 : at - len, end = at - len < in.x ? at + len : at;
            if (end + 1 >= left[row]) continue;
            const bool quiet = now > p->last_heard && now - p->last_heard > 3600;
            static const uint8_t KIND[] = { TUI_WHITE, TUI_CYAN, TUI_YELLOW, TUI_MAGENTA, TUI_GREEN };
            const uint8_t c = KIND[p->type < 5 ? p->type : 0];
            const int y = base - 1 - row;
            tui_put_str(sf, in, x, y, t, quiet ? A(DIM_FG, TUI_BLACK) : A(c | TUI_BRIGHT, TUI_BLACK));
            tui_put_char(sf, in, at, y, quiet ? 'o' : 'O', quiet ? A(DIM_FG, TUI_BLACK) : A(TUI_BLACK, c | TUI_BRIGHT));
            left[row] = x < at ? x : at;
            break;
        }
    }
}

/* ------------------------------------------------------------------- chat */

static const char *message_text(const ls_mesh_msg_t *m)
{
    if (m->sender[0]) snprintf(s_feed_text, sizeof(s_feed_text), "%s: %s", m->sender, m->text);
    else snprintf(s_feed_text, sizeof(s_feed_text), "%s", m->text);
    return s_feed_text;
}

static bool s_mixed;

static const char *line_text(const ls_inbox_msg_t *m)
{
    snprintf(s_feed_text, sizeof(s_feed_text), "%s%s%s%s", s_mixed ? net_tag(m->net) : "", s_mixed ? " " : "",
             m->name, m->name[0] ? ": " : "");
    const size_t at = strlen(s_feed_text);
    snprintf(s_feed_text + at, sizeof(s_feed_text) - at, "%s", m->text);
    return s_feed_text;
}

static const char *gist_of(const ls_inbox_msg_t *m)
{
    if (!s_xl || (m->flags & LS_INBOX_MINE)) return NULL;
    for (int i = 0; i < XL_CACHE; i++)
        if (s_xlc[i].id == m->id && s_xlc[i].net == m->net) return s_xlc[i].g[0] ? s_xlc[i].g : NULL;
    if (s_xl_budget <= 0 || lap_xlate_ready() != 1) return NULL;
    s_xl_budget--;
    const int k = s_xlc_next++ % XL_CACHE;
    int lang = 0;
    char *g = s_xlc[k].g;
    s_xlc[k].id = m->id;
    s_xlc[k].net = m->net;
    const int code = lap_xlate_gist(m->text, s_xl_set, g + 3, sizeof(s_xlc[k].g) - 3, &lang) > 0 ? lang : 0;
    if (!code || !strcmp(g + 3, m->text)) { g[0] = 0; return NULL; }
    const char *c = lap_xlate_lang_code(code);
    g[0] = (char)toupper((unsigned char)c[0]);
    g[1] = (char)toupper((unsigned char)c[1]);
    g[2] = ' ';
    return g;
}

static void xl_langs(void)
{
    unsigned set = MT_LANG_BIT(MT_LANG_ES);
    for (int l = MT_LANG_FIRST_CARD; l < MT_LANG_COUNT; l++)
        if (lap_xlate_lang_ready(l)) set |= MT_LANG_BIT(l);
    if (set != s_xl_set) {
        s_xl_set = set;
        memset(s_xlc, 0, sizeof(s_xlc));
    }
}

static int feed_line(const char *text, int width, int offset)
{
    /* Width is in cells: UTF-8 text has more bytes than cells, so walk
       characters, never splitting one. */
    const char *s = text + offset, *p = s;
    for (int cells = 0; *p && cells < width; cells++) (void)tui_utf8_fold(&p);
    int n = (int)(p - s);
    if (*p) {
        int space = n;
        while (space > 0 && s[space] != ' ') space--;
        if (space > 0) n = space;
    }
    snprintf(s_feed_line, sizeof(s_feed_line), "%.*s", n, text + offset);
    offset += n;
    while (text[offset] == ' ') offset++;
    return offset;
}
static int gist_rows(const char *g, int width)
{
    if (!g) return 0;
    int offset = 0, rows = 0;
    do { offset = feed_line(g + 3, width - 5, offset); rows++; } while (g[3 + offset]);
    return rows;
}
static int feed_rows(const ls_inbox_msg_t *m, int width)
{
    const char *text = line_text(m);
    int offset = 0, rows = 0;
    do { offset = feed_line(text, width, offset); rows++; } while (text[offset]);
    return rows + gist_rows(gist_of(m), width);
}

/* One message row. Ours and theirs are told apart by colour and by a
   marker in the gutter, not by indentation: at 48 columns in portrait there
   is no room to indent and still read the text. */
static void msg_row(tui_surface *sf, tui_rect r, int y, const ls_inbox_msg_t *m,
                    uint32_t now, const char *text)
{
    char age[8];
    age_str(age, sizeof(age), m->unix, now);

    char mark = '<';
    uint8_t gut = A(TUI_CYAN, TUI_BLACK);
    const bool mine = (m->flags & LS_INBOX_MINE) != 0;
    if (mine) {
        switch (m->state) {
        case LS_INBOX_WAITING:
        case LS_INBOX_QUEUED:  mark = ':'; gut = A(TUI_YELLOW, TUI_BLACK); break;
        case LS_INBOX_FAILED:  mark = '!'; gut = A(TUI_RED | TUI_BRIGHT, TUI_BLACK); break;
        case LS_INBOX_ACKED:   mark = '+'; gut = A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK); break;
        case LS_INBOX_SENDING: mark = '.'; gut = A(TUI_YELLOW, TUI_BLACK); break;
        case LS_INBOX_HEARD:   mark = '*'; gut = A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK); break;
        default:               mark = '>'; gut = A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK); break;
        }
    }
    tui_put_str(sf, r, r.x + 1, y, age, A(DIM_FG, TUI_BLACK));
    tui_put_char(sf, r, r.x + 5, y, mark, gut);
    tui_put_char(sf, r, r.x + 6, y, ' ', gut);
    if (m->flags & LS_INBOX_DM)
        tui_put_char(sf, r, r.x + 6, y, '@', A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    else if (m->chan)
        tui_put_char(sf, r, r.x + 6, y, '#', A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));

    const int avail = r.w - 8;
    if (avail <= 0) return;
    const tui_rect line = tui_rect_make(r.x + 7, y, avail, 1);
    tui_put_str(sf, line, r.x + 7, y, text, A(TUI_WHITE, TUI_BLACK));
    int x = r.x + 7;
    if (s_mixed) {
        tui_put_str(sf, line, x, y, net_tag(m->net), A(net_hue(m->net) | TUI_BRIGHT, TUI_BLACK));
        x += 3;
    }
    if (m->name[0])
        tui_put_str(sf, line, x, y, m->name,
            A(mine ? TUI_YELLOW | TUI_BRIGHT : TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK));
    const char *word = !mine ? NULL : mark == '+' ? "delivered" : mark == '*' ? "relayed" : mark == '!' ? "failed" :
                       mark == '.' ? "sending" : mark == ':' ? "waiting" : "sent";
    if (word && (int)strlen(text) + (int)strlen(ls_tr(word)) + 2 <= avail)
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(ls_tr(word)), y, ls_tr(word), gut);
}

/* ----------------------------------------------- a square face: the air -- */

/* Which peer an event came from, or -1. s_peer_buf must be fresh. */
static int sq_who(const ls_mesh_event_t *e, int n)
{
    for (int i = 0; i < n && e->id[0]; i++) if (!strcmp(s_peer_buf[i].id, e->id)) return i;
    return -1;
}

static uint8_t sq_node_hue(int i)
{
    static const uint8_t H[] = { TUI_CYAN, TUI_MAGENTA, TUI_GREEN, TUI_YELLOW, TUI_BLUE, TUI_WHITE };
    return H[(unsigned)i % sizeof(H)];
}

static uint32_t sq_event_age(const ls_mesh_event_t *e, uint32_t now) { return now > e->t ? now - e->t : 0; }

/* What peer `who` was heard saying in the last `span` seconds: a mark at each
   frame, now at the right, taller for stronger. */
static void sq_lane(tui_surface *sf, tui_rect g, int who, int nev, int n, uint32_t span, uint32_t now, uint8_t at)
{
    for (int i = 0; i < nev; i++) {
        const ls_mesh_event_t *e = &s_ev_buf[i];
        if ((e->kind != LS_MESH_EV_ADVERT && e->kind != LS_MESH_EV_RX) || sq_who(e, n) != who) continue;
        const uint32_t age = sq_event_age(e, now);
        if (age > span) continue;
        const int dx = g.w * 2 - 1 - (int)((uint64_t)age * (unsigned)(g.w * 2 - 1) / span);
        const float f = e->rssi <= -120.0f ? 0.0f : e->rssi >= -50.0f ? 1.0f : (e->rssi + 120.0f) / 70.0f;
        sq_stem(sf, g, dx, g.h * 4 - 1, g.h * 4 - 1 - (int)(f * (float)(g.h * 4 - 1) + 0.5f), at);
    }
}

static uint32_t sq_ev_span(int nev, uint32_t now, const char **name)
{
    uint32_t far = 0;
    for (int i = 0; i < nev; i++) {
        const uint32_t age = sq_event_age(&s_ev_buf[i], now);
        if (age < 31536000u && age > far) far = age;    /* a stamp from before the clock was set is no age */
    }
    return sq_span(far, name);
}

/* The rows a short conversation leaves: who is on the air, a line each. */
static void sq_heard(tui_surface *sf, tui_rect r, uint32_t now)
{
    const int nev = ls_mesh_events(s_ev_buf, LS_MESH_MAX_EVENTS), n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    if (!nev || !n || r.h < 3) return;
    const char *over;
    char note[32];
    const uint32_t span = sq_ev_span(nev, now, &over);
    snprintf(note, sizeof(note), "last %s", over);
    int y = r.y, lanes = 0;
    bool any[LS_MESH_MAX_PEERS] = {false};
    for (int k = 0; k < nev; k++) {
        const int i = sq_who(&s_ev_buf[k], n);
        if (i >= 0 && !any[i]) { any[i] = true; lanes++; }
    }
    if (!lanes) return;
    int lh = (r.h - 1) / lanes;                 /* the free rows, shared out */
    lh = lh < 1 ? 1 : lh > 3 ? 3 : lh;
    sq_rule(sf, r, y++, "ON THE AIR", note, TUI_BLUE);
    for (int i = 0; i < n && y + lh <= r.y + r.h; i++) {
        if (!any[i]) continue;
        const uint8_t hue = sq_node_hue(i);
        char nm[12];
        snprintf(nm, sizeof(nm), "%.11s", s_peer_buf[i].name[0] ? s_peer_buf[i].name : s_peer_buf[i].id);
        tui_put_str(sf, r, r.x + 1, y + lh - 1, nm, SQ_INK(hue));
        sq_lane(sf, tui_rect_make(r.x + 13, y, r.w - 14, lh), i, nev, n, span, now, SQ_BRIGHT(hue));
        y += lh;
    }
}

/* How far and which way, in what a person here uses. */
static bool sq_where(const ls_mesh_peer_t *p, char *out, size_t cap)
{
    double la, lo, brg, m;
    out[0] = 0;
    if (!p->has_loc || !mesh_here(&la, &lo)) return false;
    ls_geo_bearing_range(la, lo, p->lat_e6 / 1e6, p->lon_e6 / 1e6, &brg, &m);
    if (!sq_miles()) snprintf(out, cap, m < 1000 ? "%.0f m %s" : "%.1f km %s", m < 1000 ? m : m / 1000, ls_geo_compass(brg));
    else if (m < 305.0) snprintf(out, cap, "%.0f ft %s", m * 3.28084, ls_geo_compass(brg));
    else snprintf(out, cap, "%.1f mi %s", m / LS_GEO_M_PER_MILE, ls_geo_compass(brg));
    return true;
}

static const char *role_word(uint8_t type);

/* Nothing in the socket. A part the stopped mesh has parked still counts. */
static bool sq_no_lora(void) { return !ls_lora_present() && ls_lora_fitted() == LS_LORA_CHIP_NONE && !ls_mesh_listen_only(); }
/* What START will tune to, before the radio has been set. */
static void sq_radio(ls_mesh_radio_t *rc)
{
    ls_mesh_get_radio(rc);
    ls_lora_cfg_t d;
    ls_lora_cfg_default(&d);
    if (!rc->freq_hz) rc->freq_hz = d.freq_hz;
    if (!rc->sf) rc->sf = d.sf;
}

/* Nothing said yet: what the radio is set to, and who this unit knows. */
static void sq_idle(tui_surface *sf, tui_rect r, uint32_t now, bool nodes)
{
    ls_mesh_radio_t rc;
    sq_radio(&rc);
    char t[64], u[24];
    int y = r.y;
    tui_put_str(sf, r, r.x + 1, y, ls_tr(nodes ? "No nodes heard yet" : "No messages yet"), SQ_BRIGHT(TUI_WHITE));
    y += 2;
    if (!sq_no_lora()) {
        snprintf(u, sizeof(u), "%s", ls_mesh_band_name(ls_mesh_band_current()));
        sq_rule(sf, r, y++, "RADIO", u, TUI_GREEN);
        snprintf(t, sizeof(t), "%.3f MHz", rc.freq_hz / 1e6);
        tui_put_str(sf, r, r.x + 1, y, t, SQ_BRIGHT(TUI_GREEN));
        if (!rc.bw_hz) snprintf(t, sizeof(t), "SF%d", rc.sf);
        else snprintf(t, sizeof(t), "SF%d  %.4g kHz  4/%d", rc.sf, rc.bw_hz / 1e3, rc.cr);
        if (rc.bw_hz && !ls_mesh_listen_only()) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %d dBm", rc.power_dbm);
        tui_put_str(sf, r, r.x + 14, y++, t, SQ_INK(TUI_WHITE));
    } else sq_rule(sf, r, y++, "THIS NODE", "", TUI_GREEN);
    tui_put_str(sf, r, r.x + 1, y, ls_tr("known as"), SQ_INK(TUI_WHITE));
    tui_put_str(sf, r, r.x + 14, y++, ls_mesh_name(), SQ_BRIGHT(TUI_YELLOW));
    tui_put_str(sf, r, r.x + 1, y, ls_tr("channels"), SQ_INK(TUI_WHITE));
    const int cn = ls_mesh_channels(s_chan_buf, LS_MESH_MAX_CHANNELS);
    for (int i = 0, x = r.x + 14; i < cn; i++) {
        if (!s_chan_buf[i].psk[0] && !s_chan_buf[i].name[0]) continue;
        const char *nm = s_chan_buf[i].name;
        snprintf(t, sizeof(t), "%s%.15s", nm[0] == '#' ? "" : "#", nm);
        tui_put_str(sf, r, x, y, t, SQ_INK(i == ls_mesh_channel_active() ? TUI_CYAN | TUI_BRIGHT : TUI_CYAN));
        x += (int)strlen(t) + 1;
    }
    y += 2;
    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    if (!n) return;
    snprintf(u, sizeof(u), "%d", n);
    sq_rule(sf, r, y++, "KNOWN NODES", u, TUI_MAGENTA);
    for (int i = 0; i < n && y < r.y + r.h; i++, y++) {
        const ls_mesh_peer_t *p = &s_peer_buf[i];
        snprintf(t, sizeof(t), "%.16s", p->name[0] ? p->name : p->id);
        tui_put_str(sf, r, r.x + 1, y, t, SQ_BRIGHT(sq_node_hue(i)));
        if (sq_where(p, t, sizeof(t))) tui_put_str(sf, r, r.x + 19, y, t, SQ_INK(TUI_WHITE));
        if (p->last_heard) age_str(u, sizeof(u), p->last_heard, now); else snprintf(u, sizeof(u), "saved");
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(u), y, u, SQ_INK(TUI_WHITE));
    }
}

static void draw_feed(tui_surface *sf, tui_rect r, uint32_t now, bool with_box)
{
    if (with_box) {
        char title[48], to[40];
        if (s_tsel > 0 && s_tsel < s_nthr) {
            const ls_inbox_thread_t *t = &s_thr[s_tsel];
            snprintf(title, sizeof(title), "%s%s ON %s", t->kind == LS_INBOX_T_DM ? "DM " : "#", t->name,
                     dest_net() == LS_NODE_NET_MESHTASTIC ? "MESHTASTIC" : dest_net() == LS_NODE_NET_LORAWAN ? "LORAWAN" : "MESHCORE");
        } else {
            conv_title(to, sizeof(to));
            snprintf(title, sizeof(title), "%s%s", thr_multi() ? "ALL > " : "", to);
        }
        ls_panel_box(sf, r, title, TUI_CYAN);
    }
    const int top  = r.y + (with_box ? 1 : 0);
    const int rows = r.h - (with_box ? 2 : 0);
    if (rows < 1) return;

    const ls_inbox_thread_t *th = s_nthr ? &s_thr[s_tsel] : NULL;
    if (!th) {
        s_ib_n = 0;
    } else if (ls_inbox_seq() != s_ib_seq || !thr_same(th, &s_ib_thr)) {
        s_ib_seq = ls_inbox_seq();
        s_ib_thr = *th;
        s_ib_n = ls_inbox_msgs(th, s_ibuf, IN_MAX);
    }
    const int n = s_ib_n;
    s_mixed = th && (th->nets & (th->nets - 1));
    if (!n && ls_tui_is_square()) { sq_idle(sf, tui_rect_make(r.x + 1, top, r.w - 2, rows), now, false); return; }
    if (!n) {
        tui_put_str(sf, r, r.x + 2, top + 1, ls_tr("no messages yet"),
                    A(DIM_FG, TUI_BLACK));
        const int wide = r.w - 3;
        tui_put_str(sf, r, r.x + 2, top + 3,
                    ls_fit(wide, ls_tr(chat_locked() ? "only this node can read what is sent here."
                    : conv_private()  ? "only holders of this channel's key can read it."
                                      : "anything sent here is readable by"),
                    ls_tr(chat_locked() ? "only this node can read it." : conv_private() ? "only key holders can read." : "sent here, read by every")),
                    A(DIM_FG, TUI_BLACK));
        if (!conv_private())
            tui_put_str(sf, r, r.x + 2, top + 4, ls_fit(wide, ls_tr("every MeshCore node in range."), ls_tr("MeshCore node in range.")),
                        A(DIM_FG, TUI_BLACK));
        /* Where to start, while the feed has room for it. */
        const bool kb = ls_tui_keys_shown();
        const struct { const char *key, *what, *brief; } HOW[] = {
            { kb ? "/start" : "OPTIONS", kb ? "bring the mesh radio up" : "start the mesh radio", "start the radio" },
            { "type", kb ? "a message; ENTER sends it" : "a message, then send it", "a message to send" },
            { "NODES", "who has been heard, and how far", "who has been heard" },
            { "/help", "every command", "every command" },
        };
        for (int i = 0; i < (int)(sizeof(HOW) / sizeof(HOW[0])) && top + 6 + i < top + rows; i++) {
            tui_put_str(sf, r, r.x + 2, top + 6 + i, HOW[i].key, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
            tui_put_str(sf, r, r.x + 10, top + 6 + i, ls_fit(wide - 8, ls_tr(HOW[i].what), ls_tr(HOW[i].brief)), A(TUI_WHITE, TUI_BLACK));
        }
        return;
    }
    s_feed_rect = r;
    if (s_feed_back >= n) s_feed_back = n - 1;
    const int width = r.w - 8;
    if (width < 1) return;
    /* A finger carries the feed a message per row: down reads back. Only
       while the log overflows, and no further back than puts the oldest
       message on the top row. */
    {
        int deepest = 0, lines = 0;
        for (int i = 0; i < n; i++) {
            const int k = feed_rows(&s_ibuf[i], width);
            lines += k < 1 ? 1 : k;
        }
        for (int i = n - 1; i > 0 && lines > rows; i--, deepest++) {
            const int k = feed_rows(&s_ibuf[i], width);
            lines -= k < 1 ? 1 : k;
        }
        int f = deepest - s_feed_back;
        if (f < 0) f = 0;
        if (deepest > 0 && ls_drag_scroll(&s_feed_drag, tui_rect_make(r.x, top, r.w, rows),
                                          1, &f, deepest + 1, 1))
            s_feed_back = deepest - f;
    }
    const int end = n - s_feed_back;
    int first = end, used = 0;
    while (first > 0) {
        int lines = feed_rows(&s_ibuf[first - 1], width);
        if (lines < 1) lines = 1;
        if (used + lines > rows && first < end) break;
        used += lines; first--;
        if (used >= rows) break;
    }
    int y = with_box && used < rows ? top + rows - used : top;   /* the newest sits on the line it is answered from */
    if (ls_tui_is_square() && used < rows) {
        y = top + rows - used;
        sq_heard(sf, tui_rect_make(r.x + 1, top, r.w - 2, rows - used), now);
    }
    for (int i = first; i < end && y < top + rows; i++) {
        const char *text = line_text(&s_ibuf[i]);
        int off = feed_line(text, width, 0);
        msg_row(sf, r, y++, &s_ibuf[i], now, s_feed_line);
        while (text[off] && y < top + rows) {
            off = feed_line(text, width, off);
            tui_put_str(sf, r, r.x + 7, y++, s_feed_line, A(TUI_WHITE, TUI_BLACK));
        }
        const char *g = gist_of(&s_ibuf[i]);
        for (int goff = 0, first_row = 1; g && y < top + rows && (first_row || g[3 + goff]); first_row = 0) {
            goff = feed_line(g + 3, width - 5, goff);
            const tui_rect gl = tui_rect_make(r.x + 7, y, width, 1);
            if (first_row) {
                tui_put_char(sf, gl, r.x + 7, y, '=', A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
                const char tag[3] = { g[0], g[1], 0 };
                tui_put_str(sf, gl, r.x + 9, y, tag, A(TUI_CYAN, TUI_BLACK));
            }
            tui_put_str(sf, gl, r.x + 12, y++, s_feed_line, A(DIM_FG, TUI_BLACK));
        }
    }
}

static void thr_line(tui_surface *sf, int x, int y, int w, const ls_inbox_thread_t *t, bool sel)
{
    const tui_rect c = tui_rect_make(x, y, w, 1);
    tui_put_char(sf, c, x, y, sel ? '>' : ' ', A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const char *tag = t->kind == LS_INBOX_T_ALL ? "ALL" : ls_inbox_net_tag(t->nets);
    tui_put_str(sf, c, x + 1, y, tag, A(nets_hue(t) | TUI_BRIGHT, TUI_BLACK));
    if (t->kind != LS_INBOX_T_ALL) {
        const int nx = x + 2 + (int)strlen(tag);
        tui_put_char(sf, c, nx, y, t->kind == LS_INBOX_T_DM ? '@' : '#',
                     A(t->kind == LS_INBOX_T_DM ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, c, nx + 1, y, t->name,
                    A(sel ? TUI_YELLOW | TUI_BRIGHT : t->unread ? TUI_WHITE | TUI_BRIGHT : TUI_WHITE, TUI_BLACK));
    }
    if (t->unread) {
        char u[6];
        snprintf(u, sizeof(u), "%d", t->unread > 99 ? 99 : t->unread);
        tui_put_str(sf, c, x + w - (int)strlen(u), y, u, A(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    }
}

static void draw_threads(tui_surface *sf, tui_rect r, uint32_t now)
{
    ls_panel_box(sf, r, "INBOX", TUI_MAGENTA);
    s_thr_rect = r;
    const int rows = (r.h - 2) / 2;
    if (rows < 1 || r.w < 8) return;
    int at = s_tsel;
    if (ls_slide_view(&s_thr_drag, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, rows * 2), 2, &s_thr_top, s_nthr, rows, &at) && at != s_tsel)
        thr_open(at);
    for (int k = 0; k < rows && s_thr_top + k < s_nthr; k++) {
        const ls_inbox_thread_t *t = &s_thr[s_thr_top + k];
        const int y = r.y + 1 + k * 2;
        char age[8];
        thr_line(sf, r.x + 1, y, r.w - 2, t, s_thr_top + k == s_tsel);
        age_str(age, sizeof(age), t->unix, now);
        const tui_rect l2 = tui_rect_make(r.x + 1, y + 1, r.w - 2, 1);
        tui_put_str(sf, l2, r.x + 2, y + 1, age, A(FAINT_FG, TUI_BLACK));
        tui_put_str(sf, l2, r.x + 7, y + 1, t->last, A(DIM_FG, TUI_BLACK));
    }
}

static void draw_strip(tui_surface *sf, tui_rect r)
{
    s_strip_rect = r;
    if (!s_nthr || r.w < 16) return;
    const ls_inbox_thread_t *t = &s_thr[s_tsel];
    char pos[24];
    const int other = s_thr[0].unread - (s_tsel ? t->unread : s_thr[0].unread);
    snprintf(pos, sizeof(pos), "%d/%d", s_tsel + 1, s_nthr);
    tui_put_char(sf, r, r.x, r.y, '<', A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, r, r.x + r.w - 1, r.y, '>', A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    const int pw = (int)strlen(pos);
    tui_put_str(sf, r, r.x + r.w - 2 - pw, r.y, pos, A(FAINT_FG, TUI_BLACK));
    int right = r.x + r.w - 3 - pw;
    if (other > 0) {
        char u[8];
        snprintf(u, sizeof(u), "+%d", other > 99 ? 99 : other);
        right -= (int)strlen(u);
        tui_put_str(sf, r, right, r.y, u, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        right--;
    }
    thr_line(sf, r.x + 1, r.y, right - r.x - 1, t, false);
}

static bool chip_label(char *out, size_t n, uint8_t *at)
{
    if (s_tsel > 0 && s_tsel < s_nthr) {
        const ls_inbox_thread_t *t = &s_thr[s_tsel];
        const uint8_t net = dest_net();
        snprintf(out, n, "%s %s%s", net_tag(net), t->kind == LS_INBOX_T_CHAN ? "#" : "", t->name);
        *at = A(TUI_BLACK, net_hue(net));
        return true;
    }
    if (!chat_locked()) return false;
    snprintf(out, n, "%s", lock_label());
    *at = ls_mesh_peer_known(s_lock_id) ? A(TUI_BLACK, TUI_GREEN) : A(TUI_BLACK, TUI_YELLOW);
    return true;
}

static void draw_compose(tui_surface *sf, tui_rect r, const ls_mesh_stats_t *st)
{
    const bool app = dest_net() != LS_NODE_NET_MESHCORE;
    const bool can = app || (st->running && st->tx_enabled);
    const uint8_t frame = can ? A(TUI_GREEN, TUI_BLACK) : A(FAINT_FG, TUI_BLACK);
    tui_box(sf, r, NULL, frame);

    if (!app && !st->running) {
        tui_put_str(sf, r, r.x + 2, r.y + 1, ls_tr(LS_KEYS("not running - type /start", "not running - see OPTIONS")),
                    A(DIM_FG, TUI_BLACK));
        return;
    }
    if (!can) {
        tui_put_str(sf, r, r.x + 2, r.y + 1,
                    ls_fit(r.w - 4, ls_tr("disarmed - type /arm to transmit"), ls_tr("disarmed - type /arm")),
                    A(TUI_YELLOW, TUI_BLACK));
        return;
    }

    /* While a frame is on the air the compose line becomes the
       transmit indicator. The bar is the real airtime, counted down. */
    if (!app && s_air_frames > 0 && s_air_total > 0) {
        const int wfill = ((s_air_total - s_air_frames) * (r.w - 6)) / s_air_total;
        tui_put_str(sf, r, r.x + 2, r.y + 1, ls_tr("TX"), A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        for (int i = 0; i < r.w - 6; i++)
            tui_put_char(sf, r, r.x + 5 + i, r.y + 1,
                         i <= wfill ? LS_TUI_BLOCK_FULL : LS_TUI_TRACE(1),
                         A(i <= wfill ? (TUI_YELLOW | TUI_BRIGHT)
                                      : FAINT_FG, TUI_BLACK));
        return;
    }

    /* Where this message is going, as a chip inside the box. */

    int text_x = r.x + 4;
    s_lock_chip = tui_rect_make(0, -1, 0, 0);
    char nm[40];
    uint8_t at;
    if (chip_label(nm, sizeof(nm), &at)) {
        int w = (int)strlen(nm) + 2;
        if (w > 16) w = 16;
        if (w > r.w - 10) w = r.w - 10;
        if (w > 3) {
            s_lock_chip = tui_rect_make(r.x + 1, r.y, w, r.h);
            tui_fill(sf, tui_rect_make(r.x + 1, r.y + 1, w, 1), ' ', at);
            char chip[20];
            snprintf(chip, sizeof(chip), "%.*s", w - 2, nm);
            tui_put_str(sf, r, r.x + 2, r.y + 1, chip, at);
            text_x = r.x + 1 + w + 1;
        }
    } else {
        tui_put_str(sf, r, r.x + 2, r.y + 1, ls_tr(">"),
                    A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }

    char shown[COMPOSE_MAX + 2];
    const int room = r.x + r.w - 2 - text_x;
    snprintf(shown, sizeof(shown), "%.*s", room > 0 ? room : 0, s_compose);
    tui_put_str(sf, r, text_x, r.y + 1, shown, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));

    /* A block cursor that blinks. Cheap, and it is the difference between a
       field that looks live and one that looks like a label. */
    if ((s_blink / 12) & 1) {
        const int cx = text_x + (int)strlen(shown);
        if (cx < r.x + r.w - 1)
            tui_put_char(sf, r, cx, r.y + 1, LS_TUI_BLOCK_FULL,
                         A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }
}

/* ------------------------------------------------------------------ nodes */

/* A node row you can actually hit with a thumb. */

static int node_row_h(bool compact) { return (compact || mesh_wide()) ? 1 : 3; }

/* Which node a row belongs to, from the rect the list was drawn in. Draw and
   hit test both go through this so they cannot disagree. */
static int node_at(tui_rect r, int row)
{
    const int rh = node_row_h(false);
    const int i = (row - r.y - 1) / rh;
    return i >= 0 && i < (r.h - 2) / rh ? s_node_top + i : -1;
}

static void draw_nodes(tui_surface *sf, tui_rect r, uint32_t now, bool compact)
{
    const bool thin = !compact && node_row_h(false) < 3;
    if (thin && !s_detail && ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS)) ls_open_key(sf, &r, "OPEN", TUI_MAGENTA);
    ls_panel_box(sf, r, compact ? "HEARD" : "NODES IN RANGE", TUI_MAGENTA);
    if (!compact) s_node_rect = r;

    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    if (s_sel >= n) s_sel = n ? n - 1 : 0;

    if (!n) {

        tui_put_str(sf, r, r.x + 2, r.y + 2, ls_tr("listening..."),
                    A(DIM_FG, TUI_BLACK));
        if (!compact && r.h > 6) {
            static const char *WHY =
                "a node appears when IT advertises - there is nothing to ask "
                "for. Still empty? check both ends match on frequency, SF and "
                "bandwidth: a mismatch gives zero packets and zero errors, "
                "which looks exactly like this.";
            char lines[5][64];
            const int room = (r.y + r.h - 1) - (r.y + 4);
            const int k = ls_wrap_text(WHY, r.w - 4, (char *)lines,
                                       sizeof(lines[0]), room < 5 ? room : 5);
            for (int i = 0; i < k; i++)
                tui_put_str(sf, r, r.x + 2, r.y + 4 + i, lines[i],
                            A(FAINT_FG, TUI_BLACK));
        }
        return;
    }

    const int rh = node_row_h(compact);
    const int rows = (r.h - 2) / rh;
    int first = 0;
    if (!compact && rows > 0) {
        const tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, rows * rh);
        bool moved = false;
        if (thin && ls_slide_pick(&s_node_drag, in, rh, &s_node_top, n, rows, &s_sel, &moved)) {
            s_node_free = false;
            if (s_detail) snprintf(s_detail_id, sizeof(s_detail_id), "%s", s_peer_buf[s_sel].id);
        } else if (!thin && n > rows) moved = ls_drag_scroll(&s_node_drag.drag, in, rh, &s_node_top, n, rows);
        if (moved) s_node_free = true;
        if (!s_node_free) {
            if (s_sel < s_node_top) s_node_top = s_sel;
            if (s_sel >= s_node_top + rows) s_node_top = s_sel - rows + 1;
        }
        if (s_node_top > n - rows) s_node_top = n - rows;
        if (s_node_top < 0) s_node_top = 0;
        first = s_node_top;
    }
    for (int i = first; i < n && i < first + rows; i++) {
        const int top = r.y + 1 + (i - first) * rh;
        const int y = top + (rh - 1) / 2;
        const bool sel = !compact && i == s_sel;
        if (sel) {
            tui_rect row = tui_rect_make(r.x + 1, top, r.w - 2, rh);
            tui_fill(sf, row, ' ', A(TUI_BLACK, TUI_MAGENTA));
        } else if (!compact && rh > 1) {

            tui_rect row = tui_rect_make(r.x + 1, top, r.w - 2, rh);
            ls_fill_dither(sf, row, LS_DITHER_LIGHT, TUI_MAGENTA);
        }
        const uint8_t idc = sel ? A(TUI_BLACK, TUI_MAGENTA)
                                : A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
        const uint8_t dim = sel ? A(TUI_BLACK, TUI_MAGENTA)
                                : A(DIM_FG, TUI_BLACK);
        char age[8];
        age_str(age, sizeof(age), s_peer_buf[i].last_heard, now);

        const bool saved = (s_peer_buf[i].last_heard == 0);
        if (saved) snprintf(age, sizeof(age), "saved");

        if (compact) {
            /* Leave the age and signal columns clear. */

            const bool slim = r.w < 18;          /* a square screen: the name and the age, no meter */
            char who[LS_MESH_PEER_NAME > 9 ? LS_MESH_PEER_NAME : 9];
            if (s_peer_buf[i].name[0])
                snprintf(who, sizeof(who), "%.*s", slim ? r.w - 7 : r.w - 13, s_peer_buf[i].name);
            else
                snprintf(who, sizeof(who), "%.8s", s_peer_buf[i].id);
            tui_put_str(sf, r, r.x + 1 + !slim, y, who, idc);
            tui_put_str(sf, r, slim ? r.x + r.w - 1 - (int)strlen(age) : r.x + r.w - 11, y, age, dim);
            if (slim) continue;
            sigmeter(sf, r, r.x + r.w - 6, y, 4, s_peer_buf[i].rssi, TUI_MAGENTA);
            continue;
        }
        char who[18];
        snprintf(who, sizeof(who), "%.16s", s_peer_buf[i].name[0] ? s_peer_buf[i].name : s_peer_buf[i].id);
        tui_put_str(sf, r, r.x + 2, y, who, idc);
        if (rh > 1) {
            /* Tall rows: the name under the id, the numbers beside it. A
               hex id tells you a node is there and a name tells you which.
               Column 18 clears a full 16 character id. */
            char meta[48];
            /* No signal numbers for a saved contact: 0 dBm and 0.0 dB are
               readings nobody took, and printed beside a name they read as
               a node sitting on top of the antenna. */
            if (saved)
                snprintf(meta, sizeof(meta), "%s - not heard yet", age);
            else
                snprintf(meta, sizeof(meta), "%s %4.0fdBm %4.1fdB",
                         age, (double)s_peer_buf[i].rssi,
                         (double)s_peer_buf[i].snr);
            tui_put_str(sf, r, r.x + 2 + 18, y, meta, dim);
            sigmeter(sf, r, r.x + r.w - 6, y, 4, s_peer_buf[i].rssi, TUI_MAGENTA);
            /* The first line already shows the name when there is one, so
               the line under it carries the id rather than the name again. */
            if (rh >= 3 && s_peer_buf[i].name[0])
                tui_put_str(sf, r, r.x + 2, y + 1, s_peer_buf[i].id, dim);
        } else {
            char meta[48];
            LS_SNPRINTF(t_scr_mesh_s_4_0f_dbm, meta, sizeof(meta), "%s  %4.0f dBm  %4.1f dB  %lu adverts",
                     age, (double)s_peer_buf[i].rssi, (double)s_peer_buf[i].snr,
                     (unsigned long)s_peer_buf[i].adverts);
            tui_put_str(sf, r, r.x + 2 + 18, y, meta, dim);
            sigmeter(sf, r, r.x + r.w - 6, y, 4, s_peer_buf[i].rssi, TUI_MAGENTA);
        }
    }
}

/* ----------------------------------------------------------- node detail */

/* One node, and everything it has told us. */

static const char *role_word(uint8_t type)
{
    switch (type) {
    case LS_MESH_ROLE_CHAT:     return "chat node";
    case LS_MESH_ROLE_REPEATER: return "repeater";
    case LS_MESH_ROLE_ROOM:     return "room server";
    case LS_MESH_ROLE_SENSOR:   return "sensor";
    default:                    return "unknown role";
    }
}

static int detail_index(int n)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(s_peer_buf[i].id, s_detail_id)) return i;
    return -1;
}

static const char *const ACT_NAME[DETAIL_ACTS] = { "MESSAGE", "SAVE", "MAP", "INSPECT" };

/* Which action was just pressed, and for how much longer to show it. */

#define ACT_PRESS_FRAMES 8
static int s_act_pressed = -1;
static int s_act_press_ttl;

static void act_press_mark(int which)
{
    s_act_pressed = which;
    s_act_press_ttl = ACT_PRESS_FRAMES;
}
static const char       ACT_KEY[DETAIL_ACTS]   = { 'd', 's', 'm', 'i' };

static const char *inspect_state(ls_inspect_state_t state)
{
    static const char *const words[] = { "READY", "WAITING", "REPLY", "TIMED OUT", "REFUSED", "NOT PERMITTED", "LOGIN FIRST" };
    return state <= LS_INSPECT_NEEDS_LOGIN ? words[state] : "READY";
}
static const char *inspect_kind(ls_inspect_kind_t kind, bool path)
{
    return kind == LS_INSPECT_TRACE ? (path ? "PATH" : "TRACE") : kind == LS_INSPECT_STATUS ? "STATUS" :
        kind == LS_INSPECT_LOGIN ? "LOGIN" : "TELEM";
}
/* Typed in INSPECT OPTIONS; held in RAM only, blank is the guest login. */
static char s_inspect_pw[LS_INSPECT_PASSWORD_MAX + 1];
/* Buttons: TRACE TELEM STATUS LOGIN OPTIONS BACK. */
#define INSPECT_BTNS 6
static void inspect_action(int action)
{
    if (action == 4) { ls_opt_open(&CTX_INSPECT); return; }
    if (action == 5) { s_inspect_page = false; return; }
    if (action == 3) s_inspect_notice = ls_mesh_inspect_login(s_detail_id, s_inspect_pw);
    else s_inspect_notice = ls_mesh_inspect_request(s_detail_id,
        (ls_inspect_kind_t)action, NULL, 0, 1);
    s_inspect_scroll = 0;
}
static const char *inspect_field_name(uint8_t type)
{
    switch (type) {
    case 0: return "INPUT"; case 1: return "OUTPUT"; case 2: case 3: return "ANALOG";
    case 100: return "SENSOR"; case 101: return "LIGHT lux"; case 102: return "PRESENCE";
    case 103: return "TEMP C"; case 104: return "HUM %"; case 113: return "ACCEL G";
    case 115: return "PRESS hPa"; case 116: return "VOLT V"; case 117: return "CURRENT A";
    case 118: return "FREQ Hz"; case 120: return "LEVEL %"; case 121: return "ALT m";
    case 125: return "CONC ppm"; case 128: return "POWER W"; case 130: return "DIST m";
    case 131: return "ENERGY kWh"; case 132: return "DIR deg"; case 133: return "UNIXTIME";
    case 134: return "GYRO deg/s"; case 135: return "RGB"; case 136: return "GPS";
    case 142: return "SWITCH"; default: return "SENSOR";
    }
}
static void draw_inspect(tui_surface *sf, tui_rect r)
{
    ls_mesh_inspect_get(&s_inspect_view);
    const ls_inspect_result_t *p = &s_inspect_view.result;
    const ls_inspect_result_t *path = p->kind == LS_INSPECT_TRACE && !strcmp(p->peer, s_detail_id) ?
        p : &s_inspect_view.latest[LS_INSPECT_TRACE];
    const ls_inspect_result_t *telem = &s_inspect_view.latest[LS_INSPECT_TELEMETRY];
    const ls_inspect_result_t *status = &s_inspect_view.latest[LS_INSPECT_STATUS];
    bool mine = !strcmp(p->peer, s_detail_id);
    const ls_inspect_state_t state = s_inspect_notice == LS_INSPECT_REFUSED ||
        s_inspect_notice == LS_INSPECT_NOT_PERMITTED || s_inspect_notice == LS_INSPECT_NEEDS_LOGIN ?
        s_inspect_notice : mine ? p->state : LS_INSPECT_IDLE;
    const int pn = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS), pidx = detail_index(pn);
    const ls_mesh_peer_t *peer = pidx >= 0 ? &s_peer_buf[pidx] : NULL;
    const bool login_role = peer && (peer->type == LS_MESH_ROLE_REPEATER || peer->type == LS_MESH_ROLE_ROOM);
    const ls_inspect_session_t *session = ls_inspect_session(&s_inspect_view, s_detail_id);
    const uint8_t hue = state == LS_INSPECT_WAITING ? TUI_CYAN : state == LS_INSPECT_OK ? TUI_GREEN : TUI_YELLOW;
    ls_panel_box(sf, r, "INSPECT", hue);
    tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    char line[80];
    /* The name the node advertised; the key prefix only when it has none. */
    snprintf(line, sizeof(line), "%.20s  %s", peer && peer->name[0] ? peer->name : s_detail_id, inspect_state(state));
    ls_safe_line(sf, r, in.y, line, A(hue | TUI_BRIGHT, TUI_BLACK));
    snprintf(line, sizeof(line), "%.16s%s%s%s%s", peer && peer->name[0] ? s_detail_id : "",
        peer && peer->name[0] ? "  " : "", peer ? role_word(peer->type) : "",
        session ? "  " : "", session ? (session->admin ? "admin" : "guest") : "");
    ls_safe_line(sf, r, in.y + 1, line, LS_ATTR_DIM);
    const ls_btn_t buttons[] = { {.label="TRACE", .value="route", .key='p'}, {.label="TELEM", .value="sensors", .key='t'},
        {.label="STATUS", .value="uptime", .key='s'}, {.label="LOGIN", .value=session ? (session->admin ? "admin" : "guest") : "guest",
        .key='l'}, {.label="OPTIONS", .value="probes", .key='o'}, {.label="BACK", .value="node", .key='b'} };
    int bh = mesh_wide() ? 3 : 6;
    s_inspect_buttons = tui_rect_make(in.x, in.y + in.h - bh, in.w, bh);
    ls_btn_bar_raised(sf, s_inspect_buttons, buttons, INSPECT_BTNS, -1);
    int bottom = s_inspect_buttons.y;
    s_inspect_content = tui_rect_make(in.x, in.y + 2, in.w, bottom - in.y - 2);
    int y = s_inspect_content.y - s_inspect_scroll;
    if (mine && p->state != LS_INSPECT_IDLE) {
        LS_SNPRINTF(t_scr_mesh_s_s_tag_08lx, line, sizeof(line), "%s %s tag %08lX %lums", inspect_kind(p->kind, false), inspect_state(p->state),
            (unsigned long)p->tag, (unsigned long)p->rtt_ms);
        ls_safe_line(sf, s_inspect_content, y++, line, A(DIM_FG, TUI_BLACK));
        if (p->state == LS_INSPECT_OK) {
            LS_SNPRINTF(t_scr_mesh_rx_0fdbm_snr_1fdb, line, sizeof(line), "RX %.0fdBm  SNR %+.1fdB", p->reply_rssi, p->reply_snr);
            ls_safe_line(sf, s_inspect_content, y++, line, A(DIM_FG, TUI_BLACK));
        }
    } else ls_safe_line(sf, s_inspect_content, y++, ls_tr(login_role ?
        (session ? "Logged in: TELEM and STATUS ready" : "LOGIN first (blank = guest), then TELEM") :
        "TRACE: repeaters. TELEM: node must allow you"), A(DIM_FG, TUI_BLACK));
    if (mine && p->kind == LS_INSPECT_LOGIN && p->state == LS_INSPECT_OK && session) {
        LS_SNPRINTF(t_scr_mesh_role_s_perms_02x, line, sizeof(line), "ROLE %s  PERMS %02X  FW %u", session->admin ? "admin" : "guest",
            session->perms, session->fw_level);
        ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_GREEN, TUI_BLACK));
    }
    if (mine && p->kind == LS_INSPECT_LOGIN && p->state == LS_INSPECT_TIMEOUT)
        ls_safe_line(sf, s_inspect_content, y++, ls_tr("No answer: out of range or password refused"), A(FAINT_FG, TUI_BLACK));
    if (!strcmp(path->peer, s_detail_id) && path->hop_count) {
            LS_SNPRINTF(t_scr_mesh_out_return_u_hops, line, sizeof(line), "OUT + RETURN  %u hops  tag %08lX", path->hop_count, (unsigned long)path->tag);
            ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_CYAN, TUI_BLACK));
            int pulse = (s_blink / 3) % path->hop_count;
            for (int i = 0; i < path->hop_count; i++) {
                bool active = path->state == LS_INSPECT_WAITING && i == pulse;
                char hash[17];
                for (int j = 0; j < path->hash_size; j++)
                    snprintf(hash + j * 2, sizeof(hash) - j * 2, "%02X", path->hashes[i * path->hash_size + j]);
                snprintf(line, sizeof(line), "%c %02d [%s]", active ? '>' : '|', i + 1, hash);
                if (path->state == LS_INSPECT_OK) {
                    size_t used = strlen(line);
                    snprintf(line + used, sizeof(line) - used, " %+.1fdB", path->snr_q4[i] / 4.0f);
                } else strncat(line, " --", sizeof(line) - strlen(line) - 1);
                if (active && y >= s_inspect_content.y && y < bottom) ls_fill_dither(sf, tui_rect_make(in.x, y, in.w, 1), LS_DITHER_LIGHT, hue);
                ls_safe_line(sf, s_inspect_content, y, line, A(active ? TUI_CYAN | TUI_BRIGHT : DIM_FG, TUI_BLACK));
                if (path->state == LS_INSPECT_OK && in.w >= 27 && y >= s_inspect_content.y && y < bottom)
                    ls_bar(sf, s_inspect_content, y - s_inspect_content.y, in.x + in.w - 9, 7, (path->snr_q4[i] / 4.0f + 20) / 40);
                y++;
            }
            ls_safe_line(sf, s_inspect_content, y++, ls_tr("RSSI: final RX only"), LS_ATTR_DIM);
        }
    if (!strcmp(telem->peer, s_detail_id)) {
        LS_SNPRINTF(t_scr_mesh_last_sensors_tag_08lx, line, sizeof(line), "LAST SENSORS tag %08lX", (unsigned long)telem->tag);
        ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_CYAN, TUI_BLACK));
        if (!telem->field_count)
            ls_safe_line(sf, s_inspect_content, y++, ls_tr("No telemetry fields returned"), A(FAINT_FG, TUI_BLACK));
        for (int i = 0; i < telem->field_count; i++) {
            const ls_inspect_field_t *f = &telem->fields[i];
            if (f->type == 100 || f->type == 118 || f->type == 133)
                snprintf(line, sizeof(line), "CH%u %s %lu", f->channel, inspect_field_name(f->type), (unsigned long)f->raw);
            else snprintf(line, sizeof(line), "CH%u %s %.3f", f->channel, inspect_field_name(f->type), f->value);
            ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_GREEN, TUI_BLACK));
            if ((f->type == 113 || f->type == 134 || f->type == 135 || f->type == 136)) {
                snprintf(line, sizeof(line), "    Y %.4f  Z %.2f", f->value2, f->value3);
                ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_GREEN, TUI_BLACK));
            }
        }
        if (telem->telemetry_truncated)
            ls_safe_line(sf, s_inspect_content, y++, ls_tr("Additional fields omitted or unparsed"), A(FAINT_FG, TUI_BLACK));
    }
    if (!strcmp(status->peer, s_detail_id) && status->has_status) {
        LS_SNPRINTF(t_scr_mesh_status_tag_08lx_3fv, line, sizeof(line), "STATUS tag %08lX  %.3fV", (unsigned long)status->tag, status->fields[0].value);
        ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_CYAN, TUI_BLACK));
        snprintf(line, sizeof(line), "UP %lus  AIR %lus", (unsigned long)status->uptime_s, (unsigned long)status->airtime_s);
        ls_safe_line(sf, s_inspect_content, y++, line, A(TUI_GREEN, TUI_BLACK));
        LS_SNPRINTF(t_scr_mesh_rx_lu_tx_lu, line, sizeof(line), "RX %lu  TX %lu packets", (unsigned long)status->rx_packets, (unsigned long)status->tx_packets);
        ls_safe_line(sf, s_inspect_content, y++, line, A(DIM_FG, TUI_BLACK));
    }
    ls_safe_line(sf, s_inspect_content, y++, ls_tr("HISTORY"), A(TUI_CYAN, TUI_BLACK));
    for (int i = 0; i < s_inspect_view.history_count; i++) {
        const ls_inspect_history_t *h = &s_inspect_view.history[i];
        if (strcmp(h->peer, s_detail_id)) continue;
        snprintf(line, sizeof(line), "%s %s %lums", inspect_kind(h->kind, true),
            inspect_state(h->state), (unsigned long)h->rtt_ms);
        ls_safe_line(sf, s_inspect_content, y++, line, A(DIM_FG, TUI_BLACK));
    }
    int max_scroll = y + s_inspect_scroll - bottom;
    if (max_scroll < 0) max_scroll = 0;
    if (s_inspect_scroll > max_scroll) s_inspect_scroll = max_scroll;
}

/* A node's keys are three rows each: side by side where the page is short. */
static int act_cols(int w) { return !mesh_wide() ? 1 : w >= 60 ? DETAIL_ACTS : DETAIL_ACTS / 2; }

static void draw_detail(tui_surface *sf, tui_rect r, uint32_t now)
{
    if (s_inspect_page) { draw_inspect(sf, r); return; }
    /* The press highlight ages here because this is the one function
       that runs every frame the buttons are on screen. It also has to keep
       asking for a repaint while it is lit: the cell renderer only pushes
       what changed, so the frame that clears the highlight is a frame where
       nothing else moved and the panel would never see it. */
    if (s_act_press_ttl > 0) {
        if (--s_act_press_ttl == 0) s_act_pressed = -1;
        ls_tui_invalidate();
    }

    const uint8_t dim   = A(DIM_FG, TUI_BLACK);
    const uint8_t faint = A(FAINT_FG, TUI_BLACK);
    const uint8_t val   = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);

    for (int i = 0; i < DETAIL_ACTS; i++) s_act_rect[i] = tui_rect_make(0, -1, 0, 0);

    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    const int idx = detail_index(n);
    ls_panel_box(sf, r, "NODE", TUI_MAGENTA);
    if (idx < 0) {
        tui_put_str(sf, r, r.x + 2, r.y + 2, s_detail_id, val);
        tui_put_str(sf, r, r.x + 2, r.y + 4,
                    ls_tr("this node has dropped out of the list"), dim);
        tui_put_str(sf, r, r.x + 2, r.y + 6, ls_tr(LS_KEYS("ESC goes back", "BACK returns")), faint);
        return;
    }
    const ls_mesh_peer_t *p = &s_peer_buf[idx];

    int y = r.y + 1;

    if (p->name[0]) {
        tui_put_str(sf, r, r.x + 2, y, p->name, A(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK));
        y++;
    }
    tui_put_str(sf, r, r.x + 2, y, p->id, val);
    tui_put_str(sf, r, r.x + 2 + 18, y, role_word(p->type), dim);
    y += 2;

    /* Signal, as a number and as the meter the list uses, so the two pages
       agree at a glance. */
    {
        char s[48];
        LS_SNPRINTF(t_scr_mesh_0f_dbm_snr_1f, s, sizeof(s), "%.0f dBm   SNR %.1f dB", (double)p->rssi,
                 (double)p->snr);
        tui_put_str(sf, r, r.x + 2, y, s, val);
        sigmeter(sf, r, r.x + r.w - 8, y, 6, p->rssi, TUI_MAGENTA);
        y++;
    }
    {
        char age[8], s[64];
        age_str(age, sizeof(age), p->last_heard, now);
        LS_SNPRINTF(t_scr_mesh_heard_s_ago_lu, s, sizeof(s), "heard %s ago, %lu adverts", age,
                 (unsigned long)p->adverts);
        tui_put_str(sf, r, r.x + 2, y, s, dim);
        y++;
        if (p->first_heard && p->first_heard != p->last_heard) {
            char first[8];
            age_str(first, sizeof(first), p->first_heard, now);
            snprintf(s, sizeof(s), "first seen %s ago", first);
            tui_put_str(sf, r, r.x + 2, y, s, faint);
            y++;
        }
    }
    y++;

    /* Where it says it is, and how far that is from here. A position in an
       advert is worth nothing on its own: "45.412300 -75.699700" is a fact
       about the node and "3.2 km NE" is a fact about you and the node. */
    if (p->has_loc) {
        char s[64];
        const double plat = p->lat_e6 / 1e6, plon = p->lon_e6 / 1e6;
        snprintf(s, sizeof(s), "%.6f  %.6f", plat, plon);
        tui_put_str(sf, r, r.x + 2, y, s, val);
        y++;

        double clat, clon;
        if (mesh_here(&clat, &clon)) {
            double brg, rng_m;
            ls_geo_bearing_range(clat, clon, plat, plon, &brg, &rng_m);
            if (rng_m < 1000.0)
                LS_SNPRINTF(t_scr_mesh_0f_m_s_0f, s, sizeof(s), "%.0f m %s  (%.0f deg)", rng_m,
                         ls_geo_compass(brg), brg);
            else
                LS_SNPRINTF(t_scr_mesh_1f_km_1f_mi, s, sizeof(s), "%.1f km / %.1f mi %s  (%.0f deg)",
                         rng_m / 1000.0, rng_m / LS_GEO_M_PER_MILE,
                         ls_geo_compass(brg), brg);
            tui_put_str(sf, r, r.x + 2, y, s, A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        } else {
            tui_put_str(sf, r, r.x + 2, y,
                        ls_tr("no fix and no home set, so no range"), faint);
        }
        y += 2;
    } else {
        tui_put_str(sf, r, r.x + 2, y, ls_tr("no position in its advert"), faint);
        y += 2;
    }

    /* The public key, wrapped. It is what actually identifies the node and
       the only way to check one against another device. */
    if (r.h - (y - r.y) > 8) {
        tui_put_str(sf, r, r.x + 2, y, ls_tr("PUBLIC KEY"), dim);
        y++;
        const int per = (r.w - 4) / 2 * 2;      /* whole bytes per row */
        char line[80];
        for (int off = 0; off < 32 && (y - r.y) < r.h - 6; off += per / 2) {
            int k = 0;
            for (int b = off; b < 32 && b < off + per / 2; b++)
                k += snprintf(line + k, sizeof(line) - (size_t)k, "%02x",
                              p->pub_key[b]);
            tui_put_str(sf, r, r.x + 2, y, line, faint);
            y++;
        }
        y++;
    }

    /* Signal history: every frame we have heard from THIS node, in the order they arrived, as a column chart against the same scale the meters use. */

    {
        /* Whatever is left between the key and the action buttons, which on
           a 66 row portrait panel is about twenty rows and was empty. The
           chart is the last thing on the page precisely so it can have
           them: a tall chart of the same six samples reads a great deal
           better than a short one. */
        const int acts_h = 3 * (DETAIL_ACTS / act_cols(r.w)) + 1;
        const int gh = (r.y + r.h - 1 - acts_h) - y - 1;
        if (gh >= 5) {
            const int nev = ls_mesh_events(s_ev_buf, LS_MESH_MAX_EVENTS);
            float hist[LS_MESH_MAX_EVENTS];
            int nh = 0;
            for (int i = 0; i < nev; i++)
                if (s_ev_buf[i].kind == LS_MESH_EV_ADVERT ||
                    s_ev_buf[i].kind == LS_MESH_EV_RX)
                    if (!strcmp(s_ev_buf[i].id, p->id))
                        hist[nh++] = s_ev_buf[i].rssi;

            tui_put_str(sf, r, r.x + 2, y, ls_tr("SIGNAL HISTORY"), dim);
            y++;
            tui_rect g = tui_rect_make(r.x + 2, y, r.w - 4, gh - 2);
            if (nh < 2) {
                tui_put_str(sf, r, g.x, g.y,
                            ls_tr(nh ? "one frame so far - no trend yet"
                               : "nothing from this node in the log"), faint);
            } else {
                /* Fixed scale, -120 to -40 dBm, which is the whole of what a
                   SX1262 reports. An autoscaled chart of six samples three
                   dB apart looks like a mountain range and says nothing. */
                const int cw = g.w / nh;
                for (int i = 0; i < nh; i++) {
                    /* OLDEST ON THE LEFT. The event log is newest
                       first, and drawn in log order the chart ran backwards:
                       a node whose signal was collapsing drew a rising
                       staircase, which is the exact opposite of the one
                       thing this is here to show. Time reads left to right
                       on every chart anyone has seen. */
                    const float v = hist[nh - 1 - i];
                    float f = (v + 120.0f) / 80.0f;
                    if (f < 0.0f) f = 0.0f;
                    if (f > 1.0f) f = 1.0f;
                    int bh = (int)(f * (float)g.h + 0.5f);
                    if (bh < 1) bh = 1;
                    const uint8_t hue = f > 0.55f ? (TUI_GREEN | TUI_BRIGHT)
                                      : f > 0.30f ? TUI_YELLOW
                                                  : TUI_RED;
                    for (int c = 0; c < cw - 1 && c < g.w; c++)
                        for (int b = 0; b < bh; b++)
                            tui_put_char(sf, g, g.x + i * cw + c,
                                         g.y + g.h - 1 - b, LS_TUI_BLOCK_FULL,
                                         A(hue, TUI_BLACK));
                }
                char scale[40];
                snprintf(scale, sizeof(scale), "-120 to -40 dBm");
                tui_put_str(sf, r, r.x + 2, y + gh - 2, scale, faint);
                tui_put_str(sf, r, r.x + r.w - 10, y + gh - 2, ls_tr("now ->"), faint);
            }
            y += gh;
        }
    }

    const int ah = 3, across = act_cols(r.w);
    const int need = DETAIL_ACTS / across * ah + 1;
    int ay = r.y + r.h - 1 - need;
    if (ay < y) ay = y;
    const int aw = (r.w - 4 - (across - 1)) / across;
    for (int i = 0; i < DETAIL_ACTS && ay + (i / across + 1) * ah < r.y + r.h; i++) {
        const tui_rect a = tui_rect_make(r.x + 2 + i % across * (aw + 1), ay + i / across * ah, aw, ah);
        s_act_rect[i] = a;
        const bool live = (i != 2) || p->has_loc;
        /* A pressed button is filled and its label goes to black on
           green - the same inversion the diagnostics rows use for a value
           that just changed, so "this one, just now" reads the same way
           everywhere. */
        const bool hot = (i == s_act_pressed && s_act_press_ttl > 0);
        if (hot) {
            tui_fill(sf, a, ' ', A(TUI_BLACK, TUI_GREEN | TUI_BRIGHT));
        } else {
            ls_fill_dither(sf, a, LS_DITHER_LIGHT, live ? TUI_GREEN : TUI_BLACK);
        }
        char label[32];
        snprintf(label, sizeof(label), "%c  %s", ACT_KEY[i], ACT_NAME[i]);
        if (hot) {
            const int at = a.x + (a.w - (int)strlen(label)) / 2;
            tui_put_str(sf, a, at, a.y + (ah - 1) / 2, label,
                        A(TUI_BLACK, TUI_GREEN | TUI_BRIGHT));
        } else {
            ls_dither_label(sf, a, (ah - 1) / 2, label,
                            live ? A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : faint);
        }
    }
}

/* ------------------------------------------------------------------ setup */

typedef struct { const char *label; const char *unit; } field_t;

typedef enum { F_TEXT = 0, F_TOGGLE } fkind_t;

typedef struct { const char *label; const char *unit; fkind_t kind; } field2_t;

static const field2_t FIELDS[] = {
    { "name",          NULL,  F_TEXT   },
    { "band",          NULL,  F_TOGGLE },
    { "frequency",     "MHz", F_TEXT   },
    { "spreading",     "SF",  F_TEXT   },
    { "bandwidth",     "kHz", F_TEXT   },
    { "coding rate",   "4/x", F_TEXT   },
    { "power",         "dBm", F_TEXT   },
    { "sync word",     NULL,  F_TOGGLE },
    { "crc",           NULL,  F_TOGGLE },
    { "auto listen",   NULL,  F_TOGGLE },
    { "auto transmit", NULL,  F_TOGGLE },
    { "advert on boot",NULL,  F_TOGGLE },
    { "advert every",  "s",   F_TEXT   },
    { "role",          NULL,  F_TOGGLE },
    { "forwarding",    NULL,  F_TOGGLE },
    { "location",      NULL,  F_TOGGLE },
    { "latitude",      "deg", F_TEXT   },
    { "longitude",     "deg", F_TEXT   },
};
#define F_NAME 0
#define F_BAND 1
#define F_FREQ 2
#define F_SF   3
#define F_BW   4
#define F_CR   5
#define F_PWR  6
#define F_SYNC 7
#define F_CRC  8
#define F_ALIS 9
#define F_ATX  10
#define F_ABOOT 11
#define F_AEVERY 12
#define F_ROLE 13
#define F_REPEAT 14
#define F_LOC 15
#define F_LAT 16
#define F_LON 17
#define FIELD_COUNT ((int)(sizeof(FIELDS) / sizeof(FIELDS[0])))

static void field_value(int i, char *out, size_t cap)
{
    ls_mesh_radio_t r;
    ls_mesh_get_radio(&r);
    switch (i) {
        case F_NAME:  snprintf(out, cap, "%s", ls_mesh_name()); break;
        case F_BAND:  snprintf(out, cap, "%s", ls_mesh_band_name(ls_mesh_band_current())); break;
        case F_FREQ:  snprintf(out, cap, "%.4f", r.freq_hz / 1e6); break;
        case F_SF:    snprintf(out, cap, "%u", (unsigned)r.sf); break;
        case F_BW:    snprintf(out, cap, "%.1f", r.bw_hz / 1000.0); break;
        case F_CR:    snprintf(out, cap, "%u", (unsigned)r.cr); break;
        case F_PWR:   snprintf(out, cap, "%d", (int)r.power_dbm); break;
        case F_SYNC:  snprintf(out, cap, "0x%02X %s", (unsigned)r.sync_word,
                               r.sync_word == 0x12 ? "mesh" : "public"); break;
        case F_CRC:   snprintf(out, cap, "%s", r.crc_on == 1 ? "off" : "on"); break;
        case F_ALIS:  snprintf(out, cap, "%s", ls_mesh_auto_listen() ? "on" : "off"); break;
        case F_ATX:   snprintf(out, cap, "%s", ls_mesh_auto_tx() ? "ON" : "off"); break;
        case F_ABOOT: snprintf(out, cap, "%s", r.advert_boot ? "on" : "off"); break;
        case F_ROLE: snprintf(out, cap, "%s", role_word(r.role ? r.role : LS_MESH_ROLE_CHAT)); break;
        case F_REPEAT: snprintf(out, cap, "%s", r.repeat ? "on" : "off"); break;
        case F_LOC: snprintf(out, cap, "%s", r.share_loc == 1 ? "GPS" : r.share_loc == 2 ? "manual" : "off"); break;
        case F_LAT: snprintf(out, cap, "%.6f", r.lat_e6 / 1e6); break;
        case F_LON: snprintf(out, cap, "%.6f", r.lon_e6 / 1e6); break;
        case F_AEVERY:
            if (r.advert_secs) snprintf(out, cap, "%u", (unsigned)r.advert_secs);
            else               snprintf(out, cap, "never");
            break;
        default: snprintf(out, cap, "--"); break;
    }
}

static int32_t s_manual_lat;
static void manual_lon_done(double value)
{
    if (!isfinite(value) || value < -180 || value > 180) { option_flash(LS_TEXT(t_scr_mesh_longitude_180_180_unchanged, "longitude -180..180; unchanged")); return; }
    ls_mesh_radio_t r; ls_mesh_get_radio(&r);
    r.lat_e6 = s_manual_lat; r.lon_e6 = (int32_t)llround(value * 1e6); r.share_loc = 2;
    option_flash(ls_mesh_set_radio(&r) == ESP_OK ? "manual location saved" : "location failed");
}
static void manual_lat_done(double value)
{
    if (!isfinite(value) || value < -90 || value > 90) { option_flash(LS_TEXT(t_scr_mesh_latitude_90_90_unchanged, "latitude -90..90; unchanged")); return; }
    s_manual_lat = (int32_t)llround(value * 1e6);
    ls_mesh_radio_t r; ls_mesh_get_radio(&r);
    ls_numpad_open("LONGITUDE", "degrees -180..180", r.lon_e6 / 1e6, manual_lon_done);
}

static const char *set_field(int i, int v)
{
    ls_mesh_radio_t r;
    ls_mesh_get_radio(&r);
    switch (i) {
    case F_BAND:
        return ls_mesh_set_band(v) == ESP_OK ? "band changed - peers will differ"
                                             : "band change failed";
    case F_SYNC:
        r.sync_word = v ? 0x34 : 0x12;
        return ls_mesh_set_radio(&r) == ESP_OK
               ? (r.sync_word == 0x12 ? "sync 0x12 - MeshCore mesh"
                                      : "sync 0x34 - public, NOT MeshCore")
               : "sync change failed";
    case F_CRC:
        r.crc_on = v ? 2 : 1;
        return ls_mesh_set_radio(&r) == ESP_OK
               ? (r.crc_on == 2 ? "crc on" : "crc OFF - peers will drop us")
               : "crc change failed";
    case F_ALIS:
        if (ls_mesh_set_auto(v != 0, ls_mesh_auto_tx()) != ESP_OK) return "save failed";
        return ls_mesh_auto_listen() ? "will start at boot" : "will not start at boot";
    case F_ATX:
        if (ls_mesh_set_auto(ls_mesh_auto_listen(), v != 0) != ESP_OK) return "save failed";
        return ls_mesh_auto_tx() ? "ARMED FROM BOOT - can emit unattended"
                                 : "will boot disarmed";
    case F_ROLE:
        r.role = (uint8_t)(LS_MESH_ROLE_CHAT + v);
        if (r.role == LS_MESH_ROLE_REPEATER) r.repeat = 1;
        return ls_mesh_set_radio(&r) == ESP_OK ? "role saved" : "role failed";
    case F_REPEAT:
        if (r.role == LS_MESH_ROLE_REPEATER) return "repeater requires forwarding";
        r.repeat = v != 0;
        return ls_mesh_set_radio(&r) == ESP_OK ? "forwarding saved" : "forwarding failed";
    case F_LOC:
        if (v == 2) {
            ls_numpad_open("LATITUDE", "degrees -90..90", r.lat_e6 / 1e6, manual_lat_done);
            return NULL;
        }
        r.share_loc = (uint8_t)v;
        return ls_mesh_set_radio(&r) == ESP_OK ? "location saved" : "location failed";
    case F_ABOOT:
        r.advert_boot = v != 0;
        return ls_mesh_set_radio(&r) == ESP_OK
               ? (r.advert_boot ? "will announce itself on start" : "silent on start")
               : "failed";
    default:
        return NULL;
    }
}

#define CHAN_FIELD_BASE FIELD_COUNT

/* --------------------------------------------------------------- portrait */

static const char *const PAGE_NAMES[PAGE__COUNT] = { "CHAT", "NODES" };

static void open_field_edit(int field);

static void act_start_on(void);
static void act_stop(void);
static void act_set_tx(bool on);

/* OPTIONS: every setting the node has, from any page, in a list a level
   deep per subject. A choice changes in place, a number or a key opens the
   keyboard. */
static void o_field(const ls_opt_t *o)
{
    open_field_edit(o->arg);
}
static void o_field_set(const ls_opt_t *o, int v)
{
    const char *msg = set_field(o->arg, v);
    if (msg) option_flash(msg);
}
static int o_field_get(const ls_opt_t *o)
{
    ls_mesh_radio_t r;
    ls_mesh_get_radio(&r);
    switch (o->arg) {
    case F_BAND:   return ls_mesh_band_current();
    case F_SYNC:   return r.sync_word != 0x12;
    case F_CRC:    return r.crc_on != 1;
    case F_ALIS:   return ls_mesh_auto_listen();
    case F_ATX:    return ls_mesh_auto_tx();
    case F_ABOOT:  return r.advert_boot != 0;
    case F_ROLE:   return r.role ? r.role - LS_MESH_ROLE_CHAT : 0;
    case F_REPEAT: return r.repeat != 0;
    default:       return r.share_loc;
    }
}
static void o_field_show(const ls_opt_t *o, char *out, size_t n)
{
    char v[EDIT_MAX + 8];
    field_value(o->arg, v, sizeof(v));
    /* The coordinate editor retains all six decimals and the unit. */
    if (o->arg == F_LAT || o->arg == F_LON) {
        snprintf(out, n, "%.5f", strtod(v, NULL));
        return;
    }
    const char *unit = FIELDS[o->arg].unit;
    /* SF11 and 4/5, the way they are written; MHz and dBm after the number. */
    /* A word ("never") takes no unit after it. */
    if (!unit || (v[0] && (v[0] < '0' || v[0] > '9') && v[0] != '-')) snprintf(out, n, "%s", v);
    else if (!strcmp(unit, "SF")) snprintf(out, n, "SF%s", v);
    else if (!strcmp(unit, "4/x")) snprintf(out, n, "4/%s", v);
    else snprintf(out, n, "%s %s", v, unit);
}
#define MESH_ROW(l, i) { .label = (l), .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .arg = (i), .act = o_field, .show = o_field_show }
#define MESH_ONE(l, i, w) { .label = (l), .kind = LS_OPT_CYCLE, .arg = (i), .names = (w), .n = sizeof(w) / sizeof(*(w)), \
                            .get = o_field_get, .set = o_field_set, .show = o_field_show }
#define MESH_ON(l, i) { .label = (l), .kind = LS_OPT_TOGGLE, .arg = (i), .get = o_field_get, .set = o_field_set }
static const char *const BANDS[] = { "US915", "EU868", "AU915" };
_Static_assert(sizeof(BANDS) / sizeof(*BANDS) == LS_MESH_BAND__COUNT, "a band has no name");
static const char *const SYNCS[] = { "0x12 mesh", "0x34 public" };
static const char *const ROLES[] = { "chat node", "repeater", "room server", "sensor" };
static const char *const PLACES[] = { "off", "GPS", "manual" };
static void o_radio_default(const ls_opt_t *o)
{
    (void)o; option_flash(ls_mesh_radio_default() == ESP_OK ? "radio defaults saved" : "reset failed");
}
static void contact_done(const char *text)
{
    option_flash(ls_mesh_add_contact(text, NULL) == ESP_OK ? "contact saved" : "need 64 hex key characters");
}
static void o_contact(const ls_opt_t *o)
{
    (void)o; ls_keyboard_open("CONTACT PUBLIC KEY", "", 64, contact_done);
}
static void o_forget(const ls_opt_t *o)
{
    (void)o;
    if (!s_detail_id[0]) { option_flash("open a node first"); return; }
    option_flash(ls_mesh_forget_peer(s_detail_id) > 0 ? "contact forgotten" : "contact not found");
}

/* Which mesh owns the LoRa radio, until the next restart: the board always
   starts on MeshCore and never opens an app by itself. MESHTASTIC needs the
   MESHTASTIC app; open it once and it keeps listening in the background. */
static void o_primary(const ls_opt_t *o, int next)
{
    (void)o;
    if (ls_mesh_set_primary(next) != ESP_OK) { option_flash("could not switch"); return; }
    int app = -1;
    for (int i = 0; next && ls_app_at(i); i++)
        if (ls_app_at(i)->id && !strcmp(ls_app_at(i)->id, "meshtastic")) { app = i; break; }
    option_flash(!next ? "MESHCORE owns the radio again"
                 : app >= 0 ? "MESHTASTIC owns the radio until restart"
                            : "MESHTASTIC owns the radio until restart: install MESHTASTIC");
    if (app >= 0) { ls_opt_close(); ls_app_open(app); }
}
static int o_primary_get(const ls_opt_t *o) { (void)o; return ls_mesh_primary() != 0; }
static const char *const MESHES[] = { "MESHCORE", "MESHTASTIC" };

static const ls_opt_t OPT_RADIO[] = {
    { .label = "PRIMARY MESH", .kind = LS_OPT_CYCLE, .names = MESHES, .n = 2, .get = o_primary_get, .set = o_primary },
    MESH_ONE("BAND", F_BAND, BANDS), MESH_ROW("FREQUENCY", F_FREQ), MESH_ROW("SPREADING", F_SF),
    MESH_ROW("BANDWIDTH", F_BW), MESH_ROW("CODING RATE", F_CR), MESH_ROW("POWER", F_PWR),
    MESH_ONE("SYNC WORD", F_SYNC, SYNCS), MESH_ON("CRC", F_CRC),
    { .label = "RESET RADIO", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = o_radio_default },
};
static const ls_opt_ctx_t CTX_RADIO = { .name = "RADIO", .job = -1, .radio = LS_RSEL_LORA,
                                        LS_OPT_ROWS(OPT_RADIO) };

static void mesh_radio_chosen(ls_rsel_radio_t radio)
{
    (void)radio; ls_opt_open(&CTX_RADIO);
}
static void mesh_radio_open(void) { ls_rsel_open_fixed(LS_RSEL_LORA, mesh_radio_chosen); }

static const ls_opt_t OPT_NODE[] = {
    MESH_ROW("NAME", F_NAME), MESH_ROW("ADVERT EVERY", F_AEVERY),
    MESH_ONE("ROLE", F_ROLE, ROLES), MESH_ON("FORWARDING", F_REPEAT),
    MESH_ONE("LOCATION", F_LOC, PLACES), MESH_ROW("LATITUDE", F_LAT), MESH_ROW("LONGITUDE", F_LON),
};
static const ls_opt_ctx_t CTX_NODE = { .name = "NODE", .job = -1, .radio = LS_RSEL_NONE,
                                       LS_OPT_ROWS(OPT_NODE) };

static const ls_opt_t OPT_BOOT[] = {
    MESH_ON("LISTEN", F_ALIS), MESH_ON("TRANSMIT", F_ATX), MESH_ON("ADVERT", F_ABOOT),
};
static const ls_opt_ctx_t CTX_BOOT = { .name = "AT BOOT", .job = -1, .radio = LS_RSEL_NONE,
                                       LS_OPT_ROWS(OPT_BOOT) };
#undef MESH_ROW
#undef MESH_ONE
#undef MESH_ON

/* CHANNELS: which one messages go out on, and the key of each private one.
   Slot 0 is the public channel and cannot be changed. */
static uint8_t s_send_to[LS_MESH_MAX_CHANNELS];
static void send_on_done(int i)
{
    if (i < 0 || i >= LS_MESH_MAX_CHANNELS) return;
    option_flash(ls_mesh_set_channel_active(s_send_to[i]) == ESP_OK ? "sending on this channel" : "channel change failed");
}
static void o_send_on(const ls_opt_t *o)
{
    (void)o;
    ls_mesh_chan_t c[LS_MESH_MAX_CHANNELS];
    const int n = ls_mesh_channels(c, LS_MESH_MAX_CHANNELS), now = ls_mesh_channel_active();
    int at = -1, rows = 0;
    ls_picker_open("SEND ON", send_on_done);
    for (int i = 0; i < n; i++) {
        if (!c[i].fixed && !c[i].psk[0]) continue;   /* no key: nothing goes out on it */
        char l[LS_PICKER_TEXT];
        snprintf(l, sizeof(l), "%d %.*s", i, LS_MESH_CHAN_NAME - 1, c[i].name[0] ? c[i].name : "(no name)");
        ls_picker_add(l, NULL);
        if (i == now) at = rows;
        s_send_to[rows++] = (uint8_t)i;
    }
    ls_picker_empty_reason(LS_TEXT(t_scr_mesh_no_channel_has_a, "no channel has a key"));
    ls_picker_select(at);
}
static void o_send_on_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    ls_mesh_chan_t c[LS_MESH_MAX_CHANNELS];
    const int count = ls_mesh_channels(c, LS_MESH_MAX_CHANNELS);
    const int i = ls_mesh_channel_active();
    if (i >= 0 && i < count)
        snprintf(out, n, "%d %.*s", i, LS_MESH_CHAN_NAME - 1, c[i].name[0] ? c[i].name : "(empty)");
    else
        snprintf(out, n, "--");
}
static void o_chan(const ls_opt_t *o) { open_field_edit(CHAN_FIELD_BASE + o->arg); }
static void o_chan_show(const ls_opt_t *o, char *out, size_t n)
{
    ls_mesh_chan_t c[LS_MESH_MAX_CHANNELS];
    const int count = ls_mesh_channels(c, LS_MESH_MAX_CHANNELS);
    if (o->arg >= count) { snprintf(out, n, "--"); return; }
    if (c[o->arg].fixed) snprintf(out, n, "public");
    else snprintf(out, n, "%s", !c[o->arg].psk[0] ? "no key" : c[o->arg].name[0] == '#' ? c[o->arg].name : "key set");
}
static const char *o_chan_why(const ls_opt_t *o)
{
    return o->arg == 0 ? "The public channel is fixed" : NULL;
}
#define CHAN_ROW(l, i) { .label = (l), .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .arg = (i), .act = o_chan, \
                         .show = o_chan_show, .why_not = o_chan_why }
static const ls_opt_t OPT_CHAN[] = {
    { .label = "SEND ON", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .act = o_send_on, .show = o_send_on_show },
    CHAN_ROW("CHANNEL 0", 0), CHAN_ROW("CHANNEL 1", 1),
    CHAN_ROW("CHANNEL 2", 2), CHAN_ROW("CHANNEL 3", 3),
};
#undef CHAN_ROW
static const ls_opt_ctx_t CTX_CHAN = { .name = "CHANNELS", .job = -1, .radio = LS_RSEL_NONE,
                                       LS_OPT_ROWS(OPT_CHAN) };

static void mesh_options_again(void);
static void o_bridge(const ls_opt_t *o)
{
    (void)o;
    const ls_opt_ctx_t *c = (const ls_opt_ctx_t *)ls_bridge_options();
    if (!c) { option_flash("BRIDGE is not on the board"); return; }
    ls_opt_open(c);
    ls_opt_back("MESH", mesh_options_again);
}
static void o_bridge_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    ls_bridge_status_t b;
    if (!ls_bridge_status(&b) || (!b.armed && !b.npair)) { snprintf(out, n, "OFF"); return; }
    snprintf(out, n, "%s %u %s", b.armed ? "ON" : "OFF", b.npair, b.npair == 1 ? "pair" : "prs");
}

/* The top: what the node is doing now, then a list per subject. */
static int o_run_get(const ls_opt_t *o) { (void)o; return ls_mesh_running(); }
static void o_run(const ls_opt_t *o, int v) { (void)o; v ? act_start_on() : act_stop(); post_result(); }
static int o_tx_get(const ls_opt_t *o) { (void)o; return ls_mesh_tx_enabled(); }
static void o_tx(const ls_opt_t *o, int v) { (void)o; act_set_tx(v != 0); post_result(); }
static const char *o_tx_why(const ls_opt_t *o)
{
    (void)o;
    return ls_mesh_running() ? NULL : "Start the mesh first";
}
static void o_advert(const ls_opt_t *o)
{
    (void)o;
    option_flash(ls_mesh_advertise() == ESP_OK ? "advert queued" : "advert failed");
}
static const char *o_advert_why(const ls_opt_t *o)
{
    (void)o;
    return ls_mesh_tx_enabled() ? NULL : "Arm TRANSMIT first";
}
static double o_probe_num(const ls_opt_t *o)
{
    ls_mesh_inspect_get(&s_inspect_view);
    return o->arg == 0 ? s_inspect_view.options.timeout_s : o->arg == 1 ?
        s_inspect_view.options.interval_s : s_inspect_view.options.repeat_minutes;
}
static void o_probe_set(const ls_opt_t *o, double value)
{
    ls_mesh_inspect_get(&s_inspect_view);
    ls_inspect_options_t config = s_inspect_view.options;
    if (o->arg == 0) config.timeout_s = (uint16_t)value;
    else if (o->arg == 1) config.interval_s = (uint16_t)value;
    else config.repeat_minutes = (uint16_t)value;
    ls_mesh_inspect_set_options(config);
}
static void o_probe_show(const ls_opt_t *o, char *out, size_t n)
{
    int v = (int)o_probe_num(o);
    if (o->arg == 2) { if (v) snprintf(out, n, "EVERY %d MIN", v); else snprintf(out, n, "OFF"); }
    else snprintf(out, n, "%d SEC", v);
}
#define PROBE_ROW(label_, arg_, low_, high_, step_) { .label = label_, .kind = LS_OPT_LEVEL, \
    .arg = arg_, .num = o_probe_num, .set_num = o_probe_set, .lo = low_, .hi = high_, \
    .step = step_, .show = o_probe_show }
static const char *o_pw_text(const ls_opt_t *o) { (void)o; return s_inspect_pw; }
static void o_pw_set(const ls_opt_t *o, const char *text)
{
    (void)o;
    snprintf(s_inspect_pw, sizeof(s_inspect_pw), "%s", text ? text : "");
}
static void o_pw_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (!s_inspect_pw[0]) { snprintf(out, n, "BLANK (GUEST)"); return; }
    size_t k = strlen(s_inspect_pw);
    snprintf(out, n, "%.*s", (int)(k < n - 1 ? k : n - 1), "***************");
}
static int o_answer_get(const ls_opt_t *o) { (void)o; return ls_mesh_telem_allowed(s_detail_id); }
static void o_answer_set(const ls_opt_t *o, int v)
{
    (void)o;
    if (ls_mesh_telem_allow(s_detail_id, v != 0) != ESP_OK) {
        ls_notice_t note = {.title = "TELEMETRY", .body = "Allow list is full (8 nodes)", .hue = TUI_YELLOW};
        ls_notify_post_quiet(&note);
    }
}
static const char *o_answer_why(const ls_opt_t *o)
{
    (void)o;
    return s_detail && s_detail_id[0] ? NULL : "Open a node first";
}
static const ls_opt_t OPT_INSPECT[] = {
    PROBE_ROW("TIMEOUT", 0, 5, 120, 5),
    PROBE_ROW("MIN INTERVAL", 1, 30, 3600, 30),
    PROBE_ROW("AUTO REPEAT", 2, 0, 60, 1),
    { .label = "PASSWORD", .kind = LS_OPT_TEXT, .text = o_pw_text, .set_text = o_pw_set,
      .max = LS_INSPECT_PASSWORD_MAX, .show = o_pw_show },
    { .label = "ANSWER", .kind = LS_OPT_TOGGLE, .get = o_answer_get,
      .set = o_answer_set, .why_not = o_answer_why },
    { .label = "FORGET CONTACT", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = o_forget },
};
static const ls_opt_ctx_t CTX_INSPECT = { .name = "INSPECT", .job = -1,
    .radio = LS_RSEL_LORA, LS_OPT_ROWS(OPT_INSPECT) };

static int o_xl_get(const ls_opt_t *o) { (void)o; return s_xl; }
static void o_xl_set(const ls_opt_t *o, int v)
{
    (void)o;
    s_xl = v != 0;
    memset(s_xlc, 0, sizeof(s_xlc));
}
static void o_read_all(const ls_opt_t *o)
{
    (void)o;
    ls_inbox_read_all();
    option_flash("every conversation read");
}
static const char *const XL_NAMES[] = { "OFF", "AUTO" };
static const ls_opt_t OPT_MESH[] = {
    { .label = "MESH", .kind = LS_OPT_TOGGLE, .get = o_run_get, .set = o_run },
    { .label = "TRANSLATE", .kind = LS_OPT_TOGGLE, .names = XL_NAMES, .get = o_xl_get, .set = o_xl_set },
    { .label = "MARK ALL READ", .kind = LS_OPT_ACTION, .act = o_read_all },
    { .label = "TRANSMIT", .kind = LS_OPT_TOGGLE, .get = o_tx_get, .set = o_tx, .why_not = o_tx_why },
    { .label = "SEND ADVERT", .kind = LS_OPT_ACTION, .act = o_advert,
      .why_not = o_advert_why },
    { .label = "INSPECT", .kind = LS_OPT_MENU, .sub = &CTX_INSPECT },
    { .label = "NODE", .kind = LS_OPT_MENU, .sub = &CTX_NODE },
    { .label = "RADIO", .kind = LS_OPT_MENU, .sub = &CTX_RADIO },
    { .label = "CHANNELS", .kind = LS_OPT_MENU, .sub = &CTX_CHAN },
    { .label = "BRIDGE", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .act = o_bridge, .show = o_bridge_show },
    { .label = "AT BOOT", .kind = LS_OPT_MENU, .sub = &CTX_BOOT },
    { .label = "VOICE", .kind = LS_OPT_MENU, .sub = &ls_voice_ctx_mesh },
    { .label = "ADD CONTACT", .kind = LS_OPT_ACTION, .act = o_contact },
};
/* The key at the bottom of the page: ARM TX, or START MESH on the square one. */
static bool sq_no_lora(void);
static bool mesh_on_page(const ls_opt_t *o)
{
    if (s_tx_rect.h <= 0) return false;
    if (o->get == o_tx_get) return ls_mesh_running();
    return o->get == o_run_get && !ls_mesh_running() && ls_tui_is_square() && !sq_no_lora();
}
static const ls_opt_ctx_t CTX_MESH = { .page_has = mesh_on_page, .name = "MESH", .job = -1, .radio = LS_RSEL_LORA,
                                       LS_OPT_ROWS(OPT_MESH) };
static void mesh_options_again(void) { ls_opt_open(&CTX_MESH); }

/* The pages, and OPTIONS in the last cell: a list over the page, not a
   page of its own. */
#define TAB_CELLS (PAGE__COUNT + 1)
static const char *tab_name(int i) { return i < PAGE__COUNT ? PAGE_NAMES[i] : "OPTIONS"; }

static tui_rect page_tab_rect(tui_rect bar, int i)
{
    int text[TAB_CELLS], down, n = TAB_CELLS;
    for (int k = 0; k < TAB_CELLS; k++) text[k] = (int)strlen(tab_name(k)) + 2;
    bar = ls_lens_side(bar, ls_lens_keys(bar, n, text, 1, &down), &n, &i);
    const int cw = bar.w / n;
    const int x0 = bar.x + i * cw;
    const int w  = (i == n - 1) ? bar.x + bar.w - x0 : cw;
    return tui_rect_make(x0, bar.y, w, bar.h);
}

static void portrait_tabs(tui_surface *sf, tui_rect bar)
{
    for (int i = 0; i < TAB_CELLS; i++) {
        const tui_rect t = page_tab_rect(bar, i);
        const bool on = i < PAGE__COUNT && ((mesh_page_t)i == s_page);
        const uint8_t hue = on ? (TUI_GREEN | TUI_BRIGHT) : TUI_CYAN;

        ls_panel_box(sf, t, NULL, hue);
        tui_rect f = tui_rect_make(t.x + 1, t.y + 1, t.w - 2, t.h - 2);
        if (f.w <= 0 || f.h <= 0) {
            /* Too short for a box; the word alone still has to be readable. */
            const int len = (int)strlen(tab_name(i));
            tui_put_str(sf, bar, t.x + (t.w - len) / 2, t.y, tab_name(i),
                        A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            continue;
        }
        ls_fill_dither(sf, f, on ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);
        ls_dither_label(sf, f, (f.h - 1) / 2, tab_name(i),
                        A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
}

/* Landscape: where OPTIONS and the page tabs were drawn on the tab row. */
static tui_rect s_opt_tab;
static tui_rect s_page_tab[PAGE__COUNT];

/* -------------------------------------------------------------- landscape */

static void page_tabs(tui_surface *sf, tui_rect r)
{
    int x = r.x + 1;
    tui_put_char(sf, r, x - 1, r.y, '<', A(FAINT_FG, TUI_BLACK));
    for (int i = 0; i < PAGE__COUNT; i++) {
        const bool on = ((mesh_page_t)i == s_page);
        const char *page_name = ls_tr(PAGE_NAMES[i]);
        const int w = (int)strlen(page_name) + 2;
        tui_rect tab = tui_rect_make(x, r.y, w, 1);
        s_page_tab[i] = tab;
        tui_fill(sf, tab, ' ', on ? A(TUI_BLACK, TUI_CYAN) : A(TUI_WHITE, TUI_BLACK));
        tui_put_str(sf, r, x + 1, r.y, page_name,
                    on ? A(TUI_BLACK, TUI_CYAN) : A(TUI_CYAN, TUI_BLACK));
        x += w + 1;
    }
    tui_put_char(sf, r, x, r.y, '>', A(FAINT_FG, TUI_BLACK));
    x += 2;
    s_opt_tab = tui_rect_make(x, r.y, 9, 1);
    tui_fill(sf, s_opt_tab, ' ', A(TUI_WHITE, TUI_BLACK));
    tui_put_str(sf, r, x + 1, r.y, ls_tr("OPTIONS"), A(TUI_CYAN, TUI_BLACK));
    x += 9;
    if (s_flash_ttl > 0) {
        /* Longer than the room left: over the tabs, for the moment it shows. */
        int at = r.x + r.w - (int)strlen(s_flash);
        if (at > x + 2) at = x + 2;
        tui_put_str(sf, r, at < r.x ? r.x : at, r.y, s_flash, A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    } else
        tui_put_str(sf, r, x + 2, r.y, ls_fit(r.x + r.w - x - 2, ls_tr("/help for commands"), "/help"),
                    A(DIM_FG, TUI_BLACK));
}

static void draw_landscape(tui_surface *sf, tui_rect area,
                           const ls_mesh_stats_t *st, uint32_t now)
{
    tui_rect head = tui_rect_make(area.x, area.y, area.w, 1);
    tui_rect tabs = tui_rect_make(area.x, area.y + area.h - 1, area.w, 1);
    tui_rect body = tui_rect_make(area.x, area.y + 1, area.w, area.h - 2);

    header(sf, head, st);
    page_tabs(sf, tabs);

    switch (s_page) {
    case PAGE_CHAT: {
        /* Feed and a compact node rail. The rail is a quarter of the width -
           enough for a name and a signal meter, which is what you glance at
           while typing. */
        const int railw = body.w < 60 ? 15 : body.w / 4 < 28 ? body.w / 4 : 28;   /* 22 cut HARBOR ROOM to HARBOR RO */
        const int scopeh = body.h >= 14 ? 5 : 0;   /* only when there is room */
        tui_rect feed = tui_rect_make(body.x, body.y, body.w - railw, body.h - 3);
        tui_rect comp = tui_rect_make(body.x, body.y + feed.h, body.w - railw, 3);
        tui_rect rail = tui_rect_make(body.x + body.w - railw, body.y,
                                      railw, body.h - scopeh);
        tui_rect scope = tui_rect_make(body.x + body.w - railw,
                                       body.y + body.h - scopeh, railw, scopeh);
        draw_feed(sf, feed, now, true);
        draw_compose(sf, comp, st);
        /* Landscape can open the keyboard too. The QWERTY is
           detachable, so "landscape" is not a promise that one is
           attached - which is how the compose line came to be unusable on a
           unit being carried without it. */
        s_compose_rect = comp;
        if (thr_multi()) {
            draw_threads(sf, rail, now);
        } else {
            draw_nodes(sf, rail, now, true);
            pulse_at(sf, rail, rail.x + rail.w / 2, rail.y + rail.h - 2);
        }
        if (scopeh) draw_scope(sf, scope);
        break;
    }
    case PAGE_NODES:

        if (s_detail && s_inspect_page) {
            draw_inspect(sf, body);
        } else if (s_detail) {
            const int lw = body.w * 45 / 100;
            draw_nodes(sf, tui_rect_make(body.x, body.y, lw, body.h), now, false);
            draw_detail(sf, tui_rect_make(body.x + lw, body.y,
                                          body.w - lw, body.h), now);
        } else {
            draw_nodes(sf, body, now, false);
        }
        break;
    default: break;
    }
}

/* ------------------------------------------------------- a square face -- */

/* The conversation, or the nodes, has the glass. One row says which page and
   how the radio is; three rows at the bottom are what a thumb wants next. The
   rest of the keys are on the bottom sheet. */
enum { SQ_K_PAGE, SQ_K_RUN, SQ_K_ARM, SQ_K_ADVERT, SQ_K_RADIO, SQ_K_OPT, SQ_KEYS };
static tui_rect s_sq_tab[PAGE__COUNT];

static void sq_say(tui_surface *sf, tui_rect r, int y)
{
    if (s_flash_ttl <= 0 || !s_flash[0]) return;
    char l[2][64];
    const int k = ls_wrap_text(s_flash, r.w - 6 < 60 ? r.w - 6 : 60, (char *)l, sizeof(l[0]), 2);
    for (int i = 0; i < k; i++) {
        char t[68];
        snprintf(t, sizeof(t), "  %.60s  ", l[i]);
        tui_put_str(sf, r, r.x + (r.w - (int)strlen(t)) / 2, y - k + 1 + i, t, SQ_BRIGHT(TUI_YELLOW));
    }
}

static void sq_nodes(tui_surface *sf, tui_rect r, const ls_mesh_stats_t *st, uint32_t now)
{
    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS), nev = ls_mesh_events(s_ev_buf, LS_MESH_MAX_EVENTS);
    if (s_sel >= n) s_sel = n ? n - 1 : 0;
    if (!n) { sq_idle(sf, r, now, true); return; }
    const char *over;
    char t[48], u[24];
    const uint32_t span = sq_ev_span(nev, now, &over);
    snprintf(t, sizeof(t), "last %s", over);
    sq_rule(sf, r, r.y, "HEARD", nev ? t : "", TUI_MAGENTA);
    if (st->running && st->rx_packets) sigmeter(sf, r, r.x + 11, r.y, 5, st->last_rssi, state_hue(st));
    const tui_rect list = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
    const int rows = list.h / 3;
    s_node_rect = list;
    (void)ls_drag_scroll(&s_node_drag.drag, list, 3, &s_node_top, n, rows);
    if (s_node_top > n - rows) s_node_top = n - rows;
    if (s_node_top < 0) s_node_top = 0;
    int y = list.y;
    for (int i = s_node_top; i < n && i < s_node_top + rows; i++, y += 3) {
        const ls_mesh_peer_t *p = &s_peer_buf[i];
        const uint8_t hue = sq_node_hue(i);
        const int right = r.x + r.w - 1;
        snprintf(t, sizeof(t), "%.18s", p->name[0] ? p->name : p->id);
        tui_put_str(sf, r, r.x + 1, y, t, SQ_BRIGHT(hue));
        if (p->last_heard) {
            snprintf(t, sizeof(t), "%.0f dBm", (double)p->rssi);
            tui_put_str(sf, r, right - 6 - (int)strlen(t), y, t, SQ_BRIGHT(TUI_WHITE));
            sigmeter(sf, r, right - 5, y, 5, p->rssi, hue);
            age_str(u, sizeof(u), p->last_heard, now);
        } else snprintf(u, sizeof(u), "saved");
        tui_put_str(sf, r, r.x + 1, y + 1, role_word(p->type), SQ_INK(TUI_WHITE));
        if (sq_where(p, t, sizeof(t))) tui_put_str(sf, r, r.x + 15, y + 1, t, SQ_INK(TUI_CYAN));
        tui_put_str(sf, r, right - (int)strlen(u), y + 1, u, SQ_INK(TUI_WHITE));
        sq_lane(sf, tui_rect_make(r.x + 1, y + 2, r.w - 2, 1), i, nev, n, span, now, SQ_INK(hue));
    }
    /* What the channel sounds like, in the rows the list leaves: ten looks a
       second, newest at the right, on the radio's own fixed scale. */
    const tui_rect g = tui_rect_make(r.x + 1, y + 1, r.w - 2, r.y + r.h - y - 1);
    if (!st->running || g.h < 2) return;
    const int want = g.w * 2 < LS_MESH_SCOPE_N ? g.w * 2 : LS_MESH_SCOPE_N;
    const int k = ls_mesh_scope(s_scope_buf, want);
    float last = 0;
    int was = -1;
    for (int i = 0; i < k; i++) {
        const float v = s_scope_buf[i];
        if (v == 0.0f) { was = -1; continue; }
        const int dy = g.h * 4 - 1 - (int)((v < -130 ? 0 : v > -30 ? 100 : v + 130) / 100 * (float)(g.h * 4 - 1));
        const int dx = g.w * 2 - k + i;
        sq_stem(sf, g, dx, was < 0 || dy == was ? dy : was < dy ? was + 1 : was - 1, dy, SQ_BRIGHT(v > -75 ? TUI_YELLOW : TUI_GREEN));
        was = dy;
        last = v;
    }
    snprintf(t, sizeof(t), "%.0f dBm", (double)last);
    sq_rule(sf, r, y, "CHANNEL NOW", last != 0.0f ? t : "", TUI_GREEN);
}

/* One node: how it is heard, where it is, and every frame of it in the log. */
static void sq_detail(tui_surface *sf, tui_rect r, uint32_t now)
{
    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS), i = detail_index(n);
    if (i < 0) { tui_put_str(sf, r, r.x + 2, r.y + 2, ls_tr("no longer in the list"), SQ_INK(TUI_WHITE)); return; }
    const ls_mesh_peer_t *p = &s_peer_buf[i];
    const uint8_t hue = sq_node_hue(i);
    char t[72], a[8], b[8];
    int y = r.y;
    snprintf(t, sizeof(t), "%d / %d", i + 1, n);
    sq_rule(sf, r, y++, p->name[0] ? p->name : "UNNAMED", t, hue);
    tui_put_str(sf, r, r.x + 1, y, p->id, SQ_BRIGHT(TUI_WHITE));
    tui_put_str(sf, r, r.x + 19, y++, role_word(p->type), SQ_INK(TUI_WHITE));
    if (p->last_heard) {
        age_str(a, sizeof(a), p->last_heard, now);
        age_str(b, sizeof(b), p->first_heard, now);
        snprintf(t, sizeof(t), "%.0f dBm   SNR %.1f dB", (double)p->rssi, (double)p->snr);
        tui_put_str(sf, r, r.x + 1, y, t, SQ_BRIGHT(hue));
        sigmeter(sf, r, r.x + r.w - 8, y++, 7, p->rssi, hue);
        snprintf(t, sizeof(t), "heard %s ago, %lu adverts in %s", a, (unsigned long)p->adverts, b);
        tui_put_str(sf, r, r.x + 1, y++, t, SQ_INK(TUI_WHITE));
    } else tui_put_str(sf, r, r.x + 1, y++, ls_tr("saved, not heard yet"), SQ_INK(TUI_WHITE));
    if (p->has_loc) {
        const bool far = sq_where(p, t, sizeof(t));
        if (far) tui_put_str(sf, r, r.x + 1, y, t, SQ_BRIGHT(TUI_CYAN));
        snprintf(t, sizeof(t), "%.5f %.5f", p->lat_e6 / 1e6, p->lon_e6 / 1e6);
        tui_put_str(sf, r, far ? r.x + 19 : r.x + 1, y++, t, SQ_INK(TUI_WHITE));
    }
    /* What identifies it, to check against another device. */
    for (int k = 0; k < 2; k++, y++)
        for (int j = 0; j < 16; j++) {
            snprintf(t, sizeof(t), "%02x", p->pub_key[k * 16 + j]);
            tui_put_str(sf, r, r.x + 1 + j * 2 + j / 4, y, t, LS_ATTR_FAINT);
        }
    const int keys = r.y + r.h - 7;
    /* Its frames, oldest at the left, each as tall as it was strong. */
    const int nev = ls_mesh_events(s_ev_buf, LS_MESH_MAX_EVENTS);
    int nh = 0;
    uint32_t oldest = 0;
    for (int k = 0; k < nev; k++) if (sq_who(&s_ev_buf[k], n) == i) { nh++; oldest = s_ev_buf[k].t; }
    const tui_rect g = tui_rect_make(r.x + 6, y + 1, r.w - 7, keys - y - 1);
    if (nh && g.h > 1) {
        age_str(a, sizeof(a), oldest, now);
        snprintf(t, sizeof(t), "%d %s, %s", nh, nh == 1 ? "frame" : "frames", a);
        sq_rule(sf, r, y, "SIGNAL", t, hue);
        tui_put_str(sf, r, r.x + 1, g.y, "-40", LS_ATTR_FAINT);
        tui_put_str(sf, r, r.x + 1, g.y + g.h - 1, "-120", LS_ATTR_FAINT);
        const int pitch = g.w * 2 / nh > 8 ? 8 : g.w * 2 / nh;
        for (int k = 0, at = 0; k < nev; k++) {
            const ls_mesh_event_t *e = &s_ev_buf[k];
            if (sq_who(e, n) != i) continue;
            float f = (e->rssi + 120.0f) / 80.0f;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            const int x = g.w * 2 - 2 - at++ * pitch, top = (int)((1.0f - f) * (float)(g.h * 4 - 1));
            const uint8_t ink = SQ_BRIGHT(f > 0.55f ? TUI_GREEN : f > 0.30f ? TUI_YELLOW : TUI_RED);
            sq_stem(sf, g, x, g.h * 4 - 1, top, ink);
            if (pitch > 3) sq_stem(sf, g, x + 1, g.h * 4 - 1, top, ink);
        }
    }
    static const uint8_t KH[DETAIL_ACTS] = { TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA };
    for (int k = 0; k < DETAIL_ACTS; k++) {
        const bool dead = k == 2 && !p->has_loc;
        const int w = k < 2 ? r.w * 3 / 5 : r.w / 2;    /* writing to it is what the page is for */
        s_act_rect[k] = tui_rect_make(r.x + (k & 1) * w, k < 2 ? keys : keys + 4, k & 1 ? r.w - w : w - 1, k < 2 ? 4 : 3);
        if (!k) snprintf(t, sizeof(t), "%s", ls_mesh_listen_only() ? "receive only" : ls_mesh_tx_enabled() ? "transmitter armed" : "transmitter off");
        sq_key(sf, r, s_act_rect[k], ACT_NAME[k], !k ? t : dead ? "no position" : NULL, dead ? TUI_BLACK : KH[k],
               k == s_act_pressed && s_act_press_ttl > 0);
    }
}

static void draw_square(tui_surface *sf, tui_rect a, const ls_mesh_stats_t *st, uint32_t now)
{
    char t[48];
    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    snprintf(t, sizeof(t), "%s %d", ls_tr(PAGE_NAMES[PAGE_NODES]), n);
    const bool none = sq_no_lora();
    const char *w = !none ? state_word(st) : s_page == PAGE_CHAT ? "" : "NO LORA RADIO";
    const int meter = st->running && st->rx_packets ? 6 : 0;
    /* Leave room for the signal history even with all six node rows. */
    const bool roster = s_page == PAGE_NODES && !s_detail && n > 0;
    sq_tabs(sf, a, (const char *const[PAGE__COUNT]){ PAGE_NAMES[PAGE_CHAT], t }, PAGE__COUNT, (int)s_page, roster ? w : NULL, s_sq_tab);
    const int top = SQ_TAB_ROWS + (!roster && (*w || meter));
    if (!roster && *w) tui_put_str(sf, a, a.x + a.w - 1 - meter - (int)strlen(w), a.y + SQ_TAB_ROWS, w, SQ_BRIGHT(none ? TUI_YELLOW : state_hue(st)));
    if (!roster && meter) sigmeter(sf, a, a.x + a.w - 6, a.y + SQ_TAB_ROWS, 5, st->last_rssi, state_hue(st));

    const ls_btn_t deck[SQ_KEYS] = {
        { .label = s_page == PAGE_CHAT ? "NODES" : "CHAT" },
        { .label = none ? "RADIOS" : st->running ? "STOP" : "START", .value = none ? "fitted" : "mesh", .on = st->running },
        { .label = st->tx_enabled ? "DISARM" : "ARM TX", .on = st->tx_enabled, .dim = !st->running || ls_mesh_listen_only() },
        { .label = "ADVERT", .value = "say hello", .dim = !st->tx_enabled },
        { .label = "RADIO", .value = "band, SF" },
        { .label = "OPTIONS", .key = 'o' },
    };
    ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y + a.h, a.w, 0), deck, SQ_KEYS, -1, LS_BTN_SLOT_QUICK);

    tui_rect body = tui_rect_make(a.x, a.y + top, a.w, a.h - top);
    if (s_page == PAGE_NODES && s_detail) {
        if (s_inspect_page) draw_inspect(sf, body); else sq_detail(sf, body, now);
        sq_say(sf, a, body.y);
        return;
    }
    /* The bottom four rows: START, or the line to type on and its key. */
    const bool app = dest_net() != LS_NODE_NET_MESHCORE;
    const bool line = s_page == PAGE_CHAT && ((st->running && !ls_mesh_listen_only()) || app);
    if (!st->running || line) body.h -= 4;
    const tui_rect low = tui_rect_make(a.x, a.y + a.h - 4, a.w, 4);
    if (s_page == PAGE_NODES) {
        sq_nodes(sf, body, st, now);
    } else {
        if (thr_multi()) { draw_strip(sf, tui_rect_make(body.x, body.y, body.w, 1)); body.y++; body.h--; }
        draw_feed(sf, body, now, true);
        ls_mesh_radio_t rc;
        sq_radio(&rc);
        if (none) snprintf(t, sizeof(t), " NO LORA RADIO ");
        else snprintf(t, sizeof(t), " %.3f MHz ", rc.freq_hz / 1e6);
        tui_put_str(sf, body, body.x + body.w - 2 - (int)strlen(t), body.y, t, SQ_INK(TUI_CYAN));
        const int foot = body.y + body.h - 1;
        char br[64];
        uint8_t ba = SQ_INK(TUI_WHITE);
        if (s_flash_ttl > 0) {
            /* what was just said has the line for its moment */
        } else if (bridge_line(br, sizeof(br), true, &ba)) {
            snprintf(t, sizeof(t), " %.40s ", br);
            tui_put_str(sf, body, body.x + 2, foot, t, ba);
        } else if (st->running) {
            const unsigned long v[2] = { (unsigned long)st->rx_packets, (unsigned long)st->tx_packets };
            int fx = body.x + 2;
            for (int i = 0; i < (ls_mesh_listen_only() ? 1 : 2); i++) {
                snprintf(t, sizeof(t), " %lu %s ", v[i], i ? "sent" : "heard");
                tui_put_str(sf, body, fx, foot, t, SQ_BRIGHT(i ? TUI_YELLOW : TUI_GREEN));
                fx += (int)strlen(t) + 1;
            }
            if (st->rx_packets) {
                snprintf(t, sizeof(t), " %.0f dBm  SNR %.1f ", (double)st->last_rssi, (double)st->last_snr);
                tui_put_str(sf, body, body.x + body.w - 2 - (int)strlen(t), foot, t, SQ_INK(TUI_WHITE));
            }
        }
    }
    sq_say(sf, a, body.y + body.h - 1);
    if (!line) {
        if (st->running) return;
        s_tx_rect = low;
        if (none) { sq_key(sf, a, low, "RADIOS", "what is fitted", TUI_YELLOW, false); return; }
        ls_mesh_radio_t rc;
        sq_radio(&rc);
        snprintf(t, sizeof(t), "%.3f MHz SF%d%s", rc.freq_hz / 1e6, rc.sf, ls_mesh_listen_only() ? " on the W16" : "");
        sq_key(sf, a, low, ls_mesh_listen_only() ? "LISTEN" : "START MESH", t, TUI_GREEN, false);
        return;
    }
    const int kw = app ? s_compose_len ? 10 : 0 : 10;
    const tui_rect c = tui_rect_make(low.x, low.y, low.w - kw, 4);
    const bool can = app || st->tx_enabled;
    s_compose_rect = c;
    tui_fill(sf, c, ' ', SQ_INK(TUI_WHITE));
    ls_rframe(sf, a, c, '-', SQ_BRIGHT(can ? TUI_GREEN : TUI_YELLOW));
    s_lock_chip = tui_rect_make(0, -1, 0, 0);
    int tx = c.x + 2;
    uint8_t at;
    char nm[40];
    if (chip_label(nm, sizeof(nm), &at)) {
        snprintf(t, sizeof(t), " %.12s ", nm);
        tui_put_str(sf, c, c.x + 1, c.y + 1, t, at);
        tx = c.x + 2 + (int)strlen(t);
        s_lock_chip = tui_rect_make(c.x, c.y, (int)strlen(t) + 1, 4);
    }
    /* Two lines of what is being written, its end always in sight, and the
       caret. Empty, it says where the words would go. */
    const int room = c.x + c.w - 2 - tx > 46 ? 46 : c.x + c.w - 2 - tx;
    int from[2] = {0, 0}, upto[2] = {0, 0}, lines = 0;
    for (int at0 = 0; at0 < s_compose_len && room > 3;) {     /* broken at spaces, the last two kept */
        int stop, next = ls_textbuf_line(s_compose, s_compose_len, at0, room, &stop);
        if (lines == 2) { from[0] = from[1]; upto[0] = upto[1]; lines = 1; }
        from[lines] = at0; upto[lines++] = stop;
        if (next <= at0) break;
        at0 = next;
    }
    if (lines) upto[lines - 1] = s_compose_len;
    for (int i = 0; i < (lines ? lines : 1) && room > 0; i++) {
        const char *s = s_compose + from[i];
        if (!s_compose_len && s_lock_chip.h <= 0) {
            const int cn = ls_mesh_channels(s_chan_buf, LS_MESH_MAX_CHANNELS), ci = ls_mesh_channel_active();
            snprintf(nm, sizeof(nm), "#%.24s ", ci >= 0 && ci < cn ? s_chan_buf[ci].name : "public");
            s = nm;
        } else if (!s_compose_len) s = "";
        snprintf(t, sizeof(t), "%.*s", lines && upto[i] - from[i] < room ? upto[i] - from[i] : room, s);
        tui_put_str(sf, c, tx, c.y + 1 + i, t, s_compose_len ? SQ_BRIGHT(TUI_WHITE) : SQ_INK(TUI_CYAN));
        const int len = (int)strlen(t);
        if (i + 1 >= lines && len < room) tui_put_char(sf, c, tx + len, c.y + 1 + i, '_', SQ_BRIGHT(TUI_GREEN));
    }
    if (!kw) return;
    s_tx_rect = tui_rect_make(low.x + low.w - kw, low.y, kw, 4);
    char say[16];
    snprintf(say, sizeof(say), "%d chars", s_compose_len);
    if (can && s_compose_len) sq_key(sf, a, s_tx_rect, "SEND", say, TUI_GREEN, false);
    else if (st->on_air) sq_key(sf, a, s_tx_rect, "ON AIR", "sending", TUI_RED, true);
    else sq_key(sf, a, s_tx_rect, st->tx_enabled ? "ARMED" : "ARM TX", st->tx_enabled ? "tx on" : "tx off", st->tx_enabled ? TUI_RED : TUI_YELLOW, st->tx_enabled);
}

/* --------------------------------------------------------------- portrait */

static void draw_portrait(tui_surface *sf, tui_rect area,
                          const ls_mesh_stats_t *st, uint32_t now)
{

    if (ls_tui_is_square()) { draw_square(sf, area, st, now); return; }
    const int armed_rows = 4;

    /* Three rows, because one row of a 10x17 cell is a 3 mm target
       and this is the control a thumb reaches for most - and because two
       rows have no middle to put the name on. At two, every tab drew its
       label on the top row with a row of solid colour underneath it, which
       is the fault the tabs, the tiles and both page bars all had. */
    const int bar_h = 3;
    s_page_bar = tui_rect_make(area.x, area.y, area.w, bar_h);
    portrait_tabs(sf, s_page_bar);

    const int bottom = area.y + area.h - armed_rows;
    if (s_flash_ttl > 0) {
        tui_rect result = tui_rect_make(area.x, area.y + bar_h, area.w, 2);
        tui_put_str(sf, result, result.x + 1, result.y, s_flash, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        if ((int)strlen(s_flash) > area.w - 2)
            tui_put_str(sf, result, result.x + 1, result.y + 1, s_flash + area.w - 2, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
    const int body_y = area.y + bar_h + (s_flash_ttl > 0 ? 2 : 1);
    tui_rect body = tui_rect_make(area.x, body_y, area.w, bottom - body_y);

    if (body.h < 3) return;

    if (s_page == PAGE_NODES) {

        if (s_detail) {
            draw_detail(sf, body, now);
        } else {
            /* The peer list gets the height, and the scope goes under it:
               both answer the same question, which is whether anything is
               out there. */
            const int scopeh = body.h >= 16 ? 6 : 0;
            tui_rect list = tui_rect_make(body.x, body.y, body.w, body.h - scopeh);
            draw_nodes(sf, list, now, false);
            if (scopeh)
                draw_scope(sf, tui_rect_make(body.x, body.y + list.h,
                                             body.w, scopeh));
        }
    } else {
        int y = body.y;

        const int near = body.h >= 40 ? 8 : 0;
        draw_on_air(sf, tui_rect_make(body.x, y, body.w, 7), st);
        y += 7;
        if (near) draw_ladder(sf, tui_rect_make(body.x, y, body.w, near), now);
        y += near;

        /* The compose target sits at the bottom of the page, where a chat window's compose line always is, and the feed takes what is left above it. */

        const int comp_h = 4;
        if (thr_multi()) draw_strip(sf, tui_rect_make(body.x, y++, body.w, 1));
        tui_rect feed = tui_rect_make(body.x, y, body.w,
                                      body.y + body.h - y - comp_h);
        if (feed.h > 3) draw_feed(sf, feed, now, true);

        s_compose_rect = tui_rect_make(body.x, body.y + body.h - comp_h,
                                       body.w, comp_h);
        if (feed.h > 3) {
            const bool app = dest_net() != LS_NODE_NET_MESHCORE;
            const bool can = app || (st->running && st->tx_enabled);
            const uint8_t hue = can ? TUI_GREEN : TUI_YELLOW;
            tui_rect c = s_compose_rect;

            /* While a frame is on the air this becomes the transmit
               indicator, exactly as the landscape compose line does: the bar
               is the real airtime, counted down. */
            if (!app && s_air_frames > 0 && s_air_total > 0) {
                ls_panel_box(sf, c, NULL, TUI_YELLOW | TUI_BRIGHT);
                const int wfill = ((s_air_total - s_air_frames) * (c.w - 6))
                                  / s_air_total;
                tui_put_str(sf, c, c.x + 2, c.y + 1, ls_tr("TX"),
                            A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
                for (int i = 0; i < c.w - 6; i++)
                    tui_put_char(sf, c, c.x + 5 + i, c.y + 1,
                                 i <= wfill ? LS_TUI_BLOCK_FULL : LS_TUI_TRACE(1),
                                 A(i <= wfill ? (TUI_YELLOW | TUI_BRIGHT)
                                              : FAINT_FG, TUI_BLACK));
            } else {
                ls_panel_box(sf, c, NULL, hue);
                tui_rect inner = tui_rect_make(c.x + 1, c.y + 1, c.w - 2, c.h - 2);

                /* The destination, in the posture that has no keyboard to type /pub with. */

                s_lock_chip = tui_rect_make(0, -1, 0, 0);
                char nm[40];
                uint8_t at;
                if (chip_label(nm, sizeof(nm), &at)) {
                    int w = (int)strlen(nm) + 2;
                    if (w > 16) w = 16;
                    if (w > inner.w / 2) w = inner.w / 2;
                    if (w > 3) {
                        s_lock_chip = tui_rect_make(c.x, c.y, w + 2, c.h);
                        tui_fill(sf, tui_rect_make(inner.x, inner.y, w, inner.h),
                                 ' ', at);
                        char chip[20];
                        snprintf(chip, sizeof(chip), "%.*s", w - 2, nm);
                        tui_put_str(sf, inner, inner.x + 1,
                                    inner.y + (inner.h - 1) / 2, chip, at);
                        inner = tui_rect_make(inner.x + w + 1, inner.y,
                                              inner.w - w - 1, inner.h);
                    }
                }

                ls_fill_dither(sf, inner, LS_DITHER_LIGHT, hue);
                /* It never names a key. This bar sits directly
                   above the ARM button, so "arm it below" points at
                   something on the glass; "MIC arms it" pointed at a key on
                   a keyboard that is not attached in this posture. */
                const char *what =
                    s_compose_len      ? s_compose :
                    app                ? "TAP TO WRITE" :
                    !st->running       ? "TAP TO TYPE - not running yet" :
                    !st->tx_enabled    ? "TAP TO TYPE - ARM BELOW TO SEND" :
                    chat_locked()      ? "TAP TO WRITE - PRIVATE"
                                       : "TAP TO WRITE A MESSAGE";
                ls_dither_label(sf, inner, (inner.h - 1) / 2, what,
                                A(hue | TUI_BRIGHT, TUI_BLACK));
            }
        }
    }

    {

        tui_rect bar = tui_rect_make(area.x, area.y + area.h - 4, area.w, 4);
        s_tx_rect = bar;

        const bool on = st->tx_enabled;
        const uint8_t hue = !st->running ? DIM_FG : on ? TUI_RED : TUI_GREEN;
        ls_panel_box(sf, bar, NULL, hue | (st->running ? TUI_BRIGHT : 0));
        tui_rect in = tui_rect_make(bar.x + 1, bar.y + 1, bar.w - 2, bar.h - 2);
        ls_fill_dither(sf, in, on ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);

        const char *word = !st->running ? "NOT RUNNING"
                         : on           ? "DISARM TX"
                                        : "ARM TX";
        ls_dither_label(sf, in, 0, word, A(hue | TUI_BRIGHT, TUI_BLACK));

        char sub[48];
        if (!st->running) {
            snprintf(sub, sizeof(sub), "%s", ls_tr("OPTIONS starts the stack"));
        } else if (on) {
            snprintf(sub, sizeof(sub), "%s", ls_tr(st->on_air ? "radio is transmitting" : "armed - ready to transmit"));
        } else {
            ls_mesh_radio_t rc;
            ls_mesh_get_radio(&rc);
            snprintf(sub, sizeof(sub), ls_tr("%.3f MHz at %d dBm"),
                     rc.freq_hz / 1e6, (int)rc.power_dbm);
        }
        if (in.h >= 2)
            ls_dither_label(sf, in, 1, sub, A(DIM_FG, TUI_BLACK));
    }
}

/* ---------------------------------------------------------------- screen */

/* While MESH is on screen the LoRa chip is the mesh's: a background receiver
   (FM on the LR2021, say) lets go until the screen closes. */
static void leave(void)
{
    ls_mesh_radio_front(false);
    ls_inbox_set_open(NULL);
}

static void enter(void)
{
    ls_mesh_radio_front(true);
    s_page = PAGE_CHAT;
    s_feed_back = 0;
    s_sel = 0; s_field = 0; s_edit_field = -1;
    s_node_top = 0; s_node_free = false;
    s_detail = false; s_inspect_page = false; s_detail_id[0] = 0;
    s_compose_len = 0; s_compose[0] = 0;
    s_thr_rev = UINT32_MAX;
    s_nthr = 0;
    thr_open(0);
    s_seen_msg = ls_mesh_msg_seq();
    s_seen_ev  = ls_mesh_event_seq();
    s_pulse = 0; s_flash_ttl = 0;
#if LS_TUI_HAS_COMPACT
    ls_mesh_desk_enter();
#endif
}

#if LS_TUI_HAS_COMPACT
/* In a desk window MESH is laid out as a messenger (scr_mesh_desk.c), except
   while the handheld layout was asked for or a node's own page is up. */
static bool desk_layout(void) { return ls_tui_compact() && !ls_mesh_desk_classic() && !s_detail; }
#endif

static void draw(tui_surface *sf, tui_rect area)
{
    ls_mesh_stats_t st;
    ls_mesh_get_stats(&st);

    const uint32_t ev = ls_mesh_event_seq();
    if (ev != s_seen_ev) { s_seen_ev = ev; s_pulse = 8; }
    else if (s_pulse > 0) s_pulse--;

    const uint32_t ms = ls_mesh_msg_seq();
    if (ms != s_seen_msg) { s_seen_msg = ms; s_pulse = 8; }
    ls_inbox_mesh_poll();
    thr_refresh();
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) {
        ls_inbox_set_open(&s_thr[0]);
        if (s_nthr && s_thr[0].unread) ls_inbox_read_all();
        /* The list at the left counts what arrived; the destination stays
           where it was put. */
        s_blink++;
        if (s_flash_ttl > 0) s_flash_ttl--;
        ls_mesh_desk_draw(sf, area, &st);
        return;
    }
#endif
    conv_follow();
    if (s_page == PAGE_CHAT && s_nthr) {
        ls_inbox_set_open(&s_thr[s_tsel]);
        if (s_thr[s_tsel].unread) ls_inbox_read(&s_thr[s_tsel]);
    } else {
        ls_inbox_set_open(NULL);
    }
    if (s_xl) xl_langs();
    s_xl_budget = 2;

    s_blink++;
    if (s_flash_ttl > 0) s_flash_ttl--;
    s_air_frames = st.on_air ? 1 : 0;
    s_air_total = 1;

    /* Every touch rect is cleared before the frame that
       fills it: a rect left over from the page you were on last is a
       tap that lands on something no longer drawn. The draw puts back
       whatever it actually put on the screen. */
    s_feed_rect = tui_rect_make(0, -1, 0, 0);
    s_compose_rect = tui_rect_make(0, -1, 0, 0);
    s_node_rect    = tui_rect_make(0, -1, 0, 0);
    s_tx_rect      = tui_rect_make(0, -1, 0, 0);
    s_thr_rect     = tui_rect_make(0, -1, 0, 0);
    s_strip_rect   = tui_rect_make(0, -1, 0, 0);
    for (int i = 0; i < DETAIL_ACTS; i++) s_act_rect[i] = tui_rect_make(0, -1, 0, 0);

    const uint32_t now = screen_now();
    if (mesh_wide()) draw_landscape(sf, area, &st, now);
    else                  draw_portrait(sf, area, &st, now);
}

/* ----------------------------------------------------------------- input */

static void act_start_on(void)
{
    flash(ls_mesh_start() == ESP_OK ? "started" : "start failed");
}

static void act_stop(void)
{
    flash(ls_mesh_stop() == ESP_OK ? "stopped" : "stop failed - radio busy");
}

static void act_set_tx(bool on)
{
    if (!ls_mesh_running()) { flash(LS_KEYS(LS_TEXT(t_scr_mesh_not_running_start, "not running - /start"), "not running - see OPTIONS")); return; }
    if (on && ls_mesh_listen_only()) { flash("receive only"); return; }
    ls_mesh_set_tx(on);
    flash(on ? "TRANSMIT ARMED" : "transmit disarmed");
}

static bool act_send(void)
{
    if (!s_compose_len) return true;
    const ls_inbox_thread_t *t = s_tsel > 0 && s_tsel < s_nthr ? &s_thr[s_tsel] : NULL;
    const uint8_t net = dest_net();
    const uint64_t peer = t && t->kind == LS_INBOX_T_DM ? (net == t->net ? t->peer : t->link_id) : 0;
    if (net != LS_NODE_NET_MESHCORE) {
        if (!ls_inbox_queue(net, LS_INBOX_OUT_TEXT, peer, t && t->kind == LS_INBOX_T_CHAN ? t->chan : 0, s_compose, 0, 0)) {
            flash("outbox full - try again");
            return true;
        }
        flash(ls_inbox_live(net) ? "handed to MESHTASTIC" : "waiting for MESHTASTIC to take it");
        s_compose_len = 0; s_compose[0] = 0;
        return true;
    }
    if (!ls_mesh_running()) { flash(LS_KEYS(LS_TEXT(t_scr_mesh_not_running_start_draft, "not running - /start; draft kept"), "not running, draft kept - see OPTIONS")); return true; }

    char id[17] = "";
    if (peer) snprintf(id, sizeof(id), "%016llX", (unsigned long long)peer);
    else if (!t && chat_locked()) snprintf(id, sizeof(id), "%s", s_lock_id);
    esp_err_t err;
    if (id[0]) {
        if (!ls_mesh_peer_known(id)) {
            flash(LS_TEXT(t_scr_mesh_not_heard_since_boot, "not heard since boot - waiting for its advert"));
            return true;
        }
        err = ls_mesh_send_dm_id(id, s_compose);
    } else {
        err = ls_mesh_send_text_on(t ? t->chan : conv_chan(), s_compose);
    }
    if (err == ESP_ERR_NOT_ALLOWED) { flash(ls_tui_is_square() ? "kept: ARM TX, then SEND" : LS_TEXT(t_scr_mesh_disarmed_type_arm, "disarmed - type /arm")); return true; }
    if (err == ESP_ERR_NOT_FOUND)   { flash(LS_TEXT(t_scr_mesh_that_node_is_not, "that node is not in the list")); return true; }
    if (err != ESP_OK)              { flash("send failed"); return true; }
    flash("message queued");
    s_compose_len = 0; s_compose[0] = 0;
    return true;
}

static void pick_flip(void);
static bool chip_tap(void)
{
    if (s_tsel > 0 && s_tsel < s_nthr) {
        if (s_thr[s_tsel].link_net) pick_flip();
        else thr_open(0);
        return true;
    }
    if (!chat_locked()) return false;
    conv_leave();
    flash("back on the channel");
    return true;
}

static void pick_flip(void)
{
    if (s_tsel <= 0 || s_tsel >= s_nthr || !s_thr[s_tsel].link_net) return;
    const ls_inbox_thread_t *t = &s_thr[s_tsel];
    s_pick = dest_net() == t->net ? t->link_net : t->net;
    flash(s_pick == LS_NODE_NET_MESHCORE ? "replies go on MeshCore" : "replies go on Meshtastic");
}

/* Typing without a keyboard attached.

   The compose line took characters from the router and there was no way to
   produce one in portrait, so portrait could read the channel and not answer
   on it. The overlay fills the same buffer the physical keyboard fills and
   then goes down the same path, slash commands included: a message typed on
   glass and a message typed on keys must not be able to behave differently,
   which they would the moment there were two send functions. */
static bool slash(const char *text);

static void compose_done(const char *text)
{
    snprintf(s_compose, sizeof(s_compose), "%s", text ? text : "");
    s_compose_len = (int)strlen(s_compose);
    if (!s_compose_len) return;
    if (slash(s_compose)) { s_compose_len = 0; s_compose[0] = 0; return; }
    act_send();
}

static void open_compose(void)
{
    ls_keyboard_open("MESSAGE", s_compose, COMPOSE_MAX - 1, compose_done);
}

/* The one-shot direct message is gone with the row it used. */

/* One of the four things a node's page can do. Shared by the letter keys and
   by the buttons, so a tap and a keystroke cannot drift apart. */
static void detail_act(int which)
{

    act_press_mark(which);

    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    const int idx = detail_index(n);
    if (idx < 0) { flash(LS_TEXT(t_scr_mesh_that_node_is_no, "that node is no longer in the list")); return; }
    const ls_mesh_peer_t *p = &s_peer_buf[idx];

    switch (which) {
    case 0:

        chat_lock_to(p->id, p->name);
        s_detail = false; s_inspect_page = false;
        s_page = PAGE_CHAT;
        flash(LS_KEYS(LS_TEXT(t_scr_mesh_chat_locked_esc_or, "chat locked - ESC or tap the name to leave"), "chat locked - tap the name to leave"));
        return;
    case 1: {
        /* The backend takes the whole public key: the 16-character id
           only names a node, it cannot address one. */
        char key[sizeof(p->pub_key) * 2 + 1];
        for (size_t i = 0; i < sizeof(p->pub_key); i++)
            snprintf(&key[i * 2], 3, "%02X", p->pub_key[i]);
        const esp_err_t e = ls_mesh_add_contact(key, p->name);
        flash(e == ESP_OK ? "saved as a contact" : "could not save it");
        return;
    }
    case 2: {
        if (!p->has_loc) { flash(LS_TEXT(t_scr_mesh_this_node_sends_no, "this node sends no position")); return; }

        /* Do not navigate to a map that cannot draw this node. */

        const double nlat = p->lat_e6 / 1e6, nlon = p->lon_e6 / 1e6;
        /* CartoCore's maps are not that archive: MAP itself says where the
           card has nothing. Asked anyway, every node was "outside". */
        const int z = ls_map_cartocore_style() ? ls_map_zoom() : ls_map_zoom_covering(nlat, nlon);
        if (z < 0) {
            flash(LS_TEXT(t_scr_mesh_that_node_is_outside, "that node is outside this map archive"));
            return;
        }
        if (z != ls_map_zoom()) ls_map_zoom_by(z - ls_map_zoom());
        ls_map_center(nlat, nlon);
        const ls_app_t *app = ls_app_by_id("map");
        const int si = (app && app->screen) ? ls_tui_screen_index_of(app->screen)
                                            : -1;
        if (si >= 0) ls_tui_screen_show(si);
        else flash(LS_TEXT(t_scr_mesh_this_build_has_no, "this build has no map screen"));
        return;
    }
    case 3:
        s_inspect_page = true; s_inspect_scroll = 0; s_inspect_notice = LS_INSPECT_IDLE;
        return;
    default: return;
    }
}

static void apply_field(void);
static void field_value(int i, char *out, size_t n);

static void setup_edit_done(const char *text)
{
    if (s_edit_field < 0) return;
    snprintf(s_edit, sizeof(s_edit), "%s", text ? text : "");
    s_field = s_edit_field;
    s_edit_field = -1;
    apply_field();
}

static void setup_number_done(double value)
{
    char text[32];
    snprintf(text, sizeof(text), "%.*f", s_edit_field == F_FREQ || s_edit_field == F_BW || s_edit_field == F_LAT || s_edit_field == F_LON ? 6 : 0, value);
    setup_edit_done(text);
}

/* Open the overlay on a field, seeded with what the field says now.

   Titled with the field name, because the overlay covers the row it came
   from: the inline editor answered "what am I typing into" by being drawn on
   that row, and an overlay has to say it.  */
static void open_field_edit(int field)
{
    char title[32];
    if (field >= CHAN_FIELD_BASE) {
        ls_mesh_chan_t c[LS_MESH_MAX_CHANNELS];
        ls_mesh_channels(c, LS_MESH_MAX_CHANNELS);
        const int idx = field - CHAN_FIELD_BASE;
        /* a hashtag channel opens on its name, the easy thing to type */
        snprintf(s_edit, sizeof(s_edit), "%s", c[idx].name[0] == '#' ? c[idx].name : c[idx].psk[0] ? c[idx].psk : "#");
        snprintf(title, sizeof(title), "CH %d: #NAME OR KEY", idx);
    } else {
        field_value(field, s_edit, sizeof(s_edit));
        snprintf(title, sizeof(title), "%s", FIELDS[field].label);
        for (char *q = title; *q; q++)
            if (*q >= 0x61 && *q <= 0x7A) *q = (char)(*q - 32);
    }
    s_edit_field = field;
    if (field < CHAN_FIELD_BASE && field != F_NAME)
        ls_numpad_open(title, FIELDS[field].unit, strtod(s_edit, NULL), setup_number_done);
    else ls_keyboard_open(title, s_edit, EDIT_MAX - 1, setup_edit_done);
}

/* Apply whatever is in the edit buffer to the field being edited. */
static void apply_field(void)
{
    /* A channel slot first: its edit buffer is a base64 key, not a
       number, and falling through to the radio switch would misread it. */
    if (s_field >= CHAN_FIELD_BASE) {
        const int idx = s_field - CHAN_FIELD_BASE;
        char name[LS_MESH_CHAN_NAME];
        snprintf(name, sizeof(name), "chan%d", idx);
        if (!strcmp(s_edit, "#")) s_edit[0] = 0;          /* left as it opened: clear */
        const bool tag = s_edit[0] == '#';
        const esp_err_t e = ls_mesh_set_channel(idx, tag ? NULL : name, s_edit);
        option_flash(e != ESP_OK ? "type #name, or a base64 key of 16 or 32 bytes"
                     : tag ? "joined: anyone with this #name hears it"
                     : s_edit[0] ? "channel key saved" : "channel cleared");
        return;
    }

    ls_mesh_radio_t r;
    ls_mesh_get_radio(&r);
    char *end;
    switch (s_field) {
    case F_NAME:
        option_flash(ls_mesh_set_name(s_edit) == ESP_OK ? "name saved" : "bad name");
        return;
    case F_CR: {
        const long cr = strtol(s_edit, &end, 10);
        if (end == s_edit || *end || cr < 5 || cr > 8) { option_flash("coding rate 5-8"); return; }
        r.cr = (uint8_t)cr;
        break;
    }
    case F_AEVERY: {
        const long secs = strtol(s_edit, &end, 10);
        /* 0 is off. Below 30 s a node floods its own neighbours with
           adverts and eats the duty cycle it needs for messages. */
        if (end == s_edit || *end || secs < 0 || secs > 3600) { option_flash("0-3600 s, 0 = never"); return; }
        if (secs > 0 && secs < 30) { option_flash("30 s minimum, or 0"); return; }
        r.advert_secs = (uint16_t)secs;
        break;
    }
    case F_FREQ: {
        const double mhz = strtod(s_edit, &end);
        if (end == s_edit || *end || !isfinite(mhz) || mhz < 137.0 || mhz > 1020.0) { option_flash("137-1020 MHz"); return; }
        r.freq_hz = (uint32_t)(mhz * 1e6 + 0.5);
        break;
    }
    case F_SF: {
        const long sf = strtol(s_edit, &end, 10);
        if (end == s_edit || *end || sf < 5 || sf > 12) { option_flash("SF 5-12"); return; }
        r.sf = (uint8_t)sf;
        break;
    }
    case F_BW: {
        const double khz = strtod(s_edit, &end);
        if (end == s_edit || *end || !isfinite(khz) || khz < 7.0 || khz > 500.0) { option_flash("7.8-500 kHz"); return; }
        r.bw_hz = (uint32_t)(khz * 1000.0 + 0.5);
        break;
    }
    case F_LAT: case F_LON: {
        const double value = strtod(s_edit, &end);
        const double limit = s_field == F_LAT ? 90 : 180;
        if (end == s_edit || *end || !isfinite(value) || value < -limit || value > limit) {
            option_flash(LS_TEXT(t_scr_mesh_coordinate_outside_range, "coordinate outside range")); return;
        }
        if (s_field == F_LAT) r.lat_e6 = (int32_t)llround(value * 1e6);
        else r.lon_e6 = (int32_t)llround(value * 1e6);
        break;
    }
    case F_PWR: {
        const long p = strtol(s_edit, &end, 10);
        if (end == s_edit || *end || p < -9 || p > 22) { option_flash("-9..22 dBm"); return; }
        r.power_dbm = (int8_t)p;
        break;
    }
    default: return;
    }

    option_flash(ls_mesh_set_radio(&r) == ESP_OK ? "applied and saved" : "apply failed");
}

/* Slash commands, so the chat page needs no key that anything else
   wants. Typed into the same compose line as a message, which makes them
   discoverable - `/help` is one keystroke away from anyone already typing -
   and impossible to hit by accident. Returns true when the text was a
   command and has been dealt with. */
static bool slash(const char *text)
{
    if (text[0] != '/') return false;
    const char *cmd = text + 1;

    if (!strncasecmp(cmd, "help", 4)) {
        ls_picker_open("MESH HELP", NULL);
        ls_picker_add("/start", LS_TEXT(t_scr_mesh_start_listening_disarmed, "Start listening, disarmed"));
        ls_picker_add("/stop", LS_TEXT(t_scr_mesh_stop_and_cancel_queued, "Stop and cancel queued sends"));
        ls_picker_add("/arm /disarm", LS_TEXT(t_scr_mesh_enable_or_disable_transmit, "Enable or disable transmit"));
        ls_picker_add("/advert", LS_TEXT(t_scr_mesh_queue_our_node_announcement, "Queue our node announcement"));
        ls_picker_add("/name X", LS_TEXT(t_scr_mesh_save_this_node_s, "Save this node's name"));
        ls_picker_add("/to X", LS_TEXT(t_scr_mesh_reply_to_node_id, "Reply to node id or name"));
        ls_picker_add("/pub", LS_TEXT(t_scr_mesh_return_to_the_channel, "Return to the channel"));
        ls_picker_add("/mc /mt", "Reply to this person on MeshCore or Meshtastic");
        ls_picker_add("TAB", "Next conversation in INBOX");
        ls_picker_add("/options", LS_TEXT(t_scr_mesh_node_radio_and_boot, "Node, radio and boot settings"));
        ls_picker_add("/radio", "Open radio settings");
        return true;
    }

    if (!strcasecmp(cmd, "radio")) { mesh_radio_open(); return true; }
    if (!strcasecmp(cmd, "mc") || !strcasecmp(cmd, "mt")) {
        if (s_tsel > 0 && s_tsel < s_nthr && s_thr[s_tsel].link_net) {
            s_pick = tolower((unsigned char)cmd[1]) == 't' ? LS_NODE_NET_MESHTASTIC : LS_NODE_NET_MESHCORE;
            flash(s_pick == LS_NODE_NET_MESHCORE ? "replies go on MeshCore" : "replies go on Meshtastic");
        } else {
            flash("open a person in INBOX first");
        }
        return true;
    }
    if (!strncasecmp(cmd, "pub", 3)) {
        conv_leave();
        flash("back on the channel");
        return true;
    }
    if (!strncasecmp(cmd, "to ", 3)) {
        const char *want = cmd + 3;
        while (*want == ' ') want++;
        if (!*want) { flash(LS_TEXT(t_scr_mesh_to_node_id_or, "/to <node id or name>")); return true; }

        const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
        int found = -1, hits = 0;
        for (int i = 0; i < n; i++) {
            if (!strcasecmp(s_peer_buf[i].id, want)) { found = i; hits = 1; break; }
            const size_t w = strlen(want);
            if (!strncasecmp(s_peer_buf[i].name, want, w) ||
                !strncasecmp(s_peer_buf[i].id, want, w)) {
                found = i;
                hits++;
            }
        }
        if (hits == 0) { flash(LS_TEXT(t_scr_mesh_no_node_here_by, "no node here by that name")); return true; }
        if (hits > 1)  { flash(LS_TEXT(t_scr_mesh_more_than_one_node, "more than one node matches - use the id")); return true; }
        chat_lock_to(s_peer_buf[found].id, s_peer_buf[found].name);
        flash(LS_TEXT(t_scr_mesh_chat_locked_pub_or, "chat locked - /pub or tap the name to leave"));
        return true;
    }
    if (!strncasecmp(cmd, "options", 7)) { ls_opt_open(&CTX_MESH); return true; }
    if (!strncasecmp(cmd, "start", 5))  { act_start_on();  return true; }
    if (!strncasecmp(cmd, "stop", 4))   { act_stop();      return true; }
    if (!strncasecmp(cmd, "arm", 3))    { act_set_tx(true);  return true; }
    if (!strncasecmp(cmd, "disarm", 6)) { act_set_tx(false); return true; }
    if (!strncasecmp(cmd, "advert", 6)) {
        const esp_err_t e = ls_mesh_advertise();
        flash(e == ESP_ERR_NOT_ALLOWED ? "arm first: /arm"
                                       : (e == ESP_OK ? "advert queued" : "advert failed"));
        return true;
    }
    if (!strncasecmp(cmd, "name", 4)) {
        const char *arg = cmd + 4;
        while (*arg == ' ') arg++;
        if (!*arg) { flash("usage: /name <name>"); return true; }
        flash(ls_mesh_set_name(arg) == ESP_OK ? "name saved" : "bad name");
        return true;
    }
    flash(LS_TEXT(t_scr_mesh_unknown_command_help, "unknown command - /help"));
    return true;
}

static bool key(ls_tk_t k, char ch)
{
    /* NO FUNCTION KEY IS CONSUMED HERE, on purpose. F1..F8 are the
       global app switches and the router gives this screen first refusal, so
       taking one would silently disable switching apps while standing on
       this screen. Pages move on LEFT/RIGHT, which the router does not
       bind. */
    /* MIC arms and disarms the transmitter, on every page. */

    if (k == LS_TK_MIC) {
        act_set_tx(!ls_mesh_tx_enabled());
        return true;
    }
#if LS_TUI_HAS_COMPACT
    if (k != LS_TK_MIC_HOLD) {
        if (desk_layout()) return ls_mesh_desk_key(k, ch);
        if (ls_tui_compact() && ls_mesh_desk_classic_key(k, ch)) return true;
    }
    /* The wheel is the desk layout's; here it is the arrows it always was. */
    if (k == LS_TK_WHEEL_UP) k = LS_TK_UP;
    if (k == LS_TK_WHEEL_DOWN) k = LS_TK_DOWN;
#endif
    /* Hold arms it for good: auto transmit, which survives a reboot.
       The two live on one key because they are the same intention at two
       time scales - "transmit now" and "transmit from now on" - and because
       the second is the one you want to be slightly harder to do by
       accident. The confirmation line says which happened, in as many words,
       because the difference matters. */
    if (k == LS_TK_MIC_HOLD) {
        const bool on = !ls_mesh_auto_tx();
        ls_mesh_set_auto(ls_mesh_auto_listen(), on);
        flash(on ? "AUTO TRANSMIT ON - armed from every boot"
                 : "auto transmit off - boots disarmed");
        return true;
    }

    if (s_detail && s_inspect_page) {
        if (k == LS_TK_ESC) { s_inspect_page = false; return true; }
        if (k == LS_TK_UP) { if (s_inspect_scroll > 0) s_inspect_scroll--; return true; }
        if (k == LS_TK_DOWN) { if (s_inspect_scroll < LS_INSPECT_HOPS + 2 * LS_INSPECT_FIELDS) s_inspect_scroll++; return true; }
        if (k == LS_TK_CHAR) {
            const char *keys = "ptslob";
            const char *hit = strchr(keys, (char)tolower((unsigned char)ch));
            if (hit) { inspect_action((int)(hit - keys)); return true; }
        }
        if (k == LS_TK_LEFT || k == LS_TK_RIGHT) return true;
    }
    if (k == LS_TK_LEFT) {
        s_page = (mesh_page_t)((s_page + PAGE__COUNT - 1) % PAGE__COUNT);
        s_edit_field = -1;
        s_detail = false; s_inspect_page = false;
        return true;
    }
    if (k == LS_TK_RIGHT) {
        s_page = (mesh_page_t)((s_page + 1) % PAGE__COUNT);
        s_edit_field = -1;
        s_detail = false; s_inspect_page = false;
        return true;
    }

    /* O for OPTIONS where letters are not text: CHAT has the tab, and
       '/options' on its compose line. */
    if (k == LS_TK_CHAR && s_page != PAGE_CHAT && !(s_page == PAGE_NODES && s_detail) &&
        ls_opt_key(&CTX_MESH, ch)) return true;

    if (s_page == PAGE_NODES) {
        /* The node's own page. ESC leaves it, the four letters
           printed on its buttons do the four things, and UP/DOWN still move
           the list underneath in landscape - where the list is still on
           screen beside it - so you can walk the nodes without closing and
           reopening the page. */
        if (s_detail) {
            if (k == LS_TK_ESC) { s_detail = false; s_inspect_page = false; return true; }
            if (k == LS_TK_CHAR) {
                for (int i = 0; i < DETAIL_ACTS; i++)
                    if (ch == ACT_KEY[i] || ch == (char)(ACT_KEY[i] - 32)) {
                        detail_act(i);
                        return true;
                    }
            }
            if (k == LS_TK_UP || k == LS_TK_DOWN) {
                const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
                s_node_free = false;
                if (k == LS_TK_UP && s_sel > 0) s_sel--;
                if (k == LS_TK_DOWN && s_sel < n - 1) s_sel++;
                if (s_sel >= 0 && s_sel < n)
                    snprintf(s_detail_id, sizeof(s_detail_id), "%s",
                             s_peer_buf[s_sel].id);
                return true;
            }
            return true;      /* the page owns the rest while it is open */
        }
        switch (k) {
        case LS_TK_UP:   s_node_free = false; if (s_sel > 0) s_sel--; return true;
        case LS_TK_DOWN: s_node_free = false; s_sel++; return true;      /* clamped in draw */
        case LS_TK_ENTER: {
            const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
            if (s_sel < 0 || s_sel >= n) { flash("nothing heard yet"); return true; }
            snprintf(s_detail_id, sizeof(s_detail_id), "%s", s_peer_buf[s_sel].id);
            s_detail = true;
            return true;
        }
        default: break;
        }
        /* Letters are free on this page - nothing here is a text field. */
        if (k == LS_TK_CHAR) {
            switch (ch) {
            case 'r': case 'R': mesh_radio_open(); return true;
            case 's': case 'S': ls_mesh_running() ? act_stop() : act_start_on(); return true;
            case 't': case 'T': act_set_tx(!ls_mesh_tx_enabled()); return true;
            case 'a': case 'A': flash(ls_mesh_advertise() == ESP_OK ? "advert queued" : "advert refused"); return true;
            default: break;
            }
        }
        return false;
    }

    /* CHAT: the compose line has the keyboard. Letters are text. */
    switch (k) {
    case LS_TK_TAB:
        if (!thr_multi()) return false;
        thr_open((s_tsel + 1) % s_nthr);
        return true;
    case LS_TK_UP: if (s_feed_back < IN_MAX - 1) s_feed_back++; return true;
    case LS_TK_DOWN: if (s_feed_back > 0) s_feed_back--; return true;
    case LS_TK_ENTER:
        if (!s_compose_len) return true;
        if (slash(s_compose)) { s_compose_len = 0; s_compose[0] = 0; return true; }
        return act_send();
    case LS_TK_BACKSPACE:
        if (s_compose_len) s_compose[--s_compose_len] = 0;
        return true;
    case LS_TK_ESC:
        if (s_compose_len) { s_compose_len = 0; s_compose[0] = 0; return true; }
        /* Then the lock, so ESC walks out of the conversation the
           same way it walks out of everything else here: the draft first,
           then the destination, then the screen. */
        if (s_tsel) { thr_open(0); return true; }
        if (chat_locked() || s_conv_chan >= 0) {
            conv_leave(); flash("back on the channel"); return true;
        }
        return false;                     /* empty: let the router take it */
    case LS_TK_CHAR:
        if (ch >= 0x20 && ch < 0x7F && s_compose_len < COMPOSE_MAX - 1) {
            s_compose[s_compose_len++] = ch;
            s_compose[s_compose_len] = 0;
        }
        return true;
    default:
        return false;
    }
}

/* A square face. One tap opens a node: the left edge is the way back. */
static bool sq_deck(int i)
{
    switch (i) {
    case SQ_K_PAGE:
        s_page = s_page == PAGE_CHAT ? PAGE_NODES : PAGE_CHAT;
        s_detail = false; s_inspect_page = false;
        break;
    case SQ_K_RUN: if (sq_no_lora()) ls_app_open_id("radios"); else ls_mesh_running() ? act_stop() : act_start_on(); break;
    case SQ_K_ARM: act_set_tx(!ls_mesh_tx_enabled()); break;
    case SQ_K_ADVERT: flash(ls_mesh_advertise() == ESP_OK ? "advert queued" : "arm the transmitter first"); break;
    case SQ_K_RADIO: mesh_radio_open(); break;
    case SQ_K_OPT: ls_opt_open(&CTX_MESH); break;
    default: return false;
    }
    return true;
}

static bool touch_square(int col, int row)
{
    if (row >= LS_DECK_ROW) return sq_deck(ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK));
    if (s_detail) {
        for (int i = 0; i < DETAIL_ACTS && !s_inspect_page; i++)
            if (tui_rect_contains(s_act_rect[i], col, row)) { detail_act(i); return true; }
        return true;
    }
    if (tui_rect_contains(s_tx_rect, col, row)) {
        if (sq_no_lora()) ls_app_open_id("radios");
        else if (!ls_mesh_running()) act_start_on();
        else if (s_compose_len && (ls_mesh_tx_enabled() || dest_net() != LS_NODE_NET_MESHCORE)) (void)act_send();
        else act_set_tx(!ls_mesh_tx_enabled());
        return true;
    }
    if (tui_rect_contains(s_lock_chip, col, row) && chip_tap()) return true;
    if (tui_rect_contains(s_compose_rect, col, row)) { open_compose(); return true; }
    if (tui_rect_contains(s_node_rect, col, row) && !ls_slide_pick_tap_is_lift(&s_node_drag)) {
        const int i = s_node_top + (row - s_node_rect.y) / 3, n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
        if (i < n && row < s_node_rect.y + s_node_rect.h / 3 * 3) { s_sel = i; return key(LS_TK_ENTER, 0); }
    }
    return true;
}

/* Sideways: the next conversation from its row, the next node from a node's
   page, the other page from anywhere else. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy;
    if (!dx || ls_tui_compact()) return false;
    const int d = dx < 0 ? 1 : -1;
    if (s_page == PAGE_NODES && s_detail) {
        if (s_inspect_page) return false;
        const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS), i = detail_index(n);
        if (i < 0 || i + d < 0 || i + d >= n) return true;
        s_sel = i + d;
        snprintf(s_detail_id, sizeof(s_detail_id), "%s", s_peer_buf[s_sel].id);
        return true;
    }
    if (s_page == PAGE_CHAT && s_nthr && s_strip_rect.h > 0 && row <= s_strip_rect.y + 1 && col >= 0) {
        thr_open((s_tsel + d + s_nthr) % s_nthr);
        return true;
    }
    return key(d > 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0);
}

static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) return ls_mesh_desk_touch(col, row);
#endif
    for (int i = 0; i < PAGE__COUNT && ls_tui_is_square(); i++)
        if (tui_rect_contains(s_sq_tab[i], col, row)) {
            s_page = (mesh_page_t)i;
            s_detail = false; s_inspect_page = false;
            return true;
        }
    if (s_page == PAGE_CHAT && tui_rect_contains(s_thr_rect, col, row)) {
        if (ls_slide_pick_tap_is_lift(&s_thr_drag)) return true;
        const int i = s_thr_top + (row - s_thr_rect.y - 1) / 2;
        if (row > s_thr_rect.y && i < s_nthr) thr_open(i);
        return true;
    }
    if (s_page == PAGE_CHAT && tui_rect_contains(s_strip_rect, col, row) && s_nthr) {
        thr_open(col < s_strip_rect.x + s_strip_rect.w / 3 ? (s_tsel + s_nthr - 1) % s_nthr : (s_tsel + 1) % s_nthr);
        return true;
    }
    if (s_page == PAGE_CHAT && tui_rect_contains(s_feed_rect, col, row)) {
        if (ls_drag_scroll_tap_is_lift(&s_feed_drag)) return true;   /* the end of a drag */
        if (row < s_feed_rect.y + s_feed_rect.h / 2) { if (s_feed_back < IN_MAX - 1) s_feed_back++; }
        else if (s_feed_back > 0) s_feed_back--;
        return true;
    }
    if (s_detail && s_inspect_page) {
        int action = ls_btn_hit(col, row);
        if (action >= 0 && action < INSPECT_BTNS && tui_rect_contains(s_inspect_buttons, col, row)) {
            inspect_action(action); return true;
        }
        if (tui_rect_contains(s_inspect_buttons, col, row)) return true;
        if (tui_rect_contains(s_inspect_content, col, row)) {
            if (row < s_inspect_content.y + s_inspect_content.h / 2) {
                if (s_inspect_scroll > 0) s_inspect_scroll--;
            } else if (s_inspect_scroll < LS_INSPECT_HOPS + 2 * LS_INSPECT_FIELDS) s_inspect_scroll++;
            return true;
        }
    }
    if (ls_tui_is_square()) return touch_square(col, row);
    if (!mesh_wide()) {
        /* The page bar first: it is drawn over everything else and is the
           only way to reach NODES and OPTIONS without a keyboard. */
        if (row >= s_page_bar.y && row < s_page_bar.y + s_page_bar.h) {
            for (int i = 0; i < TAB_CELLS; i++) {
                const tui_rect t = page_tab_rect(s_page_bar, i);
                if (col >= t.x && col < t.x + t.w) {
                    if (i == PAGE__COUNT) { ls_opt_open(&CTX_MESH); return true; }
                    s_page = (mesh_page_t)i;
                    s_edit_field = -1;
                    s_detail = false; s_inspect_page = false;
                    return true;
                }
            }
            return true;     /* a miss on the strip is not the body's tap */
        }

        /* A node's page: the four action buttons, then anything
           else on the page closes nothing - ESC and the page bar are the
           ways out, so a stray tap cannot lose the page you opened. */
        if (s_detail) {
            for (int i = 0; i < DETAIL_ACTS; i++) {
                const tui_rect a = s_act_rect[i];
                if (a.h > 0 && row >= a.y && row < a.y + a.h &&
                    col >= a.x && col < a.x + a.w) {
                    detail_act(i);
                    return true;
                }
            }
        }

        /* A node in the list: the first tap picks it and a second
           tap on the same node opens it -
           one tap must never fire an action, because a tap
           that both moves the cursor and does something is a tap you cannot
           take back. */
        if (!s_detail && s_node_rect.h > 0 && row > s_node_rect.y &&
            row < s_node_rect.y + s_node_rect.h - 1 &&
            col >= s_node_rect.x && col < s_node_rect.x + s_node_rect.w) {
            if (ls_slide_pick_tap_is_lift(&s_node_drag)) return true;   /* the end of a drag, not a choice */
            const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
            const int i = node_at(s_node_rect, row);
            if (i >= 0 && i < n) {
                s_node_free = false;
                if (i == s_sel) return key(LS_TK_ENTER, 0);
                s_sel = i;
            }
            return true;
        }

        /* The destination chip first, because it sits inside the
           compose box and the box below takes everything else. */
        if (s_lock_chip.h > 0 && tui_rect_contains(s_lock_chip, col, row) && chip_tap()) return true;

        /* The compose target opens the keyboard. */
        if (s_compose_rect.h > 0 && row >= s_compose_rect.y &&
            row < s_compose_rect.y + s_compose_rect.h) {
            open_compose();
            return true;
        }

        /* The one button, and only when armed. */

        if (s_tx_rect.h > 0 && row >= s_tx_rect.y &&
            row < s_tx_rect.y + s_tx_rect.h) {
            if (!ls_mesh_running()) {
                flash(LS_KEYS(LS_TEXT(t_scr_mesh_not_running_start_it, "not running - start it in OPTIONS or type /start"), "not running - start it in OPTIONS"));
                return true;
            }
            act_set_tx(!ls_mesh_tx_enabled());
            return true;
        }
        /* Every other tap is claimed. The router would turn it into
           UP/ENTER/DOWN, and ENTER here sends the draft: a tap on the feed
           must never transmit, nor walk the node page to another node. */
        return true;
    }

    /* Landscape: the tab strip is the bottom row, and it is the one thing
       worth hit-testing here - the rest of the page is a display. */

    if (s_opt_tab.w > 0 && tui_rect_contains(s_opt_tab, col, row)) {
        ls_opt_open(&CTX_MESH);
        return true;
    }
    /* A tab answers on its own row only: the same columns hold node ids
       and the destination chip further up. */
    for (int i = 0; i < PAGE__COUNT; i++) {
        if (s_page_tab[i].w > 0 && tui_rect_contains(s_page_tab[i], col, row)) {
            s_page = (mesh_page_t)i; s_edit_field = -1; s_detail = false; s_inspect_page = false;
            return true;
        }
    }
    if (s_page == PAGE_CHAT && s_lock_chip.h > 0 && tui_rect_contains(s_lock_chip, col, row) && chip_tap()) return true;

    for (int i = 0; i < DETAIL_ACTS; i++) {
        const tui_rect a = s_act_rect[i];
        if (a.h > 0 && row >= a.y && row < a.y + a.h &&
            col >= a.x && col < a.x + a.w) {
            detail_act(i);
            return true;
        }
    }
    if (s_page == PAGE_NODES && ls_open_key_hit(col, row)) return key(LS_TK_ENTER, 0);
    if (s_page == PAGE_CHAT && s_compose_rect.h > 0 &&
        row >= s_compose_rect.y && row < s_compose_rect.y + s_compose_rect.h &&
        col >= s_compose_rect.x && col < s_compose_rect.x + s_compose_rect.w) {
        open_compose();
        return true;
    }
    if (s_page == PAGE_NODES && s_node_rect.h > 0 &&
        row > s_node_rect.y && row < s_node_rect.y + s_node_rect.h - 1 &&
        col >= s_node_rect.x && col < s_node_rect.x + s_node_rect.w) {
        if (ls_slide_pick_tap_is_lift(&s_node_drag)) return true;   /* the end of a drag, not a choice */
        const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
        const int i = node_at(s_node_rect, row);
        if (i >= 0 && i < n) {
            s_node_free = false;
            if (i == s_sel && !s_detail) {
                snprintf(s_detail_id, sizeof(s_detail_id), "%s", s_peer_buf[i].id);
                s_detail = true;
            } else {
                s_sel = i;
                if (s_detail)
                    snprintf(s_detail_id, sizeof(s_detail_id), "%s",
                             s_peer_buf[i].id);
            }
        }
        return true;
    }
    return true;        /* claimed, as in portrait: a stray tap never sends */
}

#if LS_TUI_HAS_COMPACT
/* For the desk layout (scr_mesh_desk.h). */
bool ls_scr_mesh_slash(const char *text) { return slash(text); }
const char *ls_scr_mesh_said(void) { return s_flash_ttl > 0 && s_flash[0] ? s_flash : NULL; }
void ls_scr_mesh_say(const char *text) { flash(text); }
void ls_scr_mesh_options(void) { ls_opt_open(&CTX_MESH); }
void ls_scr_mesh_radio(void) { mesh_radio_open(); }
void ls_scr_mesh_start(bool on) { if (on) act_start_on(); else act_stop(); }
void ls_scr_mesh_arm(bool on) { act_set_tx(on); }

void ls_scr_mesh_node_act(const char *id, int which)
{
    const int n = ls_mesh_peers(s_peer_buf, LS_MESH_MAX_PEERS);
    int at = -1;
    for (int i = 0; i < n && at < 0; i++)
        if (!strcasecmp(s_peer_buf[i].id, id)) at = i;
    if (at < 0) { flash(LS_TEXT(t_scr_mesh_that_node_is_no, "that node is no longer in the list")); return; }
    snprintf(s_detail_id, sizeof(s_detail_id), "%s", s_peer_buf[at].id);
    if (which >= 3) {
        /* The handheld's page, in the window, until Esc. */
        s_page = PAGE_NODES;
        s_sel = at;
        s_node_free = false;
        s_detail = true;
        s_inspect_page = false;
    }
    if (which >= 0 && which < DETAIL_ACTS) detail_act(which);
    if (which == 0) s_page = PAGE_CHAT;
}

void ls_scr_mesh_dest_set(const char *id, const char *name, int chan)
{
    if (id && *id) { chat_lock_to(id, name); return; }
    chat_unlock();
    s_conv_chan = chan;
}

void ls_scr_mesh_dest_get(char id[17], int *chan)
{
    snprintf(id, 17, "%s", s_lock_id);
    *chan = conv_chan();
}
#endif

const ls_tui_screen_t ls_scr_mesh = {
    .name = "MESH",
    .hint = "MIC arms  LEFT/RIGHT page  CHAT: ENTER send  NODES: ENTER open",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
#if LS_TUI_HAS_COMPACT
    .wheel = true,
#endif
};
