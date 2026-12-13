/* LOCKER: files between this board and a computer over Wi-Fi, through terminalbay.com. Two
   locker doors fill with what each side has put there (the board's and the website's bytes of
   the 200 MB); LINK shows a 6-digit code big enough to read across a desk, counting down from the
   real clock; the list says which way each file went, its size, age and days left. Uploads come
   from the card through a folder picker; downloads land in /sdcard/inbox. Network: core/ls_hub.h. */
#include "scr_locker.h"
#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_picker.h"
#include "../../ls_glyph.h"
#include "../../ls_text.h"
#include "ls_hub.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_attr.h"
#include "esp_timer.h"

#define LOCKER_WEB "terminalbay.com/locker"
#define QUOTA (200u * 1024u * 1024u)
#define TTL_D 14
#define PICK_MAX 40
#ifndef LOCKER_CARD
#define LOCKER_CARD "/sdcard"          /* the host bench names a folder */
#endif
#define CARD_LEN ((int)sizeof(LOCKER_CARD) - 1)

EXT_RAM_BSS_ATTR static struct {
    int sel, top, rows;
    tui_rect list;
    ls_drag_scroll_t drag;
    int64_t next_list;
    char del_name[64];
    char dir[160];                          /* the picker's folder */
    char pick[PICK_MAX][64];
    bool pick_dir[PICK_MAX];
    int npick;
    char inbox_have[LS_LOCKER_LIST_MAX];    /* 1: already in /sdcard/inbox at that size */
} L;

#define A(fg) TUI_ATTR((fg), TUI_BLACK)

static bool s_send;
static void (*s_options)(void);
static int s_rows[LS_LOCKER_LIST_MAX], s_count;

static int count(void) { return s_count; }

static bool page_file(int i, ls_locker_file_t *f)
{
    return i >= 0 && i < s_count && ls_locker_file(s_rows[i], f) && f->from_web != s_send;
}

static bool picked(ls_locker_file_t *f) { return page_file(L.sel, f); }

static bool is_lock_op(const char *w)
{
    static const char *const OPS[] = {"pair", "list", "upload", "pull", "unpair", "delete", "get", "locker"};
    for (unsigned i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++) if (!strcmp(w, OPS[i])) return true;
    return false;
}

static void size_str(char *o, size_t n, uint32_t b)
{
    if (b < 1024) snprintf(o, n, "%lu B", (unsigned long)b);
    else if (b < 1024 * 1024) snprintf(o, n, "%lu KB", (unsigned long)((b + 1023) / 1024));
    else snprintf(o, n, "%lu.%lu MB", (unsigned long)(b >> 20), (unsigned long)((b & 0xFFFFF) * 10 >> 20));
}

static void refresh_inbox(void)
{
    for (int i = 0; i < ls_locker_count() && i < LS_LOCKER_LIST_MAX; i++) {
        ls_locker_file_t f;
        char p[96];
        struct stat st;
        L.inbox_have[i] = 0;
        if (!ls_locker_file(i, &f) || !f.from_web) continue;
        snprintf(p, sizeof(p), "/sdcard/inbox/%s", f.name);
        L.inbox_have[i] = !stat(p, &st) && (uint32_t)st.st_size == f.size;
    }
}

void ls_locker_page_enter(bool send, void (*options)(void))
{
    s_options = options;
    if (s_send != send) { L.sel = L.top = 0; s_count = 0; }
    s_send = send;
    L.list.h = 0;
    if (L.rows < 1) L.rows = 6;
    if (!L.dir[0]) snprintf(L.dir, sizeof(L.dir), LOCKER_CARD);
    if (ls_hub_online()) ls_locker_list();
    L.next_list = esp_timer_get_time() + 15000000;
}

/* --------------------------------------------------- the card picker -- */

static void pick_open(void);

static void pick_done(int i)
{
    if (i < 0 || i >= L.npick) return;
    char p[224];
    if (!strcmp(L.pick[i], "..")) {
        char *s = strrchr(L.dir, '/');
        if (s && s != L.dir && strcmp(L.dir, LOCKER_CARD)) *s = 0;
        pick_open();
        return;
    }
    snprintf(p, sizeof(p), "%s/%s", L.dir, L.pick[i]);
    if (L.pick_dir[i]) {
        snprintf(L.dir, sizeof(L.dir), "%.159s", p);
        pick_open();
    } else ls_locker_upload(p);
}

