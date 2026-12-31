/* BOOT LOG: what this boot logged from its first line, and the boot before
   (from the SD card), to read and to send. A board that came up with a
   black screen leaves its log on the card; the next boot shows it here.
   Errors red, warnings yellow; the strip on the right is the whole log,
   marked where the errors and warnings are. Nothing moves unless the log
   grew. All of this screen's state is in PSRAM. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_picker.h"
#include "../../ls_drag_scroll.h"
#include "../../desk/ls_desk_host.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_bootlog.h"
#include "../../ls_slide.h"
#include "../../ls_text.h"
#include "scr_sq_kit.h"

#define LINES_MAX 4096
#define GUTTER 5

EXT_RAM_BSS_ATTR static struct {
    int tab;                            /* 0 this boot, 1 the boot before */
    int top, col, rows;
    int hit;                            /* the line E NEXT last found, -1 none */
    int n, n_err, n_warn;
    size_t len;
    uint32_t seen_seq;
    int64_t read_us;
    int pc_id;                          /* a save on the PC under way */
    char msg[72];
    uint8_t msg_attr;
    ls_drag_scroll_t drag;
    tui_rect body;
    uint16_t line[LINES_MAX];
    char lvl[LINES_MAX];
    char text[LS_BOOTLOG_TEXT_MAX + 1];
} S;

static void say(const char *text, uint8_t hue)
{
    snprintf(S.msg, sizeof(S.msg), "%s", text);
    S.msg_attr = ls_ink_hue(TUI_ATTR(hue, TUI_BLACK));
}

/* 'E' 'W' 'I' 'D' 'V' for a log line, 'H' for the lines this firmware puts
   on top, 'M' for a note about lines left out, 0 for anything else. */
static char level_of(const char *l)
{
    if (l[0] && l[1] == ' ' && l[2] == '(' && strchr("EWIDV", l[0])) return l[0];
    if (!strncmp(l, "reset: ", 7)) return l[7] >= 'A' && l[7] <= 'Z' ? 'E' : 'H';
    if (!strncmp(l, "LakeShark", 9)) return 'H';
    if (!strncmp(l, "... ", 4) || l[0] == '(') return 'M';
    return 0;
}

/* Cuts S.text into lines in place. Running it again is harmless. */
static void index_text(void)
{
    S.n = S.n_err = S.n_warn = 0;
    size_t i = 0;
    while (i < S.len && S.n < LINES_MAX) {
        size_t j = i;
        for (; j < S.len && S.text[j] != '\n' && S.text[j]; j++) {
            const unsigned char c = (unsigned char)S.text[j];
            if (c < 0x20) S.text[j] = ' ';
            else if (c >= 0x7f) S.text[j] = '?';
        }
        S.text[j] = '\0';
        S.line[S.n] = (uint16_t)i;
        const char lv = level_of(S.text + i);
        S.lvl[S.n] = lv;
        if (lv == 'E') S.n_err++;
        if (lv == 'W') S.n_warn++;
        S.n++;
        i = j + 1;
    }
}

static int last_top(void) { return S.n > S.rows ? S.n - S.rows : 0; }

static void clamp(void)
{
    if (S.top > last_top()) S.top = last_top();
    if (S.top < 0) S.top = 0;
    if (S.col < 0) S.col = 0;
    if (S.col > 200) S.col = 200;
}

static void load(bool to_end)
{
    if (S.tab == 0) {
        S.seen_seq = ls_bootlog_seq();
        S.len = ls_bootlog_text(S.text, sizeof(S.text));
    } else {
        S.len = ls_bootlog_load(LS_BOOTLOG_DIR, true, S.text, sizeof(S.text));
    }
    S.read_us = esp_timer_get_time();
    index_text();
    if (S.hit >= S.n) S.hit = -1;
    if (to_end) S.top = last_top();
    clamp();
}

static void set_tab(int tab)
{
    if (tab == S.tab) return;
    S.tab = tab;
    S.top = S.col = 0;
    S.hit = -1;
    S.msg[0] = '\0';
    load(false);
}

static void enter(void)
{
    if (S.rows < 1) S.rows = 10;
    S.msg[0] = '\0';
    S.hit = -1;
    load(false);
}

static void pc_drop(void)
{
    if (!S.pc_id) return;
    ls_desk_host_cancel(S.pc_id);
    ls_desk_host_status(S.pc_id, 1);
    S.pc_id = 0;
}

static void leave(void) { pc_drop(); }

static bool pc_can_save(void) { return (ls_desk_host_features(NULL) & LS_DESK_SAVE) != 0; }

