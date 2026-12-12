/* SPDX-License-Identifier: GPL-3.0-only */
#include "receiver.h"
#include "history.h"
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

enum { CHANNELS, MESSAGES, CAPCODES };
static const char *const panes[] = {"Channels","Messages","Capcodes"};
static const char *const protocols[] = {"All","POC 512","POC 1200","POC 2400",
                                       "FLEX 1600/2","FLEX 3200/2","FLEX 3200/4","FLEX 6400/4"};
static int pane, top, visible, body, step;
static bool follow, detail;
#define rx pager_rx
#define ATTR(color) LAP_ATTR(color,LAP_BLACK)

static void text(int y, const char *s, uint8_t attr)
{
    lap_put_str(1,y,s,attr);
}
static const char *protocol(int p) { return p == PAGER_FLEX ? "FLEX" : "POCSAG"; }

static void frequency(char *dst, size_t size, uint32_t hz)
{
    snprintf(dst,size,"%lu.%04lu",(unsigned long)(hz/1000000),(unsigned long)(hz%1000000/100));
}
static void set_hz(double mhz)
{
    if (mhz >= 1 && mhz <= 4000) pager_rx_manual((uint32_t)(mhz*1000000+0.5),rx.mode);
}
static void set_protocol(int index) { pager_rx_manual(rx.hz,index+1); }
static void set_gain(double value) { if (value >= 0 && value <= 113) pager_rx_set_gain((int)(value*10+0.5)); }
static void set_rate(double value) { if (value >= 32 && value <= 20000) pager_rx_set_rate((unsigned)(value*1000+0.5)); }
static const char *const sources[] = {"Auto","I/Q radio","LoRa chip"};
static const char *const source_notes[] = {"I/Q radio first, else the LoRa chip","RTL-SDR, HackRF or LR2021 I/Q","POCSAG on the SX1262 or LR2021"};
static const char *const polarities[] = {"Both","Normal","Inverted"};
static const char *const polarity_notes[] = {"try each in turn","as most systems send","for inverted systems"};
static void set_source(int i) { pager_rx_set_source(i); }
static void set_polarity(int i) { pager_rx_set_polarity(i); }
static void settings_choice(int i)
{
    switch (i) {
    case 0:
        if (lap_picker_open("Manual protocol",set_protocol)) {
            for (int m = 1; m <= PAGER_6400_4; ++m) lap_picker_add(protocols[m],"");
            lap_picker_select(rx.mode-1);
        }
        break;
    case 1: lap_numpad_open("Manual frequency","MHz",rx.hz/1000000.0,set_hz); break;
    case 2: lap_numpad_open("Receiver gain","dB",rx.gain == LAP_GAIN_AUTO ? 0 : rx.gain/10.0,set_gain); break;
    case 3: pager_rx_set_gain(LAP_GAIN_AUTO); break;
    case 4: lap_numpad_open("Receive sample rate","kS/s",rx.rate/1000.0,set_rate); break;
    case 5: pager_rx_fixture(); break;
    case 6:
        if (lap_picker_open("Receiver",set_source)) {
            for (int s = 0; s < 3; ++s) lap_picker_add(sources[s],source_notes[s]);
            lap_picker_select(rx.source);
        }
        break;
    case 7:
        if (lap_picker_open("LoRa chip polarity",set_polarity)) {
            for (int s = 0; s < 3; ++s) lap_picker_add(polarities[s],polarity_notes[s]);
            lap_picker_select(rx.polarity);
        }
        break;
    }
}
static void settings(void)
{
    if (!lap_picker_open("Pager settings",settings_choice)) return;
    lap_picker_add("Manual protocol",protocols[rx.mode]);
    lap_picker_add("Manual frequency","MHz");
    lap_picker_add("Receiver gain","dB");
    lap_picker_add("Automatic gain","");
    lap_picker_add("Receive sample rate","kS/s");
    lap_picker_add("Replay I/Q","fixture.lsr");
    lap_picker_add("Receiver",sources[rx.source]);
    lap_picker_add("LoRa chip polarity",polarities[rx.polarity]);
}

