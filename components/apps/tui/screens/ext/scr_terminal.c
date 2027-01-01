/* TERMINAL: the console's commands on the board's own screen and keyboard.
   ls_term.h says where they run; this is the scrollback, the line being
   typed, and a few buttons for when there is no keyboard. */

#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_keyboard.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_motion.h"
#include "../../ls_term.h"
#include "../../ls_braille.h"
#include "ls_vitals.h"
#include "core/ls_tz.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"

#include <sys/stat.h>
#include <time.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"

#define A(fg, bg) TUI_ATTR(fg, bg)

EXT_RAM_BSS_ATTR static char              s_view[LS_TERM_SCROLL_BYTES + 1];
EXT_RAM_BSS_ATTR static ls_term_history_t s_hist;
EXT_RAM_BSS_ATTR static char              s_in[LS_TERM_INPUT_MAX + 1];
EXT_RAM_BSS_ATTR static char              s_draft[LS_TERM_INPUT_MAX + 1];
EXT_RAM_BSS_ATTR static char              s_last[LS_TERM_INPUT_MAX + 1];
EXT_RAM_BSS_ATTR static char              s_note[64];
static uint32_t s_view_gen;
static bool     s_view_ok;
static int      s_hist_at;       /* 0: the line being typed; n: the n-th newest */
static int      s_back;          /* rows scrolled back from the newest */
static int      s_page = 8;      /* rows one scroll moves; set by draw */
static ls_drag_scroll_t s_drag;  /* a finger carrying the scrollback */
static bool     s_runner;
static int      s_bar_n;
static tui_rect s_out_hit, s_in_hit;

/* The field's usual first questions, one tap each, shown in the empty part
   of the scrollback: with no keyboard, KEYS and typing "crumb log" on glass
   was the slow way to read a fault. None of them changes anything. */
static const struct { const char *cmd, *note; } QUICK[] = {
    { "version", "this build" },  { "status", "radio now" },
    { "heap", "memory" },         { "power", "battery" },
    { "crumb log", "faults" },    { "crash", "last dump" },
    { "bootlog", "this boot" },   { "help", "every command" },
};
#define QUICK_N ((int)(sizeof(QUICK) / sizeof(QUICK[0])))
/* One more after them, "again": the last command back in the keyboard, so
   a finger has history too. It opens the keys; OK runs it. */
static tui_rect s_quick_hit[QUICK_N + 1];
static int      s_quick_n;

/* Every command the console has, by name, read once a visit: the console has
   no list to hand out, only what completes a letter. */
#define NAMES_MAX 320
EXT_RAM_BSS_ATTR static char     s_names[5120];
EXT_RAM_BSS_ATTR static uint16_t s_name[NAMES_MAX];
EXT_RAM_BSS_ATTR static struct { tui_rect r; int16_t name; } s_pick_hit[160];
static int      s_name_n, s_pick_n, s_grid_top;
static bool     s_grid;                        /* the commands are up in place of the output */
static ls_slide_pick_t s_grid_drag;
static int s_grid_sel, s_grid_name = -1;       /* the command a finger slid to, and its name */
static tui_rect s_run_hit;

/* WATCH runs the last command again and again and lights what changed since
   the time before. */
#define WATCH_US 3000000
EXT_RAM_BSS_ATTR static char s_was[LS_TERM_SCROLL_BYTES + 1];
static bool     s_watch, s_watch_ran;
static int64_t  s_watch_at, s_run_at;

/* Text, and the column after it. */
static int put(tui_surface *sf, tui_rect clip, int x, int y, const char *t, uint8_t at)
{
    tui_put_str(sf, clip, x, y, t, at);
    return x + (int)strlen(t);
}

static void names_load(void)
{
    if (s_name_n) return;
    size_t used = 0;
    EXT_RAM_BSS_ATTR static char list[2048];
    char one[LS_TERM_INPUT_MAX + 2];
    for (char c = '0'; c <= 'z'; c++) {
        const char w[2] = { c, 0 };
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')) || !ls_term_complete(w, one, sizeof(one), list, sizeof(list))) continue;
        for (char *p = list; *p && s_name_n < NAMES_MAX;) {
            const size_t n = strcspn(p, " ");
            if (n && used + n + 1 < sizeof(s_names)) {
                int at = s_name_n++;
                memcpy(s_names + used, p, n);
                s_names[used + n] = 0;
                while (at && strcmp(s_names + s_name[at - 1], s_names + used) > 0) { s_name[at] = s_name[at - 1]; at--; }
                s_name[at] = (uint16_t)used;
                used += n + 1;
            }
            p += n;
            while (*p == ' ') p++;
        }
    }
}

/* ------------------------------------------------------------- the line */

static void set_input(const char *text)
{
    snprintf(s_in, sizeof(s_in), "%s", text ? text : "");
}

static void run(const char *text)
{
    char line[LS_TERM_INPUT_MAX + 1];      /* text may be s_in, cleared below */
    while (*text == ' ') text++;
    snprintf(line, sizeof(line), "%s", text);
    if (ls_term_busy()) {
        LS_SNPRINTF(t_scr_terminal_still_running_40s, s_note, sizeof(s_note), "still running '%.40s'", s_last);
        return;
    }
    char echo[LS_TERM_INPUT_MAX + 16];
    snprintf(echo, sizeof(echo), "%s%s\n", LS_TERM_PROMPT, line);
    s_note[0] = '\0';
    s_back = 0;
    s_hist_at = 0;
    s_grid = false;
    set_input("");
    if (!*line) { ls_term_out(echo); return; }
    ls_term_history_add(&s_hist, line);
    if (!strcmp(line, "clear") || !strcmp(line, "cls")) { ls_term_clear(); return; }
    ls_term_out(echo);
    if (!s_runner) s_runner = ls_term_start();
    if (!s_runner) {
        ls_term_out(LS_TEXT(t_scr_terminal_no_internal_memory_for, "no internal memory for the command runner; stop a radio in RADIOS and try again\n"));
        return;
    }
    if (strcmp(s_last, line)) s_watch = false;
    snprintf(s_last, sizeof(s_last), "%s", line);
    s_run_at = esp_timer_get_time();
    if (!ls_term_submit(line)) ls_term_out(LS_TEXT(t_scr_terminal_the_command_runner_is, "the command runner is not ready\n"));
}

