/* DMR drawn as a radio (OPTIONS > Look > RADIO): FM's LCD glass with the
   call on it, and real keys under it - nothing drawn that is not a reading
   or a control. The glass shows the call on the slot being listened to; the
   bars are the last burst's sync errors; INVERT backlights the glass in the
   call's colour and FLASH blinks it when a call starts. The keypad dials a
   talkgroup to hold. Portrait: glass over the keys. Landscape: glass beside
   the keypad, the key row under them, the waterfall below.

   Included by ls_dmr_view.h; the page stays Zenobik's, untouched. */
#ifndef LS_DMR_RADIO_H
#define LS_DMR_RADIO_H

static char s_wk_dial[9];   /* the keypad's talkgroup, as typed */

#define WK_GREY   TUI_ATTR(TUI_WHITE, TUI_BLACK)
#define WK_WHITE  TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
#define WK_DARK   TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK)
#define WK_CYAN   TUI_ATTR(TUI_CYAN, TUI_BLACK)
#define WK_CYANB  TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
#define WK_BLUE   TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK)
#define WK_GREEN  TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
#define WK_AMBER  TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)
#define WK_GOLD   TUI_ATTR(TUI_YELLOW, TUI_BLACK)
#define WK_PINK   TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)
#define WK_RED    TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)

/* Four bars from the last framed burst's sync errors; none without a call. */
static void wk_bars(tui_surface *sf, tui_rect clip, int x, int y, int lit)
{
    /* Two rows of thin strokes, rising left to right: . | then .| || */
    static const char TOP[4] = {' ', ' ', '.', '|'}, LOW[4] = {'.', '|', '|', '|'};
    for (int i = 0; i < 4; ++i) {
        const uint8_t at = i < lit ? WK_GREEN : WK_DARK;
        if (TOP[i] != ' ') tui_put_char(sf, clip, x + i * 2, y, TOP[i], at);
        tui_put_char(sf, clip, x + i * 2, y + 1, LOW[i], at);
    }
}

static int wk_volume(void)
{
    ls_val_t v;
    if (!ls_value_read("sys.volume", &v, NULL)) return -1;
    return v.kind == LS_VAL_FLOAT ? (int)(v.f + 0.5f) : (int)v.i;
}

static bool wk_live(const dmr_call_t *c, int64_t now)
{
    return c->active && now >= c->last_us && now - c->last_us <= 1500000;
}

/* The slot the display and the LED show: the one being listened to, else
   the one the CH knob is on, else whichever carries the newer call. */
static unsigned wk_shown(unsigned selected)
{
    if (selected) return selected;
    if (s_dmr_filter.slot) return s_dmr_filter.slot;
    const dmr_call_t *a = &s_dmr_snapshot.call[0], *b = &s_dmr_snapshot.call[1];
    if (b->have_lc && (!a->have_lc || b->last_us > a->last_us)) return 2;
    return 1;
}

/* Display settings (OPTIONS): INVERT is a backlit LCD, dark figures on a
   lit glass whose colour is the call - green clear, amber encrypted, cyan
   idle. FLASH blinks the glass three times when a call starts: an event, so
   it moves only when the receiver hears one. */
/* FM's activity trace, fed the shown call's burst quality each frame: the
   last hundred frames of who was on the air and how cleanly. PSRAM. */
EXT_RAM_BSS_ATTR static ls_radio_glass_t s_wk_glass;
static int64_t s_wk_seen[2], s_wk_flash_at;   /* s_wk_invert, s_wk_flash: ls_dmr_view.h */

/* A call starts: the glass flashes for 1.2 s, six 200 ms phases. */
static void wk_flash_watch(int64_t now)
{
    for (int i = 0; i < 2; ++i) {
        const dmr_call_t *c = &s_dmr_snapshot.call[i];
        if (!c->have_lc || !wk_live(c, now) || c->start_us == s_wk_seen[i]) continue;
        if (s_wk_seen[i] || now - c->start_us < 1500000) s_wk_flash_at = now;
        s_wk_seen[i] = c->start_us;
    }
}

static bool wk_flash_phase(int64_t now)
{
    const int64_t dt = now - s_wk_flash_at;
    return s_wk_flash && s_wk_flash_at && dt >= 0 && dt < 1200000 && ((dt / 200000) & 1) == 0;
}