static void change_pane(int delta)
{
    pane = (pane+3+delta)%3;
    top = 0;
    detail = false;
    follow = true;
}
static bool exists(int i)
{
    if (i < 0) return false;
    if (pane == CHANNELS) return i < rx.count;
    if (pane == MESSAGES) return pager_history_get(i) != NULL;
    return pager_cap_get(i) != NULL;
}
static void scroll(int delta)
{
    follow = false;
    int pos = top+delta;
    if (pos < 0) pos = 0;
    while (pos > 0 && !exists(pos)) --pos;
    top = pos;
}
static void action(int i)
{
    switch (i) {
    case 0: change_pane(1); break;
    case 1: if (rx.automatic) pager_rx_manual(rx.hz,rx.mode); else pager_rx_auto(); break;
    case 2: scroll(-visible); break;
    case 3: scroll(visible); break;
    case 4: settings(); break;
    }
}

static bool key(lap_key_t k, char ch)
{
    if (k == LAP_KEY_BACK && detail) { detail = false; return true; }
    if (k == LAP_KEY_TAB || k == LAP_KEY_RIGHT) { change_pane(1); return true; }
    if (k == LAP_KEY_LEFT) { change_pane(-1); return true; }
    if (k == LAP_KEY_UP || k == LAP_KEY_DOWN) { scroll(k == LAP_KEY_UP ? -1 : 1); return true; }
    if (k == LAP_KEY_ENTER && pane == CHANNELS) {
        /* the row ENTER means is on screen: the radio's own (>) while the
           list follows it, the lit top row once the list was scrolled */
        int i = follow && rx.index >= 0 ? rx.index : top;
        if (i >= 0 && i < rx.count) pager_rx_manual(pager_plan[i].hz,rx.mode);
        return true;
    }
    if (k == LAP_KEY_ENTER && exists(top)) {
        if (pane == MESSAGES) detail = !detail;
        return true;
    }
    if (k != LAP_KEY_CHAR) return false;
    if (ch == 'r' || ch == 'R') { pager_rx_fixture(); return true; }
    static const char shortcuts[] = "vmpno";
    if (ch >= 'A' && ch <= 'Z') ch += 'a'-'A';
    const char *button = ch ? strchr(shortcuts,ch) : NULL;
    if (!button) return false;
    action((int)(button-shortcuts));
    return true;
}
static bool touch(int col, int row)
{
    int b = lap_ui_key_hit(col,row);
    if (b >= 0) { action(b); return true; }
    if (detail) { detail = false; return true; }
    int i = top+(row-body)/step;
    if (row >= body && row < body+visible*step && exists(i)) {
        if (pane == CHANNELS) pager_rx_manual(pager_plan[i].hz,rx.mode);
        if (pane == MESSAGES) { top = i; detail = true; }
    }
    return true;
}

static void draw_record(const pager_record_t *r, int y, int end, bool expand)
{
    char s[128], hz[18], buf[PAGER_TEXT_MAX];
    const pager_page_t *p = &r->page;
    frequency(hz,sizeof(hz),r->hz);
    const char *t = strchr(r->time,'T');
    snprintf(s,sizeof(s),"%s  %s MHz  %s %u/%u",t ? t+1 : r->time,hz,protocol(p->protocol),
             p->baud,p->protocol == PAGER_FLEX ? p->levels : 2);
    text(y++,s,ATTR(LAP_CYAN|LAP_BRIGHT));
    snprintf(s,sizeof(s),"Cap %llu  Fn %u  %c  %s",(unsigned long long)p->address,
             p->function,p->type,r->source);
    if (y < end) text(y++,s,ATTR(LAP_YELLOW));
    int width = lap_cols()-2;
    if (width < 1) return;
    if (width >= (int)sizeof(buf)) width = sizeof(buf)-1;
    for (int start = 0; p->text[start] && y < end; start += width) {
        int n = 0;
        while (n < width && p->text[start+n]) {
            unsigned char c = p->text[start+n];
            buf[n++] = c >= 32 && c < 127 ? (char)c : ' ';
        }
        buf[n] = 0;
        text(y++,buf,LAP_UI_TEXT);
        if (!expand && n == width && p->text[start+n]) {
            lap_put_cell(width,y-1,'>',ATTR(LAP_CYAN|LAP_BRIGHT));   /* more: ENTER opens it */
            break;
        }
        if (!expand || n < width) break;
    }
}

