#include "ls_nxdn_view.h"

#include <stdio.h>
#include <string.h>

#include "ls_calls.h"
#include "ls_motion.h"
#include "ls_radio_panel.h"
#include "ls_radio_select.h"
#include "ls_slide.h"
#include "ls_talk_view.h"
#include "nxdn_app.h"
#include "nxdn_watch.h"
#include "p25_state.h"

/* Share of the control blocks that passed their CRC, 0..100. */
static unsigned good(const nxdn_rx_t *r)
{
    const uint32_t ok = r->sacch_ok + r->facch_ok, all = ok + r->sacch_bad + r->facch_bad;
    return all ? (unsigned)(ok * 100u / all) : 0;
}

/* The call goes to the log here: the receiver is this module's own. */
static void note(const nxdn_watch_t *w)
{
    static uint32_t ok0, bad0, start;
    const nxdn_rx_t *r = &w->rx;
    if (!w->live || !r->call.msg || !r->call.dst) { start = 0; return; }
    const uint32_t now = ls_talk_now(), at = now - w->call_ms;
    const uint32_t ok = r->sacch_ok + r->facch_ok, bad = r->sacch_bad + r->facch_bad;
    if (!start || at > start + 400u) { start = at; ok0 = ok; bad0 = bad; }
    ls_talk_t t = {.start_ms = at, .last_ms = now, .tg = r->call.dst, .unit = r->call.src, .hz = s_tune_freq_hz,
                   .sys = LS_TALK_NXDN, .quality = LS_TALK_NO_QUALITY,
                   .flags = (uint8_t)(LS_TALK_HEARD | (r->call.cipher ? LS_TALK_ENC : 0) | (r->call.group ? 0 : LS_TALK_DIRECT))};
    const uint32_t g = ok - ok0, all = g + (bad - bad0);
    if (all >= 5) t.quality = (uint8_t)(g * 100u / all);
    ls_talk_note(&t, 600);
}

static void put_right(tui_surface *sf, tui_rect r, int y, const char *s, uint8_t at)
{
    tui_put_str(sf, r, r.x + r.w - (int)strlen(s), y, s, at);
}

static void call_card(tui_surface *sf, tui_rect r, const nxdn_watch_t *w, bool voice)
{
    const nxdn_call_t *c = &w->rx.call;
    const uint8_t dim = LS_ATTR_DIM, hue = w->live && c->msg ? ls_calls_tg_hue(c->dst) : TUI_CYAN;
    const uint8_t strong = w->live ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : dim;
    char line[64];
    ls_panel_box(sf, r, "CALL", hue);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    const int lane = in.h >= 5 ? in.h >= 7 ? 2 : 1 : 0;
    if (lane) ls_talk_lane(sf, tui_rect_make(in.x, in.y + in.h - lane, in.w, lane), LS_TALK_NXDN, 0, 5u * 60000u);
    if (!c->msg) { ls_safe_line(sf, in, in.y + 1, w->locked ? "Quiet" : "No NXDN on this frequency yet", dim); return; }
    int y = in.y;
    snprintf(line, sizeof(line), "%u", (unsigned)c->dst);
    if (in.h - lane >= 5) {
        tui_put_str(sf, in, in.x, y, c->group ? "TALKGROUP" : "RADIO CALLED", dim);
        ls_calls_big_text(sf, in, in.x, y + 1, line, ls_ink_hue(TUI_ATTR(w->live ? hue | TUI_BRIGHT : hue, TUI_BLACK)));
        y += LS_CALLS_BIG_ROWS + 1;
    } else {
        char id[24];
        snprintf(id, sizeof(id), "%s %s", c->group ? "TG" : "TO", line);
        tui_put_str(sf, in, in.x, y++, id, ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
    }
    snprintf(line, sizeof(line), "FROM %u", (unsigned)c->src);
    tui_put_str(sf, in, in.x, y, line, strong);
    int ry = in.y;
    /* Length, age and quality are the log's, so the box and the list agree. */
    const ls_talk_t *e = NULL;
    for (int i = 0; i < ls_talk_count(); i++) if (ls_talk_at(i)->sys == LS_TALK_NXDN) { e = ls_talk_at(i); break; }
    if (e && e->tg != c->dst) e = NULL;
    const uint32_t ms = e ? e->last_ms - e->start_ms : w->call_ms;
    const uint8_t yellow = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK), green = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    put_right(sf, in, ry++, !w->live ? c->cipher ? "ENC  ENDED" : "ENDED" : c->cipher ? "ENC  ON AIR" : voice ? "ON AIR" : "ON AIR, VOICE OFF",
              c->cipher ? yellow : w->live ? green : dim);
    int k = snprintf(line, sizeof(line), "%u.%us", (unsigned)(ms / 1000u), (unsigned)(ms % 1000u / 100u));
    if (!w->live && e) {
        const uint32_t s = (ls_talk_now() - e->last_ms) / 1000u;
        snprintf(line + k, sizeof(line) - (size_t)k, s < 100 ? "  %us ago" : "  %um ago", (unsigned)(s < 100 ? s : s / 60u));
    }
    put_right(sf, in, ry++, line, strong);
    if (in.h - lane >= 4) {
        const unsigned g = e && e->quality != LS_TALK_NO_QUALITY ? e->quality : good(&w->rx);
        snprintf(line, sizeof(line), "%3u%%", g);
        put_right(sf, in, ry, line, g < 80 ? yellow : strong);
        ls_meter_ascii(sf, in, in.x + in.w - 19, ry, 14, g / 100.0f, g < 80 ? TUI_YELLOW : TUI_GREEN);
    }
}

