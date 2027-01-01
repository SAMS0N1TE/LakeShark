#include "ls_pager_view.h"
#include "ls_drag_scroll.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_braille.h"
#include "ls_calls.h"
#include "ls_keyboard.h"
#include "ls_motion.h"
#include "ls_pager_log.h"
#include "ls_text.h"

#ifdef _WIN32
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif

#define HUE(c) ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define INK(c) HUE((c) | TUI_BRIGHT)

static const uint16_t SPAN_MIN[] = {5, 15, 60, 240};
static const char *const SPAN[] = {"5 MIN", "15 MIN", "1 HOUR", "4 HOURS"};
static uint8_t s_span = 1;
static uint32_t s_pick;               /* the address picked                   */
static bool s_picked;
static char s_kind;                   /* 0 all, or 'A' 'N' 'T'                */
static char s_find[24];
static uint16_t s_from;               /* the page the list starts at, 0: newest */
static int s_page;                    /* pages a full glass holds               */
static int s_shown;                   /* pages on the glass last time          */

typedef struct { uint32_t addr; uint16_t n; char type; int64_t last; } lane_t;
#define LANES 40
EXT_RAM_BSS_ATTR static lane_t s_lane[LANES];
static int s_lanes, s_addresses;
typedef struct { tui_rect r; uint32_t addr; } hit_t;
EXT_RAM_BSS_ATTR static hit_t s_hit[48];
static int s_hits;
static ls_slide_pick_t s_slide;
static tui_rect s_keys_at, s_list_at;

static uint8_t kind_hue(char t)
{
    return t == 'A' ? TUI_GREEN : t == 'N' ? TUI_YELLOW : t == 'T' ? TUI_MAGENTA : TUI_RED;
}
static uint8_t addr_hue(uint32_t a) { return ls_calls_tg_hue(a); }

static const char *has(const char *s, const char *w)
{
    const size_t n = strlen(w);
    for (; *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)w[i])) i++;
        if (i == n) return s;
    }
    return NULL;
}
static bool wanted(const fm_page_t *p)
{
    if (s_picked && p->address != s_pick) return false;
    if (s_kind && p->type != s_kind) return false;
    if (!s_find[0]) return true;
    char a[12];
    snprintf(a, sizeof(a), "%lu", (unsigned long)p->address);
    return has(p->text, s_find) || strstr(a, s_find);
}
void ls_pager_find(const char *word) { snprintf(s_find, sizeof(s_find), "%s", word ? word : ""); s_from = 0; }

static int right(tui_surface *sf, tui_rect r, int y, const char *s, uint8_t at)
{
    const int x = r.x + r.w - (int)strlen(s);
    tui_put_str(sf, r, x, y, s, at);
    return x;
}
static void ago_text(char *o, size_t n, int64_t us)
{
    const long s = (long)(us / 1000000);
    if (s < 100) snprintf(o, n, "%lds", s);
    else if (s < 6000) snprintf(o, n, "%ldm", s / 60);
    else snprintf(o, n, "%ldh", s / 3600);
}
static void hit(tui_rect r, uint32_t a)
{
    if (s_hits < (int)(sizeof(s_hit) / sizeof(s_hit[0]))) s_hit[s_hits++] = (hit_t){r, a};
}

static void gather(int64_t now, int64_t span)
{
    s_lanes = s_addresses = 0;
    for (int i = 0; i < ls_pager_count(); i++) {
        const fm_page_t *p = &ls_pager_at(i)->p;
        if (now - p->ts_us > span) break;
        int k = 0;
        while (k < s_lanes && s_lane[k].addr != p->address) k++;
        if (k == s_lanes) {
            if (k == LANES) continue;
            s_lane[s_lanes++] = (lane_t){p->address, 0, p->type, p->ts_us};
        }
        s_lane[k].n++;
    }
    s_addresses = s_lanes;
    for (int i = 1; i < s_lanes; i++) {
        const lane_t l = s_lane[i];
        int k = i;
        for (; k > 0 && s_lane[k - 1].n < l.n; k--) s_lane[k] = s_lane[k - 1];
        s_lane[k] = l;
    }
}

