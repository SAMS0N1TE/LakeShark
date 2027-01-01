#include "scr_cell_list.h"
#include "cell_who.h"
#include "cell_here.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "../../ls_tui_ui.h"
#include "../../ls_slide.h"
#include "../../ls_i18n.h"
#include "../../ls_deskui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_radio_panel.h"
#include "../../ls_theme.h"
#include "../../ls_braille.h"
#include "cell_core.h"
#include "ls_gps.h"
#include "ls_tz.h"
#include "ls_textpack.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BLACK_ON(h) TUI_ATTR(TUI_BLACK, h)
#define LIT(h) TUI_ATTR((h) | TUI_BRIGHT, TUI_BLACK)

static EXT_RAM_BSS_ATTR cell_entry_t s_row[CELL_BOOK_MAX];
static unsigned s_n;
static cell_counts_t s_count;
static uint32_t s_revision;
static int64_t s_loaded_us;
static int s_show, s_order;
static int s_sel, s_first, s_visible;   /* s_first: a line of the list */
static uint16_t s_sel_id;               /* the entry picked */
static EXT_RAM_BSS_ATTR cell_entry_t s_open;    /* the page; s_open.hz 0: the list */
#define LEVELS 256
static EXT_RAM_BSS_ATTR cell_sample_t s_level[LEVELS];  /* the open cell's, oldest first */
static unsigned s_levels;
static tui_rect s_list;
static ls_slide_pick_t s_drag;
static bool s_free;
static bool s_laid;                     /* the towers below still fit s_row */
static uint32_t s_since;
/* What the list keeps beside the book: every row for the names when a tab shows
   some of them, the visits here, what differs, and the bearings. */
#define SHOW_DIFF 3
static EXT_RAM_BSS_ATTR cell_entry_t s_all[CELL_BOOK_MAX];
static unsigned s_alls;
static EXT_RAM_BSS_ATTR lap_visit_t s_visit[2];         /* now, and the one before it here */
static cell_here_t s_here;
static EXT_RAM_BSS_ATTR uint8_t s_how[CELL_BOOK_MAX];
static EXT_RAM_BSS_ATTR int16_t s_db[CELL_BOOK_MAX];
static EXT_RAM_BSS_ATTR cell_bearing_t s_bear[CELL_BEARINGS];
static unsigned s_bears;
static uint32_t s_here_key;
static bool s_reads;                    /* the sheet of what each receiver reads */
#define PAST 6
static struct { uint32_t at; int16_t level10; uint8_t state; } s_past[PAST];    /* the open cell, visit by visit: 0 not looked for, 1 not heard, 2 heard */
static int s_pasts;
/* What differs, visit by visit: 0 now. */
#define STRIPS 40
#define HELD_MAX 32                     /* rows a search can have, a bit each */
#define NOT_KNOWN (-32000)              /* nobody listened there on that visit */
#define NOT_HEARD (-31000)
#define LOST_NOW 9                      /* beside LAP_VISIT_* */
static EXT_RAM_BSS_ATTR struct { uint32_t key; uint8_t how; int16_t level10[PAST], db10; } s_strip[STRIPS];
static unsigned s_strips;
static uint32_t s_strip_at[PAST];
static int s_strip_visits;
static int s_sheet;                     /* a square glass: which part of a cell's page */
static bool s_sheets;                   /* its tabs are on the glass */
enum { SHEET_NUMBERS, SHEET_VISITS, SHEET_LEVELS, SHEET_N };
static tui_rect s_radio_at;             /* the radio's chip in the head */
static int s_note_y;                    /* where the head put its note */

void cell_list_enter(void) { s_reads = false; s_open.hz = 0; s_loaded_us = 0; s_free = false; }
const cell_entry_t *cell_list_open(void) { return s_open.hz ? &s_open : NULL; }
void cell_list_back(void) { s_open.hz = 0; }
bool cell_list_close_reads(void) { const bool open = s_reads; s_reads = false; return open; }
int cell_list_note_row(void) { return s_note_y; }
int cell_list_order(void) { return s_order; }
void cell_list_set_order(int order) { s_order = order; s_loaded_us = 0; }

static uint8_t source_of(const char *radio) { return !radio ? 0 : *radio == 'C' ? CELL_BY_C6 : *radio == 'H' ? CELL_BY_HACKRF : *radio == 'L' ? CELL_BY_LR : CELL_BY_RTL; }
static void load(void);
static void strips(void)
{
    s_strips = 0; s_strip_visits = 0;
    if (s_show != SHOW_DIFF) return;
    for (unsigned i = 0; i < s_here.lost && s_strips < STRIPS; i++) { s_strip[s_strips].key = s_here.gone[i].key; s_strip[s_strips++].how = LOST_NOW; }
    for (int pass = 0; pass < 2; pass++)            /* the new ones before those that only changed */
        for (unsigned i = 0; i < s_n && s_strips < STRIPS; i++) {
            if ((s_how[i] == LAP_VISIT_NEW) != (pass == 0)) continue;
            s_strip[s_strips].key = CELL_VISIT_KEY(s_row[i].hz, s_row[i].tdd, s_row[i].pci);
            s_strip[s_strips].db10 = s_db[i];
            s_strip[s_strips++].how = s_how[i];
        }
    static EXT_RAM_BSS_ATTR lap_visit_t v;
    for (int back = 0; s_strip_visits < PAST && cell_store_visit(back, &v); back++) {
        s_strip_at[s_strip_visits] = v.at;
        for (unsigned i = 0; i < s_strips; i++) {
            const lap_visit_thing_t *t = lap_visit_find(&v, s_strip[i].key);
            s_strip[i].level10[s_strip_visits] = t ? t->level : v.more || !cell_looked(&v, CELL_VISIT_HZ(s_strip[i].key)) ? NOT_KNOWN : NOT_HEARD;
        }
        s_strip_visits++;
    }
}
/* Against the last visit, for the rows as they are now. */
static void compare(const cell_now_t *now)
{
    const uint32_t key = s_revision * 31u + cell_store_visits_revision() * 7919u + source_of(now->radio) + 1u;
    if (key == s_here_key) return;
    if (s_here_key && s_show == SHOW_DIFF) { s_loaded_us = 0; load(); }        /* the rows left out last time may count now */
    s_here_key = key;
    const bool going = cell_store_visit(0, &s_visit[0]), was = going && cell_store_visit(1, &s_visit[1]);
    cell_here(s_row, s_n, going ? &s_visit[0] : NULL, was ? &s_visit[1] : NULL, source_of(now->radio), &s_here, s_how, s_db);
    s_bears = cell_store_bearings(s_bear, CELL_BEARINGS);
    if (s_show == SHOW_DIFF) {
        unsigned n = 0;
        for (unsigned i = 0; i < s_n; i++) {
            if (s_how[i] != LAP_VISIT_NEW && s_how[i] != LAP_VISIT_UP && s_how[i] != LAP_VISIT_DOWN) continue;
            s_row[n] = s_row[i]; s_how[n] = s_how[i]; s_db[n++] = s_db[i];
        }
        s_n = n;
    }
    s_laid = false;
    strips();
    if (!s_open.hz) return;
    s_pasts = 0;
    static EXT_RAM_BSS_ATTR lap_visit_t v;
    const uint32_t k = CELL_VISIT_KEY(s_open.hz, s_open.tdd, s_open.pci);
    for (int back = 0; s_pasts < PAST && cell_store_visit(back, &v); back++) {
        const lap_visit_thing_t *t = lap_visit_find(&v, k);
        s_past[s_pasts].at = v.at;
        s_past[s_pasts].level10 = t ? t->level : CELL_LEVEL_NONE;
        s_past[s_pasts++].state = t ? 2 : v.more || !cell_looked(&v, s_open.hz) ? 0 : 1;
    }
}
static void load(void)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t rev = cell_store_revision();
    if (s_loaded_us && rev == s_revision && now - s_loaded_us < 5000000) return;
    s_loaded_us = now ? now : 1;
    s_revision = rev;
    s_n = cell_store_list(s_order, s_show == SHOW_DIFF ? CELL_SHOW_ALL : s_show, s_row, CELL_BOOK_MAX);
    if (s_show != CELL_SHOW_ALL) s_alls = cell_store_list(s_order, CELL_SHOW_ALL, s_all, CELL_BOOK_MAX);
    s_here_key = 0;
    s_laid = false;
    const uint32_t up = cell_store_uptime();
    s_count = cell_store_counts(up > 120 ? up - 120 : 1);
    /* The picked cell keeps the cursor when the order changes under it. */
    for (unsigned i = 0; i < s_n; i++)
        if (s_row[i].id == s_sel_id) { s_sel = (int)i; break; }
    if (s_open.hz) {
        /* By its own number; by channel and PCI once it was folded into another. */
        int at = -1;
        for (unsigned i = 0; i < s_n; i++) {
            if (s_row[i].id == s_open.id) { at = (int)i; break; }
            if (at < 0 && s_row[i].hz == s_open.hz && s_row[i].pci == s_open.pci) at = (int)i;
        }
        if (at >= 0) s_open = s_row[at];
        s_levels = cell_store_levels(s_open.id, s_level, LEVELS);
    }
}
static void pick(int i)
{
    if (i < 0) i = 0;
    if (i >= (int)s_n) i = (int)s_n - 1;
    s_sel = i < 0 ? 0 : i;
    if (i >= 0) s_sel_id = s_row[i].id;
}

static uint8_t carrier_hue(const char *who)
{
    if (!strncmp(who, "AT&T", 4)) return TUI_CYAN;
    if (!strncmp(who, "Verizon", 7)) return TUI_RED;
    if (!strncmp(who, "T-Mobile", 8)) return TUI_MAGENTA;
    return TUI_GREEN;
}
static uint8_t hue_of(const cell_entry_t *e) { return e->named ? carrier_hue(cell_operator(&e->plmn[0])) : TUI_WHITE; }
static const char *width_text(int n_rb)
{
    switch (n_rb) {
    case 6: return "1.4 MHz"; case 15: return "3 MHz"; case 25: return "5 MHz";
    case 50: return "10 MHz"; case 75: return "15 MHz"; case 100: return "20 MHz";
    }
    return "";
}
static void band_text(uint32_t hz, char *out, size_t n)
{
    unsigned b;
    if (cell_bands_at(hz, -1, &b, 1)) snprintf(out, n, "B%u", cell_bands[b].band);
    else snprintf(out, n, "--");
}
static void span_text(uint32_t s, char *out, size_t n)
{
    if (s < 60) snprintf(out, n, "%lus", (unsigned long)s);
    else if (s < 3600) snprintf(out, n, "%lum", (unsigned long)s / 60);
    else if (s < 86400) snprintf(out, n, "%luh", (unsigned long)s / 3600);
    else snprintf(out, n, "%lud", (unsigned long)s / 86400);
}
static void age_text(const cell_entry_t *e, char *out, size_t n)
{
    const uint32_t up = cell_store_uptime();
    const time_t t = time(NULL);
    char s[12];
    if (e->heard && up >= e->heard) {
        if (up - e->heard < 10) { snprintf(out, n, "now"); return; }
        span_text(up - e->heard, s, sizeof(s));
    } else if (e->last && t > (time_t)e->last) span_text((uint32_t)(t - (time_t)e->last), s, sizeof(s));
    else { snprintf(out, n, "saved"); return; }
    snprintf(out, n, "%s ago", s);
}
static void when_text(uint32_t unix_s, char *out, size_t n)
{
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (!unix_s || !ls_tz_local(t, &tm)) { snprintf(out, n, "no clock"); return; }
    strftime(out, n, "%b %d %H:%M", &tm);
}
static uint8_t level_hue(int level10)
{
    return level10 >= -950 ? TUI_GREEN | TUI_BRIGHT : level10 >= -1120 ? TUI_YELLOW | TUI_BRIGHT : TUI_RED | TUI_BRIGHT;
}
/* -130 to -70 dBm. */
static float level_part(int level10) { return (level10 + 1300) / 600.f; }

static void tower(tui_surface *sf, tui_rect c, int x, int y, unsigned lit)
{
    const uint8_t off = LS_ATTR_FAINT, leg = LIT(TUI_CYAN), mast = LIT(TUI_WHITE);
    const uint8_t outer = lit >= 3 ? LIT(TUI_MAGENTA) : off, mid = lit >= 2 ? LIT(TUI_YELLOW) : off, core = lit ? LIT(TUI_YELLOW) : off;
    tui_put_str(sf, c, x, y, "((", outer);
    tui_put_char(sf, c, x + 2, y, '(', mid); tui_put_char(sf, c, x + 3, y, 'o', core); tui_put_char(sf, c, x + 4, y, ')', mid);
    tui_put_str(sf, c, x + 5, y, "))", outer);
    tui_put_char(sf, c, x + 3, y + 1, '|', mast);
    tui_put_char(sf, c, x + 2, y + 2, '/', leg); tui_put_char(sf, c, x + 3, y + 2, '|', mast); tui_put_char(sf, c, x + 4, y + 2, '\\', leg);
    tui_put_str(sf, c, x + 1, y + 3, "/_|_\\", LIT(TUI_GREEN));
}
/* The cells by tower: a base station numbers its sectors in threes, so 138, 139
   and 140 are one place, whatever band they are on. Where the broadcast gave
   the site's own number that decides. Filled whenever s_row changes. */
#define FRESH_S 600                     /* heard within this, or since the last search began */
#define CHIP_W 14
enum { L_EARLIER, L_TOWER, L_SECTOR, L_LOST, L_GONE };
typedef struct { int16_t y; uint8_t kind, h; uint16_t at, n; bool fresh, news; } line_t;    /* at, n: into s_ord; news: nothing of this tower was here last time */
static EXT_RAM_BSS_ATTR uint16_t s_ord[CELL_BOOK_MAX], s_lead[CELL_BOOK_MAX], s_tower[CELL_BOOK_MAX];
static EXT_RAM_BSS_ATTR bool s_flag[CELL_BOOK_MAX];
static EXT_RAM_BSS_ATTR line_t s_line[2 * CELL_BOOK_MAX + 2 + CELL_LOST];
static unsigned s_lines, s_fresh, s_fresh_named;
static EXT_RAM_BSS_ATTR cell_who_t s_who[CELL_BOOK_MAX];
#define CARRIERS 6
static cell_carrier_t s_carrier[CARRIERS];
static unsigned s_carriers, s_nameless;
static int s_tall, s_cols = 3, s_chips = 3;     /* the list's height in rows, chips a row */

static bool lately(const cell_entry_t *e)
{
    const uint32_t up = cell_store_uptime();
    return e->heard && ((s_since && e->heard >= s_since) || e->heard + FRESH_S >= up);
}
/* One color for one sector number, the same on every band; red is for what
   could not be measured. */
static uint8_t sector_hue(unsigned pci)
{
    static const uint8_t HUE[] = { TUI_CYAN, TUI_MAGENTA, TUI_GREEN, TUI_YELLOW, TUI_BLUE, TUI_WHITE };
    return HUE[pci % 6];
}
/* The entry this row's site is known from: its own, or the one it was read in
   at another time. */
