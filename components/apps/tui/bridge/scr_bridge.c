/* BRIDGE: MESH's relay between a Meshtastic and a MeshCore channel, as a
   page. Both ends with their channels and the pairs between them, the air
   time each side has used of its hour, and every line that came up to the
   bridge with what became of it. The rules are ls_bridge.c's. */
#include "ls_bridge.h"
#include "ls_bridge_run.h"

#include <stdio.h>
#include <string.h>

#include "../ls_app.h"
#include "../ls_calls.h"
#include "../ls_hills.h"
#include "../ls_inbox.h"
#include "../ls_options.h"
#include "../ls_slide.h"
#include "../ls_tui_screen.h"
#include "../ls_tui_ui.h"
#include "../ls_xlate.h"
#include "esp_attr.h"
#include "ls_mesh.h"
#include "ls_nodes.h"

#define HUE(c) ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define INK(c) HUE((c) | TUI_BRIGHT)

EXT_RAM_BSS_ATTR static ls_bridge_view_t V;
EXT_RAM_BSS_ATTR static ls_mesh_chan_t s_mc_chan[LS_MESH_MAX_CHANNELS];
EXT_RAM_BSS_ATTR static ls_inbox_thread_t s_thread[LS_INBOX_THREADS];
EXT_RAM_BSS_ATTR static char s_mt_name[8][16];
static int s_threads_for = -1;
static uint8_t s_mt, s_mc;
static int s_top, s_rows, s_focus = -1;
static char s_note[72];
static uint32_t s_note_ms;

static void say(const char *t) { snprintf(s_note, sizeof(s_note), "%s", t); s_note_ms = ls_inbox_ms(); }

static int right(tui_surface *sf, tui_rect r, int y, const char *s, uint8_t at)
{
    const int x = r.x + r.w - (int)strlen(s);
    tui_put_str(sf, r, x, y, s, at);
    return x;
}

static bool paired(int mt, int mc)
{
    for (int i = 0; i < V.st.npair; i++) if (V.st.mt_chan[i] == mt && V.st.mc_chan[i] == mc) return true;
    return false;
}

/* The channel names people see: MeshCore's own list, Meshtastic's from what was heard. */
static void names(void)
{
    if (s_threads_for == (int)ls_inbox_seq()) return;
    s_threads_for = (int)ls_inbox_seq();
    memset(s_mc_chan, 0, sizeof(s_mc_chan));
    ls_mesh_channels(s_mc_chan, LS_MESH_MAX_CHANNELS);
    const int n = ls_inbox_threads(s_thread, LS_INBOX_THREADS);
    for (int i = 0; i < n; i++)
        if (s_thread[i].kind == LS_INBOX_T_CHAN && s_thread[i].net == LS_NODE_NET_MESHTASTIC && s_thread[i].chan < 8)
            snprintf(s_mt_name[s_thread[i].chan], sizeof(s_mt_name[0]), "%.15s", s_thread[i].name);
}

