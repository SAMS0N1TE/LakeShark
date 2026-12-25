/* XLATE: what was said in another language on the mesh, read in English; the
   phrasebook to answer with; and a line typed in to be read. The languages
   are a board of tiles, each with the lines heard in it and whether its
   dictionary is loaded (a tap loads it from the card). Translation is
   mt_xlate's, on the board, no network. */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "../ls_calls.h"
#include "../ls_inbox.h"
#include "../ls_inbox_mesh.h"
#include "../ls_keyboard.h"
#include "../ls_slide.h"
#include "../ls_tui_screen.h"
#include "../ls_tui_ui.h"
#include "../ls_xlate.h"
#include "esp_attr.h"
#include "ls_nodes.h"
#include "mt_xlate.h"

#define HUE(c) ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define INK(c) HUE((c) | TUI_BRIGHT)

enum { P_HEARD, P_PHRASES, P_TYPED };
static int s_page, s_top, s_rows, s_pick = -1, s_focus = -1, s_cat;
static int s_lang;                    /* the one looked at; 0: all of them */
static char s_note[72];
static uint32_t s_note_ms;

typedef struct { ls_inbox_msg_t m; uint8_t lang, conf; char gist[LS_INBOX_TEXT]; } heard_t;
#define HEARD 32
EXT_RAM_BSS_ATTR static heard_t s_heard[HEARD];
EXT_RAM_BSS_ATTR static ls_inbox_msg_t s_all[LS_INBOX_MAX];
static int s_heards, s_alls, s_read;
static uint32_t s_seq;
static unsigned s_ready;
static uint16_t s_count[MT_LANG_COUNT];
EXT_RAM_BSS_ATTR static char s_typed[LS_INBOX_TEXT], s_typed_en[LS_INBOX_TEXT];
static int s_typed_lang, s_typed_conf;

typedef struct { tui_rect r; int16_t what, arg; } hit_t;
enum { H_LANG, H_LINE, H_PHRASE, H_CAT, H_SEND };
EXT_RAM_BSS_ATTR static hit_t s_hit[64];
static int s_hits;
static void hit(tui_rect r, int what, int arg) { if (s_hits < 64) s_hit[s_hits++] = (hit_t){r, (int16_t)what, (int16_t)arg}; }

static void say(const char *t) { snprintf(s_note, sizeof(s_note), "%s", t); s_note_ms = ls_inbox_ms(); }
static uint8_t lang_hue(int l)
{
    static const uint8_t H[] = { TUI_WHITE, TUI_WHITE, TUI_YELLOW, TUI_GREEN, TUI_CYAN, TUI_MAGENTA, TUI_RED, TUI_BLUE, TUI_CYAN, TUI_MAGENTA, TUI_YELLOW };
    return H[l > 0 && l < MT_LANG_COUNT ? l : 0] | TUI_BRIGHT;
}
static int right(tui_surface *sf, tui_rect r, int y, const char *s, uint8_t at)
{
    const int x = r.x + r.w - (int)strlen(s);
    tui_put_str(sf, r, x, y, s, at);
    return x;
}

/* Cells a UTF-8 text takes; and one row of it at a word's end. */
static int cells(const char *s) { int n = 0; for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80; return n; }
static const char *row_of(const char *s, int w, char *out, size_t cap)
{
    while (*s == ' ') s++;
    const char *p = s, *cut = NULL;
    for (int n = 0; *p; n++) {
        if (n == w) { p = cut && cut > s ? cut : p; break; }
        if (*p == ' ') cut = p;
        do p++; while (((unsigned char)*p & 0xC0) == 0x80);
    }
    size_t k = (size_t)(p - s);
    if (k >= cap) k = cap - 1;
    memcpy(out, s, k);
    out[k] = 0;
    return p;
}
static int wrapped(tui_surface *sf, tui_rect r, const char *s, uint8_t at)
{
    char row[160];
    int y = 0;
    while (*s && y < r.h) {
        s = row_of(s, r.w, row, sizeof(row));
        if (!row[0]) break;
        tui_put_str(sf, r, r.x, r.y + y++, row, at);
    }
    return y;
}