static void history(int dir)
{
    int at = s_hist_at + dir;
    if (at < 0) at = 0;
    if (at == s_hist_at) return;
    if (at > 0 && !ls_term_history_get(&s_hist, at)) return;   /* past the oldest */
    if (s_hist_at == 0 && at > 0) snprintf(s_draft, sizeof(s_draft), "%s", s_in);
    s_hist_at = at;
    set_input(at ? ls_term_history_get(&s_hist, at) : s_draft);
}

static void complete(void)
{
    char out[LS_TERM_INPUT_MAX + 2];
    EXT_RAM_BSS_ATTR static char list[512];
    const int n = ls_term_complete(s_in, out, sizeof(out), list, sizeof(list));
    if (n == 1) {
        set_input(out);
    } else if (n > 1) {
        char echo[LS_TERM_INPUT_MAX + 16];
        snprintf(echo, sizeof(echo), "%s%s\n", LS_TERM_PROMPT, s_in);
        ls_term_out(echo);
        ls_term_out(list);
        ls_term_out("\n");
        s_back = 0;
    } else {
        LS_SNPRINTF(t_scr_terminal_no_command_starts_30s, s_note, sizeof(s_note), "no command starts '%.30s'", s_in);
    }
}

static void keys_done(const char *text)
{
    set_input(text);
    run(s_in);
}

/* A command from the grid or the row over the line: into the line, to be
   run or added to. */
static void take_name(int i)
{
    char line[LS_TERM_INPUT_MAX + 1];
    snprintf(line, sizeof(line), "%s", s_names + s_name[i]);
    set_input(line);
    s_hist_at = 0;
    s_note[0] = '\0';
    s_grid = false;
}

static void open_keys(void)
{
    ls_keyboard_open_plain("COMMAND", s_in, LS_TERM_INPUT_MAX, keys_done);
}

static void scroll(int rows)
{
    s_back += rows;
    if (s_back < 0) s_back = 0;           /* draw caps the other end */
}

/* ------------------------------------------------------------- the bar */