/* ---- the face --------------------------------------------------------------
   Everything below is drawn from what the receiver and the decoders know:
   the pager's screen shows the newest page and its lamp lights when one
   lands; the band strip marks each channel of the plan by what it has done
   (visited, held for pager modulation, paged) with the radio's place on it;
   the timeline puts every page of the last 30 minutes on a clock. */

static int history_count(void)
{
    int n = 0;
    while (n < 512 && pager_history_get(n)) ++n;
    return n;
}

/* The pager itself, 15 x 6: its screen holds the newest page. */
static void pager_art(int x, int y, const pager_record_t *newest, uint32_t now)
{
    const bool fresh = newest && now - newest->ms < 4000;
    const uint8_t body = ATTR(LAP_WHITE), dim = ATTR(LAP_BLUE);
    lap_put_str(x, y,     " .-----------.", body);
    lap_put_str(x, y + 1, " |           |", body);
    lap_put_str(x, y + 2, " |           |", body);
    lap_put_str(x, y + 3, " '-----------'", body);
    lap_put_str(x, y + 4, "  [<] (o) [>] ", dim);
    lap_put_cell(x + 12, y, '*', fresh ? ATTR(LAP_RED | LAP_BRIGHT) : dim);       /* the lamp */
    char line[12];
    if (newest) {
        int n = 0;
        for (const char *t = newest->page.text; *t && n < 11; ++t) line[n++] = (*t >= 32 && *t < 127) ? *t : ' ';
        if (!n) n = snprintf(line, sizeof(line), "%llu", (unsigned long long)newest->page.address);
        line[n < 11 ? n : 11] = 0;
        lap_put_str(x + 2, y + 1, line, fresh ? ATTR(LAP_GREEN | LAP_BRIGHT) : ATTR(LAP_GREEN));
        snprintf(line, sizeof(line), "%.11s", newest->page.text[0] && strlen(newest->page.text) > 11 ? newest->page.text + 11 : "");
        for (char *c = line; *c; ++c) if (*c < 32 || *c >= 127) *c = ' ';
        lap_put_str(x + 2, y + 2, line, ATTR(LAP_GREEN));
    } else {
        lap_put_str(x + 2, y + 1, "NO PAGE YET", dim);
        lap_put_str(x + 2, y + 2, "-- --:-- --", dim);
    }
}

/* -100..0 dBFS as a line of rungs. */
static void level(int x, int y, int w, int db)
{
    int lit = db <= -100 ? 0 : (db + 100) * w / 100;
    if (lit > w) lit = w;
    for (int i = 0; i < w; ++i)
        lap_put_cell(x + i, y, i < lit ? '=' : '-', i < lit ? (i < w / 2 ? ATTR(LAP_GREEN) : i < w * 3 / 4 ? ATTR(LAP_YELLOW) : ATTR(LAP_RED)) : ATTR(LAP_BLUE));
}