/* A few lines a frame: detection is quick, a page of it at once is not. */
static void read_inbox(void)
{
    unsigned ready = MT_LANG_BIT(MT_LANG_ES);
    for (int l = MT_LANG_FIRST_CARD; l < MT_LANG_COUNT; l++) if (lap_xlate_lang_ready(l)) ready |= MT_LANG_BIT(l);
    if (lap_xlate_ready() != 1) return;
    const uint32_t seq = ls_inbox_seq();
    if (seq != s_seq || ready != s_ready) {
        ls_inbox_thread_t all;
        memset(&all, 0, sizeof(all));
        all.kind = LS_INBOX_T_ALL;
        s_alls = ls_inbox_msgs(&all, s_all, LS_INBOX_MAX);
        s_seq = seq; s_ready = ready;
        s_read = s_heards = 0;
        memset(s_count, 0, sizeof(s_count));
    }
    for (int k = 0; k < 6 && s_read < s_alls; k++, s_read++) {
        const ls_inbox_msg_t *m = &s_all[s_read];
        if (m->flags & LS_INBOX_MINE) continue;
        int conf = 0;
        const int l = lap_xlate_detect(m->text, ~0u, &conf);
        if (l <= MT_LANG_UNKNOWN || l >= MT_LANG_COUNT) continue;
        s_count[l]++;
        if (l == MT_LANG_EN || conf < 40 || s_heards == HEARD) continue;
        heard_t *h = &s_heard[s_heards++];
        h->m = *m;
        h->lang = (uint8_t)l;
        h->conf = (uint8_t)conf;
        lap_xlate_to_en(l, m->text, h->gist, sizeof(h->gist));
    }
}

/* -------------------------------------------------------------- the board -- */

static int board(tui_surface *sf, tui_rect r)
{
    const int n = MT_LANG_COUNT - MT_LANG_ES, cols = r.w >= 90 ? 5 : 3, rows = (n + cols - 1) / cols, th = r.h >= rows * 3 ? 3 : 2;
    const int w = r.w / cols;
    int most = 1;
    for (int l = MT_LANG_ES; l < MT_LANG_COUNT; l++) if (s_count[l] > most) most = s_count[l];
    for (int i = 0; i < n; i++) {
        const int l = MT_LANG_ES + i;
        const tui_rect t = tui_rect_make(r.x + i % cols * w, r.y + i / cols * th, i % cols == cols - 1 ? r.w - w * (cols - 1) : w, th);
        const bool ready = l == MT_LANG_ES || (s_ready & MT_LANG_BIT(l)), on = s_lang == l;
        const uint8_t hue = lang_hue(l);
        const char *st = ready ? on ? "SHOWN" : NULL : lap_xlate_loading(l) ? "LOADING" : lap_xlate_missing(l) ? "NOT ON CARD" : "LOAD";
        const uint8_t at = ready ? INK(TUI_GREEN) : INK(TUI_YELLOW);
        char s[24];
        tui_rect in;
        if (th == 3) {
            const bool lit = ready || s_count[l];
            ls_panel_box(sf, t, lit ? lap_xlate_lang_name(l) : NULL, lit ? hue : LS_FAINT_FG);
            if (!lit) tui_put_str(sf, t, t.x + 2, t.y, lap_xlate_lang_name(l), LS_ATTR_DIM);
            in = tui_rect_make(t.x + 2, t.y + 1, t.w - 4, 1);
        } else {
            in = tui_rect_make(t.x + 1, t.y + 1, t.w - 3, 1);
            tui_put_str(sf, tui_rect_make(in.x, t.y, in.w, 1), in.x, t.y, lap_xlate_lang_name(l), ready || s_count[l] ? HUE(hue) : LS_ATTR_DIM);
        }
        int end = in.x + in.w;
        if (s_count[l]) { snprintf(s, sizeof(s), "%u", s_count[l]); end = right(sf, in, in.y, s, INK(TUI_WHITE)) - 1; }
        if (st) tui_put_str(sf, tui_rect_make(in.x, in.y, end - in.x, 1), in.x, in.y, st, at);
        else if (s_count[l]) ls_meter_ascii(sf, in, in.x, in.y, end - in.x, (float)s_count[l] / most, hue);
        else tui_put_str(sf, in, in.x, in.y, "READY", LS_ATTR_DIM);
        hit(t, H_LANG, l);
    }
    return rows * th;
}

/* -------------------------------------------------------------- the pages -- */

