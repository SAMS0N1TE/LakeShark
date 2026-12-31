/* The sheets behind the four edges. See ls_slide_ui.h and ls_slide.h. */
#include "ls_slide_ui.h"
#include "ls_lock.h"
#include "../../lakeshark/core/ls_mem_plain.h"

#if LS_HAS_SLIDES
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "audio_out.h"
#include "display_ctl.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ls_anim.h"
#include "ls_app.h"
#include "ls_gauge.h"
#include "ls_i18n.h"
#include "ls_options.h"
#include "ls_panel.h"
#include "ls_icons.h"
#include "ls_level.h"
#include "ls_picker.h"
#include "ls_rf_panel.h"
#include "ls_sheet.h"
#include "ls_key_ink.h"
#include "ls_theme.h"
#include "ls_board.h"
#include "ls_board_hw.h"
#include "ls_tray.h"
#include "ls_tui.h"
#include "ls_tui_inset.h"
#include "ls_tui_screen.h"
#include "ls_tui_ui.h"
#include "screens/main/scr_home.h"
#include "core/settings.h"

extern const ls_tui_screen_t ls_scr_home;

#define GRIP 16                       /* px of handle at a side tab's moving edge */
#define LIP 8                         /* px of curtain above the first key */
#define GAP 8                         /* px between keys */
#define FROST_US 250000               /* how often the glass looks at the app again */
#define TAB_COLS 10                   /* what a side edge pulls in */
#if defined(LS_SWIPE_TRIAL)
#define BACK_PX 200                   /* and here, where the edge swells: how far a finger can pull it. A third of it, 5 mm, goes back */
#define SWELL_PX 72                   /* and how deep it gets */
#define SWELL_HALF 190                /* to either side of the finger */
#define EDGE_PX 40                    /* 3 mm of this glass belong to a side edge */
#define PAST LS_HEM_PAST              /* px of the app a sheet's edge covers past it */
#define SWELLS(side) ((side) == LS_SLIDE_LEFT)
#else
#define SWELLS(side) false
#endif
#define GLASS(side) ((side) < LS_SLIDE_LEFT)      /* the side tabs are clear, their words on smoke */
#define RECENTS 3

typedef enum { H_NONE, H_DECK, H_KEY, H_GO, H_SIDE, H_VOLUME, H_BRIGHT, H_MUTE, H_ROTATE, H_DARK, H_LOCK, H_THEME, H_ANTENNA, H_DIM } hit_kind_t;
/* One thing on a top or bottom sheet: a key, a fader or a line of words. */
typedef struct {
    tui_rect r;                       /* px, as the glass is held */
    uint8_t kind, mark, hue;
    bool lit, dim, down;
    char ch;
    int16_t a, pct;
    char label[24], value[24];
} part_t;
#define PARTS 40
EXT_RAM_BSS_ATTR static part_t s_part[PARTS], s_was[PARTS];
#define SMOKES 8

static struct {
    bool on;
    int w, h, cols, rows, cw, ch, ox, oy;
    uint16_t *under, *sheet;
    tui_cell *back, *front;
    tui_surface sf;
    ls_sg_ctx_t g;
    ls_slide_pic_t pic;
    int lside;                        /* pic.side, as the reader holds the glass */
    int side;                         /* whose picture `sheet` holds */
    int target;                       /* px the sheet is settling to, or -1 */
    bool shut_next;                   /* after the app's next frame */
    bool sending;                     /* a key of the sheet's own on its way to the app */
    uint32_t look;
    int nparts, nwas, press;          /* press: the part under the finger, or -1 */
    uint8_t order[PARTS];             /* the parts, the nearest to the moving edge first */
    int next;                         /* the first of them not drawn yet */
    int drawn;                        /* the extent the picture was made for */
    volatile int ready;               /* px from the moving edge that are drawn */
    int64_t began;                    /* when a finger asked for it, until it is whole */
    int from;                         /* a fader's level when the finger landed */
    bool moved;                       /* and whether it has gone anywhere */
    ls_frost_t frost;
    int64_t frosted;
    tui_rect smoke[SMOKES];            /* cells whose ground is the darker glass */
    int nsmoke;
    void *lent[3];                    /* the pictures' memory (trial) */
#if defined(LS_SWIPE_TRIAL)
    uint16_t *strip;
    bool direct;
#endif
    int64_t ask_again;                /* when to ask for it next, after a no */
    struct {                          /* HOME's pages to the left and right */
        uint16_t *px;
        tui_cell *cells;
        bool there, titled;
        tui_rect win;                 /* the cells that move (trial) */
        uint32_t look;                /* what it was drawn from; 0: nothing */
    } page[2];
    const ls_app_t *recent[RECENTS + 1];
    uint32_t no_key;                  /* a..z: pressed on `no_key_on`, and the app had nothing for it now */
    const ls_tui_screen_t *no_key_on;
    int64_t no_key_us;
    ls_slide_opts_t opt;
    int lip;                          /* px of the status bar the drop-down hangs from */
    int shown;                        /* and how many of them the app shows: all or none */
    bool far;                         /* let go now, and it goes back: the edge lights */
    bool opt_known, tabs_off;
    ls_tray_grid_t bottom_grid;
    int bottom_page, bottom_pages, bottom_x, bottom_w;
} S = { .side = LS_SLIDE_NONE, .target = -1, .press = -1 };

EXT_RAM_BSS_ATTR static ls_hem_t s_hem[3];
static const uint8_t HUE[LS_SLIDE_SIDES] = { TUI_YELLOW, TUI_YELLOW, TUI_GREEN, TUI_MAGENTA };

bool ls_slide_on(void) { return S.on; }
int ls_slide_side(void) { return S.g.open; }
int ls_slide_extent(int side) { return side >= 0 && side < LS_SLIDE_SIDES ? S.g.extent[side] : 0; }

/* ------------------------------------------------------------- the owner's choices */

/* Bit 3 was "hide the tabs", from when they started out shown. */
static uint32_t pack(ls_slide_opts_t o)
{
    return o.no_pages | o.no_drop << 1 | o.hide_keys << 2 | (o.reach & 3u) << 4 | (o.pace & 3u) << 6 | (uint32_t)o.show_tabs << 8 | (uint32_t)o.no_back << 9;
}
ls_slide_opts_t ls_slide_opts(void)
{
    if (!S.opt_known) {
        S.opt_known = true;
#if defined(ESP_PLATFORM)
        const uint32_t v = settings_get_swipe();
#else
        const char *e = getenv("LSSIM_SWIPE_OPTS");
        const uint32_t v = e ? (uint32_t)strtoul(e, NULL, 0) : 0;
#endif
        S.opt = (ls_slide_opts_t){ .no_pages = v & 1, .no_drop = v >> 1 & 1, .hide_keys = v >> 2 & 1, .show_tabs = v >> 8 & 1, .no_back = v >> 9 & 1,
                                   .reach = (uint8_t)((v >> 4 & 3) % 3), .pace = (uint8_t)((v >> 6 & 3) % 3) };
    }
    return S.opt;
}
void ls_slide_opts_set(ls_slide_opts_t o)
{
    if (pack(o) == pack(ls_slide_opts())) return;
    S.opt = o;
#if defined(ESP_PLATFORM)
    settings_set_swipe(pack(o));
#endif
}
static ls_slide_ring_t s_lag;
uint32_t ls_slide_lag_us(void) { return ls_slide_ring_pct(&s_lag, 50); }

/* What the choices mean for the glass now. A button is only hidden while the
   sheet that has it can come in. */
static void choices(void)
{
    static const uint8_t REACH[] = { 0, 18, 55 };
    const ls_slide_opts_t o = ls_slide_opts();
    S.g.reach = REACH[o.reach];
#if defined(LS_SWIPE_TRIAL)
    const bool keys = S.on && o.hide_keys, tabs = S.on && !o.show_tabs && !o.no_drop;
    ls_tui_bar_glass(S.on && !o.no_drop);
    if (keys == ls_btn_deck_on() && tabs == S.tabs_off) return;
    if (keys != ls_btn_deck_on()) ls_btn_deck_set(keys);
    ls_tui_screen_hide_tabs(S.tabs_off = tabs);
    ls_tui_invalidate();
#endif
}

#if defined(LS_SWIPE_TRIAL)
volatile bool ls_slide_wanted = true;   /* `slide on|off`; the UI task starts and stops */
/* The glass may lie on its side: a finger and a sheet are where the reader
   has them (S.g), the pictures as the panel has them (S.pic, S.w, S.h). */
static void upright(int *x, int *y)
{
    const int a = *x, b = *y;
    switch (ls_tui_turned(NULL, NULL)) {
    case 1: *x = S.g.w - 1 - b; *y = a; break;
    case 2: *x = b; *y = S.g.h - 1 - a; break;
    default: break;
    }
}
void ls_slide_raw(int *x, int *y)
{
    const int a = *x, b = *y;
    switch (ls_tui_turned(NULL, NULL)) {
    case 1: *x = b; *y = S.g.w - 1 - a; break;
    case 2: *x = S.g.h - 1 - b; *y = a; break;
    default: break;
    }
}
static tui_rect native(tui_rect r)
{
    switch (ls_tui_turned(NULL, NULL)) {
    case 1: return tui_rect_make(r.y, S.g.w - r.x - r.w, r.h, r.w);
    case 2: return tui_rect_make(S.g.h - r.y - r.h, r.x, r.h, r.w);
    default: return r;
    }
}
static int native_side(int side)
{
    static const int8_t AT[3][LS_SLIDE_SIDES] = {
        { LS_SLIDE_TOP, LS_SLIDE_BOTTOM, LS_SLIDE_LEFT, LS_SLIDE_RIGHT },
        { LS_SLIDE_LEFT, LS_SLIDE_RIGHT, LS_SLIDE_BOTTOM, LS_SLIDE_TOP },
        { LS_SLIDE_RIGHT, LS_SLIDE_LEFT, LS_SLIDE_TOP, LS_SLIDE_BOTTOM } };
    return AT[ls_tui_turned(NULL, NULL)][side];
}
/* Cells of HOME in panel pixels; to the glass's edge where the grid ends. */
static tui_rect cells_px(tui_rect c)
{
    const int x0 = c.x <= 0 ? 0 : S.ox + c.x * S.cw, x1 = c.x + c.w >= S.cols ? S.g.w : S.ox + (c.x + c.w) * S.cw;
    return native(tui_rect_make(x0, S.oy + c.y * S.ch, x1 - x0, c.h * S.ch));
}
static tui_rect join(tui_rect a, tui_rect b)
{
    if (!a.w) return b;
    if (!b.w) return a;
    const int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    const int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w, y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return tui_rect_make(x, y, x1 - x, y1 - y);
}
static tui_rect s_turn[2];            /* the window each page's finger moves, px */
#else
static inline void upright(int *x, int *y) { (void)x; (void)y; }
static inline tui_rect native(tui_rect r) { return r; }
#define native_side(s) (s)
#endif
#define LW S.g.w
#define LH S.g.h

/* ------------------------------------------------------------- drawing */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void arrived(void);

/* A glass about as high as it is wide has no rows to spare for a curtain. Its
   sheets end in a short fringe that keeps to the finger, and their keys are
   lower, more of them on a sheet. */
#if defined(LS_SWIPE_TRIAL) && defined(ESP_PLATFORM)
#define squat() false                 /* that board's is not */
#else
static bool squat(void) { return LH * 4 <= LW * 5 && LW * 4 <= LH * 5; }
#endif
static int fringe(void) { return squat() ? clampi(S.ch * 3 / 2, 0, LH / 16) : 0; }
/* What the bottom sheet leaves free at its moving edge, as the top one does. */
static int edge_px(void) { return squat() ? 2 + fringe() : 6; }
/* px a key's ==== takes of it, a row of letters where there are plenty. */
static int rule_px(void) { return squat() ? S.ch / 2 : S.ch; }

static void fill_px(uint16_t *px, int x, int y, int w, int h, uint16_t c)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) px[(size_t)j * S.w + i] = c;
}

/* A word, on glass dark enough to read it over the app's own: the whole of
   its row in the key, so the app's words never run on from it. */
static void word(tui_rect r, int x, int y, const char *s, uint8_t attr)
{
    if (!s[0]) return;
    tui_put_str(&S.sf, r, x, y, s, attr);
    if (S.nsmoke < SMOKES) S.smoke[S.nsmoke++] = tui_rect_make(r.x, y, r.w, 1);
}

/* A word cut to n cells, the end marked, as the decks do it. */
static void cut(char *out, size_t cap, const char *s, int n)
{
    snprintf(out, cap, "%s", s ? s : "");
    const int len = (int)strlen(out);
    if (n < 1) out[0] = 0;
    else if (len > n) { out[n] = 0; if (n > 3) out[n - 1] = '.'; }
}

static int turned(void)
{
#if defined(LS_SWIPE_TRIAL)
    return ls_tui_turned(NULL, NULL);
#else
    return 0;
#endif
}

