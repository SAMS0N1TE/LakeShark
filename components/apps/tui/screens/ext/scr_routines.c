/* ROUTINES: the list, one rule drawn as the circuit it is and edited by
   tapping its parts, the history with its reasons, the dry run and the
   places. The rules themselves are in tui/routines. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../../ls_app.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_keyboard.h"
#include "../../ls_picker.h"
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../routines/rt_port.h"
#include "../../routines/rt_svc.h"
#include "esp_attr.h"
#include "apps/p25/p25_program.h"

enum { P_LIST, P_RULE, P_LINE, P_HIST, P_DRY, P_PLACES };
enum { TIMES = 12 };

typedef struct { int16_t x, y, w, h; int id; } hit_t;
static EXT_RAM_BSS_ATTR struct {
    int page, slot, line, back;
    rt_routine_t was, draft;            /* as the page was opened; as it stands */
    rt_slot_t v;                        /* this frame's copy of the rule */
    rt_dry_t dry;
    rt_piece_t piece[RT_PIECES];
    rt_err_t err;
    hit_t hit[80];
    char msg[128];
    char ids[LS_PICKER_MAX][RT_TEXT_CAP];
    char fact[RT_LINES_MAX][64];        /* what each line of the open rule says now */
    rt_hist_t times[TIMES];             /* the open rule's own rows of the history */
    int ntimes;
    rt_piece_t part[RT_PIECES];
} U;
static int s_hits, s_first, s_sel, s_total, s_focus = -1, s_slot, s_part, s_kind, s_section;
enum { SHELF = 100 };                       /* hit ids of the ready rules, the empty one first */
static int s_want = -1;                 /* the rule the list opens at */
static bool s_msg_bad, s_mine;
static tui_rect s_list;
static ls_slide_pick_t s_drag;
static ls_btn_t s_keys[10];
static int s_nkeys;
static char s_keyval[3][20];

/* ------------------------------------------------------------- drawing kit -- */

