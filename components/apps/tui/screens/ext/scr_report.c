/* SEND REPORT: the sheet DIAG and SETTINGS open over themselves, and the offer after a crash.
   It says what goes up before anything does, takes an optional note from the keyboard, keeps
   location off unless asked, and flies a paper plane from the board to the hub as the bytes
   really leave. The report id comes back on the sheet. The network side is core/ls_hub.h. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_keyboard.h"
#include "../../ls_notify.h"
#include "../../ls_app.h"
#include "../../ls_netui.h"
#include "../../ls_text.h"
#include "ls_hub.h"
#include "ls_errlog.h"
#include "ls_version.h"
#include "ls_bootlog.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

enum { P_EDIT, P_SENDING, P_SENT, P_FAILED };

EXT_RAM_BSS_ATTR static struct {
    bool open, gps, bg;             /* bg: sent from the crash notice, its answer is a notice too */
    uint8_t phase;
    uint32_t seq, size;
    char note[100], id[28], why[72];
    tui_rect note_hit, gps_hit;
} R;

#define A(fg) TUI_ATTR((fg), TUI_BLACK)
#define BIG (96 * 1024)

/* A bug folded into an envelope. */
static const char *const ENV[7] = {
    ".-----------------.",
    "|\\      _ _      /|",
    "| \\   _(o o)_   / |",
    "|  \\ ( /|=|\\ ) /  |",
    "|  /'-'/ ^ \\'-'\\  |",
    "| /   '-----'   \\ |",
    "'-----------------'",
};

static const char *s_sq_kept;             /* what became of the log on a board with no way online */
static void measure(void)
{
    char *b = heap_caps_malloc(BIG, MALLOC_CAP_SPIRAM);
    R.size = b ? (uint32_t)ls_report_preview(b, BIG, R.gps) : 0;
    heap_caps_free(b);
}

void ls_report_sheet_open(void)
{
    R.open = true;
    if (R.phase != P_SENDING) R.phase = P_EDIT;
    s_sq_kept = NULL;
    measure();
}

bool ls_report_sheet_active(void) { return R.open; }

static void note_done(const char *t) { snprintf(R.note, sizeof(R.note), "%s", t); }

static void send(void)
{
    if (R.phase == P_SENDING) return;
    if (ls_report_send(R.note, R.gps)) {
        ls_hub_status_t st;
        ls_hub_status(&st);
        R.seq = st.seq;
        R.phase = P_SENDING;
        R.id[0] = R.why[0] = 0;
    } else {
        R.phase = P_FAILED;
        snprintf(R.why, sizeof(R.why), "the hub is busy, try again");
    }
}

/* The hub's answer for our job, once it has one. */
static void follow(void)
{
    ls_hub_status_t st;
    ls_hub_status(&st);
    if ((R.phase != P_SENDING && !R.bg) || st.seq == R.seq || strcmp(st.what, "report") || st.state == LS_HUB_BUSY) return;
    const bool ok = st.state == LS_HUB_OK;
    if (ok) {
        snprintf(R.id, sizeof(R.id), "%.27s", !strncmp(st.text, "sent ", 5) ? st.text + 5 : st.text);
        R.note[0] = 0;
    } else snprintf(R.why, sizeof(R.why), "%s", st.text);
    if (R.phase == P_SENDING) R.phase = ok ? P_SENT : P_FAILED;
    if (R.bg) {
        R.bg = false;
        ls_notice_t n = { .accent = ok ? TUI_GREEN : TUI_YELLOW, .screen = -1, .quiet = true };
        snprintf(n.title, sizeof(n.title), "REPORT");
        snprintf(n.body, sizeof(n.body), ok ? "Sent, thank you. Report id %s" : "Not sent: %s. DIAG > P tries again.",
                 ok ? R.id : R.why);
        ls_notify_post_quiet(&n);
    }
}

/* ---------------------------------------------------------------- draw -- */