/* The scrollback as a file on the card, for reading at a desk. */
static void save_text(void)
{
    char path[72];
    struct tm tm;
    const time_t now = time(NULL);
#ifdef ESP_PLATFORM
    (void)mkdir("/sdcard/logs", 0777);
#endif
    if (now > 1600000000 && ls_tz_local(now, &tm))
        snprintf(path, sizeof(path), "/sdcard/logs/term-%04d%02d%02d-%02d%02d%02d.txt", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    else snprintf(path, sizeof(path), "/sdcard/logs/term-up%lu.txt", (unsigned long)(esp_timer_get_time() / 1000000));
    FILE *f = fopen(path, "w");
    const size_t n = strlen(s_view);
    bool ok = f && fwrite(s_view, 1, n, f) == n;
    if (f && fclose(f)) ok = false;
    if (ok && ls_tui_is_square()) snprintf(s_note, sizeof(s_note), "saved in the logs folder: %s", path + 13);
    else if (ok) snprintf(s_note, sizeof(s_note), "saved %s", path + 8);
    else snprintf(s_note, sizeof(s_note), "not saved: the card did not take it");
}

static void watch_toggle(void)
{
    s_watch = !s_watch && s_last[0];
    s_watch_ran = false;
    s_watch_at = 0;
    if (!s_last[0]) snprintf(s_note, sizeof(s_note), "run a command first");
}

/* From draw: the next round, once the last one is done. */
static void watch_tick(bool busy)
{
    if (!s_watch || busy || s_grid || s_in[0]) return;
    const int64_t now = esp_timer_get_time();
    if (s_watch_at && now - s_watch_at < WATCH_US) return;
    if (s_watch_ran) snprintf(s_was, sizeof(s_was), "%s", s_view);
    else s_was[0] = 0;
    char line[LS_TERM_INPUT_MAX + 16];
    ls_term_clear();
    snprintf(line, sizeof(line), "%s%s\n", LS_TERM_PROMPT, s_last);
    ls_term_out(line);
    if (!s_runner) s_runner = ls_term_start();
    if (!s_runner || !ls_term_submit(s_last)) { s_watch = false; return; }
    s_run_at = s_watch_at = now;
    s_watch_ran = true;
}

static void action(int i)
{
    switch (i) {
    case 0: s_grid = false; open_keys(); break;
    case 1: s_grid = !s_grid; s_grid_top = s_grid_sel = 0; break;
    case 2: watch_toggle(); break;
    case 3: save_text(); break;
    case 4: s_watch = false; ls_term_clear(); s_back = 0; break;
    default: break;
    }
}

/* The sizing rule the other pages use: three rows in a wide pane when the
   labels fit the compact form, the raised form otherwise. */
static void bar(tui_surface *sf, tui_rect *a, const ls_btn_t *btn, int n)
{
    const bool wide = a->w > a->h * 2;
    const bool thumbs = !ls_tui_keyboard_mode() && a->h >= 22;
    int h = wide ? (!thumbs && ls_btn_compact_fits(tui_rect_make(a->x, a->y, a->w, 3), btn, n) ? 3 : 4)
                 : ls_btn_raised_height(*a, n);
    if (h > a->h - 8) h = a->h > 12 ? 3 : 0;
    s_bar_n = 0;
    if (h <= 0) return;
    ls_btn_bar_raised(sf, tui_rect_make(a->x, a->y, a->w, h), btn, n, -1);
    s_bar_n = n;
    a->y += h;
    a->h -= h;
}

/* ------------------------------------------------------------ the text */

static uint8_t line_attr(const char *line)
{
    if (!strncmp(line, LS_TERM_PROMPT, sizeof(LS_TERM_PROMPT) - 1)) return A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    if (!strncmp(line, "E (", 3)) return A(TUI_RED | TUI_BRIGHT, TUI_BLACK);
    if (!strncmp(line, "W (", 3) || !strncmp(line, "unknown command", 15) || !strncmp(line, "(exit", 5))
        return A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    return A(TUI_WHITE, TUI_BLACK);
}

/* How much of a line (len bytes left) goes on a row w wide: all of it if
   it fits, else up to the last space in the row's second half, else w. */
static int wrap_take(const char *s, int len, int w)
{
    if (len <= w) return len;
    for (int sp = w; sp > w / 2; sp--)
        if (s[sp] == ' ') return sp;
    return w;
}

/* Rows of `text` wrapped at w columns: counts them all, and draws those from
   `first` into r while there is room. Returns the count. */
static int rows_of(tui_surface *sf, tui_rect r, const char *text, int w, int first)
{
    const char *q = sf && s_watch && s_was[0] ? s_was : NULL;       /* the round before, line for line */
    int row = 0;
    char cut[128];
    if (w > (int)sizeof(cut) - 1) w = (int)sizeof(cut) - 1;
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        const int len = e ? (int)(e - p) : (int)strlen(p);
        const uint8_t attr = sf ? line_attr(p) : 0;
        int off = 0;
        do {
            const int take = wrap_take(p + off, len - off, w);
            if (sf && row >= first && row - first < r.h) {
                snprintf(cut, sizeof(cut), "%.*s", take, p + off);
                tui_put_str(sf, r, r.x, r.y + row - first, cut, attr);
                const int had = q ? (int)strcspn(q, "\n") : 0;
                for (int k = 0; q && k < take; k++)
                    if (off + k >= had || q[off + k] != p[off + k])
                        tui_put_char(sf, r, r.x + k, r.y + row - first, p[off + k], A(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
            }
            row++;
            off += take;
            if (off > 0 && off < len && p[off] == ' ') off++;   /* the space it broke at */
        } while (off < len);
        p += len + (e ? 1 : 0);
        if (q) { q += strcspn(q, "\n"); if (*q) q++; }
    }
    return row;
}

/* --------------------------------------------------------- QUICK panel */

/* A prompt on a dark sea with a fin through it: this screen's own mark. */
static void quick_art(tui_surface *sf, tui_rect r, int x, int y)
{
    static const char *const ART[] = {
        ".------------------.",
        "|lakeshark> _      |",
        "|          .-'     |",
        "|        .'  /     |",
        "|      .'   /      |",
        "| ~~~~'____/~~~~~~ |",
        "|  ~~  ~~~   ~~  ~ |",
        "'------------------'",
    };
    for (int j = 0; j < 8; j++) {
        for (int i = 0; ART[j][i]; i++) {
            const char c = ART[j][i];
            uint8_t at = A(TUI_CYAN, TUI_BLACK);                       /* the frame */
            if (j == 1 && i >= 1 && i <= 12) at = A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
            else if (c == '~') at = A((i + j) % 3 ? TUI_BLUE | TUI_BRIGHT : TUI_CYAN, TUI_BLACK);
            else if (j >= 2 && j <= 5 && i > 0 && i < 19) at = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);   /* the fin */
            tui_put_char(sf, r, x + i, y + j, c, at);
        }
    }
}

/* Drawn into r (the bottom of the scrollback) only while the output above
   leaves room; the hit boxes go with it. */
static void quick(tui_surface *sf, tui_rect r, bool art)
{
    s_quick_n = 0;
    const int gx = art ? r.x + 22 : r.x;
    const int gw = r.x + r.w - gx;
    const int cols = gw >= 48 ? 3 : 2;
    const int cw = gw / cols;
    if (cw < 14) return;
    /* header rule: what this is, in the house's dim frame colour */
    for (int i = 0; i < r.w; i++) tui_put_char(sf, r, r.x + i, r.y, '-', A(TUI_CYAN, TUI_BLACK));
    tui_put_str(sf, r, r.x + 2, r.y, " QUICK ", A(TUI_BLACK, TUI_GREEN));
    if (art) quick_art(sf, r, r.x, r.y + 1);
    const int n = QUICK_N + (s_last[0] ? 1 : 0);
    for (int k = 0; k < n; k++) {
        const int cx = gx + (k % cols) * cw, cy = r.y + 1 + (k / cols) * 2;
        if (cy + 1 >= r.y + r.h) break;
        const bool again = k == QUICK_N;
        const tui_rect f = tui_rect_make(cx, cy, cw - 1, 2);
        static const uint8_t HUE[] = { TUI_CYAN, TUI_GREEN, TUI_MAGENTA, TUI_YELLOW, TUI_RED, TUI_RED, TUI_BLUE, TUI_WHITE, TUI_GREEN };
        const uint8_t hue = HUE[k];
        if ((k / cols + k % cols) % 2 == 0) ls_fill_dither(sf, f, LS_DITHER_LIGHT, hue);     /* neighbours apart, no gap spent */
        tui_put_char(sf, r, cx, cy, '|', A(hue | TUI_BRIGHT, TUI_BLACK));
        tui_put_char(sf, r, cx, cy + 1, '|', A(hue | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, f, cx + 2, cy, again ? "again" : QUICK[k].cmd, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, f, cx + 2, cy + 1, again ? s_last : QUICK[k].note, A(hue | TUI_BRIGHT, TUI_BLACK));
        s_quick_hit[k] = f;
        s_quick_n = k + 1;
    }
}

/* ------------------------------------------------------ memory, always on */

/* One pool: what is free now, the least it has been, and the last minutes,
   two samples a cell over two rows, scaled to its own low and high. */
static void pool(tui_surface *sf, tui_rect r, const char *name, uint32_t caps, uint32_t low, const ls_trend_t *t, uint8_t hue)
{
    char v[24];
    const unsigned now = (unsigned)heap_caps_get_free_size(caps);
    int x = put(sf, r, r.x, r.y, name, A(hue, TUI_BLACK)) + 1;
    snprintf(v, sizeof(v), now >= 1u << 20 ? "%.1f MB" : "%.0f KB", now >= 1u << 20 ? now / 1048576.0 : now / 1024.0);
    tui_put_str(sf, r, x, r.y, v, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (low) {
        snprintf(v, sizeof(v), low >= 1u << 20 ? "low %.1f" : "low %.0f", low >= 1u << 20 ? low / 1048576.0 : low / 1024.0);
        if (r.w >= 24) tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(v), r.y, v, LS_ATTR_DIM);
    }
    const int n = ls_trend_len(t), cols = r.w - 1;
    if (n < 2) { for (int i = 0; i < cols; i += 2) tui_put_char(sf, r, r.x + i, r.y + 2, '.', LS_ATTR_FAINT); return; }
    const int lo = ls_trend_min(t, cols * 2), hi = ls_trend_max(t, cols * 2);
    for (int c = 0; c < cols; c++) {
        uint8_t bits[2] = { 0, 0 };
        for (int h = 0; h < 2; h++) {
            const int back = (cols - 1 - c) * 2 + 1 - h;
            if (back >= n) continue;
            const int lv = hi > lo ? 1 + (ls_trend_at(t, back) - lo) * 7 / (hi - lo) : 4;
            bits[1] |= ls_braille_column((unsigned)(lv > 4 ? 4 : lv), h);
            if (lv > 4) bits[0] |= ls_braille_column((unsigned)(lv - 4), h);
        }
        if (bits[0]) ls_braille_put(sf, r, r.x + c, r.y + 1, (int16_t)(0x2800 | bits[0]), A(hue | TUI_BRIGHT, TUI_BLACK));
        if (bits[1]) ls_braille_put(sf, r, r.x + c, r.y + 2, (int16_t)(0x2800 | bits[1]), A(hue, TUI_BLACK));
    }
}
static void vitals(tui_surface *sf, tui_rect r)
{
    const int n = r.w >= 72 ? 3 : 2, w = r.w / n;
    pool(sf, tui_rect_make(r.x, r.y, w - 1, 3), "RAM", MALLOC_CAP_INTERNAL, ls_vitals_internal_low(), ls_vitals_internal(), TUI_GREEN);
    if (n == 3) pool(sf, tui_rect_make(r.x + w, r.y, w - 1, 3), "DMA", MALLOC_CAP_DMA, ls_vitals_dma_low(), ls_vitals_dma(), TUI_YELLOW);
    pool(sf, tui_rect_make(r.x + w * (n - 1), r.y, r.w - w * (n - 1), 3), "PSRAM", MALLOC_CAP_SPIRAM, ls_vitals_psram_low(), ls_vitals_psram(), TUI_MAGENTA);
}

/* ------------------------------------------------------- the commands */

static uint8_t name_hue(const char *s)
{
    static const uint8_t H[] = { TUI_CYAN, TUI_GREEN, TUI_YELLOW, TUI_MAGENTA, TUI_BLUE };
    return H[(unsigned char)s[0] % 5];
}
static bool name_fits(int i) { return !strncmp(s_names + s_name[i], s_in, strlen(s_in)); }

/* Every command that starts with what is typed, two rows each to be pressed. */
static void grid_draw(tui_surface *sf, tui_rect r)
{
    int n = 0;
    s_pick_n = 0;
    s_grid_name = -1;
    for (int i = 0; i < s_name_n; i++) n += name_fits(i);
    if (n) ls_open_key(sf, &r, "TAKE IT", TUI_GREEN);
    const int cols = r.w / 15 > 0 ? r.w / 15 : 1, fit = r.h / 2, rows = (n + cols - 1) / cols;
    if (s_grid_sel >= n) s_grid_sel = 0;
    int at = s_grid_sel / cols;
    if (ls_slide_view(&s_grid_drag, r, 2, &s_grid_top, rows, fit, &at)) {
        int sc, sr, c, y;
        ls_tui_touch_held(&sc, &sr, &c, &y);
        c = c < r.x ? 0 : (c - r.x) * cols / r.w;
        s_grid_sel = at * cols + (c < cols ? c : cols - 1);
        if (s_grid_sel >= n) s_grid_sel = n - 1;
    }
    if (!n) tui_put_str(sf, r, r.x, r.y, "no command starts with that", LS_ATTR_DIM);
    for (int i = 0, k = -1; i < s_name_n; i++) {
        if (!name_fits(i)) continue;
        k++;
        if (k == s_grid_sel) s_grid_name = i;
        const int row = k / cols - s_grid_top, c = k % cols;
        if (row < 0 || row >= fit) continue;
        const tui_rect f = tui_rect_make(r.x + r.w * c / cols, r.y + row * 2, r.w * (c + 1) / cols - r.w * c / cols - 1, 2);
        const char *s = s_names + s_name[i];
        const uint8_t hue = name_hue(s);
        if ((k / cols + c) % 2 == 0) ls_fill_dither(sf, f, LS_DITHER_LIGHT, hue);
        tui_put_char(sf, f, f.x, f.y, '|', A(hue | TUI_BRIGHT, TUI_BLACK));
        tui_put_char(sf, f, f.x, f.y + 1, '|', A(hue | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, f, f.x + 2, f.y, s, k == s_grid_sel && !ls_tui_compact() ? ls_ink(LS_INK_SELECT, A(TUI_BLACK, hue | TUI_BRIGHT)) : A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        if (s_pick_n < (int)(sizeof(s_pick_hit) / sizeof(s_pick_hit[0]))) { s_pick_hit[s_pick_n].r = f; s_pick_hit[s_pick_n++].name = (int16_t)i; }
    }
    if (rows > fit)
        for (int i = 0; i < r.h; i++) {
            const bool on = i * rows >= s_grid_top * r.h && i * rows < (s_grid_top + fit) * r.h;
            tui_put_char(sf, tui_rect_make(r.x, r.y, r.w + 2, r.h), r.x + r.w, r.y + i, on ? '#' : ':', on ? A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_FAINT);
        }
}

/* The line's own guesses: what starts like the word being typed. */
static bool guesses_draw(tui_surface *sf, tui_rect r)
{
    if (!s_in[0] || strchr(s_in, ' ')) return false;
    int x = r.x;
    for (int i = 0; i < s_name_n; i++) {
        const char *s = s_names + s_name[i];
        const int w = (int)strlen(s) + 4;
        if (!name_fits(i) || !strcmp(s, s_in)) continue;
        if (x + w > r.x + r.w) break;
        const tui_rect f = tui_rect_make(x, r.y, w - 1, 2);
        ls_fill_dither(sf, f, LS_DITHER_LIGHT, name_hue(s));
        tui_put_str(sf, f, x + 1, r.y, s, A(name_hue(s) | TUI_BRIGHT, TUI_BLACK));
        s_pick_hit[s_pick_n].r = f; s_pick_hit[s_pick_n++].name = (int16_t)i;
        x += w;
        if (s_pick_n >= 12) break;
    }
    return x > r.x;
}

/* ----------------------------------------------------------- the screen */

static void enter(void)
{
    s_runner = ls_term_start();
    if (!ls_tui_is_square()) names_load();      /* the square page reads them when they are asked for */
    s_grid = s_watch = false;
    s_note[0] = '\0';
}

static void leave(void)
{
    s_watch = s_grid = false;
    ls_term_stop();
    s_runner = false;
}

#if LS_TUI_HAS_COMPACT
static EXT_RAM_BSS_ATTR ls_dui_keys_t s_dkeys;
static bool s_desk;
#endif

/* ------------------------------------------------------ a square face -- */

/* The output with the glass to itself, four questions under it, and the
   line being typed as a key with RUN (or the last command again) beside it.
   The other questions are on the sheet; sideways goes through history. */
static tui_rect s_sq_run;
static const struct { const char *label, *value, *cmd; } SQ_ASK[] = {
    { "STATUS", "radio", "status" }, { "HEAP", "memory", "heap" }, { "ERRORS", "log", "crumb log" }, { "POWER", "battery", "power" },
}, SQ_DECK[] = {
    { "VERSION", "BUILD", "version" }, { "CRASH", "LAST", "crash" }, { "BOOTLOG", "THIS", "bootlog" }, { "COMMANDS", "ALL", NULL }, { "CLEAR", "GLASS", "clear" },
};
/* The commands by name, up in place of the output: keys to pick from, a row
   that goes to a letter, and what is done with the output under them. */
#define SQ_JUMPS 6
static tui_rect s_sq_jump[SQ_JUMPS];
static int      s_sq_jump_to[SQ_JUMPS], s_sq_jumps;
static bool     s_sq_all;                       /* a finished word in the line hides no name */
static void sq_grid_open(void)
{
    int n = 0;
    names_load();
    for (int i = 0; i < s_name_n; i++) n += name_fits(i);
    s_sq_all = n < 2;
    s_grid = true;
    s_grid_top = 0;
}
static void sq_grid_draw(tui_surface *sf, tui_rect r)
{
    EXT_RAM_BSS_ATTR static int16_t at[NAMES_MAX];
    int n = 0;
    for (int i = 0; i < s_name_n; i++) if (s_sq_all || name_fits(i)) at[n++] = (int16_t)i;
    const int rows = (n + 2) / 3;
    s_sq_jumps = rows * 3 > r.h ? SQ_JUMPS : 0;
    if (s_sq_jumps) { r.y += 3; r.h -= 3; }
    const int fit = r.h / 3, last = rows > fit ? rows - fit : 0;
    (void)ls_drag_scroll(&s_grid_drag.drag, r, 3, &s_grid_top, rows, fit);
    if (s_grid_top > last) s_grid_top = last;
    if (s_grid_top < 0) s_grid_top = 0;
    int on = 0;
    for (int g = 0; g < s_sq_jumps; g++) {
        s_sq_jump_to[g] = last * g / (SQ_JUMPS - 1);
        if (s_sq_jump_to[g] <= s_grid_top) on = g;
    }
    for (int g = 0; g < s_sq_jumps; g++) {
        const char t[2] = { (char)toupper((unsigned char)s_names[s_name[at[s_sq_jump_to[g] * 3]]]), 0 };
        const int x0 = r.w * g / SQ_JUMPS, x1 = r.w * (g + 1) / SQ_JUMPS;
        s_sq_jump[g] = tui_rect_make(r.x + x0, r.y - 3, x1 - x0, 3);
        sq_key(sf, s_sq_jump[g], s_sq_jump[g], t, NULL, g == on ? TUI_YELLOW : TUI_WHITE, g == on);
    }
    for (int k = s_grid_top * 3; k < n && k < (s_grid_top + fit) * 3; k++) {
        const int c = k % 3, x0 = r.w * c / 3, x1 = r.w * (c + 1) / 3;
        const tui_rect f = tui_rect_make(r.x + x0, r.y + (k / 3 - s_grid_top) * 3, x1 - x0, 3);
        const char *s = s_names + s_name[at[k]];
        sq_key(sf, f, f, s, NULL, name_hue(s), false);
        s_pick_hit[s_pick_n].r = f;
        s_pick_hit[s_pick_n++].name = at[k];
    }
    if (!n) tui_put_str(sf, r, r.x + 1, r.y + 1, "no command starts with that", SQ_BRIGHT(TUI_YELLOW));
    sq_place(sf, tui_rect_make(r.x, r.y, r.w + 1, fit * 3), s_grid_top, rows, fit, TUI_GREEN);
}
static void draw_square(tui_surface *sf, tui_rect a)
{
    char t[LS_TERM_INPUT_MAX + 24];
    ls_btn_t deck[5];
    watch_tick(ls_term_busy());
    const bool busy = ls_term_busy();
    for (int i = 0; i < 5; i++) deck[i] = (ls_btn_t){ SQ_DECK[i].label, SQ_DECK[i].value, 0, i == 3 && s_grid, busy && i != 3, false };
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), deck, 5, -1);

    if (!s_view_ok || ls_term_gen() != s_view_gen) {
        s_view_gen = ls_term_gen();
        ls_term_text(s_view, sizeof(s_view));
        s_view_ok = true;
    }
    const int foot = a.y + a.h - 4, ask = foot - 4;
    const tui_rect out = tui_rect_make(a.x + 1, a.y, a.w - 3, ask - a.y);
    s_page = out.h - 2;
    if (s_grid) sq_grid_draw(sf, tui_rect_make(a.x + 1, a.y, a.w - 2, ask - a.y));
    else {
        const int total = rows_of(NULL, out, s_view, out.w, 0), most = total > out.h ? total - out.h : 0;
        if (s_back > most) s_back = most;
        int first = most - s_back;
        if (ls_drag_scroll(&s_drag, out, 1, &first, total, out.h)) s_back = most - first;
        rows_of(sf, out, s_view, out.w, most - s_back);
        sq_place(sf, tui_rect_make(a.x, a.y, a.w - 1, out.h), most - s_back, total, out.h, s_back ? TUI_YELLOW : TUI_GREEN);
        s_out_hit = out;
        if (!total) quick_art(sf, out, out.x + (out.w - 20) / 2, a.y + 4);
    }

    s_quick_n = 4;
    for (int i = 0; i < 4; i++) {
        const tui_rect row = tui_rect_make(a.x + 1, ask, a.w - 2, 4);
        if (s_grid) {
            const bool can = i == 0 || (i == 1 ? s_last[0] : i == 2 ? s_view[0] : !busy);
            static const char *const KEY[] = { "OUTPUT", "WATCH", "SAVE", "HELP" };
            sq_slot(sf, row, 4, i, &s_quick_hit[i], KEY[i], i == 0 ? "back" : i == 1 ? s_last[0] ? s_last : "nothing" : i == 2 ? "to card" : "in words",
                   !can ? TUI_WHITE : i == 0 ? TUI_GREEN : i == 1 ? TUI_YELLOW : TUI_CYAN, i == 1 && s_watch);
        } else sq_slot(sf, row, 4, i, &s_quick_hit[i], SQ_ASK[i].label, SQ_ASK[i].value, busy ? TUI_WHITE : TUI_CYAN, busy && !strcmp(s_last, SQ_ASK[i].cmd));
    }

    /* the line, its end kept in sight, over what is running or went wrong */
    const bool some = busy || s_in[0] || s_last[0];      /* AGAIN comes with the first command */
    const bool watch = s_watch && !s_in[0];
    s_in_hit = tui_rect_make(a.x + 1, foot, some ? 30 : a.w - 2, 4);
    s_sq_run = some ? tui_rect_make(a.x + 32, foot, a.w - 33, 4) : (tui_rect){0};
    ls_rframe(sf, a, s_in_hit, '-', SQ_BRIGHT(s_note[0] || !s_runner ? TUI_YELLOW : TUI_GREEN));
    const tui_rect in = tui_rect_make(s_in_hit.x + 2, foot + 1, s_in_hit.w - 4, 2);
    const int len = (int)strlen(s_in), room = in.w - 3;
    if (s_note[0] && !len && !busy && s_runner && (int)strlen(s_note) > room) {      /* long news takes the line's row too */
        const int cut = wrap_take(s_note, (int)strlen(s_note), in.w);
        snprintf(t, sizeof(t), "%.*s", cut, s_note);
        tui_put_str(sf, in, in.x, in.y, t, SQ_INK(TUI_YELLOW));
        tui_put_str(sf, in, in.x, in.y + 1, s_note + cut + (s_note[cut] == ' '), SQ_INK(TUI_YELLOW));
    } else {
    tui_put_str(sf, in, in.x, in.y, ">", SQ_BRIGHT(TUI_GREEN));
    tui_put_str(sf, in, in.x + 2, in.y, len > room ? s_in + (len - room) : s_in, SQ_BRIGHT(TUI_WHITE));
    tui_put_char(sf, in, in.x + 2 + (len > room ? room : len), in.y, '_', SQ_BRIGHT(TUI_GREEN));
    if (watch && s_runner) snprintf(t, sizeof(t), "watching %s", s_last);
    else if (busy) snprintf(t, sizeof(t), "running %s", s_last);
    else if (!s_runner) snprintf(t, sizeof(t), "low memory, stop a radio");
    else if (s_note[0]) snprintf(t, sizeof(t), "%s", s_note);
    else if (s_hist_at) snprintf(t, sizeof(t), "%d back in history", s_hist_at);
    else t[0] = 0;
    tui_put_str(sf, in, in.x + 2, in.y + 1, t, SQ_INK(busy || watch || s_note[0] || !s_runner ? TUI_YELLOW : TUI_WHITE));
    }
    if (watch) sq_key(sf, a, s_sq_run, "STOP", "watching", TUI_YELLOW, true);
    else sq_key(sf, a, s_sq_run, busy ? "WAIT" : len ? "RUN" : "AGAIN", busy ? "" : len ? "now" : s_last,
           len && !busy ? TUI_GREEN : TUI_CYAN, false);
}
static bool sq_touch(int x, int y)
{
    const int b = ls_btn_hit(x, y);
    if (b == 3) { if (s_grid) s_grid = false; else sq_grid_open(); return true; }
    if (b >= 0 && b < 5) { run(SQ_DECK[b].cmd); return true; }
    if (tui_rect_contains(s_in_hit, x, y)) { open_keys(); return true; }
    if (tui_rect_contains(s_sq_run, x, y)) {
        if (s_in[0]) run(s_in);
        else if (s_watch) s_watch = false;
        else if (s_last[0]) { snprintf(s_draft, sizeof(s_draft), "%s", s_last); run(s_draft); }
        return true;
    }
    if (s_grid) {
        const bool lift = ls_slide_pick_tap_is_lift(&s_grid_drag);
        for (int i = 0; i < s_sq_jumps && !lift; i++)
            if (tui_rect_contains(s_sq_jump[i], x, y)) { s_grid_top = s_sq_jump_to[i]; return true; }
        for (int i = 0; i < s_pick_n && !lift; i++)
            if (tui_rect_contains(s_pick_hit[i].r, x, y)) { take_name(s_pick_hit[i].name); return true; }
        for (int i = 0; i < 4 && !lift; i++) {
            if (!tui_rect_contains(s_quick_hit[i], x, y)) continue;
            if (i == 0) s_grid = false;
            else if (i == 1) { watch_toggle(); if (s_watch) { set_input(""); s_grid = false; } }
            else if (i == 2) { if (s_view[0]) save_text(); }
            else run("help");
            return true;
        }
        return true;
    }
    for (int i = 0; i < s_quick_n && i < 4; i++)
        if (tui_rect_contains(s_quick_hit[i], x, y)) { run(SQ_ASK[i].cmd); return true; }
    if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;
    if (tui_rect_contains(s_out_hit, x, y)) s_back = 0;      /* back to the newest */
    return true;
}
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx) return false;
    if (s_grid) return true;                        /* the names go up and down */
    history(dx > 0 ? 1 : -1);
    return true;
}