static void pick_open(void)
{
    char title[48], det[40];
    snprintf(title, sizeof(title), "UPLOAD FROM %.30s", L.dir + ((int)strlen(L.dir) > CARD_LEN ? CARD_LEN : 0));
    ls_picker_open((int)strlen(L.dir) > CARD_LEN ? title : "UPLOAD FROM THE CARD", pick_done);
    L.npick = 0;
    int more = 0;                                      /* past what the list holds */
    if (strcmp(L.dir, LOCKER_CARD)) {
        snprintf(L.pick[0], sizeof(L.pick[0]), "..");
        L.pick_dir[0] = true;
        ls_picker_add(".. UP", "the folder above");
        L.npick = 1;
    }
    DIR *d = opendir(L.dir);
    for (int pass = 0; d && pass < 2; pass++) {        /* folders first, then files */
        rewinddir(d);
        struct dirent *e;
        while (more < 99 && (e = readdir(d))) {
            if (e->d_name[0] == '.' || strlen(e->d_name) > 63) continue;
            char p[224];
            struct stat st = {0};
            snprintf(p, sizeof(p), "%s/%s", L.dir, e->d_name);
#ifdef DT_DIR
            const bool dir = e->d_type == DT_DIR;       /* a stat per name is a directory scan each on FAT */
            if (dir != (pass == 0)) continue;
            if (L.npick >= PICK_MAX) { more++; continue; }
            if (!dir && stat(p, &st)) continue;
#else
            if (stat(p, &st)) continue;
            const bool dir = S_ISDIR(st.st_mode);
            if (dir != (pass == 0)) continue;
            if (L.npick >= PICK_MAX) { more++; continue; }
#endif
            if (dir) snprintf(det, sizeof(det), "folder");
            else {
                size_str(det, sizeof(det), (uint32_t)st.st_size);
                if ((uint32_t)st.st_size > 25u * 1024 * 1024) strncat(det, "  too big", sizeof(det) - strlen(det) - 1);
            }
            snprintf(L.pick[L.npick], sizeof(L.pick[0]), "%s", e->d_name);
            L.pick_dir[L.npick++] = dir;
            ls_picker_add(e->d_name, det);
        }
    }
    if (d) closedir(d);
    if (more) { snprintf(det, sizeof(det), "+%d%s more", more, more < 99 ? "" : "+"); ls_picker_add(det, "not listed"); }
    ls_picker_empty_reason(d ? "Nothing in this folder" : "No card, or this folder is gone");
}

/* -------------------------------------------------------------- more -- */

static void more_open(void);

static void del_done(int i)
{
    if (i == 0) ls_locker_delete(L.del_name);
}

static void unlink_done(int i)
{
    if (i == 0) ls_locker_unpair();
}

static void more_done(int i)
{
    ls_locker_file_t f;
    switch (i) {
    case 0: ls_locker_pull(); break;
    case 1:
        if (!picked(&f)) break;
        snprintf(L.del_name, sizeof(L.del_name), "%s", f.name);
        ls_picker_open("DELETE FROM THE LOCKER?", del_done);
        ls_picker_back(more_open);
        ls_picker_add("DELETE", f.name);
        ls_picker_add("CANCEL", "keep it");
        ls_picker_select(1);
        break;
    case 2: ls_locker_list(); break;
    case 3:
        ls_picker_open("UNLINK COMPUTERS?", unlink_done);
        ls_picker_back(more_open);
        ls_picker_add("UNLINK COMPUTERS", "end every website/desktop session");
        ls_picker_add("CANCEL", "keep them");
        ls_picker_select(1);
        break;
    case 4: ls_locker_pair(); break;
    default: break;
    }
}

static void more_open(void)
{
    ls_locker_file_t f;
    const bool have = picked(&f);
    ls_picker_open("LOCKER", more_done);
    ls_picker_back(s_options);
    ls_picker_add("GET ALL NEW", "website files -> /sdcard/inbox");
    ls_picker_add("DELETE", have ? f.name : "pick a file first");
    ls_picker_add("REFRESH", "ask terminalbay.com again");
    ls_picker_add("UNLINK COMPUTERS", "end every website/desktop session");
    ls_picker_add("LINK COMPUTER", "Get a pairing code");
}

/* ------------------------------------------------------------ action -- */

void ls_locker_page_options(void) { more_open(); }

static void buttons(ls_btn_t b[2])
{
    ls_locker_file_t file;
    const bool have = picked(&file);
    b[0] = s_send
        ? (ls_btn_t){.label = "UPLOAD", .value = "CARD", .key = 'u', .dim = ls_locker_ready() != 1}
        : (ls_btn_t){.label = "GET", .value = have && L.inbox_have[s_rows[L.sel]] ? "AGAIN" : "INBOX",
                     .key = 'g', .dim = !have};
    b[1] = (ls_btn_t){.label = "OPTIONS", .key = 'm', .badge = ls_locker_ready() == 0};
}