/* Words in the grid's face at any pixel; never more than fit in w. */
static void sheet_words(const ls_sheet_t *g, int x, int y, int w, const char *t, uint16_t ink, int align, int strip)
{
    tui_surface *sf = &S.sf;
#if defined(LS_SWIPE_TRIAL)
    static EXT_RAM_BSS_ATTR tui_cell line[64]; /* the longest run is one ASCII frame, 63 glyphs */
    tui_surface text = { .w = clampi(S.cols, 0, 64), .h = 1, .back = line };
    if (!S.back || !S.front) sf = &text;
#endif
    const tui_rect row = tui_rect_make(0, 0, sf->w, 1);
    tui_fill(sf, row, 0, 0);
    tui_put_str(sf, row, 0, 0, t, 0);
    int n = 0, last = 0;
    while (n < sf->w && n < w / S.cw && sf->back[n].ch) { n++; if (sf->back[n - 1].ch != ' ') last = n; }
    x += align < 0 ? 0 : align ? w - last * S.cw : (w - last * S.cw) / 2;
    if (strip >= 0) ls_sheet_fill(g, tui_rect_make(x, y, last * S.cw, S.ch), (uint16_t)strip);
    ls_tui_letters(g, x, y, sf->back, last, ink);
}

static void words(const ls_sheet_t *g, int x, int y, int w, const char *t, uint16_t ink, int align)
{
    sheet_words(g, x, y, w, t, ink, align, -1);
}

static void key_words(const ls_sheet_t *g, tui_rect r, int y, const char *t, uint16_t ink, uint16_t strip)
{
    sheet_words(g, r.x + S.cw/2, y, r.w - S.cw, t, ink, 0, strip);
}

static part_t *part(tui_rect r, int kind, int a)
{
    part_t *p = &s_part[S.nparts < PARTS - 1 ? S.nparts : PARTS - 1];
    memset(p, 0, sizeof(*p));
    p->r = r;
    p->kind = (uint8_t)kind;
    p->a = (int16_t)a;
    p->down = S.press == S.nparts;
    if (S.nparts < PARTS - 1) S.nparts++;
    return p;
}

static part_t *key(tui_rect r, int kind, int a, ls_mark_t mark, const char *label, const char *value, bool lit)
{
    part_t *p = part(r, kind, a);
    p->mark = mark;
    p->lit = lit;
    snprintf(p->label, sizeof(p->label), "%s", label ? label : "");
    snprintf(p->value, sizeof(p->value), "%s", value ? value : "");
    return p;
}

/* The sheet's own key presses go on to the app under it. */
static bool send(ls_tk_t k, char ch)
{
    S.sending = true;
    const bool took = ls_tui_router_key(k, ch);
    S.sending = false;
    return took;
}

/* A keyboard while a sheet is out: Esc shuts it, the sound keys do what they
   say, and nothing reaches the app the sheet covers. */
#if !defined(LS_SWIPE_TRIAL)
static bool over_key(ls_tk_t k)
{
    if (!S.on || S.sending || S.g.open == LS_SLIDE_NONE || (k >= LS_TK_MEDIA_NEXT && k <= LS_TK_MUTE)) return false;
    if (k == LS_TK_ESC) S.shut_next = true;
    return true;
}
#endif

/* ---- a sheet of characters: the grid's letters on the grid's own columns,
   black but for clear glass between two rows and in the sliders: bars, a column
   each, in the colours of the app behind */

/* The first whole column's left edge: the columns lie even on the glass. */
static int col0(void) { return (LW - (LW - S.cw) / S.cw * S.cw) / 2; }
static int cols_of(void) { return (LW - S.cw) / S.cw; }
static tui_rect cells_at(int c, int y, int w, int rows) { return tui_rect_make(col0() + c * S.cw, y, w * S.cw, rows * S.ch); }

static void curtain(const ls_sheet_t *g, tui_rect r)
{
    const uint16_t air = ls_tui_ink565(TUI_BLACK);
    ls_frost_t frost = S.frost;
#if defined(LS_SWIPE_TRIAL)
    frost.r.x -= S.pic.sheet_box.x;
    frost.r.y -= S.pic.sheet_box.y;
#endif
    if (frost.v && frost.cols) ls_frost_fill(&frost, g, r, 8);
    else ls_sheet_fill(g, r, air);
    for (int x = col0() - S.cw - LS_HEM_GAP; x < r.x + r.w; x += S.cw) {
        const int a = x > r.x ? x : r.x, b = x + 2 * LS_HEM_GAP < r.x + r.w ? x + 2 * LS_HEM_GAP : r.x + r.w;
        if (b > a) ls_sheet_fill(g, tui_rect_make(a, r.y, b - a, r.h), air);
    }
}

/* ==== above and below, | down both sides. */
static void framed(const ls_sheet_t *g, tui_rect r, uint16_t rule, uint16_t side)
{
    char t[64];
    const int n = clampi(r.w / S.cw, 0, (int)sizeof(t) - 1);
    memset(t, '=', (size_t)n);
    t[n] = 0;
    const int in = rule_px(), up = (S.ch - in) / 2, end = r.y + r.h - in, off = squat() ? 1 : S.cw / 2 - 1;
    for (int k = 0; k < n; k += S.cols) {        /* a key may be wider than the grid */
        const int m = n - k < S.cols ? n - k : S.cols;
        t[k + m] = 0;
        for (int i = 0; i < 2; i++) words(g, r.x + k * S.cw, (i ? end : r.y) - up, m * S.cw, t + k, rule, -1);
        if (k + m < n) t[k + m] = '=';
    }
    for (int y = r.y + in; y < end; y += S.ch)
        for (int i = 0; i < 2; i++) ls_sheet_fill(g, tui_rect_make(i ? r.x + r.w - 2 - off : r.x + off, y + 1, 2, (end - y < S.ch ? end - y : S.ch) - 2), side);
}

/* A level as a stack of bars, each in the colour of its own height, the one at
   the level bright. Past it nothing is drawn: the glass is what is left. */
static void level(const ls_sheet_t *g, tui_rect r, const part_t *p)
{
    enum { PITCH = 10, BAR = 6 };
    const int n = (r.h + PITCH - BAR) / PITCH, full = clampi((p->pct * n + 50) / 100, p->pct > 0, n);
    for (int i = 0; i < full; i++) {
        const int at = (i + 1) * 100 / n;
        const int hue = at > 85 ? TUI_RED : p->kind == H_VOLUME ? at > 60 ? TUI_YELLOW : TUI_GREEN : at > 30 ? TUI_YELLOW : TUI_BLUE;
        ls_sheet_fill(g, tui_rect_make(r.x, r.y + r.h - i * PITCH - BAR, r.w, BAR), ls_tui_ink565(p->dim ? TUI_WHITE : i == full - 1 ? hue | TUI_BRIGHT : hue));
    }
}

static void paint(const ls_sheet_t *g, const part_t *p)
{
    const uint16_t white = ls_tui_ink565(TUI_WHITE | TUI_BRIGHT), black = ls_tui_ink565(TUI_BLACK);
    const uint16_t grey = ls_tui_ink565(TUI_WHITE), dark = ls_tui_ink565(TUI_BLACK | TUI_BRIGHT);
    const uint16_t hi = p->dim || (p->hue==TUI_WHITE && S.lside==LS_SLIDE_BOTTOM) ?
                        grey : ls_tui_ink565(p->hue | TUI_BRIGHT);
    tui_rect r = p->r;
#if defined(LS_SWIPE_TRIAL)
    if (S.pic.sheet_box.w && S.lside == LS_SLIDE_BOTTOM) r.y -= LH - S.pic.extent;
#endif
    if (p->kind == H_NONE && p->hue) { curtain(g, r); return; }
    if (p->kind == H_NONE) {
        ls_sheet_fill(g, r, black);
        words(g, r.x, r.y, r.w, p->label, white, -1);
        words(g, r.x, r.y, r.w, p->value, white, 1);
        return;
    }
    if (p->kind == H_VOLUME || p->kind == H_BRIGHT) {        /* a key's frame and face, and clear glass only where the level stands */
        const uint16_t lo = p->dim ? dark : ls_tui_ink565(p->hue);
        const int e = rule_px();
        const tui_rect in = tui_rect_make(r.x + S.cw, r.y + e + S.ch + 5, r.w - 2 * S.cw, r.h - 2 * (e + S.ch) - 10);
        ls_sheet_fill(g, r, black);
        ls_sheet_fill(g, tui_rect_make(r.x + S.cw/2, r.y + e, r.w - S.cw, r.h - 2 * e), ls_key_ink(hi,black,white,false).paper);
        framed(g, r, lo, lo);
        key_words(g, r, r.y + e + 2, p->label, hi, black);
        key_words(g, r, r.y + r.h - e - S.ch - 2, p->value, white, black);
        curtain(g, in);
        level(g, tui_rect_make(in.x + 5, in.y + 5, in.w - 10, in.h - 10), p);
        return;
    }
    const bool solid = p->lit || p->down;
    const ls_key_ink_t keys = ls_key_ink(p->down ? ls_tui_ink565(TUI_YELLOW | TUI_BRIGHT) : hi, black, white, solid);
    if (S.lside==LS_SLIDE_BOTTOM) {
        const int pad=S.cw/2;
        ls_sheet_fill(g,r,black);
        ls_sheet_fill(g,tui_rect_make(r.x+pad,r.y+5,r.w-2*pad,r.h-10),keys.paper);
        for (int side=0;side<2;side++) {
            const int x=side?r.x+r.w-1:r.x, y=side?r.y+r.h-1:r.y;
            ls_sheet_fill(g,tui_rect_make(x,r.y,1,r.h),keys.frame);
            ls_sheet_fill(g,tui_rect_make(r.x,y,r.w,1),keys.frame);
        }
        const int y=r.y+(r.h-(p->value[0]?2:1)*S.ch)/2;
        key_words(g,r,y,p->label,keys.name,keys.strip);
        if (p->value[0]) key_words(g,r,y+S.ch,p->value,keys.value,keys.strip);
        return;
    }
    const int e = rule_px(), pad = S.cw / 2;
    const uint16_t ink = keys.name;
    ls_sheet_fill(g, r, black);
    ls_sheet_fill(g, tui_rect_make(r.x + pad, r.y + e, r.w - 2 * pad, r.h - 2 * e), keys.paper);
    framed(g, r, keys.frame, keys.frame);
    if (p->mark) {
        const bool low = squat();
        ls_bars_put(g, (ls_mark_t)p->mark, r.x + (r.w - LS_BARS_W(low)) / 2, r.y + e + (low ? 2 : 5), ink, low);
        key_words(g, r, r.y + r.h - e - S.ch - (low ? 0 : 5), p->label, ink, keys.strip);
        return;
    }
    const int y = r.y + (r.h - (p->value[0] ? 2 : 1) * S.ch) / 2;
    key_words(g, r, y, p->label, keys.name, keys.strip);
    if (p->value[0]) key_words(g, r, y + S.ch, p->value, keys.value, keys.strip);
}

/* What a key with a mark takes: the frame, the mark and its word; whole rows
   of letters where there are plenty. */
static int mark_key_px(void)
{
    const int all = LS_BARS_H(squat()) + S.ch + 2 * rule_px();
    return squat() ? all + 3 : (all + 13 + S.ch) / S.ch * S.ch;
}
/* Where the menu starts: under the status bar, and under a camera in the glass. */
static int menu_top(void)
{
    int y = S.lip + (squat() ? LIP / 2 : LIP);
    tui_rect hole;
    if (LH > LW * 5 / 4 && ls_tui_cutout(&hole)) {
        const int under = S.oy + (hole.y + hole.h) * S.ch + 4;
        if (under > y && under < LH / 6) y = under;
    }
    return y;
}
static int keys_gap(void) { return squat() ? GAP / 2 : S.ch; }
static bool large_square(void) { return squat() && S.cols < 34; }
static int menu_rows(void) { return large_square() ? 4 : squat() ? 3 : 2; }
static int menu_px(void) { return menu_top() + menu_rows() * (mark_key_px() + keys_gap()) - keys_gap() + (squat() ? 2 : 6) + fringe(); }

/* The clock, and what the battery has. */
static void status_words(char *a, size_t na, char *b, size_t nb);
/* The i-th of n keys side by side between the two levels. */
static tui_rect between(int i, int n, int first, int room, int y, int h)
{
    tui_rect r = cells_at(first + i * room / n, y, (i + 1) * room / n - i * room / n - 1, 1);
    r.h = h;
    return r;
}
/* A board with a switch between two antennas has it here; the others have
   nothing to switch and keep THEME. */