/* Where a page falls on a clock `w` cells wide, two dots a cell. */
static int dot_x(int64_t ts, int64_t now, int64_t span, int w)
{
    return w * 2 - 1 - (int)((now - ts) * (w * 2 - 1) / span);
}

/* All arrivals: a column's height is the pages in that slice of the clock,
   its colour what most recently came in it. */
static int draw_clock(tui_surface *sf, tui_rect r, int64_t now, int64_t span)
{
    if (r.w < 8 || r.w > 128) return 0;
    uint8_t n[256], hue[128];
    memset(n, 0, sizeof(n));
    memset(hue, 0, sizeof(hue));
    int most = 1;
    for (int i = ls_pager_count() - 1; i >= 0; i--) {
        const fm_page_t *p = &ls_pager_at(i)->p;
        if (now - p->ts_us > span) continue;
        const int x = dot_x(p->ts_us, now, span, r.w);
        if (x < 0 || x >= r.w * 2) continue;
        if (n[x] < 255) n[x]++;
        if (n[x] > most) most = n[x];
        hue[x / 2] = kind_hue(p->type);
    }
    ls_ink_keep(r);
    const int H = (r.h - 1) * 4, scale = most < 4 ? 4 : most;
    for (int x = 0; x < r.w; x++) {
        const int a = (n[x * 2] * H + scale - 1) / scale, b = (n[x * 2 + 1] * H + scale - 1) / scale;
        for (int y = 0; y < r.h - 1; y++) {
            const int base = (r.h - 2 - y) * 4;
            uint8_t bits = 0;
            if (a > base) bits |= ls_braille_column(a - base > 4 ? 4 : a - base, 0);
            if (b > base) bits |= ls_braille_column(b - base > 4 ? 4 : b - base, 1);
            if (bits) ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | bits), INK(hue[x]));
        }
        tui_put_char(sf, r, r.x + x, r.y + r.h - 1, '-', LS_ATTR_FAINT);
    }
    const unsigned min = SPAN_MIN[s_span];
    for (int q = 0; q < 4; q++) {
        if (q && r.w < 40 && q != 2) continue;
        char t[16];
        const unsigned s = (4u - (unsigned)q) * min * 15u;
        if (s >= 6000) snprintf(t, sizeof(t), "|%uh", s / 3600u);
        else if (s % 60u) snprintf(t, sizeof(t), "|%um%02u", s / 60u, s % 60u);
        else snprintf(t, sizeof(t), "|%um", s / 60u);
        tui_put_str(sf, r, r.x + r.w * q / 4, r.y + r.h - 1, t, HUE(TUI_CYAN));
    }
    right(sf, r, r.y + r.h - 1, "now", INK(TUI_CYAN));
    return r.h;
}

static void lane_row(tui_surface *sf, tui_rect r, uint32_t addr, int64_t now, int64_t span)
{
    if (r.w < 4 || r.w > 128) return;
    uint8_t n[256], hue[128];
    memset(n, 0, sizeof(n));
    memset(hue, 0, sizeof(hue));
    for (int i = ls_pager_count() - 1; i >= 0; i--) {
        const fm_page_t *p = &ls_pager_at(i)->p;
        if (p->address != addr || now - p->ts_us > span) continue;
        const int x = dot_x(p->ts_us, now, span, r.w);
        if (x < 0 || x >= r.w * 2) continue;
        if (n[x] < 4) n[x]++;
        hue[x / 2] = kind_hue(p->type);
    }
    ls_ink_keep(r);
    for (int x = 0; x < r.w; x++) {
        const uint8_t bits = (uint8_t)((n[x * 2] ? ls_braille_column(n[x * 2] + 1 > 4 ? 4 : n[x * 2] + 1, 0) : 0) |
                                       (n[x * 2 + 1] ? ls_braille_column(n[x * 2 + 1] + 1 > 4 ? 4 : n[x * 2 + 1] + 1, 1) : 0));
        if (bits) ls_braille_put(sf, r, r.x + x, r.y, (int16_t)(0x2800 | bits), INK(hue[x]));
        else ls_braille_put(sf, r, r.x + x, r.y, (int16_t)(0x2800 | ls_braille_dot(0, 0)), LS_ATTR_FAINT);
    }
}