/* Turn the glass's cells into an LCD's: every cell on the backlight, ink
   dark, and what was dim (ghosts, unlit chips) in the backlight's own
   darker shade, so lit and unlit still read apart. */
static void wk_backlight(tui_surface *sf, tui_rect r, uint8_t light)
{
    const tui_rect in = tui_rect_intersect(r, tui_rect_make(0, 0, sf->w, sf->h));
    for (int y = in.y; y < in.y + in.h; ++y)
        for (int x = in.x; x < in.x + in.w; ++x) {
            tui_cell *c = &sf->back[y * sf->w + x];
            const uint8_t fg = c->attr & 0x0F;
            const bool dim = fg == (TUI_BLACK | TUI_BRIGHT) || fg == LS_DIM_FG;
            c->attr = (uint8_t)((light << 4) | (dim ? (light & 7) : TUI_BLACK));
        }
}

/* The display: FM's glass - bezel, the rail of annunciators, the figures -
   with the call that is shown under them. r is the bezel's rect. */
static void wk_display(tui_surface *sf, tui_rect r, unsigned selected, int64_t now, bool have)
{
    char line[80];
    const unsigned show = wk_shown(selected);
    const dmr_call_t *c = &s_dmr_snapshot.call[show - 1];
    const dmr_call_t *o = &s_dmr_snapshot.call[2 - show];
    const bool live = c->have_lc && wk_live(c, now);
    const bool any_live = wk_live(&s_dmr_snapshot.call[0], now) || wk_live(&s_dmr_snapshot.call[1], now);
    const int errs = s_dmr_snapshot.last_sync_errors;
    const int bars = !any_live ? 0 : errs == 0 ? 4 : errs <= 2 ? 3 : errs <= 4 ? 2 : 1;
    const bool dial = s_wk_dial[0] != 0;
    ls_radio_glass_sample(&s_wk_glass, live ? 0.6f * (1.0f - (errs > 8 ? 8 : errs) / 8.0f) + 0.05f : 0.0f);
    const char *title = dial ? "DIAL TALKGROUP" : c->have_lc && c->lc.flco != 0 ? "PRIVATE CALL" : "TALKGROUP";
    ls_radio_glass_bezel(sf, r, title);
    const int x = r.x + 2, iw = r.w - 4, last = r.y + r.h - 2;
    int y = r.y + 1;

    /* The rail: what it is and where it listens; the right-hand lamps. */
    char slot[12];
    snprintf(slot, sizeof(slot), "S%u", show);
    const ls_radio_chip_t left[] = {{slot, true, TUI_CYAN}};
    const ls_radio_chip_t right[] = {
        {"HOLD", s_dmr_filter.hold != 0, TUI_YELLOW}, {"VOICE", dmr_app_voice(), TUI_GREEN},
        {"ENC", live && c->encrypted, TUI_RED},
    };
    ls_radio_glass_rail(sf, r, x, y, iw - 9, left, 1, right, 3);
    wk_bars(sf, r, x + iw - 7, y, bars);
    y += 2;

    /* The figures: the talkgroup, or what the keypad has typed over the
       ghost of every figure still to come. Two cells a column when they fit. */
    if (dial) snprintf(line, sizeof(line), "%s", s_wk_dial);
    else if (c->have_lc) snprintf(line, sizeof(line), "%u", (unsigned)c->lc.destination);
    else snprintf(line, sizeof(line), "----");
    const char *pad = dial ? "88888888" : NULL;
    const char *field = pad ? pad : line;
    int xs = 2;
    while (xs > 1 && ls_radio_glass_number_w(field, xs) > iw) xs--;
    const uint8_t ink = dial ? WK_WHITE : !c->have_lc ? WK_DARK : live ? (c->encrypted ? WK_AMBER : WK_GREEN) : WK_CYAN;
    if (y + LS_RADIO_FIG_H - 1 <= last) {
        /* Eight figures are a cell wider than portrait's glass inside its
           margins: centre them in the bezel instead of running into it. */
        const int fw = ls_radio_glass_number_w(field, xs);
        const int fx = fw <= iw ? x : r.x + 1 + (r.w - 2 - fw) / 2;
        ls_radio_glass_number(sf, r, fx, y, line, xs, ink, pad);
        y += LS_RADIO_FIG_H + 1;
    }

    /* Under the figures: who, what, the other slot, the vocoder. */
    if (y <= last) {
        if (dial) {
            tui_put_str(sf, r, x, y, "#  HOLD THIS TALKGROUP", WK_AMBER);
            if (++y <= last) tui_put_str(sf, r, x, y, "*  BACK ONE FIGURE", WK_AMBER);
            y++;
        } else if (c->have_lc) {
            snprintf(line, sizeof(line), "FROM %u", (unsigned)c->lc.source);
            tui_put_str(sf, r, x, y, line, WK_WHITE);
            if (c->alias.text[0]) tui_put_str(sf, r, x + (int)strlen(line) + 2, y, c->alias.text, WK_PINK);
            if (++y <= last) {
                const uint32_t ms = dmr_call_duration_ms(c, now);
                snprintf(line, sizeof(line), "%s  %u:%02u  %s", live ? "LIVE" : "ENDED",
                         (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60),
                         !c->encrypted ? "CLEAR" : s_dmr_filter.hear_encrypted ? "ENCRYPTED / NOISE" : "ENCRYPTED / MUTED");
                tui_put_str(sf, r, x, y, line, c->encrypted ? WK_AMBER : WK_GREEN);
            }
            y++;
            /* With a row to spare after the two below: the colour code and
               how clean the last burst was. */
            if (last - y + 1 >= 3) {
                snprintf(line, sizeof(line), "CC %u   SYNC ERRORS %d", c->colour_code, errs);
                tui_put_str(sf, r, x, y++, line, WK_CYAN);
            }
            /* Rows still to spare above the last two lines: the trace. */
            const int spare = last - y + 1 - 2;
            if (spare >= 2) {
                ls_radio_glass_trace(&s_wk_glass, sf, r, x, y, iw, spare - 1, 0.0f);
                y += spare;
            }
        } else {
            tui_put_str(sf, r, x, y, "NO CALL", WK_GREY);
            if (++y <= last) tui_put_str(sf, r, x, y, have ? "listening for a verified call" : "start the C4FM receiver", WK_DARK);
            y++;
        }
    }
    if (y <= last) {
        if (o->have_lc) {
            snprintf(line, sizeof(line), "S%u %s %u  %s  %s", 3 - show, o->lc.flco == 0 ? "TG" : "ID",
                     (unsigned)o->lc.destination, wk_live(o, now) ? "LIVE" : "ENDED", o->encrypted ? "ENC" : "CLEAR");
            tui_put_str(sf, r, x, y, line, o->encrypted ? WK_GOLD : WK_CYAN);
        } else {
            snprintf(line, sizeof(line), "S%u  quiet", 3 - show);
            tui_put_str(sf, r, x, y, line, WK_DARK);
        }
        y++;
    }
    if (y <= last) {
        const unsigned on_air = dmr_app_slot();
        snprintf(line, sizeof(line), "AMBE+2 %s%s", dmr_app_voice() ? "ON" : LS_KEYS("OFF  press V", "OFF"),
                 on_air ? (on_air == 1 ? "  playing S1" : "  playing S2") : "");
        tui_put_str(sf, r, x, y, line, dmr_app_voice() ? WK_GREEN : WK_GREY);
        const int vol = wk_volume();
        if (vol >= 0) {
            snprintf(line, sizeof(line), "VOL %d", vol);
            const int vx = x + iw - (int)strlen(line);
            if (vx > x + 24) tui_put_str(sf, r, vx, y, line, WK_GOLD);
        }
    }

    /* Backlight: INVERT keeps it on; a starting call flips it, three times. */
    wk_flash_watch(now);
    const bool lit = s_wk_invert != wk_flash_phase(now);
    if (lit) {
        const uint8_t light = live ? (c->encrypted ? TUI_YELLOW : TUI_GREEN) | TUI_BRIGHT : TUI_CYAN | TUI_BRIGHT;
        wk_backlight(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2), light);
    }
}