static const cell_entry_t *site_of(unsigned i) { return s_row[i].named ? &s_row[i] : s_who[i].how == CELL_WHO_EARLIER ? s_who[i].from : NULL; }
static bool one_tower(unsigned ia, unsigned ib)
{
    const cell_entry_t *a = &s_row[ia], *b = &s_row[ib], *sa = site_of(ia), *sb = site_of(ib);
    if (lately(a) != lately(b)) return false;
    if (sa && sb) return sa->eci >> 8 == sb->eci >> 8 && !strcmp(cell_operator(&sa->plmn[0]), cell_operator(&sb->plmn[0]));
    if ((a->sources ^ b->sources) & CELL_BY_NR) return false;
    if (a->pci / 3 != b->pci / 3) return false;
    /* The numbers come round again: not the same place 20 miles on. */
    return !b->fix || cell_entry_metres(a, b->lat6 / 1e6, b->lon6 / 1e6) < 32000;
}
/* The whole book, whatever part of it the tab shows. */
static const cell_entry_t *everything(unsigned *n) { *n = s_show == CELL_SHOW_ALL ? s_n : s_alls; return s_show == CELL_SHOW_ALL ? s_row : s_all; }
static cell_who_t who_of(const cell_entry_t *e) { unsigned n; const cell_entry_t *b = everything(&n); return cell_who(b, n, e); }
static void arrange(int cols)
{
    if (s_laid && cols == s_chips) return;
    s_laid = true; s_chips = cols;
    unsigned towers = 0, n = 0;
    s_lines = s_fresh = s_fresh_named = 0;
    int y = 0;
    for (unsigned i = 0; i < s_n; i++) s_who[i] = who_of(&s_row[i]);
    for (unsigned i = 0; i < s_n; i++) {
        unsigned t = 0;
        while (t < towers && !one_tower(s_lead[t], i)) t++;
        if (t == towers) { s_flag[t] = false; s_lead[towers++] = (uint16_t)i; }
        else if ((s_row[i].named && !s_row[s_lead[t]].named) || (site_of(i) && !site_of(s_lead[t]))) s_lead[t] = (uint16_t)i;
        s_tower[i] = (uint16_t)t;
        s_flag[t] |= s_row[i].why != 0;
        if (lately(&s_row[i])) {
            s_fresh++;
            s_fresh_named += s_row[i].named;
        }
    }
    static EXT_RAM_BSS_ATTR bool now_on[CELL_BOOK_MAX];
    for (unsigned i = 0; i < s_n; i++) now_on[i] = lately(&s_row[i]);
    s_carriers = cell_carriers(s_row, now_on, s_n, s_carrier, CARRIERS, &s_nameless);
    for (int now = 1; now >= 0; now--) {
        bool any = false;
        for (unsigned g = 0; g < 2 * towers; g++) {
            const unsigned t = g % towers;                  /* the ones to check first */
            if (lately(&s_row[s_lead[t]]) != (now == 1) || s_flag[t] != (g < towers)) continue;
            if (!now && !any) { s_line[s_lines++] = (line_t){ (int16_t)y, L_EARLIER, 2, 0, 0, false, false }; y += 2; }
            any = true;
            const unsigned from = n;
            for (unsigned i = 0; i < s_n; i++) {
                if (s_tower[i] != t) continue;
                unsigned k = n++;
                for (; k > from; k--) {
                    const cell_entry_t *o = &s_row[s_ord[k - 1]];
                    if (o->pci < s_row[i].pci || (o->pci == s_row[i].pci && o->hz <= s_row[i].hz)) break;
                    s_ord[k] = s_ord[k - 1];
                }
                s_ord[k] = (uint16_t)i;
            }
            bool news = now == 1;
            for (unsigned k = from; k < n; k++) news &= s_how[s_ord[k]] == LAP_VISIT_NEW;
            s_line[s_lines++] = (line_t){ (int16_t)y++, L_TOWER, 1, (uint16_t)from, (uint16_t)(n - from), now == 1, news };
            for (unsigned k = from, m; k < n; k = m) {
                bool why = false;
                for (m = k; m < n && s_row[s_ord[m]].pci == s_row[s_ord[k]].pci; m++) why |= s_row[s_ord[m]].why != 0;
                const int h = (int)((m - k + cols - 1) / cols) * 2 + why;
                s_line[s_lines++] = (line_t){ (int16_t)y, L_SECTOR, (uint8_t)h, (uint16_t)k, (uint16_t)(m - k), now == 1, news };
                y += h;
            }
        }
    }
    if (s_show == SHOW_DIFF && s_here.lost) {
        s_line[s_lines++] = (line_t){ (int16_t)y, L_LOST, 2, 0, 0, false, false };
        y += 2;
        for (unsigned i = 0; i < s_here.lost; i++) s_line[s_lines++] = (line_t){ (int16_t)y++, L_GONE, 1, (uint16_t)i, 0, false, false };
    }
    s_tall = y;
}
/* The next cell in the order the list shows. */
static void step(int by)
{
    if (!s_n) return;
    arrange(s_cols);
    int at = 0;
    while (at < (int)s_n - 1 && s_ord[at] != s_sel) at++;
    at += by;
    pick(s_ord[at < 0 ? 0 : at >= (int)s_n ? (int)s_n - 1 : at]);
}
/* Where the cells stand on the air. The bands with cells lie side by side, those
   that overlap as one piece, each to its own scale; the others are names in a
   narrow strip at the right, one strip for each state. On a piece: a house for every channel, as
   wide as the channel, as high as its strongest cell, in its carrier's color,
   the MHz on its door where there is height; an 'o' for every sector at its own level. The ground
   says what was measured there, column by column. */
#define MASTS 64
static EXT_RAM_BSS_ATTR struct { int16_t x, i; } s_mast[MASTS];
static int s_masts;
static tui_rect s_air_at;
typedef struct { uint32_t lo, hi, rows; uint8_t cells, state; } piece_t;     /* cells: how many are drawn or known there */
enum { G_UNKNOWN, G_DONE, G_READING, G_MISSED, G_NOT_YET };

static int ground(const cell_now_t *now, uint32_t rows, double hz)
{
    if (!now->bands) return G_UNKNOWN;
    uint32_t in = 0;
    for (unsigned b = 0; b < cell_band_total; b++)
        if (rows >> b & 1 && hz >= cell_bands[b].low && hz < cell_bands[b].high) in |= 1u << b;
    return in & now->done ? G_DONE : in & now->reading ? G_READING : in & now->missed ? G_MISSED : in & now->bands ? G_NOT_YET : G_UNKNOWN;
}
/* What a band without a cell has to say, the most pressing first. */
static uint8_t piece_state(const cell_now_t *now, const piece_t *p)
{
    bool seen[G_NOT_YET + 1] = { false };
    for (int k = 0; k < 32; k++) seen[ground(now, p->rows, p->lo + (double)(p->hi - p->lo) * (k + .5) / 32)] = true;
    return seen[G_READING] ? G_READING : seen[G_MISSED] ? G_MISSED : seen[G_NOT_YET] ? G_NOT_YET : seen[G_DONE] ? G_DONE : G_UNKNOWN;
}
/* Bands without a cell, all in one state: their names over the ground, the state under it. */
#define NAME_W 4
typedef struct { uint8_t band[HELD_MAX]; int n, w; bool at; } strip_t;
static void strip_add(strip_t *s, const piece_t *p)
{
    uint32_t left = p->rows;
    while (left) {
        int low = -1;
        for (unsigned b = 0; b < cell_band_total; b++)
            if (left >> b & 1 && (low < 0 || cell_bands[b].low < cell_bands[low].low)) low = (int)b;
        if (low < 0) return;
        left &= ~(1u << low);
        bool twin = false;
        for (int k = 0; k < s->n; k++) twin |= s->band[k] == cell_bands[low].band;
        if (!twin && s->n < HELD_MAX) s->band[s->n++] = (uint8_t)cell_bands[low].band;
    }
}
static void strip_draw(tui_surface *sf, tui_rect c, const strip_t *s, int state, const char *say, uint8_t paint)
{
    const int base = c.y + c.h - 3, high = base - c.y - 1;
    const uint8_t ink = state == G_NOT_YET || state == G_UNKNOWN ? TUI_ATTR(TUI_WHITE, TUI_BLACK) : paint;
    const char fill = state == G_MISSED ? 'x' : state == G_NOT_YET ? '.' : '-';
    char t[12];
    for (int x = c.x; x < c.x + c.w; x++) {
        tui_put_char(sf, c, x, base, fill, paint);
        for (int y = c.y + 1; fill != '-' && y < base; y++) if ((x + y) % 2 == 0) tui_put_char(sf, c, x, y, fill, paint);
    }
    int cols = (c.w + 1) / NAME_W;
    if (cols < 1) cols = 1;
    const int room = cols * high, shown = s->n > room ? room - 1 : s->n, slots = s->n > room ? room : s->n;
    const int rows = (slots + cols - 1) / cols;
    if (cols > slots) cols = slots;
    const int x0 = c.x + (c.w - (cols * NAME_W - 1)) / 2;
    for (int k = 0; k < slots; k++) {
        if (k < shown) snprintf(t, sizeof(t), "B%-2u", s->band[k]); else snprintf(t, sizeof(t), "+%d", s->n - shown);
        tui_put_str(sf, c, x0 + k / rows * NAME_W, base - rows + k % rows, t, ink);
    }
    if (state == G_NOT_YET && c.w >= 7) say = "not yet";
    tui_put_str(sf, c, c.x + (c.w - (int)strlen(say)) / 2, base + 1, say, state == G_NOT_YET ? ink : LIT(paint & 7));
    if (s->at) tui_put_char(sf, c, c.x + c.w / 2, base, '^', LIT(TUI_GREEN));
}
/* How wide the strips are: the word, and as many columns of names as their
   height asks for, in no more than `most` altogether. */