static bool act(char k)
{
    ls_locker_file_t f;
    const bool have = picked(&f);
    switch (k) {
    case 'u': if (ls_locker_ready() == 1) pick_open(); return true;
    case 'g': case '\r': if (have) ls_locker_get(f.name); return true;
    case 'x': more_done(1); return true;      /* asks first, as MORE > DELETE */
    case 'l': ls_locker_pair(); return true;
    case 'm': s_options(); return true;
    case 'a': ls_locker_pull(); return true;
    case 'r': ls_locker_list(); return true;
    default: return false;
    }
}

/* ---------------------------------------------------------------- draw -- */

/* Two doors, the board's and the website's, each filled from the floor by its share of the quota. */
static void draw_doors(tui_surface *sf, tui_rect c, int x0, int y0, uint32_t dev, uint32_t web)
{
    const uint32_t part[2] = {dev, web};
    for (int d = 0; d < 2; d++) {
        const int x = x0 + d * 8;
        const uint8_t hue = d ? TUI_MAGENTA : TUI_CYAN;
        int fill = (int)((uint64_t)part[d] * 28 / QUOTA);         /* 4 rows of 7 */
        if (part[d] && !fill) fill = 1;
        for (int y = 0; y < 7; y++) {
            const bool edge = y == 0 || y == 6;
            tui_put_char(sf, c, x, y0 + y, edge ? (y ? '\'' : '.') : '|', A(TUI_WHITE));
            for (int k = 0; k < 7; k++) {
                char ch = edge ? '-' : ' ';
                uint8_t at = A(TUI_WHITE);
                if (y == 1 && k >= 1 && k <= 5) { ch = '='; at = LS_ATTR_FAINT; }             /* the vents */
                else if (y >= 2 && y <= 5) {
                    const int cell = (5 - y) * 7 + k;
                    if (cell < fill) { ch = (y & 1) ? '#' : '='; at = A(hue | (y & 1 ? TUI_BRIGHT : 0)); }
                    if (y == 3 && k == (d ? 0 : 6)) { ch = 'o'; at = A(TUI_YELLOW | TUI_BRIGHT); }   /* handles */
                }
                tui_put_char(sf, c, x + 1 + k, y0 + y, ch, at);
            }
        }
    }
    tui_put_char(sf, c, x0 + 16, y0, '.', A(TUI_WHITE));
    for (int y = 1; y < 6; y++) tui_put_char(sf, c, x0 + 16, y0 + y, '|', A(TUI_WHITE));
    tui_put_char(sf, c, x0 + 16, y0 + 6, '\'', A(TUI_WHITE));
    tui_put_str(sf, c, x0 + 2, y0 + 7, "BOARD", A(TUI_CYAN));
    tui_put_str(sf, c, x0 + 11, y0 + 7, "WEB", A(TUI_MAGENTA));
}

static void big_digit(tui_surface *sf, tui_rect c, int x, int y, char d, uint8_t at)
{
    const char *const *f = ls_glyph_figure(d);
    if (!f) return;
    for (int r = 0; r < 5; r++)
        for (int k = 0; k < 6; k++) {
            const int col = k / 2;
            if (f[r][col] != 'X') continue;
            const bool hz = (col && f[r][col - 1] == 'X') || (col < 2 && f[r][col + 1] == 'X');
            const bool vt = (r && f[r - 1][col] == 'X') || (r < 4 && f[r + 1][col] == 'X');
            tui_put_char(sf, c, x + k, y + r, hz && vt ? '#' : hz ? '=' : '#', at);
        }
}