/* The keypad dials a talkgroup: the figures go on the glass as they are
   typed, # holds the receiver on it (with none typed, on the call on the
   air, as HOLD does), * takes the last figure back or lets go of HOLD. */
static void wk_keypad(char ch)
{
    const size_t n = strlen(s_wk_dial);
    if (ch >= '0' && ch <= '9') {
        if (n < 8 && !(n == 0 && ch == '0')) { s_wk_dial[n] = ch; s_wk_dial[n + 1] = 0; }
        return;
    }
    if (ch == '*') {
        if (n) s_wk_dial[n - 1] = 0;
        else s_dmr_filter.hold = 0;
        return;
    }
    if (ch != '#') return;
    if (!n) { dmr_hold(); return; }
    uint32_t v = 0;
    for (size_t i = 0; i < n; ++i) v = v * 10u + (uint32_t)(s_wk_dial[i] - '0');
    if (v >= 1 && v <= 16777215u) s_dmr_filter.hold = v;
    s_wk_dial[0] = 0;
}

static const char WK_PAD[] = "123456789*0#";

/* The twelve keys, as house buttons: figures plain, * and # in amber. */
static void wk_pad_keys(ls_btn_t *k, uint8_t *hue)
{
    static const char *const FIG[10] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    for (int i = 0; i < 12; ++i) {
        const char ch = WK_PAD[i];
        k[i] = (ls_btn_t){.label = ch == '*' ? "*" : ch == '#' ? "#" : FIG[ch - '0'],
                          .value = ch == '*' ? (s_wk_dial[0] ? "BACK" : "FREE") : ch == '#' ? "HOLD" : NULL};
        hue[i] = ch == '*' || ch == '#' ? TUI_YELLOW : TUI_CYAN;
    }
}