static void save_pc(void)
{
    if (!S.len) { say("Nothing to save.", TUI_YELLOW | TUI_BRIGHT); return; }
    pc_drop();
    const int id = ls_desk_host_begin(LS_DESK_SAVE, S.tab ? LS_BOOTLOG_PREV : LS_BOOTLOG_FILE);
    if (id <= 0) { say("The PC window cannot save right now.", TUI_YELLOW | TUI_BRIGHT); return; }
    for (size_t k = 0; k < S.len; k++) if (!S.text[k]) S.text[k] = '\n';
    const int e = ls_desk_host_payload(id, S.text, S.len);
    index_text();
    S.pc_id = id;
    if (e) { pc_drop(); say("Could not hand the log to the PC.", TUI_RED | TUI_BRIGHT); return; }
    say("Pick where to save it on the PC...", TUI_CYAN | TUI_BRIGHT);
}

static void save_card(void)
{
    if (S.tab) {
        say(S.len ? "Already on the card: lakeshark/" LS_BOOTLOG_PREV : "No SD card, or no log of the boot before.",
            S.len ? TUI_CYAN | TUI_BRIGHT : TUI_YELLOW | TUI_BRIGHT);
        return;
    }
    if (ls_bootlog_save(LS_BOOTLOG_DIR)) say("Saved to the card: lakeshark/" LS_BOOTLOG_FILE, TUI_GREEN | TUI_BRIGHT);
    else say("Not saved: no SD card?", TUI_RED | TUI_BRIGHT);
}

/* From the line it found last, not from the top: near the end the top is
   held at the last page, and searching from there found the same line for
   ever. The line found is lit, so a log that fits one page shows it too. */
static void next_problem(void)
{
    const int from = S.hit >= 0 && S.hit < S.n ? S.hit : S.top - 1;
    for (int k = 1; k <= S.n; k++) {
        const int i = ((from + k) % S.n + S.n) % S.n;
        if (S.lvl[i] == 'E' || S.lvl[i] == 'W') {
            S.hit = i;
            if (i < S.top || i >= S.top + S.rows) S.top = i;
            clamp();
            char m[48];
            snprintf(m, sizeof(m), "%s on line %d of %d", S.lvl[i] == 'E' ? "Error" : "Warning", i + 1, S.n);
            say(m, S.lvl[i] == 'E' ? TUI_RED | TUI_BRIGHT : TUI_YELLOW | TUI_BRIGHT);
            return;
        }
    }
    say("No errors or warnings in this log.", TUI_GREEN | TUI_BRIGHT);
}

static void log_option(int i)
{
    switch (i) {
    case 0: set_tab(!S.tab); break;
    case 1: next_problem(); break;
    case 2: save_card(); break;
    case 3: if (pc_can_save()) save_pc(); break;
    }
}

static void log_step(int i, int dir)
{
    set_tab(dir > 0);
    ls_picker_set_detail(i, S.tab ? "BEFORE" : "THIS ONE");
}

static void log_options(void)
{
    ls_picker_open("BOOT LOG", log_option);
    ls_picker_add("BOOT", S.tab ? "BEFORE" : "THIS ONE");
    ls_picker_stepper(0, log_step);
    ls_picker_add("NEXT WARNING", "Error or warning"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("SAVE TO CARD", NULL); ls_picker_as(LS_PICK_DO);
    if (pc_can_save()) { ls_picker_add("SAVE TO PC", NULL); ls_picker_as(LS_PICK_DO); }
}

static bool act(char key)
{
    switch (key) {
    case 'o': log_options(); return true;
    case 't': set_tab(!S.tab); return true;
    case 'b': set_tab(1); return true;
    case 'c': set_tab(0); return true;
    case 'e': next_problem(); return true;
    case 's': save_card(); return true;
    case 'p': if (pc_can_save()) save_pc(); return true;
    default:  return false;
    }
}

/* ---------------------------------------------------------------- draw -- */

static uint8_t line_attr(char lv)
{
    switch (lv) {
    case 'E': return ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    case 'W': return ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    case 'H': return TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    case 'M': return TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK);
    case 'D': case 'V': return LS_ATTR_DIM;
    case 'I': return ls_ink_hue(TUI_ATTR(TUI_GREEN, TUI_BLACK));
    default:  return TUI_ATTR(TUI_WHITE, TUI_BLACK);
    }
}