/* The code, the place to type it and the time it has left, all from the clock. */
static int draw_code(tui_surface *sf, tui_rect r, const char *code, uint32_t left)
{
    ls_panel_box(sf, r, "LINK A COMPUTER", TUI_YELLOW);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    tui_put_str(sf, in, in.x, in.y, "On a computer open", LS_ATTR_DIM);
    tui_put_str(sf, in, in.x + 19, in.y, LOCKER_WEB, ls_ink(LS_INK_ACCENT, A(TUI_CYAN | TUI_BRIGHT)));
    tui_put_str(sf, in, in.x, in.y + 1, "and type this code:", LS_ATTR_DIM);
    const int dw = 7, w = 6 * dw + 1, x0 = in.x + (in.w - w) / 2;
    for (int i = 0; i < 6 && code[i]; i++)
        big_digit(sf, in, x0 + i * dw + (i >= 3 ? 2 : 0), in.y + 3, code[i], ls_ink(LS_INK_STRONG, A(TUI_YELLOW | TUI_BRIGHT)));
    /* a fuse that burns down with the real seconds left */
    char t[24];
    const int fw = in.w - 16 > 30 ? 30 : in.w - 16;
    snprintf(t, sizeof(t), "good for %lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
    tui_put_str(sf, in, in.x, in.y + 9, t, ls_ink_hue(A(left < 60 ? TUI_YELLOW | TUI_BRIGHT : TUI_GREEN)));
    const int lit = (int)((uint64_t)left * (uint64_t)fw / 600);
    for (int k = 0; k < fw; k++)
        tui_put_char(sf, in, in.x + 15 + k, in.y + 9, k < lit ? '~' : k == lit ? '*' : '.',
                     k < lit ? A(TUI_YELLOW) : k == lit ? A(TUI_RED | TUI_BRIGHT) : LS_ATTR_FAINT);
    return 12;
}

static void draw_head(tui_surface *sf, tui_rect r, uint32_t dev, uint32_t web, int ndev, int nweb)
{
    tui_fill(sf, r, ' ', TUI_DEFAULT_ATTR);
    const bool art = r.w >= 44;
    if (art) draw_doors(sf, r, r.x + 1, r.y, dev, web);
    const tui_rect in = tui_rect_make(r.x + (art ? 21 : 0), r.y, r.w - (art ? 21 : 0), r.h);
    char t[48], a[16], b[16];
    int y = in.y;
    tui_put_str(sf, in, in.x, y++, s_send ? "SEND / FILE LOCKER" : "RECEIVE / FILE LOCKER", ls_ink(LS_INK_STRONG, A(TUI_WHITE | TUI_BRIGHT)));
    tui_put_str(sf, in, in.x, y++, LOCKER_WEB, ls_ink(LS_INK_ACCENT, A(TUI_CYAN | TUI_BRIGHT)));
    const bool on = ls_hub_online();
    const int rd = ls_locker_ready();
    tui_put_str(sf, in, in.x, y++, !on ? "NO WI-FI" : rd == 1 ? "ONLINE  linked" : rd == 0 ? "ONLINE  not linked" : rd == -2 ? "OFFICIAL BUILDS ONLY" : "ONLINE",
                ls_ink_hue(A(!on ? TUI_YELLOW | TUI_BRIGHT : rd == 1 ? TUI_GREEN | TUI_BRIGHT : TUI_YELLOW)));
    size_str(a, sizeof(a), dev + web);
    snprintf(t, sizeof(t), "%s of 200 MB", a);
    tui_put_str(sf, in, in.x, y, t, A(TUI_WHITE));
    ls_meter_ascii(sf, in, in.x, y + 1, in.w - 1 < 26 ? in.w - 1 : 26, (float)(dev + web) / (float)QUOTA, TUI_CYAN);
    y += 2;
    size_str(a, sizeof(a), dev);
    size_str(b, sizeof(b), web);
    snprintf(t, sizeof(t), "^ %d up %s", ndev, a);
    tui_put_str(sf, in, in.x, y++, t, A(TUI_CYAN));
    snprintf(t, sizeof(t), "v %d down %s", nweb, b);
    tui_put_str(sf, in, in.x, y++, t, A(TUI_MAGENTA));
}

/* ---------------------------------------------------------- the shelf -- */

/* A crate's face: "19M", "3.3M", "220K", "4K". */
static void crate_label(char *o, size_t n, uint32_t b)
{
    if (b < 1024) snprintf(o, n, "%luB", (unsigned long)b);
    else if (b < 1024u * 1024u) snprintf(o, n, "%luK", (unsigned long)((b + 1023) / 1024));
    else if (b < 10u * 1024u * 1024u) snprintf(o, n, "%lu.%luM", (unsigned long)(b >> 20), (unsigned long)((b & 0xFFFFF) * 10 >> 20));
    else snprintf(o, n, "%luM", (unsigned long)((b + (1u << 19)) >> 20));
}

/* Crates are as wide as their size class: a big map is a big box. */
static int crate_w(uint32_t b, const char *label)
{
    int w = b < 100u * 1024u ? 6 : b < 1024u * 1024u ? 7 : b < 10u * 1024u * 1024u ? 8 : 10;
    if (w < (int)strlen(label) + 2) w = (int)strlen(label) + 2;
    return w;
}

/* One crate, front `w` wide, 4 rows, 1 deep:   _____
                                               /____/|
                                               |3.3M||
                                               |____|/   */
static void crate(tui_surface *sf, tui_rect c, int x, int y, int w, const char *label, uint8_t edge, uint8_t face)
{
    for (int k = 1; k < w; k++) tui_put_char(sf, c, x + k, y, '_', edge);
    tui_put_char(sf, c, x, y + 1, '/', edge);
    for (int k = 1; k < w - 1; k++) tui_put_char(sf, c, x + k, y + 1, '_', edge);
    tui_put_char(sf, c, x + w - 1, y + 1, '/', edge);
    tui_put_char(sf, c, x + w, y + 1, '|', edge);
    for (int r = 2; r <= 3; r++) {
        tui_put_char(sf, c, x, y + r, '|', edge);
        tui_put_char(sf, c, x + w - 1, y + r, '|', edge);
        tui_put_char(sf, c, x + w, y + r, r == 2 ? '|' : '/', edge);
    }
    for (int k = 1; k < w - 1; k++) tui_put_char(sf, c, x + k, y + 3, '_', edge);
    const int n = (int)strlen(label);
    tui_put_str(sf, c, x + 1 + (w - 2 - n) / 2, y + 2, label, face);
}

/* The rack: the board's uploads on the top shelf, the website's below, a
   crate per file sized by its bytes, lit by how fresh it is; the picked
   file's crate is white. 14 rows. */
static void draw_rack(tui_surface *sf, tui_rect r)
{
    const int n = ls_locker_count();
    /* the rack's frame, ASCII like the doors above it */
    tui_put_char(sf, r, r.x, r.y, '.', LS_ATTR_DIM);
    tui_hline(sf, r, r.x + 1, r.y, r.w - 2, '-', LS_ATTR_DIM);
    tui_put_char(sf, r, r.x + r.w - 1, r.y, '.', LS_ATTR_DIM);
    for (int y = r.y + 1; y < r.y + r.h - 1; y++) {
        tui_put_char(sf, r, r.x, y, '|', LS_ATTR_DIM);
        tui_put_char(sf, r, r.x + r.w - 1, y, '|', LS_ATTR_DIM);
    }
    tui_put_char(sf, r, r.x, r.y + r.h - 1, '\'', LS_ATTR_DIM);
    tui_hline(sf, r, r.x + 1, r.y + r.h - 1, r.w - 2, '-', LS_ATTR_DIM);
    tui_put_char(sf, r, r.x + r.w - 1, r.y + r.h - 1, '\'', LS_ATTR_DIM);
    for (int s = 0; s < 2; s++) {
        const bool web = s == 1;
        const uint8_t hue = web ? TUI_MAGENTA : TUI_CYAN;
        const int y = r.y + 1 + s * 6;
        uint32_t bytes = 0;
        int files = 0;
        for (int i = 0; i < n; i++) {
            ls_locker_file_t f;
            if (ls_locker_file(i, &f) && f.from_web == web) { bytes += f.size; files++; }
        }
        tui_put_str(sf, r, r.x + 2, y, web ? "v FROM THE WEB" : "^ FROM THE BOARD", A(hue | TUI_BRIGHT));
        char t[32], sz[16];
        size_str(sz, sizeof(sz), bytes);
        snprintf(t, sizeof(t), "%d file%s  %s", files, files == 1 ? "" : "s", sz);
        tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, t, files ? A(hue) : LS_ATTR_FAINT);
        /* the plank, its front edge and the shadow it throws on the back */
        tui_hline(sf, r, r.x + 1, y + 5, r.w - 3, '=', A(TUI_YELLOW));
        tui_put_char(sf, r, r.x + r.w - 2, y + 5, '/', A(TUI_YELLOW));
        if (!files) {
            for (int k = r.x + 3; k < r.x + r.w - 3; k += 2) tui_put_char(sf, r, k, y + 4, '.', LS_ATTR_FAINT);
            const char *e = web ? "nothing from the web yet" : "nothing from the board yet";
            tui_put_str(sf, r, r.x + (r.w - (int)strlen(e)) / 2, y + 2, e, LS_ATTR_FAINT);
            continue;
        }
        int x = r.x + 3, left = files;
        for (int i = 0; i < n; i++) {
            ls_locker_file_t f;
            if (!ls_locker_file(i, &f) || f.from_web != web) continue;
            char lab[8];
            crate_label(lab, sizeof(lab), f.size);
            const int w = crate_w(f.size, lab);
            if (x + w + 1 > r.x + r.w - 2 - (left > 1 ? 3 : 0)) {
                snprintf(t, sizeof(t), "+%d", left);
                tui_put_str(sf, r, x, y + 3, t, A(hue));
                break;
            }
            const int dl = TTL_D - (int)(f.age_s / 86400);
            const uint8_t edge = L.sel < count() && i == s_rows[L.sel] ? A(TUI_WHITE | TUI_BRIGHT)
                               : f.age_s < 6 * 3600 ? A(hue | TUI_BRIGHT) : f.age_s < 3 * 86400 ? A(hue) : LS_ATTR_DIM;
            const uint8_t face = dl <= 2 ? A(TUI_YELLOW | TUI_BRIGHT) : L.sel < count() && i == s_rows[L.sel] ? A(hue | TUI_BRIGHT) : A(TUI_WHITE);
            crate(sf, r, x, y + 1, w, lab, edge, face);
            x += w + 2;
            left--;
        }
    }
}