/* VOL -, HOLD, VOL +: the row over the keypad, in both orientations. */
static const char WK_VOL_KEYS[] = {'-', 'h', '+'};
static void wk_vol_keys(ls_btn_t *k, uint8_t *hue, char *hold, size_t n)
{
    snprintf(hold, n, "%u", (unsigned)s_dmr_filter.hold);
    k[0] = (ls_btn_t){.label = "VOL -", .key = '-'};
    k[1] = (ls_btn_t){.label = "HOLD", .value = s_dmr_filter.hold ? hold : "OFF", .key = 'h',
                      .on = s_dmr_filter.hold != 0};
    k[2] = (ls_btn_t){.label = "VOL +", .key = '+'};
    hue[0] = hue[2] = TUI_GREEN;
    hue[1] = TUI_YELLOW;
}

/* Portrait: the glass across the top, then one grid of keys to the bottom
   bar - SLOT VOICE OPTIONS, VOL - HOLD VOL +, and the keypad. No scope:
   the keys are worth the rows more. */
static const char WK_SOFT_KEYS[] = {'s', 'v', 'o'};
static const char WK_BAR_KEYS[] = {'1', 'r', 'n', 'w'};
static tui_rect wk_handheld(tui_surface *sf, tui_rect area, unsigned selected, int64_t now, bool have)
{
    /* Six rows of keys share what the glass leaves; the rows that do not
       divide go to the glass, never to a black band under the keys. */
    const int kh = area.h >= 36 ? (area.h - 3 - 14) / 6 : 0;
    const int gh = kh ? area.h - 3 - 6 * kh : area.h - 4;
    wk_display(sf, tui_rect_make(area.x, area.y, area.w, gh), selected, now, have);

    ls_btn_t k[18];
    uint8_t hue[18] = {TUI_CYAN, TUI_CYAN, TUI_CYAN};
    char hold[16];
    k[0] = (ls_btn_t){.label = "SLOT", .value = dmr_slots[s_dmr_filter.slot], .key = 's'};
    k[1] = (ls_btn_t){.label = "VOICE", .value = dmr_app_voice() ? "ON" : "OFF", .key = 'v', .on = dmr_app_voice()};
    k[2] = ls_opt_button(&CTX_DMR);
    wk_vol_keys(k + 3, hue + 3, hold, sizeof(hold));
    wk_pad_keys(k + 6, hue + 6);
    const int gy = area.y + gh, gb = area.y + area.h - 3;
    if (gb - gy >= 12)
        ls_btn_bar_grid_slot(sf, tui_rect_make(area.x, gy, area.w, gb - gy), k, 18, -1, LS_BTN_SLOT_QUICK, 6, hue);

    const ls_btn_t bar[] = {
        {.label = "P25", .key = '1'}, ls_rsel_button(LS_RSEL_P25), {.label = "NXDN", .key = 'n'},
        {.label = "PAGE", .key = 'w'},
    };
    s_dmr_bar = tui_rect_make(area.x, area.y + area.h - 3, area.w, 3);
    ls_btn_bar_raised_slot(sf, s_dmr_bar, bar, 4, -1, LS_BTN_SLOT_SCREEN);
    return tui_rect_make(0, 0, 0, 0);
}