static uint8_t ink(int hue, bool bright) { return ls_ink_hue(TUI_ATTR(hue | (bright ? TUI_BRIGHT : 0), TUI_BLACK)); }
static void say(bool bad, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(bool bad, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(U.msg, sizeof(U.msg), fmt, ap);
    va_end(ap);
    s_msg_bad = bad;
}
/* Back on the list you are at the rule you left, back on a rule at its line. */
static void go(int page)
{
    static int first, sel, total, list[3];
    const int from = U.page;
    if (from == P_LIST && page == P_RULE) { list[0] = s_first; list[1] = s_sel; list[2] = s_total; }
    if (from == P_RULE && page != P_LIST) { first = s_first; sel = s_sel; total = s_total; }
    U.page = page;
    s_want = page == P_LIST && from == P_RULE ? U.slot : -1;
    if (page == P_RULE && from != P_LIST) { s_first = first; s_sel = sel; s_total = total; }
    else if (page == P_LIST && from == P_RULE && U.slot < 0) { s_first = list[0]; s_sel = list[1]; s_total = list[2]; }     /* only looked at */
    else s_first = s_sel = 0;
    s_focus = -1;
    U.msg[0] = 0;
    ls_btn_forget();
}

/* The page scrolls as one sheet: y counts from its top. */
static int sy(int y) { return s_list.y + y - s_first; }
static void put(tui_surface *sf, int x, int y, const char *t, uint8_t at)
{
    if (sy(y) >= s_list.y && sy(y) < s_list.y + s_list.h) tui_put_str(sf, s_list, x, sy(y), t, at);
}
static void run(tui_surface *sf, int x, int y, int n, char c, uint8_t at)
{
    if (sy(y) < s_list.y || sy(y) >= s_list.y + s_list.h) return;
    for (; n > 0; n--, x++) tui_put_char(sf, s_list, x, sy(y), c, at);
}
/* Text in w cells, ended on a word. */
static void words(tui_surface *sf, int x, int y, int w, const char *t, uint8_t at)
{
    char b[160];
    if (w < 1) return;
    snprintf(b, sizeof(b), "%.*s", (int)strlen(t) > w ? ls_fit_words(t, w) : w, t);
    put(sf, x, y, b, at);
}
static bool hot(int x, int y, int w, int h, int id)
{
    if (s_hits < (int)(sizeof(U.hit) / sizeof(U.hit[0]))) U.hit[s_hits] = (hit_t){ (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, id };
    return s_hits++ == s_sel && (ls_tui_keys_shown() || U.page == P_RULE) && s_focus < 0;
}
static void key_add(const char *label, const char *value, char k, bool on, bool dim)
{
    if (s_nkeys < (int)(sizeof(s_keys) / sizeof(s_keys[0]))) s_keys[s_nkeys++] = (ls_btn_t){ label, value[0] ? value : NULL, k, on, dim, false };
}
/* The deck, then the sheet under it, then one line for what just happened. */
static void begin(tui_surface *sf, tui_rect a, const uint8_t *hues)
{
    const int h = ls_btn_raised_height(a, s_nkeys);
    ls_btn_bar_raised_hued(sf, tui_rect_make(a.x, a.y, a.w, h), s_keys, s_nkeys, s_slot == 0 ? s_focus : -1, hues);
    const int m = a.w < 60 ? 0 : 1;
    s_list = tui_rect_make(a.x + m, a.y + h, a.w - 2 * m, a.h - h - 1);
    if (U.page == P_RULE) {             /* its lines are one to three rows each */
        ls_open_key(sf, &s_list, "OPEN", TUI_GREEN);
        int at;
        bool rolled;
        if (ls_slide_pick(&s_drag, s_list, 1, &s_first, s_total, s_list.h, &at, &rolled))
            for (int i = 0; i < s_hits && i < (int)(sizeof(U.hit) / sizeof(U.hit[0])); i++)
                if (at >= U.hit[i].y && at < U.hit[i].y + U.hit[i].h) { s_sel = i; s_focus = -1; }
    } else if (s_total > s_list.h) ls_drag_scroll(&s_drag.drag, s_list, 1, &s_first, s_total, s_list.h);
    if (s_first > s_total - s_list.h) s_first = s_total > s_list.h ? s_total - s_list.h : 0;
    s_hits = 0;
}
static void finish(tui_surface *sf, tui_rect a, int total, const char *status, uint8_t at)
{
    s_total = total;
    if (total > s_list.h) {             /* where the sheet stands, down its right edge */
        const int x = s_list.x + s_list.w - 1, len = s_list.h * s_list.h / total + 1, top = s_first * (s_list.h - len) / (total - s_list.h);
        for (int i = 0; i < s_list.h; i++) tui_put_char(sf, a, x, s_list.y + i, i >= top && i < top + len ? '#' : ':', i >= top && i < top + len ? ink(TUI_CYAN, true) : LS_ATTR_FAINT);
    }
    ls_safe_line(sf, a, a.y + a.h - 1, U.msg[0] ? U.msg : status, U.msg[0] ? ink(s_msg_bad ? TUI_RED : TUI_YELLOW, true) : at);
}
static void frame(tui_surface *sf, int x, int y, int w, int h, char c, uint8_t at)
{
    run(sf, x + 1, y, w - 2, c, at);
    run(sf, x + 1, y + h - 1, w - 2, c, at);
    for (int i = 0; i < h; i++) { const char k = i && i < h - 1 ? '|' : '+'; run(sf, x, y + i, 1, k, at); run(sf, x + w - 1, y + i, 1, k, at); }
}

/* A line of a rule as it is read: its clock times follow the clock setting,
   the words in quotes stay as they were typed. */
static void read_times(char *b, size_t cap)
{
    bool quoted = false;
    for (char *p = b; rt_h12 && *p; p++) {
        if (*p == '"') quoted = !quoted;
        int h, m, n = 0;
        if (quoted || (p > b && p[-1] >= '0' && p[-1] <= '9') || sscanf(p, "%2d:%2d%n", &h, &m, &n) != 2 || n != 5) continue;
        char c[16];
        rt_clock(c, sizeof(c), h * 60 + m);
        const size_t was = strlen(p + 5) + 1, k = strlen(c);
        if ((size_t)(p - b) + k + was > cap) return;
        memmove(p + k, p + 5, was);
        memcpy(p, c, k);
        p += k - 1;
    }
}
static void read_clause(const rt_stmt_t *s, char *b, size_t cap)
{
    rt_write_clause(s, b, cap);
    read_times(b, cap);
}
static const char *verb_word(const rt_stmt_t *s, char *b, size_t cap)
{
    read_clause(s, b, cap);
    char *q = strchr(b, '"');
    char *sp = strchr(b, ' ');
    if (sp && (s->verb == RT_V_NOTIFY || s->verb == RT_V_ALERT)) *sp = 0;
    else if (q && s->kind == RT_DO && q > b) { memmove(q, q + 1, strlen(q)); if ((q = strchr(q, '"'))) *q = 0; }
    return b;
}

typedef struct { const char *word; uint8_t hue; bool bright; } state_t;
static state_t state_of(const rt_slot_t *s, rt_now_t now, bool master)
{
    if (s->bad) return (state_t){ "MISTAKE", TUI_RED, true };
    if (!rt_enabled(&s->r)) return (state_t){ "OFF", TUI_WHITE, false };
    if (!master) return (state_t){ "PAUSED", TUI_WHITE, false };
    if (s->pend == RT_P_ASK) return (state_t){ "ASKING", TUI_MAGENTA, true };
    if (s->pend) return (state_t){ "WAITING", TUI_MAGENTA, true };
    if (s->running) return (state_t){ "RUNNING", TUI_GREEN, true };
    if (s->level) return (state_t){ "ACTIVE", TUI_YELLOW, true };
    if (now.ms < s->cool_ms) return (state_t){ "RESTING", TUI_BLUE, true };
    return (state_t){ "ARMED", TUI_GREEN, true };
}
static uint8_t outcome_ink(int o)
{
    return o == RT_O_FIRED ? ink(TUI_GREEN, true) : o == RT_O_ELSE || o == RT_O_EXIT ? ink(TUI_CYAN, true)
         : o == RT_O_FAILED ? ink(TUI_RED, true) : o == RT_O_ENDED || o == RT_O_SKIPPED ? LS_ATTR_DIM : ink(TUI_YELLOW, true);
}

/* --------------------------------------------------------------- the list -- */

static void draw_card(tui_surface *sf, const rt_engine_t *e, int i, int x, int y, int w, rt_now_t now, bool master)
{
    const rt_slot_t *s = &e->slot[i];
    const state_t st = state_of(s, now, master);
    const bool sel = hot(x, y, w, 5, i);
    const uint8_t edge = sel ? ink(TUI_WHITE, true) : ink(st.hue, false), lamp = ink(st.hue, st.bright);
    char b[160], when[24];
    frame(sf, x, y, w, 5, sel ? '=' : '-', edge);
    snprintf(b, sizeof(b), " %s ", s->r.name);
    words(sf, x + 2, y, w - 14, b, ink(TUI_WHITE, true));
    snprintf(b, sizeof(b), "[%s]", st.word);
    put(sf, x + w - 2 - (int)strlen(b), y, b, lamp);
    if (s->bad) {
        snprintf(b, sizeof(b), s->err.line ? "line %d: %s" : "%.0d%s", s->err.line, s->err.msg);
        int n = ls_fit_words(b, w - 4);
        words(sf, x + 2, y + 1, w - 4, b, ink(TUI_RED, true));
        while (b[n] == ' ') n++;
        words(sf, x + 2, y + 2, w - 4, b + n, ink(TUI_RED, true));
        snprintf(b, sizeof(b), "%s", s->file);
        put(sf, x + 2, y + 3, b, LS_ATTR_DIM);
        return;
    }
    /* trigger, choice, steps: the wire is lit as far as the last run got */
    const bool ran = s->outcome == RT_O_FIRED || s->outcome == RT_O_FAILED;
    const uint8_t dead = LS_ATTR_FAINT, lit = ink(TUI_GREEN, true);
    const int when_at = rt_find(&s->r, RT_WHEN), ifs = rt_count(&s->r, RT_IF);
    put(sf, x + 2, y + 1, "(", lamp); put(sf, x + 3, y + 1, s->level ? "@" : s->tried_ms ? "o" : ".", lamp); put(sf, x + 4, y + 1, ")", lamp);
    if (when_at >= 0) { read_clause(&s->r.st[when_at], b, sizeof(b)); words(sf, x + 6, y + 1, w - 8, b, ink(TUI_CYAN, true)); }
    int c = x + 3;
    put(sf, c, y + 2, ran ? "'==" : "'--", s->outcome ? (ran ? lit : ink(TUI_YELLOW, true)) : dead);
    c += 3;
    if (ifs) {
        snprintf(b, sizeof(b), ifs > 1 ? "<IF x%d>" : "<IF>", ifs);
        put(sf, c, y + 2, b, s->outcome == RT_O_IF ? ink(TUI_RED, true) : ink(TUI_YELLOW, ran));
        c += (int)strlen(b);
        put(sf, c, y + 2, ran ? "==" : "--", ran ? lit : dead);
        c += 2;
    }
    for (int k = 0; k < s->r.lines; k++) {
        if (rt_section_of(&s->r, k)) continue;
        char v[100];
        verb_word(&s->r.st[k], v, sizeof(v));
        const int left = x + w - 2 - c;
        if (left < 6) break;
        snprintf(b, sizeof(b), "[%.*s]", (int)strlen(v) > left - 2 ? ls_fit_words(v, left - 2) : 90, v);
        put(sf, c, y + 2, b, ink(TUI_WHITE, ran));
        c += (int)strlen(b);
        if (c < x + w - 5) put(sf, c, y + 2, ran ? "=" : "-", ran ? lit : dead);
        c++;
    }
    /* The day, an hour a cell, in the lower edge. */
    if (w >= 40) {
        rt_bin_t day[RT_BINS];
        rt_slot_day(s, now.ms, day);
        const int at = x + w - 28;
        int all = 0, back = 0;
        for (int k = 0; k < RT_BINS; k++) { all += day[k].ran; back += day[k].held; }
        if (!all) snprintf(b, sizeof(b), " held %d ", back);
        else snprintf(b, sizeof(b), back ? " ran %d, held %d " : " ran %d ", all, back);
        if (all || back) put(sf, x + 2, y + 4, b, all ? ink(TUI_GREEN, true) : ink(TUI_YELLOW, true));
        put(sf, at, y + 4, "[", edge); put(sf, at + 25, y + 4, "]", edge);
        for (int k = 0; k < 24; k++) {
            const rt_bin_t *q = &day[2 * k], *q2 = q + 1;
            const int n = q->ran + q2->ran, held = q->held + q2->held;
            run(sf, at + 1 + k, y + 4, 1, n > 9 ? '+' : n ? (char)('0' + n) : held ? 'x' : q->on || q2->on ? '.' : ' ',
                n ? ink(TUI_GREEN, true) : held ? ink(TUI_YELLOW, true) : LS_ATTR_FAINT);
        }
    }
    /* Last: what came of it, and why not when it did not run. */
    char why[128];
    const bool deaf = rt_svc_why(e, i, why, sizeof(why));
    if (!master || !rt_enabled(&s->r)) why[0] = 0;      /* the corner says that */
    if (s->tried_ms) {
        rt_ago(when, sizeof(when), now, s->tried_ms, s->fired_ms == s->tried_ms ? s->fired_local_s : 0);
        snprintf(b, sizeof(b), "%s %s", when, rt_outcome_word(s->outcome));
        put(sf, x + 6, y + 3, b, outcome_ink(s->outcome));
        const int at = x + 7 + (int)strlen(b);
        /* Short of room the red IF says which, and this what it saw. */
        const char *cut = strncmp(why, "IF ", 3) ? NULL : strstr(why, ": ");
        if (cut && at + (int)strlen(why) > x + w - 2) memmove(why, cut + 2, strlen(cut + 2) + 1);
        if (why[0]) { words(sf, at, y + 3, x + w - 2 - at, why, deaf ? ink(TUI_RED, true) : outcome_ink(s->outcome)); return; }
        if (now.ms < s->cool_ms && w > 60) {
            snprintf(b, sizeof(b), "rests %d:%02d more", (int)((s->cool_ms - now.ms) / 60000), (int)((s->cool_ms - now.ms) / 1000 % 60));
            put(sf, at, y + 3, b, ink(TUI_BLUE, true));
        }
    } else if (why[0]) words(sf, x + 6, y + 3, w - 8, why, deaf ? ink(TUI_RED, true) : LS_ATTR_DIM);
    else put(sf, x + 6, y + 3, "not yet", LS_ATTR_DIM);
}

/* -------------------------------------------------- the shelf of ready rules -- */

/* One drawing and one colour for each kind of trigger. 'O' and '#' are lit. */
typedef struct { const char *first; uint8_t hue; const char *art[3]; } kind_t;
static const kind_t KINDS[] = {
    { "detect tracker", TUI_MAGENTA, { "  .-.    ", " ( O )) )", "  '-'    " } },
    { "detect drone",   TUI_MAGENTA, { "(=)   (=)", "   \\#/   ", "(=)   (=)" } },
    { "detect",         TUI_MAGENTA, { " .-----. ", " | (O) |=", " '-----' " } },
    { "ble",            TUI_BLUE,    { "  .-.    ", " ( O )=m=", "  '-'    " } },
    { "wifi",           TUI_BLUE,    { " .-----. ", "  .---.  ", "    O    " } },
    { "gps",            TUI_GREEN,   { "   .-.   ", "  ( O )  ", "    V    " } },
    { "time",           TUI_CYAN,    { "  .-'-.  ", " (  O- ) ", "  '---'  " } },
    { "battery",        TUI_YELLOW,  { " .------. ", " |##    |]", " '------' " } },
    { "charging",       TUI_YELLOW,  { " .------. ", " |####  |]", " '------' " } },
    { "card",           TUI_YELLOW,  { "  .---.  ", "  |## '. ", "  '----' " } },
    { "aircraft",       TUI_WHITE,   { "    |    ", "--.-O-.--", "   -+-   " } },
    { "weather",        TUI_RED,     { "  .---.  ", " (_____) ", "  / /O / " } },
    { "pressure",       TUI_CYAN,    { "\\_       ", "  \\__    ", "     \\_O " } },
    { "mesh",           TUI_GREEN,   { "O---o    ", " \\ / \\   ", "  o---O  " } },
    { "p25",            TUI_YELLOW,  { " (( O )) ", "   /X\\   ", "  /XXX\\  " } },
    { "page",           TUI_RED,     { " .-----. ", " | ### | ", " '-----' " } },
    { "",               TUI_WHITE,   { "  .---.  ", "  | O |  ", "  '---'  " } },
};
typedef struct { char name[RT_NAME_CAP], when[64], cond[64], steps[80]; uint8_t kind; } ready_t;
#define READY_MAX 24
static EXT_RAM_BSS_ATTR ready_t s_ready[READY_MAX];
static bool s_ready_read;
/* What each ready rule says, once: U.was is free while the list is up. */
static void ready_read(void)
{
    for (int i = 0; i < rt_examples_count && i < READY_MAX; i++) {
        ready_t *q = &s_ready[i];
        rt_err_t err;
        if (!rt_parse(rt_examples[i].text, strlen(rt_examples[i].text), &U.was, &err)) continue;
        snprintf(q->name, sizeof(q->name), "%s", U.was.name);
        int c = 0;
        for (int k = 0; k < U.was.lines; k++) {
            const rt_stmt_t *s = &U.was.st[k];
            char v[100];
            if (s->kind == RT_WHEN) read_clause(s, q->when, sizeof(q->when));
            if (s->kind == RT_IF && !q->cond[0]) read_clause(s, q->cond, sizeof(q->cond));
            if (!rt_section_of(&U.was, k) && c < (int)sizeof(q->steps)) c += snprintf(q->steps + c, sizeof(q->steps) - (size_t)c, "%s\n", verb_word(s, v, sizeof(v)));
        }
        while (KINDS[q->kind].first[0] && strncmp(q->when, KINDS[q->kind].first, strlen(KINDS[q->kind].first))) q->kind++;
    }
    s_ready_read = true;
}
/* Card `i` of the shelf; -1 is the empty one. */
static void draw_ready(tui_surface *sf, int i, int x, int y, int w)
{
    static const ready_t OWN = { .when = "whatever you choose", .steps = "any\nsteps\n", .kind = sizeof(KINDS) / sizeof(KINDS[0]) - 1 };
    const ready_t *q = i < 0 ? &OWN : &s_ready[i];
    const kind_t *k = &KINDS[q->kind];
    const bool sel = hot(x, y, w, 5, SHELF + 1 + i);
    char b[80];
    if (sy(y + 4) < s_list.y || sy(y) >= s_list.y + s_list.h) return;
    frame(sf, x, y, w, 5, sel ? '=' : '-', sel ? ink(TUI_WHITE, true) : ink(k->hue, false));
    snprintf(b, sizeof(b), " %s ", i < 0 ? "Make your own" : rt_examples[i].what);
    words(sf, x + 2, y, w - 4, b, ink(TUI_WHITE, true));
    for (int r = 0; r < 3; r++) for (int c = 0; k->art[r][c]; c++) {
        const char ch = k->art[r][c];
        if (ch != ' ') run(sf, x + 2 + c, y + 1 + r, 1, ch, ch == 'O' || ch == '#' ? ink(k->hue == TUI_YELLOW ? TUI_WHITE : TUI_YELLOW, true) : ink(k->hue, true));
    }
    const int tx = x + 14, tw = w - 16;
    words(sf, tx, y + 1, tw, q->when, ink(TUI_CYAN, true));
    const char *more = (int)strlen(q->when) > tw ? q->when + ls_fit_words(q->when, tw) : "";
    while (*more == ' ') more++;
    if (more[0] && !q->cond[0]) words(sf, tx, y + 2, tw, more, ink(TUI_CYAN, true));
    const int sy3 = y + (q->cond[0] || more[0] ? 3 : 2);
    if (q->cond[0]) { snprintf(b, sizeof(b), "IF %s", q->cond); words(sf, tx, y + 2, tw, b, ink(TUI_YELLOW, true)); }
    /* Each step in its own brackets, the last one shortened to fit. */
    int c = tx;
    for (const char *s = q->steps, *end; (end = strchr(s, '\n')); s = end + 1) {
        char v[80];
        const int left = tx + tw - c;
        if (left < 6) break;
        snprintf(v, sizeof(v), "%.*s", (int)(end - s), s);
        snprintf(b, sizeof(b), "[%.*s]", (int)strlen(v) > left - 2 ? ls_fit_words(v, left - 2) : 77, v);
        put(sf, c, sy3, b, ink(TUI_GREEN, true));
        c += (int)strlen(b);
        if (end[1] && c < tx + tw - 5) put(sf, c, sy3, "-", ink(TUI_WHITE, false));
        c++;
    }
}

static void draw_list(tui_surface *sf, tui_rect a)
{
    const bool on = rt_svc_on();
    char b[128];
    int n = 0, armed = 0, active = 0, bad = 0;
    unsigned ran = 0;
    const rt_now_t now = rt_port_now();
    int at = 0;
    rt_engine_t *e = rt_svc_lock(NULL);
    if (!e) { ls_panel_notice(sf, a, "ROUTINES", "There is not enough memory to start.", "Close another app, then open this again."); return; }
    for (int i = 0; i < RT_ROUTINES; i++) {
        const rt_slot_t *s = &e->slot[i];
        if (!s->used) continue;
        at += i < s_want;
        n++; bad += s->bad; ran += s->fired;
        if (!s->bad && rt_enabled(&s->r)) { armed++; active += s->level; }
    }
    rt_svc_unlock();
    if (!s_ready_read) ready_read();
    s_nkeys = 0;
    key_add(on ? "TURN OFF" : "TURN ON", on ? "RUNNING" : "ALL PAUSED", 'o', on, false);
    key_add("NEW", "A RULE", 'n', false, n >= RT_ROUTINES);
    key_add("HISTORY", "AND WHY", 'h', false, false);
    key_add("PLACES", "GPS SPOTS", 'p', false, false);
    static const uint8_t HUES[] = { TUI_GREEN, TUI_CYAN, TUI_YELLOW, TUI_MAGENTA };
    begin(sf, a, HUES);
    int y = 0;
    const int x = s_list.x, w = s_list.w - 1;
    /* Two columns where the glass is wide. */
    const int cols = w >= 100 ? 2 : 1, cw = (w - (cols - 1)) / cols;
    if (s_want >= 0 && n) {
        const int end = 2 + (n + cols - 1) / cols * 5 - s_list.h;
        s_sel = at < n ? at : n - 1;
        s_first = 2 + s_sel / cols * 5 - (s_list.h - 5) / 2;
        if (s_first > end) s_first = end;
        if (s_first < 0) s_first = 0;
    }
    s_want = -1;
    /* A lamp for the whole board: filled only while rules really run. */
    put(sf, x + 1, y, on ? "(###)" : "(   )", ink(on ? TUI_GREEN : TUI_WHITE, on));
    snprintf(b, sizeof(b), on ? "ON" : "OFF");
    put(sf, x + 7, y, b, ink(on ? TUI_GREEN : TUI_WHITE, true));
    if (n) snprintf(b, sizeof(b), "%d armed", armed); else snprintf(b, sizeof(b), "no rules yet");
    put(sf, x + 11, y, b, LS_ATTR_DIM);
    int c = x + 12 + (int)strlen(b);
    if (active) { snprintf(b, sizeof(b), "%d active", active); put(sf, c, y, b, ink(TUI_YELLOW, true)); c += (int)strlen(b) + 1; }
    if (ran) { snprintf(b, sizeof(b), "ran %u", ran); put(sf, c, y, b, ink(TUI_GREEN, true)); c += (int)strlen(b) + 1; }
    if (bad) { snprintf(b, sizeof(b), "%d mistake%s", bad, bad > 1 ? "s" : ""); put(sf, c, y, b, ink(TUI_RED, true)); }
    y += 1;
    b[0] = 0;
    if (on) rt_port_trouble(rt_svc_needs(), b, sizeof(b));
    if (b[0]) { put(sf, x + 1, y, "!", ink(TUI_RED, true)); words(sf, x + 3, y, w - 4, b, ink(TUI_YELLOW, true)); }
    y += 1;
    int k = 0;
    e = rt_svc_lock(NULL);
    for (int i = 0; i < RT_ROUTINES; i++) {
        if (!e->slot[i].used) continue;
        draw_card(sf, e, i, x + (k % cols) * (cw + 1), y + k / cols * 5, cw, now, on);
        k++;
    }
    /* Room left: the ready rules that are not here yet. */
    uint32_t have = 0;
    for (int i = 0; i < RT_ROUTINES; i++) for (int j = 0; e->slot[i].used && j < rt_examples_count && j < READY_MAX; j++) if (!strcmp(e->slot[i].r.name, s_ready[j].name)) have |= 1u << j;
    rt_svc_unlock();
    y += (k + cols - 1) / cols * 5;
    if (rt_svc_ready() && y + 7 <= s_list.h) {
        run(sf, x, y, w, '-', LS_ATTR_FAINT);
        put(sf, x + 2, y++, " READY TO USE ", ink(TUI_CYAN, true));
        k = 0;
        for (int i = -1; i < rt_examples_count && i < READY_MAX; i++) {
            if (i >= 0 && have >> i & 1) continue;
            draw_ready(sf, i, x + (k % cols) * (cw + 1), y + k / cols * 5, cw);
            k++;
        }
        y += (k + cols - 1) / cols * 5;
    }
    finish(sf, a, y, rt_svc_note()[0] ? rt_svc_note() : !rt_svc_ready() ? "Reading the rules..." : rt_svc_card() ? "" : "No card: rules are kept on the board",
           rt_svc_note()[0] ? ink(TUI_RED, true) : LS_ATTR_DIM);
}

/* ---------------------------------------------------------- one rule, drawn -- */

/* The draft goes in as soon as it is whole; until then the old one runs. */
static void keep(void)
{
    char why[128];
    rt_err_t err = { 0 };
    U.err = (rt_err_t){ 0 };
    if (!rt_check(&U.draft, &err)) { U.err = err; return; }
    const int at = rt_svc_keep(U.slot, &U.draft, why, sizeof(why));
    if (at < 0) { snprintf(U.err.msg, sizeof(U.err.msg), "%s", why); return; }
    U.slot = at;
}
static void open_rule(int slot)
{
    rt_engine_t *e = rt_svc_lock(NULL);
    if (!e) return;
    const bool ok = e->slot[slot].used && !e->slot[slot].bad;
    char msg[128];
    snprintf(msg, sizeof(msg), "%.40s line %d: %.70s", e->slot[slot].file, e->slot[slot].err.line, e->slot[slot].err.msg);
    if (ok) U.was = U.draft = e->slot[slot].r;
    rt_svc_unlock();
    if (!ok) { say(true, "%s", msg); return; }
    U.slot = slot;
    U.err = (rt_err_t){ 0 };
    go(P_RULE);
}

typedef struct { tui_surface *sf; int x, w, y, pad; } pen_t;
static void sec_open(pen_t *p, const char *title, int hue, bool lit)
{
    run(p->sf, p->x, p->y, 1, '+', ink(hue, lit));
    run(p->sf, p->x + 1, p->y, p->w - 2, lit ? '=' : '-', ink(hue, lit));
    run(p->sf, p->x + p->w - 1, p->y, 1, '+', ink(hue, lit));
    put(p->sf, p->x + 2, p->y, title, ink(hue, true));
    p->y++;
}
static void sec_close(pen_t *p, int hue, bool lit)
{
    run(p->sf, p->x, p->y, 1, '+', ink(hue, lit));
    run(p->sf, p->x + 1, p->y, p->w - 2, lit ? '=' : '-', ink(hue, lit));
    run(p->sf, p->x + p->w - 1, p->y, 1, '+', ink(hue, lit));
    p->y++;
}
static void item(pen_t *p, int line, int hue, bool lit, const char *right, uint8_t right_at, const char *under, uint8_t under_at)
{
    char b[160];
    const int room = p->w - 5 - (right[0] ? (int)strlen(right) + 1 : 0);
    read_clause(&U.draft.st[line], b, sizeof(b));
    const bool two = (int)strlen(b) > room;
    const int h = 1 + (two || under[0]) + (two && under[0]);
    const bool sel = hot(p->x, p->y, p->w, h + 1, line);
    for (int i = 0; i < h; i++) { run(p->sf, p->x, p->y + i, 1, '|', ink(hue, lit)); run(p->sf, p->x + p->w - 1, p->y + i, 1, '|', ink(hue, lit)); }
    if (sel) put(p->sf, p->x + 1, p->y, ">", ink(TUI_WHITE, true));
    words(p->sf, p->x + 2, p->y, room, b, ink(TUI_WHITE, true));
    if (right[0]) put(p->sf, p->x + p->w - 2 - (int)strlen(right), p->y, right, right_at);
    p->y++;
    if (two) {
        int n = ls_fit_words(b, room);
        while (b[n] == ' ') n++;
        words(p->sf, p->x + 4, p->y++, p->w - 6, b + n, ink(TUI_WHITE, true));
    }
    if (under[0]) words(p->sf, p->x + 4, p->y++, p->w - 6, under, under_at);
}
static void gap(pen_t *p, int hue, bool lit)
{
    run(p->sf, p->x, p->y, 1, '|', ink(hue, lit));
    for (int i = 2; i < p->w - 2; i += 2) run(p->sf, p->x + i, p->y, 1, '-', LS_ATTR_FAINT);
    run(p->sf, p->x + p->w - 1, p->y++, 1, '|', ink(hue, lit));
}
static void wire(pen_t *p, bool lit, const char *word)
{
    run(p->sf, p->x + 6, p->y, 1, lit ? '#' : ':', lit ? ink(TUI_GREEN, true) : LS_ATTR_DIM);
    if (word[0]) put(p->sf, p->x + 8, p->y, word, lit ? ink(TUI_GREEN, true) : LS_ATTR_FAINT);
    p->y++;
}

/* ----------------------------------------------- what is true about a rule -- */

static void head(tui_surface *sf, int x, int y, int w, const char *title, const char *right, uint8_t at)
{
    run(sf, x, y, w, '-', LS_ATTR_FAINT);
    put(sf, x + 2, y, title, ink(TUI_CYAN, true));
    if (right[0]) put(sf, x + w - 2 - (int)strlen(right), y, right, at);
}
static void span(char *b, size_t cap, int64_t s)
{
    if (s < 60) snprintf(b, cap, "%ds", (int)s);
    else if (s < 3600) snprintf(b, cap, "%d:%02d", (int)(s / 60), (int)(s % 60));
    else snprintf(b, cap, "%dh %02dm", (int)(s / 3600), (int)(s / 60 % 60));
}
static int tally(tui_surface *sf, int x, int y, int w, const char *word, int n, char mark, uint8_t at)
{
    char b[32];
    snprintf(b, sizeof(b), "%s %d ", word, n);
    put(sf, x, y, b, n ? at : LS_ATTR_DIM);
    x += (int)strlen(b);
    w -= (int)strlen(b);
    const int m = n < w ? n : w > 0 ? w : 0;
    if (m) run(sf, x, y, m, mark, at);
    return x + m;
}
/* Half an hour a column, the runs standing up and what was held back hanging down. */
static int draw_day(tui_surface *sf, int x, int y, int w, rt_now_t now)
{
    rt_bin_t day[RT_BINS];
    rt_slot_day(&U.v, now.ms, day);
    int ran = 0, held = 0, watched = 0, up = 1, down = 0, bins = RT_BINS;
    for (int i = 0; i < RT_BINS; i++) { ran += day[i].ran; held += day[i].held; watched += day[i].on; }
    char b[80] = "", t[24];
    if (watched < RT_BINS / 2) { span(t, sizeof(t), (int64_t)watched * RT_BIN_MS / 1000); snprintf(b, sizeof(b), " watched %s ", t); }
    if (w < RT_BINS) {                  /* a narrow screen: an hour a column */
        bins /= 2;
        for (int i = 0; i < bins; i++) {
            const rt_bin_t p = day[2 * i], q = day[2 * i + 1];
            day[i] = (rt_bin_t){ p.ran + q.ran < 255 ? p.ran + q.ran : 255, p.held + q.held < 255 ? p.held + q.held : 255, p.on || q.on };
        }
    }
    for (int i = 0; i < bins; i++) {
        if (day[i].ran > up) up = day[i].ran;
        if (day[i].held > down) down = day[i].held;
    }
    head(sf, x, y++, w, " LAST 24 HOURS ", b, LS_ATTR_DIM);
    const int cell = w >= 2 * bins ? 2 : 1, wide = cell * bins, x0 = x + (w - wide) / 2, secs = 86400 / bins;
    if (up > 4) up = 4;
    if (down > 2) down = 2;
    y++;
    for (int i = 0; i < bins; i++) {
        const rt_bin_t *q = &day[i];
        const int c = x0 + cell * i;
        for (int k = 0; k < up; k++)
            if (q->ran > k) run(sf, c, y + up - 1 - k, 1, k == 3 && q->ran > 4 ? (q->ran > 9 ? '+' : (char)('0' + q->ran)) : '#', ink(TUI_GREEN, true));
        run(sf, c, y + up, cell, q->on ? '=' : '.', q->on ? ink(TUI_WHITE, false) : LS_ATTR_FAINT);
        for (int k = 0; k < down; k++)
            if (q->held > k) run(sf, c, y + up + 1 + k, 1, k == 1 && q->held > 2 ? (q->held > 9 ? '+' : (char)('0' + q->held)) : 'x', ink(TUI_YELLOW, true));
    }
    y += up + 1 + down;
    /* Hours of the clock on the wall when it is set, else how long ago. */
    int free_from = x0;
    for (int i = 0; i < bins; i++) {
        const int64_t age = (int64_t)(bins - 1 - i) * secs + now.ms / 1000 % secs;
        b[0] = 0;
        if (now.local_s) {
            const int64_t from = now.local_s - age, mark = (from + 21599) / 21600 * 21600;
            if (mark < from + secs) rt_clock(b, sizeof(b), (int)(mark % 86400 / 60));
        } else if (i % (bins / 4) == 0) snprintf(b, sizeof(b), "-%dh", (bins - i) * secs / 3600);
        const int c = x0 + cell * i;
        if (!b[0] || c < free_from || c + (int)strlen(b) > x0 + wide - 4) continue;
        put(sf, c, y, b, LS_ATTR_DIM);
        free_from = c + (int)strlen(b) + 1;
    }
    put(sf, x0 + wide - 3, y++, "NOW", ink(TUI_WHITE, true));
    /* Counted out, a mark each. */
    const int c2 = tally(sf, x, y, w / 2, "ran", ran, '#', ink(TUI_GREEN, true)) + 3;
    tally(sf, c2, y, x + w - c2, "held back", held, 'x', ink(TUI_YELLOW, true));
    return y + 2;
}
/* What would come of it at this moment, and the time that holds it back. */
static int draw_next(tui_surface *sf, int x, int y, int w, const rt_truth_t *truth, rt_now_t now)
{
    const rt_routine_t *r = &U.v.r;
    char b[160], t[24];
    int no = -1, unknown = -1, shut = -1;
    for (int i = 0; i < r->lines; i++) {
        if (r->st[i].kind == RT_IF && truth[i] == RT_FALSE && no < 0) no = i;
        if (r->st[i].kind == RT_IF && truth[i] == RT_UNKNOWN && unknown < 0) unknown = i;
        if (r->st[i].kind == RT_HOURS && now.local_s) {
            const int m = (int)(now.local_s % 86400 / 60), from = r->st[i].n[0].v, to = r->st[i].n[1].v;
            if (!(from <= to ? m >= from && m < to : m >= from || m < to)) shut = (from - m + 1440) % 1440;
        }
    }
    const int64_t rest = (U.v.cool_ms - now.ms + 999) / 1000;
    const bool wait = rest > 0, held = no >= 0 || unknown >= 0;
    head(sf, x, y++, w, " IF IT HAPPENED NOW ", wait || shut >= 0 ? " NOTHING " : !held ? " IT WOULD RUN " : rt_find(r, RT_ELSE) >= 0 ? " IF NOT, DO " : " HELD BACK ",
         wait || shut >= 0 ? ink(TUI_BLUE, true) : held ? ink(TUI_YELLOW, true) : ink(TUI_GREEN, true));
    y++;
    if (wait) {
        const int c = rt_find(r, RT_COOLDOWN), bw = w - 22;
        int64_t all = c >= 0 ? rt_secs(&r->st[c].n[0]) : rest;
        if (all < rest) all = rest;
        const int f = all ? (int)(rest * bw / all) : 0;
        span(t, sizeof(t), rest);
        put(sf, x + 1, y, "It rests", ink(TUI_WHITE, true));
        run(sf, x + 10, y, 1, '[', LS_ATTR_DIM); run(sf, x + 11, y, bw, '.', LS_ATTR_FAINT); run(sf, x + 11, y, f, '=', ink(TUI_BLUE, true)); run(sf, x + 11 + bw, y, 1, ']', LS_ATTR_DIM);
        put(sf, x + 13 + bw, y++, t, ink(TUI_BLUE, true));
        if (now.local_s) {
            const int64_t at = now.local_s + rest;
            rt_clock(t, sizeof(t), (int)(at % 86400 / 60));
            snprintf(b, sizeof(b), "until %s", t);
            put(sf, x + 11, y++, b, LS_ATTR_DIM);
        }
    }
    if (shut >= 0) { snprintf(b, sizeof(b), "Outside its hours: they begin in %dh %02dm", shut / 60, shut % 60); words(sf, x + 1, y++, w - 2, b, ink(TUI_BLUE, true)); }
    for (int i = 0; i < r->lines; i++) {
        if (r->st[i].kind != RT_IF || truth[i] == RT_TRUE) continue;      /* the picture above shows them all */
        const rt_truth_t q = truth[i];
        const uint8_t at = q == RT_FALSE ? ink(TUI_RED, true) : ink(TUI_YELLOW, true);
        read_clause(&r->st[i], b, sizeof(b));
        put(sf, x + 1, y, q == RT_FALSE ? "( )" : "(?)", at);
        words(sf, x + 5, y, w - 6, b, ink(TUI_WHITE, true));
        y++;
        words(sf, x + 5, y++, w - 6, U.fact[i][0] ? U.fact[i] : q == RT_FALSE ? "no" : "not known", at);
    }
    const int e = rt_find(r, RT_WHEN);
    if (e >= 0 && r->st[e].verb == RT_V_TIME_EVERY && U.v.due_ms > now.ms) {
        span(t, sizeof(t), (U.v.due_ms - now.ms) / 1000);
        snprintf(b, sizeof(b), "The next time is in %s", t);
        put(sf, x + 1, y++, b, ink(TUI_CYAN, true));
    }
    if (!wait && shut < 0 && !held) put(sf, x + 1, y++, rt_find(r, RT_IF) < 0 ? "Nothing holds it back" : "Every condition is met", ink(TUI_GREEN, true));
    return y + 1;
}
/* Its last run on a time line. */
static int draw_ran(tui_surface *sf, int x, int y, int w, rt_now_t now)
{
    const rt_routine_t *r = &U.v.r;
    const rt_ran_t *q = &U.v.ran;
    char b[160], t[24];
    if (!q->ms) { head(sf, x, y++, w, " LAST RUN ", " none yet ", LS_ATTR_DIM); return y; }
    rt_ago(t, sizeof(t), now, q->ms, q->local_s);
    snprintf(b, sizeof(b), " %s ", t);
    head(sf, x, y++, w, q->section == 1 ? " LAST RUN, WHEN IT WAS OVER " : q->section == 2 ? " LAST RUN, IF NOT " : " LAST RUN ", b, ink(TUI_WHITE, true));
    y++;
    put(sf, x + 9, y, "@", ink(TUI_CYAN, true));
    words(sf, x + 12, y++, w - 13, q->why, ink(TUI_CYAN, true));
    for (int i = 0; i < r->lines; i++) {
        if (rt_section_of(r, i) != q->section) continue;
        const int m = q->how[i];
        const uint8_t at = m == RT_M_YES ? ink(TUI_GREEN, true) : m == RT_M_NO ? ink(TUI_RED, true) : LS_ATTR_DIM;
        const char *word = m == RT_M_YES ? "DONE" : m == RT_M_NO ? "FAILED" : U.v.running ? "NEXT" : "";
        const int room = w - 14 - (int)strlen(word);
        run(sf, x + 9, y++, 1, m ? '|' : ':', m ? at : LS_ATTR_FAINT);
        if (m) {
            if (q->after[i] < 60000) snprintf(b, sizeof(b), "%2d.%d s", (int)(q->after[i] / 1000), (int)(q->after[i] / 100 % 10));
            else span(b, sizeof(b), q->after[i] / 1000);
            put(sf, x + 7 - (int)strlen(b), y, b, LS_ATTR_DIM);
        }
        put(sf, x + 9, y, m == RT_M_YES ? "O" : m == RT_M_NO ? "X" : ".", at);
        read_clause(&r->st[i], b, sizeof(b));
        put(sf, x + w - 1 - (int)strlen(word), y, word, at);
        for (const char *c = b; *c;) {
            words(sf, x + 12, y++, room, c, ink(TUI_WHITE, m != RT_M_NONE));
            c += (int)strlen(c) > room ? ls_fit_words(c, room) : (int)strlen(c);
            while (*c == ' ') c++;
            if (*c) run(sf, x + 9, y, 1, ' ', LS_ATTR_FAINT);
        }
        if (m == RT_M_NO && q->fail_at == i && q->note[0]) words(sf, x + 12, y++, w - 13, q->note, ink(TUI_RED, true));
    }
    return y;
}

/* Every time it happened that the shared history still holds, newest first. */
static int draw_times(tui_surface *sf, int x, int y, int w, rt_now_t now)
{
    char t[24], b[200];
    if (!U.ntimes) return y;
    head(sf, x, ++y, w, " EACH TIME ", "", 0);
    y += 2;
    for (int i = 0; i < U.ntimes; i++) {
        const rt_hist_t *h = &U.times[i];
        const bool ran = h->outcome < RT_O_IF && h->outcome != RT_O_FAILED;
        rt_ago(t, sizeof(t), now, h->ms, h->local_s);
        put(sf, x + 1, y, t, LS_ATTR_DIM);
        put(sf, x + 10, y, rt_outcome_word(h->outcome), h->outcome == RT_O_FAILED ? ink(TUI_RED, true) : ran ? ink(TUI_GREEN, true) : ink(TUI_YELLOW, true));
        if (h->times > 1) snprintf(b, sizeof(b), "%d times, %s", h->times, h->note[0] ? h->note : h->why);
        else snprintf(b, sizeof(b), "%s", h->note[0] ? h->note : h->why);
        for (const char *c = b; *c;) {
            words(sf, x + 19, y++, w - 20, c, ink(TUI_WHITE, false));
            c += (int)strlen(c) > w - 20 ? ls_fit_words(c, w - 20) : (int)strlen(c);
            while (*c == ' ') c++;
        }
    }
    return y;
}

static void draw_rule(tui_surface *sf, tui_rect a)
{
    static const char *const SEC[3] = { "DO", "WHEN IT IS OVER", "IF NOT, DO" };
    static const int SEC_HUE[3] = { TUI_GREEN, TUI_BLUE, TUI_MAGENTA };
    const rt_routine_t *r = &U.draft;
    const rt_now_t now = rt_port_now();
    const bool on = rt_enabled(r), changed = memcmp(&U.was, &U.draft, sizeof(U.was)) != 0;
    char b[200];
    rt_truth_t truth[RT_LINES_MAX] = { 0 };
    rt_engine_t *e = rt_svc_lock(NULL);
    if (!e) return;
    if (U.slot >= 0) U.v = e->slot[U.slot]; else memset(&U.v, 0, sizeof(U.v));
    if (U.slot >= 0 && !U.v.used) { rt_svc_unlock(); go(P_LIST); return; }      /* its card went */
    const bool same = U.v.used && !memcmp(&U.v.r, r, sizeof(*r));      /* the picture is of the rule that runs */
    const bool peek = U.slot < 0 && !U.err.msg[0];                     /* off the shelf, not kept */
    char why[128] = "";
    const bool deaf = U.slot >= 0 && rt_svc_why(e, U.slot, why, sizeof(why));
    for (int i = 0; i < r->lines; i++) {
        U.fact[i][0] = 0;
        if (same && (r->st[i].kind == RT_WHEN || r->st[i].kind == RT_IF)) truth[i] = rt_engine_truth(e, U.slot, i, U.fact[i], sizeof(U.fact[i]));
    }
    U.ntimes = 0;
    for (int i = 0; same && U.ntimes < TIMES; i++) {
        const rt_hist_t *h = rt_engine_history(e, i);
        if (!h) break;
        if (!strcmp(h->name, r->name) && now.ms - h->ms <= 86400000) U.times[U.ntimes++] = *h;
    }
    rt_svc_unlock();
    if (!same) { U.v.outcome = 0; memset(U.v.mark, 0, sizeof(U.v.mark)); }

    s_nkeys = 0;
    key_add("BACK", "", 'b', false, false);
    key_add("ADD", "A PART", 'a', false, false);
    key_add(on ? "SWITCH OFF" : "SWITCH ON", on ? "IS ON" : "IS OFF", 'o', on, false);
    key_add("RUN NOW", "", 'r', false, !same);
    key_add("DRY RUN", "TODAY", 'd', false, U.err.msg[0] != 0);
    key_add("NAME", "", 'n', false, false);
    key_add("UNDO", changed ? "CHANGED" : "", 'u', false, !changed);
    key_add("DELETE", "", 'x', false, U.slot < 0);
    static const uint8_t HUES[] = { TUI_WHITE, TUI_CYAN, TUI_GREEN, TUI_YELLOW, TUI_MAGENTA, TUI_WHITE, TUI_BLUE, TUI_RED };
    begin(sf, a, HUES);

    const bool has_else = rt_find(r, RT_ELSE) >= 0, has_exit = rt_find(r, RT_ON_EXIT) >= 0, has_if = rt_find(r, RT_IF) >= 0;
    const int o = U.v.outcome;
    const bool ran = o == RT_O_FIRED || o == RT_O_FAILED;
    const state_t st = state_of(&U.v, now, rt_svc_on());
    /* Wide glass: the way through on the left, what else can happen on the right. */
    const bool wide = s_list.w >= 100;
    pen_t p = { sf, s_list.x + (has_exit && !wide ? 2 : 0), 0, 0, 0 };
    p.w = wide ? (s_list.w - 1 - 7) / 2 : s_list.w - 1 - (has_exit ? 2 : 0) - (has_else ? 2 : 0);
    words(sf, s_list.x + 1, p.y, s_list.w - 14, r->name, ink(TUI_WHITE, true));
    snprintf(b, sizeof(b), "[%s]", same ? st.word : peek ? "READY" : "NOT KEPT YET");
    put(sf, s_list.x + s_list.w - 2 - (int)strlen(b), p.y, b, same ? ink(st.hue, st.bright) : ink(peek ? TUI_CYAN : TUI_RED, true));
    p.y++;
    if (U.err.msg[0]) {
        const int w = s_list.w - 3;
        int n = (int)strlen(U.err.msg) > w ? ls_fit_words(U.err.msg, w) : 0;
        words(sf, s_list.x + 1, p.y, w, U.err.msg, ink(TUI_RED, true));
        while (n && U.err.msg[n] == ' ') n++;
        if (n) words(sf, s_list.x + 1, ++p.y, w, U.err.msg + n, ink(TUI_RED, true));
    }
    else if (U.v.tried_ms && o) {
        char when[24];
        rt_ago(when, sizeof(when), now, U.v.tried_ms, U.v.fired_ms == U.v.tried_ms ? U.v.fired_local_s : 0);
        snprintf(b, sizeof(b), "%s %s: %s", when, rt_outcome_word(o), o >= RT_O_IF && why[0] ? why : U.v.why);
        if (hot(s_list.x, p.y, s_list.w, 1, 900)) put(sf, s_list.x, p.y, ">", ink(TUI_WHITE, true));
        words(sf, s_list.x + 1, p.y, s_list.w - 3, b, outcome_ink(o));
    } else if (same) {
        snprintf(b, sizeof(b), "%s%s", deaf ? "not yet: " : "it has not happened yet", deaf ? why : "");
        words(sf, s_list.x + 1, p.y, s_list.w - 3, b, deaf ? ink(TUI_RED, true) : LS_ATTR_DIM);
    }
    p.y++;

    int y_when = 0, y_no = 0, y_else = 0, y_exit = 0, y_left = 0;
    const int y_top = p.y, left_edge = p.x + p.w;
    for (int pass = 0; pass < 2; pass++) {
        const int kind = pass ? RT_IF : RT_WHEN, hue = pass ? TUI_YELLOW : TUI_CYAN;
        if (pass && !has_if) break;
        bool first = true;
        if (pass) wire(&p, o != 0, "");
        sec_open(&p, pass ? " IF " : " WHEN ", hue, o != 0);
        for (int i = 0; i < r->lines; i++) {
            if (r->st[i].kind != kind) continue;
            if (!first) gap(&p, hue, o != 0);
            first = false;
            const int m = U.v.mark[i];
            const char *right = !o ? "" : pass ? m == RT_M_YES ? "YES" : m == RT_M_NO ? "NO" : m == RT_M_UNKNOWN ? "NOT KNOWN" : "" : "IT DID";
            if (U.fact[i][0]) snprintf(b, sizeof(b), "now: %s", U.fact[i]);
            else snprintf(b, sizeof(b), "%s", !same ? "" : truth[i] == RT_TRUE ? "now: yes" : truth[i] == RT_UNKNOWN ? "now: not known" : "now: no");
            item(&p, i, hue, o != 0, right, ink(m == RT_M_NO ? TUI_RED : m == RT_M_UNKNOWN ? TUI_YELLOW : TUI_GREEN, true), b,
                 truth[i] == RT_TRUE && same ? ink(TUI_GREEN, true) : LS_ATTR_DIM);
        }
        if (!pass) y_when = p.y - 1; else y_no = p.y - 1;
        sec_close(&p, hue, o != 0);
        if (pass) wire(&p, ran, "yes");
        else if (!has_if) wire(&p, ran, "");
    }
    for (int k = 0; k < 3; k++) {
        const int sec = k == 0 ? 0 : wide ? k : 3 - k;
        if (k == 1 && wide) { y_left = p.y; p.x += p.w + 7; p.y = y_top; }
        const bool lit = sec == 0 ? ran : sec == 1 ? o == RT_O_EXIT : o == RT_O_ELSE;
        bool open = false;
        for (int i = 0, step = 0; i < r->lines; i++) {
            if (rt_section_of(r, i) != sec) continue;
            if (!open) {
                if (k && !(wide && p.y == y_top)) p.y++;
                if (sec == 2) y_else = p.y;
                if (sec == 1) y_exit = p.y;
                snprintf(b, sizeof(b), " %s ", SEC[sec]);
                sec_open(&p, b, SEC_HUE[sec], lit);
                open = true;
            } else gap(&p, SEC_HUE[sec], lit);
            step++;
            const int m = lit ? U.v.mark[i] : 0;
            item(&p, i, SEC_HUE[sec], lit, m == RT_M_YES ? "DONE" : m == RT_M_NO ? "FAILED" : "", ink(m == RT_M_NO ? TUI_RED : TUI_GREEN, true),
                 m == RT_M_NO ? U.v.fail_note : "", ink(TUI_RED, true));
        }
        if (open) sec_close(&p, SEC_HUE[sec], lit);
    }
    /* The side wires: right, a condition said no; left, the trigger is over. */
    if (wide) {
        for (int k = 0; k < 2; k++) {
            const int from = k ? y_no : y_when, to = (k ? y_else : y_exit) + 1, x = left_edge + (k ? 2 : 4);
            const bool lit = o == (k ? RT_O_ELSE : RT_O_EXIT);
            const uint8_t at = lit ? ink(k ? TUI_MAGENTA : TUI_BLUE, true) : LS_ATTR_DIM;
            if (to < 2 || !from) continue;
            run(sf, left_edge, from, x - left_edge, '-', at);
            run(sf, x, to, left_edge + 6 - x, '-', at);
            for (int y = from < to ? from : to; y <= (from < to ? to : from); y++) run(sf, x, y, 1, lit ? '#' : ':', at);
            run(sf, x, from, 1, '+', at); run(sf, x, to, 1, '+', at);
            run(sf, left_edge + 6, to, 1, '>', at);
        }
        if (p.x < left_edge) { y_left = p.y; p.x = left_edge + 7; p.y = y_top; }
    } else if (y_else && y_no) {
        const bool lit = o == RT_O_ELSE;
        const uint8_t at = lit ? ink(TUI_MAGENTA, true) : LS_ATTR_DIM;
        const int x = p.x + p.w;
        run(sf, x, y_no, 1, '-', at); run(sf, x + 1, y_no, 1, '+', at);
        for (int y = y_no + 1; y < y_else + 1; y++) run(sf, x + 1, y, 1, lit ? '#' : ':', at);
        run(sf, x, y_else + 1, 1, '<', at); run(sf, x + 1, y_else + 1, 1, '+', at);
        put(sf, x - 4, y_no + 1, "no", at);
    }
    if (y_exit && !wide) {
        const bool lit = o == RT_O_EXIT;
        const uint8_t at = lit ? ink(TUI_BLUE, true) : LS_ATTR_DIM;
        const int x = p.x - 2;
        run(sf, x, y_when, 1, '+', at); run(sf, x + 1, y_when, 1, '-', at);
        for (int y = y_when + 1; y < y_exit + 1; y++) run(sf, x, y, 1, lit ? '#' : ':', at);
        run(sf, x, y_exit + 1, 1, '+', at); run(sf, x + 1, y_exit + 1, 1, '>', at);
    }
    bool opts = false;
    for (int i = 0; i < r->lines; i++) {
        const int k = r->st[i].kind;
        if (k != RT_COOLDOWN && k != RT_HOURS && k != RT_RADIO) continue;
        if (!opts && p.y != y_top) p.y++;
        opts = true;
        const bool sel = hot(p.x, p.y, p.w, 2, i);
        char v[64];
        read_clause(&r->st[i], v, sizeof(v));
        snprintf(b, sizeof(b), k == RT_COOLDOWN ? "Then rests %s" : k == RT_HOURS ? "Only from %s" : "If you are using another app: %s", v);
        char *dots = k == RT_HOURS ? strstr(b, "..") : NULL;
        if (dots) { char t[64]; snprintf(t, sizeof(t), " to %s", dots + 2); snprintf(dots, sizeof(b) - (size_t)(dots - b), "%s", t); }
        put(sf, p.x, p.y, sel ? ">" : "*", ink(TUI_BLUE, true));
        put(sf, p.x + 2, p.y, b, ink(TUI_WHITE, true));
        p.y += 2;
    }
    const int y_right = p.x > left_edge ? p.y : 0;
    if (y_left > p.y) p.y = y_left;
    if (same) {                         /* a rule that is kept: its day, this moment, its last run */
        const int x = s_list.x + 1, w = s_list.w - 3;
        p.y += 1;
        if (wide) {
            /* each column goes on where its own part of the picture ended */
            const int half = (w - 5) / 2, x2 = x + half + 5, top = (y_left ? y_left : p.y - 1) + 1;
            const int l = draw_ran(sf, x, on && rt_svc_on() ? draw_next(sf, x, top, half, truth, now) : top, half, now);
            const int q = draw_times(sf, x2, draw_day(sf, x2, y_right ? y_right : top, half, now) - 1, half, now);
            p.y = l > q ? l : q;
        } else {
            p.y = draw_day(sf, x, p.y, w, now);
            if (on && rt_svc_on()) p.y = draw_next(sf, x, p.y, w, truth, now);
            p.y = draw_times(sf, x, draw_ran(sf, x, p.y, w, now), w, now);
        }
    }
    b[0] = 0;
    if (peek) rt_needs_text(r, b, sizeof(b));
    if (same && on && rt_svc_on()) rt_port_trouble(rt_routine_needs(r), b, sizeof(b));
    if (!b[0]) snprintf(b, sizeof(b), "%s", !same ? U.slot >= 0 ? "Until then the last one stays in use" : "" : !rt_svc_on() ? "All routines are off on the first page" : !on ? "This one is switched off" : U.v.file);
    finish(sf, a, p.y, b, LS_ATTR_DIM);
}

/* --------------------------------------------------------- one line, chips -- */

static const char *part_word(const rt_stmt_t *s, const rt_piece_t *q)
{
    switch (q->slot) {
    case 'Q': return s->verb == RT_V_NOTIFY || s->verb == RT_V_ALERT ? "SAY" : s->verb == RT_V_ROUTINE || s->verb == RT_V_RUN ? "ROUTINE" : s->verb == RT_V_MESH_HEARD ? "NODE" : "WORDS";
    case 'D': return s->verb >= RT_V_WIFI_SEEN && s->verb <= RT_V_WIFI_JOINED ? "NETWORK" : s->verb == RT_V_WIFI_VISIBLE ? "NETWORK" : "DEVICE";
    case 'N': return s->verb == RT_V_LOG ? "FILE" : s->verb == RT_V_VAR_IS || s->verb == RT_V_VAR_SET ? "SWITCH" : "PLACE";
    case 'A': case 'V': return "APP";
    case 'H': return "LOWER THAN";
    case 'M': return "DROP";
    case 'F': return "PROFILE";
    case 'T': return q->num ? "TO" : s->verb == RT_V_TIME_AT ? "TIME" : "FROM";
    case 'U': return s->verb == RT_V_MESH_HEARD ? "SILENT FOR" : s->verb == RT_V_PRESS_FALL ? "WITHIN" : q->group >= 0 ? "FOR" : "HOW LONG";
    case 'P': return "PERCENT";
    case 'K': return "DISTANCE";
    case 'S': return "SPEED";
    case 'R': return "SIGNAL OVER";
    case 'I': return "TALKGROUP";
    case 'O': return "CODE";
    case 'C': return "WHAT";
    case 'W': return "DAYS";
    case 'B': return "TURN IT";
    case 'Y': return "THEN";
    default: return q->words[0] == 'm' ? "WHILE YOU MOVE" : q->words[0] == 'v' ? "VIBRATE" : "PART";
    }
}

static void draw_line(tui_surface *sf, tui_rect a)
{
    if (U.line >= U.draft.lines) { U.page = P_RULE; return; }
    const rt_stmt_t *s = &U.draft.st[U.line];
    const rt_verb_t *v = rt_verb(s->verb);
    const int sec = rt_section_of(&U.draft, U.line);
    const bool act = s->kind == RT_DO, opt = s->kind >= RT_COOLDOWN;
    int first = -1, last = -1;
    for (int i = 0; i < U.draft.lines; i++) if (act && rt_section_of(&U.draft, i) == sec) { if (first < 0) first = i; last = i; }
    s_nkeys = 0;
    key_add("DONE", "", 'b', false, false);
    if (act) { key_add("EARLIER", "", 'e', false, U.line <= first); key_add("LATER", "", 'l', false, U.line >= last); }
    key_add("REMOVE", "", 'x', false, s->kind == RT_WHEN);
    static const uint8_t HA[] = { TUI_GREEN, TUI_CYAN, TUI_CYAN, TUI_RED }, HB[] = { TUI_GREEN, TUI_RED };
    s_total = 0;
    begin(sf, a, act ? HA : HB);
    const int hue = s->kind == RT_WHEN ? TUI_CYAN : s->kind == RT_IF ? TUI_YELLOW : sec == 1 ? TUI_BLUE : sec == 2 ? TUI_MAGENTA : opt ? TUI_BLUE : TUI_GREEN;
    char b[160];
    const int x = s_list.x, w = s_list.w;
    pen_t p = { sf, x, w, 0, 0 };
    snprintf(b, sizeof(b), " %s ", s->kind == RT_WHEN ? "WHEN" : s->kind == RT_IF ? "IF" : sec == 1 ? "WHEN IT IS OVER, DO" : sec == 2 ? "IF NOT, DO" : s->kind == RT_COOLDOWN ? "THEN REST" : s->kind == RT_HOURS ? "ONLY BETWEEN" : opt ? "ANOTHER APP IS OPEN" : "DO");
    sec_open(&p, b, hue, true);
    /* the sentence, whole, over as many rows as it needs */
    read_clause(s, b, sizeof(b));
    const char *t = b;
    for (int row = 0; row < 3 && *t; row++) {
        const int n = (int)strlen(t) > w - 6 ? ls_fit_words(t, w - 6) : (int)strlen(t);
        run(sf, x, p.y, 1, '|', ink(hue, true)); run(sf, x + w - 1, p.y, 1, '|', ink(hue, true));
        words(sf, x + 3, p.y++, n, t, ink(TUI_WHITE, true));
        for (t += n; *t == ' '; t++) {}
    }
    run(sf, x, p.y, 1, '|', ink(hue, true)); run(sf, x + w - 1, p.y, 1, '|', ink(hue, true));
    words(sf, x + 3, p.y++, w - 6, v ? v->what : "", LS_ATTR_DIM);
    sec_close(&p, hue, true);
    p.y++;
    /* a key a part */
    ls_btn_t k[RT_PIECES + 2];
    char val[RT_PIECES][20];
    const int n = rt_pieces(s, U.piece, RT_PIECES);
    int m = 0;
    for (int i = 0; i < n; i++) {
        const rt_piece_t *q = &U.piece[i];
        const char *vt = q->on ? q->slot ? q->value : "YES" : "ANY";
        if (!q->on && (q->slot == 0)) vt = "NO";
        if (!q->on && q->slot == 'U') vt = "AT ONCE";
        if (*vt == '"') vt++;
        snprintf(val[i], sizeof(val[i]), "%.19s", vt[0] ? vt : "?");
        const int vl = (int)strlen(val[i]);
        if (vl && val[i][vl - 1] == '"') val[i][vl - 1] = 0;
        if (q->value[0] != '"') read_times(val[i], sizeof(val[i]));
        if (!val[i][0]) snprintf(val[i], sizeof(val[i]), "CHOOSE");
        k[m++] = (ls_btn_t){ part_word(s, q), val[i], (char)('1' + i), q->on && q->group >= 0, false, false };
    }
    if (s->kind == RT_IF) k[m++] = (ls_btn_t){ "MUST BE", s->negate ? "FALSE" : "TRUE", 't', s->negate, false, false };
    if (!opt) k[m++] = (ls_btn_t){ "SOMETHING ELSE", NULL, 'c', false, false, false };
    const int cols = w >= 90 ? (m > 4 ? 4 : m) : 2, rows = (m + cols - 1) / cols;
    int per = (s_list.h - p.y) / (rows ? rows : 1);
    per = per > 6 ? 6 : per < 3 ? 3 : per;
    const int bh = rows * per > s_list.h - p.y ? s_list.h - p.y : rows * per;
    uint8_t hs[RT_PIECES + 2];
    static const uint8_t PART[] = { TUI_CYAN, TUI_MAGENTA, TUI_YELLOW, TUI_GREEN, TUI_BLUE };
    for (int i = 0; i < m; i++) hs[i] = i < n ? PART[i] : i == m - 1 && !opt ? TUI_WHITE : TUI_YELLOW;
    ls_btn_bar_grid_slot(sf, tui_rect_make(x, s_list.y + p.y, w, bh), k, m, s_slot == 1 ? s_focus : -1, 1, rows, hs);
    rt_err_t err = { 0 };
    const bool ok = rt_check(&U.draft, &err);
    finish(sf, a, 0, ok ? "Kept" : err.msg, ok ? ink(TUI_GREEN, true) : ink(TUI_RED, true));
}

/* ----------------------------------------------------- history and dry run -- */

static int draw_hist(tui_surface *sf, const rt_hist_t *h, rt_now_t now, int y, bool names, bool dry)
{
    const char *word = dry && h->outcome == RT_O_FIRED ? "WOULD RUN" : rt_outcome_word(h->outcome);
    char b[120], when[24];
    const int x = s_list.x + 1, w = s_list.w - 3;
    rt_ago(when, sizeof(when), now, h->ms, h->local_s);
    put(sf, x, y, when, ink(TUI_WHITE, true));
    put(sf, x + 11, y, word, outcome_ink(h->outcome));
    int c = x + 12 + (int)strlen(word);
    if (c < x + 21) c = x + 21;
    if (h->times > 1) { snprintf(b, sizeof(b), "x%d", h->times); put(sf, x + w - (int)strlen(b), y, b, LS_ATTR_DIM); }
    if (names) words(sf, c, y, x + w - 5 - c, h->name, ink(TUI_WHITE, true));
    else if ((int)strlen(h->why) > x + w - 5 - c) words(sf, x + 11, ++y, w - 11, h->why, ink(TUI_WHITE, true));
    else words(sf, c, y, x + w - 5 - c, h->why, ink(TUI_WHITE, true));
    y++;
    if (names && h->why[0]) { put(sf, x + 9, y, "|", LS_ATTR_FAINT); words(sf, x + 11, y++, w - 11, h->why, LS_ATTR_DIM); }
    if (h->note[0]) {                       /* a long reason goes on under itself */
        put(sf, x + 9, y, "'", LS_ATTR_FAINT);
        const char *t = h->note;
        for (int k = 0; k < 3 && *t; k++) {
            words(sf, x + 11, y++, w - 11, t, outcome_ink(h->outcome));
            t += (int)strlen(t) > w - 11 ? ls_fit_words(t, w - 11) : (int)strlen(t);
            while (*t == ' ') t++;
        }
    }
    return y + 1;
}

static void draw_history(tui_surface *sf, tui_rect a)
{
    s_nkeys = 0;
    key_add("BACK", "", 'b', false, false);
    key_add(s_mine ? "SHOW ALL" : "SHOWS ALL", s_mine ? "THIS ONE ONLY" : "EVERY RULE", 'a', s_mine, U.slot < 0 || U.back != P_RULE);
    static const uint8_t HUES[] = { TUI_WHITE, TUI_YELLOW };
    begin(sf, a, HUES);
    const rt_now_t now = rt_port_now();
    int y = 0, n = 0;
    for (int i = 0; i < RT_HISTORY; i++) {
        rt_hist_t h;
        rt_engine_t *e = rt_svc_lock(NULL);
        if (!e) return;
        const rt_hist_t *q = rt_engine_history(e, i);
        if (q) h = *q;
        rt_svc_unlock();
        if (!q) break;
        if (s_mine && strcmp(h.name, U.draft.name)) continue;
        y = draw_hist(sf, &h, now, y, !s_mine, false);
        n++;
    }
    /* Then the quiet ones: what each waits for, and what it can't hear. */
    for (int i = 0, k = 0; i < RT_ROUTINES && rt_svc_on(); i++) {
        char name[RT_NAME_CAP], c[100] = "", why[128];
        rt_engine_t *e = rt_svc_lock(NULL);
        if (!e) return;
        const rt_slot_t *s = &e->slot[i];
        const bool quiet = s->used && !s->bad && rt_enabled(&s->r) && !s->tried_ms && (!s_mine || i == U.slot);
        bool deaf = false;
        if (quiet) {
            snprintf(name, sizeof(name), "%s", s->r.name);
            read_clause(&s->r.st[rt_find(&s->r, RT_WHEN)], c, sizeof(c));
            deaf = rt_svc_why(e, i, why, sizeof(why));
        }
        rt_svc_unlock();
        if (!quiet) continue;
        const int x = s_list.x + 1, w = s_list.w - 3;
        if (!k++) { run(sf, x, y, w, '-', LS_ATTR_FAINT); put(sf, x + 2, y++, " NOT YET ", ink(TUI_CYAN, true)); }
        words(sf, x, y++, w, name, ink(TUI_WHITE, true));
        put(sf, x + 9, y, "|", LS_ATTR_FAINT); words(sf, x + 11, y++, w - 11, c, LS_ATTR_DIM);
        if (why[0]) { put(sf, x + 9, y, "'", LS_ATTR_FAINT); words(sf, x + 11, y++, w - 11, why, deaf ? ink(TUI_RED, true) : ink(TUI_CYAN, false)); }
        y++; n++;
    }
    if (!n) {
        put(sf, s_list.x + 1, 1, rt_svc_on() ? "Nothing has happened yet." : "Routines are off, so nothing runs.", ink(TUI_WHITE, true));
        words(sf, s_list.x + 1, 2, s_list.w - 3, "Each run is listed here, and each time one was held back, with the reason.", LS_ATTR_DIM);
    }
    finish(sf, a, y, s_mine ? U.draft.name : "Newest first, since the board started", LS_ATTR_DIM);
}

static void draw_dry(tui_surface *sf, tui_rect a)
{
    rt_dry_t *d = &U.dry;
    rt_svc_dry_get(d);
    s_nkeys = 0;
    key_add("BACK", "", 'b', false, false);
    key_add("AGAIN", "", 'a', false, d->running);
    static const uint8_t HUES[] = { TUI_WHITE, TUI_MAGENTA };
    begin(sf, a, HUES);
    const int x = s_list.x + 1, w = s_list.w - 3;
    char b[128];
    int y = 0;
    words(sf, x, y++, w, d->name, ink(TUI_WHITE, true));
    if (d->running) {
        put(sf, x, y + 1, "Playing today back", ink(TUI_MAGENTA, true));
        put(sf, x, y + 2, "[", LS_ATTR_DIM); run(sf, x + 1, y + 2, 40, '.', LS_ATTR_FAINT);
        run(sf, x + 1, y + 2, d->percent * 40 / 100, '=', ink(TUI_MAGENTA, true)); put(sf, x + 41, y + 2, "]", LS_ATTR_DIM);
        finish(sf, a, y + 4, "", LS_ATTR_DIM);
        return;
    }
    if (d->empty || !d->done) {
        words(sf, x, y + 1, w, "Nothing is logged for today.", ink(TUI_YELLOW, true));
        words(sf, x, y + 2, w, "The day is logged while routines are on. Turn them on, then try this later.", LS_ATTR_DIM);
        finish(sf, a, y + 4, "", LS_ATTR_DIM);
        return;
    }
    const int ran = d->count[RT_O_FIRED] + d->count[RT_O_FAILED];
    const int held = d->count[RT_O_IF] + d->count[RT_O_COOLDOWN] + d->count[RT_O_HOURS] + d->count[RT_O_ELSE] + d->count[RT_O_BUSY];
    snprintf(b, sizeof(b), ran == 1 ? "It would have run once today" : ran ? "It would have run %d times today" : "It would not have run today", ran);
    put(sf, x, y, b, ink(ran ? TUI_GREEN : TUI_YELLOW, true));
    if (held) { snprintf(b, sizeof(b), "held back %d", held); put(sf, w >= 46 ? x + 34 : x, w >= 46 ? y : ++y, b, ink(TUI_YELLOW, true)); }
    y += 2;
    /* The day, midnight to midnight: only the hours the log covers are drawn
       solid, and a mark stands where the rule would have run. */
    if (d->first_s > 0) {
        const int64_t day = d->first_s / 86400 * 86400;
        const int bw = w > 96 ? 96 : w > 48 ? 48 : 24;
        for (int h = 0; h < 24; h += bw >= 48 ? 3 : 6) { snprintf(b, sizeof(b), rt_h12 ? "%d%s" : "%02d", rt_h12 ? (h + 11) % 12 + 1 : h, h < 12 ? "a" : "p"); put(sf, x + h * bw / 24, y + 3, b, LS_ATTR_DIM); }
        for (int i = 0; i < bw; i++) {
            const int64_t s = day + (int64_t)i * 86400 / bw, s2 = day + (int64_t)(i + 1) * 86400 / bw;
            const bool known = s2 > d->first_s && s <= d->last_s;
            run(sf, x + i, y + 2, 1, known ? '=' : '.', known ? ink(TUI_CYAN, true) : LS_ATTR_FAINT);
            for (int k = 0; k < d->rows; k++) {
                const rt_hist_t *h = &d->row[k];
                if (h->local_s < s || h->local_s >= s2) continue;
                const bool f = h->outcome == RT_O_FIRED || h->outcome == RT_O_FAILED;
                run(sf, x + i, f ? y : y + 1, 1, f ? 'V' : 'x', f ? ink(TUI_GREEN, true) : ink(TUI_YELLOW, true));
            }
        }
        y += 5;
    }
    static const struct { unsigned need; int src; const char *word; } SRC[] = {
        { RT_N_BLE, RT_S_BLE, "Bluetooth" }, { RT_N_RID, RT_S_RID, "Drone ID" }, { RT_N_WIFI, RT_S_WIFI, "Wi-Fi" }, { RT_N_AIR, RT_S_AIR, "ADS-B" }, { RT_N_GPS, -1, "GPS" } };
    for (int i = 0; i < 5; i++) {
        if (!(d->needs & SRC[i].need)) continue;
        const int32_t got = SRC[i].src < 0 ? d->gps_s : d->heard_s[SRC[i].src], all = d->total_s > 0 ? d->total_s : 1;
        put(sf, x, y, SRC[i].word, ink(TUI_WHITE, true));
        put(sf, x + 10, y, "[", LS_ATTR_DIM); run(sf, x + 11, y, 14, '.', LS_ATTR_FAINT);
        run(sf, x + 11, y, (int)((got * 14LL + all / 2) / all), '=', ink(got ? TUI_CYAN : TUI_RED, true)); put(sf, x + 25, y, "]", LS_ATTR_DIM);
        if (got && w < 45) snprintf(b, sizeof(b), "on %dh%02dm", (int)(got / 3600), (int)(got / 60 % 60));
        else if (got) snprintf(b, sizeof(b), "on %dh%02dm of %dh%02dm", (int)(got / 3600), (int)(got / 60 % 60), (int)(all / 3600), (int)(all / 60 % 60));
        else snprintf(b, sizeof(b), "never on today");
        words(sf, x + 27, y++, w - 27, b, got ? LS_ATTR_DIM : ink(TUI_RED, true));
    }
    y++;
    const rt_now_t then = { d->rows ? d->row[d->rows - 1].ms + 7200000 : 0, d->last_s };
    for (int i = d->rows - 1; i >= 0; i--) y = draw_hist(sf, &d->row[i], then, y, false, true);
    finish(sf, a, y, "Played back only. Nothing was done.", LS_ATTR_DIM);
}

/* ----------------------------------------------------------------- places -- */

static void draw_places(tui_surface *sf, tui_rect a)
{
    double la = 0, lo = 0;
    const bool fix = rt_port_fix(&la, &lo), imp = rt_port_imperial();
    static EXT_RAM_BSS_ATTR rt_place_t pl[RT_PLACES];
    rt_engine_t *e = rt_svc_lock(NULL);
    if (!e) return;
    const int n = e->places;
    memcpy(pl, e->place, sizeof(rt_place_t) * (size_t)n);
    rt_svc_unlock();
    s_nkeys = 0;
    key_add("BACK", "", 'b', false, false);
    key_add("ADD HERE", fix ? "GPS IS READY" : "NO GPS FIX", 'a', false, !fix || n >= RT_PLACES);
    static const uint8_t HUES[] = { TUI_WHITE, TUI_MAGENTA };
    begin(sf, a, HUES);
    const int x = s_list.x, w = s_list.w - 1;
    char b[96], r[24];
    int y = 0;
    for (int i = 0; i < n; i++) {
        const double d = fix ? rt_far_m(la, lo, pl[i].lat, pl[i].lon) : -1;
        const bool in = fix && d <= rt_metres(&pl[i].r), sel = hot(x, y, w, 4, i);
        frame(sf, x, y, w, 4, sel ? '=' : '-', sel ? ink(TUI_WHITE, true) : ink(TUI_MAGENTA, in));
        put(sf, x + 2, y + 1, in ? "(@)" : "( )", ink(in ? TUI_GREEN : TUI_WHITE, in));
        put(sf, x + 6, y + 1, pl[i].name, ink(TUI_WHITE, true));
        if (!fix) snprintf(b, sizeof(b), "distance not known");
        else if (in) snprintf(b, sizeof(b), "you are here");
        else if (imp) snprintf(b, sizeof(b), d < 805 ? "%.0f ft away" : "%.1f mi away", d < 805 ? d * 3.28084 : d / 1609.344);
        else snprintf(b, sizeof(b), d < 1000 ? "%.0f m away" : "%.1f km away", d < 1000 ? d : d / 1000);
        put(sf, x + w - 2 - (int)strlen(b), y + 1, b, ink(in ? TUI_GREEN : TUI_YELLOW, fix));
        rt_stmt_t s = { 0 };
        const rt_verb_t *v = rt_verb(RT_V_GPS_MOVED);
        s.kind = RT_WHEN; s.verb = v->id; s.n[0] = pl[i].r;
        read_clause(&s, r, sizeof(r));
        snprintf(b, sizeof(b), "within %s of %.4f, %.4f", strrchr(r, ' ') ? strrchr(r, ' ') + 1 : r, pl[i].lat, pl[i].lon);
        put(sf, x + 6, y + 2, b, LS_ATTR_DIM);
        y += 4;
    }
    if (!n) {
        put(sf, x + 1, 1, "No places yet.", ink(TUI_WHITE, true));
        words(sf, x + 1, 2, w - 2, fix ? "ADD HERE keeps where you are now, under a name rules can use." : "A place is added where you stand, once GPS has a fix.", LS_ATTR_DIM);
    }
    finish(sf, a, y, fix ? "Kept on this board only" : "GPS has no fix yet", LS_ATTR_DIM);
}

/* ---------------------------------------------------------------- choosing -- */

static void apply(const rt_stmt_t *s)
{
    U.draft.st[U.line] = *s;
    U.draft.st[U.line].line = 0;
    keep();
}
static void typed(const char *t)
{
    rt_stmt_t s = U.draft.st[U.line];
    rt_err_t err;
    if (rt_piece_set(&s, &U.piece[s_part], t, &err)) { apply(&s); U.msg[0] = 0; }
    else say(true, "%s", err.msg);
}
static void type_it(void)
{
    const rt_piece_t *q = &U.piece[s_part];
    char now[RT_TEXT_CAP + 4];
    snprintf(now, sizeof(now), "%s", q->value[0] == '"' ? q->value + 1 : q->value);
    if (q->value[0] == '"' && now[0]) now[strlen(now) - 1] = 0;
    if (!strcmp(now, "?")) now[0] = 0;
    ls_keyboard_open_plain(part_word(&U.draft.st[U.line], q), now, RT_TEXT_CAP - 1, typed);
}

/* A list of words to choose from, the last row to type one. */
static int s_ids;
static void chosen_word(int i)
{
    if (i == s_ids) type_it();
    else if (i >= 0 && i < s_ids && !U.ids[i][0]) {     /* Any alert: the words go */
        rt_stmt_t s = U.draft.st[U.line];
        s.opts = 0;
        s.text[0] = 0;
        apply(&s);
    }
    else if (i >= 0 && i < s_ids) typed(U.ids[i]);
}
static void word_add(const char *id, const char *label, const char *detail)
{
    if (s_ids >= LS_PICKER_MAX - 1) return;
    for (int i = 0; i < s_ids; i++) if (!strcmp(U.ids[i], id)) return;
    snprintf(U.ids[s_ids], sizeof(U.ids[0]), "%s", id);
    if (ls_picker_add(label, detail)) s_ids++;
}

static void toggle_set(int i)
{
    rt_stmt_t s = U.draft.st[U.line];
    const rt_piece_t *q = &U.piece[s_part];
    const int32_t v = s.n[q->num].v ^ (1 << i);
    ls_picker_keep_open();
    if (!v) { ls_picker_note("One has to stay"); return; }
    s.n[q->num].v = v;
    apply(&s);
    ls_picker_set_detail(i, v & (1 << i) ? "[X]" : "[ ]");
}

/* Numbers: two steps, a unit, or typed. */
static void number_rows(void)
{
    char b[LS_PICKER_DETAIL];
    rt_piece_t *q = U.part;
    rt_pieces(&U.draft.st[U.line], q, RT_PIECES);
    snprintf(b, sizeof(b), "%.30s", q[s_part].value);
    ls_picker_set_detail(0, b);
    ls_picker_set_detail(1, b);
}
static int step_of(const rt_num_t *n, bool big)
{
    switch (n->unit) {
    case RT_U_CLOCK: return big ? 60 : 5;
    case RT_U_S: return big ? 100 : 10;
    case RT_U_MIN: return big ? 100 : 10;
    case RT_U_H: return big ? 60 : 10;
    case RT_U_PCT: return big ? 100 : 10;
    case RT_U_M: case RT_U_FT: return big ? 10000 : 1000;
    case RT_U_MB: return big ? 10 : 5;
    case RT_U_MI: case RT_U_KM: return big ? 10 : 1;
    case RT_U_NONE: return big ? 10 : 1;
    default: return big ? 100 : 10;
    }
}
static void step(int row, int dir)
{
    rt_stmt_t s = U.draft.st[U.line], back;
    rt_err_t err = { 0 };
    char t[160];
    rt_num_t *n = &s.n[U.piece[s_part].num];
    n->v += dir * step_of(n, row == 0);
    if (n->unit == RT_U_CLOCK) n->v = (n->v + 1440) % 1440;
    if (n->unit != RT_U_CLOCK && n->unit != RT_U_NONE && n->v <= 0) return;
    read_clause(&s, t, sizeof(t));
    if (!rt_parse_line(t, s.kind, &back, &err)) {
        /* An empty name elsewhere in the line is not this number's fault. */
        rt_piece_t *q = U.part;
        rt_pieces(&s, q, RT_PIECES);
        rt_stmt_t tmp = s;
        if (!rt_piece_set(&tmp, &q[s_part], q[s_part].value, &err)) { ls_picker_note(err.msg); return; }
    }
    apply(&s);
    number_rows();
}
static void number_menu(void);
static int s_row_unit, s_row_type, s_row_out;
static void number_done(int i)
{
    rt_stmt_t s = U.draft.st[U.line];
    const rt_piece_t *q = &U.piece[s_part];
    rt_num_t *n = &s.n[q->num];
    if (i == 0 || i == 1) ls_picker_keep_open();
    else if (i == s_row_type) type_it();
    else if (i == s_row_out) { s.opts &= (uint8_t)~(1 << q->group); apply(&s); }
    else if (i == s_row_unit) {
        static const uint8_t NEXT[RT_UNITS] = { [RT_U_S] = RT_U_MIN, [RT_U_MIN] = RT_U_H, [RT_U_H] = RT_U_S, [RT_U_M] = RT_U_KM, [RT_U_KM] = RT_U_MI, [RT_U_MI] = RT_U_FT,
                                                [RT_U_FT] = RT_U_M, [RT_U_MPH] = RT_U_KMH, [RT_U_KMH] = RT_U_KN, [RT_U_KN] = RT_U_MPH };
        n->unit = NEXT[n->unit];
        if (q->slot == 'H') { const bool ft = s.n[q->num].unit != RT_U_KM; *n = ft ? (rt_num_t){ 20000, RT_U_FT } : (rt_num_t){ 6000, RT_U_M }; }
        apply(&s);
        number_menu();
    }
}
/* Two steppers named by what they add, then the rest that fits this number. */
static void number_menu(void)
{
    static const char *const UNIT[RT_UNITS] = { [RT_U_S] = "s", [RT_U_MIN] = "min", [RT_U_H] = "h", [RT_U_M] = "m", [RT_U_KM] = "km", [RT_U_MI] = "mi",
                                                [RT_U_FT] = "ft", [RT_U_MPH] = "mph", [RT_U_KMH] = "km/h", [RT_U_KN] = "knots", [RT_U_PCT] = "%", [RT_U_MB] = "mb" };
    const rt_stmt_t *s = &U.draft.st[U.line];
    const rt_piece_t *q = &U.piece[s_part];
    const rt_num_t *n = &s->n[q->num];
    int rows = 2;
    ls_picker_open(part_word(s, q), number_done);
    for (int k = 0; k < 2; k++) {
        char b[24];
        const int by = step_of(n, k == 0);
        if (n->unit == RT_U_CLOCK) snprintf(b, sizeof(b), "By %s", k ? "5 min" : "1 h");
        else if (n->unit == RT_U_NONE) snprintf(b, sizeof(b), "By %d", by);
        else snprintf(b, sizeof(b), by % 10 ? "By 0.%d %s" : "By %d %s", by % 10 ? by : by / 10, UNIT[n->unit]);
        ls_picker_add(b, "");
        ls_picker_stepper(k, step);
    }
    s_row_unit = s_row_out = -1;
    if (n->unit != RT_U_CLOCK && n->unit != RT_U_NONE && n->unit != RT_U_PCT && n->unit != RT_U_MB) { ls_picker_add("Other unit", UNIT[n->unit]); s_row_unit = rows++; }
    ls_picker_add("Type it", ""); ls_picker_as(LS_PICK_DO);
    s_row_type = rows++;
    if (q->group >= 0) { ls_picker_add("Leave it out", ""); ls_picker_as(LS_PICK_ERASE); s_row_out = rows; }
    number_rows();
}

static void part(int i)
{
    if (i < 0 || i >= RT_PIECES) return;
    rt_stmt_t s = U.draft.st[U.line];
    const rt_piece_t *q = &U.piece[i];
    s_part = i;
    U.msg[0] = 0;
    /* A part that can be left out: a tap brings it in, or for a word takes it out. */
    if (q->group >= 0 && (!q->on || !q->slot)) {
        s.opts ^= (uint8_t)(1 << q->group);
        if (q->slot && !s.n[q->num].v) {        /* a number that was never set starts at its usual one */
            rt_stmt_t d;
            rt_stmt_new(&d, s.kind, s.verb, rt_port_imperial());
            s.n[q->num] = d.n[q->num];
        }
        apply(&s);
        if (!q->slot) return;
        rt_pieces(&s, U.piece, RT_PIECES);
    }
    switch (q->slot) {
    case 'B': case 'X': s.n[q->num].v = !s.n[q->num].v; apply(&s); return;
    case 'Q':
        if (s.verb != RT_V_ROUTINE && s.verb != RT_V_RUN && s.verb != RT_V_MESH_HEARD && s.verb != RT_V_WX_ALERT) { type_it(); return; }
        break;
    default: break;
    }
    s_ids = 0;
    switch (q->slot) {
    case 'C': case 'W': {
        static const char *const CAT[RT_CATS] = { "Any camera", "Body camera", "Flock plate camera", "Axon", "Tracker tag", "Drone", "Police gear" };
        static const char *const DAY[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
        const bool cat = q->slot == 'C';
        ls_picker_open(cat ? "WHAT TO LOOK FOR" : "ON THESE DAYS", toggle_set);
        for (int k = 0; k < (cat ? RT_CATS : 7); k++) ls_picker_add(cat ? CAT[k] : DAY[k], s.n[q->num].v & (1 << k) ? "[X]" : "[ ]");
        return;
    }
    case 'Y': {
        ls_picker_open("YOU ARE USING ANOTHER APP", chosen_word);
        word_add("ask", "Ask me", "a banner with TAKE and SKIP");
        word_add("take", "Take over", "opens its app at once");
        word_add("wait", "Wait", "until you are back on HOME");
        word_add("skip", "Skip it", "this time it does nothing");
        return;
    }
    case 'D': case 'N': case 'A': case 'F': case 'Q': case 'V': {
        const char *w = part_word(&s, q);
        ls_picker_open(w, chosen_word);
        if (q->slot == 'D') {
            const bool wifi = !strcmp(w, "NETWORK");
            const rt_feed_t *f = NULL;
            static EXT_RAM_BSS_ATTR const rt_dev_t *near[40];
            static EXT_RAM_BSS_ATTR char mac[40][18], lab[40][33], det[40][24];
            int n = 0;
            if (rt_svc_lock(&f)) {
                n = rt_feed_near(f, rt_port_now().ms, wifi ? RT_EV_WIFI : RT_EV_BLE, near, 40);
                for (int k = 0; k < n; k++) {
                    const uint8_t *m = near[k]->mac;
                    snprintf(mac[k], sizeof(mac[k]), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
                    snprintf(lab[k], sizeof(lab[k]), "%.31s", near[k]->name[0] ? near[k]->name : mac[k]);
                    snprintf(det[k], sizeof(det[k]), "%d dBm", near[k]->rssi);
                }
                rt_svc_unlock();
            }
            for (int k = 0; k < n; k++) word_add(near[k]->name[0] ? lab[k] : mac[k], lab[k], det[k]);
            if (!n) ls_picker_note(wifi ? "None heard yet. They are listed once a Wi-Fi rule is on." : "None heard yet. They are listed once a Bluetooth rule is on.");
        } else if (q->slot == 'A') {
            for (int k = 0; k < ls_app_count(); k++) { const ls_app_t *p = ls_app_at(k); if (p && p->id && strcmp(p->id, "routines")) word_add(p->id, p->name, p->sub ? p->sub : ""); }
        } else if (q->slot == 'F') {
            char name[64], sys[40];
            for (int k = 0; k < 40; k++) { name[0] = sys[0] = 0; if (k >= p25_program_card_profile(k, name, sizeof(name), sys, sizeof(sys)) || !name[0]) break; word_add(name, name, sys); }
            if (!s_ids) ls_picker_note("No p25_profile files on the card");
        } else if (s.verb == RT_V_WX_ALERT) {
            static const char *const KIND[] = { "Warning", "Watch", "Tornado", "Thunderstorm", "Flood", "Winter", "Wind", "Heat", "Fire" };
            word_add("", "Any alert", "");
            for (int k = 0; k < (int)(sizeof(KIND) / sizeof(KIND[0])); k++) word_add(KIND[k], KIND[k], "in its name");
        } else if (q->slot == 'V' || s.verb == RT_V_MESH_HEARD) {
            const rt_feed_t *f = NULL;
            if (rt_svc_lock(&f)) {
                if (q->slot == 'V') { for (int k = 0; k < f->offers; k++) if (f->offer[k].act == (s.kind == RT_DO)) word_add(f->offer[k].word, f->offer[k].label, f->offer[k].word); }
                else for (int k = 0; k < RT_MESH; k++) if (f->node[k].id && f->node[k].name[0]) word_add(f->node[k].name, f->node[k].name, "");
                rt_svc_unlock();
            }
            if (!s_ids) ls_picker_note(q->slot == 'V' ? "No app has offered one yet. Open the app once." : "No nodes heard yet. Their names come from the mesh.");
        } else {
            rt_engine_t *e = rt_svc_lock(NULL);
            if (e && q->slot == 'Q') { for (int k = 0; k < RT_ROUTINES; k++) if (e->slot[k].used && k != U.slot) word_add(e->slot[k].r.name, e->slot[k].r.name, ""); }
            else if (e && !strcmp(w, "PLACE")) { for (int k = 0; k < e->places; k++) word_add(e->place[k].name, e->place[k].name, ""); if (!s_ids) ls_picker_note("No places yet: PLACES is on the first page"); }
            else if (e && !strcmp(w, "SWITCH")) {
                for (int k = 0; k < RT_VARS; k++) if (e->var[k].name[0]) word_add(e->var[k].name, e->var[k].name, e->var[k].on ? "on now" : "off now");
                for (int k = 0; k < RT_ROUTINES; k++)               /* and the ones only written so far */
                    for (int i = 0; e->slot[k].used && !e->slot[k].bad && i < e->slot[k].r.lines; i++) {
                        const rt_stmt_t *t = &e->slot[k].r.st[i];
                        if ((t->verb == RT_V_VAR_IS || t->verb == RT_V_VAR_SET) && t->text[0]) word_add(t->text, t->text, "off now");
                    }
            }
            if (e) rt_svc_unlock();
        }
        ls_picker_add("Type it", ""); ls_picker_as(LS_PICK_DO);
        return;
    }
    default: number_menu(); return;
    }
}

/* What a new line, or a changed one, should be. */
static void chosen_verb(int i)
{
    if (i < 0 || i >= s_ids) return;
    int count;
    const rt_verb_t *v = rt_verbs(&count);
    int id = U.ids[i][0];
    rt_stmt_t s;
    for (int k = 0; k < count; k++) if (v[k].id == id) rt_stmt_new(&s, s_kind, id, rt_port_imperial());
    if (s_section < 0) { U.draft.st[U.line] = s; }
    else {
        if (!rt_add(&U.draft, &s, s_section)) { say(true, "This rule is full"); return; }
        /* find it again: the last of its section */
        for (int k = 0; k < U.draft.lines; k++)
            if (U.draft.st[k].kind == s_kind && U.draft.st[k].verb == id && (s_kind != RT_DO || rt_section_of(&U.draft, k) == s_section)) U.line = k;
    }
    keep();
    go(P_LINE);
}
static void choose_verb(int kind, int section)
{
    int count;
    const rt_verb_t *v = rt_verbs(&count);
    const int need = kind == RT_WHEN ? RT_C_WHEN : kind == RT_IF ? RT_C_IF : RT_C_DO;
    s_kind = kind;
    s_section = section;
    s_ids = 0;
    ls_picker_open(kind == RT_WHEN ? "WHEN" : kind == RT_IF ? "ONLY IF" : "DO", chosen_verb);
    for (int k = 0; k < count; k++) {
        char d[LS_PICKER_DETAIL];
        int n = 0;
        if (!(v[k].ctx & need)) continue;
        for (const char *p = v[k].pat; *p && *p != '$' && *p != '[' && n < 24; p++) d[n++] = *p;
        while (n && d[n - 1] == ' ') n--;
        d[n] = 0;
        U.ids[s_ids][0] = (char)v[k].id;
        if (ls_picker_add(v[k].what, d)) s_ids++;
    }
}
static void add_option(int kind, int verb)
{
    rt_stmt_t s;
    const int have = rt_find(&U.draft, kind);
    if (have < 0) {
        rt_stmt_new(&s, kind, verb, rt_port_imperial());
        if (!rt_add(&U.draft, &s, 0)) { say(true, "This rule is full"); return; }
        keep();
    }
    U.line = rt_find(&U.draft, kind);
    go(P_LINE);
}
static void chosen_add(int i)
{
    if (i == 0) choose_verb(RT_IF, 0);
    if (i == 1) choose_verb(RT_DO, 0);
    if (i == 2) choose_verb(RT_DO, 1);
    if (i == 3) choose_verb(RT_DO, 2);
    if (i == 4) add_option(RT_COOLDOWN, RT_V_COOLDOWN);
    if (i == 5) add_option(RT_HOURS, RT_V_HOURS);
    if (i == 6) add_option(RT_RADIO, RT_V_RADIO);
}
static void add_menu(void)
{
    ls_picker_open("ADD", chosen_add);
    ls_picker_add("A condition", "only if this is true"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("A step", "one more thing it does"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("When it is over", "steps for the end"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("If a condition says no", "do this instead"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("A rest", "before it may run again"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Hours", "only between two times"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("If another app is open", "ask, take or wait"); ls_picker_as(LS_PICK_DO);
}

static void new_done(int i)
{
    rt_err_t err;
    if (i < 0 || i > rt_examples_count) return;
    if (i) {
        if (!rt_parse(rt_examples[i - 1].text, strlen(rt_examples[i - 1].text), &U.draft, &err)) return;
    } else {
        rt_stmt_t s;
        rt_new(&U.draft, "New rule");
        rt_stmt_new(&s, RT_WHEN, RT_V_DETECT, true); s.opts = 0; rt_add(&U.draft, &s, 0);
        rt_stmt_new(&s, RT_DO, RT_V_NOTIFY, true); snprintf(s.text, sizeof(s.text), "It happened"); rt_add(&U.draft, &s, 0);
    }
    /* A second one from the same start gets a number. */
    char base[RT_NAME_CAP];
    snprintf(base, sizeof(base), "%.28s", U.draft.name);
    rt_engine_t *e = rt_svc_lock(NULL);
    if (!e) return;
    for (int k = 2, again = 1; again && k < 99; k++) {
        again = 0;
        for (int j = 0; j < RT_ROUTINES; j++) again |= e->slot[j].used && !strcmp(e->slot[j].r.name, U.draft.name);
        if (again) snprintf(U.draft.name, sizeof(U.draft.name), "%s %d", base, k);
    }
    rt_svc_unlock();
    rt_set_enabled(&U.draft, false);        /* off until it is what they want */
    U.slot = -1;
    U.err = (rt_err_t){ 0 };
    if (!i) keep();                         /* a ready one is kept when it is switched on or changed */
    U.was = U.draft;
    go(P_RULE);
}
static void new_menu(void)
{
    ls_picker_open("NEW RULE", new_done);
    ls_picker_options(0, true);
    ls_picker_add("An empty one", "");
    for (int i = 0; i < rt_examples_count; i++) ls_picker_add(rt_examples[i].what, "");
}

static void renamed(const char *t)
{
    while (*t == ' ') t++;
    if (!t[0] || strlen(t) >= RT_NAME_CAP || strchr(t, '"')) { say(true, "A name is 1 to %d letters, with no quotes", RT_NAME_CAP - 1); return; }
    char was[RT_NAME_CAP];
    memcpy(was, U.draft.name, sizeof(was));
    memset(U.draft.name, 0, sizeof(U.draft.name));
    snprintf(U.draft.name, sizeof(U.draft.name), "%s", t);
    for (size_t k = strlen(U.draft.name); k && U.draft.name[k - 1] == ' '; k--) U.draft.name[k - 1] = 0;
    keep();
    if (U.err.msg[0]) { say(true, "%s", U.err.msg); memcpy(U.draft.name, was, sizeof(was)); keep(); }
}
static void delete_done(int i)
{
    if (i != 1) return;
    rt_svc_delete(U.slot);
    go(P_LIST);
    say(false, "Deleted");
}
static void power_done(int i) { if (!i) rt_svc_power(true); }
static void leave_done(int i)
{
    if (i == 1) {                           /* as it was before the page opened */
        if (U.slot >= 0) { char w[80]; rt_svc_keep(U.slot, &U.was, w, sizeof(w)); }
        go(P_LIST);
    }
}

static int s_place;
static void place_named(const char *t)
{
    rt_place_t p = { .r = { rt_port_imperial() ? 5 : 8000, rt_port_imperial() ? RT_U_MI : RT_U_M } };
    char why[64] = "";
    if (!rt_port_fix(&p.lat, &p.lon)) { say(true, "GPS lost its fix"); return; }
    int k = 0;
    for (; *t && k < (int)sizeof(p.name) - 1; t++) p.name[k++] = *t == ' ' ? '_' : *t;
    if (!rt_svc_place(&p, why, sizeof(why))) say(true, "%s", why);
    else say(false, "%s is where you are now", p.name);
}
static bool place_get(rt_place_t *p)
{
    rt_engine_t *e = rt_svc_lock(NULL);
    const bool ok = e && s_place >= 0 && s_place < e->places;
    if (ok) *p = e->place[s_place];
    if (e) rt_svc_unlock();
    return ok;
}
static void place_show(void)
{
    rt_place_t p;
    char b[24];
    if (!place_get(&p)) return;
    snprintf(b, sizeof(b), rt_port_imperial() ? "%.1f mi" : "%.1f km", rt_metres(&p.r) / (rt_port_imperial() ? 1609.344 : 1000.0));
    ls_picker_set_detail(0, b);
}
static void place_step(int row, int dir)
{
    rt_place_t p;
    char why[64];
    (void)row;
    if (!place_get(&p)) return;
    const bool imp = rt_port_imperial();
    int v = (int)lroundf(rt_metres(&p.r) / (imp ? 160.9344f : 100.0f));
    v += dir * (v >= 20 ? 5 : 1);
    if (v < 1 || v > 500) return;
    p.r = (rt_num_t){ v, imp ? RT_U_MI : RT_U_KM };
    rt_svc_place(&p, why, sizeof(why));
    place_show();
}
static void place_done(int i)
{
    rt_place_t p;
    char why[64];
    if (i == 0) ls_picker_keep_open();
    if (i < 1 || !place_get(&p)) return;
    if (i == 1) { if (rt_port_fix(&p.lat, &p.lon)) { rt_svc_place(&p, why, sizeof(why)); say(false, "%s is where you are now", p.name); } else say(true, "GPS has no fix yet"); }
    if (i == 2) { rt_svc_place_drop(p.name); say(false, "%s deleted", p.name); }
}
static void place_menu(int i)
{
    rt_place_t p;
    s_place = i;
    if (!place_get(&p)) return;
    ls_picker_open(p.name, place_done);
    ls_picker_add("How close", "");
    ls_picker_add("Move it to where I am", ""); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Delete it", ""); ls_picker_as(LS_PICK_ERASE);
    ls_picker_stepper(0, place_step);
    place_show();
}

/* ------------------------------------------------------------------- input -- */

static bool back(void)
{
    if (U.page == P_LIST) return false;
    if (U.page == P_LINE) { go(P_RULE); return true; }
    if (U.page == P_HIST || U.page == P_DRY) { go(U.back); return true; }
    if (U.page == P_RULE && U.err.msg[0]) {
        ls_picker_open("DISCARD UNFINISHED EDITS?", leave_done);
        ls_picker_add("Keep editing", ""); ls_picker_as(LS_PICK_DO);
        ls_picker_add("Discard edits", ""); ls_picker_as(LS_PICK_ERASE);
        return true;
    }
    go(P_LIST);
    return true;
}

static void dry(void)
{
    if (!rt_svc_dry(&U.draft)) { say(true, "Not enough memory for a dry run now"); return; }
    go(P_DRY);
    U.back = P_RULE;
}

static void press(char c)
{
    U.msg[0] = 0;
    if (c == 'b') { back(); return; }
    switch (U.page) {
    case P_LIST:
        if (c == 'o') rt_svc_power(!rt_svc_on());
        if (c == 'n') new_menu();
        if (c == 'h') { s_mine = false; U.back = P_LIST; go(P_HIST); }
        if (c == 'p') go(P_PLACES);
        break;
    case P_RULE:
        if (c == 'a') add_menu();
        if (c == 'o') {
            rt_set_enabled(&U.draft, !rt_enabled(&U.draft));
            keep();
            if (rt_enabled(&U.draft) && !U.err.msg[0] && !rt_svc_on()) {
                ls_picker_open("ROUTINES ARE OFF", power_done);
                ls_picker_add("Turn them on", ""); ls_picker_as(LS_PICK_DO);
                ls_picker_add("Leave them off", ""); ls_picker_as(LS_PICK_DO);
            }
        }
        if (c == 'r') { if (rt_svc_fire(U.slot)) say(false, "Running its steps now"); else say(true, "It is still busy"); }
        if (c == 'd') dry();
        if (c == 'n') ls_keyboard_open("NAME", U.draft.name, RT_NAME_CAP - 1, renamed);
        if (c == 'u') { U.draft = U.was; keep(); }
        if (c == 'x') {
            ls_picker_open("DELETE THIS RULE?", delete_done);
            ls_picker_add("Keep it", ""); ls_picker_as(LS_PICK_DO);
            ls_picker_add("Delete it", "its file goes too"); ls_picker_as(LS_PICK_ERASE);
        }
        break;
    case P_LINE: {
        rt_routine_t *r = &U.draft;
        if (c == 'c') choose_verb(r->st[U.line].kind, -1);
        if (c == 't') { rt_stmt_t s = r->st[U.line]; s.negate = !s.negate; apply(&s); }
        if (c == 'e' || c == 'l') {
            const int o = U.line + (c == 'l' ? 1 : -1);
            if (o >= 0 && o < r->lines && rt_section_of(r, o) == rt_section_of(r, U.line)) { const rt_stmt_t t = r->st[o]; r->st[o] = r->st[U.line]; r->st[U.line] = t; U.line = o; keep(); }
        }
        if (c == 'x') {
            /* the last step of ON EXIT or ELSE takes its heading along */
            const int sec = rt_section_of(r, U.line);
            int n = 0;
            for (int i = 0; i < r->lines; i++) n += rt_section_of(r, i) == sec;
            if (sec > 0 && n == 1) rt_remove(r, rt_find(r, sec == 1 ? RT_ON_EXIT : RT_ELSE));
            else rt_remove(r, U.line);
            keep();
            go(P_RULE);
        }
        if (c >= '1' && c < '1' + RT_PIECES) part(c - '1');
        break;
    }
    case P_HIST: if (c == 'a') { s_mine = !s_mine; s_first = 0; } break;
    case P_DRY: if (c == 'a') dry(); break;
    case P_PLACES: if (c == 'a') ls_keyboard_open_lower("NAME OF THIS PLACE", "", 23, place_named); break;
    default: break;
    }
}

/* The keys of the line page: its parts, then MUST BE, then SOMETHING ELSE. */
static void chip(int i)
{
    const rt_stmt_t *s = &U.draft.st[U.line];
    const int n = rt_pieces(s, U.part, RT_PIECES);
    if (i < n) press((char)('1' + i));
    else press(s->kind == RT_IF && i == n ? 't' : 'c');
}

static void tap(int id)
{
    U.msg[0] = 0;
    if (U.page == P_LIST && id >= SHELF) new_done(id - SHELF);
    else if (U.page == P_LIST) open_rule(id);
    else if (U.page == P_RULE && id == 900) { s_mine = true; U.back = P_RULE; go(P_HIST); }
    else if (U.page == P_RULE) { U.line = id; go(P_LINE); }
    else if (U.page == P_PLACES) place_menu(id);
}

static void enter(void)
{
    if (!rt_svc_start()) return;
    if (U.page != P_LIST && U.page != P_RULE) U.page = P_LIST;
    s_focus = -1;
}

static void draw(tui_surface *sf, tui_rect a)
{
    switch (U.page) {
    case P_RULE: draw_rule(sf, a); break;
    case P_LINE: draw_line(sf, a); break;
    case P_HIST: draw_history(sf, a); break;
    case P_DRY: draw_dry(sf, a); break;
    case P_PLACES: draw_places(sf, a); break;
    default: draw_list(sf, a); break;
    }
}

static bool key(ls_tk_t k, char c)
{
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) return back();
    if (k == LS_TK_TAB) { ls_btn_navigate(k, &s_slot, &s_focus, U.page == P_LINE); return true; }
    if (k == LS_TK_UP || k == LS_TK_DOWN || k == LS_TK_LEFT || k == LS_TK_RIGHT) {
        if (U.page == P_LINE || s_focus >= 0) { ls_btn_navigate(k, &s_slot, &s_focus, U.page == P_LINE); return true; }
        const int d = k == LS_TK_DOWN || k == LS_TK_RIGHT ? 1 : -1;
        if (!s_hits) { s_first += d * 3; if (s_first < 0) s_first = 0; return true; }
        if (U.page == P_RULE && s_sel < s_hits) {       /* below the last line that can be changed the page only scrolls */
            const int low = s_total - s_list.h;
            if (d > 0 && s_sel == s_hits - 1 && s_first < low) { s_first = s_first + 3 < low ? s_first + 3 : low; return true; }
            if (d < 0 && s_first > U.hit[s_sel].y) { s_first = s_first - 3 > U.hit[s_sel].y ? s_first - 3 : U.hit[s_sel].y; return true; }
        }
        s_sel += d;
        if (s_sel < 0) s_sel = 0;
        if (s_sel >= s_hits) s_sel = s_hits - 1;
        if (s_sel < (int)(sizeof(U.hit) / sizeof(U.hit[0]))) {      /* bring it on the glass */
            const hit_t *h = &U.hit[s_sel];
            if (h->y < s_first) s_first = h->y;
            if (h->y + h->h > s_first + s_list.h) s_first = h->y + h->h - s_list.h;
        }
        return true;
    }
    if (k == LS_TK_ENTER) {
        if (s_focus >= 0) {
            if (s_slot == 0 && ls_btn_enabled(0, s_focus) && s_focus < s_nkeys) press(s_keys[s_focus].key);
            else if (s_slot == 1 && U.page == P_LINE) chip(s_focus);
        } else if (s_sel < s_hits && s_sel < (int)(sizeof(U.hit) / sizeof(U.hit[0]))) tap(U.hit[s_sel].id);
        return true;
    }
    if (k != LS_TK_CHAR || !c) return false;
    for (int i = 0; i < s_nkeys; i++) if (s_keys[i].key == c) { if (!s_keys[i].dim) press(c); return true; }
    if (U.page == P_LINE && strchr("12345ct", c)) { press(c); return true; }
    return false;
}

static bool touch(int x, int y)
{
    int i = ls_btn_hit(x, y);
    if (i >= 0) { if (ls_btn_enabled(0, i) && i < s_nkeys) press(s_keys[i].key); return true; }
    if (U.page == P_LINE) {
        i = ls_btn_hit_slot(x, y, 1);
        if (i >= 0) chip(i);
        return true;
    }
    if (ls_open_key_hit(x, y)) { s_focus = -1; return key(LS_TK_ENTER, 0); }
    if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
    if (!tui_rect_contains(s_list, x, y)) return true;
    const int row = y - s_list.y + s_first;
    for (i = 0; i < s_hits && i < (int)(sizeof(U.hit) / sizeof(U.hit[0])); i++) {
        const hit_t *h = &U.hit[i];
        if (x >= h->x && x < h->x + h->w && row >= h->y && row < h->y + h->h) { s_sel = i; tap(h->id); return true; }
    }
    return true;
}

const ls_tui_screen_t ls_scr_routines = { .name = "ROUTINES", .enter = enter, .draw = draw, .key = key, .touch = touch };