#ifdef LS_BOARD_XL_RF_SW_VCTL
static int64_t s_ant_busy_us;                    /* the radio was sending: the switch stayed */
static void antenna_key(tui_rect r)
{
    const bool ext = ls_board_hw_antenna_is_external();
    const bool busy = s_ant_busy_us && esp_timer_get_time() - s_ant_busy_us < 2000000;
    key(r, H_ANTENNA, 0, LS_MARK_ANTENNA, ls_tr(busy ? "BUSY" : ext ? "EXT ANT" : "INT ANT"), NULL, ext)->hue = busy ? TUI_YELLOW : ext ? TUI_RED : TUI_CYAN;
}
/* As in RADIOS, and kept. AUTO would turn the choice round again on the next
   tune, so choosing by hand ends it. */
static void antenna_swap(void)
{
    const bool ext = !ls_board_hw_antenna_is_external();
    if (ls_board_hw_antenna_external(ext) != ESP_OK) { s_ant_busy_us = esp_timer_get_time(); return; }
    s_ant_busy_us = 0;
    settings_set_antenna_external(ext);
    if (ls_board_hw_antenna_auto()) {
        ls_board_hw_antenna_set_types(ls_board_hw_antenna_type(0), ls_board_hw_antenna_type(1), false);
        settings_set_rec("ant_au", 0);
    }
}
#else
static void antenna_key(tui_rect r) { key(r, H_THEME, 0, LS_MARK_THEME, ls_tr("THEME"), NULL, false)->hue = TUI_CYAN; }
static void antenna_swap(void) { }
#endif
/* The drop-down: brightness under one thumb, volume under the other, the
   whole width of the sheet between them, and the keys in that. */
static void lay_top(void)
{
    static const uint8_t TAB[] = { LS_MARK_HOME, LS_MARK_MESH, LS_MARK_RADIO, LS_MARK_GEAR };
    const bool muted = audio_is_muted();
    const bool large = large_square();
    const int kh = mark_key_px(), rows = menu_rows(), level_rows = large ? 2 : rows;
    const int tall = level_rows * (kh + keys_gap()) - keys_gap();
    const int wide = large ? 7 : squat() ? (70 + S.cw - 1) / S.cw : (LW > LH * 5 / 4 ? 116 : 90) / S.cw;
    const int first = wide + 1, room = cols_of() - 2 * first + 1;       /* the keys' columns, with the air after the last */
    part_t *p;
    if (!S.shown) {                              /* the app has the whole screen: what the status bar says */
        const int pad = S.ox + ls_tui_corner_pad(0) * S.cw;
        p = part(tui_rect_make(pad, S.oy / 2, LW - 2 * pad, S.ch), H_NONE, 0);
        status_words(p->label, sizeof(p->label), p->value, sizeof(p->value));
    }
    int y = menu_top();
    for (int i = 0; i < 2; i++) {                /* a glass apart: never both under one finger */
        tui_rect r = cells_at(i ? cols_of() - wide : 0, y, wide, 1);
        r.h = tall;
        p = part(r, i ? H_VOLUME : H_BRIGHT, 0);
        p->pct = (int16_t)(i ? audio_volume_get() : display_ctl_get_user());
        p->dim = i && muted;
        p->hue = i ? TUI_GREEN : TUI_YELLOW;
        snprintf(p->label, sizeof(p->label), "%d%%", p->pct);
        snprintf(p->value, sizeof(p->value), "%s", ls_tr(!i ? "LIGHT" : muted ? "MUTED" : "VOLUME"));
        LS_LEVEL_NOTE(i ? "VOLUME" : "LIGHT", r, r, r, true);
    }
    const int across = large ? 2 : 4;
    key(between(0, across, first, room, y, kh), H_MUTE, 0, muted ? LS_MARK_MUTED : LS_MARK_SOUND, ls_tr(muted ? "MUTED" : "SOUND"), NULL, muted)->hue = TUI_CYAN;
    key(between(1, across, first, room, y, kh), H_DARK, 0, LS_MARK_MOON, ls_tr("SLEEP"), NULL, false)->hue = TUI_CYAN;
    if (large) y += kh + keys_gap();
    key(between(2 % across, across, first, room, y, kh), H_LOCK, 0, LS_MARK_LOCK, ls_tr("LOCK"), NULL, false)->hue = TUI_CYAN;
    antenna_key(between(3 % across, across, first, room, y, kh));
    if (rows < 3) for (int i = 0; i < 4; i++) {
        tui_rect r = between(i, 4, first, room, y, kh);
        r.y += r.h;
        r.h = keys_gap();
        part(r, H_NONE, 0)->hue = 1;             /* clear glass */
    }
    y += kh + keys_gap();
    const int low_first = large ? 0 : first, low_room = large ? cols_of() + 1 : room;
#if !defined(LS_SWIPE_TRIAL)
    if (rows > 2) {
        key(between(0, 3, low_first, low_room, y, kh), H_ROTATE, 0, LS_MARK_TURN, ls_tr("ROTATE"), NULL, settings_get_auto_rotate())->hue = TUI_YELLOW;
        key(between(1, 3, low_first, low_room, y, kh), H_KEY, LS_TK_F10, LS_MARK_HELP, ls_tr("HELP"), NULL, false)->hue = TUI_YELLOW;
        key(between(2, 3, low_first, low_room, y, kh), H_SIDE, 0, LS_MARK_EDGE, ls_tr("EDGE"), NULL, false)->hue = TUI_YELLOW;
        y += kh + keys_gap();
    }
#endif
    int n = 0;
    while (n < 6 && ls_tui_screen_tab(n) >= 0) n++;
    for (int i = 0; i < n; i++) {
        const int to = ls_tui_screen_tab(i);
        key(between(i, n, low_first, low_room, y, kh), H_GO, to, i < 4 ? TAB[i] : LS_MARK_GRID, ls_tr(ls_tui_screen_name(to)), NULL, to == ls_tui_screen_current())->hue = TUI_MAGENTA;
    }
}
static void status_words(char *a, size_t na, char *b, size_t nb)
{
    const char *clock = ls_tui_status_clock();
    snprintf(a, na, "%s", clock ? clock : "");
    ls_gauge_t g;
    if (!ls_gauge_get(&g) || !g.present) return;
    if (g.plugged && !g.charging && !g.full) snprintf(b, nb, "%s", ls_tr("ON USB"));
    else snprintf(b, nb, "%s%u%%  %u.%02u V", g.charging ? "+ " : "", g.percent, g.millivolts / 1000u, g.millivolts % 1000u / 10u);
}

/* The app's hidden keys and shortcuts that have no key on the page. */
typedef struct { const char *label, *value; char text[14]; char ch; uint8_t hue; bool on, dim; int16_t row; uint8_t tk, span; } ctl_t;
#define CTLS 36
EXT_RAM_BSS_ATTR static ctl_t s_ctl[CTLS];

static int collect(void)
{
    int n = 0;
    for (int i = 0; i < ls_btn_deck_count() && n < CTLS - 2; i++) {
        const ls_deck_key_t *k = ls_btn_deck_at(i);
        if (k->span) {                           /* laid out by the app: every key, as it is */
            s_ctl[n++] = (ctl_t){ .label = k->label, .value = k->value, .hue = k->hue ? k->hue : TUI_CYAN,
                                  .on = k->on, .dim = k->dim, .row = k->row, .span = k->span };
            continue;
        }
        if (ls_btn_key_visible(k->key) || ls_btn_label_visible(k->label, strlen(k->label))) continue;
        bool duplicate = false;
        for (int j = 0; j < n; j++) {
            if ((k->key && s_ctl[j].ch && tolower((unsigned char)k->key) == tolower((unsigned char)s_ctl[j].ch)) ||
                !strcasecmp(k->label, s_ctl[j].label)) { duplicate = true; break; }
        }
        if (duplicate) continue;
        s_ctl[n++] = (ctl_t){ .label = k->label, .value = k->value, .ch = k->key, .hue = k->hue ? k->hue : TUI_CYAN,
                              .on = k->on, .dim = k->dim, .row = k->row };
    }
    if (n && s_ctl[0].span) return n;
    const ls_tui_screen_t *s = ls_tui_screen_now();
    const char *p = (n || ls_btn_deck_on()) && s && s->hint && !s->hint_in_help ? ls_tr(s->hint) : "";
    if (s && s->name && !strcmp(s->name,"MUSIC")) {
        for (int i=0;i<n;i++) {
            ctl_t *c=&s_ctl[i];
            if (!strcasecmp(c->label,"RECORD") || !strcasecmp(c->label,"STOP REC")) c->hue=TUI_RED;
            else if (!strcasecmp(c->label,"MUTE") || !strcasecmp(c->label,"UNMUTE")) c->hue=TUI_YELLOW;
            else if (!strcasecmp(c->label,"LISTEN")) c->hue=TUI_GREEN;
            else if (!strcasecmp(c->label,"VISUAL") || !strcasecmp(c->label,"COLOUR") ||
                     !strcasecmp(c->label,"HOLD")) c->hue=TUI_MAGENTA;
            else c->hue=TUI_WHITE;
        }
    }
    while (*p && n < CTLS - 2) {                 /* "K label  K label" */
        while (*p == ' ') p++;
        const char *end = strstr(p, "  ");
        size_t len = end ? (size_t)(end - p) : strlen(p);
        const char *next = p + len;
        while (len && p[len - 1] == ')' && !memchr(p, '(', len)) len--;
        if (len >= 3 && p[1] == ' ' && p[2] != ']' && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z') || (p[0] >= '0' && p[0] <= '9'))) {
            const char ch = p[0] >= 'A' && p[0] <= 'Z' ? (char)(p[0] + 32) : p[0];
            bool dup = ls_btn_key_visible(ch) || ls_btn_label_visible(p + 2, len - 2);
            for (int i = 0; i < n; i++) {
                const char c = s_ctl[i].ch >= 'A' && s_ctl[i].ch <= 'Z' ? (char)(s_ctl[i].ch + 32) : s_ctl[i].ch;
                if (c == ch || (len - 2 == strlen(s_ctl[i].label) && !strncasecmp(s_ctl[i].label, p + 2, len - 2))) dup = true;
            }
            if (!dup) {
                ctl_t *c = &s_ctl[n];
                const bool no = ch >= 'a' && ch <= 'z' && s == S.no_key_on && (S.no_key >> (ch - 'a') & 1) &&
                                esp_timer_get_time() - S.no_key_us < 4000000;
                *c = (ctl_t){ .ch = ch, .hue = TUI_BLUE, .tk = LS_TK_CHAR, .dim = no, .value = no ? ls_tr("not now") : NULL };
                const size_t m = len - 2 < sizeof(c->text) - 1 ? len - 2 : sizeof(c->text) - 1;
                for (size_t i = 0; i < m; i++) c->text[i] = p[2 + i] >= 'a' && p[2 + i] <= 'z' ? (char)(p[2 + i] - 32) : p[2 + i];
                c->label = c->text;
                n++;
            }
        }
        p = next;
    }
    return n;
}

#if !defined(ESP_PLATFORM)
void ls_slide_print_controls(void)
{
    const int n = collect();
    for (int i = 0; i < n; i++) printf("control: %s\n", s_ctl[i].label);
}
#endif

/* These screens can show every direct key and still have an options tree. */
static char bottom_options(void)
{
    const ls_tui_screen_t *screen=ls_tui_screen_now();
    const char *name=screen ? screen->name : NULL;
    if (!name) return 0;
    /* HOME with visible keys has no deck. A pull still leads to layout
       options without a second copy of FIND or OPTIONS on the glass. */
    if (screen==&ls_scr_home && ls_home_turns() && !ls_tui_router_over()) return 'o';
    if (!strcmp(name,"FILES")) return 'm';
    if (!strcmp(name,"ZIGBEE")) return 'o';
    return 0;
}

static int controls_px(void)
{
    const int n=collect();
    if (!n && !bottom_options()) return 0;
    S.bottom_x=S.ox;
    S.bottom_w=S.cols;
    tui_rect hole;
    if (LW>LH && ls_tui_cutout(&hole) && hole.y+hole.h>S.rows/2 &&
        (hole.x==0 || hole.x+hole.w==S.cols)) {
        S.bottom_x+=hole.w*S.cw;
        S.bottom_w-=2*hole.w;
    }
    const int limit=(LH/2-edge_px())/S.ch;
    ls_tray_grid_t g=ls_tray_grid(S.bottom_w,limit);
    if (n && s_ctl[0].span) {
        g.cols=LS_DECK_COLS;
        g.rows=1;
        for (int i=0,at=0;i<n;i++) {
            if (at+s_ctl[i].span>LS_DECK_COLS) { g.rows++; at=0; }
            at+=s_ctl[i].span;
        }
        g.head=0;
        while (g.key>3 && g.rows*g.key*S.ch>LH*3/4) g.key--;
        S.bottom_grid=g;
        return edge_px()+ls_tray_height(g)*S.ch+LH-S.oy-S.rows*S.ch;
    }
    int longest=0;
    for (int i=0;i<n;i++) {
        const int len=strlen(s_ctl[i].label);
        if (len>longest) longest=len;
    }
    if (g.cols==8 && longest+2>(S.bottom_w+1)/8) g.cols=6;
    if (g.cols==4 && longest+2>(S.bottom_w+1)/4 && longest+2<=(S.bottom_w+1)/3) g.cols=3;
    if (g.rows>2) g.rows=2;
    const int needed=n?(n+g.cols-1)/g.cols:1;
    if (g.rows>needed) g.rows=needed;
    if (n) g.head=n>g.cols*g.rows;              /* a line for the page number, only where there are pages */
    S.bottom_grid=g;
    const int margin=LH-S.oy-S.rows*S.ch;
    return edge_px()+ls_tray_height(g)*S.ch+margin;
}

