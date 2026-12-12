#include "ls_nxdn_view.h"

#include <stdio.h>
#include <string.h>

#include "ls_motion.h"
#include "ls_radio_select.h"
#include "nxdn_app.h"
#include "nxdn_watch.h"

bool nxdn_view_draw(tui_surface *sf, tui_rect area, char *hint, size_t cap, bool voice, tui_rect *wf)
{
    nxdn_app_seen();
    nxdn_app_set_voice(voice);
    nxdn_watch_t w;
    memset(&w, 0, sizeof(w));
    nxdn_watch_get(&w);
    const nxdn_rx_t *r = &w.rx;
    const uint8_t cyan = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t yellow = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t green = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    char line[96];
    if (hint && cap) snprintf(hint, cap, "N DMR  V voice  1 P25  R radio");
    ls_btn_t buttons[] = {
        {.label = "P25", .key = '1'},
        {.label = "DMR", .key = 'n'},
        {.label = "VOICE", .value = voice ? "ON" : "OFF", .key = 'v', .on = voice},
        ls_rsel_button(LS_RSEL_P25),
    };
    int bar_h = ls_tui_is_wide() ? 3 : 10;
    if (bar_h > area.h) bar_h = area.h;
    tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    tui_rect body = tui_rect_make(area.x, area.y, area.w, area.h - bar_h);
    if (ls_tui_compact() && area.h >= 8) {
        bar = tui_rect_make(area.x, area.y, area.w, 1);
        body = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    }
    ls_btn_bar_raised_slot(sf, bar, buttons, (int)(sizeof(buttons) / sizeof(buttons[0])), -1, LS_BTN_SLOT_QUICK);
    ls_safe_line(sf, body, body.y, "NXDN / RECEIVE ONLY", cyan);
    if (!w.frames)
        snprintf(line, sizeof(line), "%s", w.symbols ? "Hunting NXDN48 and NXDN96" : "Start C4FM receiver");
    else
        snprintf(line, sizeof(line), "NXDN%u  %s  RAN %d%s", (unsigned)(w.rate / 100u), w.locked ? "LOCKED" : "LOST",
                 (int)r->ran, w.inverted ? "  INVERTED" : "");
    ls_safe_line(sf, body, body.y + 1, line, w.locked ? green : LS_ATTR_DIM);

    tui_rect pane = tui_rect_make(body.x, body.y + 3, body.w, 6);
    if (pane.y + pane.h <= body.y + body.h) {
        snprintf(line, sizeof(line), "CALL %c", ls_motion_pip(w.live));
        ls_panel_box(sf, pane, line, TUI_CYAN);
        if (!r->call.msg) {
            ls_safe_line(sf, pane, pane.y + 2, "No call yet", LS_ATTR_DIM);
        } else {
            snprintf(line, sizeof(line), "%s  %s", w.live ? "LIVE" : "ENDED",
                     r->call.cipher ? "ENCRYPTED / MUTED" : voice ? "CLEAR" : "CLEAR / VOICE OFF");
            ls_safe_line(sf, pane, pane.y + 1, line, r->call.cipher ? yellow : cyan);
            snprintf(line, sizeof(line), "%s %u", r->call.group ? "TG" : "UNIT", (unsigned)r->call.dst);
            ls_safe_line(sf, pane, pane.y + 2, line, cyan);
            snprintf(line, sizeof(line), "SRC %u", (unsigned)r->call.src);
            ls_safe_line(sf, pane, pane.y + 3, line, LS_ATTR_DIM);
            snprintf(line, sizeof(line), "%u.%us  %s", (unsigned)(w.call_ms / 1000u), (unsigned)(w.call_ms % 1000u / 100u),
                     nxdn_msg_name(r->call.msg));
            ls_safe_line(sf, pane, pane.y + 4, line, LS_ATTR_DIM);
        }
    }
    pane = tui_rect_make(body.x, body.y + 9, body.w, 4);
    if (pane.y + pane.h <= body.y + body.h) {
        ls_panel_box(sf, pane, "SITE", TUI_CYAN);
        if (r->site.have)
            snprintf(line, sizeof(line), "SYS %lu  SITE %u", (unsigned long)r->site.sys, (unsigned)r->site.site);
        else
            snprintf(line, sizeof(line), "No site broadcast yet");
        ls_safe_line(sf, pane, pane.y + 1, line, r->site.have ? cyan : LS_ATTR_DIM);
        snprintf(line, sizeof(line), "LAST %s", r->last_msg ? nxdn_msg_name(r->last_msg) : "-");
        ls_safe_line(sf, pane, pane.y + 2, line, LS_ATTR_DIM);
    }
    snprintf(line, sizeof(line), "%lu frames  SACCH %lu/%lu  FACCH %lu/%lu  VOICE %lu/%lu",
             (unsigned long)w.frames, (unsigned long)r->sacch_ok, (unsigned long)(r->sacch_ok + r->sacch_bad),
             (unsigned long)r->facch_ok, (unsigned long)(r->facch_ok + r->facch_bad), (unsigned long)w.audio,
             (unsigned long)(w.audio + w.muted));
    ls_safe_line(sf, body, body.y + 14, line, LS_ATTR_DIM);
    *wf = body.h > 19 ? tui_rect_make(body.x, body.y + 16, body.w, body.h - 16) : tui_rect_make(body.x, body.y, 0, 0);
    return true;
}