static void draw(tui_surface *sf, tui_rect a)
{
#if LS_TUI_HAS_COMPACT
    s_desk = false;
#endif
    s_out_hit = s_in_hit = s_run_hit = tui_rect_make(0, 0, 0, 0);
    s_pick_n = 0;
    if (ls_tui_is_square()) { draw_square(sf, a); return; }
    if (a.w < 24 || a.h < 10) {
        s_bar_n = 0;
        ls_panel_notice(sf, a, NULL, "Enlarge the pane", LS_TEXT(t_scr_terminal_a_running_command_keeps, "A running command keeps going"));
        return;
    }
    const bool busy = ls_term_busy();
    const ls_btn_t btn[] = {
        { "KEYS", NULL, 0, false, false },
        { "COMMANDS", NULL, 0, s_grid, false },
        { "WATCH", NULL, 0, s_watch, !s_last[0] },
        { "SAVE", NULL, 0, false, !s_view[0] },
        { "CLEAR", NULL, 0, false, false },
    };
    const bool desk = ls_tui_compact();
    tui_rect body;
    if (desk) {
        /* A desk window: the keys on one toolbar without BACK (the title
           bar closes, Esc goes home), the console on black glass the whole
           way down, the news line in the window's status bar. */
        tui_fill(sf, a, ' ', A(TUI_WHITE, TUI_BLACK));
#if LS_TUI_HAS_COMPACT
        /* A Console menu and a raised toolbar; letters are the console's. */
        const ls_btn_t dk[] = {
            { "ON-SCREEN", "keys", 0, false, false },
            { "COMMANDS", NULL, 0, s_grid, false },
            { "WATCH", NULL, 0, s_watch, !s_last[0] },
            { "SAVE", NULL, 0, false, !s_view[0] },
            { "CLEAR", "screen", 0, false, false },
        };
        s_desk = true;
        s_bar_n = 0;
        const int kh = ls_dui_keys_draw(sf, a, &s_dkeys, "Console", dk, 5, TUI_GREEN);
        a = tui_rect_make(a.x + 1, a.y + kh, a.w - 2, a.h - kh - 1);
#else
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 1), btn, 5, -1);
        s_bar_n = 5;
        a = tui_rect_make(a.x, a.y + 1, a.w, a.h - 1);
