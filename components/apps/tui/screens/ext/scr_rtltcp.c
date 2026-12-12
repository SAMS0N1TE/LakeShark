#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_keyboard.h"
#include "../../ls_motion.h"
#include "../../rtltcp/rtltcp_server.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int focus = -1, slot;
static char feedback[80], port_text[8];
static bool portrait;

static uint8_t ink(uint8_t hue, bool bright)
{
    return ls_ink_hue(TUI_ATTR(hue | (bright ? TUI_BRIGHT : 0), TUI_BLACK));
}

static void rate_text(char *out, size_t n, uint32_t hz)
{
    if (!hz) snprintf(out, n, "--");
    else if (hz >= 1000000u) snprintf(out, n, "%u.%03u MS/s", (unsigned)(hz / 1000000u), (unsigned)(hz / 1000u % 1000u));
    else snprintf(out, n, "%u.%u kS/s", (unsigned)(hz / 1000u), (unsigned)(hz / 100u % 10u));
}

static void port_done(const char *value)
{
    const int p = atoi(value);
    if (p < 1 || p > 65535) { snprintf(feedback, sizeof(feedback), "Port must be 1 to 65535"); return; }
    if (!rtltcp_set_port((uint16_t)p)) snprintf(feedback, sizeof(feedback), "Turn the server off to change the port");
    else snprintf(feedback, sizeof(feedback), "Port %d", p);
}

static void action(int i)
{
    rtltcp_status_t st;
    rtltcp_get_status(&st);
    feedback[0] = 0;
    if (i == 0) {
        if (st.on) rtltcp_stop();
        else if (!rtltcp_start(0, st.rtl, feedback, sizeof(feedback))) { if (!feedback[0]) snprintf(feedback, sizeof(feedback), "Could not start"); }
    }
    if (i == 1 && !rtltcp_set_source(!st.rtl)) snprintf(feedback, sizeof(feedback), "A client is connected; the source changes for the next one");
    if (i == 2) {
        if (st.on) snprintf(feedback, sizeof(feedback), "Turn the server off to change the port");
        else { snprintf(port_text, sizeof(port_text), "%u", st.port); ls_keyboard_open("PORT / 1 TO 65535", port_text, 5, port_done); }
    }
}

static void enter(void)
{
    focus = -1;
    slot = 0;
    feedback[0] = 0;
}

static void draw_link(tui_surface *sf, tui_rect box, int x, int y, const rtltcp_status_t *st)
{
    const int width = portrait ? 12 : 28;
    const uint32_t want = st->rate_hz ? st->rate_hz * 2u : 0;
    int fill = want ? (int)((uint64_t)st->bytes_per_s * (uint64_t)width / want) : 0;
    if (fill > width) fill = width;
    tui_put_char(sf, box, x, y, '[', LS_ATTR_DIM);
    for (int k = 0; k < width; k++)
        tui_put_char(sf, box, x + 1 + k, y, k < fill ? '=' : '.', k < fill ? ink(TUI_GREEN, true) : LS_ATTR_DIM);
    tui_put_char(sf, box, x + 1 + width, y, ']', LS_ATTR_DIM);
    char line[40];
    snprintf(line, sizeof(line), " %u.%02u MB/s", (unsigned)(st->bytes_per_s / 1000000u), (unsigned)(st->bytes_per_s / 10000u % 100u));
    tui_put_str(sf, box, x + width + 2, y, line, ink(TUI_WHITE, true));
}

static void draw_art(tui_surface *sf, tui_rect box, int x, int y, const rtltcp_status_t *st)
{
    const bool flow = st->client && st->bytes_per_s > 0;
    const uint8_t mast = ink(st->on ? TUI_CYAN : TUI_WHITE, st->on);
    tui_put_str(sf, box, x + 3, y, st->on ? ")))" : "   ", ink(TUI_YELLOW, true));
    tui_put_str(sf, box, x, y + 1, "  .-|-.", mast);
    tui_put_str(sf, box, x, y + 2, "    |", mast);
    tui_put_str(sf, box, x, y + 3, "   _|_", mast);
    tui_put_str(sf, box, x + 10, y + 1, flow ? "=====>" : "-----", flow ? ink(TUI_GREEN, true) : LS_ATTR_DIM);
    tui_put_str(sf, box, x + 18, y, ".--------.", ink(TUI_MAGENTA, st->client));
    tui_put_str(sf, box, x + 18, y + 1, st->client ? "| SDR++  |" : "| client |", ink(TUI_MAGENTA, st->client));
    tui_put_str(sf, box, x + 18, y + 2, "| GQRX   |", ink(TUI_MAGENTA, st->client));
    tui_put_str(sf, box, x + 18, y + 3, "'--------'", ink(TUI_MAGENTA, st->client));
}