static void draw_env(tui_surface *sf, tui_rect c, int x0, int y0)
{
    for (int y = 0; y < 7; y++)
        for (int x = 0; ENV[y][x]; x++) {
            const char ch = ENV[y][x];
            uint8_t at = A(TUI_YELLOW);
            if (y == 0 || y == 6 || x == 0 || x == 18) at = A(TUI_YELLOW | TUI_BRIGHT);
            else if (ch == 'o') at = A(TUI_RED | TUI_BRIGHT);
            else if (ch == '=') at = A(TUI_CYAN | TUI_BRIGHT);
            else if (x >= 5 && x <= 13 && y >= 1 && y <= 5) at = A(y < 3 ? TUI_GREEN | TUI_BRIGHT : TUI_GREEN);
            tui_put_char(sf, c, x0 + x, y0 + y, ch, ls_ink_hue(at));
        }
}

/* The board, the way up and the hub: the plane is where the upload is. */
static void draw_flight(tui_surface *sf, tui_rect c, int x0, int y, int w, float f)
{
    static const char *const BOARD[3] = {".--.", "|##|", "'--'"};
    static const char *const CLOUD[3] = {" .-~~-. ", "(  HUB )", " '-~~-' "};
    const bool done = R.phase == P_SENT, bad = R.phase == P_FAILED;
    for (int r = 0; r < 3; r++) {
        tui_put_str(sf, c, x0, y + r, BOARD[r], A(r == 1 ? TUI_CYAN | TUI_BRIGHT : TUI_CYAN));
        tui_put_str(sf, c, x0 + w - 8, y + r, CLOUD[r],
                    ls_ink_hue(A(done ? TUI_GREEN | TUI_BRIGHT : r == 1 ? TUI_WHITE | TUI_BRIGHT : TUI_WHITE)));
    }
    const int a = x0 + 5, n = w - 15;          /* the path's cells */
    if (n < 4) return;
    const int at = (int)(f * (float)(n - 1) + 0.5f);
    for (int i = 0; i < n; i++) {
        const bool past = R.phase != P_EDIT && (i < at || done);
        tui_put_char(sf, c, a + i, y + 1, past ? '=' : (i & 1 ? ' ' : '-'),
                     past ? ls_ink_hue(A(bad ? TUI_RED : TUI_GREEN | TUI_BRIGHT)) : ls_ink(LS_INK_RULE, LS_ATTR_FAINT));
    }
    if (!done) tui_put_char(sf, c, a + at, y + 1, bad ? 'x' : '>', ls_ink_hue(A(bad ? TUI_RED | TUI_BRIGHT : TUI_YELLOW | TUI_BRIGHT)));
    if (R.phase == P_SENDING) tui_put_char(sf, c, a + at, y, '^', A(TUI_YELLOW));   /* the wing */
}

static int buttons(ls_btn_t *b)
{
    static char kb[12];
    const bool busy = R.phase == P_SENDING;
    snprintf(kb, sizeof(kb), "%lu KB", (unsigned long)((R.size + 1023) / 1024));
    int n = 0;
    b[n++] = (ls_btn_t){.label = "S SEND", .value = R.phase == P_SENT ? "SENT" : busy ? "..." : kb, .key = 's',
                        .dim = busy || R.phase == P_SENT};
    b[n++] = (ls_btn_t){.label = "N NOTE", .value = R.note[0] ? "EDIT" : "ADD", .key = 'n', .dim = busy};
    b[n++] = (ls_btn_t){.label = "G PLACE", .value = R.gps ? "ON" : "OFF", .key = 'g', .on = R.gps, .dim = busy};
    b[n++] = (ls_btn_t){.label = "X CLOSE", .value = R.phase == P_SENT ? "DONE" : "BACK", .key = 'x'};
    return n;
}

/* ------------------------------------------------------ a square face -- */