/* One band of the plan as a ruler: a mark per channel, where the radio is. */
static void band(int x, int y, int w, uint32_t lo, uint32_t hi, const char *name, uint8_t hue)
{
    char t[24];
    snprintf(t, sizeof(t), "%-8s", name);
    lap_put_str(x, y, t, ATTR(hue | LAP_BRIGHT));
    const int rx0 = x + 9, rw = w - 9 - 8;
    if (rw < 8) return;
    for (int i = 0; i < rw; ++i) lap_put_cell(rx0 + i, y, '-', ATTR(LAP_BLUE));
    for (int i = 0; i < rx.count; ++i) {
        const pager_channel_t *c = &pager_plan[i];
        if (c->hz < lo || c->hz > hi) continue;
        const int px = rx0 + (int)((uint64_t)(c->hz - lo) * (uint64_t)(rw - 1) / (hi - lo));
        const char g = c->pages ? '#' : c->holds ? '+' : c->visits ? ':' : '.';
        const uint8_t a = c->pages ? ATTR(LAP_YELLOW | LAP_BRIGHT) : c->holds ? ATTR(LAP_GREEN | LAP_BRIGHT) : c->visits ? ATTR(hue) : ATTR(LAP_BLUE);
        lap_put_cell(px, y, g, a);
    }
    if (rx.hz >= lo && rx.hz <= hi) {
        const int px = rx0 + (int)((uint64_t)(rx.hz - lo) * (uint64_t)(rw - 1) / (hi - lo));
        lap_put_cell(px, y + 1, '^', rx.holding ? ATTR(LAP_GREEN | LAP_BRIGHT) : ATTR(LAP_WHITE | LAP_BRIGHT));
    }
    snprintf(t, sizeof(t), "%lu-%lu", (unsigned long)(lo / 1000000), (unsigned long)(hi / 1000000));
    lap_put_str(x + w - 7, y, t, ATTR(LAP_BLUE));
}

/* The last 30 minutes, a column a minute: a page is a mark at its minute. */
static void timeline(int x, int y, int w, uint32_t now)
{
    lap_put_str(x, y, "30m", ATTR(LAP_BLUE));
    lap_put_str(x + w - 3, y, "now", ATTR(LAP_BLUE));
    const int x0 = x + 4, tw = w - 8;
    if (tw < 10) return;
    for (int i = 0; i < tw; ++i) lap_put_cell(x0 + i, y, i % 10 == 0 ? '+' : '.', ATTR(LAP_BLUE));
    for (int i = 0; ; ++i) {
        const pager_record_t *r = pager_history_get(i);
        if (!r) break;
        const uint32_t age = now - r->ms;
        if (age > 30u * 60u * 1000u) break;
        const int px = x0 + tw - 1 - (int)((uint64_t)age * (uint64_t)(tw - 1) / (30u * 60u * 1000u));
        lap_put_cell(px, y, r->page.protocol == PAGER_FLEX ? 'F' : 'P',
                     age < 4000 ? ATTR(LAP_WHITE | LAP_BRIGHT) : r->page.protocol == PAGER_FLEX ? ATTR(LAP_MAGENTA | LAP_BRIGHT) : ATTR(LAP_YELLOW | LAP_BRIGHT));
    }
}