static void draw_head(tui_surface *sf, tui_rect r)
{
    static const char *const NAME[2] = {" THIS BOOT ", " THE BOOT BEFORE "};
    tui_fill(sf, r, ' ', LS_ATTR_DIM);
    int x = r.x;
    for (int t = 0; t < 2; t++) {
        const bool sel = t == S.tab;
        tui_put_char(sf, r, x, r.y, sel ? '[' : ' ', TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, x + 1, r.y, NAME[t],
                    sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)) : TUI_ATTR(TUI_CYAN, TUI_BLACK));
        const int w = (int)strlen(NAME[t]) + 2;
        tui_put_char(sf, r, x + w - 1, r.y, sel ? ']' : ' ', TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        x += w;
    }
    char t[48];
    int k = snprintf(t, sizeof(t), "%d line%s", S.n, S.n == 1 ? "" : "s");
    int rx = r.x + r.w - k - 1;
    if (rx > x) tui_put_str(sf, r, rx, r.y, t, LS_ATTR_DIM);
    k = snprintf(t, sizeof(t), "W %d", S.n_warn);
    rx -= k + 2;
    if (rx > x) tui_put_str(sf, r, rx, r.y, t, S.n_warn ? line_attr('W') : LS_ATTR_FAINT);
    k = snprintf(t, sizeof(t), "E %d", S.n_err);
    rx -= k + 2;
    if (rx > x) tui_put_str(sf, r, rx, r.y, t, S.n_err ? line_attr('E') : LS_ATTR_FAINT);
}

/* The whole log in one column: a row per slice of it, '!' where the slice
   holds an error, '*' a warning; the rows on screen are the lit ones. */
static void draw_strip(tui_surface *sf, tui_rect r)
{
    for (int y = 0; y < r.h; y++) {
        const int a = (int)((long)y * S.n / r.h), b = (int)((long)(y + 1) * S.n / r.h);
        char worst = 0;
        for (int i = a; i < b && worst != 'E'; i++)
            if (S.lvl[i] == 'E' || S.lvl[i] == 'W') worst = S.lvl[i];
        const bool in_view = S.n > 0 && a < S.top + S.rows && (b > S.top || a == S.top);
        const uint8_t bg = in_view && !ls_tui_is_square() ? TUI_BLUE : TUI_BLACK;
        const uint8_t fg = worst == 'E' ? (TUI_RED | TUI_BRIGHT) : worst == 'W' ? (TUI_YELLOW | TUI_BRIGHT)
                         : in_view ? (TUI_WHITE | TUI_BRIGHT) : LS_FAINT_FG;
        tui_put_char(sf, r, r.x, r.y + y, worst == 'E' ? '!' : worst == 'W' ? '*' : in_view ? '|' : ':',
                     TUI_ATTR(fg, bg));
    }
}

/* ------------------------------------------------------ a square face -- */

/* The log without its brackets. A touched line opens where it stands, whole
   and with the rows it needs; the errors are one key apart. */