/* One end: is it up, may it send, its channels as rows. */
static void end_box(tui_surface *sf, tui_rect r, int net, int *row_of)
{
    const bool up = V.live[net], tx = V.tx[net];
    char t[48];
    ls_panel_box(sf, r, net == LSB_MC ? "MESHCORE" : "MESHTASTIC", up ? net == LSB_MC ? TUI_GREEN : TUI_CYAN : LS_FAINT_FG);
    const tui_rect c = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    snprintf(t, sizeof(t), "%u.%03u", (unsigned)(V.freq_hz[net] / 1000000u), (unsigned)(V.freq_hz[net] / 1000u % 1000u));
    tui_put_str(sf, c, c.x, c.y, up ? t : "NOT RUNNING", up ? INK(TUI_WHITE) : INK(TUI_YELLOW));
    if (up) right(sf, c, c.y, tx ? "TX ON" : "TX OFF", tx ? INK(TUI_GREEN) : INK(TUI_YELLOW));
    const int most = net == LSB_MC ? LS_MESH_MAX_CHANNELS : 8, room = c.h - 1;
    const int pick = net == LSB_MC ? s_mc : s_mt;
    int first = pick >= room ? pick - room + 1 : 0;
    for (int i = 0; i < most; i++) row_of[i] = -1;
    for (int k = 0; k < room && first + k < most; k++) {
        const int ch = first + k;
        const char *name = net == LSB_MC ? s_mc_chan[ch].name : s_mt_name[ch];
        bool used = false;
        for (int i = 0; i < V.st.npair; i++) used |= (net == LSB_MC ? V.st.mc_chan[i] : V.st.mt_chan[i]) == ch;
        snprintf(t, sizeof(t), "%d %.12s", ch, name[0] ? name : "");
        const uint8_t hue = net == LSB_MC ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN | TUI_BRIGHT;
        if (ch == pick) ls_fill_dither(sf, tui_rect_make(c.x, c.y + 1 + k, c.w, 1), LS_DITHER_MEDIUM, hue);
        tui_put_str(sf, c, c.x + (net == LSB_MC ? 1 : 0), c.y + 1 + k, t, used ? HUE(hue) : ch == pick ? INK(TUI_WHITE) : LS_ATTR_DIM);
        row_of[ch] = c.y + 1 + k;
    }
}

/* The span between them: a rope for each pair, lit by the last line that
   crossed, its arrow the way it went. */
static void span(tui_surface *sf, tui_rect r, const int *mt_row, const int *mc_row, uint32_t now)
{
    char t[40];
    const char *state = V.st.armed ? "ARMED" : "OFF";
    tui_put_str(sf, r, r.x + (r.w - (int)strlen(state)) / 2, r.y, state, V.st.armed ? ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)) : INK(TUI_YELLOW));
    const ls_bridge_line_t *last = NULL;
    for (int i = 0; i < V.lines && !last; i++) if (V.line[i].verdict == LSB_RELAY) last = &V.line[i];
    for (int i = 0; i < V.st.npair; i++) {
        const int a = mt_row[V.st.mt_chan[i] & 7], b = mc_row[V.st.mc_chan[i] & 3];
        if (a < 0 || b < 0) continue;
        const bool lit = last && now - last->at_ms < 4000 && (last->net == LSB_MT ? last->chan == V.st.mt_chan[i] : last->to_chan == V.st.mt_chan[i]);
        const uint8_t at = !V.st.armed ? LS_ATTR_DIM : lit ? INK(TUI_YELLOW) : INK(TUI_GREEN);
        const int mid = r.x + r.w / 2;
        const char dash = V.st.armed ? '=' : '-';
        for (int x = r.x; x < r.x + r.w; x++) tui_put_char(sf, r, x, x < mid ? a : b, dash, at);
        if (a != b) {
            for (int y = a < b ? a : b; y <= (a < b ? b : a); y++) tui_put_char(sf, r, mid, y, '|', at);
            tui_put_char(sf, r, mid, a, '+', at); tui_put_char(sf, r, mid, b, '+', at);
        }
        if (lit) {
            const bool to_mc = last->net == LSB_MT;
            tui_put_char(sf, r, to_mc ? r.x + r.w - 1 : r.x, to_mc ? b : a, to_mc ? '>' : '<', INK(TUI_WHITE));
        }
    }
    if (!V.st.npair) tui_put_str(sf, r, r.x + (r.w - 8) / 2, r.y + r.h / 2, "no pairs", LS_ATTR_DIM);
    if (r.h >= 5) {
        snprintf(t, sizeof(t), "%u >", (unsigned)V.st.relayed[LSB_MT]);
        right(sf, r, r.y + r.h - 1, t, INK(TUI_CYAN));
        snprintf(t, sizeof(t), "< %u", (unsigned)V.st.relayed[LSB_MC]);
        tui_put_str(sf, r, r.x, r.y + r.h - 1, t, INK(TUI_GREEN));
    }
}