static void head_line(tui_surface *sf, tui_rect r, int64_t now, int64_t span)
{
    char t[48];
    int in = 0, last5 = 0;
    for (int i = 0; i < ls_pager_count(); i++) {
        const int64_t age = now - ls_pager_at(i)->p.ts_us;
        if (age > span && age > 300000000) break;
        if (age <= span) in++;
        if (age <= 300000000) last5++;
    }
    int x = r.x;
    snprintf(t, sizeof(t), "%d", in);
    tui_put_str(sf, r, x, r.y, t, INK(TUI_WHITE));
    x += (int)strlen(t) + 1;
    snprintf(t, sizeof(t), "PAGES TO %d%s", s_addresses, s_addresses == LANES ? "+" : "");
    tui_put_str(sf, r, x, r.y, t, LS_ATTR_DIM);
    x += (int)strlen(t) + 2;
    /* Over the last five minutes, or since the first page when that is less. */
    int64_t up = now - ls_pager_at(ls_pager_count() - 1)->p.ts_us;
    if (up > 300000000) up = 300000000;
    const int rate = up > 10000000 ? (int)((int64_t)last5 * 600000000 / up) : 0;
    snprintf(t, sizeof(t), "%d.%d/MIN", rate / 10, rate % 10);
    tui_put_str(sf, r, x, r.y, t, INK(TUI_CYAN));
    x += (int)strlen(t) + 2;
    char a[12];
    ago_text(a, sizeof(a), now - ls_pager_at(0)->p.ts_us);
    snprintf(t, sizeof(t), "LAST %s", a);
    if (x + (int)strlen(t) <= r.x + r.w) right(sf, r, r.y, t, now - ls_pager_at(0)->p.ts_us < 3000000 ? INK(TUI_GREEN) : LS_ATTR_DIM);
}

static void draw_lanes(tui_surface *sf, tui_rect r, int64_t now, int64_t span)
{
    const int lw = 9, rw = r.w >= 44 ? 9 : 4;
    const int ch = r.h >= 16 ? 5 : r.h >= 9 ? 4 : r.h >= 6 ? 3 : 2;
    head_line(sf, r, now, span);
    const tui_rect clock = tui_rect_make(r.x + lw, r.y + 1, r.w - lw - rw, ch);
    draw_clock(sf, clock, now, span);
    tui_put_str(sf, r, r.x, r.y + ch, "ADDRESS", INK(TUI_CYAN));
    right(sf, r, r.y + ch, rw > 4 ? "N  LAST" : "N", INK(TUI_CYAN));
    const int y0 = r.y + 1 + ch, room = r.y + r.h - y0;
    const int each = s_lanes * 2 <= room ? 2 : 1;
    int top = 0, at = -1;
    const int fit = room / each < s_lanes ? room / each : s_lanes;
    if (fit > 0 && ls_slide_view(&s_slide, tui_rect_make(r.x, y0, r.w, fit * each), each, &top, fit, fit, &at)) {
        if (!s_picked || s_pick != s_lane[at].addr) s_from = 0;
        s_picked = true;
        s_pick = s_lane[at].addr;
    }
    for (int i = 0; i < fit; i++) {
        const lane_t *l = &s_lane[i];
        const int y = y0 + i * each;
        const bool on = s_picked && s_pick == l->addr;
        char t[16], a[8];
        const tui_rect lab = tui_rect_make(r.x, y, lw - 1, 1);
        if (on) tui_hline(sf, lab, lab.x, y, lab.w, ' ', ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT)));
        snprintf(t, sizeof(t), "%lu", (unsigned long)l->addr);
        tui_put_str(sf, lab, r.x, y, t, on ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT)) : INK(addr_hue(l->addr)));
        lane_row(sf, tui_rect_make(clock.x, y, clock.w, 1), l->addr, now, span);
        ago_text(a, sizeof(a), now - l->last);
        if (rw > 4) snprintf(t, sizeof(t), "%3u%5s", l->n, a);
        else snprintf(t, sizeof(t), "%3u", l->n);
        right(sf, r, y, t, now - l->last < 3000000 ? INK(TUI_GREEN) : LS_ATTR_DIM);
        hit(tui_rect_make(r.x, y, r.w, each), l->addr);
    }
}