static int shown(int k)              /* the k-th heard line of the language looked at */
{
    for (int i = 0; i < s_heards; i++) if (!s_lang || s_heard[i].lang == s_lang) { if (!k) return i; k--; }
    return -1;
}

static void heard_page(tui_surface *sf, tui_rect r)
{
    int n = 0;
    while (shown(n) >= 0) n++;
    char t[96];
    if (s_lang) snprintf(t, sizeof(t), "HEARD IN %s / %d", lap_xlate_lang_name(s_lang), n);
    else snprintf(t, sizeof(t), "HEARD / %d", n);
    ls_panel_box(sf, r, t, TUI_CYAN);
    const tui_rect c = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    if (!n) {
        ls_dither_label(sf, c, c.h / 2, lap_xlate_ready() != 1 ? "Opening the dictionary" : s_alls ? "Nothing in another language yet" : ls_inbox_live(LS_NODE_NET_MESHTASTIC) || ls_inbox_live(LS_NODE_NET_MESHCORE)
                        ? "The mesh radio is on, no line heard yet" : "The mesh radio is off", INK(TUI_WHITE));
        return;
    }
    if (s_top > n - 1) s_top = n - 1;
    if (s_top < 0) s_top = 0;
    int y = 0;
    const uint32_t now = ls_inbox_now();
    for (int k = s_top; k < n && y + 3 <= c.h; k++) {
        const int i = shown(k);
        const heard_t *h = &s_heard[i];
        const bool pick = s_pick == i;
        char text[LS_INBOX_TEXT + 8];
        lap_xlate_screen(h->m.text, h->lang, text, sizeof(text));
        const int w = c.w - 4;
        int need = 1 + (cells(text) + w - 1) / w + (h->gist[0] ? (cells(h->gist) + w - 1) / w : 1);
        if (need > 1 + 6) need = 7;
        if (y + need > c.h) need = c.h - y;
        const tui_rect e = tui_rect_make(c.x, c.y + y, c.w, need);
        if (pick) ls_fill_dither(sf, e, LS_DITHER_LIGHT, TUI_CYAN);
        snprintf(t, sizeof(t), "%s %u%%", lap_xlate_lang_name(h->lang), h->conf);
        tui_put_str(sf, e, e.x + 1, e.y, t, HUE(lang_hue(h->lang)));
        const int32_t age = (int32_t)(now - h->m.unix);
        snprintf(t, sizeof(t), "%.23s  %s", h->m.name, h->m.flags & LS_INBOX_DM ? "to you" : h->m.chan_name[0] ? h->m.chan_name : ls_inbox_net_tag((uint8_t)(1u << h->m.net)));
        if (age >= 0 && age < 86400 * 9) {
            const size_t at = strlen(t);
            snprintf(t + at, sizeof(t) - at, age < 60 ? "  now" : age < 3600 ? "  %dm" : "  %dh", (int)(age < 3600 ? age / 60 : age / 3600));
        }
        right(sf, tui_rect_make(e.x, e.y, e.w - 1, 1), e.y, t, LS_ATTR_DIM);
        int u = 1 + wrapped(sf, tui_rect_make(e.x + 3, e.y + 1, w, need > 2 ? (need - 1) / 2 + (need & 1 ? 0 : 1) : 1), text, HUE(TUI_WHITE));
        if (h->gist[0]) {
            tui_put_str(sf, e, e.x + 1, e.y + u, ">", INK(TUI_GREEN));
            wrapped(sf, tui_rect_make(e.x + 3, e.y + u, w, e.h - u), h->gist, INK(TUI_WHITE));
        } else {
            snprintf(t, sizeof(t), "%s dictionary not loaded", lap_xlate_lang_name(h->lang));
            tui_put_str(sf, e, e.x + 3, e.y + u, t, INK(TUI_YELLOW));
        }
        hit(e, H_LINE, i);
        y += need;
        s_rows = k - s_top + 1;
    }
}

static int target(void) { return s_lang ? s_lang : s_pick >= 0 && s_pick < s_heards ? s_heard[s_pick].lang : MT_LANG_ES; }