#define OPEN_ROWS 6
static tui_rect s_sq_key[2], s_sq_tab[2];
static int16_t s_sq_line[48];           /* which line a row of the glass shows */
static void sq_first_problem(void)
{
    if (S.hit >= 0) return;
    int warn = -1;
    for (int i = 0; i < S.n; i++) {
        if (S.lvl[i] == 'E') { S.hit = i; return; }
        if (S.lvl[i] == 'W' && warn < 0) warn = i;
    }
    S.hit = warn;
}
/* "I (1310) codec: x" is 1.31 s and "codec: x". */
static const char *sq_said(int i, char *at, size_t cap)
{
    const char *s = S.text + S.line[i], *end = strchr(s, ')');
    at[0] = 0;
    if (!s[0] || s[1] != ' ' || s[2] != '(' || !end) return s;
    unsigned long ms = 0;
    sscanf(s + 3, "%lu", &ms);
    snprintf(at, cap, "%6.2f", ms / 1000.0);
    return end + 1 + (end[1] == ' ');
}
static void draw_square(tui_surface *sf, tui_rect a)
{
    char t[64], l[OPEN_ROWS][64], at[12];
    static const char *const BOOT[2] = {"THIS BOOT", "THE ONE BEFORE"};
    snprintf(t, sizeof(t), "%d lines", S.n);
    sq_tabs(sf, a, BOOT, 2, S.tab, t, s_sq_tab);
    const int keys = a.y + a.h - 4;
    if (S.n_err + S.n_warn) snprintf(t, sizeof(t), "%d bad, %d warnings", S.n_err, S.n_warn);
    else snprintf(t, sizeof(t), S.n ? "nothing went wrong" : "nothing to read");
    s_sq_key[0] = sq_footer_key(sf, a, 0, S.n ? 2 : 1, S.n ? "NEXT PROBLEM" : "THIS BOOT", S.n ? t : "what it has said so far", S.n_err ? TUI_RED : S.n_warn ? TUI_YELLOW : TUI_GREEN, false);
    s_sq_key[1] = !S.n ? (tui_rect){0} : sq_footer_key(sf, a, 1, 2, "SAVE", S.tab ? "on the card" : !S.msg[0] ? "to the card" : (S.msg_attr & 7) == TUI_RED ? "no card" : "saved", TUI_CYAN, false);
    S.body = tui_rect_make(a.x + 1, a.y + SQ_TAB_ROWS, a.w - 3, keys - a.y - SQ_TAB_ROWS - 1);
    sq_first_problem();
    int open = 0;
    if (S.hit >= 0 && S.hit < S.n) {
        const char *s = sq_said(S.hit, at, sizeof(at));
        open = ls_wrap_text(s, S.body.w - (at[0] ? 9 : 2), l[0], sizeof(l[0]), OPEN_ROWS);
        if (open < 1) open = 1;
    }
    S.rows = S.body.h - (open > 1 ? open - 1 : 0);
    ls_drag_scroll(&S.drag, S.body, 1, &S.top, S.n, S.rows);
    clamp();
    for (int r = 0; r < (int)(sizeof(s_sq_line) / sizeof(s_sq_line[0])); r++) s_sq_line[r] = -1;
    if (!S.n) {
        const char *why = S.tab ? "no log of it on the card" : "nothing logged yet";
        tui_put_str(sf, a, a.x + (a.w - (int)strlen(why)) / 2, a.y + 8, why, SQ_INK(TUI_WHITE));
        return;
    }
    for (int i = S.top, r = 0; i < S.n && r < S.body.h; i++) {
        const char *s = sq_said(i, at, sizeof(at));
        const bool on = i == S.hit;
        const int tx = S.body.x + 1 + (at[0] ? 7 : 0), w = S.body.x + S.body.w - tx;
        tui_put_str(sf, S.body, S.body.x + 1, S.body.y + r, at, LS_ATTR_DIM);
        if (!on) {
            tui_put_str(sf, S.body, tx, S.body.y + r, s, line_attr(S.lvl[i]));
            if ((int)strlen(s) > w) tui_put_char(sf, S.body, tx + w - 1, S.body.y + r, '>', LS_ATTR_DIM);
        }
        for (int k = 0; k < (on ? open : 1) && r < S.body.h; k++, r++) {
            if (r < (int)(sizeof(s_sq_line) / sizeof(s_sq_line[0]))) s_sq_line[r] = (int16_t)i;
            if (!on) continue;
            tui_put_str(sf, S.body, tx, S.body.y + r, l[k], SQ_BRIGHT(TUI_WHITE));
            tui_put_char(sf, S.body, S.body.x, S.body.y + r, '|', line_attr(S.lvl[i]));
        }
    }
    draw_strip(sf, tui_rect_make(a.x + a.w - 2, S.body.y, 1, S.body.h));
}
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx) return false;
    set_tab(!S.tab);
    return true;
}
static bool sq_touch(int col, int row)
{
    for (int i = 0; i < 2; i++) if (tui_rect_contains(s_sq_tab[i], col, row)) { set_tab(i); return true; }
    if (tui_rect_contains(s_sq_key[0], col, row)) { if (S.n) next_problem(); else if (S.tab) set_tab(0); else load(false); }
    else if (tui_rect_contains(s_sq_key[1], col, row)) save_card();
    else if (tui_rect_contains(S.body, col, row)) {
        const int r = row - S.body.y;
        if (r < (int)(sizeof(s_sq_line) / sizeof(s_sq_line[0])) && s_sq_line[r] >= 0) S.hit = s_sq_line[r];
    }
    return true;
}

/* The boot before is on the card already, under its own name. */
#define SEND_HINT (S.tab ? "Send: attach " LS_BOOTLOG_PREV " to a GitHub issue." \
                         : "Send: SAVE, attach " LS_BOOTLOG_FILE " to a GitHub issue.")