/* Fourteen days on a ruler: each file sits at its age and walks right as
   the days pass; past the end the locker lets it go. 5 rows. */
static void draw_days(tui_surface *sf, tui_rect r)
{
    const int x0 = r.x + 2, tw = r.w - 4;
    if (tw < 28) return;
    const int n = count();
    tui_put_str(sf, r, x0, r.y, "14 DAYS IN THE LOCKER", A(TUI_WHITE | TUI_BRIGHT));
    const int sy = r.y + 3;
    for (int k = 0; k < tw; k++) {
        const int d0 = k * TTL_D / tw, d1 = (k + 1) * TTL_D / tw;
        const bool tick = k == 0 || k == tw - 1 || d1 != d0;
        tui_put_char(sf, r, x0 + k, sy, tick ? (d1 % 7 == 0 || k == 0 || k == tw - 1 ? '+' : ':') : '-',
                     d0 >= TTL_D - 2 ? A(TUI_RED) : d0 >= TTL_D - 4 ? A(TUI_YELLOW) : LS_ATTR_DIM);
    }
    tui_put_str(sf, r, x0, sy + 1, "new", LS_ATTR_DIM);
    tui_put_str(sf, r, x0 + tw / 2 - 3, sy + 1, "7 days", LS_ATTR_DIM);
    tui_put_str(sf, r, x0 + tw - 4, sy + 1, "gone", A(TUI_RED));
    char used[64] = {0};
    for (int i = 0; i < n; i++) {
        ls_locker_file_t f;
        if (!page_file(i, &f)) continue;
        const uint32_t ttl = TTL_D * 86400u;
        const int col = (int)((uint64_t)(f.age_s < ttl ? f.age_s : ttl) * (uint64_t)(tw - 1) / ttl);
        if (col >= (int)sizeof(used)) continue;
        const bool on = i == L.sel;
        const uint8_t at = on ? A(TUI_WHITE | TUI_BRIGHT) : A((f.from_web ? TUI_MAGENTA : TUI_CYAN) | TUI_BRIGHT);
        /* two at one spot: the second sits a row up, the picked one on top */
        const int y = used[col] && !on ? sy - 2 : sy - 1;
        tui_put_char(sf, r, x0 + col, y, f.from_web ? 'v' : '^', at);
        used[col] = 1;
    }
}