/* The hour of one direction: air time by the minute, and what is left. */
static void hour(tui_surface *sf, tui_rect r, int to)
{
    const int from = !to;
    const uint8_t hue = to == LSB_MC ? TUI_GREEN : TUI_CYAN;
    char t[72];
    ls_panel_box(sf, r, to == LSB_MC ? "INTO MESHCORE / AN HOUR" : "INTO MESHTASTIC / AN HOUR", hue);
    const tui_rect c = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    const uint32_t *v = V.verdict[from];
    snprintf(t, sizeof(t), "%u sent", (unsigned)V.st.relayed[from]);
    tui_put_str(sf, c, c.x, c.y, t, INK(hue));
    snprintf(t, sizeof(t), c.w < 44 ? "%u held  %u seen" : "%u held back  %u seen before", (unsigned)V.st.limited[from], (unsigned)(v[LSB_DROP_SEEN] + v[LSB_DROP_TAG]));
    right(sf, c, c.y, t, V.st.limited[from] ? INK(TUI_YELLOW) : LS_ATTR_DIM);
    if (c.h < 2) return;
    const float part = V.budget_ms[to] ? (float)V.used_ms[to] / (float)V.budget_ms[to] : 0;
    snprintf(t, sizeof(t), "%u.%us of %us", (unsigned)(V.used_ms[to] / 1000u), (unsigned)(V.used_ms[to] % 1000u / 100u), (unsigned)(V.budget_ms[to] / 1000u));
    const int x = right(sf, c, c.y + 1, t, INK(TUI_WHITE));
    ls_meter_ascii(sf, c, c.x, c.y + 1, x - c.x - 1, part > 1 ? 1 : part, (part > 0.8f ? TUI_RED : part > 0.5f ? TUI_YELLOW : TUI_GREEN) | TUI_BRIGHT);
    if (c.h < 4) return;
    static float m[60];
    float top = 200;
    for (int i = 0; i < 60; i++) { m[i] = V.minute_ms[to][i]; if (m[i] > top) top = m[i]; }
    const tui_rect g = tui_rect_make(c.x, c.y + 2, c.w, c.h - 3);
    ls_hills(sf, g, m, NULL, 60, 0, top, INK(hue));
    tui_put_str(sf, c, c.x, c.y + c.h - 1, c.w < 34 ? "1 h" : "an hour ago", LS_ATTR_DIM);
    snprintf(t, sizeof(t), "%u of %u ready", V.tokens[to], V.burst);
    tui_put_str(sf, c, c.x + (c.w - (int)strlen(t)) / 2, c.y + c.h - 1, t, V.tokens[to] ? LS_ATTR_DIM : INK(TUI_YELLOW));
    right(sf, c, c.y + c.h - 1, "now", LS_ATTR_DIM);
}