static void lay_controls(void)
{
    const int n=collect();
    const ls_tray_grid_t grid=S.bottom_grid;
    const int size=grid.cols*grid.rows;
    if (!size) return;
    if (!n) {
        if (ls_tui_screen_now()==&ls_scr_home && bottom_options()) {
            S.bottom_page=0;
            S.bottom_pages=1;
            const int top=LH-S.g.extent[LS_SLIDE_BOTTOM]+edge_px();
            key(tui_rect_make(S.bottom_x,top,S.bottom_w*S.cw,grid.head*S.ch),
                H_NONE,0,LS_MARK_NONE,"HOME OPTIONS",NULL,false);
        }
        return;
    }
    const bool laid=s_ctl[0].span!=0;
    S.bottom_pages=laid?1:(n+size-1)/size;
    S.bottom_page=clampi(S.bottom_page,0,S.bottom_pages-1);
    const int first=S.bottom_page*size;
    const int top=LH-S.g.extent[LS_SLIDE_BOTTOM]+edge_px();
    const int left=S.bottom_x, width=S.bottom_w*S.cw;
#ifdef LSSIM_AIR
    if (getenv("LSSIM_LAYOUT")) {
        int split;
        const tui_rect r=ls_tray_slot(tui_rect_make(0,0,S.bottom_w,0),grid,0,1,&split);
        printf("layout-tray %d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",left+r.x*S.cw+(split&15),
               top,r.w*S.cw-(split&15)-(split>>4),grid.key*S.ch,ls_tray_gap(S.cw,S.bottom_w),grid.head*S.ch,
               LH-top,grid.cols,grid.rows,S.bottom_page,S.bottom_pages);
    }
#endif
    if (S.bottom_pages>1 && grid.head) {
        char page[12];
        snprintf(page,sizeof(page),"%d/%d",S.bottom_page+1,S.bottom_pages);
        key(tui_rect_make(left+S.cw,top,width-2*S.cw,S.ch),H_NONE,0,LS_MARK_NONE,page,NULL,false);
    }
    const tui_rect body=tui_rect_make(0,0,S.bottom_w,ls_tray_height(grid));
    for (int i=first,at=0;i<n && i<first+size;i++) {
        const ctl_t *k=&s_ctl[i];
        int split;
        if (laid && at%grid.cols+k->span>grid.cols) at+=grid.cols-at%grid.cols;
        if (at>=size) break;
        const tui_rect cells=ls_tray_slot(body,grid,laid?at:i-first,laid?k->span:1,&split);
        at+=k->span;
        tui_rect box=tui_rect_make(left+cells.x*S.cw+(split&15),
            top+cells.y*S.ch+S.ch/2-3,cells.w*S.cw-(split&15)-(split>>4),(cells.h-1)*S.ch+7);
        if (LH==1232 && LW<LH && box.y+box.h>1203) box.h=1203-box.y;
        char name[24], value[24];
        const int room=(box.w-S.cw)/S.cw;
        cut(name,sizeof(name),k->label,room);
        const char *source=k->dim && (!k->value || !*k->value)?ls_tr("not now"):k->value;
        snprintf(value,sizeof(value),"%s",source && (int)strlen(source)<=room ? source : "");
        part_t *p=key(box,k->dim?H_DIM:k->tk?H_KEY:H_DECK,k->tk?k->tk:k->row,
                      LS_MARK_NONE,name,value,k->on && !k->dim);
#ifdef LSSIM_AIR
        ls_tray_value(k->label,source,p->value,room);
#endif
        p->ch=k->ch;
        p->hue=k->hue&7?k->hue&7:TUI_CYAN;
        p->dim=k->dim;
#ifdef LSSIM_AIR
        if (getenv("LSSIM_LAYOUT")) {
            const int a=strlen(name)*S.cw,b=strlen(value)*S.cw;
            const int y=box.y+(box.h-(b?2:1)*S.ch)/2;
            printf("layout-key {\"kind\":\"tray\",\"box\":[%d,%d,%d,%d],\"labels\":[[%d,%d,%d,%d]",
                   box.x,box.y,box.w,box.h,box.x+(box.w-a)/2,y,a,S.ch);
            if (b) printf(",[%d,%d,%d,%d]",box.x+(box.w-b)/2,y+S.ch,b,S.ch);
            puts("]}");
        }
#endif
    }
}

/* ------------------------------------------------------------ the sides */

static const ls_app_t *last_app(void)
{
    const ls_app_t *now = ls_app_current();
    for (int i = 0; i < RECENTS; i++) if (S.recent[i] && S.recent[i] != now) return S.recent[i];
    return ls_home_recent(now);
}

/* What the right edge will do, for its tab. */
static const ls_app_t *side_words(char *a, size_t na, char *b, size_t nb)
{
    const char *id = ls_home_side();
    const ls_app_t *app = NULL;
    b[0] = 0;
    if (!strcmp(id, LS_SIDE_LAST)) app = last_app();
    else if (id[0] != '@') app = ls_app_by_id(id);
    if (app) snprintf(a, na, "%s", app->name);
    else if (!strcmp(id, LS_SIDE_HOME)) snprintf(a, na, "%s", ls_tr("HOME"));
    else if (!strcmp(id, LS_SIDE_PAGE)) snprintf(a, na, "%s", ls_tr("NEXT PAGE"));
    else if (!strcmp(id, LS_SIDE_OPTIONS)) snprintf(a, na, "%s", ls_tr("OPTIONS"));
    else if (!strcmp(id, LS_SIDE_MUTE)) {
        snprintf(a, na, "%s", ls_tr("SOUND"));
        snprintf(b, nb, "%s", ls_tr(audio_is_muted() ? "ON" : "OFF"));
    } else if (!strcmp(id, LS_SIDE_DARK)) { snprintf(a, na, "%s", ls_tr("SCREEN")); snprintf(b, nb, "%s", ls_tr("OFF")); }
    else if (!strcmp(id, LS_SIDE_LOCK)) { snprintf(a, na, "%s", ls_tr("TOUCH")); snprintf(b, nb, "%s", ls_tr("LOCK")); }
    else snprintf(a, na, "%s", ls_tr("NO APP YET"));
    return app;
}

/* The tab a side edge pulls in: an arrow the way it goes, and its name. */
static void draw_tab(int side)
{
    tui_surface *sf = &S.sf;
    const bool left = side == LS_SLIDE_LEFT;
    const tui_rect r = tui_rect_make(left ? 0 : S.cols - TAB_COLS, 0, TAB_COLS, S.rows);
    const uint8_t hue = HUE[side], ink = TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK);
    char a[24] = "", b[16] = "";
    const ls_app_t *app = NULL;
    if (left) snprintf(a, sizeof(a), "%s", ls_tr("BACK"));
    else app = side_words(a, sizeof(a), b, sizeof(b));
    const int my = r.y + r.h / 2 - 2;
    const tui_rect in = tui_rect_make(r.x, my - 5, r.w, 11);
    if (app && app->icon) ls_icon_draw(sf, in, r.x + (r.w - LS_ICON_COLS) / 2, my - 3, app->icon, TUI_ATTR((app->hue & 7 ? app->hue & 7 : TUI_WHITE) | TUI_BRIGHT, TUI_BLACK));
    else for (int i = 0; i < 4; i++) {
        const int out = left ? 3 + i : r.w - 5 - i;
        for (int k = 0; k < 2; k++) {
            tui_put_char(sf, in, r.x + out + k, my - 1 - i, left ? '/' : '\\', ink);
            tui_put_char(sf, in, r.x + out + k, my + i, left ? '\\' : '/', ink);
        }
    }
    char t[24];
    cut(t, sizeof(t), a, r.w);
    word(in, r.x + (r.w - (int)strlen(t)) / 2, my + 4, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    cut(t, sizeof(t), b, r.w);
    word(in, r.x + (r.w - (int)strlen(t)) / 2, my + 5, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
}

static void side_act(int side)
{
    const char *id = ls_home_side();
    if (side == LS_SLIDE_LEFT) (void)send(LS_TK_ESC, 0);
    else if (!strcmp(id, LS_SIDE_HOME)) ls_tui_screen_show(0);
    else if (!strcmp(id, LS_SIDE_PAGE)) (void)send(LS_TK_TAB, 0);
    else if (!strcmp(id, LS_SIDE_OPTIONS)) (void)send(LS_TK_CHAR, 'o');
    else if (!strcmp(id, LS_SIDE_MUTE)) audio_toggle_mute();
    else if (!strcmp(id, LS_SIDE_DARK)) { ls_lock_now(); display_ctl_set_off(true); }
    else if (!strcmp(id, LS_SIDE_LOCK)) ls_tui_pocket_set(true);
    else {
        const ls_app_t *a = !strcmp(id, LS_SIDE_LAST) ? last_app() : ls_app_by_id(id);
        if (a) ls_app_open_id(a->id);
    }
    ls_anim_cancel();
}

/* The part of the glass, in cells, a side tab covers. */
static tui_rect tab_cells(int side)
{
    return tui_rect_make(side == LS_SLIDE_LEFT ? 0 : S.cols - TAB_COLS, 0, TAB_COLS, S.rows);
}

/* The drop-down hangs from the status bar, where the app leaves it one. */
static bool bar_shows(void)
{
#if defined(LS_SWIPE_TRIAL)
    return ls_tui_bar_is_glass();
#else
    return !ls_tui_screen_is_full();
#endif
}

static bool s_sampler_back;
void ls_slide_sampler_back(bool enabled) { s_sampler_back = enabled; }

static void measure(void)
{
    S.g.side_zone = 0;
    S.g.full = ls_tui_screen_owns_edges();
    S.lip = S.oy + S.ch;
#if defined(LS_SWIPE_TRIAL)
    /* The drop-down, and the apps' keys from below while they are hidden. The
       sides keep what they do today. */
    memset(S.g.extent, 0, sizeof(S.g.extent));
    if (!ls_slide_opts().no_drop) S.g.extent[LS_SLIDE_TOP] = clampi(menu_px(), 0, LH);
    S.g.extent[LS_SLIDE_BOTTOM]=S.g.open==LS_SLIDE_BOTTOM?S.pic.extent:controls_px();
    /* On HOME a finger going right turns back a page, or leaves a folder, wherever it is. */
    if (!ls_slide_opts().no_back && (ls_tui_screen_now() != &ls_scr_home || ls_tui_router_over() || ls_home_deep())) S.g.extent[LS_SLIDE_LEFT] = BACK_PX;
    S.g.side_zone = EDGE_PX;
    S.g.bar = bar_shows() ? S.lip : 0;
    /* Along the panel's rows a sheet moves by two pixels: an odd depth is one it never reaches. */
    for (int i = LS_SLIDE_TOP; i <= LS_SLIDE_LEFT; i++) S.g.extent[i] += S.g.extent[i] & 1;
#else
    for (int i = 0; i < LS_SLIDE_SIDES; i++) {
        if (i == S.g.open) continue;            /* an open sheet keeps its size */
        const tui_rect r = tab_cells(i);
        S.g.extent[i] = i == LS_SLIDE_TOP ? clampi(menu_px(), 0, LH)
                      : i == LS_SLIDE_BOTTOM ? controls_px()
                      : i == LS_SLIDE_LEFT ? S.ox + r.w * S.cw + GRIP
                      : S.w - (S.ox + r.x * S.cw) + GRIP;
    }
    S.g.bar = S.g.open == LS_SLIDE_NONE ? bar_shows() ? S.lip : 0 : S.g.bar;
#endif
    if (s_sampler_back) S.g.extent[LS_SLIDE_LEFT] = 0;
    if (ls_picker_active()) S.g.extent[LS_SLIDE_BOTTOM] = 0;
    const ls_tui_screen_t *screen = ls_tui_screen_now();
    if (screen && screen->name && (!strcmp(screen->name, "RECEIVER") || !strcmp(screen->name, "FALLS") ||
                                  !strcmp(screen->name, "P25") || !strcmp(screen->name, "DMR") ||
                                  !strcmp(screen->name, "ADSB") || !strcmp(screen->name, "RADIO") ||
                                  !strcmp(screen->name, "REC") || !strcmp(screen->name, "SUB-GHZ") ||
                                  !strcmp(screen->name, "METERS") || !strcmp(screen->name, "APP") ||
                                  !strcmp(screen->name, "FOX HUNT") || !strcmp(screen->name, "COMPASS") ||
                                  !strcmp(screen->name, "RF SURVEY") || !strcmp(screen->name, "DRONES") || !strcmp(screen->name, "CELL WATCH"))) {
        S.g.side_zone = 8;
        if (ls_rf_owns_bottom()) S.g.extent[LS_SLIDE_BOTTOM] = 0;
    }
    if (screen && screen->name && !strcmp(screen->name,"MAP")) {
        S.g.side_zone=8;
        S.g.extent[LS_SLIDE_BOTTOM]=0;
    }
}

static uint32_t look_now(void)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < 16; i++) h = (h ^ ls_tui_ink565(i)) * 16777619u;
    return h;
}