/* What goes, what happened in your words, the way up, and SEND. A board that
   cannot get online keeps its log on the card instead. */
static tui_rect s_sq_key[2];
static char s_sq_do;
static void sq_fact(tui_surface *sf, tui_rect r, int y, const char *k, const char *v, uint8_t hue)
{
    tui_put_str(sf, r, r.x + 1, r.y + y, k, SQ_INK(TUI_CYAN));
    tui_put_str(sf, r, r.x + 12, r.y + y, v, SQ_BRIGHT(hue));
}
static void draw_square(tui_surface *sf, tui_rect a)
{
    char t[96], l[3][48];
    const tui_rect in = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h);
    const int keys = a.y + a.h - 4;
    ls_hub_status_t st;
    ls_hub_status(&st);
    ls_version_info_t v;
    ls_version_get(&v);
    snprintf(t, sizeof(t), "about %lu KB", (unsigned long)((R.size + 1023) / 1024));
    sq_rule(sf, in, a.y, "WHAT GOES", t, TUI_CYAN);
    const tui_rect f = tui_rect_make(in.x, a.y + 1, in.w, 6);
    snprintf(t, sizeof(t), "%.14s %.14s", v.version ? v.version : "?", v.board ? v.board : "");
    sq_fact(sf, f, 0, "firmware", t, TUI_WHITE);
    const uint32_t up = (uint32_t)(esp_timer_get_time() / 60000000);
    snprintf(t, sizeof(t), "%luh %02lum, %lu kB free", (unsigned long)(up / 60), (unsigned long)(up % 60),
             (unsigned long)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    sq_fact(sf, f, 1, "running", t, TUI_WHITE);
    const int ne = ls_errlog_count();
    const ls_errlog_rec_t *e = ls_errlog_newest();
    if (ne && e) snprintf(t, sizeof(t), "%d saved, last %.14s", ne, e->reason);
    else snprintf(t, sizeof(t), "nothing saved");
    sq_fact(sf, f, 2, "error log", t, ne ? TUI_YELLOW : TUI_GREEN);
    sq_fact(sf, f, 3, "boot log", "start and end of this run", TUI_WHITE);
    sq_fact(sf, f, 4, "taken out", "Wi-Fi names, keys, MAC, IP", TUI_GREEN);
    sq_fact(sf, f, 5, "place", R.gps ? sq_miles() ? "rounded to about half a mile" : "rounded to about 1 km" : "stays here", R.gps ? TUI_YELLOW : TUI_GREEN);

    snprintf(t, sizeof(t), "%d/99", (int)strlen(R.note));
    sq_rule(sf, in, a.y + 8, "WHAT HAPPENED", t, TUI_MAGENTA);
    R.note_hit = tui_rect_make(in.x, a.y + 8, in.w, 5);
    const int k = R.note[0] ? ls_wrap_text(R.note, in.w - 4, l[0], sizeof(l[0]), 3) : 0;
    for (int i = 0; i < k; i++) tui_put_str(sf, in, in.x + 1, a.y + 9 + i, l[i], SQ_BRIGHT(TUI_WHITE));
    tui_put_char(sf, in, in.x + 1 + (k ? (int)strlen(l[k - 1]) : 0), a.y + 9 + (k ? k - 1 : 0), '_', SQ_BRIGHT(TUI_MAGENTA));

    const bool gone = sq_no_wifi_module(), net = ls_hub_online(), busy = R.phase == P_SENDING;
    float done = 0;
    if (busy && !strcmp(st.what, "report") && st.total) done = (float)st.done / (float)st.total;
    if (R.phase == P_SENT) done = 1;
    if (!gone && net) draw_flight(sf, in, in.x + 1, a.y + 15, in.w - 2, done);
    else if (ne && e) {      /* what would be reported, while it cannot go */
        char when[24] = "";
        if (e->wall > 0) sq_date(when, sizeof(when), (time_t)e->wall, true);
        sq_rule(sf, in, a.y + 14, "LAST ERROR", when, TUI_YELLOW);
        const int m = ls_wrap_text(e->reason[0] ? e->reason : e->tail, in.w - 4, l[0], sizeof(l[0]), 3);
        for (int i = 0; i < m; i++) tui_put_str(sf, in, in.x + 1, a.y + 15 + i, l[i], SQ_INK(TUI_WHITE));
    }
    uint8_t hue = TUI_WHITE;
    t[0] = 0;
    if (busy) {
        hue = TUI_GREEN;
        if (st.total) snprintf(t, sizeof(t), "%lu of %lu KB sent", (unsigned long)(st.done / 1024), (unsigned long)((st.total + 1023) / 1024));
        else snprintf(t, sizeof(t), "packing it");
    } else if (R.phase == P_SENT) { hue = TUI_GREEN; snprintf(t, sizeof(t), "sent, its id is %s", R.id); }
    else if (gone || !net) { hue = TUI_YELLOW; snprintf(t, sizeof(t), gone ? "NO WI-FI ADD-ON" : "NO WI-FI"); }
    else if (R.phase == P_FAILED) { hue = TUI_RED; snprintf(t, sizeof(t), "not sent: %.30s", R.why); }
    tui_put_str(sf, in, in.x + (in.w - (int)strlen(t)) / 2, a.y + 19, t, SQ_BRIGHT(hue));

    s_sq_key[0] = tui_rect_make(a.x + 1, keys, 27, 4);
    s_sq_key[1] = tui_rect_make(a.x + 29, keys, a.w - 30, 4);
    s_sq_do = gone ? 'k' : !net ? 'w' : R.phase == P_SENT ? 'x' : 's';
    if (gone) sq_key(sf, a, s_sq_key[0], "KEEP THE LOG", s_sq_kept ? s_sq_kept : "on the card", TUI_CYAN, false);
    else if (!net) sq_key(sf, a, s_sq_key[0], "WI-FI", "join a network", TUI_YELLOW, false);
    else if (R.phase == P_SENT) sq_key(sf, a, s_sq_key[0], "DONE", "thank you", TUI_GREEN, false);
    else sq_key(sf, a, s_sq_key[0], "SEND", busy ? "on its way" : R.phase == P_FAILED ? "once more" : "to the team", TUI_GREEN, busy);
    sq_key(sf, a, s_sq_key[1], "PLACE", R.gps ? "goes too" : "stays here", R.gps ? TUI_YELLOW : TUI_CYAN, R.gps);
}