static void phrases_page(tui_surface *sf, tui_rect r)
{
    const int l = target(), n = lap_xlate_phrase_count(), cats = lap_xlate_category_count();
    char t[128], u[128];
    snprintf(t, sizeof(t), "PHRASES / %s", lap_xlate_lang_name(l));
    ls_panel_box(sf, r, t, lang_hue(l));
    tui_rect c = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    if (!n || !cats) return;
    int x = c.x, y = c.y;
    for (int k = 0; k < cats; k++) {
        const char *name = lap_xlate_category(k);
        int w = (int)strlen(name) + 2;
        if (x + w > c.x + c.w) { x = c.x; y += 2; }
        char up[20];
        int i = 0;
        for (; name[i] && i < 18; i++) up[i] = (char)toupper((unsigned char)name[i]);
        up[i] = 0;
        const tui_rect b = tui_rect_make(x, y, w, 2);
        ls_fill_dither(sf, b, k == s_cat ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, k == s_cat ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN);
        tui_put_str(sf, b, x + 1, y, up, k == s_cat ? INK(TUI_WHITE) : INK(TUI_CYAN));
        hit(b, H_CAT, k);
        x += w + 1;
    }
    y += 3;
    const int each = c.w >= 90 ? 1 : 2;
    int k = 0, row = 0, total = 0;
    s_rows = (c.y + c.h - y) / each;
    for (int i = 0; i < n; i++) {
        if (strcmp(lap_xlate_phrase_category(i), lap_xlate_category(s_cat))) continue;
        total++;
        if (k++ < s_top || row >= s_rows) continue;
        const tui_rect e = tui_rect_make(c.x, y + row * each, c.w, each);
        lap_xlate_screen(lap_xlate_phrase(i, l), l, u, sizeof(u));
        tui_put_str(sf, e, e.x + 1, e.y, lap_xlate_phrase(i, MT_LANG_EN), HUE(TUI_WHITE));
        if (each == 1) tui_put_str(sf, e, e.x + e.w / 2, e.y, u, HUE(lang_hue(l)));
        else tui_put_str(sf, e, e.x + 3, e.y + 1, u, HUE(lang_hue(l)));
        hit(e, H_PHRASE, i);
        row++;
    }
    if (s_top > total - s_rows) s_top = total - s_rows;
    if (s_top < 0) s_top = 0;
}

static int s_say = -1;               /* the phrase held up */

/* One phrase alone, wide and bright, to hold up in front of somebody, with
   the key that sends it to whoever was picked in HEARD. */
static void held_up(tui_surface *sf, tui_rect r)
{
    const int l = target();
    char u[160], t[64];
    ls_panel_box(sf, r, lap_xlate_lang_name(l), lang_hue(l));
    lap_xlate_screen(lap_xlate_phrase(s_say, l), l, u, sizeof(u));
    /* Letters a space apart read from across a table. */
    char wide[320];
    int k = 0;
    for (const char *p = u; *p && k < (int)sizeof(wide) - 6; ) {
        if (*p == ' ') wide[k++] = ' ';
        do wide[k++] = *p++; while (((unsigned char)*p & 0xC0) == 0x80 && k < (int)sizeof(wide) - 3);
        if (*p && *p != ' ') wide[k++] = '\x01';
        else if (*p) wide[k++] = ' ';
    }
    wide[k] = 0;
    const tui_rect c = tui_rect_make(r.x + 3, r.y + 1, r.w - 6, r.h - 2);
    char row[160];
    const char *p = wide;
    int rows = 0, y;
    while (*p && rows < 8) { p = row_of(p, c.w, row, sizeof(row)); if (!row[0]) break; rows++; }
    y = c.y + (c.h - rows * 2 - 7) / 2;
    if (y < c.y) y = c.y;
    p = wide;
    for (int i = 0; i < rows; i++, y += 2) {
        p = row_of(p, c.w, row, sizeof(row));
        for (char *q = row; *q; q++) if (*q == '\x01') *q = ' ';
        tui_put_str(sf, c, c.x + (c.w - cells(row)) / 2, y, row, HUE(lang_hue(l)));
    }
    wrapped(sf, tui_rect_make(c.x, y + 1, c.w, 2), lap_xlate_phrase(s_say, MT_LANG_EN), LS_ATTR_DIM);
    if (s_pick >= 0 && s_pick < s_heards && r.h >= 12) {
        const ls_inbox_msg_t *m = &s_heard[s_pick].m;
        const tui_rect b = tui_rect_make(r.x + 1, r.y + r.h - 6, r.w - 2, 5);
        snprintf(t, sizeof(t), "SEND TO %.23s", m->flags & LS_INBOX_DM ? m->name : m->chan_name[0] ? m->chan_name : "THE CHANNEL");
        ls_fill_dither(sf, b, LS_DITHER_MEDIUM, TUI_GREEN);
        ls_panel_box(sf, b, "", TUI_GREEN);
        ls_dither_label(sf, tui_rect_make(b.x + 1, b.y + 1, b.w - 2, 3), 1, t, INK(TUI_WHITE));
        hit(b, H_SEND, 0);
    }
}