/* The ground a side tab lies on, and the grip at its moving edge. */
static void ground(int side)
{
    const int e = S.g.extent[side];
    const bool left = side == LS_SLIDE_LEFT;
    fill_px(S.sheet, left ? 0 : S.w - e, 0, e, S.h, S.pic.clear);
    fill_px(S.sheet, left ? e - 8 : S.w - e + 5, S.h / 2 - 40, 3, 80, ls_tui_ink565(HUE[side] | TUI_BRIGHT));
}

/* The painted rows' black made glass: smoke behind the words, clear elsewhere,
   and a dark rim round every stroke so it reads over any picture. */
static void glaze(int *y0, int *y1)
{
    const uint16_t bg = S.pic.clear, smoke = S.pic.smoke, rim = bg ^ 0x0040;
    const uint32_t bg2 = bg * 0x10001u, smoke2 = smoke * 0x10001u;
    if (*y0 > 0) --*y0;
    if (*y1 < S.h) ++*y1;
    for (int y = *y0; y < *y1; y++) {
        uint16_t *p = S.sheet + (size_t)y * S.w;
        for (int x = 0; x < S.w; x++) if (p[x] == smoke || p[x] == rim) p[x] = bg;
    }
    for (int i = 0; i < S.nsmoke; i++) {
        const tui_rect r = S.smoke[i];
        const int a = S.oy + r.y * S.ch, x0 = S.ox + r.x * S.cw, x1 = x0 + r.w * S.cw;
        for (int y = a < *y0 ? *y0 : a; y < a + r.h * S.ch - 2 && y < *y1; y++) {
            uint16_t *p = S.sheet + (size_t)y * S.w;
            for (int x = x0; x < x1; x++) if (p[x] == bg) p[x] = smoke;
        }
    }
    for (int y = *y0; y < *y1; y++) {
        uint16_t *p = S.sheet + (size_t)y * S.w;
        for (int x = 0; x < S.w; x++) {
            if (!(x & 1) && x + 1 < S.w) {
                const uint32_t v = *(const uint32_t *)(const void *)(p + x);
                if (v == bg2 || v == smoke2) { x++; continue; }
            }
            if (p[x] == bg || p[x] == smoke || p[x] == rim) continue;
            for (int j = y > *y0 ? -1 : 0; j <= (y + 1 < *y1); j++)
                for (int i = x ? -1 : 0; i <= (x + 1 < S.w); i++) {
                    uint16_t *q = p + j * S.w + x + i;
                    if (*q == bg || *q == smoke) *q = rim;
                }
        }
    }
}

/* The strip of the glass `n` px deep from a side's edge, and all but that. */
static tui_rect strip_of(int side, int n)
{
    return side == LS_SLIDE_TOP ? tui_rect_make(0, 0, LW, n) : side == LS_SLIDE_BOTTOM ? tui_rect_make(0, LH - n, LW, n) : tui_rect_make(0, 0, n, LH);
}
#if defined(LS_SWIPE_TRIAL)
static tui_rect rest_of(int side, int n)
{
    return side == LS_SLIDE_TOP ? tui_rect_make(0, n, LW, LH - n) : side == LS_SLIDE_BOTTOM ? tui_rect_make(0, 0, LW, LH - n) : tui_rect_make(n, 0, LW - n, LH);
}
#endif

/* The app behind the sheet, out of focus. */
static bool frost(int side, const uint16_t *app)
{
    if (!S.frost.v || !app) return false;
    ls_sheet_t g;
    ls_sheet_aim(&g, S.pic.glass, S.w, S.h, turned());
    const int e = S.g.extent[side];
    S.frosted = esp_timer_get_time();
    return ls_frost_take(&S.frost, app, S.w, S.h, ls_sheet_panel(&g, strip_of(side, e)), ls_tui_glass565());
}

static void aim_sheet(ls_sheet_t *g)
{
#if defined(LS_SWIPE_TRIAL)
    const tui_rect r = S.pic.sheet_box;
    if (r.w) { ls_sheet_aim(g, S.sheet, r.w, r.h, turned()); return; }
#endif
    ls_sheet_aim(g, S.sheet, S.w, S.h, turned());
}

static tui_rect panel_part(const ls_sheet_t *g, tui_rect r)
{
#if defined(LS_SWIPE_TRIAL)
    if (S.pic.sheet_box.w) return native(r);
#endif
    return ls_sheet_panel(g, r);
}

/* A curtain uncovers its sheet from the glass's edge on: how far in a part begins. */
static int edge_to(int side, int i)
{
    const tui_rect r = s_part[i].r;
    return side == LS_SLIDE_TOP ? r.y : LH - r.y - r.h;
}
static tui_rect band(int side, int from, int to) { return tui_rect_make(0, side == LS_SLIDE_TOP ? from : LH - to, LW, to - from); }
/* The sheet's own ground on r, but not where a part lies: it brings its own. */
static void clear_glass(const ls_sheet_t *g, tui_rect r, int i)
{
    if (r.w <= 0 || r.h <= 0) return;
    for (; i < S.nparts; i++) {
        const tui_rect p = tui_rect_intersect(r, s_part[i].r);
        if (p.w <= 0 || p.h <= 0) continue;
        clear_glass(g, tui_rect_make(r.x, r.y, r.w, p.y - r.y), i + 1);
        clear_glass(g, tui_rect_make(r.x, p.y + p.h, r.w, r.y + r.h - p.y - p.h), i + 1);
        clear_glass(g, tui_rect_make(r.x, p.y, p.x - r.x, p.h), i + 1);
        clear_glass(g, tui_rect_make(p.x + p.w, p.y, r.x + r.w - p.x - p.w, p.h), i + 1);
        return;
    }
#if defined(LS_SWIPE_TRIAL)
    if (S.pic.sheet_box.w && S.lside == LS_SLIDE_BOTTOM) r.y -= LH - S.pic.extent;
#endif
    ls_sheet_fill(g, r, ls_tui_ink565(TUI_BLACK));       /* the app shows between two rows of keys and in the sliders, no more */
}

static void lay(int side)
{
    S.nparts = 0;
    if (side == LS_SLIDE_TOP) lay_top();
    else lay_controls();
}

/* All of a sheet, a band at a time: ls_slide_more draws the next one. */
static void start_sheet(int side)
{
    for (int i = 0; i < S.nparts; i++) {
        const int d = edge_to(side, i);
        int k = i;
        for (; k > 0 && edge_to(side, S.order[k - 1]) > d; k--) S.order[k] = S.order[k - 1];
        S.order[k] = (uint8_t)i;
    }
    S.side = side;
    S.drawn = S.g.extent[side];
    S.next = 0;
    S.ready = 0;
#if defined(LS_SWIPE_TRIAL)
    if (S.direct && side == LS_SLIDE_TOP) S.ready = S.shown;
#endif
}
bool ls_slide_more(void)
{
    const int side = S.side;
    if (side == LS_SLIDE_NONE || !GLASS(side) || S.g.turning || !S.sheet) return false;
    if (S.ready >= S.drawn) return false;
    ls_sheet_t g;
    aim_sheet(&g);
    const int from = S.ready;
    for (; S.next < S.nparts && edge_to(side, S.order[S.next]) <= from; S.next++) {
        const int i = S.order[S.next];
        paint(&g, &s_part[i]);
        s_was[i] = s_part[i];
    }
    const int to = S.next < S.nparts ? clampi(edge_to(side, S.order[S.next]), from + 1, S.drawn) : S.drawn;
    clear_glass(&g, band(side, from, to), 0);
    __atomic_store_n(&S.ready, to, __ATOMIC_RELEASE);
    S.nwas = S.nparts;
#if defined(LS_SWIPE_TRIAL)
    if (to >= S.drawn && S.began) {
        const uint32_t took = (uint32_t)(esp_timer_get_time() - S.began);
        if (took > ls_big_first[3]) ls_big_first[3] = took;
        S.began = 0;
    }
#endif
    return to < S.drawn;
}
/* What a finger, or the way to a target, may have of `pos` so far. */
static int allowed(int pos)
{
    const int most = __atomic_load_n(&S.ready, __ATOMIC_ACQUIRE);
    if (S.pic.push || pos <= most || !GLASS(S.lside)) return pos;
#if defined(LS_SWIPE_TRIAL)
    if ((uint32_t)(pos - most) > ls_big_first[4]) ls_big_first[4] = (uint32_t)(pos - most);
#endif
    return most;
}

/* A top or bottom sheet: the parts that changed, or all of it. */
static bool draw_parts(int side, bool all, int *y0, int *y1)
{
    ls_sheet_t g;
    aim_sheet(&g);
    lay(side);
    if (S.nparts != S.nwas) all = true;
    for (int i = 0; i < S.nparts && !all; i++) all = memcmp(&s_part[i].r, &s_was[i].r, sizeof(tui_rect)) != 0;
    tui_rect did = { 0 };
    if (all) {
        start_sheet(side);
        while (ls_slide_more()) { }
        int from = 0;
#if defined(LS_SWIPE_TRIAL)
        if (S.direct && side == LS_SLIDE_TOP) from = S.shown;
#endif
        did = panel_part(&g, band(side, from, S.drawn));
        *y0 = did.y;
        *y1 = did.y + did.h;
        return did.h > 0;
    }
    for (int i = 0; i < S.nparts; i++) {
        if (!memcmp(&s_part[i], &s_was[i], sizeof(part_t))) continue;
        paint(&g, &s_part[i]);
        s_was[i] = s_part[i];
        const tui_rect r = panel_part(&g, s_part[i].r);
        const int a = did.h && did.y < r.y ? did.y : r.y, b = did.h && did.y + did.h > r.y + r.h ? did.y + did.h : r.y + r.h;
        did = tui_rect_make(0, a, S.w, b - a);
    }
    S.nwas = S.nparts;
    *y0 = did.y;
    *y1 = did.y + did.h;
    return did.h > 0;
}

/* Draw the sheet and say which of the panel's rows changed. */
static bool draw_sheet(int side, int *y0, int *y1)
{
    const uint32_t look = look_now();
    const bool other = S.side != side || S.look != look || S.drawn != S.g.extent[side];
    S.side = side;
    S.look = look;
    S.drawn = S.g.extent[side];
    if (side==LS_SLIDE_BOTTOM) return draw_parts(side,other,y0,y1);
    if (GLASS(side)) {
        /* Not under a finger on a key: the key's light comes first. */
        const bool fresh = S.press < 0 && esp_timer_get_time() - S.frosted > FROST_US && frost(side, S.pic.under);
        if (!fresh || !squat()) return draw_parts(side, other || fresh, y0, y1);
        for (int i = 0; i < S.nwas; i++) if (s_was[i].kind == H_VOLUME || s_was[i].kind == H_BRIGHT) s_was[i].pct = -1;     /* the glass is in those alone */
        return draw_parts(side, other, y0, y1);
    }
    if (other) {
        S.pic.clear = ls_tui_ink565(TUI_BLACK);
        S.pic.smoke = S.pic.clear ^ 0x0020;
        ground(side);
        memset(S.front, 0xFF, (size_t)S.cols * S.rows * sizeof(tui_cell));
    }
    tui_frame_begin(&S.sf);
    S.nparts = S.nsmoke = 0;
    draw_tab(side);
    if (!ls_tui_paint_cells(S.sheet, S.w, S.h, S.back, S.front, tab_cells(side), y0, y1)) return false;
    glaze(y0, y1);
    return true;
}

/* The glass's share of a sheet that is out, redrawn. */
static void refresh(void)
{
    int y0, y1;
    if (S.g.open == LS_SLIDE_NONE || SWELLS(S.g.open) || !draw_sheet(S.g.open, &y0, &y1)) return;
#if defined(LS_SWIPE_TRIAL)
    if (!S.direct)
#endif
        ls_slide_pic_rows(&S.pic, y0, y1);
    ls_panel_fb_present_rows(y0, y1);
}

/* ------------------------------------------------------------- handles */

