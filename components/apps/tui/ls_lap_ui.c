/* The native app frame before the app draws itself: a card with the app's own
   tile picture, then loading, the question, or the reason it did not open. */
#include "ls_lap_ui.h"
#include "ls_tui_ui.h"
#include "ls_deskui.h"
#include "ls_icons.h"
#include "ls_lap_grants.h"
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#include "ls_slide.h"
#include "ls_square_list.h"

static bool s_asking;   /* the last draw put up OPEN / BACK */

static const uint8_t HUE[8] = { TUI_WHITE, TUI_RED, TUI_GREEN, TUI_YELLOW,
                                TUI_BLUE, TUI_MAGENTA, TUI_CYAN, TUI_WHITE };

/* The app's card: its picture on the left, name, line, version and size. */
static int card(tui_surface *sf, tui_rect a, const ls_lap_info_t *app, uint8_t frame)
{
    const int h = LS_ICON_ROWS + 4;
    tui_rect r = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, h);
    if (ls_tui_compact()) ls_dui_group(sf, r, "App");   /* a desk window: a group box */
    else tui_box(sf, r, NULL, frame);
    if (!app) return r.y + r.h;
    const uint8_t hue = HUE[app->manifest.color & 7] | TUI_BRIGHT;
    bool art = false;
    for (int y = 0; y < LAP_ICON_H; y++) art |= app->manifest.icon_art[y][0] != 0;
    const int ix = r.x + 2, iy = r.y + 2;
    if (app->has_icon_px)
        ls_icon_draw_px(sf, r, ix, iy, app->icon_px, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    else if (art)
        for (int y = 0; y < LAP_ICON_H; y++)
            tui_put_str(sf, r, ix, iy + y, app->manifest.icon_art[y], ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    else
        ls_icon_draw(sf, r, ix, iy, app->manifest.icon > 0 && app->manifest.icon < LS_ICON__COUNT ? app->manifest.icon : LS_ICON_STAR,
                     ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    const int tx = ix + LS_ICON_COLS + 3;
    tui_put_str(sf, r, tx, r.y + 2, app->manifest.name, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    char line[64];
    /* The app's line, on two rows when one is too short for it. */
    const char *sub = app->manifest.sub;
    for (int y = r.y + 3, room = r.x + r.w - 2 - tx; *sub && y < r.y + 5 && room > 0; y++) {
        int n = y == r.y + 3 ? ls_fit_words(sub, room) : (int)strlen(sub);
        if (n <= 0 || n > room) n = room;
        snprintf(line, sizeof(line), "%.*s", n, sub);
        tui_put_str(sf, r, tx, y, line, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        for (sub += n; *sub == ' ';) sub++;
    }
    snprintf(line, sizeof(line), "v%s", app->manifest.version);
    tui_put_str(sf, r, tx, r.y + 5, line, ls_ink_hue(TUI_ATTR(TUI_YELLOW, TUI_BLACK)));
    if (app->manifest.author[0]) {
        snprintf(line, sizeof(line), "by %s", app->manifest.author);
        tui_put_str(sf, r, tx, r.y + 6, line, TUI_ATTR(TUI_MAGENTA, TUI_BLACK));
    }
    snprintf(line, sizeof(line), "%lu KB on the card", (unsigned long)((app->size + 1023) / 1024));
    tui_put_str(sf, r, tx, r.y + 7, line, LS_ATTR_DIM);
    return r.y + r.h;
}

static void lines(tui_surface *sf, tui_rect a, int y, const char *const *text, int n, uint8_t at)
{
    for (int i = 0; i < n && y + i < a.y + a.h; i++)
        ls_safe_line(sf, a, y + i, text[i], at);
}

/* The warning sign, in three colours: a frame, the bar, the dot. */
static void sign(tui_surface *sf, tui_rect a, int x, int y, uint8_t c)
{
    tui_put_str(sf, a, x, y,     "   /\\   ", ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
    tui_put_str(sf, a, x, y + 1, "  /  \\  ", ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
    tui_put_str(sf, a, x, y + 2, " / || \\ ", ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
    tui_put_str(sf, a, x, y + 3, "/  ()  \\", ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
    tui_put_str(sf, a, x, y + 4, "'------'", ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
    tui_put_str(sf, a, x + 3, y + 2, "||", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, a, x + 3, y + 3, "()", ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
}

/* A plain-words hint for the reasons a load fails most often. */
static const char *hint(const char *why)
{
    if (!why || !*why) return NULL;
    /* A feature this image was built without is not fixed by updating. */
    if (strstr(why, "needs l3_")) return "Needs 3D, which this firmware image leaves out. The standard image runs it.";
    if (strstr(why, "needs ") || strstr(why, "symbol")) return "Built for newer firmware. Update LakeShark, then try again.";
    if (strstr(why, "api") || strstr(why, "API")) return "Made for a different app version. Get the current one from the store.";
    if (strstr(why, "signature")) return "The file was changed after it was signed. Install it again.";
    if (strstr(why, "PSRAM") || strstr(why, "memory")) return "Not enough free memory. Close other apps or restart.";
    if (strstr(why, "removed") || strstr(why, "restart")) return "The card changed. Restart the board to refresh the list.";
    return "Copy the app to /apps again, or install it from the store.";
}

#if LS_HAS_SLIDES
/* The question on the square glass: what it is, what it means, wrapped to the
   glass, and two keys a thumb high. */
static void square_ask(tui_surface *sf, tui_rect r, const ls_lap_info_t *app, bool crashed)
{
    const unsigned f = app ? app->manifest.flags : 0;
    const bool mic = f & LAP_CAP_MIC, rx = f & LAP_CAP_RADIO_RX, tx = f & LAP_CAP_RADIO_TX, net = f & LAP_CAP_NETWORK, svc = f & LAP_CAP_SERVICE;
    const bool granted = app && ls_lap_grant_has(app, f);
    const bool asks = app && ((f & (LAP_CAP_MIC | LS_LAP_GRANT_CAPS) && !granted) || net);
    const char *title = "NOT FROM THE STORE", *text;
    char t[256];
    if (asks) {
        const char *const what[] = {"microphone", "radios", "network", "background"};
        const bool has[] = {mic && !granted, rx && !granted, net, svc && !granted};
        int n = snprintf(t, sizeof(t), "ALLOW");
        for (int i = 0, k = 0; i < 4; i++) if (has[i]) n += snprintf(t + n, sizeof(t) - (size_t)n, "%s %s", k++ ? "," : "", what[i]);
        title = "";
        tui_put_str(sf, r, r.x, r.y, "ALLOW", ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
        tui_put_str(sf, r, r.x + 6, r.y, t + 6, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        n = 0;
        if (has[0]) n += snprintf(t + n, sizeof(t) - (size_t)n, "Records sound into its own folder. ");
        if (has[1]) n += snprintf(t + n, sizeof(t) - (size_t)n, "Tunes the radios and reads what they hear. %s ",
                                  tx ? "Sends only with TRANSMIT armed." : "Cannot transmit.");
        if (has[2]) n += snprintf(t + n, sizeof(t) - (size_t)n, "Reaches the network this board is on, until it closes. ");
        if (has[3]) snprintf(t + n, sizeof(t) - (size_t)n, "Keeps running when closed; RADIOS stops it.");
        text = t;
    } else if (crashed) {
        title = "IT STOPPED THE BOARD LAST TIME";
        text = "The board restarted while this app was drawing or reading a key.";
    } else text = "No LakeShark signature. An app runs with the whole board: the card, the screen and every value the radios publish.";
    if (title[0]) tui_put_str(sf, r, r.x, r.y, title, ls_ink(LS_INK_WARN, TUI_ATTR((crashed ? TUI_RED : TUI_YELLOW) | TUI_BRIGHT, TUI_BLACK)));
    const int by = r.y + r.h - 5;
    int y = r.y + 2;
    while (*text && y < by) {
        int n = (int)strlen(text), cut = n;
        if (n > r.w) for (cut = r.w; cut > 0 && text[cut] != ' '; cut--) { }
        if (cut <= 0) cut = r.w;
        char line[64];
        snprintf(line, sizeof(line), "%.*s", cut < 63 ? cut : 63, text);
        tui_put_str(sf, r, r.x, y++, line, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        text += cut;
        while (*text == ' ') text++;
    }
    if (asks && crashed && y < by) tui_put_str(sf, r, r.x, y, "It stopped the board last time.", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const ls_btn_t b[2] = {{asks ? "ALLOW" : crashed ? "OPEN AGAIN" : "OPEN ANYWAY", "and open", '\r', true, false, false},
                           {"BACK", "leave it closed", 0, false, false, false}};
    ls_btn_bar_square(sf, tui_rect_make(r.x, by, r.w, 4), b, 2, -1, LS_BTN_SLOT_SCREEN);
}
#endif

void ls_lap_ui_draw(tui_surface *sf, tui_rect area, const ls_lap_info_t *app,
                    const ls_lap_status_t *st, const char *error, bool crashed)
{
    s_asking = false;
    if (area.w < 30 || area.h < 18) {
        ls_safe_line(sf, area, area.y, st && st->state == LS_LAP_LOADING ? "Opening..." : (error ? error : ""), TUI_DEFAULT_ATTR);
        return;
    }
    const bool ask = st && st->state == LS_LAP_FAILED && st->needs_confirmation;
    const bool loading = st && (st->state == LS_LAP_LOADING || st->state == LS_LAP_IDLE);
    const uint8_t frame = ls_ink_hue(TUI_ATTR(ask ? TUI_YELLOW : loading ? TUI_CYAN : TUI_RED, TUI_BLACK));
    int y = card(sf, area, app, frame) + 1;
    tui_rect body = tui_rect_make(area.x + 2, y, area.w - 4, area.y + area.h - y);

    if (loading) {
        /* Real progress only: the app is being read, then checked. */
        ls_safe_line(sf, body, y, "OPENING", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        static const char *const what[] = {
            "Reading the app from the card, checking its",
            "signature and linking it to the firmware.",
        };
        lines(sf, body, y + 2, what, 2, LS_ATTR_DIM);
        return;
    }

    if (st && st->state == LS_LAP_RUNNING) {
        /* Running without a draw callback: it works in the background. */
        ls_safe_line(sf, body, y, "RUNNING", ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
        ls_safe_line(sf, body, y + 2, LS_TEXT(t_ls_lap_ui_this_app_draws_nothing, "This app draws nothing; it keeps working while"), LS_ATTR_DIM);
        ls_safe_line(sf, body, y + 3, LS_KEYS(LS_TEXT(t_ls_lap_ui_it_is_open_esc, "it is open. ESC returns to HOME."), "it is open. BACK returns to HOME."), LS_ATTR_DIM);
        return;
    }

#if LS_HAS_SLIDES
    if (ask && ls_tui_is_square()) {
        square_ask(sf, tui_rect_make(area.x + 1, y, area.w - 2, area.y + area.h - 1 - y), app, crashed);
        s_asking = true;
        return;
    }
#endif
    if (ask) {
        sign(sf, body, body.x, y, crashed ? TUI_RED | TUI_BRIGHT : TUI_YELLOW | TUI_BRIGHT);
        const int tx = body.x + 10;
        tui_rect text = tui_rect_make(tx, y, body.x + body.w - tx, 6);
        if (app && (app->manifest.flags & LAP_CAP_MIC) && !ls_lap_grant_has(app, app->manifest.flags)) {
            tui_put_str(sf,text,tx,y,"ALLOW MICROPHONE ACCESS?",ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
            const char *const why[] = {"This app can capture microphone audio", "and record it in its own SD folder.",
                "MIC ON stays visible while capture runs.", "Other declared access also applies.", "BACK denies access."};
            lines(sf,body,y+6,why,5,TUI_ATTR(TUI_WHITE,TUI_BLACK));
        } else if (app && (app->manifest.flags & LS_LAP_GRANT_CAPS) && !ls_lap_grant_has(app, app->manifest.flags)) {
            const bool send = app->manifest.flags & LAP_CAP_RADIO_TX, net = app->manifest.flags & LAP_CAP_NETWORK;
            const bool rx = app->manifest.flags & LAP_CAP_RADIO_RX, svc = app->manifest.flags & LAP_CAP_SERVICE;
            tui_put_str(sf, text, tx, y, !rx ? "ALLOW BACKGROUND SERVICE?" : "ALLOW RADIO ACCESS?",
                        ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
            if (crashed) tui_put_str(sf, text, tx, y + 1, LS_TEXT(t_ls_lap_ui_it_stopped_the_board, "It stopped the board last time"), ls_ink_hue(TUI_ATTR(TUI_RED, TUI_BLACK)));
            const char *const why[] = {
                rx ? "This app can tune the radios, read their" : "This app can keep working after you",
                rx ? "samples and audio, and hear what the" : "leave it, and post notices.",
                rx ? "decoders hear (pages, APRS, AIS, mesh)." : "RADIOS lists it, with STOP.",
                send ? "It can send on the mesh when TRANSMIT is armed."
                   : "It cannot transmit.",
                net ? "It also asks for the network, every launch."
                    : "Asked once for this version; BACK denies.",
                "It keeps running when closed; RADIOS stops it.",
            };
            lines(sf, body, y + 6, why, rx && svc ? 6 : 5, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        } else if (app && (app->manifest.flags & LAP_CAP_NETWORK)) {
            tui_put_str(sf, text, tx, y, LS_TEXT(t_ls_lap_ui_allow_network_access, "ALLOW NETWORK ACCESS?"), ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
            if (crashed) tui_put_str(sf, text, tx, y + 1, LS_TEXT(t_ls_lap_ui_it_stopped_the_board, "It stopped the board last time"), ls_ink_hue(TUI_ATTR(TUI_RED, TUI_BLACK)));
            static const char *const why[] = {
                "This app can connect to devices and servers",
                "using the network already joined in LINK.",
                "Allow only apps you trust. Permission lasts",
                "until this app closes; BACK denies access.",
            };
            lines(sf, body, y + 6, why, 4, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        } else if (crashed) {
            tui_put_str(sf, text, tx, y, LS_TEXT(t_ls_lap_ui_it_stopped_the_board_2, "IT STOPPED THE BOARD"), ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
            tui_put_str(sf, text, tx, y + 1, "LAST TIME IT RAN", ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
            static const char *const why[] = {
                "The board restarted while this app",
                "was drawing or reading a key.",
                "Open it again if you think that was",
                "a one-off; if it happens again,",
                "tell its author.",
            };
            lines(sf, body, y + 6, why, 5, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        } else {
            tui_put_str(sf, text, tx, y, "NOT FROM THE STORE", ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
            tui_put_str(sf, text, tx, y + 1, LS_TEXT(t_ls_lap_ui_no_lakeshark_signature, "no LakeShark signature"), ls_ink_hue(TUI_ATTR(TUI_YELLOW, TUI_BLACK)));
            static const char *const why[] = {
                "An app runs with the whole board: the card,",
                "the screen, every value the radios publish.",
                "Open apps from people you trust. Store apps",
                "are signed and open without this question.",
            };
            lines(sf, body, y + 6, why, 4, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
        const int bh = ls_tui_compact() ? 1 : 4, by = area.y + area.h - bh - 1;
        /* a permission question is answered with ALLOW; OPEN ANYWAY is only for an unsigned file */
        const bool asks = app && (((app->manifest.flags & (LAP_CAP_MIC | LS_LAP_GRANT_CAPS)) &&
                                   !ls_lap_grant_has(app, app->manifest.flags)) ||
                                  (app->manifest.flags & LAP_CAP_NETWORK));
        ls_btn_t b[2] = {
            { asks ? "ALLOW & OPEN" : crashed ? "OPEN AGAIN" : "OPEN ANYWAY", "ENTER", '\r', false, false, false },
            { "BACK", "ESC", 0, false, false, false },
        };
        if (ls_tui_compact()) {      /* a desk dialog's buttons: bottom right */
            const int w = ls_btn_bar_width(b, 2) + 2;
            ls_btn_bar_raised_slot(sf, tui_rect_make(area.x + area.w - w - 1, by, w, 1), b, 2, 0, LS_BTN_SLOT_SCREEN);
        } else
        ls_btn_bar_raised_slot(sf, tui_rect_make(area.x + 1, by, area.w - 2, bh), b, 2, -1, LS_BTN_SLOT_SCREEN);
        s_asking = true;
        return;
    }

    /* Failed: what happened, in the board's words and in plain ones. */
    tui_put_str(sf, body, body.x, y,     " __  __ ", ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
    tui_put_str(sf, body, body.x, y + 1, " \\ \\/ / ", ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
    tui_put_str(sf, body, body.x, y + 2, "  >  <  ", ls_ink_hue(TUI_ATTR(TUI_RED, TUI_BLACK)));
    tui_put_str(sf, body, body.x, y + 3, " /_/\\_\\ ", ls_ink_hue(TUI_ATTR(TUI_RED, TUI_BLACK)));
    tui_put_str(sf, body, body.x + 10, y, "COULD NOT OPEN", ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
    tui_rect why = tui_rect_make(body.x + 10, y + 1, body.w - 10, 2);
    tui_put_str(sf, why, why.x, y + 1, error && *error ? error : "unknown error", ls_ink_hue(TUI_ATTR(TUI_YELLOW, TUI_BLACK)));
    const char *h = hint(error);
    if (h) {
        char a[64], b2[64];
        const int w = body.w < 63 ? body.w : 63;
        int cut = (int)strlen(h) <= w ? (int)strlen(h) : w;
        while (cut > 0 && cut < (int)strlen(h) && h[cut] != ' ') cut--;
        snprintf(a, sizeof(a), "%.*s", cut, h);
        snprintf(b2, sizeof(b2), "%s", h[cut] ? h + cut + 1 : "");
        const char *const two[] = { a, b2 };
        lines(sf, body, y + 5, two, 2, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    const int bh = ls_tui_compact() ? 1 : 4, by = area.y + area.h - bh - 1;
    ls_btn_t b[1] = { { "BACK TO HOME", "ESC", 0, false, false, false } };
    if (ls_tui_compact()) {
        /* a desk window: one key, bottom right, the way a dialog has it */
        b[0].label = "BACK";
        const int w = ls_btn_bar_width(b, 1) + 2;
        ls_btn_bar_raised_slot(sf, tui_rect_make(area.x + area.w - w - 1, by, w, 1), b, 1, 0, LS_BTN_SLOT_SCREEN);
    } else
    ls_btn_bar_raised_slot(sf, tui_rect_make(area.x + 1, by, area.w - 2, bh), b, 1, -1, LS_BTN_SLOT_SCREEN);
}

ls_lap_ui_act_t ls_lap_ui_touch(int col, int row)
{
    const int hit = ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN);
    if (hit < 0) return LS_LAP_UI_NONE;
    if (!s_asking) return LS_LAP_UI_BACK;
    return hit == 0 ? LS_LAP_UI_OPEN : LS_LAP_UI_BACK;
}

ls_lap_ui_act_t ls_lap_ui_key(ls_tk_t k, char ch, const ls_lap_status_t *st)
{
    (void)ch;
    const bool ask = st && st->state == LS_LAP_FAILED && st->needs_confirmation;
    if (ask && k == LS_TK_ENTER) return LS_LAP_UI_OPEN;
    return LS_LAP_UI_NONE;   /* ESC falls through to the router: HOME */
}