static const uint8_t STRIP_ORDER[] = { G_READING, G_NOT_YET, G_MISSED, G_UNKNOWN, G_DONE };
static int strips_wide(strip_t *s, const char *const *say, int high, int most)
{
    for (;;) {
        int sum = 0, big = -1;
        for (int g = 0; g <= G_NOT_YET; g++) {
            if (!s[g].n) continue;
            const int word = (int)strlen(say[g]);
            if (!s[g].w) { s[g].w = (s[g].n + high - 1) / high * NAME_W - 1; if (s[g].w < word) s[g].w = word; }
            sum += s[g].w + 1;
            if (s[g].w - NAME_W >= word && (big < 0 || s[g].w > s[big].w)) big = g;
        }
        if (sum <= most || big < 0) return sum;
        s[big].w -= NAME_W;
    }
}
static void air_picture(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    const char *const SAYS[] = { "", "empty", "now", "failed", r.w < 48 ? "wait" : "not yet" };
    const uint8_t paint[] = { LS_ATTR_FAINT, TUI_ATTR(TUI_GREEN, TUI_BLACK), LIT(TUI_GREEN), TUI_ATTR(TUI_RED, TUI_BLACK), LS_ATTR_FAINT };
    const uint32_t picked = s_sel >= 0 && s_sel < (int)s_n ? s_row[s_sel].id : 0;
    uint32_t want = now->bands | now->done | now->missed, used = 0;
    unsigned row, n = 0;
    uint16_t idx[MASTS];
    int count = 0;
    unsigned heard;
    const cell_entry_t *book = everything(&heard);
    s_air_at = r;
    s_masts = 0;
    for (unsigned i = 0; i < heard; i++) {
        if (!cell_bands_at(book[i].hz, -1, &row, 1)) continue;
        want |= 1u << row;
        if (count == MASTS || book[i].level10 == CELL_LEVEL_NONE) continue;
        /* by frequency, then number, so nothing moves when the list's order does */
        int k = count++;
        for (; k; k--) {
            const cell_entry_t *o = &book[idx[k - 1]];
            if (o->hz < book[i].hz || (o->hz == book[i].hz && o->pci <= book[i].pci)) break;
            idx[k] = idx[k - 1];
        }
        idx[k] = (uint16_t)i;
    }
    /* Bands that overlap share a piece. */
    piece_t p[HELD_MAX];
    strip_t strip[G_NOT_YET + 1] = { 0 };
    for (;;) {
        int low = -1;
        for (unsigned b = 0; b < cell_band_total; b++)
            if ((want & ~used) >> b & 1 && (low < 0 || cell_bands[b].low < cell_bands[low].low)) low = (int)b;
        if (low < 0) break;
        used |= 1u << low;
        if (n && cell_bands[low].low < p[n - 1].hi) {
            p[n - 1].rows |= 1u << low;
            if (cell_bands[low].high > p[n - 1].hi) p[n - 1].hi = cell_bands[low].high;
        } else p[n++] = (piece_t){ cell_bands[low].low, cell_bands[low].high, 1u << low, 0, 0 };
    }
    const int base = r.y + r.h - 3, high = base - r.y - 1;
    if (!n || high < 2) { if (!n) tui_put_str(sf, r, r.x + 1, r.y + r.h / 2, "No cells heard yet", LS_ATTR_FAINT); return; }
    /* Those without a cell go to the strips. */
    unsigned with = 0;
    for (unsigned k = 0; k < n; k++) {
        for (unsigned i = 0; i < heard; i++) if (book[i].hz >= p[k].lo && book[i].hz < p[k].hi && p[k].cells < 200) p[k].cells++;
        if (p[k].cells) { p[with++] = p[k]; continue; }
        p[k].state = piece_state(now, &p[k]);
        strip_add(&strip[p[k].state], &p[k]);
        strip[p[k].state].at |= now->busy && now->hz >= p[k].lo && now->hz < p[k].hi;
    }
    n = with;
    const int strips = strips_wide(strip, SAYS, high, n ? (r.w + 1) / 3 : r.w + 1), room = r.w + 1 - strips;
    /* Too many pieces for their names: neighbours a few MHz apart become one, those with the fewest cells first. */
    while ((int)n * 5 > room) {
        int at = -1;
        for (unsigned k = 0; k + 1 < n; k++)
            if (p[k + 1].lo - p[k].hi <= 12000000 && (at < 0 || p[k].cells + p[k + 1].cells < p[at].cells + p[at + 1].cells)) at = (int)k;
        if (at < 0) break;
        p[at].hi = p[at + 1].hi; p[at].rows |= p[at + 1].rows;
        p[at].cells = (uint8_t)(p[at].cells + p[at + 1].cells > 200 ? 200 : p[at].cells + p[at + 1].cells);
        memmove(&p[at + 1], &p[at + 2], (n - at - 2) * sizeof(*p));
        n--;
    }
    /* Every piece wide enough for a word, the rest shared by how many cells stand there. */
    int least = n ? room / (int)n - 1 : 0, x0 = r.x;
    if (least > 7) least = 7;
    const int spare = n ? room - (int)n * (least + 1) : 0;
    double all = 0, sum = 0;
    for (unsigned k = 0; k < n; k++) all += p[k].cells;
    for (unsigned k = 0; k < n; k++) {
        const int a = (int)(spare * sum / all);
        sum += p[k].cells;
        const int w = least + (int)(spare * sum / all) - a;
        const double lo = p[k].lo, span = p[k].hi - lo;
        const tui_rect c = tui_rect_make(x0, r.y, w, r.h);
        int said_to = -1;                       /* where the last MHz ended */
        bool taken[160] = { false }, cells = false;
        char t[40];
        for (int m = 0; m < count; m++) cells |= book[idx[m]].hz >= p[k].lo && book[idx[m]].hz < p[k].hi;
        for (int x = 0; x < w; x++) {
            const int g = ground(now, p[k].rows, lo + span * (x + .5) / w);
            tui_put_char(sf, c, x0 + x, base, g == G_MISSED ? 'x' : g == G_NOT_YET ? '.' : '-', paint[g]);
            if (g == G_MISSED || g == G_NOT_YET)
                for (int y = r.y + 1; y < base; y++) if ((x + y) % 2 == 0) tui_put_char(sf, c, x0 + x, y, g == G_MISSED ? 'x' : '.', paint[g]);
        }
        if (!cells) tui_put_str(sf, c, x0 + (w - 5) / 2, r.y + 1 + high / 2, "heard", TUI_ATTR(TUI_WHITE, TUI_BLACK));   /* and no level read */
        /* Its bands by number, those that fit: the ones cells were heard on first. */
        size_t at = 0;
        uint32_t held = 0, said = 0;
        t[0] = 0;
        for (int m = 0; m < count; m++) if (cell_bands_at(book[idx[m]].hz, -1, &row, 1) && p[k].rows >> row & 1) held |= 1u << row;
        for (int pass = 0; pass < 2; pass++)
            for (unsigned b = 0; b < cell_band_total; b++) {
                if (!((pass ? p[k].rows & ~held : held) >> b & 1)) continue;
                char one[8];
                bool twin = false;
                for (unsigned o = 0; o < cell_band_total; o++) twin |= (said >> o & 1) && cell_bands[o].band == cell_bands[b].band;
                snprintf(one, sizeof(one), "%sB%u", at ? " " : "", cell_bands[b].band);
                if (twin || (int)(at + strlen(one)) > w) continue;
                said |= 1u << b;
                at += (size_t)snprintf(t + at, sizeof(t) - at, "%s", one);
            }
        tui_put_str(sf, c, x0, base + 1, t, LIT(TUI_WHITE));
        snprintf(t, sizeof(t), w >= 8 ? "%.0f-%.0f" : "%.0f", lo / 1e6, (lo + span) / 1e6);
        if ((int)strlen(t) > w) snprintf(t, sizeof(t), "%.0f", lo / 1e6);
        tui_put_str(sf, c, x0, base + 2, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        if (now->busy && now->hz >= lo && now->hz < lo + span) tui_put_char(sf, c, x0 + (int)((now->hz - lo) / span * w), base, '^', LIT(TUI_GREEN));
        for (int m = 0, to; m < count; m = to) {
            const cell_entry_t *e = &book[idx[m]], *top = e;
            unsigned rb = 0;
            bool fresh = false, on = false;
            cell_who_t who = { CELL_WHO_NOBODY, "", NULL };
            for (to = m; to < count && book[idx[to]].hz == e->hz; to++) {
                const cell_entry_t *o = &book[idx[to]];
                const cell_who_t its = who_of(o);
                if (its.how > who.how) who = its;
                if (o->n_rb > rb) rb = o->n_rb;
                if (o->level10 > top->level10) top = o;
                fresh |= lately(o);
                on |= o->id == picked;
            }
            if (e->hz < p[k].lo || e->hz >= p[k].hi) continue;
            const double wide = rb < 25 ? rb == 15 ? 3e6 : rb ? 1.4e6 : 0 : rb * 2e5;
            int from = (int)lround((e->hz - wide / 2 - lo) / span * w), end = (int)lround((e->hz + wide / 2 - lo) / span * w);
            if (end <= from) { from = (int)((e->hz - lo) / span * w); end = from + 1; }
            if (from < 0) from = 0;
            if (end > w) end = w;
            while (from < end && taken[from]) from++;
            if (from >= end) {              /* no column of its own left: the nearest free one */
                int free = -1;
                for (int d = 1; d < w && free < 0; d++) free = from + d < w && !taken[from + d] ? from + d : end - d >= 0 && !taken[end - d] ? end - d : -1;
                if (free < 0) continue;
                from = free; end = free + 1;
            }
            for (int x = from; x < end; x++) taken[x] = true;
            const uint8_t hue = who.how ? carrier_hue(who.name) : TUI_WHITE, wall = fresh ? LIT(hue) : TUI_ATTR(hue, TUI_BLACK);
#define HIGH(l) ((int)(level_part(l) * (high - 1) + .5f) < 0 ? 1 : (int)(level_part(l) * (high - 1) + .5f) >= high ? high : 1 + (int)(level_part(l) * (high - 1) + .5f))
            const int h = HIGH(top->level10), bw = end - from;
            for (int y = 1; y <= h; y++)
                for (int x = from; x < end; x++) {
                    const bool side = x == from || x == end - 1;
                    tui_put_char(sf, c, x0 + x, base - y, y == h && bw > 1 ? fresh ? '=' : '-' : !fresh ? '.' : side ? '|' : ':', side || y == h ? wall : TUI_ATTR(hue, TUI_BLACK));
                }
            if (wide > 0 && h > 1 && high > 4) {
                snprintf(t, sizeof(t), "%.0f", wide / 1e6);
                const int at = from + (bw - (int)strlen(t) + 1) / 2;
                if ((int)strlen(t) <= bw && at > said_to) {
                    tui_put_str(sf, c, x0 + at, base - 1, t, fresh ? LIT(TUI_WHITE) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
                    said_to = at + (int)strlen(t);
                }
            }
            for (int pass = 0; pass < 2; pass++)                    /* the picked one last, over the others */
                for (int s = m; s < to; s++) {
                    const cell_entry_t *o = &book[idx[s]];
                    const bool it = o->id == picked;
                    if (it != (pass == 1)) continue;
                    const int x = x0 + from + (to - m < bw ? (bw - (to - m)) / 2 + s - m : (s - m) % bw), y = base - HIGH(o->level10);
                    const uint8_t mark = sector_hue(o->pci);
                    tui_put_char(sf, c, x, y, it ? '@' : lately(o) ? 'o' : '.', it || lately(o) ? LIT(mark) : TUI_ATTR(mark, TUI_BLACK));
                    s_mast[s_masts].x = (int16_t)x; s_mast[s_masts++].i = (int16_t)idx[s];
                }
#undef HIGH
            if (!on) continue;
            char name[24];
            cell_entry_name(&s_row[s_sel], name, sizeof(name));
            snprintf(t, sizeof(t), " %s ", name);
            int tx = x0 + from + bw / 2 - (int)strlen(t) / 2;
            if (tx > r.x + r.w - (int)strlen(t)) tx = r.x + r.w - (int)strlen(t);
            if (tx < r.x) tx = r.x;
            tui_put_str(sf, r, tx, r.y, t, BLACK_ON(hue | TUI_BRIGHT));
            for (int y = r.y + 1; y < base - h; y++) tui_put_char(sf, c, x0 + from + bw / 2, y, ':', LIT(hue));
        }
        x0 += w + 1;
    }
    /* At the right edge; without a single cell they have the whole width. */
    int left = 0;
    for (unsigned g = 0; g < sizeof(STRIP_ORDER); g++) left += strip[STRIP_ORDER[g]].n != 0;
    int more = n ? 0 : r.w + 1 - strips;
    if (n) x0 = r.x + r.w + 1 - strips;
    for (unsigned g = 0; g < sizeof(STRIP_ORDER); g++) {
        const strip_t *it = &strip[STRIP_ORDER[g]];
        if (!it->n) continue;
        const int w = it->w + more / left;
        more -= more / left--;
        strip_draw(sf, tui_rect_make(x0, r.y, w, r.h), it, STRIP_ORDER[g], SAYS[STRIP_ORDER[g]], paint[STRIP_ORDER[g]]);
        x0 += w + 1;
    }
}
/* A tap takes the nearest mast; again on the same spot, the next one there. */
static bool mast_hit(int col, int row)
{
    if (!s_masts || !tui_rect_contains(s_air_at, col, row)) return false;
    unsigned heard;
    const cell_entry_t *book = everything(&heard);
    int best = -1, off = 6, next = -1;
    for (int k = 0; k < s_masts; k++) {
        const int d = abs(s_mast[k].x - col);
        if (d < off) { off = d; best = k; }
    }
    if (best < 0) return true;
    if (s_mast[best].i >= (int)heard) return true;
    if (s_sel >= 0 && s_sel < (int)s_n && book[s_mast[best].i].id == s_row[s_sel].id)
        for (int k = 0, o = 3; k < s_masts; k++) {
            const int d = s_mast[k].x - s_mast[best].x;
            if (k != best && abs(d) < o) { o = abs(d); next = k; }
        }
    const int at = s_mast[next >= 0 ? next : best].i;
    if (at >= (int)heard) return true;
    const uint32_t id = book[at].id;
    unsigned i = 0;
    while (i < s_n && s_row[i].id != id) i++;
    if (i < s_n) pick((int)i);
    else { s_show = CELL_SHOW_ALL; s_loaded_us = 0; s_sel_id = id; }        /* the tab does not have it: all of them do */
    s_free = false;
    return true;
}
/* The picked cell in one line. */
static void picked_line(tui_surface *sf, tui_rect box, int y)
{
    if (s_sel < 0 || s_sel >= (int)s_n) return;
    const cell_entry_t *e = &s_row[s_sel];
    char t[80], b[8];
    band_text(e->hz, b, sizeof(b));
    snprintf(t, sizeof(t), "%s %.1f MHz", b, e->hz / 1e6);
    if (e->level10 != CELL_LEVEL_NONE) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %d dBm", (int)lroundf(e->level10 / 10.f));
    if (e->n_rb) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %s", width_text(e->n_rb));
    if (e->ports) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %u ant", e->ports);
    t[box.w - 4 < (int)sizeof(t) ? box.w - 4 : (int)sizeof(t) - 1] = 0;
    tui_put_str(sf, box, box.x + 2, y, t, LIT(sector_hue(e->pci)));
}
/* Against the last visit, in one line. */
static int since_line(tui_surface *sf, tui_rect r, int x, int y)
{
    char t[48], at[24];
    if (!s_here.before) return x;
    when_text(s_here.last_at, at, sizeof(at));
    if (strlen(at) > 6 && r.w < 60) at[6] = 0;              /* the day is enough where it is narrow */
    snprintf(t, sizeof(t), "SINCE %s", at);
    tui_put_str(sf, r, x, y, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    x += (int)strlen(t) + 2;
    const struct { unsigned n; const char *what; uint8_t hue; } P[] = { { s_here.news, "new", TUI_GREEN }, { s_here.lost, "lost", TUI_RED }, { s_here.up, "up", TUI_GREEN }, { s_here.down, "down", TUI_YELLOW } };
    bool any = false;
    for (int i = 0; i < 4; i++) {
        if (!P[i].n) continue;
        snprintf(t, sizeof(t), "%u %s", P[i].n, P[i].what);
        if (x + (int)strlen(t) > r.x + r.w) break;
        tui_put_str(sf, r, x, y, t, LIT(P[i].hue));
        x += (int)strlen(t) + 2;
        any = true;
    }
    if (!any) tui_put_str(sf, r, x, y, "as it was", TUI_ATTR(TUI_WHITE, TUI_BLACK));
    return x;
}
/* Keep the ink and its two margins on one continuous field. */
static int status_chip(tui_surface *sf, tui_rect box, int x, int y, const char *label, bool lit, uint8_t hue)
{
    const char *text=ls_tr(label);
    const int w=(int)strlen(text)+2;
    if (x+w>=box.x+box.w) return x;
    const uint8_t attr=lit ? TUI_ATTR(TUI_BLACK,hue|TUI_BRIGHT) : TUI_ATTR(TUI_WHITE|TUI_BRIGHT,hue);
    tui_fill(sf,tui_rect_make(x,y,w,1),' ',attr);
    tui_put_str(sf,box,x+1,y,text,attr);
    if (!lit) for (int k=x;k<x+w;k++) sf->back[y*sf->w+k].face=TUI_PAPER_LIGHT;
    return x+w+1;
}

/* The search: where it is, on what, and what this channel gave. With `air` rows
   to spare and nothing running, what was found stands there. Returns the row
   under the box. */
static int head(tui_surface *sf, tui_rect a, const cell_now_t *now, bool tall, int air)
{
    const uint8_t white = TUI_ATTR(TUI_WHITE, TUI_BLACK), yellow = ls_ink(LS_INK_WARN, LIT(TUI_YELLOW));
    const bool note = now->note && now->note[0];
    const bool found = !now->busy && air >= 7;
    if (!found) air = 0;
    const bool tight = found && air < 8;
    if (tight) --air;  /* Give the status chips their own line below the frame. */
    const bool reach = found && !tight && !s_count.total && !now->names;
    const int h = tight ? 5 + air : found ? 5 + air + (note ? 1 : 0) : (tall ? 12 : 6) + (note ? 1 : 0) + (now->names ? 0 : 1);
    const tui_rect box = tui_rect_make(a.x, a.y, a.w, h);
    char t[96];
    ls_panel_box(sf, box, "CELL WATCH", TUI_MAGENTA);
    if (!found) tower(sf, box, box.x + box.w - 9, box.y + 1, now->busy ? now->here : s_count.now);
    int y = box.y + 1, x = box.x + 2;
    s_radio_at = tui_rect_make(x, y - 1, 0, 3);
    x = status_chip(sf, box, x, y, now->radio, now->busy, TUI_CYAN) + 1;
    s_radio_at.w = x - s_radio_at.x;
    x = status_chip(sf, box, x, y, now->fix ? "GPS FIX" : "NO FIX", now->fix, TUI_GREEN) + 1;
    if (now->gain_db) {
        snprintf(t, sizeof(t), "GAIN %d dB", now->gain_db);
        x = status_chip(sf, box, x, y, t, now->busy, TUI_YELLOW) + 1;
    }
    y++;
    if (found) {
        air_picture(sf, tui_rect_make(box.x + 1, y, box.w - 2, air), now);
        y += air;
        if (reach) {
            LS_SNPRINTF(t_cell_list_reach, t, sizeof(t), "%s: sector, width, level. Names: HIGH RATE", now->radio);
            tui_put_str(sf, box, box.x + 2, y, t, yellow);
        }
        picked_line(sf, box, y++);
        if (tight) {
            s_note_y = y;
            if (!note && s_here.before) since_line(sf, tui_rect_make(box.x + 1, box.y, box.w - 2, box.h), box.x + 2, y);
            else tui_put_str(sf, box, box.x + 2, y, note ? now->note : now->phase, note && now->bad ? ls_ink(LS_INK_BAD, LIT(TUI_RED)) : white);
            return box.y + box.h;
        }
        if (s_fresh) snprintf(t, sizeof(t), "%s / %u cell%s, %u named", now->phase, s_fresh, s_fresh == 1 ? "" : "s", s_fresh_named);
        else snprintf(t, sizeof(t), "%s", now->phase);
        tui_put_str(sf, box, box.x + 2, y++, t, white);
        s_note_y = y;
        if (note) tui_put_str(sf, box, box.x + 2, y++, now->note, now->bad ? ls_ink(LS_INK_BAD, LIT(TUI_RED)) : white);
        return box.y + box.h;
    }
    char where[40] = "";
    if (now->hz) cell_band_label(now->hz, -1, where, sizeof(where));
    if (tall) {
        const tui_rect digits = tui_rect_make(box.x + 1, box.y, box.w - 12, box.h);
        if (now->hz) ls_radio_frequency_draw(sf, digits, y - box.y + 1, now->hz, ls_ink_hue(LIT(TUI_MAGENTA)));
        else ls_radio_digits_draw(sf, digits, y - box.y + 1, "0.0000", LS_ATTR_FAINT);
        tui_put_str(sf, box, box.x + box.w - 9, y + 4, "MHz", now->hz ? LIT(TUI_WHITE) : LS_ATTR_FAINT);
        y += 6;
        tui_put_str(sf, box, box.x + 2, y, where, yellow);
    } else {
        if (now->hz) snprintf(t, sizeof(t), "%.3f MHz", now->hz / 1e6); else snprintf(t, sizeof(t), "---.--- MHz");
        tui_put_str(sf, box, box.x + 2, y, t, ls_ink_hue(LIT(TUI_MAGENTA)));
        tui_put_str(sf, box, box.x + 4 + (int)strlen(t), y, where, yellow);
    }
    y++;
    if (now->busy && now->here && !now->reading_name) {
        const unsigned named = now->named > s_fresh_named ? now->named : s_fresh_named;
        LS_SNPRINTF(t_cell_list_phase_here, t, sizeof(t), "%s / %u here, %u named", now->phase, now->here, named);
        if ((int)strlen(t) > box.w - 4) snprintf(t, sizeof(t), "%u here, %u named", now->here, named);
    } else snprintf(t, sizeof(t), "%s", now->phase);
    tui_put_str(sf, box, box.x + 2, y++, t, now->busy ? LIT(TUI_GREEN) : white);
    if (now->stops) snprintf(t, sizeof(t), "%u of %u", now->at, now->stops); else t[0] = 0;
    if (now->round) snprintf(t + strlen(t), sizeof(t) - strlen(t), " / round %u", now->round + 1);
    int mw = box.w - 6 - (int)strlen(t);
    if (mw > 40) mw = 40;
    ls_meter_ascii(sf, box, box.x + 2, y, mw, now->stops ? (float)now->at / now->stops : 0.f, TUI_GREEN | TUI_BRIGHT);
    if (!now->reading_name) tui_put_str(sf, box, box.x + 3 + mw, y, t, white);
    y++;
    if (!now->names) {
        if (box.w < 54) snprintf(t, sizeof(t), "%s", ls_tr("levels only, names: HIGH RATE"));
        else LS_SNPRINTF(t_cell_list_reach, t, sizeof(t), "%s: sector, width, level. Names: HIGH RATE", now->radio);
        tui_put_str(sf, box, box.x + 2, y++, t, yellow);
    }
    s_note_y = y;
    if (note) tui_put_str(sf, box, box.x + 2, y++, now->note, now->bad ? ls_ink(LS_INK_BAD, LIT(TUI_RED)) : white);
    return box.y + box.h;
}
/* How many cells each band gave, strongest colour for the operator most seen. */
static void bands_plate(tui_surface *sf, tui_rect r)
{
    struct { unsigned band, n, named; } b[HELD_MAX];
    unsigned heard;
    const cell_entry_t *book = everything(&heard);
    unsigned nb = 0, most = 1;
    for (unsigned i = 0; i < heard; i++) {
        unsigned row, k = 0;
        if (!cell_bands_at(book[i].hz, -1, &row, 1)) continue;
        for (; k < nb; k++) if (b[k].band == cell_bands[row].band) break;
        if (k == nb) { if (nb == HELD_MAX) continue; b[nb].band = cell_bands[row].band; b[nb].n = b[nb].named = 0; nb++; }
        b[k].n++; b[k].named += book[i].named;
        if (b[k].n > most) most = b[k].n;
    }
    ls_panel_box(sf, r, "CELLS BY BAND", TUI_CYAN);
    if (!nb) tui_put_str(sf, r, r.x + 2, r.y + 2, "nothing heard yet", LS_ATTR_FAINT);
    static const uint8_t HUE[] = { TUI_CYAN, TUI_MAGENTA, TUI_GREEN, TUI_YELLOW, TUI_BLUE, TUI_RED };
    for (unsigned k = 0; k < nb && (int)k < r.h - 2; k++) {
        char t[32];
        const int y = r.y + 1 + (int)k;
        snprintf(t, sizeof(t), "B%-3u", b[k].band);
        tui_put_str(sf, r, r.x + 2, y, t, LIT(TUI_WHITE));
        ls_meter_ascii(sf, r, r.x + 7, y, r.w - 26, (float)b[k].n / most, HUE[k % 6] | TUI_BRIGHT);
        LS_SNPRINTF(t_cell_list_band_counts, t, sizeof(t), "%3u  %u named", b[k].n, b[k].named);
        tui_put_str(sf, r, r.x + r.w - 17, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
}
static void tabs(tui_surface *sf, tui_rect r)
{
    char n[4][24];
    const unsigned diff = s_here.news + s_here.lost + s_here.up + s_here.down;
    snprintf(n[0], sizeof(n[0]), "%s %u", ls_tr("ALL"), s_count.total);
    snprintf(n[1], sizeof(n[1]), "%s %u", ls_tr("NAMED"), s_count.named);
    snprintf(n[2], sizeof(n[2]), "%s %u", ls_tr("CHECK"), s_count.why);
    if (s_here.before) snprintf(n[3], sizeof(n[3]), "%s %u", ls_tr("DIFF"), diff);
    else snprintf(n[3], sizeof(n[3]), "%s -", ls_tr("DIFF"));
    const ls_btn_t b[4] = {
        { n[0], NULL, '1', s_show == CELL_SHOW_ALL, false, false },
        { n[1], NULL, '2', s_show == CELL_SHOW_NAMED, false, false },
        { n[2], NULL, '3', s_show == CELL_SHOW_WHY, false, s_count.why != 0 },
        { n[3], NULL, '4', s_show == SHOW_DIFF, false, diff != 0 },
    };
    ls_btn_bar_app_slot(sf, r, b, 4, -1, LS_BTN_SLOT_QUICK);
}
/* "NEW", "+8", "-12" against the last visit; nothing when it is as it was. */
static bool diff_text(int i, char *out, size_t n)
{
    if (s_how[i] == LAP_VISIT_NEW) snprintf(out, n, "NEW");
    else if (s_how[i] == LAP_VISIT_UP || s_how[i] == LAP_VISIT_DOWN) snprintf(out, n, "%+d", (int)lroundf(s_db[i] / 10.f));
    else return false;
    return true;
}
static uint8_t diff_hue(int i) { return (s_how[i] == LAP_VISIT_DOWN ? TUI_RED : TUI_GREEN) | TUI_BRIGHT; }
static bool where_am_i(double *lat, double *lon)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t g;
    ls_gps_get(&g);
    *lat = g.lat_deg; *lon = g.lon_deg;
    return cell_gps_valid(g.fix, g.last_fix_us, esp_timer_get_time(), g.lat_deg, g.lon_deg, g.hdop);
}
static const char *const WIND[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
static const char *wind(double deg) { return WIND[(int)lround(deg / 45 + 8) & 7]; }
static void far_text(double m, char *d, size_t n)
{
    if (!ls_units_imperial()) snprintf(d, n, m < 1000 ? "%.0f m" : "%.1f km", m < 1000 ? m : m / 1000.);
    else snprintf(d, n, m < 300 ? "%.0f ft" : "%.1f mi", m < 300 ? m * 3.28084 : m / 1609.344);
}
/* Where it stands: how far and which way when bearings from two places cross,
   else the way it was from where the bearing was taken. */
static void mast_text(const cell_mast_t *m, bool here, double lat, double lon, char *out, size_t n, bool full)
{
    if (m->crossed && here) {
        const double north = (m->at.lat - lat) * 111195., east = (m->at.lon - lon) * 111195. * cos(lat * M_PI / 180.);
        double deg = atan2(east, north) * 180. / M_PI;
        char d[16], e[16];
        if (deg < 0) deg += 360;
        far_text(sqrt(north * north + east * east), d, sizeof(d));
        far_text(m->at.error_m, e, sizeof(e));
        if (full) snprintf(out, n, "%s %s, give or take %s", d, wind(deg), e); else snprintf(out, n, "%s %s", d, wind(deg));
    } else if (full) snprintf(out, n, "%03.0f %s +-%.0f deg", (double)m->best.deg, wind(m->best.deg), (double)m->best.sigma);
    else snprintf(out, n, "%03.0f %s", (double)m->best.deg, wind(m->best.deg));
}
static void tower_line(tui_surface *sf, tui_rect r, int y, const line_t *l)
{
    const cell_entry_t *lead = &s_row[s_ord[l->at]], *last = lead;
    unsigned sectors = 0, bands = 0, whys = 0;
    uint32_t seen = 0;
    char t[64], name[32];
    for (unsigned k = 0; k < l->n; k++) {
        const cell_entry_t *e = &s_row[s_ord[l->at + k]];
        unsigned row;
        if (e->named && !lead->named) lead = e;
        if (e->heard > last->heard || (e->heard == last->heard && e->last > last->last)) last = e;
        sectors += !k || e->pci != s_row[s_ord[l->at + k - 1]].pci;
        if (cell_bands_at(e->hz, -1, &row, 1) && !(seen >> row & 1)) { seen |= 1u << row; bands++; }
        whys += e->why != 0;
    }
    tui_hline(sf, r, r.x + 1, y, r.w - 3, '-', LS_ATTR_FAINT);
    cell_who_t who = { CELL_WHO_NOBODY, "", NULL };
    for (unsigned k = 0; k < l->n; k++) if (s_who[s_ord[l->at + k]].how > who.how) who = s_who[s_ord[l->at + k]];
    if (lead->named) { cell_entry_name(lead, name, sizeof(name)); snprintf(t, sizeof(t), " %.14s ", name); }
    else if (lead->sources & CELL_BY_NR) snprintf(t, sizeof(t), " 5G NR UNNAMED ");
    else if (lead->sources & CELL_BY_C6) snprintf(t, sizeof(t), " UNNAMED ");
    else if (who.how == CELL_WHO_CHANNEL) snprintf(t, sizeof(t), " %s likely by frequency ", who.name);
    else snprintf(t, sizeof(t), who.how == CELL_WHO_EARLIER ? " %s " : who.how ? " %s? " : " TOWER ", who.name);
    const uint8_t hue = lead->named ? hue_of(lead) : who.how ? carrier_hue(who.name) : TUI_WHITE;
    tui_put_str(sf, r, r.x + 1, y, t, l->fresh ? ls_ink(LS_INK_SELECT, BLACK_ON(hue)) : LIT(TUI_WHITE));
    int x = r.x + 1 + (int)strlen(t);
    if (l->news) { tui_put_str(sf, r, x + 1, y, " NEW ", BLACK_ON(TUI_GREEN | TUI_BRIGHT)); x += 6; }
    if (whys) { tui_put_str(sf, r, x + 1, y, " CHECK ", BLACK_ON(TUI_YELLOW | TUI_BRIGHT)); x += 8; }
    if (lead->named) snprintf(t, sizeof(t), " site %lu ", (unsigned long)lead->eci >> 8);
    else if (who.how == CELL_WHO_EARLIER) snprintf(t, sizeof(t), " site %lu ", (unsigned long)who.from->eci >> 8);
    else if (l->n == 1) snprintf(t, sizeof(t), " 1 sector ");
    else snprintf(t, sizeof(t), " %u sector%s on %u band%s ", sectors, sectors == 1 ? "" : "s", bands, bands == 1 ? "" : "s");
    tui_put_str(sf, r, x, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    x += (int)strlen(t);
    cell_mast_t m;
    double lat, lon;
    const bool here = where_am_i(&lat, &lon);
    cell_mast(lead, s_bear, s_bears, here, lat, lon, &m);
    if (m.lines) {
        mast_text(&m, here, lat, lon, t, sizeof(t), false);
        tui_put_str(sf, r, x + 1, y, t, LIT(TUI_YELLOW));
    }
    age_text(last, name, 16);
    snprintf(t, sizeof(t), " %s", name);
    tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
}
/* One sector number and every carrier it was heard on. */
static void sector_lines(tui_surface *sf, tui_rect r, int y, const line_t *l)
{
    const cell_entry_t *first = &s_row[s_ord[l->at]];
    const uint8_t hue = sector_hue(first->pci), white = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const int cw = (r.w - 8) / s_chips;
    char t[100], b[8];
    snprintf(t, sizeof(t), "%4u ", first->pci);
    tui_put_str(sf, r, r.x + 1, y, t, l->fresh ? BLACK_ON(hue | TUI_BRIGHT) : TUI_ATTR(hue, TUI_BLACK));
    tui_put_str(sf, r, r.x + 1, y + 1, "     ", l->fresh ? BLACK_ON(hue | TUI_BRIGHT) : white);
    const cell_entry_t *why = NULL;
    for (unsigned k = 0; k < l->n; k++) {
        const int i = s_ord[l->at + k], cx = r.x + 7 + (int)(k % (unsigned)s_chips) * cw, cy = y + (int)(k / (unsigned)s_chips) * 2;
        const cell_entry_t *e = &s_row[i];
        const uint8_t bg = i == s_sel ? TUI_BLUE : TUI_BLACK;
        if (e->why && !why) why = e;
        const tui_rect chip = tui_rect_intersect(r, tui_rect_make(cx, cy, cw - 1, 2));
        if (i == s_sel) tui_fill(sf, chip, ' ', TUI_ATTR(TUI_WHITE, TUI_BLUE));
        band_text(e->hz, b, sizeof(b));
        if(e->named && e->band) snprintf(b,sizeof(b),"B%u",e->band);
        if(e->sources & CELL_BY_NR) snprintf(t,sizeof(t),"NR %.2f", e->hz/1e6);
        else snprintf(t, sizeof(t), "%s %.1f", b, e->hz / 1e6);
        const int right = cx + cw - 1;
        const int label_end = cx + (int)strlen(t);
        const uint8_t label = i == s_sel ? LIT(TUI_CYAN) : TUI_ATTR(l->fresh ? TUI_CYAN | TUI_BRIGHT : TUI_CYAN, TUI_BLACK);
        tui_put_str(sf, chip, cx, cy, t, label);
        if (l->fresh && !e->why && !l->news && diff_text(i, t, sizeof(t))) {
            const int at = right - (int)strlen(t);
            if (at > label_end) tui_put_str(sf, chip, at, cy, t, TUI_ATTR(diff_hue(i), bg));
        }
        if (e->why && right > label_end) tui_put_char(sf, chip, right - 1, cy, '!', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, bg));
        if (e->level10 != CELL_LEVEL_NONE) {
            snprintf(t, sizeof(t), "%4d", (int)lroundf(e->level10 / 10.f));
            ls_meter_ascii(sf, chip, cx, cy + 1, cw - 6, level_part(e->level10), level_hue(e->level10));
        } else snprintf(t, sizeof(t), "  --");
        tui_put_str(sf, chip, right - 4, cy + 1, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg));
    }
    /* A sector on one carrier has room to say more. */
    if (l->n == 1 && s_chips > 1) {
        const int x = r.x + 7 + cw;
        const char *w = width_text(first->n_rb);
        if (first->sources & CELL_BY_NR) snprintf(t,sizeof(t),"MIB  SFN %u  beam %u",first->nr_sfn,first->nr_beam);
        else if (w[0]) snprintf(t, sizeof(t), "%s  %u antenna%s", w, first->ports, first->ports == 1 ? "" : "s"); else snprintf(t, sizeof(t), "sync only");
        tui_put_str(sf, r, x, y, t, white);
        if (first->named) snprintf(t, sizeof(t), "area %u cell %lu", first->tac, (unsigned long)first->eci);
        else snprintf(t, sizeof(t), "heard %ux", first->looks);
        if (first->named && x + (int)strlen(t) > r.x + r.w - 2) snprintf(t, sizeof(t), "cell %lu", (unsigned long)first->eci);
        tui_put_str(sf, r, x, y + 1, t, white);
    }
    if (why) {
        cell_why_text(why, why->why & (unsigned)-why->why, t, sizeof(t));
        t[r.w - 10 < (int)sizeof(t) ? r.w - 10 : (int)sizeof(t) - 1] = 0;
        tui_put_str(sf, r, r.x + 7, y + l->h - 1, t, LIT(TUI_YELLOW));
    }
}
/* Who can be heard here and how well: the best cell of each carrier in what
   was heard lately. Answers the rows it took. */
static int carriers(tui_surface *sf, tui_rect r)
{
    const int most = r.h / 4 < CARRIERS ? r.h / 4 : CARRIERS, n = (int)s_carriers < most ? (int)s_carriers : most;
    if (!n || r.h < 14 || s_show != CELL_SHOW_ALL) return 0;
    char t[48], b[8];
    int y = r.y, wide = 0;
    for (int i = 0; i < n; i++) {
        const int l = s_carrier[i].by_frequency ? 25 : (int)strlen(s_carrier[i].name) + !s_carrier[i].sure;
        if (l > wide) wide = l;
    }
    if (r.w < 49 && wide > 14) wide = 14;
    for (int i = 0; i < n; i++, y++) {
        const cell_carrier_t *c = &s_carrier[i];
        const uint8_t hue = carrier_hue(c->name);
        if (c->by_frequency) snprintf(t, sizeof(t), "%s likely by frequency", c->name);
        else snprintf(t, sizeof(t), "%.*s%s", 14 - !c->sure, c->name, c->sure ? "" : "?");
        tui_put_str(sf, r, r.x + 1, y, t, LIT(hue));
        if (c->by_frequency && r.w < 49) continue;
        const int mw = r.w - 25 - wide > 36 ? 36 : r.w - 25 - wide;
        if (mw>0) ls_meter_ascii(sf, r, r.x + 2 + wide, y, mw, level_part(c->best->level10), level_hue(c->best->level10));
        band_text(c->best->hz, b, sizeof(b));
        snprintf(t, sizeof(t), "%4d %-4s %u cell%s", (int)lroundf(c->best->level10 / 10.f), b, c->cells, c->cells == 1 ? "" : "s");
        tui_put_str(sf, r, r.x + 3 + wide + mw, y, t, TUI_ATTR(TUI_WHITE | (i ? 0 : TUI_BRIGHT), TUI_BLACK));
    }
    if (s_here.before) { since_line(sf, r, r.x + 1, y); y++; }
    return y - r.y + 1;
}
/* With no cell to list, the bands a search walks, a line each: where it lies,
   how wide it is, how far this pass got, and what the book holds from it. A bar
   is as long as its band is wide, so every bar has one scale. */
static EXT_RAM_BSS_ATTR struct { int16_t n, best10; cell_entry_t last; } s_held[HELD_MAX];
static void bands_held(void)
{
    static uint32_t rev;
    static int show = -1;
    if (show == s_show && rev == cell_store_revision()) return;
    rev = cell_store_revision();
    show = s_show;
    memset(s_held, 0, sizeof(s_held));
    if (s_show == CELL_SHOW_ALL) return;        /* the list is empty: so is the book */
    /* s_row is free here: the list shows none of it. */
    const unsigned n = cell_store_list(CELL_ORDER_NEWEST, CELL_SHOW_ALL, s_row, CELL_BOOK_MAX);
    for (unsigned i = 0; i < n; i++)
        for (unsigned b = 0; b < cell_band_total && b < HELD_MAX; b++) {
            if (s_row[i].hz < cell_bands[b].low || s_row[i].hz >= cell_bands[b].high) continue;
            if (!s_held[b].n++) { s_held[b].last = s_row[i]; s_held[b].best10 = s_row[i].level10; }
            else if (s_row[i].level10 != CELL_LEVEL_NONE && (s_held[b].best10 == CELL_LEVEL_NONE || s_row[i].level10 > s_held[b].best10)) s_held[b].best10 = s_row[i].level10;
        }
}
/* The region's bands that lie whole inside this one: a search takes only the
   wider, and somebody looking for B5 has to find it. " with B5", or nothing. */
static void inside_text(unsigned row, const char *with, char *out, size_t n)
{
    const uint32_t mine = cell_region_rows(cell_region());
    const cell_band_t *w = &cell_bands[row];
    size_t used = 0;
    out[0] = 0;
    for (unsigned b = 0; b < cell_band_total && used < n; b++)
        if (b != row && (mine >> b & 1) && cell_bands[b].band != w->band && cell_bands[b].low >= w->low && cell_bands[b].high <= w->high)
            used += (size_t)snprintf(out + used, n - used, "%s%u", used ? " B" : with, cell_bands[b].band);
}
static void band_lines(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    tui_rect lens;
    if (ls_tui_cutout(&lens) && lens.x >= r.x + 32 && lens.x < r.x + r.w &&
        lens.y < r.y + r.h && lens.y + lens.h > r.y)
        r.w = lens.x - r.x - 1;
    static const char *const SAYS[] = { "", "no cell heard", "listening now", "not measured", "not searched yet" };
    static const char *const SHORT[] = { "", "none", "now", "failed", "wait" };
    const uint8_t paint[] = { LS_ATTR_FAINT, TUI_ATTR(TUI_GREEN, TUI_BLACK), LIT(TUI_GREEN), LIT(TUI_RED), TUI_ATTR(TUI_CYAN, TUI_BLACK) };
    uint8_t at[HELD_MAX];
    int n = 0, widest = 1;
    const uint32_t want = now->bands | now->done | now->missed;
    for (unsigned b = 0; b < cell_band_total && b < HELD_MAX; b++) {
        if (!(want >> b & 1)) continue;
        int k = n++;
        for (; k && cell_bands[at[k - 1]].low > cell_bands[b].low; k--) at[k] = at[k - 1];
        at[k] = (uint8_t)b;
        const int w = (int)((cell_bands[b].high - cell_bands[b].low) / 1000000);
        if (w > widest) widest = w;
    }
    if (!n || r.h < 1) return;
    bands_held();
    const int cols = r.h < n ? 2 : 1, down = (n + cols - 1) / cols, each = r.h / down < 1 ? 1 : r.h / down > 3 ? 3 : r.h / down;
    const int cw = r.w / cols;
    for (int i = 0; i < n; i++) {
        const cell_band_t *b = &cell_bands[at[i]];
        const uint32_t bit = 1u << at[i];
        const int g = now->reading & bit ? G_READING : now->missed & bit ? G_MISSED : now->done & bit ? G_DONE : G_NOT_YET;
        const tui_rect c = tui_rect_make(r.x + i / down * cw, r.y + i % down * each, i / down < cols - 1 ? cw - 1 : cw, each);
        if (c.y >= r.y + r.h) continue;
        const int mhz = (int)((b->high - b->low) / 1000000), said = s_held[at[i]].n;
        /* Cells in the book from a band that was walked: "no cell" would be wrong. */
        const char *says = g == G_DONE && said ? "searched" : cw >= 32 ? SAYS[g] : SHORT[g];
        char t[48], age[16], in[20];
        snprintf(t, sizeof(t), "B%u", b->band);
        tui_put_str(sf, c, c.x, c.y, t, LIT(TUI_WHITE));
        snprintf(t, sizeof(t), "%lu-%lu", (unsigned long)(b->low / 1000000), (unsigned long)(b->high / 1000000));
        tui_put_str(sf, c, c.x + 4, c.y, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        if (each == 1) {
            int state = 12;             /* two further on in a column with a band above 1 GHz */
            for (int k = i / down * down; k < n && k / down == i / down; k++) if (cell_bands[at[k]].high >= 1000000000u) state = 14;
            tui_put_str(sf, c, c.x + state, c.y, says, paint[g]);
            inside_text(at[i], "+B", in, sizeof(in));
            const int past = state + 1 + (int)strlen(says);
            if (c.w >= past + (int)strlen(in)) tui_put_str(sf, c, c.x + past, c.y, in, TUI_ATTR(TUI_CYAN, TUI_BLACK));
            continue;
        }
        if (said) {
            age_text(&s_held[at[i]].last, age, sizeof(age));
            if (s_held[at[i]].best10 == CELL_LEVEL_NONE) snprintf(t, sizeof(t), "%d cell%s, %s", said, said == 1 ? "" : "s", age);
            else snprintf(t, sizeof(t), "%d cell%s, best %d dBm, %s", said, said == 1 ? "" : "s", s_held[at[i]].best10 / 10, age);
        } else {
            inside_text(at[i], ", with B", in, sizeof(in));
            snprintf(t, sizeof(t), "%d MHz wide%s", mhz, in);
        }
        tui_put_str(sf, c, c.x + 16, c.y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        const int room = c.w - 4 - 18, len = mhz * room / widest < 1 ? 1 : mhz * room / widest;
        const int here = now->reading & bit && now->hz >= b->low && now->hz < b->high ? (int)((uint64_t)(now->hz - b->low) * len / (b->high - b->low)) : -1;
        for (int x = 0; x < len; x++)
            tui_put_char(sf, c, c.x + 4 + x, c.y + 1, x == here ? '^' : g == G_MISSED ? 'x' : g == G_DONE || x < here ? '=' : '.', x == here ? LIT(TUI_YELLOW) : paint[g]);
        tui_put_str(sf, c, c.x + c.w - 17, c.y + 1, says, paint[g]);
    }
}
/* One that was here last time, whose channel was searched and did not have it. */
static void gone_line(tui_surface *sf, tui_rect r, int y, unsigned i)
{
    const uint32_t key = s_here.gone[i].key;
    cell_entry_t e = { .hz = CELL_VISIT_HZ(key), .pci = (uint16_t)CELL_VISIT_PCI(key) };
    unsigned n;
    const cell_entry_t *book = everything(&n);
    for (unsigned k = 0; k < n; k++) if (book[k].hz == e.hz && book[k].pci == e.pci) { e = book[k]; break; }
    const cell_who_t who = who_of(&e);
    char t[48], b[8];
    snprintf(t, sizeof(t), "%4u ", e.pci);
    tui_put_str(sf, r, r.x + 1, y, t, TUI_ATTR(sector_hue(e.pci), TUI_BLACK));
    band_text(e.hz, b, sizeof(b));
    snprintf(t, sizeof(t), "%s %.1f", b, e.hz / 1e6);
    tui_put_str(sf, r, r.x + 7, y, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    snprintf(t, sizeof(t), "was %d", (int)lroundf(s_here.gone[i].level10 / 10.f));
    tui_put_str(sf, r, r.x + 20, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (who.how == CELL_WHO_CHANNEL) snprintf(t, sizeof(t), "%s likely by frequency", who.name);
    else snprintf(t, sizeof(t), "%s%s", who.how ? who.name : "", who.how && who.how < CELL_WHO_EARLIER ? "?" : "");
    tui_put_str(sf, r, r.x + 30, y, t, TUI_ATTR(carrier_hue(who.name), TUI_BLACK));
}
/* What differs, over the last visits, the oldest left: so one sees whether a
   lost cell comes and goes or was never missed before. */
static void strip_plate(tui_surface *sf, tui_rect r)
{
    const int lw = 17, cw = 6;
    int cols = (r.w - lw - 2) / cw;
    if (cols > s_strip_visits) cols = s_strip_visits;
    if (cols < 2 || r.h < 5 || !s_strips) return;
    const int each = (int)s_strips * 3 + 2 <= r.h ? 3 : (int)s_strips * 2 + 3 <= r.h ? 2 : 1;
    char t[48];
    struct tm tm, today;
    ls_panel_box(sf, r, "VISIT BY VISIT", TUI_CYAN);
    const time_t clock = time(NULL);
    const bool dated = ls_tz_local(clock, &today);
#define COL(back) (r.x + lw + (cols - 1 - (back)) * cw)
    for (int c = 0; c < cols; c++) {
        if (!c) snprintf(t, sizeof(t), "  now");
        else if (!s_strip_at[c] || !ls_tz_local((time_t)s_strip_at[c], &tm)) snprintf(t, sizeof(t), "    ?");
        else strftime(t, sizeof(t), dated && tm.tm_yday == today.tm_yday && tm.tm_year == today.tm_year ? "%H:%M" : "%m/%d", &tm);
        tui_put_str(sf, r, COL(c), r.y + 1, t, c ? TUI_ATTR(TUI_CYAN, TUI_BLACK) : LIT(TUI_WHITE));
    }
    int y = r.y + 2;
    for (unsigned i = 0; i < s_strips && y + (each > 1) + 1 < r.y + r.h; i++, y += each) {
        const uint32_t key = s_strip[i].key;
        const uint8_t how = s_strip[i].how, hue = how == LOST_NOW ? TUI_RED : how == LAP_VISIT_DOWN ? TUI_YELLOW : TUI_GREEN;
        char b[8];
        band_text(CELL_VISIT_HZ(key), b, sizeof(b));
        snprintf(t, sizeof(t), "%s %.1f", b, CELL_VISIT_HZ(key) / 1e6);
        tui_put_str(sf, r, r.x + 2, y, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        snprintf(t, sizeof(t), "%u", (unsigned)CELL_VISIT_PCI(key));
        tui_put_str(sf, r, r.x + 13, y, t, LIT(sector_hue(CELL_VISIT_PCI(key))));
        unsigned heard = 0, missed = 0;
        for (int c = 0; c < s_strip_visits; c++) {
            const int l = s_strip[i].level10[c];
            if (c) { heard += l > NOT_HEARD; missed += l == NOT_HEARD; }
            if (c >= cols) continue;
            if (l == NOT_KNOWN) { tui_put_str(sf, r, COL(c) + 4, y, ".", LS_ATTR_FAINT); continue; }
            if (l == NOT_HEARD) { tui_put_str(sf, r, COL(c) + 2, y, "---", TUI_ATTR(TUI_RED, TUI_BLACK)); continue; }
            snprintf(t, sizeof(t), "%5d", (int)lroundf(l / 10.f));
            tui_put_str(sf, r, COL(c), y, t, c ? TUI_ATTR(TUI_WHITE, TUI_BLACK) : LIT(TUI_WHITE));
            if (each < 2) continue;
            int n = 1 + (int)(level_part(l) * 4 + .5f);
            n = n < 1 ? 1 : n > 5 ? 5 : n;
            tui_put_str(sf, r, COL(c) + 5 - n, y + 1, &"====="[5 - n], TUI_ATTR(level_hue(l), TUI_BLACK));
        }
        if (each < 2) continue;
        if (how == LOST_NOW) snprintf(t, sizeof(t), "%s", missed ? "comes and goes" : heard > 1 ? "never missed" : "here last time");
        else if (how == LAP_VISIT_NEW) snprintf(t, sizeof(t), "%s", heard ? "back again" : "first time");
        else snprintf(t, sizeof(t), "%+d dB", (int)lroundf(s_strip[i].db10 / 10.f));
        tui_put_str(sf, r, r.x + 2, y + 1, t, LIT(hue));
    }
#undef COL
}
/* DIFF with nothing in it says why. */
static void no_diff(tui_surface *sf, tui_rect r)
{
    char t[64], at[24];
    if (!s_here.visit) snprintf(t, sizeof(t), "Nothing heard here yet");
    else if (!s_visit[0].placed) snprintf(t, sizeof(t), "No GPS fix for a visit comparison");
    else if (!s_here.before) snprintf(t, sizeof(t), "The first visit here");
    else { when_text(s_here.last_at, at, sizeof(at)); snprintf(t, sizeof(t), "As it was on %s", at); }
    tui_put_str(sf, r, r.x + 1, r.y, t, LIT(TUI_WHITE));
}
static int list_hit(int col, int row);
static void rows(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    if (s_n && r.h >= 15) ls_open_key(sf, &r, "OPEN", TUI_CYAN);      /* a short list keeps its rows: a tap on one opens it */
    s_list = r;
    s_cols = (r.w - 8) / CHIP_W < 1 ? 1 : (r.w - 8) / CHIP_W;
    if (s_cols > 4) s_cols = 4;
    s_visible = r.h / 3 > 0 ? r.h / 3 : 1;
    if (!s_n && s_show == SHOW_DIFF && !s_here.lost) {
        no_diff(sf, r);
        if (r.h >= 5) {
            tui_rect below = tui_rect_make(r.x, r.y+1, r.w, r.h-1);
            if (s_count.total) bands_plate(sf, below);
            else if (now->bands) band_lines(sf, below, now);
        }
        return;
    }
    if (!s_n && r.h >= 5 && now->bands && s_show != SHOW_DIFF) {     /* what a search will walk, and how far one got */
        const char *said = s_show == CELL_SHOW_WHY ? "Nothing changed" : s_show == CELL_SHOW_NAMED ? "No names read yet" : now->since ? "No cells heard" : "Bands SEARCH will listen to";
        const int top = r.h >= 8 ? 2 : 1;
        tui_put_str(sf, r, r.x + 1, r.y, said, LIT(TUI_WHITE));
        band_lines(sf, tui_rect_make(r.x + 1, r.y + top, r.w - 2, r.h - top), now);
        return;
    }
    if (!s_n && s_show != SHOW_DIFF) {
        tui_put_str(sf, r, r.x + 1, r.y, s_show == CELL_SHOW_WHY ? "Nothing changed" : s_show == CELL_SHOW_NAMED ? "No names read yet" : "No cells yet", LIT(TUI_WHITE));
        return;
    }
    if (s_sel >= (int)s_n) s_sel = (int)s_n - 1;
    arrange(s_cols);
    const int was = s_first;
    int y, sc, sr, c, rr;
    bool scrolled;
    if (ls_slide_pick(&s_drag, r, 1, &s_first, s_tall, r.h, &y, &scrolled)) {
        y -= s_first;
        s_first += s_first - was;               /* two lines a step: a row */
        if (s_first > s_tall - r.h) s_first = s_tall > r.h ? s_tall - r.h : 0;
        if (s_first < 0) s_first = 0;
        const int i = ls_tui_touch_held(&sc, &sr, &c, &rr) ? list_hit(c, r.y + y) : -1;
        if (i >= 0) pick(i);
        s_free = true;
    } else if (scrolled) s_free = true;
    if (!s_free)
        for (unsigned k = 0, top = 0; k < s_lines; k++) {
            const line_t *l = &s_line[k];
            if (l->kind != L_SECTOR) { top = (unsigned)l->y; continue; }
            for (unsigned c = 0; c < l->n; c++) {
                if (s_ord[l->at + c] != s_sel) continue;
                const int y = l->y + (int)(c / (unsigned)s_chips) * 2;
                if (y + 2 > s_first + r.h) s_first = y + 2 - r.h;
                if (y < s_first) s_first = y;
                if ((int)top < s_first && y + 2 - (int)top <= r.h) s_first = (int)top;     /* its tower with it */
            }
        }
    const int last = s_tall > r.h ? s_tall - r.h : 0;
    if (s_first > last) s_first = last;
    if (s_first < 0) s_first = 0;
    for (unsigned k = 0; k < s_lines; k++) {
        const line_t *l = &s_line[k];
        const int y = r.y + l->y - s_first;
        if (y + l->h <= r.y || y >= r.y + r.h) continue;
        if (l->kind == L_TOWER) tower_line(sf, r, y, l);
        else if (l->kind == L_SECTOR) sector_lines(sf, r, y, l);
        else if (l->kind == L_GONE) gone_line(sf, r, y, l->at);
        else if (l->kind == L_LOST) {
            tui_hline(sf, r, r.x + 1, y + 1, r.w - 3, '=', TUI_ATTR(TUI_RED, TUI_BLACK));
            char t[40];
            snprintf(t, sizeof(t), " NOT HEARD NOW  %u ", s_here.lost);
            tui_put_str(sf, r, r.x + 3, y + 1, t, BLACK_ON(TUI_RED | TUI_BRIGHT));
        }
        else {
            tui_hline(sf, r, r.x + 1, y + 1, r.w - 3, '=', TUI_ATTR(TUI_YELLOW, TUI_BLACK));
            char t[40];
            snprintf(t, sizeof(t), " HEARD EARLIER  %u ", s_n - s_fresh);
            tui_put_str(sf, r, r.x + 3, y + 1, t, BLACK_ON(TUI_YELLOW));
        }
    }
    if (last && r.h > 2) {
        int th = r.h * r.h / s_tall;
        if (th < 2) th = 2;
        const int ty = (r.h - th) * s_first / last;
        for (int i = 0; i < r.h; i++) tui_put_char(sf, r, r.x + r.w - 1, r.y + i, i >= ty && i < ty + th ? '#' : '|', i >= ty && i < ty + th ? LIT(TUI_CYAN) : LS_ATTR_FAINT);
    }
}
/* The cell under a touch, -1 for none. */
static int list_hit(int col, int row)
{
    const int y = s_first + row - s_list.y, cw = (s_list.w - 8) / s_chips;
    for (unsigned k = 0; k < s_lines; k++) {
        const line_t *l = &s_line[k];
        if (y < l->y || y >= l->y + l->h || (l->kind != L_TOWER && l->kind != L_SECTOR)) continue;
        if (l->kind == L_TOWER) return s_ord[l->at];
        int c = (col - s_list.x - 7) / cw, at = (y - l->y) / 2 * s_chips;
        c = c < 0 ? 0 : c >= s_chips ? s_chips - 1 : c;
        at += c;
        return s_ord[l->at + (at < (int)l->n ? at : (int)l->n - 1)];
    }
    return -1;
}
/* Miles and a compass point from here, "" without a fix. */
static void from_here(const cell_entry_t *e, char *out, size_t n)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t g;
    static const char *const P[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    out[0] = 0;
    ls_gps_get(&g);
    if (!cell_gps_valid(g.fix, g.last_fix_us, esp_timer_get_time(), g.lat_deg, g.lon_deg, g.hdop)) return;
    const double north = (e->lat6 / 1e6 - g.lat_deg) * 111320., east = (e->lon6 / 1e6 - g.lon_deg) * 111320. * cos(g.lat_deg * M_PI / 180.);
    const double m = sqrt(north * north + east * east);
    char d[16];
    if (m < 15) { snprintf(out, n, "  here"); return; }
    if (!ls_units_imperial()) snprintf(d, sizeof(d), m < 1000 ? "%.0f m" : "%.1f km", m < 1000 ? m : m / 1000.);
    else snprintf(d, sizeof(d), m < 300 ? "%.0f ft" : "%.1f mi", m < 300 ? m * 3.28084 : m / 1609.344);
    const int p = ((int)lround(atan2(east, north) * 4 / M_PI) + 8) & 7;
    snprintf(out, n, "  %s %s", d, P[p]);
}
static int kv(tui_surface *sf, tui_rect r, int y, const char *label, const char *value, uint8_t attr)
{
    if (y >= r.y + r.h - 1) return y;
    tui_put_str(sf, r, r.x + 2, y, label, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    tui_put_str(sf, tui_rect_make(r.x + 1, r.y, r.w - 2, r.h), r.x + 11, y, value, attr);     /* never over the frame */
    return y + 1;
}
static bool same_site(const cell_entry_t *e, const cell_entry_t *o) { return e->named && o->named && o->eci >> 8 == e->eci >> 8; }
static bool is_near(const cell_entry_t *e, const cell_entry_t *o)
{
    return (o->hz != e->hz || o->pci != e->pci) && (o->hz == e->hz || same_site(e, o));
}
static unsigned nearby_count(const cell_entry_t *e)
{
    unsigned n = 0;
    for (unsigned i = 0; i < s_n; i++) n += is_near(e, &s_row[i]);
    return n;
}
/* The other cells heard on the same channel or from the same mast, as bars. */
static void nearby(tui_surface *sf, tui_rect r, const cell_entry_t *e)
{
    char t[64];
    ls_panel_box(sf, r, "SAME CHANNEL OR SITE", TUI_MAGENTA);
    int y = r.y + 1;
    for (unsigned i = 0; i < s_n && y < r.y + r.h - 1; i++) {
        const cell_entry_t *o = &s_row[i];
        if (!is_near(e, o)) continue;
        cell_entry_name(o, t, sizeof(t));
        t[12] = 0;
        tui_put_str(sf, r, r.x + 2, y, t, LIT(hue_of(o)));
        if (same_site(e, o)) LS_SNPRINTF(t_cell_list_same_site, t, sizeof(t), "PCI %-3u %.1f site", o->pci, o->hz / 1e6);
        else snprintf(t, sizeof(t), "PCI %-3u %.1f", o->pci, o->hz / 1e6);
        tui_put_str(sf, r, r.x + 15, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        const int mw = r.w - 42 > 40 ? 40 : r.w - 42;
        ls_meter_ascii(sf, r, r.x + r.w - 7 - mw, y, mw, level_part(o->level10), level_hue(o->level10));
        if (o->level10 != CELL_LEVEL_NONE) snprintf(t, sizeof(t), "%4d", (int)lroundf(o->level10 / 10.f)); else snprintf(t, sizeof(t), "  --");
        tui_put_str(sf, r, r.x + r.w - 6, y++, t, LIT(TUI_WHITE));
    }
}
/* The level of every capture since the start as braille columns, newest at the
   right, its best as a line across; under it when those captures were. */
static void levels(tui_surface *sf, tui_rect r, const cell_entry_t *e)
{
    const uint8_t plain = TUI_ATTR(TUI_WHITE, TUI_BLACK), yellow = ls_ink(LS_INK_WARN, LIT(TUI_YELLOW));
    char t[48];
    ls_panel_box(sf, r, "LEVEL OF EACH CAPTURE", TUI_GREEN);
    const tui_rect p = tui_rect_make(r.x + 7, r.y + 1, r.w - 9, r.h - 4);
    if (!s_levels || p.h < 3 || p.w < 8) {
        const tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
        ls_fill_dither(sf, in, LS_DITHER_LIGHT, TUI_GREEN);
        ls_dither_label(sf, in, in.h / 2, LS_TEXT(t_cell_list_levels_saved, "Heard before the last restart"), LIT(TUI_WHITE));
        return;
    }
    const unsigned dots = (unsigned)p.w * 2, n = s_levels < dots ? s_levels : dots;
    const cell_sample_t *s = s_level + s_levels - n;
    const unsigned wide = n * 12 < dots ? n * 12 : dots;
    int lo = e->best10 != CELL_LEVEL_NONE ? e->best10 : s[0].level10, hi = lo;
    for (unsigned i = 0; i < n; i++) { if (s[i].level10 < lo) lo = s[i].level10; if (s[i].level10 > hi) hi = s[i].level10; }
    /* Whole tens of dB, one below the weakest so it still has a column. */
    lo = (int)floorf(lo / 100.f) * 100 - 100; hi = (int)ceilf((hi + 10) / 100.f) * 100;
    const int rise = p.h * 4;
#define AT(v) (((v) - lo) * rise / (hi - lo))
    for (int v = lo; v <= hi; v += 100) {
        int row = p.h - 1 - AT(v) / 4;
        if (row < 0) row = 0;
        if (p.h * 100 / (hi - lo) < 2 && (v - lo) / 100 % 2) continue;
        snprintf(t, sizeof(t), "%4d", v / 10);
        tui_put_str(sf, r, r.x + 2, p.y + row, t, plain);
        for (int x = 0; x < p.w; x += 2) tui_put_char(sf, p, p.x + x, p.y + row, '.', LS_ATTR_FAINT);
    }
    const int best = e->best10 != CELL_LEVEL_NONE ? p.h - 1 - (AT(e->best10) > 0 ? AT(e->best10) - 1 : 0) / 4 : -1;
    if (best >= 0) tui_hline(sf, p, p.x, p.y + best, p.w, '-', yellow);
    for (int cx = 0; cx < p.w; cx++)
        for (int row = 0; row < p.h; row++) {
            uint8_t bits = 0;
            for (int half = 0; half < 2; half++) {
                const int from_right = (int)dots - 1 - (cx * 2 + half);
                const unsigned k = (unsigned)from_right * n / wide;
                if (k >= n || (wide > n * 2 && ((unsigned)from_right + 1) * n / wide != k)) continue;
                const int up = AT(s[n - 1 - k].level10) - (p.h - 1 - row) * 4;
                if (up > 0) bits |= ls_braille_column(up > 4 ? 4 : (unsigned)up, half);
            }
            if (bits) ls_braille_put(sf, p, p.x + cx, p.y + row, (int16_t)(0x2800 + bits), level_hue(lo + (hi - lo) * (p.h - 1 - row) / p.h + 50));
        }
    if (best >= 0) {
        snprintf(t, sizeof(t), " BEST %d ", (int)lroundf(e->best10 / 10.f));
        tui_put_str(sf, p, p.x + 1, p.y + best, t, BLACK_ON(TUI_YELLOW | TUI_BRIGHT));
    }
#undef AT
    /* When: every capture that heard it as a tick on a line up to now. */
    const uint32_t up = cell_store_uptime(), first = s[0].uptime_s < up ? s[0].uptime_s : up;
    const uint32_t span = up - first > 60 ? up - first : 60;
    const int y = p.y + p.h;
    tui_put_str(sf, r, r.x + 2, y, "WHEN", TUI_ATTR(TUI_CYAN, TUI_BLACK));
    for (int x = 0; x < p.w; x++) tui_put_char(sf, r, p.x + x, y, '.', LS_ATTR_FAINT);
    for (unsigned i = 0; i < n; i++) {
        const uint32_t ago = s[i].uptime_s < up ? up - s[i].uptime_s : 0;
        const int x = p.w - 1 - (int)((uint64_t)(ago < span ? ago : span) * (unsigned)(p.w - 1) / span);
        tui_put_char(sf, r, p.x + x, y, '|', LIT(TUI_CYAN));
    }
    char a[12];
    span_text(span, a, sizeof(a));
    snprintf(t, sizeof(t), "%s ago", a);
    tui_put_str(sf, r, p.x, y + 1, t, plain);
    LS_SNPRINTF(t_cell_list_captures, t, sizeof(t), "%u capture%s", s_levels, s_levels == 1 ? "" : "s");
    tui_put_str(sf, r, p.x + (p.w - (int)strlen(t)) / 2, y + 1, t, LIT(TUI_WHITE));
    tui_put_str(sf, r, p.x + p.w - 3, y + 1, "now", plain);
}
/* How it was heard here, visit by visit, this one first. */
static void past(tui_surface *sf, tui_rect r)
{
    char t[32];
    ls_panel_box(sf, r, "VISITS HERE", TUI_CYAN);
    for (int i = 0; i < s_pasts && i < r.h - 2; i++) {
        const int y = r.y + 1 + i, mw = r.w - 24 > 40 ? 40 : r.w - 24;
        if (i) when_text(s_past[i].at, t, sizeof(t)); else snprintf(t, sizeof(t), "now");
        tui_put_str(sf, r, r.x + 2, y, t, TUI_ATTR(i ? TUI_CYAN : TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        if (s_past[i].state != 2) { tui_put_str(sf, r, r.x + 16, y, s_past[i].state ? "not heard" : "not known", LS_ATTR_FAINT); continue; }
        ls_meter_ascii(sf, r, r.x + 16, y, mw, level_part(s_past[i].level10), level_hue(s_past[i].level10));
        snprintf(t, sizeof(t), "%4d", (int)lroundf(s_past[i].level10 / 10.f));
        tui_put_str(sf, r, r.x + 17 + mw, y, t, LIT(TUI_WHITE));
    }
}
/* What each receiver reads of a cell, the one in use marked, and where the
   names in this list came from. */
static void reads(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    enum { NO, PART, YES };
    static const struct { const char *what; uint8_t got[3]; const char *say[3]; } ROW[] = {
        { "ON THE AIR",   { YES, YES, YES }, { "yes", "yes", "yes" } },
        { "SECTOR",       { YES, YES, YES }, { "yes", "yes", "yes" } },
        { "LEVEL",        { YES, PART, PART }, { "dBm", "about", "about" } },
        { "WIDTH",        { PART, YES, YES }, { "if strong", "yes", "yes" } },
        { "ANTENNAS",     { PART, YES, YES }, { "if strong", "yes", "yes" } },
        { "CARRIER",      { NO, PART, YES }, { "no", "if strong", "at 8 MS/s" } },
        { "AREA, CELL",   { NO, PART, YES }, { "no", "if strong", "at 8 MS/s" } },
        { "AT ONCE",      { PART, PART, YES }, { "0.5 MHz", "1.9 MHz", "8 MHz up" } },
    };
    static const char *const BY[] = { "LR2021", "RTL-SDR", "HACKRF" };
    static const uint8_t BIT[] = { CELL_BY_LR, CELL_BY_RTL, CELL_BY_HACKRF };
    const uint8_t on = source_of(now->radio);
    const int rows = (int)(sizeof(ROW) / sizeof(ROW[0])), lw = r.w < 60 ? 13 : 16, cw = r.w < 60 ? 10 : (r.w - lw - 2) / 3 > 14 ? 14 : (r.w - lw - 2) / 3, gap = r.h >= rows * 2 + 9 ? 2 : 1;
    const int notes = r.h >= rows + 8 ? 4 : r.h >= rows + 5 ? 2 : 1;       /* rows under the table, the frame's own among them */
    char t[96], at[24];
    ls_panel_box(sf, r, "WHAT EACH RADIO READS", TUI_CYAN);
    int y = r.y + (r.h >= rows + 8 ? 2 : 1);
    for (int c = 0; c < 3; c++) {
        const int x = r.x + lw + c * cw;
        snprintf(t, sizeof(t), " %s ", BY[c]);
        tui_put_str(sf, r, x, y, t, on == BIT[c] ? BLACK_ON(TUI_CYAN | TUI_BRIGHT) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    y += gap;
    for (int i = 0; i < rows && y < r.y + r.h - notes; i++, y += gap) {
        tui_put_str(sf, r, r.x + 2, y, ROW[i].what, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        for (int c = 0; c < 3; c++) {
            const uint8_t hue = ROW[i].got[c] == YES ? TUI_GREEN : ROW[i].got[c] == PART ? TUI_YELLOW : TUI_RED;
            const char *say = ROW[i].say[c];
            const int x = r.x + lw + 1 + c * cw;
            if (say[0] == 'a' && say[1] == 't' && x + 14 < r.x + r.w) say = "yes, at 8 MS/s";
            tui_put_str(sf, r, x, y, say, on == BIT[c] ? LIT(hue) : TUI_ATTR(hue, TUI_BLACK));
        }
    }
    unsigned own = 0, guess = 0, none = 0;
    uint32_t newest = 0;
    unsigned n;
    const cell_entry_t *book = everything(&n);
    for (unsigned i = 0; i < n; i++) {
        const cell_who_t w = who_of(&book[i]);
        if (book[i].named || w.how >= CELL_WHO_EARLIER) { own++; if (w.from && w.from->last > newest) newest = w.from->last; }
        else if (w.how) guess++; else none++;
    }
    if (notes < 2) return;
    y = notes == 2 ? r.y + r.h - 2 : gap > 1 ? y + 1 : r.y + r.h - 4;
    when_text(newest, at, sizeof(at));
    snprintf(t, sizeof(t), own ? "%u of %u cells named by their own message%s%s" : "%u of %u cells named by their own message", own, n, newest ? ", " : "", newest ? at : "");
    if ((int)strlen(t) > r.w - 4) snprintf(t, sizeof(t), "%u of %u named by their own message", own, n);
    tui_put_str(sf, r, r.x + 2, y++, t, own ? LIT(TUI_GREEN) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (notes < 3) return;
    snprintf(t, sizeof(t), "%u guessed from frequency or nearby cells", guess);
    tui_put_str(sf, r, r.x + 2, y++, t, guess ? LIT(TUI_YELLOW) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    snprintf(t, sizeof(t), "%u without a name", none);
    tui_put_str(sf, r, r.x + 2, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
}
static void page(tui_surface *sf, tui_rect r, bool graph, bool only);
/* A square glass: the page in three sheets, turned by a swipe or its tabs. */
static void sheet(tui_surface *sf, tui_rect a)
{
    const ls_btn_t b[SHEET_N] = {
        { "NUMBERS", NULL, '1', s_sheet == SHEET_NUMBERS, false, s_open.why != 0 },
        { "VISITS", NULL, '2', s_sheet == SHEET_VISITS, false, false },
        { "LEVELS", NULL, '3', s_sheet == SHEET_LEVELS, false, false },
    };
    const int tabs = 4;
    ls_btn_bar_rows_slot(sf, tui_rect_make(a.x, a.y, a.w, tabs), b, SHEET_N, -1, LS_BTN_SLOT_QUICK, 1);
    s_sheets = true;
    const tui_rect r = tui_rect_make(a.x, a.y + tabs, a.w, a.h - tabs);
    if (s_sheet == SHEET_NUMBERS) { page(sf, r, false, true); return; }
    if (s_sheet == SHEET_LEVELS) { levels(sf, r, &s_open); return; }
    const int near = (int)nearby_count(&s_open);
    int nh = near ? near + 2 : 0;
    if (nh > r.h / 2) nh = r.h / 2;
    int ph = s_pasts + 2;
    if (ph > r.h - nh) ph = r.h - nh;
    if (s_pasts) past(sf, tui_rect_make(r.x, r.y, r.w, ph));
    else { ph = 1; tui_put_str(sf, r, r.x + 1, r.y, "Not heard at this place yet", LIT(TUI_WHITE)); }
    if (nh) nearby(sf, tui_rect_make(r.x, r.y + r.h - nh, r.w, nh), &s_open);
}
/* One cell: what it says of itself, how it is heard, and what changed. only: a
   square glass, where the visits and the levels have sheets of their own. */
static void page(tui_surface *sf, tui_rect r, bool graph, bool only)
{
    const cell_entry_t *e = &s_open;
    const uint8_t white = LIT(TUI_WHITE), plain = TUI_ATTR(TUI_WHITE, TUI_BLACK), yellow = ls_ink(LS_INK_WARN, LIT(TUI_YELLOW));
    char t[100], name[32], where[40];
    unsigned whys = 0;
    for (unsigned k = 0; k < CELL_WHYS; k++) whys += e->why >> k & 1;
    const bool small = only && r.h < (whys ? (int)whys + 4 : 0) + (e->named ? 18 : 16);      /* what is on the frame or in the list already goes */
    const int wh = whys ? (int)whys + (small ? 2 : 4) : 0;
    cell_mast_t m;
    double lat, lon;
    const bool here = where_am_i(&lat, &lon);
    cell_mast(e, s_bear, s_bears, here, lat, lon, &m);
    const int bh = (small ? 9 : e->named ? 16 : 14) + (m.lines > 0) + (m.crossed && here);
    const tui_rect box = tui_rect_make(r.x, r.y, r.w, r.h - wh > bh ? bh : r.h - wh);
    cell_entry_name(e, name, sizeof(name));
    ls_panel_box(sf, box, name, hue_of(e));
    int y = box.y + 1;
    const int mw = box.w - 24 > 30 ? 30 : box.w - 24;
    if (e->level10 != CELL_LEVEL_NONE) {
        tui_put_str(sf, box, box.x + 2, y, "LEVEL", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        ls_meter_ascii(sf, box, box.x + 11, y, mw, level_part(e->level10), level_hue(e->level10));
        snprintf(t, sizeof(t), "%d dBm", (int)lroundf(e->level10 / 10.f));
        tui_put_str(sf, box, box.x + 12 + mw, y++, t, white);
        if (!small) tui_put_str(sf, box, box.x + 2, y, "BEST", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        if (!small) {
            ls_meter_ascii(sf, box, box.x + 11, y, mw, level_part(e->best10), level_hue(e->best10));
        snprintf(t, sizeof(t), "%d dBm", (int)lroundf(e->best10 / 10.f));
        tui_put_str(sf, box, box.x + 12 + mw, y++, t, plain);
        }
        if (!small) y = kv(sf, box, y, "", LS_TEXT(t_cell_list_not_calibrated, "not calibrated"), LS_ATTR_FAINT);
    }
    cell_band_label(e->hz, cell_band_row(e->band, e->hz), where, sizeof(where));
    snprintf(t, sizeof(t), "%.3f MHz  %s", e->hz / 1e6, where);
    if (e->sources & CELL_BY_NR) snprintf(t, sizeof(t), "%.3f MHz  NR %u kHz", e->hz / 1e6, e->nr_scs);
    y = kv(sf, box, y, "CHANNEL", t, white);
    if (e->sources & CELL_BY_NR) {
        y = kv(sf, box, y, "NETWORK", "Unnamed / NR broadcast", yellow);
        snprintf(t,sizeof(t),"%06lX  SFN %u  beam %u",(unsigned long)e->nr_mib,e->nr_sfn,e->nr_beam);
        y = kv(sf, box, y, "MIB", t, white);
    } else if (e->named) {
        t[0] = 0;
        for (int i = 0; i < e->plmns; i++) { char one[12]; cell_plmn_text(&e->plmn[i], one, sizeof(one)); snprintf(t + strlen(t), sizeof(t) - strlen(t), "%s%s", i ? " " : "", one); }
        if (!small || e->barred) y = kv(sf, box, y, "NETWORK", t, white);
        snprintf(t, sizeof(t), "%u%s", e->tac, e->barred ? "  closed to phones" : "");
        y = kv(sf, box, y, "AREA", t, white);
        LS_SNPRINTF(t_cell_list_eci, t, sizeof(t), "%lu  site %lu sector %lu", (unsigned long)e->eci, (unsigned long)e->eci >> 8, (unsigned long)e->eci & 255);
        y = kv(sf, box, y, "CELL", t, white);
    } else {
        const cell_who_t who = who_of(e);
        char at[24] = "";
        if (who.from) when_text(who.from->last, at, sizeof(at));
        if (who.how == CELL_WHO_EARLIER) snprintf(t, sizeof(t), "%s site %lu, read %s", who.name, (unsigned long)who.from->eci >> 8, at);
        else if (who.how == CELL_WHO_BESIDE) snprintf(t, sizeof(t), "%s? it has this channel near here", who.name);
        else if (who.how == CELL_WHO_CHANNEL) snprintf(t, sizeof(t), "%s likely by frequency", who.name);
        if (who.how) y = kv(sf, box, y, "NETWORK", t, LIT(carrier_hue(who.name)));
        else y = kv(sf, box, y, "NETWORK", e->sources & (CELL_BY_C6 | CELL_BY_RTL) ? "SIB1 not read" : e->sources & CELL_BY_HACKRF ? LS_TEXT(t_cell_list_not_read, "not read yet: too weak so far") : LS_TEXT(t_cell_list_needs_high, "needs HIGH RATE with a HackRF"), yellow);
    }
    snprintf(t, sizeof(t), "PCI %u%s%s%s", e->pci, e->n_rb ? "  " : "", width_text(e->n_rb), e->tdd ? "  TDD" : "");
    if (e->ports) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %u antenna%s", e->ports, e->ports == 1 ? "" : "s");
    y = kv(sf, box, y, "SECTOR", t, plain);
    char a[24], b[24];
    age_text(e, a, sizeof(a));
    b[0] = 0;
    static const char *const BY[] = { "RTL-SDR", "HackRF", "LR2021", "C6" };
    for (unsigned i = 0; i < 4; i++)
        if (e->sources & (1u << i)) snprintf(b + strlen(b), sizeof(b) - strlen(b), "%s%s", b[0] ? ", " : "", BY[i]);
    LS_SNPRINTF(t_cell_list_heard, t, sizeof(t), "%ux, last %s, by %s", e->looks, a, b);
    y = kv(sf, box, y, "HEARD", t, plain);
    when_text(e->first, a, sizeof(a)); when_text(e->last, b, sizeof(b));
    snprintf(t, sizeof(t), "%s", a); y = kv(sf, box, y, "FIRST", t, plain);
    if (!small) { snprintf(t, sizeof(t), "%s", b); y = kv(sf, box, y, "LAST", t, plain); }
    if (small) { }
    else if (e->fix) {
        from_here(e, a, sizeof(a));
        snprintf(t, sizeof(t), "%.5f, %.5f%s", e->lat6 / 1e6, e->lon6 / 1e6, a);
        y = kv(sf, box, y, "BEST AT", t, LIT(TUI_GREEN));
    } else y = kv(sf, box, y, "BEST AT", "no GPS fix when heard", LS_ATTR_FAINT);
    if (m.lines) {
        when_text(m.best.at, a, sizeof(a));
        cell_mast_t one = m;
        one.crossed = false;
        mast_text(&one, here, lat, lon, b, sizeof(b), true);
        snprintf(t, sizeof(t), "%s, SPIN %s", b, a);
        y = kv(sf, box, y, "BEARING", t, LIT(TUI_YELLOW));
        if (m.crossed && here) {
            mast_text(&m, here, lat, lon, t, sizeof(t), true);
            y = kv(sf, box, y, "TOWER", t, LIT(TUI_YELLOW));
        }
    }
    /* The level graph takes what the neighbours leave. */
    int left = only ? 0 : r.h - box.h - wh, top = box.y + box.h + wh;
    const int near = (int)nearby_count(e), ph = s_pasts > 1 && left >= s_pasts + 2 ? s_pasts + 2 : 0;
    if (ph) past(sf, tui_rect_make(r.x, top, r.w, ph));
    left -= ph; top += ph;
    int nh = near ? near + 2 : 0;
    if (nh > left / (graph ? 2 : 1)) nh = left / (graph ? 2 : 1);
    if (nh < 3) nh = 0;
    if (graph && left - nh >= 7) levels(sf, tui_rect_make(r.x, top, r.w, left - nh), e);
    if (nh) nearby(sf, tui_rect_make(r.x, r.y + r.h - nh, r.w, nh), e);
    if (whys) {
        const tui_rect w = tui_rect_make(r.x, box.y + box.h, r.w, wh);
        ls_panel_box(sf, w, "WORTH A LOOK", TUI_YELLOW);
        int wy = w.y + 1;
        for (unsigned k = 0; k < CELL_WHYS; k++) {
            if (!(e->why >> k & 1)) continue;
            cell_why_text(e, 1u << k, t, sizeof(t));
            tui_put_char(sf, w, w.x + 2, wy, '*', yellow);
            tui_put_str(sf, w, w.x + 4, wy++, t, white);
        }
        if (small) return;
        tui_put_str(sf, w, w.x + 2, wy++, LS_TEXT(t_cell_list_calm_1, "These are measurements. Networks change"), plain);
        tui_put_str(sf, w, w.x + 2, wy, LS_TEXT(t_cell_list_calm_2, "them in normal work too."), plain);
    }
}
#if LS_TUI_HAS_COMPACT
/* A desk window: every cell a row, where the carriers sit under the table and
   the picked cell's page beside both. One pick is shared by all three, so
   there is no page to open and none to come back from. */
enum { DC_NAME, DC_BAND, DC_MHZ, DC_PCI, DC_LEVEL, DC_DBM, DC_WIDTH, DC_AREA, DC_CELL, DC_LOOKS, DC_LAST, DC_N };
static const ls_dui_col_t DCOL[DC_N] = {
    { "NAME", 14, 10, LS_DUI_FLEX, 0 }, { "BAND", 4, 0, 0, 5 }, { "MHz", 7, 0, LS_DUI_RIGHT, 0 },
    { "PCI", 3, 0, LS_DUI_RIGHT, 4 }, { "LEVEL", 12, 0, 0, 6 }, { "dBm", 4, 0, LS_DUI_RIGHT, 0 },
    { "WIDTH", 7, 0, LS_DUI_RIGHT, 7 }, { "AREA", 5, 0, LS_DUI_RIGHT, 8 }, { "CELL", 9, 0, LS_DUI_RIGHT, 9 },
    { "TIMES", 5, 0, LS_DUI_RIGHT, 10 }, { "HEARD", 7, 0, LS_DUI_RIGHT, 3 },
};
static bool s_desk;
static EXT_RAM_BSS_ATTR ls_dui_table_t s_t;
static EXT_RAM_BSS_ATTR struct { int16_t x, i; } s_air[64];    /* the bars last drawn, for a click */
static int s_airs;
static tui_rect s_air_r;

/* The picked cell is the open one: its page and its levels. */
static void desk_pick(int i)
{
    if (s_n) {
        pick(i);
        const cell_entry_t *e = &s_row[s_sel];
        if (s_open.hz && s_open.id == e->id) { s_open = *e; return; }
        s_open = *e;
        s_levels = cell_store_levels(e->id, s_level, LEVELS);
    } else s_open.hz = 0;
}
static void desk_table(tui_surface *sf, tui_rect r)
{
    static const int8_t SORT[] = { DC_LAST, DC_DBM, DC_MHZ };
    const uint8_t plain = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const tui_rect in = ls_dui_well(sf, r, NULL);
    ls_dui_table_layout(&s_t, in, DCOL, DC_N, ~0u);
    ls_dui_table_head(sf, &s_t, DCOL, DC_N, s_order >= 0 && s_order < 3 ? SORT[s_order] : -1, s_order != CELL_ORDER_CHANNEL, TUI_MAGENTA);
    if (!s_n) {
        ls_dui_empty(sf, s_t.body, s_show == CELL_SHOW_WHY ? "Nothing changed." : s_show == CELL_SHOW_NAMED ? "No names read yet." : "No cells heard yet.", NULL);
        return;
    }
    if (s_free) ls_dui_table_clamp(&s_t, (int)s_n); else ls_dui_table_follow(&s_t, s_sel, (int)s_n);
    for (int k = 0; k < s_t.rows && s_t.first + k < (int)s_n; k++) {
        const cell_entry_t *e = &s_row[s_t.first + k];
        const bool on = s_t.first + k == s_sel;
        char v[32];
        ls_dui_table_row(sf, &s_t, k, on, true);
        cell_entry_name(e, v + 1, sizeof(v) - 1);
        v[0] = e->why ? '!' : ' ';
        ls_dui_table_cell(sf, &s_t, DCOL, DC_NAME, k, v, e->why ? ls_ink(LS_INK_WARN, LIT(TUI_YELLOW)) : ls_ink_hue(TUI_ATTR(hue_of(e), TUI_BLACK)));
        band_text(e->hz, v, sizeof(v));
        ls_dui_table_cell(sf, &s_t, DCOL, DC_BAND, k, v, plain);
        snprintf(v, sizeof(v), "%.1f", e->hz / 1e6);
        ls_dui_table_cell(sf, &s_t, DCOL, DC_MHZ, k, v, ls_ink_hue(LIT(TUI_CYAN)));
        snprintf(v, sizeof(v), "%u", e->pci);
        ls_dui_table_cell(sf, &s_t, DCOL, DC_PCI, k, v, plain);
        if (e->level10 != CELL_LEVEL_NONE) {
            int n = (int)(level_part(e->level10) * 10 + .5f);
            n = n < 0 ? 0 : n > 10 ? 10 : n;
            snprintf(v, sizeof(v), "[%.*s%.*s]", n, "==========", 10 - n, "----------");
            ls_dui_table_cell(sf, &s_t, DCOL, DC_LEVEL, k, v, ls_ink_hue(TUI_ATTR(level_hue(e->level10), TUI_BLACK)));
            snprintf(v, sizeof(v), "%d", (int)lroundf(e->level10 / 10.f));
            ls_dui_table_cell(sf, &s_t, DCOL, DC_DBM, k, v, plain);
        }
        ls_dui_table_cell(sf, &s_t, DCOL, DC_WIDTH, k, e->n_rb ? width_text(e->n_rb) : "-", plain);
        if (e->named) {
            snprintf(v, sizeof(v), "%u", e->tac);
            ls_dui_table_cell(sf, &s_t, DCOL, DC_AREA, k, v, plain);
            snprintf(v, sizeof(v), "%lu", (unsigned long)e->eci);
            ls_dui_table_cell(sf, &s_t, DCOL, DC_CELL, k, v, plain);
        }
        snprintf(v, sizeof(v), "%u", e->looks);
        ls_dui_table_cell(sf, &s_t, DCOL, DC_LOOKS, k, v, plain);
        age_text(e, v, sizeof(v));
        ls_dui_table_cell(sf, &s_t, DCOL, DC_LAST, k, v, LS_ATTR_DIM);
    }
    ls_dui_table_strip(sf, &s_t, (int)s_n, TUI_MAGENTA);
}
/* The bands that gave a cell, side by side, each to its own scale: a bar for
   every cell where its carrier is, as high as its level, the carrier's width
   drawn on the line. The search's place walks it while it runs. */
static void desk_air(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    unsigned b[HELD_MAX], nb = 0;
    s_airs = 0;
    s_air_r = r;
    const tui_rect in = ls_dui_glass(sf, r);
    ls_dui_art_begin(sf, in, true);
    for (unsigned i = 0; i < s_n; i++) {
        unsigned row, k = 0;
        if (!cell_bands_at(s_row[i].hz, -1, &row, 1)) continue;
        while (k < nb && b[k] != row) k++;
        if (k < nb || nb == sizeof(b) / sizeof(b[0])) continue;
        for (k = nb++; k && cell_bands[b[k - 1]].low > cell_bands[row].low; k--) b[k] = b[k - 1];
        b[k] = row;
    }
    if (!nb) tui_put_str(sf, in, in.x + 2, in.y + in.h / 2, "no carriers placed yet", LS_ATTR_FAINT);
    const int base = in.y + in.h - 3, high = base - in.y - 1;
    for (unsigned k = 0; k < nb && high > 1; k++) {
        const int x0 = in.x + (int)k * in.w / (int)nb, w = in.x + (int)(k + 1) * in.w / (int)nb - x0 - 1;
        const double lo = cell_bands[b[k]].low, span = cell_bands[b[k]].high - lo;
        char t[24];
#define AT(hz) (x0 + 1 + (int)(((hz) - lo) / span * (w - 3)))
        for (int x = 0; x < w; x++) tui_put_char(sf, in, x0 + x, base, '-', LS_ATTR_FAINT);
        snprintf(t, sizeof(t), "B%u", cell_bands[b[k]].band);
        tui_put_str(sf, in, x0 + 1, base + 1, t, LIT(TUI_WHITE));
        snprintf(t, sizeof(t), "%.0f", lo / 1e6);
        tui_put_str(sf, in, x0 + 1, base + 2, t, LS_ATTR_DIM);
        if (w >= 12) { snprintf(t, sizeof(t), "%.0f", (lo + span) / 1e6); tui_put_str(sf, in, x0 + w - 1 - (int)strlen(t), base + 2, t, LS_ATTR_DIM); }
        for (unsigned i = 0; i < s_n; i++) {
            const cell_entry_t *e = &s_row[i];
            unsigned row;
            if (!cell_bands_at(e->hz, -1, &row, 1) || row != b[k]) continue;
            if (e->n_rb) for (int x = AT(e->hz - e->n_rb * 90e3); x <= AT(e->hz + e->n_rb * 90e3); x++)
                if (x > x0 && x < x0 + w) tui_put_char(sf, in, x, base, '=', TUI_ATTR(hue_of(e), TUI_BLACK));
        }
        for (int pass = 0; pass < 2; pass++)                /* the picked one last, over its neighbours */
            for (unsigned i = 0; i < s_n; i++) {
                const cell_entry_t *e = &s_row[i];
                const bool on = (int)i == s_sel;
                unsigned row, same = 0;
                if (on != (pass == 1) || e->level10 == CELL_LEVEL_NONE || !cell_bands_at(e->hz, -1, &row, 1) || row != b[k]) continue;
                for (unsigned j = 0; j < i; j++) same += s_row[j].hz == e->hz;
                /* several cells share a carrier: beside each other, left and right in turn */
                const int x = AT(e->hz) + (same & 1 ? 1 : -1) * (int)((same + 1) / 2) * 2;
                int h = 1 + (int)(level_part(e->level10) * (high - 1));
                h = h < 1 ? 1 : h > high ? high : h;
                if (x <= x0 || x >= x0 + w) continue;
                const uint8_t at = on ? LIT(TUI_YELLOW) : LIT(hue_of(e));
                for (int y = 1; y < h; y++) tui_put_char(sf, in, x, base - y, on ? '#' : '|', at);
                tui_put_char(sf, in, x, base - h, on ? '@' : '.', at);
                if (on) {
                    cell_entry_name(e, t, sizeof(t));
                    int tx = x - (int)strlen(t) / 2;
                    if (tx < in.x) tx = in.x;
                    if (tx > in.x + in.w - (int)strlen(t)) tx = in.x + in.w - (int)strlen(t);
                    tui_put_str(sf, in, tx, base - h - 1 < in.y ? in.y : base - h - 1, t, at);
                }
                if (s_airs < (int)(sizeof(s_air) / sizeof(s_air[0]))) { s_air[s_airs].x = (int16_t)x; s_air[s_airs++].i = (int16_t)i; }
            }
        if (now->hz >= lo && now->hz <= lo + span) tui_put_char(sf, in, AT(now->hz), base + 1, '^', LIT(TUI_GREEN));
#undef AT
    }
    ls_dui_art_end();
}
/* What the receiver is on and how far the search is; idle, the picked cell. */
static void desk_head(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    const bool live = now->hz != 0;
    const uint32_t hz = live ? now->hz : s_open.hz;
    char t[96], where[40] = "";
    if (hz) snprintf(t, sizeof(t), "%.3f", hz / 1e6); else snprintf(t, sizeof(t), "---.---");
    ls_dui_vfd(sf, tui_rect_make(r.x, r.y, 30, 5), t, live ? LS_DUI_VFD_GREEN : LS_DUI_VFD_AMBER);
    if (hz) cell_band_label(hz, live ? -1 : cell_band_row(s_open.band, hz), where, sizeof(where));
    const tui_rect in = tui_rect_make(r.x + 32, r.y, r.w - 32, r.h);
    int y = r.y;
    snprintf(t, sizeof(t), "%s  %s", live ? "RECEIVING" : hz ? "PICKED" : "IDLE", where);
    tui_put_str(sf, in, in.x, y++, t, live ? ls_ink(LS_INK_GOOD, LIT(TUI_GREEN)) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (now->busy && now->here && !now->reading_name) snprintf(t, sizeof(t), "%s / %u here", now->phase, now->here);
    else snprintf(t, sizeof(t), "%s", now->phase);
    tui_put_str(sf, in, in.x, y++, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (now->stops) {
        snprintf(t, sizeof(t), "%u of %u", now->at, now->stops);
        const int mw = in.w - 12 > 44 ? 44 : in.w - 12;
        ls_dui_progress(sf, in, in.x, y, mw, (int)(1000u * now->at / now->stops), NULL);
        if (!now->reading_name) tui_put_str(sf, in, in.x + mw + 1, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    y++;
    if (now->note && now->note[0]) tui_put_str(sf, in, in.x, y, now->note, now->bad ? ls_ink(LS_INK_BAD, LIT(TUI_RED)) : ls_ink(LS_INK_WARN, LIT(TUI_YELLOW)));
}
void cell_list_desk(tui_surface *sf, tui_rect a, const cell_now_t *now)
{
    s_desk = true;
    s_since = now->since;
    load();
    compare(now);
    desk_pick(s_sel);
    const bool side = a.w >= 100;
    const int lw = side ? a.w * 58 / 100 : a.w;
    const tui_rect l = tui_rect_make(a.x + 1, a.y, lw - 2, a.h);
    desk_head(sf, tui_rect_make(l.x, l.y, l.w, 5), now);
    const int air = l.h >= 30 ? 11 : l.h >= 24 ? 8 : 0;
    desk_table(sf, tui_rect_make(l.x, l.y + 5, l.w, l.h - 5 - air));
    if (air) desk_air(sf, tui_rect_make(l.x, l.y + l.h - air, l.w, air), now); else s_airs = 0;
    if (!side) return;
    const tui_rect p = tui_rect_make(a.x + lw, a.y, a.w - lw - 1, a.h);
    if (s_reads) reads(sf, p, now);
    else if (s_open.hz) page(sf, p, true, false);
    else bands_plate(sf, p);
}
bool cell_list_desk_key(ls_tk_t k, char ch)
{
    const int step = k == LS_TK_UP ? -1 : k == LS_TK_DOWN ? 1 : k == LS_TK_PGUP ? -s_t.rows : k == LS_TK_PGDN ? s_t.rows :
                     k == LS_TK_HOME ? -(int)s_n : k == LS_TK_END ? (int)s_n : 0;
    if (step) { s_free = false; desk_pick(s_sel + step); return true; }
    if (k == LS_TK_CHAR && ch >= '1' && ch <= '4') { s_show = ch - '1'; s_loaded_us = 0; s_free = false; return true; }
    return false;
}
bool cell_list_desk_touch(int col, int row)
{
    int what = 0;
    switch (ls_dui_table_hit(&s_t, DC_N, col, row, &what)) {
    case LS_DUI_T_HEAD:
        if (what == DC_LAST) cell_list_set_order(CELL_ORDER_NEWEST);
        else if (what == DC_LEVEL || what == DC_DBM) cell_list_set_order(CELL_ORDER_LEVEL);
        else if (what == DC_BAND || what == DC_MHZ) cell_list_set_order(CELL_ORDER_CHANNEL);
        return true;
    case LS_DUI_T_STRIP: s_free = true; s_t.first += what * (s_t.rows > 1 ? s_t.rows - 1 : 1); ls_dui_table_clamp(&s_t, (int)s_n); return true;
    case LS_DUI_T_ROW: if (what < (int)s_n) { s_free = false; desk_pick(what); } return true;
    }
    if (s_airs && tui_rect_contains(s_air_r, col, row)) {
        int best = -1, off = 4;
        for (int i = 0; i < s_airs; i++) { const int d = abs(s_air[i].x - col); if (d < off || (d == off && s_air[i].i == s_sel)) { off = d; best = s_air[i].i; } }
        if (best >= 0) { s_free = false; desk_pick(best); }
        return true;
    }
    return false;
}
int cell_list_showing(void) { return s_show; }
#endif
void cell_list_draw(tui_surface *sf, tui_rect a, const cell_now_t *now)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) { s_desk = false; s_open.hz = 0; }      /* back from a desk window: the list, not its page */
#endif
    s_since = now->since;
    load();
    compare(now);
    arrange(s_cols);
    s_masts = 0;
    s_sheets = false;
    s_radio_at = tui_rect_make(0, 0, 0, 0);
    if (a.h < 30 && a.w < 90 && (s_reads || s_open.hz)) {       /* a square glass has room for the one */
        if (s_open.hz) sheet(sf, a); else reads(sf, a, now);
        return;
    }
    const bool wide = a.w >= 90;
    const int tab_h = a.h>=20 ? 4 : 3;
    if (wide) {
        if (!s_open.hz) {
            a.h -= tab_h;
            tabs(sf, tui_rect_make(a.x, a.y+a.h, a.w, tab_h));
        }
        const tui_rect l = tui_rect_make(a.x, a.y, a.w / 2 - 1, a.h), r = tui_rect_make(a.x + a.w / 2 + 1, a.y, a.w - a.w / 2 - 1, a.h);
        const bool diff = s_show == SHOW_DIFF && s_strips && s_strip_visits > 1 && !s_open.hz;
        const int y = head(sf, l, now, a.h >= 20, s_open.hz || diff ? 8 : a.h - 6);
        const tui_rect under = tui_rect_make(l.x, y, l.w, l.y + l.h - y);
        if (s_open.hz) {
            if (under.h >= 7) levels(sf, under, &s_open);
            page(sf, r, false, false);
            return;
        }
        if (diff && under.h >= 5) strip_plate(sf, under);
        else if (under.h >= 8) {
            ls_panel_box(sf, under, "FOUND SO FAR", TUI_CYAN);
            air_picture(sf, tui_rect_make(under.x + 1, under.y + 1, under.w - 2, under.h - 2), now);
        } else if (under.h >= 6) {
            /* Keep two signal rows even when a status note takes a line. */
            air_picture(sf, under, now);
        }
        if (s_reads) { reads(sf, r, now); return; }
        const int by = carriers(sf, r);
        rows(sf, tui_rect_make(r.x, r.y + by, r.w, r.h - by), now);
        return;
    }
    /* With no visit to compare, leave space for the band totals and
       give the rest of the tall screen to the measured carriers. */
    const bool overview = !s_n && s_show == SHOW_DIFF && !s_here.lost &&
                          !s_reads && !(s_strip_visits > 1 && s_strips);
    int air = a.h < 20 ? 0 : a.h >= 30 ? 8 : 7;
    if (a.h >= 50 && !s_open.hz) air = overview ? a.h-tab_h-17 : 13;
    const int y = head(sf, a, now, a.h >= 36, air);
    const tui_rect r = tui_rect_make(a.x, y, a.w, a.y + a.h - y);
    if (s_open.hz) { page(sf, r, true, false); return; }
    /* A half-height picker crosses the middle of the square display.
       Keep the entire filter strip with the direct keys below it. */
    const bool below = ls_tui_is_square();
    tabs(sf, tui_rect_make(r.x, below ? r.y + r.h - tab_h : r.y, r.w, tab_h));
    tui_rect l = tui_rect_make(r.x, below ? r.y : r.y + tab_h, r.w, r.h - tab_h);
    if (s_reads) { reads(sf, l, now); return; }
    const int by = carriers(sf, l);
    l.y += by;
    l.h -= by;
    if (s_show == SHOW_DIFF && s_strip_visits > 1 && s_strips) {        /* the visits stand under the list, which keeps half at least */
        arrange((l.w - 8) / CHIP_W < 1 ? 1 : (l.w - 8) / CHIP_W > 4 ? 4 : (l.w - 8) / CHIP_W);
        const int all = (int)s_strips * 3 + 2, room = l.h - s_tall - 1;
        const int ph = room >= all ? all : room > l.h / 2 ? room : l.h / 2 < all ? l.h / 2 : all;
        if (l.h >= 20) {
            const int at = s_tall + 1 < l.h - ph ? s_tall + 1 : l.h - ph;
            strip_plate(sf, tui_rect_make(l.x, l.y + at, l.w, ph));
            l.h = at;
        }
    }
    rows(sf, l, now);
}
void cell_list_line(char *out, size_t n)
{
    load();
    int at = snprintf(out, n, "CELLS %u  NAMED %u  CHECK %u", s_count.total, s_count.named, s_count.why);
    const cell_entry_t *top = NULL, *last = NULL;
    for (unsigned i = 0; i < s_n; i++) {
        const cell_entry_t *e = &s_row[i];
        if (e->heard && e->level10 != CELL_LEVEL_NONE && (!top || e->level10 > top->level10)) top = e;
        if (e->heard && (!last || e->heard > last->heard)) last = e;
    }
    char name[24], ago[16];
    if (top) {
        cell_entry_name(top, name, sizeof(name));
        at += snprintf(out + at, n - (size_t)at, "  STRONGEST %s %d dBm", name, (int)lroundf(top->level10 / 10.f));
    }
    if (last && (size_t)at < n) {
        cell_entry_name(last, name, sizeof(name));
        age_text(last, ago, sizeof(ago));
        snprintf(out + at, n - (size_t)at, "  LAST %s %s", name, ago);
    }
}
bool cell_list_reads(void) { return s_reads; }
void cell_list_reads_set(bool on) { s_reads = on; if (on) s_open.hz = 0; }
bool cell_list_place(double *lat, double *lon, bool *tower)
{
    cell_mast_t m;
    double a, b;
    const bool here = where_am_i(&a, &b);
    *tower = false;
    if (!s_open.hz) return false;
    cell_mast(&s_open, s_bear, s_bears, here, a, b, &m);
    if (m.crossed) { *lat = m.at.lat; *lon = m.at.lon; return *tower = true; }
    *lat = s_open.lat6 / 1e6; *lon = s_open.lon6 / 1e6;
    return s_open.fix;
}
/* The tab left behind goes out at once: no flash of a change on it. */
static void show(int which) { ls_btn_forget(); s_reads = false; s_show = which; s_loaded_us = 0; s_first = 0; s_free = false; }
static void open_picked(void) { if (s_sel >= 0 && s_sel < (int)s_n) { pick(s_sel); s_open = s_row[s_sel]; s_loaded_us = 0; } }
static void open_new(void) { s_sheet = SHEET_NUMBERS; ls_btn_forget(); open_picked(); }
/* Sideways: the next sheet of a cell's page, or the next tab of the list. */
bool cell_list_turn(int by)
{
    if (s_reads) return false;
    if (!s_open.hz) { show((s_show + by + 4) % 4); return true; }
    if (!s_sheets) return false;
    ls_btn_forget();
    s_sheet = (s_sheet + by + SHEET_N) % SHEET_N;
    return true;
}
bool cell_list_key(ls_tk_t k, char ch)
{
    if (s_reads && (k == LS_TK_ESC || k == LS_TK_BACKSPACE || k == LS_TK_ENTER)) { s_reads = false; return true; }
    if (k == LS_TK_CHAR && (ch == 'i' || ch == 'I') && !s_open.hz) { s_reads = !s_reads; return true; }
    if (s_open.hz) {
        if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) { cell_list_back(); return true; }
        if (s_sheets && (k == LS_TK_LEFT || k == LS_TK_RIGHT)) return cell_list_turn(k == LS_TK_RIGHT ? 1 : -1);
        if (s_sheets && k == LS_TK_CHAR && ch >= '1' && ch <= '3') { ls_btn_forget(); s_sheet = ch - '1'; return true; }
        if ((k == LS_TK_UP || k == LS_TK_DOWN) && s_n) { step(k == LS_TK_DOWN ? 1 : -1); open_picked(); return true; }
        return false;
    }
    if (k == LS_TK_UP || k == LS_TK_DOWN) { s_free = false; step(k == LS_TK_DOWN ? 1 : -1); return true; }
    if (k == LS_TK_PGUP || k == LS_TK_PGDN) { s_free = false; step(k == LS_TK_PGDN ? s_visible : -s_visible); return true; }
    if (k == LS_TK_ENTER && s_n) { open_new(); return true; }
    if (k == LS_TK_CHAR && ch >= '1' && ch <= '4') { show(ch - '1'); return true; }
    if (k == LS_TK_CHAR && (ch == 'f' || ch == 'F')) { show((s_show + 1) % 4); return true; }
    return false;
}
bool cell_list_touch(int col, int row)
{
    if (s_open.hz) {                    /* another mast: its page */
        const int s = s_sheets ? ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK) : -1;
        if (s >= 0 && s < SHEET_N) { ls_btn_forget(); s_sheet = s; return true; }
        if (!mast_hit(col, row)) return false;
        open_picked();
        return true;
    }
    if (tui_rect_contains(s_radio_at, col, row)) { s_reads = !s_reads; return true; }
    const int t = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
    if (t >= 0 && t < 4) { show(t); return true; }
    if (ls_open_key_hit(col, row)) { if (s_n) open_new(); return true; }
    if (mast_hit(col, row)) return true;
    if (s_reads) { s_reads = false; return true; }
    if (!tui_rect_contains(s_list, col, row)) return false;
    if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
    const int i = list_hit(col, row);
    if (i >= 0) { pick(i); open_new(); }
    return true;
}