static void draw_list(tui_surface *sf, tui_rect r)
{
    tui_fill(sf, r, ' ', TUI_DEFAULT_ATTR);
    L.list = r;
    L.rows = r.h / 2 > 0 ? r.h / 2 : 1;
    const int n = count();
    ls_drag_scroll(&L.drag, r, 2, &L.top, n, L.rows);
    if (L.sel >= n) L.sel = n - 1;
    if (L.sel < 0) L.sel = 0;
    if (L.sel < L.top) L.top = L.sel;
    if (L.sel >= L.top + L.rows) L.top = L.sel - L.rows + 1;
    if (L.top > n - L.rows) L.top = n - L.rows;
    if (L.top < 0) L.top = 0;
    const bool art = r.w >= 40;
    if (!n) {
        const int rd = ls_locker_ready();
        if (art && r.h >= 26) {             /* the empty rack over the word on why */
            draw_rack(sf, tui_rect_make(r.x, r.y + 1, r.w, 14));
            r.y += 15;
            r.h -= 15;
        }
        if (!ls_hub_online()) ls_panel_notice(sf, r, "NO WI-FI", "Connect Wi-Fi in Settings,", "then come back here.");
        else if (rd == 0) ls_panel_notice(sf, r, "NOT LINKED YET", "OPTIONS > LINK shows a code at", LOCKER_WEB " on a computer.");
        else if (rd == -2) ls_panel_notice(sf, r, "OFFICIAL BUILDS ONLY", "The locker is for official", "LakeShark builds (terminalbay.com).");
        else if (rd < 0) ls_panel_notice(sf, r, "LOCKER", "Asking terminalbay.com...", "");
        else if (s_send) ls_panel_notice(sf, r, "NOTHING SENT", "UPLOAD sends a file from the card.", "");
        else ls_panel_notice(sf, r, "NOTHING RECEIVED", "Add files at " LOCKER_WEB, "then GET to save them in the inbox.");
        return;
    }
    const int rw = r.w - (n > L.rows ? 2 : 0);
    for (int k = 0; k < L.rows && L.top + k < n; k++) {
        const int i = L.top + k;
        ls_locker_file_t f;
        if (!page_file(i, &f)) break;
        const bool on = i == L.sel;
        const int y = r.y + k * 2;
        const tui_rect row = tui_rect_make(r.x, y, rw, 1);
        const uint8_t band = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, f.from_web ? TUI_MAGENTA : TUI_CYAN));
        if (on) tui_fill(sf, row, ' ', band);
        tui_put_char(sf, row, r.x, y, f.from_web ? 'v' : '^', on ? band : A((f.from_web ? TUI_MAGENTA : TUI_CYAN) | TUI_BRIGHT));
        tui_put_str(sf, row, r.x + 2, y, f.name, on ? band : A(TUI_WHITE | TUI_BRIGHT));
        char sz[16], age[8], t[48];
        size_str(sz, sizeof(sz), f.size);
        tui_put_str(sf, row, r.x + rw - (int)strlen(sz), y, sz, on ? band : A(TUI_WHITE));
        const tui_rect l2 = tui_rect_make(r.x, y + 1, rw, 1);
        ls_age_str(age, sizeof(age), 1, f.age_s + 1);
        const int dl = TTL_D - (int)(f.age_s / 86400);
        snprintf(t, sizeof(t), "%s  %s ago", f.from_web ? "from web" : "from board", age[0] == ' ' ? age + 1 : age);
        tui_put_str(sf, l2, r.x + 2, y + 1, t, LS_ATTR_DIM);
        const bool have = L.inbox_have[s_rows[i]];
        if (f.from_web || have) snprintf(t, sizeof(t), "%s", have ? "in inbox" : "NEW");
        else snprintf(t, sizeof(t), "%dd left", dl < 0 ? 0 : dl);
        tui_put_str(sf, l2, r.x + rw - (int)strlen(t), y + 1, t,
                    have ? ls_ink_hue(A(TUI_GREEN)) : f.from_web ? ls_ink_hue(A(TUI_YELLOW | TUI_BRIGHT)) : LS_ATTR_FAINT);
    }
    char code[8];
    if (r.h - n * 2 >= 7 && !ls_locker_code(code, NULL)) {   /* room under a short list: how the other end works */
        const int y = r.y + r.h - 4;
        tui_hline(sf, r, r.x + 2, y - 1, r.w - 4, '.', LS_ATTR_FAINT);
        tui_put_str(sf, r, r.x + 2, y, "On a computer: " LOCKER_WEB, A(TUI_CYAN));
        tui_put_str(sf, r, r.x + 2, y + 1, "OPTIONS > LINK gives you a code to type.", LS_ATTR_DIM);
        tui_put_str(sf, r, r.x + 2, y + 2, "GET saves files to /sdcard/inbox.", LS_ATTR_DIM);
    }
    /* Under a short list: the rack, then the days ruler, in what room is left. */
    const int room = r.h - n * 2 - (r.h - n * 2 >= 7 && !ls_locker_code(code, NULL) ? 6 : 1);
    if (art && n <= L.rows && room >= 5) {
        int y = r.y + n * 2 + 1;
        if (room >= 14 + 6) {
            draw_rack(sf, tui_rect_make(r.x, y, r.w, 14));
            y += 15;
        }
        if (room >= 14 + 6 || room < 14) draw_days(sf, tui_rect_make(r.x, y, r.w, 5));
        else draw_rack(sf, tui_rect_make(r.x, y, r.w, 14));
    }
    if (n > L.rows) {
        const int h = r.h, y0 = L.top * h / n, y1 = (L.top + L.rows) * h / n;
        for (int y = 0; y < h; y++)
            tui_put_char(sf, r, r.x + r.w - 1, r.y + y, y >= y0 && y <= y1 ? '|' : ':',
                         y >= y0 && y <= y1 ? A(TUI_CYAN | TUI_BRIGHT) : LS_ATTR_FAINT);
    }
}