static void draw(void)
{
    pager_rx_tick();
    pager_log_pump();
    const uint32_t now = lap_millis();
    int w = lap_cols(), h = lap_rows();
    int bar = lap_ui_keys_rows(5), end = h - bar - 1;
    lap_clear(ATTR(LAP_WHITE));
    char s[128], hz[18];
    const pager_record_t *newest = pager_history_get(0);

    /* header: the pager, then what the receiver is doing */
    pager_art(0, 0, newest, now);
    const int hx = 16;
    frequency(hz, sizeof(hz), rx.hz);
    snprintf(s, sizeof(s), "%s %s MHz", rx.replay ? "REPLAY" : rx.automatic ? "AUTO" : "MANUAL", hz);
    lap_put_str(hx, 0, s, ATTR(LAP_CYAN | LAP_BRIGHT));
    lap_put_str(hx, 1, rx.chip ? (rx.automatic ? "POCSAG 1200, LoRa chip" : protocols[rx.mode]) : rx.automatic || rx.replay ? "POCSAG + FLEX" : protocols[rx.mode], ATTR(LAP_MAGENTA | LAP_BRIGHT));
    const uint8_t state = rx.error ? ATTR(LAP_RED | LAP_BRIGHT) : rx.holding ? ATTR(LAP_GREEN | LAP_BRIGHT) : LAP_UI_DIM;
    bool row3 = false;   /* row 3 carries words, not the level */
    if (rx.waiting) {
        /* every I/Q radio is busy or absent: say so, and where to free one */
        lap_put_str(hx, 2, rx.status, ATTR(LAP_YELLOW | LAP_BRIGHT));
        lap_put_str(hx, 3, "RADIOS on the top bar frees one", LAP_UI_DIM);
        row3 = true;
    } else {
        if (rx.error) snprintf(s, sizeof(s), "%s%s%s (%d)", rx.radio, rx.radio[0] ? ": " : "", rx.status, rx.error);
        else snprintf(s, sizeof(s), "%s%s%s", rx.radio, rx.radio[0] ? ": " : "", rx.status);
        if ((int)strlen(s) > w - hx && rx.radio[0]) {
            /* too wide for one line: the radio, then what it says */
            lap_put_str(hx, 2, rx.radio, state);
            if (rx.error) snprintf(s, sizeof(s), "%s (%d)", rx.status, rx.error);
            else snprintf(s, sizeof(s), "%s", rx.status);
            lap_put_str(hx, 3, s, state);
            row3 = true;
        } else lap_put_str(hx, 2, s, state);
        if (rx.replay && rx.ended && !row3) {
            lap_put_str(hx, 3, "MODE goes back to live", ATTR(LAP_YELLOW));
            row3 = true;
        }
    }
    if (!row3 && rx.peak_db > -150 && w - hx - 8 > 8) {
        level(hx, 3, w - hx - 8, rx.peak_db);
        snprintf(s, sizeof(s), "%4d dB", rx.peak_db);
        lap_put_str(w - 7, 3, s, LAP_UI_DIM);
    }
    pager_log_status(s, sizeof(s));
    lap_put_str(hx, 4, s, LAP_UI_DIM);

    /* the plan's three bands */
    int y = 6;
    if (w >= 40 && end - y > 18) {
        lap_hline(0, y++, w, '-', ATTR(LAP_BLUE));
        band(1, y, w - 2, 152000000u, 159000000u, "VHF", LAP_CYAN); y += 2;
        band(1, y, w - 2, 450000000u, 470000000u, "COASTER", LAP_YELLOW); y += 2;
        band(1, y, w - 2, 929000000u, 932000000u, "929-932", LAP_MAGENTA); y += 2;
        lap_put_str(1, y++, ". plan  : heard  + pager signal  # paged  ^ here", ATTR(LAP_BLUE));
    }
    lap_hline(0, y++, w, '-', ATTR(LAP_BLUE | LAP_BRIGHT));

    /* the list */
    const bool tall = end - y > 16;
    const int list_end = tall ? end - 2 : end;
    if (pane == CHANNELS) lap_put_str(1, y, "MHz          Visits   Holds   Pages", ATTR(LAP_MAGENTA | LAP_BRIGHT));
    if (pane == CAPCODES) lap_put_str(1, y, "Capcode       Protocol    Seen", ATTR(LAP_MAGENTA | LAP_BRIGHT));
    if (pane == MESSAGES) lap_put_str(1, y, detail ? "Message" : "Messages / newest first", ATTR(LAP_MAGENTA | LAP_BRIGHT));
    body = y + 1;
    step = pane == MESSAGES ? 4 : 1;
    visible = (list_end - body) / step;
    if (visible < 1) visible = 1;
    if (pane == CHANNELS && follow && rx.index >= 0) top = rx.index / visible * visible;
    for (int j = 0; j < visible && exists(top + j); ++j) {
        int i = top + j, yy = body + j * step;
        if (pane == CHANNELS) {
            pager_channel_t *c = &pager_plan[i];
            frequency(hz, sizeof(hz), c->hz);
            snprintf(s, sizeof(s), "%c%-10s %6lu  %6lu  %6lu", i == rx.index ? '>' : ' ', hz,
                     (unsigned long)c->visits, (unsigned long)c->holds, (unsigned long)c->pages);
            const bool lit = !follow && j == 0;   /* ENTER's row after a scroll */
            text(yy, s, lit ? LAP_ATTR(LAP_BLACK, LAP_CYAN) : i == rx.index ? ATTR(LAP_GREEN | LAP_BRIGHT) : c->pages ? ATTR(LAP_YELLOW | LAP_BRIGHT) : c->holds ? ATTR(LAP_GREEN) : LAP_UI_DIM);
            /* the visits as a short ladder beside the numbers */
            if (w >= 48) {
                int lit = 0;
                for (uint32_t k = c->visits; k && lit < 8; k /= 2) ++lit;
                for (int k = 0; k < 8; ++k) lap_put_cell(39 + k, yy, k < lit ? '=' : '.', k < lit ? (c->pages ? ATTR(LAP_YELLOW) : ATTR(LAP_CYAN)) : ATTR(LAP_BLUE));
            }
        } else if (pane == CAPCODES) {
            const pager_cap_t *c = pager_cap_get(i);
            snprintf(s, sizeof(s), "%-12llu  %-8s %7lu", (unsigned long long)c->address,
                     protocol(c->protocol), (unsigned long)c->count);
            text(yy, s, c->protocol == PAGER_FLEX ? ATTR(LAP_MAGENTA | LAP_BRIGHT) : ATTR(LAP_YELLOW | LAP_BRIGHT));
        } else {
            draw_record(pager_history_get(i), yy, list_end, detail);
            if (detail) break;
        }
    }
    if (!exists(top)) text(body, pane == MESSAGES ? "Waiting for a decoded page" : "No capcodes seen", LAP_UI_DIM);
    if (tall) {
        snprintf(s, sizeof(s), "PAGES, LAST 30 MIN  %d kept", history_count());
        lap_put_str(1, end - 2, s, ATTR(LAP_YELLOW));
        timeline(1, end - 1, w - 2, now);
    }
    int total = pane == CHANNELS ? rx.count : pane == MESSAGES ? history_count() : 0;
    if (pane == CAPCODES) while (total < 4096 && pager_cap_get(total)) ++total;
    const char *what = pane == CHANNELS ? (follow ? "ENTER holds >" : "ENTER tunes lit")
                     : pane == MESSAGES ? (detail ? "BACK or tap returns" : exists(top) ? "ENTER opens" : "") : "";
    snprintf(s, sizeof(s), "%s %d/%d  %s%s I/Q gaps %d", detail ? "Message" : panes[pane],
             pane == CHANNELS && follow && rx.index >= 0 ? rx.index + 1 : exists(top) ? top + 1 : 0, total, what, what[0] ? "  " : "", rx.gaps);
    if (end > body) text(end, s, ATTR(LAP_CYAN));
    lap_btn_t keys[] = {
        {.label="VIEW",.value=panes[pane],.key='v'},
        {.label="MODE",.value=rx.replay ? "Replay" : rx.automatic ? "Auto" : "Manual",.key='m'},
        {.label="PREV",.key='p'}, {.label="NEXT",.key='n'}, {.label="OPTIONS",.key='o'}
    };
    lap_ui_keys(0, h - bar, w, bar, keys, 5, -1);
}

static void enter(void)
{
    pane = CHANNELS;
    top = 0;
    visible = step = 1;
    follow = true;
    detail = false;
    pager_history_init();
    pager_rx_enter();
}
static void leave(void) { pager_rx_leave(); pager_log_pump(); }

LAP_APP(.id="pagers",.name="PAGERS",.sub="POCSAG and FLEX paging",.version="1.2.0",
        .author="LakeShark",.icon=LAP_ICON_TOWER,.color=LAP_CYAN,.flags=LAP_CAP_RADIO_RX,
        .enter=enter,.draw=draw,.leave=leave,.key=key,.touch=touch);