bool nxdn_view_draw(tui_surface *sf, tui_rect area, char *hint, size_t cap, bool voice, tui_rect *wf)
{
    nxdn_app_seen();
    nxdn_app_set_voice(voice);
    nxdn_watch_t w;
    memset(&w, 0, sizeof(w));
    nxdn_watch_get(&w);
    const nxdn_rx_t *r = &w.rx;
    note(&w);
    char line[96];
    if (hint && cap) snprintf(hint, cap, "N DMR  V voice  B lanes  Z clock  1 P25  R radio");
    ls_btn_t buttons[] = {
        {.label = "P25", .key = '1'},
        {.label = "DMR", .key = 'n'},
        {.label = "VOICE", .value = voice ? "ON" : "OFF", .key = 'v', .on = voice},
        ls_rsel_button(LS_RSEL_P25),
    };
    const bool square = ls_tui_is_square();          /* its keys are the P25 screen's */
    int bar_h = square ? 0 : ls_btn_bar_height(ls_tui_is_wide() ? 3 : 5);
    if (bar_h > area.h) bar_h = area.h;
    tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    tui_rect body = tui_rect_make(area.x, area.y, area.w, area.h - bar_h);
    if (ls_tui_compact() && area.h >= 8) {
        bar = tui_rect_make(area.x, area.y, area.w, 1);
        body = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    }
    if (!square) ls_btn_bar_raised_slot(sf, bar, buttons, (int)(sizeof(buttons) / sizeof(buttons[0])), -1, LS_BTN_SLOT_QUICK);

    int n = snprintf(line, sizeof(line), "%u.%04u MHz  ", (unsigned)(s_tune_freq_hz / 1000000u), (unsigned)(s_tune_freq_hz % 1000000u / 100u));
    if (!w.symbols) snprintf(line + n, sizeof(line) - (size_t)n, "RECEIVER OFF");
    else if (!w.frames) snprintf(line + n, sizeof(line) - (size_t)n, "LISTENING FOR NXDN48 AND 96");
    else snprintf(line + n, sizeof(line) - (size_t)n, "NXDN%u  %s%s", (unsigned)(w.rate / 100u), w.locked ? "LOCKED" : "LOST", w.inverted ? "  INVERTED" : "");
    ls_safe_line(sf, body, body.y, line, TUI_ATTR((!w.symbols ? TUI_YELLOW : w.locked ? TUI_GREEN : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK));
    int head = 1;
    if (body.h >= 24) {
        n = 0;
        line[0] = 0;
        if (r->ran >= 0 && w.frames) n += snprintf(line + n, sizeof(line) - (size_t)n, "RAN %d  ", (int)r->ran);
        if (r->site.have) n += snprintf(line + n, sizeof(line) - (size_t)n, "SYSTEM %lu  SITE %u  ", (unsigned long)r->site.sys, (unsigned)r->site.site);
        if (r->last_msg) snprintf(line + n, sizeof(line) - (size_t)n, "%s", nxdn_msg_name(r->last_msg));
        ls_safe_line(sf, body, body.y + 1, line, LS_ATTR_DIM);
        head = 2;
    }
    tui_rect rest = tui_rect_make(body.x, body.y + head, body.w, body.h - head);
    const int card = rest.h >= 20 ? 10 : rest.h >= 14 ? 6 : 0;
    if (card) call_card(sf, tui_rect_make(rest.x, rest.y, rest.w, card), &w, voice);
    rest.y += card;
    rest.h -= card;
    bool any = false;
    for (int i = 0; i < ls_talk_count() && !any; i++) any = ls_talk_at(i)->sys == LS_TALK_NXDN;
    *wf = tui_rect_make(body.x, body.y, 0, 0);
    if (any || rest.h < 8) {
        const ls_talk_ask_t ask = {.sys = LS_TALK_NXDN};
        if (!ls_talk_draw(sf, rest, &ask)) ls_panel_notice(sf, rest, "CALLS", "The TALK module is not on the board", "UPDATE brings it");
    } else *wf = rest;
    return true;
}