#if !defined(LS_SWIPE_TRIAL)
/* Add the square panel's margin grips to the frame being composed. */
bool ls_slide_grips(uint16_t *pixels, int *low, int *high)
{
    if (!S.on || S.target >= 0 || S.g.open != LS_SLIDE_NONE || ls_tui_screen_is_full())
        return false;
    bool changed = false;
    static const struct { int8_t x, y; } AT[LS_SLIDE_SIDES] = { {0, 1}, {0, -4}, {4, 0}, {-8, 0} };
    for (int i = 0; i < LS_SLIDE_SIDES; i++) {
        if (i == LS_SLIDE_BOTTOM) continue;
        const bool flat = i < LS_SLIDE_LEFT;
        const int w = flat ? 80 : 4, h = flat ? 3 : 80;
        const int in = S.ox < 8 ? 4 : 0;         /* square glass: its text begins closer to the edge */
        const int x = flat ? S.w / 2 - 40 : AT[i].x < 0 ? S.w + AT[i].x + in : AT[i].x - in;
        const int y = !flat ? S.h / 2 - 40 : AT[i].y < 0 ? S.h + AT[i].y : AT[i].y;
        /* HOME turns pages from anywhere: no bars at its sides. */
        const uint16_t c = ls_tui_ink565(!flat && S.g.pager ? TUI_BLACK : HUE[i] | TUI_BRIGHT);
        const uint16_t *px = pixels + (size_t)y * S.w + x;
        if (px[0] == c && px[w - 1] == c) continue;
        fill_px(pixels, x, y, w, h, c);
        if (y < *low) *low = y;
        if (y + h - 1 > *high) *high = y + h - 1;
        changed = true;
    }
    return changed;
}
#endif

/* ------------------------------------------------------------- moving */

static void glass_rows(int y0, int y1)
{
    ls_slide_pic_rows(&S.pic, y0, y1);
    ls_panel_fb_present_rows(y0, y1);
#if defined(LS_SWIPE_TRIAL)
    ls_big_drew();
#endif
}

/* The bars: grey while letting go would leave things as they are, lit where it
   goes back, or where the sheet is coming or stays. A hump of them keeps to
   the finger along the edge. */
static void bar_ink(void)
{
    if (S.g.state == LS_SG_DRAG) S.far = ls_sg_far(&S.g);
    else if (S.pic.hem && S.target >= 0) S.far = S.target > 0;
    S.pic.swell_ground = ls_tui_ink565(TUI_BLACK);
    S.pic.swell_bar=ls_tui_ink565(ls_slide_bar_colour(HUE[S.lside],S.far,false));
    S.pic.swell_tip=ls_tui_ink565(ls_slide_bar_colour(HUE[S.lside],S.far,true));
    if (S.pic.hem && S.g.state == LS_SG_DRAG) {
#if defined(LS_SWIPE_TRIAL)
        const tui_rect at=native(tui_rect_make(clampi(S.g.x,0,LW-1),0,1,1));
        S.pic.hem_at=S.pic.side>=LS_SLIDE_LEFT?at.y:at.x;
#else
        S.pic.hem_at=clampi(S.g.x,0,LW-1);
#endif
    }
}

static void place(int pos)
{
    /* With no more of it out than the bar, it is the bar. */
    if (!S.pic.push && pos <= S.shown) pos = 0;
    if (S.pic.swell || S.pic.hem) bar_ink();
#if defined(LS_SWIPE_TRIAL)
    if (S.direct) { S.pic.pos = pos; return; }
    ls_big_place(&S.pic, pos);
#else
    int y0, y1;
    if (ls_slide_pic_move(&S.pic, pos, &y0, &y1)) ls_panel_fb_present_rows(y0, y1);
#endif
}

/* ---------------------------------------------------------- the pictures */

#if defined(LS_SWIPE_TRIAL)
static size_t picture_room(size_t need)
{
    /* A whole step of the heap's size classes (32 to each power of two), or a
       block given back is not found when the same is asked for again. */
    size_t step = 1;
    while (step * 64 <= need) step *= 2;
    return (need + step - 1) / step * step;
}

/* HOME's pages follow the finger. Release their pictures before an app opens. */
static bool pictures(int have)
{
    const size_t room = picture_room((size_t)S.w * S.h * sizeof(uint16_t) + 128);
    int got = 0;
    while (got < have && (S.lent[got] || (S.lent[got] = ls_mem_plain(heap_caps_malloc(room, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))))) got++;
    const bool all = got == have;
    if (!all) got = 0;                          /* without all three, use a strip for HOME too */
    ls_big_copy_wait();
    for (int i = got; i < 3; i++) { heap_caps_free(S.lent[i]); S.lent[i] = NULL; }
    uint16_t *at[3];                             /* whole cache lines: the copy engine writes them */
    for (int i = 0; i < 3; i++) at[i] = S.lent[i] ? (uint16_t *)(((uintptr_t)S.lent[i] + 127) & ~(uintptr_t)127) : NULL;
    uint16_t *const page[2] = { S.page[0].cells && at[2] ? at[1] : NULL, S.page[1].cells ? at[2] : NULL };
    if (S.under == at[0] && S.sheet == at[1] && S.page[0].px == page[0] && S.page[1].px == page[1]) return all;
    S.pic.under = S.under = at[0];
    S.pic.sheet = S.sheet = at[1];
    for (int i = 0; i < 2; i++) { S.page[i].px = page[i]; S.page[i].look = 0; }      /* a sheet and a page are never out at once */
    S.side = LS_SLIDE_NONE;
    return all;
}

static void release_strip(void)
{
    heap_caps_free(S.strip);
    S.strip = NULL;
    if (!S.lent[1]) S.sheet = NULL;
    S.pic.sheet = S.sheet;
    S.pic.under = S.under;
    S.pic.sheet_box = (tui_rect){0};
    S.pic.fixed_under = S.direct = false;
}

static uint16_t *app_frame(void)
{
    return (uint16_t *)S.pic.under;
}

/* Let the bottom drag flip completed frames. It needs its own app picture
   while both panel buffers are in use. Other sheets can borrow the spare. */