static void typed_page(tui_surface *sf, tui_rect r)
{
    ls_panel_box(sf, r, "TYPED", TUI_YELLOW);
    const tui_rect c = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (!s_typed[0]) { ls_dither_label(sf, c, c.h / 2, "TYPE a line to read it in English", INK(TUI_WHITE)); return; }
    char t[LS_INBOX_TEXT + 8];
    snprintf(t, sizeof(t), "%s  %d%% sure", s_typed_lang ? lap_xlate_lang_name(s_typed_lang) : "LANGUAGE NOT CLEAR", s_typed_conf);
    tui_put_str(sf, c, c.x, c.y, t, HUE(lang_hue(s_typed_lang)));
    if (c.w >= 40) ls_meter_ascii(sf, c, c.x + 30, c.y, c.w - 30, s_typed_conf / 100.0f, lang_hue(s_typed_lang));
    lap_xlate_screen(s_typed, s_typed_lang, t, sizeof(t));
    int y = 2 + wrapped(sf, tui_rect_make(c.x, c.y + 2, c.w, c.h / 2), t, HUE(TUI_WHITE));
    tui_put_str(sf, c, c.x, c.y + y + 1, "IN ENGLISH", INK(TUI_GREEN));
    wrapped(sf, tui_rect_make(c.x, c.y + y + 2, c.w, c.h - y - 2), s_typed_en[0] ? s_typed_en : s_typed_lang == MT_LANG_EN ? "It is English already" :
            s_typed_lang ? "Load its dictionary: tap the language" : "Too short to tell", s_typed_en[0] ? INK(TUI_WHITE) : INK(TUI_YELLOW));
}

static void typed_read(void)
{
    s_typed_en[0] = 0;
    s_typed_lang = s_typed[0] ? lap_xlate_detect(s_typed, ~0u, &s_typed_conf) : 0;
    if (s_typed_lang > MT_LANG_EN) lap_xlate_to_en(s_typed_lang, s_typed, s_typed_en, sizeof(s_typed_en));
}
static void typed_done(const char *t) { snprintf(s_typed, sizeof(s_typed), "%s", t ? t : ""); typed_read(); s_page = P_TYPED; }

static void send(void)
{
    if (s_pick < 0 || s_pick >= s_heards || s_say < 0) return;
    bool ok;
    say(ls_inbox_answer(&s_heard[s_pick].m, lap_xlate_phrase(s_say, target()), &ok));
}

static int keys(ls_btn_t *b)
{
    int k = 0;
    static char v[4][16];
    snprintf(v[0], sizeof(v[0]), "%d", s_heards);
    b[k++] = (ls_btn_t){.label = "HEARD", .value = v[0], .key = 'h', .on = s_page == P_HEARD};
    b[k++] = (ls_btn_t){.label = s_say >= 0 && s_page == P_PHRASES ? "BACK" : "PHRASES", .value = lap_xlate_lang_name(target()), .key = 'p', .on = s_page == P_PHRASES};
    b[k++] = (ls_btn_t){.label = "TYPE", .key = 't', .on = s_page == P_TYPED};
    b[k++] = (ls_btn_t){.label = "LANGUAGE", .value = s_lang ? lap_xlate_lang_name(s_lang) : "ALL", .key = 'l'};
    return k;
}