#endif
        body = tui_rect_make(a.x, a.y, a.w, a.h);
        ls_dui_glass(sf, body);
    } else {
    bar(sf, &a, btn, 5);

    body = tui_rect_make(a.x, a.y, a.w, a.h - 1);
    ls_panel_box(sf, body, NULL, TUI_GREEN);
    }
    ls_motion_busy(sf, body, busy);
    tui_rect in = tui_rect_make(body.x + 2, body.y + 1, body.w - 4, body.h - 2);
    if (in.w < 8 || in.h < 2) return;
    watch_tick(busy);
    if (!desk && in.h >= 20) {
        vitals(sf, tui_rect_make(in.x, in.y, in.w, 3));
        tui_hline(sf, body, body.x + 1, in.y + 3, body.w - 2, '-', A(TUI_GREEN, TUI_BLACK));
        in.y += 4; in.h -= 4;
    }

    if (!s_view_ok || ls_term_gen() != s_view_gen) {
        s_view_gen = ls_term_gen();
        ls_term_text(s_view, sizeof(s_view));
        s_view_ok = true;
    }
    /* the line is a key of its own height under the glass, RUN at its end */
    const int lh = !desk && in.h >= 14 ? 3 : 1;
    tui_rect out = tui_rect_make(in.x, in.y, in.w, in.h - lh);
    const bool guess = !s_grid && !busy && lh == 3 && guesses_draw(sf, tui_rect_make(out.x, out.y + out.h - 2, out.w, 2));
    if (guess) out.h -= 2;
    /* Sideways the QUICK commands have a column of their own and stay. */
    const bool side = !desk && !s_grid && out.w >= 96 && out.h >= 11;
    const int sw = 34;
    if (side) out.w -= sw + 2;
    s_page = out.h > 2 ? out.h - 2 : 1;
    const int total = rows_of(NULL, out, s_view, out.w, 0);
    const int most = total > out.h ? total - out.h : 0;
    if (s_back > most) s_back = most;
    /* Dragged from the top row: a finger moving down reaches back into
       history, up comes forward; back at the newest row it follows output. */
    int first = most - s_back;
    if (ls_drag_scroll(&s_drag, out, 1, &first, total, out.h)) s_back = most - first;
    if (s_grid) grid_draw(sf, out);
    else rows_of(sf, out, s_view, out.w, most - s_back);
    s_out_hit = out;
    /* Room under the output: the QUICK commands, until output needs it. */
    s_quick_n = 0;
    /* Three columns of keys take seven rows; the art beside them nine. In
       landscape the keys stay after a few commands, without the art. */
    const int room = out.h - total;
    const bool art = out.w >= 52 && room >= 11;
    const int qh = art || out.w < 48 ? 9 : 8;
    if (side) {
        for (int i = 0; i < out.h; i++) tui_put_char(sf, body, out.x + out.w, out.y + i, '|', A(TUI_GREEN, TUI_BLACK));
        const tui_rect q = tui_rect_make(out.x + out.w + 2, out.y, sw, out.h);
        quick(sf, q, false);
        if (out.h >= 20) quick_art(sf, q, q.x + (q.w - 20) / 2, q.y + out.h - 8);
    } else if (!busy && !s_back && !s_grid && !s_watch && room > qh) {
        quick(sf, tui_rect_make(out.x, out.y + out.h - qh, out.w, qh), art);
        /* Too narrow for the art beside the keys: above them, when tall. */
        if (out.w < 52 && out.w >= 20 && total + 19 <= out.h)
            quick_art(sf, out, out.x + (out.w - 20) / 2, out.y + out.h - 18);
    }
    if (s_back) {
        char mark[24];
        snprintf(mark, sizeof(mark), " back %d ", s_back);
        tui_put_str(sf, body, body.x + body.w - 2 - (int)strlen(mark), body.y, mark,
                    A(TUI_BLACK, TUI_YELLOW));
    }

    /* the line being typed, or what is running */
    const int y = in.y + in.h - 1;
    if (lh == 3) {
        const bool can = s_in[0] && !busy;
        tui_hline(sf, body, body.x + 1, y - 2, body.w - 2, '-', A(TUI_GREEN, TUI_BLACK));
        s_run_hit = tui_rect_make(in.x + in.w - 9, y - 1, 10, 2);
        const uint8_t face = can ? A(TUI_BLACK, TUI_GREEN | TUI_BRIGHT) : A(TUI_GREEN, TUI_BLACK);
        if (can) tui_fill(sf, s_run_hit, ' ', face);
        else ls_fill_dither(sf, s_run_hit, LS_DITHER_LIGHT, TUI_GREEN);
        tui_put_str(sf, body, s_run_hit.x + 3, y - 1, busy ? "WAIT" : " RUN", face);
        in.w -= 10;
    }
    s_in_hit = tui_rect_make(in.x, y - (lh == 3), in.w, lh == 3 ? 2 : 1);
    if (busy || (s_watch && !s_in[0])) {
        char run_line[LS_TERM_INPUT_MAX + 40];
        const int64_t t = esp_timer_get_time();
        if (busy) snprintf(run_line, sizeof(run_line), "%c %s  %.0f s", ls_motion_pip(true), s_last, (double)(t - s_run_at) / 1e6);
        else snprintf(run_line, sizeof(run_line), "WATCH %s  next in %.0f s", s_last, (double)(WATCH_US - (t - s_watch_at)) / 1e6);
        tui_put_str(sf, in, in.x, y - (lh == 3), run_line, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    } else {
        const int yy = y - (lh == 3);
        tui_put_str(sf, in, in.x, yy, LS_TERM_PROMPT, A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        const int px = in.x + (int)sizeof(LS_TERM_PROMPT) - 1;
        const int room = in.x + in.w - 1 - px;
        const int len = (int)strlen(s_in);
        const char *shown = len > room && room > 0 ? s_in + (len - room) : s_in;
        tui_put_str(sf, in, px, yy, shown, A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        const int cx = px + (int)strlen(shown);
        if (cx < in.x + in.w)
            tui_put_char(sf, in, cx, yy, LS_TUI_BLOCK_FULL, A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }

    /* the keys are on the hint row already; this line is for news */
    const char *foot = s_note[0] ? s_note
                     : !s_runner ? "low memory: stop a radio in RADIOS"
                     : "";
    if (desk) ls_tui_status_set(s_note[0] || !s_runner ? foot : "", NULL);
    else
    ls_safe_line(sf, a, a.y + a.h - 1, foot, s_note[0] || !s_runner ? A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
#if LS_TUI_HAS_COMPACT
    if (s_desk) ls_dui_keys_popup(sf, tui_rect_make(a.x - 1, a.y - 3, a.w + 2, a.h + 4), &s_dkeys);
#endif
}

static bool key(ls_tk_t k, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int r = ls_dui_keys_key(&s_dkeys, k, ch);
        if (r >= 0) { action(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    const int len = (int)strlen(s_in);
    switch (k) {
    case LS_TK_CHAR:
        if ((unsigned char)ch >= 0x20 && (unsigned char)ch < 0x7F && len < LS_TERM_INPUT_MAX) {
            s_in[len] = ch;
            s_in[len + 1] = '\0';
            s_hist_at = 0;
            s_note[0] = '\0';
            s_sq_all = false;
        }
        return true;
    case LS_TK_BACKSPACE:
        if (len) s_in[len - 1] = '\0';
        return true;
    case LS_TK_ENTER: run(s_in); return true;
    case LS_TK_ESC:
        if (len) { set_input(""); s_hist_at = 0; return true; }
        return false;                                   /* HOME */
    case LS_TK_UP:    history(1);  return true;
    case LS_TK_DOWN:  history(-1); return true;
    case LS_TK_LEFT:  scroll(s_page); return true;
    case LS_TK_RIGHT: scroll(-s_page); return true;
    case LS_TK_TAB:   complete(); return true;
    default: return false;
    }
}

static bool touch(int x, int y)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int r = ls_dui_keys_tap(&s_dkeys, x, y);
        if (r >= 0) { if (!s_dkeys.off[r]) action(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    if (ls_tui_is_square()) return sq_touch(x, y);
    int i = ls_btn_hit(x, y);
    if (i >= 0 && i < s_bar_n) { action(i); return true; }
    if (s_run_hit.w && tui_rect_contains(s_run_hit, x, y)) { if (s_in[0]) run(s_in); return true; }
    if (ls_open_key_hit(x, y)) { if (s_grid && s_grid_name >= 0) take_name(s_grid_name); return true; }
    for (int k = 0; k < s_pick_n; k++)
        if (tui_rect_contains(s_pick_hit[k].r, x, y)) {
            if (!ls_slide_pick_tap_is_lift(&s_grid_drag)) take_name(s_pick_hit[k].name);
            return true;
        }
    if (s_grid) return true;
    if (s_in_hit.w > 0 && tui_rect_contains(s_in_hit, x, y)) { open_keys(); return true; }
    const bool lift = ls_drag_scroll_tap_is_lift(&s_drag);      /* the end of a drag */
    for (int k = 0; k < s_quick_n && !lift; k++)
        if (tui_rect_contains(s_quick_hit[k], x, y)) {
            if (ls_term_busy()) return true;
            if (k < QUICK_N) run(QUICK[k].cmd);
            else { set_input(s_last); open_keys(); }
            return true;
        }
    if (s_out_hit.w > 0 && tui_rect_contains(s_out_hit, x, y)) {
        if (lift) return true;
        scroll(y < s_out_hit.y + s_out_hit.h / 2 ? s_page : -s_page);
        return true;
    }
    return true;           /* a tap anywhere else is not ENTER */
}

const ls_tui_screen_t ls_scr_terminal = {
    .name  = "TERMINAL",
    .hint  = "ENTER run  UP/DOWN history  TAB complete  LEFT/RIGHT scroll  ESC home",
    .enter = enter,
    .leave = leave,
    .draw  = draw,
    .key   = key,
    .touch = touch,
    .swipe = swipe,
};