static void draw(tui_surface *sf, tui_rect area)
{
    /* this boot's log is live: read it again when it grew, at most twice a second */
    if (S.tab == 0 && ls_bootlog_seq() != S.seen_seq && esp_timer_get_time() - S.read_us > 500000)
        load(S.top >= last_top());
    if (S.pc_id) {
        const int r = ls_desk_host_status(S.pc_id, 1);
        if (r) {
            S.pc_id = 0;
            if (r == 1) say("Saved on the PC. Attach the file to a GitHub issue.", TUI_GREEN | TUI_BRIGHT);
            else say("Not saved on the PC.", TUI_YELLOW | TUI_BRIGHT);
        }
    }

    if (ls_tui_is_square()) { draw_square(sf, area); return; }
    const ls_btn_t boots[] = {
        {.label = "THIS ONE", .key = 'c', .on = S.tab == 0},
        {.label = "BEFORE", .key = 'b', .on = S.tab == 1},
    };
    const tui_rect bar = tui_rect_make(area.x, area.y + area.h - 3, area.w, 3);
    const tui_rect msg = tui_rect_make(area.x, bar.y - 1, area.w, 1);
    const tui_rect head = tui_rect_make(area.x, area.y, area.w, 1);
    const tui_rect body = tui_rect_make(area.x, area.y + 1, area.w - 1, area.h - 5);
    const tui_rect strip = tui_rect_make(area.x + area.w - 1, body.y, 1, body.h);
    S.body = body;
    S.rows = body.h > 0 ? body.h : 1;
    ls_drag_scroll(&S.drag, body, 1, &S.top, S.n, S.rows);
    clamp();

    draw_head(sf, head);
    tui_fill(sf, body, ' ', TUI_DEFAULT_ATTR);
    if (!S.n) {
        if (S.tab)
            ls_panel_notice(sf, body, "THE BOOT BEFORE", "No log of it on the SD card.",
                            "With a card in, every boot leaves one.");
        else
            ls_panel_notice(sf, body, "THIS BOOT", "Nothing logged yet.", "");
    } else {
        const int gut = body.w >= 70 ? GUTTER : 0;
        const tui_rect text = tui_rect_make(body.x + gut, body.y, body.w - gut, body.h);
        for (int r = 0; r < S.rows && S.top + r < S.n; r++) {
            const int i = S.top + r;
            if (gut) {
                char num[12];
                snprintf(num, sizeof(num), "%4d", i + 1);
                tui_put_str(sf, body, body.x, body.y + r, num, TUI_ATTR(TUI_CYAN, TUI_BLACK));
            }
            const char *l = S.text + S.line[i];
            if (i == S.hit) tui_fill(sf, tui_rect_make(text.x, text.y + r, text.w, 1), ' ', TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
            const int n = (int)strlen(l);
            if (n > S.col)
                tui_put_str(sf, text, text.x, text.y + r, l + S.col,
                            i == S.hit ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : line_attr(S.lvl[i]));
            else if (S.col && *l) tui_put_char(sf, text, text.x, text.y + r, '<', LS_ATTR_FAINT);
            /* more of it off the right edge: RIGHT slides over */
            if (n - S.col > text.w) tui_put_char(sf, text, text.x + text.w - 1, text.y + r, '>', LS_ATTR_FAINT);
        }
    }
    draw_strip(sf, strip);

    tui_fill(sf, msg, ' ', LS_ATTR_DIM);
    if (S.msg[0]) ls_safe_line(sf, msg, msg.y, S.msg, S.msg_attr);
    else ls_safe_line(sf, msg, msg.y, SEND_HINT, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    ls_btn_bar_grid_slot(sf, bar, boots, 2, -1, LS_BTN_SLOT_SCREEN, 1, NULL);
}

/* --------------------------------------------------------------- input -- */

static bool key(ls_tk_t k, char ch)
{
    switch (k) {
    case LS_TK_UP:         S.top--; break;
    case LS_TK_DOWN:       S.top++; break;
    case LS_TK_WHEEL_UP:   S.top -= 3; break;
    case LS_TK_WHEEL_DOWN: S.top += 3; break;
    case LS_TK_PGUP:       S.top -= S.rows - 1; break;
    case LS_TK_PGDN:       S.top += S.rows - 1; break;
    case LS_TK_HOME:       S.top = 0; S.col = 0; break;
    case LS_TK_END:        S.top = last_top(); break;
    case LS_TK_LEFT:       S.col -= 8; break;
    case LS_TK_RIGHT:      S.col += 8; break;
    case LS_TK_TAB:        set_tab(!S.tab); return true;
    case LS_TK_CHAR:
        if (ch == '1' || ch == '2') { set_tab(ch - '1'); return true; }
        if (ch == ' ') { S.top += S.rows - 1; break; }
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        return act(ch);
    default:
        return false;
    }
    clamp();
    return true;
}

static bool touch(int col, int row)
{
    if (ls_drag_scroll_tap_is_lift(&S.drag)) return true;
    if (ls_tui_is_square()) return sq_touch(col, row);
    const int button = ls_btn_hit(col, row);
    if (button < 0 || button > 1) return false;
    set_tab(button);
    return true;
}

const ls_tui_screen_t ls_scr_bootlog = {
    .name = "BOOT LOG",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe,
};