static void sheet_storage(int side)
{
    release_strip();
    if (S.sheet) return;
    S.pic.under = ls_panel_fb_spare();
    S.pic.fixed_under = S.pic.under != NULL;
    if (S.pic.fixed_under && GLASS(side)) {
        const tui_rect r = native(strip_of(side, S.g.extent[side]));
        const size_t bytes = (size_t)r.w * r.h * sizeof(uint16_t);
        if (side == LS_SLIDE_BOTTOM && ls_big_mode.flip) {
            const size_t words = (size_t)S.w * S.h;
            const size_t room = picture_room(words * sizeof(uint16_t) + bytes + 127);
            S.strip = ls_mem_plain(heap_caps_malloc(room, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (S.strip) {
                uint16_t *under = (uint16_t *)(((uintptr_t)S.strip + 127) & ~(uintptr_t)127);
                S.pic.under = under;
                S.sheet = under + words;
                S.pic.fixed_under = false;
            }
        }
        if (!S.strip) {
            S.strip = ls_mem_plain(heap_caps_malloc(picture_room(bytes), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            S.sheet = S.strip;
        }
        if (S.strip) {
            S.pic.sheet_box = r;
            return;
        }
    }
    S.direct = GLASS(side) || !S.pic.fixed_under;
    if (S.direct) S.sheet = S.pic.glass;
}

static tui_rect direct_rect(void)
{
    return native(band(S.lside, S.lside == LS_SLIDE_TOP ? S.shown : 0, S.pic.extent));
}

/* The app keeps drawing in the spare when there is one. Copy only the parts
   outside the opaque sheet, even for partial updates of the app's frame. */
static void direct_rows(int y0, int y1)
{
    if (S.pic.under) {
        const tui_rect r = direct_rect();
        for (int y = y0; y < y1; y++) {
            uint16_t *out = S.pic.glass + (size_t)y * S.w;
            const uint16_t *in = S.pic.under + (size_t)y * S.w;
            if (y < r.y || y >= r.y + r.h) memcpy(out, in, (size_t)S.w * 2);
            else {
                memcpy(out, in, (size_t)r.x * 2);
                const int x = r.x + r.w;
                memcpy(out + x, in + x, (size_t)(S.w - x) * 2);
            }
        }
    } else {
        S.side = LS_SLIDE_NONE;       /* redraw the overlay after the app's frame */
    }
    ls_panel_fb_present_rows(y0, y1);
}

/* Another screen is about to open: out of its way at once. */
static void moving(const ls_tui_screen_t *to)
{
    if (!S.on) return;
    /* HOME draws behind the drop-down while it closes. App keys belong to
       the screen being left, so a bottom sheet closes before the switch. */
    if (to == &ls_scr_home && S.g.open != LS_SLIDE_BOTTOM && (S.target < 0 || S.lside != LS_SLIDE_BOTTOM)) return;
    if (S.target >= 0 || S.g.open != LS_SLIDE_NONE) {
        place(0);
        S.target = -1;
        arrived();
    }
    if (to != &ls_scr_home) (void)pictures(0);
}
#endif

/* ---------------------------------------------------------- HOME's pages */

static bool pager_now(void)
{
    return !ls_slide_opts().no_pages && S.back && S.front && S.page[0].px && S.page[1].px &&
           ls_tui_screen_now() == &ls_scr_home && !S.g.full && !ls_tui_router_over() && ls_home_turns();
}

#if defined(LS_SWIPE_TRIAL)
#define PAGE_CELLS(i) S.page[i].win
#define PAGE_KEEPS(i) (i)                        /* page 0 is drawn over the sheet's picture */
#else
#define PAGE_CELLS(i) all
#define PAGE_KEEPS(i) 1
#endif
static uint32_t page_look(void)
{
    uint32_t h = look_now() ^ ls_home_look();
#if !defined(LS_SWIPE_TRIAL)
    for (const char *c = ls_tui_status_clock(); c && *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
#endif
    return h ? h : 1;
}

/* Have the pages either side ready, `most` of them now; the rest next time.
   Drawing one leaves its keys in the hit tables, so HOME is drawn again. */
static void pages_ready(int most)
{
    const uint32_t look = page_look();
    bool drew = false;
    for (int i = 0; i < 2 && most > 0; i++) {
        if (S.page[i].look == look) continue;
        const tui_rect all = tui_rect_make(0, 0, S.cols, S.rows);
        const int side = S.side;
        S.page[i].there = ls_home_peek(i ? 1 : -1, &S.sf, &S.page[i].titled);
        S.page[i].look = look;
        if (!S.page[i].there) continue;
#if defined(LS_SWIPE_TRIAL)
        S.page[i].win = tui_rect_intersect(join(ls_home_window(), ls_home_peeked()), all);
        const tui_rect p = cells_px(S.page[i].win);
        ls_big_copy(S.page[i].px, S.pic.glass, p.x, p.y, p.x, p.y, p.w, p.h);     /* the margins */
#else
        memcpy(S.page[i].px, S.pic.glass, (size_t)S.w * S.h * sizeof(uint16_t));    /* the margins, and the bar's ends */
#endif
        memset(S.page[i].cells, 0xFF, (size_t)S.cols * S.rows * sizeof(tui_cell));
        int y0, y1;
        (void)ls_tui_paint_cells(S.page[i].px, S.w, S.h, S.back, S.page[i].cells, PAGE_CELLS(i), &y0, &y1);
        S.side = PAGE_KEEPS(i) ? side : LS_SLIDE_NONE;
        drew = true;
        most--;
    }
    if (drew) ls_tui_router_page(&S.sf);
}

#if defined(LS_SWIPE_TRIAL)
static int64_t s_step;
static void step_is(int i)
{
    const int64_t now = esp_timer_get_time();
    if (i >= 0 && now - s_step > ls_big_first[i]) ls_big_first[i] = (uint32_t)(now - s_step);
    s_step = now;
}
#else
#define step_is(i) ((void)0)
#endif

static void prepare(int side)
{
    step_is(-1);
    S.began = esp_timer_get_time();
    S.g.turning = false;
    S.pic.push = false;
#if defined(LS_SWIPE_TRIAL)
    sheet_storage(side);
#endif
    S.pic.sheet = S.sheet;
    S.shown = S.g.bar = side == LS_SLIDE_TOP && bar_shows() ? S.lip : 0;
    S.far = false;
#if defined(LS_SWIPE_TRIAL)
    S.page[0].look = 0;                          /* its picture is this one's room */
    const tui_rect u = native(strip_of(side, SWELLS(side) ? SWELL_PX : clampi(S.g.extent[side] + PAST, 0, LH)));
    if (!S.direct) ls_big_copy_go(app_frame(), S.pic.glass, u.x, u.y, u.x, u.y, u.w, u.h);
#else
    memcpy(S.under, S.pic.glass, (size_t)S.w * S.h * sizeof(uint16_t));
#endif
    S.press = -1;
    S.side = LS_SLIDE_NONE;                      /* the app behind it is another picture now */
    S.pic.see = !GLASS(side);
    S.lside = side;
    S.pic.side = native_side(side);
    S.pic.extent = S.g.extent[side];
    S.pic.pos = 0;
    step_is(0);
    S.pic.hem = GLASS(side) ? s_hem : NULL;
    S.pic.fringe = fringe();
    if (side == LS_SLIDE_BOTTOM) S.bottom_page=0;
    S.pic.shadow = 0;
    S.pic.top = S.shown ? S.lip : 0;
    S.pic.hem_step = S.cw;                       /* the panel's own way along the edge may be the reader's backwards */
    S.pic.hem_from = turned() == 1 ? LW - col0() - (cols_of() + 1) * S.cw : col0() - S.cw;
    S.pic.hem_at = (S.pic.side >= LS_SLIDE_LEFT ? S.h : S.w) / 2;
    if (S.pic.hem) ls_slide_hem(&S.pic, &S.pic.hem[1], 0);
#if defined(LS_SWIPE_TRIAL)
    S.pic.swell = SWELLS(side) ? SWELL_PX : 0;
    if (S.direct) return;
    if (S.pic.swell) {
        const tui_rect at = native(tui_rect_make(0, S.g.y0, 1, 1));
        S.pic.swell_at = S.pic.side >= LS_SLIDE_LEFT ? at.y : at.x;
        S.pic.swell_half = SWELL_HALF;
        S.pic.see = false;
        S.nparts = 0;
        ls_big_begin(&S.pic, tui_rect_make(0, 0, 0, 0), false);
        return;
    }
#endif
    if (S.pic.see) {
        int y0, y1;
        (void)draw_sheet(side, &y0, &y1);
        return;
    }
    if (side == LS_SLIDE_TOP) (void)frost(side,S.pic.glass);
    step_is(1);
#if defined(LS_SWIPE_TRIAL)
    ls_big_begin(&S.pic, tui_rect_make(0, 0, 0, 0), false);
    step_is(0);
#endif
    lay(side);
    S.look = look_now();
    start_sheet(side);
    (void)ls_slide_more();
    step_is(2);
}

static bool open_bottom_options(bool only)
{
    const int n=collect();
    const char fallback=n ? 0 : bottom_options();
    if (only && n!=1 && !fallback) return false;
    int index=0;
    while (index<n && strcasecmp(s_ctl[index].label,"OPTIONS")) index++;
    if (index==n && !fallback) return false;

    const ctl_t option=s_ctl[index];
    place(0);
    S.target=-1;
    arrived();
    if (fallback) send(LS_TK_CHAR,fallback);
    else if (option.tk) send(option.tk,option.ch);
    else ls_tui_router_deck(option.row);
    return true;
}

static void arrived(void)
{
    S.press = -1;
    if (S.pic.pos && S.lside==LS_SLIDE_BOTTOM && open_bottom_options(true)) return;
    if (S.pic.pos && S.lside==LS_SLIDE_BOTTOM) ls_tui_shell_handle(false);
#if defined(LS_SWIPE_TRIAL)
    ls_big_end(&S.pic);
    if (S.direct) {
        if (S.pic.pos && GLASS(S.lside)) {
            const uint16_t *app = S.pic.under;
            if (app) ls_big_copy(app_frame(), S.pic.glass, 0, 0, 0, 0, S.w, S.h);
            (void)frost(S.lside, app ? app : S.pic.glass);
            S.g.open = S.lside;
            ls_tui_set_target(app ? app_frame() : S.pic.glass, direct_rows);
            refresh();
            return;
        }
        if (S.g.open != LS_SLIDE_NONE) {
            if (S.pic.under) {
                const tui_rect r = direct_rect();
                ls_big_copy(S.pic.glass, S.pic.under, r.x, r.y, r.x, r.y, r.w, r.h);
                ls_panel_fb_present_rows(r.y, r.y + r.h);
            } else ls_tui_invalidate();
        }
        S.g.open = LS_SLIDE_NONE;
        ls_tui_set_target(NULL, NULL);
        release_strip();
        if (S.pic.pos) { S.pic.pos = 0; side_act(S.lside); }
        return;
    }
    if (S.pic.push) {
        const int k = S.lside == LS_SLIDE_RIGHT;
        if (S.pic.pos && ls_home_turn(k ? 1 : -1)) ls_tui_front_set_rect(S.page[k].cells, S.page[k].win);
        S.pic.push = false;
        S.pic.pos = 0;
        S.g.open = LS_SLIDE_NONE;
        return;
    }
#endif
    if (S.pic.push) {                            /* the page on the glass is HOME's now */
        const int i = S.lside == LS_SLIDE_RIGHT;
        if (S.pic.pos) {                         /* the rows that stayed: its title and its mark */
            const int head = S.pic.head, foot = S.pic.foot;
            S.pic.head = S.pic.foot = 0;
            glass_rows(0, head);
            glass_rows(S.h - foot, S.h);
        }
        if (S.pic.pos && ls_home_turn(i ? 1 : -1)) ls_tui_front_set(S.page[i].cells);
        S.pic.push = false;
        S.pic.pos = 0;
        S.g.open = LS_SLIDE_NONE;
        return;
    }
    if (S.pic.pos) {
        S.g.open = S.lside;
#if defined(LS_SWIPE_TRIAL)
        /* The app draws in `under` now: the rest of it, past the sheet. */
        const tui_rect u = native(rest_of(S.lside, S.pic.swell ? S.pic.swell : clampi(S.pic.extent + PAST, 0, LH)));
        ls_big_copy(app_frame(), S.pic.glass, u.x, u.y, u.x, u.y, u.w, u.h);
        ls_tui_set_target(app_frame(), glass_rows);
#else
        ls_tui_set_target(S.under, glass_rows);
#endif
        if (S.lside >= LS_SLIDE_LEFT) {       /* a tab: do it, and out of the way */
            side_act(S.lside);
            S.shut_next = true;
        }
    } else {
        S.g.open = LS_SLIDE_NONE;
        ls_tui_set_target(NULL, NULL);
#if defined(LS_SWIPE_TRIAL)
        release_strip();
#endif
    }
}

void ls_slide_go(int side)
{
    if (!S.on) return;
    if (S.target >= 0) { while (S.target && ls_slide_more()) { } place(S.target); S.target = -1; arrived(); }
    if (side == S.g.open) return;
    if (S.g.open != LS_SLIDE_NONE) {
        S.target = 0;
        if (side == LS_SLIDE_NONE) return;
        place(0);
        S.target = -1;
        arrived();
    }
    if (side < 0 || side >= LS_SLIDE_SIDES) return;
    measure();
    if (!S.g.extent[side]) return;
    prepare(side);
    S.target = S.pic.extent;
}

/* These three are the touch task's, while the UI task leaves the sheet to it:
   they copy pixels and touch no cell, app or setting. */
ls_sg_t ls_slide_follow(int x, int y, int64_t us)
{
    const bool waiting = S.g.state == LS_SG_WAIT;
    upright(&x, &y);
    const ls_sg_t now = ls_sg_move(&S.g, x, y, us);
    if (waiting && now == LS_SG_DRAG && S.g.turning) {      /* which page it is, now */
        S.pic.push = true;
        S.pic.swell = 0;
        S.pic.hem = NULL;
        S.lside = S.g.side;
        S.pic.side = native_side(S.g.side);
        S.pic.sheet = S.page[S.g.side == LS_SLIDE_RIGHT].px;
        S.pic.extent = S.g.extent[S.g.side];
        S.pic.pos = 0;
        /* The status bar stays, a title both pages have, and the row of marks. */
        S.pic.head = S.oy + S.ch * (S.page[S.g.side == LS_SLIDE_RIGHT].titled ? 2 : 1);
        S.pic.foot = S.h - S.oy - (S.rows - 1) * S.ch;
#if defined(LS_SWIPE_TRIAL)
        ls_big_begin(&S.pic, s_turn[S.g.side == LS_SLIDE_RIGHT], true);
#endif
    }
    const int to = allowed(S.g.pos);
    if (now == LS_SG_DRAG && to != S.pic.pos
#if defined(LS_SWIPE_TRIAL)
        && !S.direct
#endif
    ) {
        place(to);
        ls_slide_ring_add(&s_lag, esp_timer_get_time() - us);
    }
    return now;
}
/* Where a let-go slide goes. A tab acts at once from where it is. */
static int aim(ls_sg_t r)
{
    return r != LS_SG_OPEN ? 0 : !S.pic.push && S.lside >= LS_SLIDE_LEFT ? (S.pic.pos ? S.pic.pos : 2) : S.pic.extent;
}
bool ls_slide_lift(int64_t us)
{
    if (S.g.state != LS_SG_DRAG) return false;
    S.target = aim(ls_sg_up(&S.g, us));
    return true;
}
bool ls_slide_glide(void)
{
    if (S.target < 0 || S.pic.pos == S.target) return false;
#if defined(LS_SWIPE_TRIAL)
    if (S.direct) return false;                  /* only the UI task paints directly */
    ls_big_sample(0);
#endif
    static const uint8_t PACE[] = { 1, 2, 0 };
    const int to = allowed(S.target), was = S.pic.pos, bar = S.pic.push ? 0 : S.shown;
    if (to != was) {
        place(ls_sg_glide(was > bar ? was : bar, to > bar ? to : bar, PACE[S.opt.pace]));
#if defined(LS_SWIPE_TRIAL)
        if (S.g.open != LS_SLIDE_NONE) ls_big_look(&S.pic);      /* all of the app is in `under` by now */
#endif
    }
    /* As near as it gets is there: never wait for a pixel that will not come. */
    return S.pic.pos != S.target && (to != S.target || S.pic.pos != was);
}

bool ls_slide_step(void)
{
    if (S.target < 0) return false;
#if defined(LS_SWIPE_TRIAL)
    if (S.direct) place(S.target);
#endif
    if (S.target > 0) (void)ls_slide_more();
    if (ls_slide_glide()) return true;
    S.target = -1;
    arrived();
    return S.target >= 0;
}

/* ------------------------------------------------------------- finger */

/* The part a finger is on, the air round it included; a line of words is none. */
static int hit_at(int x, int y)
{
    for (int i = 0; i < S.nparts; i++) {
        const tui_rect r = s_part[i].r;
        if (s_part[i].kind == H_NONE || s_part[i].kind == H_DIM) continue;
        if (S.lside==LS_SLIDE_BOTTOM) {
            if (tui_rect_contains(r,x,y)) return i;
            continue;
        }
        if (x >= r.x - GAP / 2 && x < r.x + r.w + GAP / 2 && y >= r.y - GAP / 2 && y < r.y + r.h + GAP / 2) return i;
    }
    return -1;
}
static bool is_fader(int i) { return i >= 0 && i < S.nparts && (s_part[i].kind == H_VOLUME || s_part[i].kind == H_BRIGHT); }

static bool on_sheet(int x, int y)
{
    const int e = S.pic.pos;
    switch (S.lside) {
    case LS_SLIDE_TOP:    return y < e;
    case LS_SLIDE_BOTTOM: return y >= LH - e;
    case LS_SLIDE_LEFT:   return x < e;
    default:              return x >= LW - e;
    }
}

/* A fader goes as far as the finger does, from the level it had: laying a
   finger on it, or brushing it, changes nothing. */
static void fade(int i, bool done)
{
    const part_t *p = &s_part[i];
    const int d = S.g.y0 - S.g.y, slip = 6;
    if (!S.moved && abs(d) <= slip) return;
    S.moved = true;
    const int pct = clampi(S.from + (d > 0 ? d - slip : d + slip) * 100 / (p->r.h * 4 / 5), 0, 100);
    if (p->kind == H_VOLUME) {
        if (done) audio_volume_set(pct);
        else if (pct != audio_volume_get()) audio_volume_preview(pct);
    } else {
        const int v = pct < 5 ? 5 : pct;          /* never a screen too dark to find */
        if (done) display_ctl_set_user(v);
        else if (v != display_ctl_get_user()) display_ctl_preview_user(v);
    }
}

static void act(const part_t *h)
{
    const ls_tui_screen_t *was = ls_tui_screen_now();
    switch (h->kind) {
    case H_DECK: (void)ls_tui_router_deck(h->a); break;
    case H_KEY: {
        const bool over = ls_tui_router_over();
        const bool took = send((ls_tk_t)h->a, h->ch);
        if (!took && !over && h->ch >= 'a' && h->ch <= 'z') {     /* a dead key says so */
            if (S.no_key_on != was || esp_timer_get_time() - S.no_key_us > 4000000) S.no_key = 0;
            S.no_key_on = was;
            S.no_key |= 1u << (h->ch - 'a');
            S.no_key_us = esp_timer_get_time();
        }
        if (h->a == LS_TK_F10 && S.g.open == LS_SLIDE_TOP) S.shut_next = true;
        break;
    }
    case H_GO:
        ls_tui_screen_show(h->a);
        ls_anim_cancel();
        S.shut_next = S.g.open != LS_SLIDE_NONE;  /* over the new screen, not the old */
        return;
    case H_SIDE:
        ls_home_side_choose();
        S.shut_next = true;
        return;
    case H_MUTE: audio_toggle_mute(); break;
    case H_ROTATE: settings_set_auto_rotate(!settings_get_auto_rotate()); break;
    case H_THEME: ls_tui_set_theme(ls_tui_theme_next(ls_tui_get_theme())); break;
    case H_ANTENNA: antenna_swap(); break;
    case H_LOCK: ls_slide_go(LS_SLIDE_NONE); ls_tui_pocket_set(true); return;
    case H_DARK: ls_slide_go(LS_SLIDE_NONE); ls_lock_now(); display_ctl_set_off(true); return;
    default: break;
    }
    /* A key that opened a list, a keypad or another screen: get out of its
       way. The arrows and the volume stay for the next press. */
    if (S.g.open != LS_SLIDE_TOP && (ls_tui_screen_now() != was || (S.g.open == LS_SLIDE_BOTTOM && ls_tui_router_over()))) S.shut_next = true;
}

bool ls_slide_down(int x, int y, int64_t us)
{
    if (!S.on || (S.g.open == LS_SLIDE_NONE && (ls_tui_locked() || ls_tui_pocket_locked()))) return false;
    upright(&x, &y);
    if (S.target >= 0) { while (S.target && ls_slide_more()) { } place(S.target); S.target = -1; arrived(); }     /* caught mid-way */
    S.g.full = ls_tui_screen_owns_edges();
    S.g.pager = false;
    if (S.g.open == LS_SLIDE_NONE) {
        S.g.pager = pager_now();
        measure();
#if defined(LS_SWIPE_TRIAL)
        if (S.g.pager) {                         /* on the tiles or beside them, not on QUICK or the bar */
            const tui_rect c = ls_home_window();
            const int py = S.oy + c.y * S.ch;
            S.g.pager = y >= py && y < py + c.h * S.ch;
        }
#endif
        if (!S.g.pager && ls_sg_edge(&S.g, x, y) == LS_SLIDE_NONE) return false;
    }
    if (!ls_sg_down(&S.g, x, y, us)) return false;
    if (S.g.turning) {
        pages_ready(2);
#if defined(LS_SWIPE_TRIAL)
        tui_rect c = tui_rect_make(0, 0, 0, 0);
        for (int i = 0; i < 2; i++) {
            if (S.page[i].there) c = join(c, S.page[i].win);
            s_turn[i] = S.page[i].there ? cells_px(S.page[i].win) : tui_rect_make(0, 0, 0, 0);
            S.g.extent[LS_SLIDE_LEFT + i] = ls_tui_turned(NULL, NULL) ? s_turn[i].h : s_turn[i].w;
        }
        c = cells_px(c);
        ls_big_copy_go(S.under, S.pic.glass, c.x, c.y, c.x, c.y, c.w, c.h);
        ls_big_ahead(&S.pic);
#else
        for (int i = 0; i < 2; i++) S.g.extent[LS_SLIDE_LEFT + i] = S.page[i].there ? S.w : 0;
        memcpy(S.under, S.pic.glass, (size_t)S.w * S.h * sizeof(uint16_t));
#endif
        return true;
    }
    if (!S.g.closing) { prepare(S.g.side); return true; }
    S.press = on_sheet(x, y) ? hit_at(x, y) : -1;
    if (is_fader(S.press)) {
        S.from = s_part[S.press].pct;
        S.moved = false;
        ls_sg_hold(&S.g);
    }
    if (S.press >= 0) refresh();                 /* lit before the finger lifts */
#if defined(LS_SWIPE_TRIAL)
    if (!S.direct) ls_big_begin(&S.pic, tui_rect_make(0, 0, 0, 0), false);
#endif
    return true;
}

ls_sg_t ls_slide_move(int x, int y, int64_t us)
{
    const ls_sg_t now = ls_slide_follow(x, y, us);
    if (now == LS_SG_APP && !S.g.closing) arrived();
    else if (now == LS_SG_DRAG) S.press = -1;
    else if (now == LS_SG_SHEET) {
        const int k = S.press;
        if (is_fader(k)) {
            fade(k, false);
            refresh();
        } else if (k >= 0) { S.press = -1; refresh(); }
    }
    return now;
}

ls_sg_t ls_slide_up(int64_t us)
{
    const bool closing = S.g.closing;
    if (S.g.state == LS_SG_DRAG) while (ls_slide_more()) { }
    const ls_sg_t r = ls_sg_up(&S.g, us);
    if (r == LS_SG_OPEN || r == LS_SG_SHUT) {
        S.press = -1;
        S.target = aim(r);
        if (S.pic.pos == S.target) { S.target = -1; arrived(); }
        return r;
    }
    if (!closing) {
        arrived();
        return LS_SG_APP;
    }
    const int k = S.press;
    S.press = -1;
    if (r==LS_SG_SHEET && S.g.open==LS_SLIDE_BOTTOM) {
        const int dx=S.g.x-S.g.x0, dy=S.g.y-S.g.y0;
        if (abs(dx)>=14 && abs(dx)>abs(dy) && S.g.y0>=LH-S.pic.extent) {
            if (dx<0 && S.bottom_page==S.bottom_pages-1 && open_bottom_options(false))
                return r;
            S.bottom_page=clampi(S.bottom_page+(dx<0?1:-1),0,S.bottom_pages-1);
            refresh();
        }
        return r;
    }
    if (r == LS_SG_SHEET) {
        if (is_fader(k)) fade(k, true);
        refresh();
        return r;
    }
    if (S.g.open==LS_SLIDE_BOTTOM &&
        (S.g.y0<LH-S.pic.extent+edge_px()+S.bottom_grid.head*S.ch || S.g.y0>=LH-8)) {
        S.target=0;
        return LS_SG_SHUT;
    }
    if (k < 0 || k >= S.nparts) {                /* the grip, or past the sheet */
        const int e = S.pic.pos, x = S.g.x0, y = S.g.y0;
        const int in = S.lside == LS_SLIDE_TOP ? e - y : S.lside == LS_SLIDE_BOTTOM ? y - (LH - e)
                     : S.lside == LS_SLIDE_LEFT ? e - x : x - (LW - e);
        if (S.pic.hem ? in <= fringe() || (S.lside == LS_SLIDE_TOP && y < S.lip) : in < LIP + 4) S.target = 0;
        return LS_SG_SHUT;
    }
    const part_t was = s_part[k];
    if (S.g.open==LS_SLIDE_BOTTOM && !strcasecmp(was.label,"OPTIONS") && open_bottom_options(false))
        return LS_SG_TAP;
    act(&was);
    S.frosted = esp_timer_get_time();            /* its answer now, the app behind it later */
    refresh();
    return LS_SG_TAP;
}

/* ------------------------------------------------------------- life */

void ls_slide_tick(void)
{
#if defined(LS_SWIPE_TRIAL)
    static int64_t retry_at;
    if (!ls_slide_wanted && S.on && S.target < 0 && S.g.open == LS_SLIDE_NONE) ls_slide_stop();
    if (ls_slide_wanted && !S.on) {
        const int64_t now = esp_timer_get_time();
        if (now >= retry_at && !ls_slide_start()) retry_at = now + 2000000;
    }
#endif
    if (!S.on) return;
    const ls_app_t *now = ls_app_current();
    if (now && now->screen != NULL && now != S.recent[0] && strcmp(now->id, "home")) {
        int i = 1;
        while (i < RECENTS && S.recent[i] && S.recent[i] != now) i++;
        for (; i > 0; i--) S.recent[i] = S.recent[i - 1];
        S.recent[0] = now;
    }
    /* The bottom sheet holds one app's keys: another app coming up under it
       (an alert, the console) takes it down. */
    static const ls_app_t *under;
    if (S.g.open == LS_SLIDE_BOTTOM && under && now != under) S.shut_next = true;
    under = now;
    if (S.target >= 0) return;                    /* on its way: the settle has it */
    if (S.g.open == LS_SLIDE_NONE) {
        S.shut_next = false;
#if defined(LS_SWIPE_TRIAL)
        /* HOME's page buffers are available only while HOME is on screen. */
        if (ls_tui_screen_now() != &ls_scr_home) (void)pictures(0);
        else if (S.back && S.front && !S.lent[2] && esp_timer_get_time() >= S.ask_again && !pictures(3))
            S.ask_again = esp_timer_get_time() + 2000000;
#endif
        choices();
        S.g.full = ls_tui_screen_owns_edges();
        S.g.pager = pager_now();
        if (S.g.pager) pages_ready(1);
        measure();
        ls_tui_shell_handle(!ls_tui_screen_is_full() && S.g.extent[LS_SLIDE_BOTTOM] > 0);
        return;
    }
    if (ls_tui_locked() || ls_tui_pocket_locked() || S.shut_next ||
        (S.g.open == LS_SLIDE_BOTTOM && !collect())) {

        S.shut_next = false;
        ls_slide_go(LS_SLIDE_NONE);
        return;
    }
    refresh();
}

#define PICTURE() ls_mem_plain(heap_caps_malloc((size_t)S.w * S.h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
bool ls_slide_start(void)
{
    ls_panel_fb_t fb;
    ls_slide_stop();
#if defined(LS_SWIPE_TRIAL)
    if (!ls_slide_wanted) return true;
    const ls_slide_opts_t o = ls_slide_opts();
    ls_tui_screen_hide_tabs(S.tabs_off = !o.show_tabs && !o.no_drop);
    if (!ls_big_start()) return false;
#endif
    if (!ls_panel_fb(&fb) || !fb.pixels) return false;
    S.w = fb.width;
    S.h = fb.height;
    const int had = S.cols * S.rows;
    ls_tui_geometry(&S.cols, &S.rows, &S.cw, &S.ch);
    ls_tui_inset(&S.ox, &S.oy);
    const bool square = S.w == S.h;
    if (S.cols < (square ? 31 : 34) || S.rows < (square ? 17 : 18)) return false;
#if !defined(LS_SWIPE_TRIAL)
    if (!S.under) S.under = PICTURE();
    if (!S.sheet) S.sheet = PICTURE();
#endif
    if (!S.back || !S.front || had != S.cols * S.rows) {
        heap_caps_free(S.back);
        heap_caps_free(S.front);
        S.back = ls_mem_plain(heap_caps_calloc((size_t)S.cols * S.rows, sizeof(tui_cell), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        S.front = ls_mem_plain(heap_caps_calloc((size_t)S.cols * S.rows, sizeof(tui_cell), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        for (int i = 0; i < 2; i++) {
            heap_caps_free(S.page[i].cells);
            S.page[i].cells = ls_mem_plain(heap_caps_calloc((size_t)S.cols * S.rows, sizeof(tui_cell), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
    }
#if !defined(LS_SWIPE_TRIAL)
    for (int i = 0; i < 2; i++) {                 /* without them HOME just does not turn */
        if (!S.page[i].px && S.page[i].cells) S.page[i].px = PICTURE();
        S.page[i].look = 0;
    }
#endif
    if (!S.frost.v) {
        const size_t n = (size_t)ls_frost_room(S.w, S.h);
        S.frost.v = ls_mem_plain(heap_caps_malloc(n * 3 * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        S.frost.was = S.frost.v ? S.frost.v + 2 * n : NULL;
    }
#if defined(LS_SWIPE_TRIAL)
    if (S.back && S.front && ls_tui_screen_now() == &ls_scr_home) (void)pictures(3);
    ls_tui_screen_on_move(moving);
#endif
#if !defined(LS_SWIPE_TRIAL)
    if (!S.under || !S.sheet || !S.back || !S.front || !S.frost.v) return false;
#endif
    if (S.back && S.front) tui_surface_setup(&S.sf, S.back, S.front, S.cols, S.rows);
    S.side = LS_SLIDE_NONE;
    S.g = (ls_sg_ctx_t){ .w = S.w, .h = S.h, .open = LS_SLIDE_NONE };
#if defined(LS_SWIPE_TRIAL)
    (void)ls_tui_turned(&S.g.w, &S.g.h);
#endif
    S.pic = (ls_slide_pic_t){ .glass = fb.pixels, .under = S.under, .sheet = S.sheet, .w = S.w, .h = S.h };
#if !defined(LS_SWIPE_TRIAL)
    ls_btn_deck_set(true);
    ls_tui_over_key_set(over_key);
#endif
    S.on = true;
    choices();
    measure();
    return true;
}

void ls_slide_stop(void)
{
    ls_tui_shell_handle(false);
    ls_tui_set_target(NULL, NULL);
    ls_btn_deck_set(false);
    ls_tui_screen_hide_tabs(S.tabs_off = false);
#if defined(LS_SWIPE_TRIAL)
    ls_tui_bar_glass(false);
#else
    ls_tui_over_key_set(NULL);
#endif
    S.on = S.shut_next = false;
    S.target = S.press = -1;
    S.g.open = LS_SLIDE_NONE;
#if defined(LS_SWIPE_TRIAL)
    release_strip();
    if (!ls_slide_wanted) {
        ls_tui_screen_on_move(NULL);
        (void)pictures(0);
    }
#endif
}
#endif