static void log_box(tui_surface *sf, tui_rect r, uint32_t now)
{
    static const char *const WHAT[8] = { "SENT ON", "NOT SENT", "NO PAIR", "HAS A TAG", "SEEN BEFORE", "TOO FAST", "HOUR USED UP", "?" };
    const int each = r.w >= 70 ? 1 : 2;
    s_rows = (r.h - 2) / each;
    if (s_rows < 1) return;
    if (s_top > V.lines - s_rows) s_top = V.lines - s_rows;
    if (s_top < 0) s_top = 0;
    char t[128];
    snprintf(t, sizeof(t), "LINES / %d", V.lines);
    ls_panel_box(sf, r, t, TUI_YELLOW);
    if (!V.lines) {
        const char *why = !V.st.npair ? "Pair two channels, then ARM" : !V.st.armed ? "Off: nothing crosses" : "Waiting for a line on a paired channel";
        if (V.st.why && !V.st.armed) why = V.st.why;
        ls_dither_label(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2), (r.h - 2) / 2, why, INK(TUI_WHITE));
        return;
    }
    for (int k = 0; k < s_rows && s_top + k < V.lines; k++) {
        const ls_bridge_line_t *l = &V.line[s_top + k];
        const tui_rect c = tui_rect_make(r.x + 1, r.y + 1 + k * each, r.w - 2, each);
        const uint32_t s = (now - l->at_ms) / 1000u;
        if (s < 100) snprintf(t, sizeof(t), "%2us", (unsigned)s);
        else snprintf(t, sizeof(t), "%2um", (unsigned)(s / 60u > 999 ? 999 : s / 60u));
        tui_put_str(sf, c, c.x, c.y, t, LS_ATTR_DIM);
        const bool from_mt = l->net == LSB_MT;
        snprintf(t, sizeof(t), from_mt ? "MT%u > MC%u" : "MC%u > MT%u", l->chan, l->to_chan);
        tui_put_str(sf, c, c.x + 5, c.y, t, INK(from_mt ? TUI_CYAN : TUI_GREEN));
        const uint8_t hue = l->verdict == LSB_RELAY ? INK(TUI_GREEN) : l->verdict >= LSB_LIMIT_RATE ? INK(TUI_YELLOW) : l->verdict == LSB_OFF ? INK(TUI_RED) : LS_ATTR_DIM;
        if (l->verdict == LSB_RELAY) snprintf(t, sizeof(t), "%u ms", (unsigned)l->airtime_ms);
        else snprintf(t, sizeof(t), "%s", WHAT[l->verdict & 7]);
        const int end = right(sf, c, c.y, t, hue);
        char text[96];
        lap_xlate_screen(l->text, 0, text, sizeof(text));
        if (!text[0]) snprintf(text, sizeof(text), "%.71s", l->text);
        char name[20];
        snprintf(name, sizeof(name), "%.15s", l->name);
        tui_put_str(sf, tui_rect_make(c.x, c.y, end - c.x - 1, 1), c.x + 16, c.y, name, INK(TUI_WHITE));
        if (each == 2) tui_put_str(sf, c, c.x + 5, c.y + 1, text, l->verdict == LSB_RELAY ? HUE(TUI_WHITE) : LS_ATTR_DIM);
        else tui_put_str(sf, tui_rect_make(c.x, c.y, end - c.x - 1, 1), c.x + 33, c.y, text, l->verdict == LSB_RELAY ? HUE(TUI_WHITE) : LS_ATTR_DIM);
    }
}

static int keys(ls_btn_t *b, char *mt, char *mc, size_t n)
{
    const bool on = paired(s_mt, s_mc);
    snprintf(mt, n, "CH %u", s_mt);
    snprintf(mc, n, "CH %u", s_mc);
    int k = 0;
    b[k++] = (ls_btn_t){.label = V.st.armed ? "STOP" : "ARM", .value = V.st.armed ? "RELAYING" : "OFF", .key = 'a', .on = V.st.armed, .dim = !V.st.armed && !V.st.npair};
    b[k++] = (ls_btn_t){.label = "MESHTASTIC", .value = mt, .key = 't'};
    b[k++] = (ls_btn_t){.label = "MESHCORE", .value = mc, .key = 'c'};
    b[k++] = (ls_btn_t){.label = on ? "UNPAIR" : "PAIR", .value = on ? "THESE TWO" : NULL, .key = 'p', .on = on};
    return k;
}