/* The hub's word on the last job; `frac` gets the share done while bytes move, else -1. */
static const char *message(const ls_hub_status_t *st, int64_t now, char *t, size_t n, uint8_t *at, float *frac)
{
    (void)now;
    *frac = -1.0f;
    if (is_lock_op(st->what) && st->state == LS_HUB_BUSY && st->total) {
        char a[16], b[16];
        size_str(a, sizeof(a), st->done);
        size_str(b, sizeof(b), st->total);
        snprintf(t, n, "%s %s / %s", !strcmp(st->what, "upload") ? "up" : "down", a, b);
        *at = ls_ink_hue(A(TUI_GREEN | TUI_BRIGHT));
        *frac = (float)st->done / (float)st->total;
        return t;
    }
    if (is_lock_op(st->what) && st->state != LS_HUB_IDLE && !(st->state == LS_HUB_OK && !strcmp(st->what, "list"))) {
        snprintf(t, n, "%s: %s", st->what, st->text);
        *at = ls_ink_hue(A(st->state == LS_HUB_FAIL ? TUI_YELLOW | TUI_BRIGHT : st->state == LS_HUB_OK ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN));
        return t;
    }
    *at = A(TUI_CYAN);
    return "Files stay 14 days. Downloads go to /sdcard/inbox.";
}