void ls_report_sheet_draw(tui_surface *sf, tui_rect area)
{
    follow();
    tui_fill(sf, area, ' ', TUI_DEFAULT_ATTR);
    if (ls_tui_is_square()) { draw_square(sf, area); return; }
    ls_hub_status_t st;
    ls_hub_status(&st);
    ls_btn_t btn[4];
    const int nb = buttons(btn);
    const int bar_h = ls_btn_raised_height(area, nb);
    const tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    /* sideways: what goes on the left, the note and the flight beside it */
    const bool wide = area.w >= 96;
    int cw = wide ? area.w / 2 - 2 : area.w > 66 ? 66 : area.w, x0 = wide ? area.x : area.x + (area.w - cw) / 2;
    tui_rect c = tui_rect_make(x0, area.y, cw, bar.y - area.y);
    const int bottom = bar.y - 1;
    char t[96];
    int y = area.y;

    /* the envelope and what this is */
    const bool art = (area.h >= 44 || (wide && area.h >= 24)) && cw >= 44;
    if (art) {
        draw_env(sf, c, x0 + 1, y);
        const tui_rect r = tui_rect_make(x0 + 22, y, cw - 22, 7);
        tui_put_str(sf, r, r.x, y + 1, "SEND A REPORT", ls_ink(LS_INK_STRONG, A(TUI_WHITE | TUI_BRIGHT)));
        tui_put_str(sf, r, r.x, y + 2, "to the LakeShark team", ls_ink(LS_INK_ACCENT, A(TUI_CYAN | TUI_BRIGHT)));
        y += 8;
    } else {
        tui_put_str(sf, c, x0 + 1, y++, "SEND A REPORT to the LakeShark team", ls_ink(LS_INK_STRONG, A(TUI_WHITE | TUI_BRIGHT)));
        y++;
    }

    /* what goes */
    tui_hline(sf, c, x0, y, cw, '-', ls_ink(LS_INK_RULE, LS_ATTR_FAINT));
    tui_put_str(sf, c, x0 + 2, y++, " WHAT GOES ", ls_ink(LS_INK_ACCENT, A(TUI_CYAN | TUI_BRIGHT)));
    const tui_rect kv = tui_rect_make(x0 + 1, y, cw - 2, 8);
    ls_version_info_t v;
    ls_version_get(&v);
    snprintf(t, sizeof(t), "%.20s %.16s", v.version ? v.version : "?", v.board ? v.board : "");
    ls_kv(sf, kv, 0, "firmware", t, A(TUI_WHITE | TUI_BRIGHT));
    const uint32_t up = (uint32_t)(esp_timer_get_time() / 60000000);
    snprintf(t, sizeof(t), "%luh %02lum, %luK free", (unsigned long)(up / 60), (unsigned long)(up % 60),
             (unsigned long)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    ls_kv(sf, kv, 1, "running", t, A(TUI_WHITE));
    const int ne = ls_errlog_count();
    const ls_errlog_rec_t *e = ls_errlog_newest();
    if (ne && e) snprintf(t, sizeof(t), "%d saved, last %.18s", ne, e->reason);
    else snprintf(t, sizeof(t), "nothing saved");
    ls_kv(sf, kv, 2, "error log", t, ls_ink_hue(A(ne ? TUI_YELLOW | TUI_BRIGHT : TUI_GREEN)));
    ls_kv(sf, kv, 3, "boot log", "start and end of this run", A(TUI_WHITE));
    ls_kv(sf, kv, 4, "taken out", "Wi-Fi names, keys, MAC, IP", ls_ink_hue(A(TUI_GREEN)));
    ls_kv(sf, kv, 5, "location", R.gps ? "rounded to about 1 km" : "not sent", ls_ink_hue(A(R.gps ? TUI_YELLOW | TUI_BRIGHT : TUI_GREEN)));
    snprintf(t, sizeof(t), "about %lu KB", (unsigned long)((R.size + 1023) / 1024));
    ls_kv(sf, kv, 6, "size", t, LS_ATTR_DIM);
    R.gps_hit = tui_rect_make(x0, kv.y + 5, cw, 2);
    y += 7;
    /* the newest saved errors themselves, when there is room to show them */
    for (int i = 0; i < ne && i < (wide ? 6 : 3) && (wide ? y < bottom : area.h >= 50); i++) {
        ls_errlog_rec_t r;
        char when[32];
        if (!ls_errlog_get(i, &r)) break;
        ls_errlog_when(&r, when, sizeof(when));
        snprintf(t, sizeof(t), "%.11s  %.30s", r.wall > 0 ? when + 5 : "no clock", r.reason);
        tui_put_str(sf, c, x0 + 15, y++, t, ls_ink_hue(A(TUI_YELLOW)));
    }
    y++;
    if (wide) { x0 += cw + 3; cw = area.w - cw - 3; c = tui_rect_make(x0, area.y, cw, bar.y - area.y); y = area.y; }

    /* the note: three lines, tap to type */
    if (y + 5 < bottom - 6) {
        const tui_rect nr = tui_rect_make(x0, y, cw, 5);
        snprintf(t, sizeof(t), "%d/99", (int)strlen(R.note));
        ls_panel_box(sf, nr, "NOTE", TUI_MAGENTA);
        tui_put_str(sf, nr, nr.x + nr.w - 2 - (int)strlen(t), nr.y + 4, t, LS_ATTR_FAINT);
        char lines[3][72];
        const int ww = cw - 4 < 71 ? cw - 4 : 71;
        const int k = R.note[0] ? ls_wrap_text(R.note, ww, lines[0], sizeof(lines[0]), 3) : 0;
        if (!k) tui_put_str(sf, nr, nr.x + 2, nr.y + 1, "What were you doing?", LS_ATTR_FAINT);
        for (int i = 0; i < k; i++) tui_put_str(sf, nr, nr.x + 2, nr.y + 1 + i, lines[i], ls_ink(LS_INK_TEXT, A(TUI_WHITE | TUI_BRIGHT)));
        R.note_hit = nr;
        y += 6;
    } else R.note_hit = tui_rect_make(0, -1, 0, 0);

    /* the flight, then what came of it, down by the buttons that start it */
    const int room = bottom - y - 7;
    if (room > 0) y += room;
    float f = 0;
    if (R.phase == P_SENDING && !strcmp(st.what, "report") && st.total) f = (float)st.done / (float)st.total;
    if (R.phase == P_SENT) f = 1;
    if (y + 3 <= bottom) draw_flight(sf, c, x0 + 1, y, cw - 2, f);
    y += 4;
    const tui_rect sr = tui_rect_make(x0 + 1, y, cw - 2, bottom - y);
    switch (R.phase) {
    case P_SENDING:
        if (st.total) snprintf(t, sizeof(t), "sending %lu / %lu KB", (unsigned long)(st.done / 1024), (unsigned long)((st.total + 1023) / 1024));
        else snprintf(t, sizeof(t), "packing the report...");
        tui_put_str(sf, sr, sr.x, y, t, ls_ink_hue(A(TUI_GREEN | TUI_BRIGHT)));
        break;
    case P_SENT:
        tui_put_str(sf, sr, sr.x, y, "SENT  report id", ls_ink_hue(A(TUI_GREEN | TUI_BRIGHT)));
        tui_put_str(sf, sr, sr.x + 16, y, R.id, ls_ink(LS_INK_STRONG, A(TUI_WHITE | TUI_BRIGHT)));
        break;
    case P_FAILED:
        snprintf(t, sizeof(t), "Not sent: %s", R.why);
        tui_put_str(sf, sr, sr.x, y, t, ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)));
        break;
    default:
        if (!ls_hub_online()) tui_put_str(sf, sr, sr.x, y, "NO WI-FI", ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)));
        else tui_put_str(sf, sr, sr.x, y, "NOTHING SENT YET", A(TUI_CYAN));
        break;
    }
    ls_btn_bar_raised_row(sf, bar, btn, nb, -1);
}