static void clock_text(char *o, size_t n, const fm_page_t *p, int64_t now)
{
    if (p->ts_epoch) {
        const time_t at = (time_t)p->ts_epoch;
        struct tm m;
        localtime_r(&at, &m);
        strftime(o, n, "%H:%M:%S", &m);
        return;
    }
    char a[8];
    ago_text(a, sizeof(a), now - p->ts_us);
    snprintf(o, n, "%s ago", a);
}
static long day_of(const fm_page_t *p)
{
    if (!p->ts_epoch) return -1;
    const time_t at = (time_t)p->ts_epoch;
    struct tm m;
    localtime_r(&at, &m);
    return m.tm_year * 400L + m.tm_yday;
}

/* The word looked for, lit where it stands. */
static void light(tui_surface *sf, tui_rect r, int x, int y, const char *s)
{
    if (!s_find[0]) return;
    const int n = (int)strlen(s_find);
    for (const char *p = s; (p = has(p, s_find)); p += n) {
        char t[24];
        snprintf(t, sizeof(t), "%.*s", n, p);
        tui_put_str(sf, r, x + (int)(p - s), y, t, ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)));
    }
}

static int start_index(void)
{
    if (!s_from) return 0;
    for (int i = 0; i < ls_pager_count(); i++) if (ls_pager_at(i)->serial == s_from) return i;
    s_from = 0;
    return 0;
}