/* A desk window: a menu bar (File, Link) and one toolbar of raised buttons;
   the locker's numbers as form rows with the quota as a progress bar, how
   the other end works (or the link code on a VFD while one is live) beside
   them, the files in a white well; the hub's word in the window's status
   bar, a bar under the list while bytes move. MORE's picker is the menus. */
void ls_locker_page_draw(tui_surface *sf, tui_rect area)
{
    ls_hub_status_t st;
    ls_hub_status(&st);
    static uint32_t seen;
    if (st.seq != seen) { seen = st.seq; refresh_inbox(); }
    const int64_t now = esp_timer_get_time();
    if (now > L.next_list && st.state != LS_HUB_BUSY && ls_hub_online() && ls_locker_ready() == 1) {
        L.next_list = now + 15000000;           /* while open: what the website put there shows up */
        ls_locker_list();
    }
    uint32_t dev = 0, web = 0;
    int ndev = 0, nweb = 0;
    s_count = 0;
    for (int i = 0; i < ls_locker_count() && i < LS_LOCKER_LIST_MAX; i++) {
        ls_locker_file_t f;
        if (!ls_locker_file(i, &f)) continue;
        if (f.from_web) { web += f.size; nweb++; } else { dev += f.size; ndev++; }
        if (f.from_web != s_send) s_rows[s_count++] = i;
    }
    ls_btn_t btn[2];
    buttons(btn);
    const int bar_h = ls_tui_compact() ? 1 : 3;
    const tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    const tui_rect msg = tui_rect_make(area.x, bar.y - 2, area.w, 2);
    const bool wide = area.w >= 96;
    const int head_h = area.h >= 40 || wide ? 8 : 0;
    tui_rect body = tui_rect_make(area.x, area.y + head_h + (head_h ? 1 : 0), area.w, msg.y - area.y - head_h - (head_h ? 1 : 0));
    if (head_h) draw_head(sf, tui_rect_make(area.x, area.y, wide ? area.w / 2 : area.w, head_h), dev, web, ndev, nweb);
    char code[8];
    uint32_t left = 0;
    if (ls_locker_code(code, &left)) {
        tui_rect cr = wide ? tui_rect_make(area.x + area.w / 2, area.y, area.w - area.w / 2, 12)
                           : tui_rect_make(body.x, body.y, body.w, 12);
        if (cr.h > body.h + (wide ? head_h : 0)) cr.h = body.h;
        draw_code(sf, cr, code, left);
        if (!wide) { body.y += 13; body.h -= 13; }
        else if (head_h < 13) { body.y = area.y + 13; body.h = msg.y - body.y; }
    }
    tui_hline(sf, area, area.x, body.y - 1 >= area.y ? body.y - 1 : area.y, area.w, '-', ls_ink(LS_INK_RULE, LS_ATTR_FAINT));
    L.list.h = 0;
    if (body.h > 1) draw_list(sf, body);

    /* the hub's word on the last job, with the bytes while one runs */
    tui_fill(sf, msg, ' ', TUI_DEFAULT_ATTR);
    char t[96];
    uint8_t mat;
    float frac;
    const char *m = message(&st, now, t, sizeof(t), &mat, &frac);
    ls_safe_line(sf, msg, msg.y, m, mat);
    if (frac >= 0.0f) ls_meter_ascii(sf, msg, msg.x + 1, msg.y + 1, msg.w - 2, frac, TUI_GREEN);
    ls_btn_bar_grid_slot(sf, bar, btn, 2, -1, LS_BTN_SLOT_SCREEN, 1, NULL);
}

/* --------------------------------------------------------------- input -- */

bool ls_locker_page_key(ls_tk_t k, char ch)
{
    switch (k) {
    case LS_TK_UP:         L.sel--; break;
    case LS_TK_DOWN:       L.sel++; break;
    case LS_TK_WHEEL_UP:   L.sel -= 2; break;
    case LS_TK_WHEEL_DOWN: L.sel += 2; break;
    case LS_TK_PGUP:       L.sel -= L.rows; break;
    case LS_TK_PGDN:       L.sel += L.rows; break;
    case LS_TK_ENTER:      return act('\r');
    case LS_TK_CHAR:       return act((char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch));
    default:               return false;
    }
    if (L.sel >= count()) L.sel = count() - 1;
    if (L.sel < 0) L.sel = 0;
    return true;
}

bool ls_locker_page_touch(int col, int row)
{
    if (ls_drag_scroll_tap_is_lift(&L.drag)) return true;
    const int b = ls_btn_hit(col, row);
    if (b == 0) return act(s_send ? 'u' : 'g');
    if (b == 1) return act('m');
    if (tui_rect_contains(L.list, col, row)) {
        const int k = L.top + (row - L.list.y) / 2;
        if (k < count()) L.sel = k;
        return true;
    }
    return false;
}