/* --------------------------------------------------------------- input -- */

static bool act(char k)
{
    const bool busy = R.phase == P_SENDING;
    switch (k) {
    case 's': case '\r': if (R.phase != P_SENT) send(); return true;
    case 'n': if (!busy) ls_keyboard_open_plain("NOTE FOR THE REPORT", R.note, (int)sizeof(R.note) - 1, note_done); return true;
    case 'g': if (!busy) { R.gps = !R.gps; measure(); } return true;
    case 'x': R.open = false; if (R.phase == P_SENT) R.phase = P_EDIT; return true;
    default: return false;
    }
}

bool ls_report_sheet_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) return act('x');
    if (k == LS_TK_ENTER) return act('\r');
    if (k == LS_TK_CHAR) act((char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch));
    return true;                        /* the page underneath is not on the glass */
}

bool ls_report_sheet_touch(int col, int row)
{
    if (ls_tui_is_square()) {
        if (tui_rect_contains(R.note_hit, col, row)) return act('n');
        if (tui_rect_contains(s_sq_key[1], col, row)) return act('g');
        if (!tui_rect_contains(s_sq_key[0], col, row)) return true;
        if (s_sq_do == 'k') s_sq_kept = ls_bootlog_save(LS_BOOTLOG_DIR) ? "saved as " LS_BOOTLOG_FILE : "no card to keep it on";
        else if (s_sq_do == 'w') ls_app_open_id("link");
        else act(s_sq_do);
        return true;
    }
    ls_btn_t btn[4];
    const int nb = buttons(btn);
    const int b = ls_btn_hit(col, row);
    if (b >= 0 && b < nb) return act(btn[b].key);
    if (tui_rect_contains(R.note_hit, col, row)) return act('n');
    if (tui_rect_contains(R.gps_hit, col, row)) return act('g');
    return true;
}