static void draw_list(tui_surface *sf, tui_rect r, int64_t now)
{
    s_list_at = r;
    s_shown = 0;
    if (r.h < 3) return;
    char t[96];
    int match = 0;
    for (int i = 0; i < ls_pager_count(); i++) match += wanted(&ls_pager_at(i)->p);
    tui_hline(sf, r, r.x, r.y, r.w, '-', LS_ATTR_FAINT);
    if (s_picked) snprintf(t, sizeof(t), " %lu ", (unsigned long)s_pick);
    else snprintf(t, sizeof(t), " %s ", s_kind == 'A' ? "TEXT PAGES" : s_kind == 'N' ? "NUMBER PAGES" : s_kind == 'T' ? "TONE PAGES" : "PAGES");
    tui_put_str(sf, r, r.x + 1, r.y, t, INK(s_picked ? addr_hue(s_pick) : TUI_CYAN));
    int start = start_index(), newer = 0;
    for (int i = 0; i < start; i++) newer += wanted(&ls_pager_at(i)->p);
    if (newer) snprintf(t, sizeof(t), " %d newer above, %d in all ", newer, match);
    else if ((uint32_t)match < ls_pager_total() && !s_picked && !s_kind && !s_find[0])
        snprintf(t, sizeof(t), " last %d of %lu ", match, (unsigned long)ls_pager_total());
    else snprintf(t, sizeof(t), " %d ", match);
    right(sf, r, r.y, t, newer ? INK(TUI_YELLOW) : LS_ATTR_DIM);
    if (!match) {
        if (s_find[0]) snprintf(t, sizeof(t), "No page has \"%s\"", s_find);
        else snprintf(t, sizeof(t), "None of these yet");
        ls_safe_line(sf, r, r.y + 2, t, LS_ATTR_DIM);
        return;
    }
    EXT_RAM_BSS_ATTR static char wrap[4][128];
    int y = r.y + 1;
    long day = day_of(&ls_pager_at(0)->p);
    const int end = r.y + r.h;
    bool full = false;
    for (int i = start; i < ls_pager_count() && y < end; i++) {
        const ls_pager_page_t *e = ls_pager_at(i);
        const fm_page_t *p = &e->p;
        if (!wanted(p)) continue;
        const long d = day_of(p);
        if (d != day && d >= 0 && y + 2 < end) {
            const time_t at = (time_t)p->ts_epoch;
            struct tm m;
            localtime_r(&at, &m);
            strftime(t, sizeof(t), " %A %d %B ", &m);
            tui_put_str(sf, r, r.x + (r.w - (int)strlen(t)) / 2, y++, t, HUE(TUI_YELLOW));
        }
        day = d;
        /* The same words to several addresses are one page with a list of who got it. */
        uint32_t also[6];
        int more = 0;
        if (!s_picked && p->text[0])
            for (const ls_pager_page_t *q; (q = ls_pager_at(i + 1)) && !strcmp(q->p.text, p->text) &&
                 p->ts_us - q->p.ts_us < 90000000 && wanted(&q->p); i++) {
                if (more < 6) also[more] = q->p.address;
                more++;
            }
        const bool fresh = now - p->ts_us < 3000000;
        const uint8_t hue = kind_hue(p->type);
        const int lines = p->text[0] ? ls_wrap_text(p->text, r.w - 3 > 127 ? 127 : r.w - 3, (char *)wrap, sizeof(wrap[0]), 4) : 0;
        const int y0 = y;
        if (y0 + 1 + (lines ? 1 : 0) > end) break;
        clock_text(t, sizeof(t), p, now);
        tui_put_str(sf, r, r.x + 2, y, t, fresh ? INK(TUI_GREEN) : LS_ATTR_DIM);
        int x = r.x + 11;
        snprintf(t, sizeof(t), "%lu", (unsigned long)p->address);
        tui_put_str(sf, r, x, y, t, INK(addr_hue(p->address)));
        light(sf, r, x, y, t);
        x += (int)strlen(t) + 1;
        snprintf(t, sizeof(t), "%s %u F%u", p->protocol == FM_PAGE_PROTOCOL_FLEX ? "FLEX" : "POCSAG", p->baud, p->function);
        const int rx = r.x + r.w - (int)strlen(t);
        int k = 0;
        for (; k < more && k < 6; k++) {
            char a[12];
            snprintf(a, sizeof(a), "%lu", (unsigned long)also[k]);
            if (x + (int)strlen(a) + 4 > rx) break;
            tui_put_str(sf, r, x, y, a, INK(addr_hue(also[k])));
            x += (int)strlen(a) + 1;
        }
        if (k < more) { char a[8]; snprintf(a, sizeof(a), "+%d", more - k); tui_put_str(sf, r, x, y, a, INK(TUI_WHITE)); }
        tui_put_str(sf, r, rx, y, t, LS_ATTR_FAINT);
        y++;
        for (int l = 0; l < lines && y < end; l++, y++) {
            tui_put_str(sf, r, r.x + 2, y, wrap[l], p->type == '?' ? HUE(TUI_YELLOW) : fresh ? INK(TUI_WHITE) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
            light(sf, r, r.x + 2, y, wrap[l]);
        }
        if (!lines && p->type == 'T') tui_put_str(sf, r, x + (more ? 4 : 0), y0, "TONE", INK(TUI_MAGENTA));
        for (int yy = y0; yy < y; yy++) tui_put_char(sf, r, r.x, yy, '|', fresh ? INK(hue) : HUE(hue));
        hit(tui_rect_make(r.x, y0, r.w, y - y0), p->address);
        s_shown = i - start + 1;
        full = i + 1 < ls_pager_count();
        if (r.h >= 24 && y < end) y++;
    }
    /* The end of the list is a short page: NEWER still goes back a whole one. */
    if (full || s_shown > s_page) s_page = s_shown;
}

bool ls_pager_draw(tui_surface *sf, tui_rect r)
{
    s_hits = 0;
    s_list_at = tui_rect_make(r.x, r.y, 0, 0);
    if (!ls_pager_count() || r.h < 8 || r.w < 30) return false;
    const int64_t now = esp_timer_get_time(), span = (int64_t)SPAN_MIN[s_span] * 60000000;
    gather(now, span);
    char show[16];
    if (s_picked) snprintf(show, sizeof(show), "%lu", (unsigned long)s_pick);
    else snprintf(show, sizeof(show), "%s", s_kind == 'A' ? "TEXT" : s_kind == 'N' ? "NUMBERS" : s_kind == 'T' ? "TONES" : "ALL");
    const ls_btn_t b[5] = {
        {.label = "CLOCK", .value = SPAN[s_span], .key = 'c'},
        {.label = "SHOW", .value = show, .key = 'x', .on = s_picked || s_kind},
        {.label = "FIND", .value = s_find[0] ? s_find : NULL, .key = '/', .on = s_find[0] != 0},
        {.label = "NEWER", .key = '<', .dim = !s_from},
        {.label = "OLDER", .key = '>'},
    };
    const bool side = r.w >= 90, deck = ls_btn_deck_on();
    const int kh = deck || (r.h < 14 && !side) ? 0 : ls_tui_compact() ? 1 : 4;
    s_keys_at = tui_rect_make(r.x, r.y + r.h - kh, r.w, kh);
    if (kh || deck) ls_btn_bar_raised_slot(sf, s_keys_at, b, 5, -1, LS_BTN_SLOT_WATERFALL);
    r.h -= kh;
    if (side) {
        const int lw = r.w * 9 / 20;
        draw_lanes(sf, tui_rect_make(r.x, r.y, lw - 2, r.h), now, span);
        draw_list(sf, tui_rect_make(r.x + lw, r.y, r.w - lw, r.h), now);
        return true;
    }
    int lh = r.h >= 30 ? 6 + s_lanes * 2 : 5 + s_lanes;
    const int most = r.h >= 30 ? r.h * 2 / 5 : r.h * 2 / 5 < 6 ? 6 : r.h * 2 / 5;
    if (lh > most) lh = most;
    draw_lanes(sf, tui_rect_make(r.x, r.y, r.w, lh), now, span);
    draw_list(sf, tui_rect_make(r.x, r.y + lh, r.w, r.h - lh), now);
    return true;
}

static void scroll(int by)
{
    int i = start_index();
    const int last = ls_pager_count() - 1;
    if (by > 0) {
        int to = i;
        for (int k = i + 1, n = 0; k <= last && n < by; k++) if (wanted(&ls_pager_at(k)->p)) { to = k; n++; }
        i = to;
    } else {
        int n = 0;
        for (int k = i - 1; k >= 0 && n < -by; k--) if (wanted(&ls_pager_at(k)->p)) { i = k; n++; }
        if (n < -by) i = 0;
    }
    s_from = i > 0 ? ls_pager_at(i)->serial : 0;
}
static void pick(uint32_t a)
{
    s_picked = !(s_picked && s_pick == a);
    s_pick = a;
    s_from = 0;
}

bool ls_pager_key(ls_tk_t k, char ch)
{
    if (!ls_pager_count()) return false;
    const int page = s_page > 1 ? s_page - 1 : 1;
    switch (k) {
    case LS_TK_UP: if (!s_from) return false; scroll(-1); return true;
    case LS_TK_DOWN: scroll(1); return true;
    case LS_TK_PGUP: scroll(-page); return true;
    case LS_TK_PGDN: scroll(page); return true;
    case LS_TK_ESC:
        if (!s_picked && !s_kind && !s_find[0] && !s_from) return false;
        s_picked = false; s_kind = 0; s_find[0] = 0; s_from = 0;
        return true;
    case LS_TK_CHAR: break;
    default: return false;
    }
    switch (ch) {
    case 'c': case 'C': s_span = (uint8_t)((s_span + 1) % 4); return true;
    case 'x': case 'X':
        s_from = 0;
        if (s_picked) s_picked = false;
        else s_kind = s_kind == 0 ? 'A' : s_kind == 'A' ? 'N' : s_kind == 'N' ? 'T' : 0;
        return true;
    case '/':
        if (s_find[0]) ls_pager_find("");
        else ls_keyboard_open_plain("FIND A WORD OR AN ADDRESS", "", (int)sizeof(s_find) - 1, ls_pager_find);
        return true;
    case '<': scroll(-page); return true;
    case '>': scroll(page); return true;
    default: return false;
    }
}

bool ls_pager_touch(int col, int row)
{
    if (!ls_pager_count()) return false;
    const int i = tui_rect_contains(s_keys_at, col, row) || row >= LS_DECK_ROW ? ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL) : -1;
    if (i >= 0 && i < 5) return ls_pager_key(LS_TK_CHAR, "cx/<>"[i]);
    if (ls_slide_pick_tap_is_lift(&s_slide)) return true;
    for (int h = 0; h < s_hits; h++)
        if (tui_rect_contains(s_hit[h].r, col, row)) { pick(s_hit[h].addr); return true; }
    return s_list_at.h > 0 && tui_rect_contains(s_list_at, col, row);
}