static void draw(tui_surface *sf, tui_rect area)
{
    const uint32_t now = ls_inbox_ms();
    ls_bridge_view(&V);
    names();
    const bool square = ls_tui_is_square(), wide = ls_tui_is_wide() && !square;
    char mt[8], mc[8];
    ls_btn_t b[4];
    const int n = keys(b, mt, mc, sizeof(mt));
    int bar_h = ls_btn_bar_height(wide ? 3 : square ? 2 : 5);
    if (bar_h > area.h) bar_h = area.h;
    tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    tui_rect a = tui_rect_make(area.x, area.y, area.w, area.h - bar_h);
    if (ls_tui_compact() && area.h >= 8) {
        bar = tui_rect_make(area.x, area.y, area.w, 1);
        a = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    }
    ls_btn_bar_raised(sf, bar, b, n, s_focus);
    if (a.w < 40 || a.h < 10) return;
    /* Why it stands still, before anything else. */
    const char *why = s_note[0] && now - s_note_ms < 6000 ? s_note : V.st.armed ? NULL :
        V.st.why ? V.st.why : !V.live[LSB_MT] ? "MESHTASTIC is not running: open it to start its radio" :
        !V.live[LSB_MC] ? "MeshCore is not running: START it in MESH" : !V.tx[LSB_MT] ? "MESHTASTIC has transmit off" :
        !V.tx[LSB_MC] ? "MeshCore has transmit off" : NULL;
    if (why) { tui_put_str(sf, a, a.x + 1, a.y, why, INK(TUI_YELLOW)); a.y++; a.h--; }
    tui_rect top = a, rest = a;
    if (wide) { top.w = a.w / 2; top.h = a.h >= 16 ? 10 : a.h; rest.x += top.w; rest.w -= top.w; }
    else { top.h = a.h >= 36 ? 11 : a.h >= 22 ? 7 : 6; rest.y += top.h; rest.h -= top.h; }
    const int ew = top.w >= 56 ? 22 : 18;
    int mt_row[8], mc_row[8];
    end_box(sf, tui_rect_make(top.x, top.y, ew, top.h), LSB_MT, mt_row);
    end_box(sf, tui_rect_make(top.x + top.w - ew, top.y, ew, top.h), LSB_MC, mc_row);
    span(sf, tui_rect_make(top.x + ew, top.y + 1, top.w - 2 * ew, top.h - 2), mt_row, mc_row, now);
    if (wide) {
        const int left = a.h - top.h;
        if (left >= 4) {
            hour(sf, tui_rect_make(top.x, top.y + top.h, top.w / 2, left), LSB_MC);
            hour(sf, tui_rect_make(top.x + top.w / 2, top.y + top.h, top.w - top.w / 2, left), LSB_MT);
        }
    } else {
        const int h = rest.h >= 28 ? 7 : 4;
        hour(sf, tui_rect_make(rest.x, rest.y, rest.w, h), LSB_MC);
        hour(sf, tui_rect_make(rest.x, rest.y + h, rest.w, h), LSB_MT);
        rest.y += 2 * h; rest.h -= 2 * h;
    }
    if (rest.h >= 4) log_box(sf, rest, now);
}

static void act(char ch)
{
    switch (ch) {
    case 'a': {
        const char *no = ls_bridge_arm(!V.st.armed);
        if (no) say(no);
        break;
    }
    case 't': s_mt = (s_mt + 1) % 8; break;
    case 'c': s_mc = (s_mc + 1) % LS_MESH_MAX_CHANNELS; break;
    case 'p':
        if (!ls_bridge_pair(s_mt, s_mc, !paired(s_mt, s_mc))) say("A channel crosses once: unpair its other pair first");
        break;
    }
}

static bool key(ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && ch) {
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        if (strchr("atcp", ch)) { act(ch); return true; }
        return false;
    }
    if (k == LS_TK_UP || k == LS_TK_WHEEL_UP) { s_top--; return true; }
    if (k == LS_TK_DOWN || k == LS_TK_WHEEL_DOWN) { s_top++; return true; }
    if (k == LS_TK_PGUP) { s_top -= s_rows; return true; }
    if (k == LS_TK_PGDN) { s_top += s_rows; return true; }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { s_focus = s_focus < 0 ? 0 : (s_focus + (k == LS_TK_LEFT ? 3 : 1)) % 4; return true; }
    if (k == LS_TK_ENTER && s_focus >= 0) { act("atcp"[s_focus]); return true; }
    return false;
}

static bool touch(int x, int y)
{
    const int b = ls_btn_hit(x, y);
    if (b >= 0 && b < 4) act("atcp"[b]);
    return true;
}

static void enter(void) { s_threads_for = -1; s_focus = -1; s_top = 0; s_note[0] = 0; }
static void leave(void) {}

const ls_tui_screen_t ls_scr_bridge = {
    .name = "BRIDGE", .hint = "A arm  T Meshtastic channel  C MeshCore channel  P pair",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch,
};