/* ------------------------------------------- after a crash, at boot -- */

static void offer_act(uint32_t item, int a)
{
    (void)item;
    if (a == 1) { ls_report_offer_done(); return; }            /* NOT NOW: asked and answered */
    if (a == 0) {                                               /* SEND: as it is, answer as a notice */
        ls_report_offer_done();
        if (ls_report_send("sent from the restart notice", false)) {
            ls_hub_status_t st;
            ls_hub_status(&st);
            R.seq = st.seq;
            R.bg = true;
        }
        return;
    }
    const ls_app_t *d = ls_app_by_id("diag");                   /* the notice itself: the sheet, to look first */
    const int i = d ? ls_tui_screen_index_of(d->screen) : -1;
    if (i >= 0) ls_tui_screen_show(i);
    ls_report_offer_done();
    ls_report_sheet_open();
}

void ls_netui_tick(void)
{
    static bool asked;
    extern void ls_chat_tile_tick(void);
    if (R.bg) follow();
    ls_chat_tile_tick();
    if (asked || esp_timer_get_time() < 8000000) return;       /* HOME first, then the question */
    if (ls_tui_is_square()) {                                  /* it would lie on an app's keys: wait for HOME */
        const ls_app_t *now = ls_app_current();
        if (!now || strcmp(now->id, "home")) return;
    }
    asked = true;
    if (!ls_report_offer_pending()) return;
    ls_notice_t n = { .accent = TUI_YELLOW, .screen = -1, .steady = true, .activate = offer_act };
    const ls_errlog_rec_t *e = ls_errlog_newest();
    if (e && (!strcmp(e->reason, "brownout") || !strcmp(e->reason, "power glitch"))) {
        snprintf(n.title, sizeof(n.title), "POWER DROPPED");
        snprintf(n.body, sizeof(n.body), "Power dropped. Check the cable and what is plugged in. Send a report?");
    } else {
        snprintf(n.title, sizeof(n.title), "AFTER A CRASH");
        snprintf(n.body, sizeof(n.body), "LakeShark restarted after a crash. Send the report so it gets fixed?");
    }
    snprintf(n.actions[0], sizeof(n.actions[0]), "SEND");
    snprintf(n.actions[1], sizeof(n.actions[1]), "NOT NOW");
    ls_notify_post(&n);
}

/* ------------------------------------------------------ on HOME -- */

#include "../../ls_icons.h"
#include "../../ls_app_docs.h"

static bool netui_probe(ls_notice_t *out) { (void)out; ls_netui_tick(); return false; }

void ls_netui_register(void)
{
    extern const ls_tui_screen_t ls_scr_chat;
    extern const char *ls_chat_tile_line(void);
    const ls_app_t app = { .id = "chat", .name = "CHAT", .sub = ls_chat_tile_line(),
        .hue = TUI_MAGENTA, .cat = LS_APP_EXTRA, .icon = LS_ICON_CHAT,
        .screen = &ls_scr_chat, .doc = &ls_doc_chat };
    ls_app_register(&app);
    ls_notify_add_probe(netui_probe);
}