static void draw(tui_surface *sf, tui_rect area)
{
    read_inbox();
    if (s_page == P_TYPED && s_typed_lang > MT_LANG_EN && !s_typed_en[0] && (s_ready & MT_LANG_BIT(s_typed_lang))) typed_read();
    s_hits = 0;
    const bool wide = ls_tui_is_wide(), square = ls_tui_is_square();
    ls_btn_t b[4];
    const int n = keys(b);
    int bar_h = ls_btn_bar_height(wide ? 3 : square ? 2 : 5);
    if (bar_h > area.h) bar_h = area.h;
    tui_rect bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    tui_rect a = tui_rect_make(area.x, area.y, area.w, area.h - bar_h);
    if (ls_tui_compact() && area.h >= 8) {
        bar = tui_rect_make(area.x, area.y, area.w, 1);
        a = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    }
    ls_btn_bar_raised(sf, bar, b, n, s_focus);
    if (a.w < 32 || a.h < 8) return;
    if (s_note[0] && ls_inbox_ms() - s_note_ms < 6000) { tui_put_str(sf, a, a.x + 1, a.y, s_note, INK(TUI_YELLOW)); a.y++; a.h--; }
    if (s_page == P_PHRASES && s_say >= 0) { held_up(sf, a); return; }
    if (a.h >= 14) { const int h = board(sf, tui_rect_make(a.x, a.y, a.w, a.h >= 30 ? 9 : 6)); a.y += h; a.h -= h; }
    if (s_page == P_PHRASES) phrases_page(sf, a);
    else if (s_page == P_TYPED) typed_page(sf, a);
    else heard_page(sf, a);
}

static void act(char ch)
{
    switch (ch) {
    case 'h': s_page = P_HEARD; s_top = 0; break;
    case 'p': if (s_page != P_PHRASES) s_top = 0; s_page = P_PHRASES; s_say = -1; break;
    case 't': ls_keyboard_open_plain("A LINE TO READ", s_typed, LS_INBOX_TEXT - 1, typed_done); break;
    case 'l':
        s_lang = s_lang ? s_lang + 1 : MT_LANG_ES;
        if (s_lang >= MT_LANG_COUNT) s_lang = 0;
        s_top = 0;
        break;
    }
}

static bool key(ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && ch) {
        ch = (char)tolower((unsigned char)ch);
        if (strchr("hptl", ch)) { act(ch); return true; }
        return false;
    }
    if (k == LS_TK_ESC && s_page == P_PHRASES && s_say >= 0) { s_say = -1; return true; }
    if (k == LS_TK_UP || k == LS_TK_WHEEL_UP) { s_top--; return true; }
    if (k == LS_TK_DOWN || k == LS_TK_WHEEL_DOWN) { s_top++; return true; }
    if (k == LS_TK_PGUP) { s_top -= s_rows ? s_rows : 1; return true; }
    if (k == LS_TK_PGDN) { s_top += s_rows ? s_rows : 1; return true; }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { s_focus = s_focus < 0 ? 0 : (s_focus + (k == LS_TK_LEFT ? 3 : 1)) % 4; return true; }
    if (k == LS_TK_ENTER) {
        if (s_page == P_PHRASES && s_say >= 0 && s_pick >= 0) send();
        else if (s_focus >= 0) act("hptl"[s_focus]);
        return true;
    }
    return false;
}

static bool touch(int x, int y)
{
    const int b = ls_btn_hit(x, y);
    if (b >= 0 && b < 4) { act("hptl"[b]); return true; }
    for (int i = 0; i < s_hits; i++) {
        if (!tui_rect_contains(s_hit[i].r, x, y)) continue;
        const int a = s_hit[i].arg;
        switch (s_hit[i].what) {
        case H_LANG:
            s_lang = s_lang == a ? 0 : a;
            s_top = 0;
            if (a >= MT_LANG_FIRST_CARD && !(s_ready & MT_LANG_BIT(a))) lap_xlate_load(a);
            break;
        case H_LINE:                             /* a line picked is who the phrases answer */
            if (s_pick == a) { s_page = P_PHRASES; s_say = -1; s_top = 0; }
            else s_pick = a;
            if (!(s_ready & MT_LANG_BIT(s_heard[a].lang))) lap_xlate_load(s_heard[a].lang);
            break;
        case H_CAT: s_cat = a; s_top = 0; break;
        case H_PHRASE: s_say = a; break;
        case H_SEND: send(); break;
        }
        return true;
    }
    if (s_page == P_PHRASES && s_say >= 0) s_say = -1;
    return true;
}

static void enter(void) { s_seq = ~0u; s_top = 0; s_pick = -1; s_say = -1; s_focus = -1; s_note[0] = 0; }
static void leave(void) {}

const ls_tui_screen_t ls_scr_xlate = {
    .name = "XLATE", .hint = "H heard  P phrases  T type  L language",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch,
};