/* Landscape: the glass beside the keypad (VOL - HOLD VOL + over it), the
   key row under them, and the waterfall in what is left. */
static const char WK_FACE_KEYS[] = {'1', 's', 'v', 'r', 'o', 'n', 'w'};
static tui_rect wk_mobile(tui_surface *sf, tui_rect area, unsigned selected, int64_t now, bool have)
{
    const int H = area.h >= 20 ? 15 : area.h - 3;   /* the glass's 14 rows; five keypad rows of 3 */
    const int padw = area.w >= 100 ? 39 : 30;
    wk_display(sf, tui_rect_make(area.x, area.y, area.w - padw, H), selected, now, have);

    ls_btn_t pad[15];
    uint8_t hue[15];
    char hold[16];
    wk_vol_keys(pad, hue, hold, sizeof(hold));
    wk_pad_keys(pad + 3, hue + 3);
    ls_btn_bar_grid_slot(sf, tui_rect_make(area.x + area.w - padw, area.y, padw, H), pad, 15, -1,
                         LS_BTN_SLOT_SCREEN, 5, hue);

    const ls_btn_t keys[] = {
        {.label = "P25", .key = '1'}, {.label = "SLOT", .value = dmr_slots[s_dmr_filter.slot], .key = 's'},
        {.label = "VOICE", .value = dmr_app_voice() ? "ON" : "OFF", .key = 'v', .on = dmr_app_voice()},
        ls_rsel_button(LS_RSEL_P25), ls_opt_button(&CTX_DMR), {.label = "NXDN", .key = 'n'},
        {.label = "PAGE", .key = 'w'},
    };
    s_dmr_bar = tui_rect_make(area.x, area.y + H, area.w, area.h - H >= 3 ? 3 : area.h - H);
    if (s_dmr_bar.h > 0) ls_btn_bar_raised_slot(sf, s_dmr_bar, keys, 7, -1, LS_BTN_SLOT_QUICK);
    const int sy = area.y + H + 3;
    return tui_rect_make(area.x, sy, area.w, area.y + area.h > sy ? area.y + area.h - sy : 0);
}

static tui_rect dmr_radio(tui_surface *sf, tui_rect area)
{
    memset(&s_dmr_snapshot, 0, sizeof(s_dmr_snapshot));
    const bool have = dmr_watch_get(&s_dmr_snapshot);
    const int64_t now = esp_timer_get_time();
    dmr_app_set_filter(&s_dmr_filter);
    const unsigned selected = dmr_listen_select(&s_dmr_filter, &s_dmr_snapshot, now);
    return ls_tui_is_wide() ? wk_mobile(sf, area, selected, now, have)
                            : wk_handheld(sf, area, selected, now, have);
}

/* Taps: every key is a page key, or the keypad. */
/* Below this the look has no room for its glass and keys, so the page draws
   instead and takes the touches: a pane that small is a split or a preview. */
static bool s_wk_shown;
static bool wk_fits(tui_rect area)
{
    return ls_tui_is_wide() ? area.w >= 56 && area.h >= 18 : area.w >= 30 && area.h >= 24;
}

static bool dmr_radio_touch(int col, int row, bool (*key)(ls_tk_t, char))
{
    const int q = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK), s = ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN);
    if (ls_tui_is_wide()) {
        if (q >= 0 && q < 7) return key(LS_TK_CHAR, WK_FACE_KEYS[q]);
        if (s >= 0 && s < 3) return key(LS_TK_CHAR, WK_VOL_KEYS[s]);
        if (s >= 3 && s < 15) { wk_keypad(WK_PAD[s - 3]); return true; }
        return false;
    }
    if (q >= 0 && q < 3) return key(LS_TK_CHAR, WK_SOFT_KEYS[q]);
    if (q >= 3 && q < 6) return key(LS_TK_CHAR, WK_VOL_KEYS[q - 3]);
    if (q >= 6 && q < 18) { wk_keypad(WK_PAD[q - 6]); return true; }
    return s >= 0 && s < 4 && key(LS_TK_CHAR, WK_BAR_KEYS[s]);
}
#endif