static void draw(tui_surface *sf, tui_rect a)
{
    rtltcp_status_t st;
    rtltcp_get_status(&st);
    portrait = a.w < 90;
    snprintf(port_text, sizeof(port_text), "%u", st.port);
    ls_btn_t buttons[] = {
        { st.on ? "STOP" : "START", st.on ? "SERVER ON" : "SERVER OFF", 's', st.on, false, false },
        { "SOURCE", st.rtl ? "RTL-SDR" : "LR2021", 'r', false, st.client, false },
        { "PORT", port_text, 'p', false, st.on, false },
    };
    const int h = ls_btn_raised_height(a, 3);
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, h), buttons, 3, focus);
    tui_rect box = tui_rect_make(a.x, a.y + h, a.w, a.h - h - 2);
    ls_panel_box(sf, box, "RTL_TCP NETWORK SDR", st.client ? TUI_GREEN : st.on ? TUI_CYAN : TUI_WHITE);
    const int x = box.x + 2;
    int y = box.y + 1;
    char line[112], rate[24];
    if (st.on && st.ip[0]) {
        snprintf(line, sizeof(line), "%s:%u", st.ip, st.port);
        tui_put_str(sf, box, x, y, portrait ? "Connect to" : "Point SDR++ or GQRX at", LS_ATTR_DIM);
        tui_put_str(sf, box, x + (portrait ? 11 : 23), y, line, ink(TUI_CYAN, true));
    } else if (st.on) tui_put_str(sf, box, x, y, "No network address", ink(TUI_YELLOW, true));
    else tui_put_str(sf, box, x, y, portrait ? "Off. START opens the port" : "Off. START opens this port to the network", LS_ATTR_DIM);
    y += 2;
    if (st.client) {
        snprintf(line, sizeof(line), "%c CLIENT %s  %" PRIu64 " s", ls_motion_pip(st.bytes_per_s > 0), st.peer, st.seconds);
        tui_put_str(sf, box, x, y, line, ink(TUI_GREEN, true));
    } else if (st.on) tui_put_str(sf, box, x, y, st.listening ? "LISTENING, no client yet" : "Waiting for the network", ink(TUI_YELLOW, true));
    else tui_put_str(sf, box, x, y, "OFF, nothing is listening", LS_ATTR_DIM);
    y += 2;
    snprintf(line, sizeof(line), st.rtl ? "Source  RTL-SDR on USB, 24 to 1766 MHz%s" : "Source  LR2021, 125 kS/s IQ, 104 MHz to 2.74 GHz%s",
             st.rtl && !st.rtl_present ? "  NOT PLUGGED IN" : "");
    tui_put_str(sf, box, x, y, line, st.rtl && !st.rtl_present ? ink(TUI_RED, true) : ink(TUI_WHITE, true));
    y++;
    rate_text(rate, sizeof(rate), st.rate_hz);
    if (st.client) {
        snprintf(line, sizeof(line), "Tuned   %u.%03u MHz  rate %s  gain %s", (unsigned)(st.hz / 1000000u), (unsigned)(st.hz / 1000u % 1000u),
                 rate, st.rtl ? (st.gain_manual ? "manual" : "auto") : "chip");
        tui_put_str(sf, box, x, y, line, ink(TUI_WHITE, true));
        y += 2;
        draw_link(sf, box, x, y, &st);
        y += 2;
        snprintf(line, sizeof(line), portrait ? "Sent %" PRIu64 " KB" : "Sent %" PRIu64 " KB   commands %" PRIu32 "  refused %" PRIu32, st.sent_bytes / 1000u, st.commands, st.refused_commands);
        tui_put_str(sf, box, x, y, line, LS_ATTR_DIM);
        y++;
    } else y += 2;
    snprintf(line, sizeof(line), "Dropped %" PRIu64 " B   gaps %" PRIu32 "   extra clients turned away %" PRIu32, st.dropped_bytes, st.gaps, st.refused_clients);
    if (portrait) snprintf(line, sizeof(line), "Dropped %" PRIu64 " B  gaps %" PRIu32 "  turned away %" PRIu32, st.dropped_bytes, st.gaps, st.refused_clients);
    tui_put_str(sf, box, x, y, line, st.dropped_bytes ? ink(TUI_RED, true) : ink(TUI_GREEN, false));
    y++;
    if (!st.client && st.last_peer[0]) {
        snprintf(line, sizeof(line), "Last client %s", st.last_peer);
        tui_put_str(sf, box, x, y, line, LS_ATTR_DIM);
    }
    if (!portrait && box.w >= 96 && box.h >= 12) draw_art(sf, box, box.x + box.w - 32, box.y + 2, &st);
    snprintf(line, sizeof(line), "%s", feedback[0] ? feedback : st.note[0] ? st.note : st.on ? "No password: anyone on the network can tune this radio. STOP when done." : "One client at a time. Stays off until you start it.");
    ls_safe_line(sf, a, a.y + a.h - 2, line, feedback[0] ? ink(TUI_YELLOW, true) : LS_ATTR_DIM);
    ls_safe_line(sf, a, a.y + a.h - 1, portrait ? "Tap a key above | Esc: back" : "S: start/stop | R: source | P: port | Tab: controls | Esc: back", LS_ATTR_DIM);
}

static bool key(ls_tk_t k, char c)
{
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (k == LS_TK_TAB) { ls_btn_navigate(k, &slot, &focus, false); return true; }
    if (k == LS_TK_ENTER) { if (focus >= 0 && ls_btn_enabled(0, focus)) action(focus); return true; }
    if (k != LS_TK_CHAR) return false;
    const char *p = c ? strchr("srp", c) : NULL;
    if (!p) return false;
    action((int)(p - "srp"));
    return true;
}

static bool touch(int x, int y)
{
    const int i = ls_btn_hit(x, y);
    if (i >= 0 && ls_btn_enabled(0, i)) action(i);
    return true;
}

const ls_tui_screen_t ls_scr_rtltcp = { .name = "RTL_TCP", .enter = enter, .draw = draw, .key = key, .touch = touch };
