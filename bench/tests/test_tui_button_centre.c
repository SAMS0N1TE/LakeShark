/* LS_TEST_SOURCES: ${FW}/components/apps/tui/ls_tui_ui.c */
/* Button labels sit where they should, mechanically, at every geometry.

   This exists because "the labels drifted again" was only ever caught by
   looking at the panel, and a screenshot is not a regression test. The hit
   table already records where each button was drawn, so the check is: render
   a bar, read the rects back, and measure the lettering inside each one.

   What is deliberately NOT checked: the border rows. Shortcut badges ([K]),
   state badges ([*], [+]) and the focus caret are drawn on the frame on
   purpose, off to one side. Only the interior - where the label and its value
   live - has to be centred. */

#include "ls_test.h"
#include "ls_tui_ui.h"
#include "tui_core.h"
#include "esp_timer.h"

#include <ctype.h>
#include <string.h>

/* ls_tui_ui.c asks the router about orientation and the panel about its
   rounded corner. The shared stub pins wide to true; this test needs both, so
   it brings its own. */
static int g_ch = 17;
bool ls_tui_cutout(tui_rect *cells) { (void)cells; return false; }   /* no TFT camera hole on the host */
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = 160;
    if (rows) *rows = 40;
    if (cw) *cw = 10;
    if (ch) *ch = g_ch;
}
static bool g_wide = true;
bool ls_tui_is_wide(void) { return g_wide; }
bool ls_tui_keyboard_mode(void) { return false; }
/* The panel's rounded corner: from g_corner_row down, g_corner_pad cells
   either side are off the glass (none by default). */
static int g_corner_row = 1 << 20, g_corner_pad;
int  ls_tui_corner_pad(int row) { return row >= g_corner_row ? g_corner_pad : 0; }

#define MAX_W 160
#define MAX_H  40

static tui_cell s_back[MAX_W * MAX_H];
static tui_cell s_front[MAX_W * MAX_H];
static tui_surface s_sf;

static void surface(void)
{
    tui_surface_setup(&s_sf, s_back, s_front, MAX_W, MAX_H);
    tui_frame_begin(&s_sf);
}

/* Lettering, as opposed to the dither texture (shade glyphs), the border
   (- = | +) and the badge brackets. */
static bool is_ink(char c) { return isalnum((unsigned char)c) != 0; }

static char cell_at(int x, int y)
{
    if (x < 0 || y < 0 || x >= s_sf.w || y >= s_sf.h) return ' ';
    return s_sf.back[(size_t)y * s_sf.w + x].ch;
}

static bool ink_span(int x, int y, int w, int *first, int *last)
{
    int f = -1, l = -1;
    for (int i = 0; i < w; i++) {
        if (!is_ink(cell_at(x + i, y))) continue;
        if (f < 0) f = i;
        l = i;
    }
    if (f < 0) return false;
    *first = f;
    *last  = l;
    return true;
}

/* Plain strips align to cells. Framed faces keep sub-cell insets and a
   glyph shift in the background nibble. Measure those in pixels, including
   the half-cell shift a text dump cannot show. */
static int check_interior(const char *where)
{
    int seen = 0;
    const int n = ls_btn_count_slot(LS_BTN_SLOT_SCREEN);
    for (int i = 0; i < n; i++) {
        int x = 0, y = 0, w = 0, h = 0;
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i, &x, &y, &w, &h));

        /* Rows the frame does not own. */
        const int r0 = h >= 3 ? y + 1 : y;
        const int r1 = h >= 3 ? y + h - 2 : y + h - 1;

        for (int r = r0; r <= r1; r++) {
            int first = 0, last = 0;
            if (!ink_span(x, r, w, &first, &last)) continue;
            int left = first, right = w - 1 - last;
            const tui_cell *row = &s_sf.back[r * s_sf.w + x];
            if (row[0].face & TUI_FACE) {
                int cw;
                ls_tui_geometry(NULL, NULL, &cw, NULL);
                LS_CHECK(row[0].face & TUI_LEFT);
                LS_CHECK(row[w - 1].face & TUI_RIGHT);
                const int shift = TUI_ATTR_BG(row[first ? first : 1].attr);
                for (int k = first; k <= last; ++k) {
                    LS_EQ_INT(row[k].face & TUI_TEXT, TUI_TEXT);
                    if (k) LS_EQ_INT(TUI_ATTR_BG(row[k].attr), shift);
                }
                left = first * cw + shift - TUI_ATTR_BG(row[0].attr);
                right = (w - 1 - last) * cw - shift - TUI_ATTR_BG(row[w - 1].attr);
                LS_CHECK(left >= cw / 2 && right >= cw / 2);
            }
            const int skew = left > right ? left - right : right - left;
            seen++;
            LS_CHECK_MSG(skew <= 1,
                         "%s: button %d of %d at x=%d w=%d h=%d, row %d has "
                         "ink in [%d,%d] - %d of gap left, %d right",
                         where, i, n, x, w, h, r - y, first, last, left, right);
        }
    }
    return seen;
}

static const ls_btn_t MIXED[] = {
    { .label = "REF" },   { .label = "RANGE" }, { .label = "AVG" },
    { .label = "PAL" },   { .label = "GRAIN" }, { .label = "SPLIT" },
    { .label = "PEAK" },  { .label = "HOLD" },  { .label = "SRC" },
    { .label = "MK" },
};
#define MIXED_N ((int)(sizeof(MIXED) / sizeof(MIXED[0])))

/* ------------------------------------------------------------------------ */

LS_CASE(labels_are_centred_in_portrait_where_there_are_no_badges)
{
    g_wide = false;
    int seen = 0;
    for (int count = 1; count <= MIXED_N; count++)
        for (int w = 40; w <= 130; w += 3)
            for (int h = 2; h <= 6; h++) {
                surface();
                ls_btn_bar(&s_sf, tui_rect_make(0, 0, w, h), MIXED, count, -1);
                seen += check_interior("portrait");
            }
    LS_CHECK_MSG(seen > 100, "only %d label rows examined", seen);
}

LS_CASE(labels_are_centred_in_landscape_alongside_shortcut_badges)
{
    /* Same sweep with key hints on. The badge lives on the frame, so the
       interior should read exactly as it does in portrait. */
    g_wide = true;
    const ls_btn_t keyed[] = {
        { .label = "DECODE", .key = '1' }, { .label = "SIGNAL", .key = '2' },
        { .label = "LOG",    .key = '3' }, { .label = "SET",    .key = '4' },
    };
    int seen = 0;
    for (int w = 40; w <= 130; w += 3)
        for (int h = 3; h <= 6; h++) {
            surface();
            ls_btn_bar(&s_sf, tui_rect_make(0, 0, w, h), keyed, 4, -1);
            seen += check_interior("landscape");
        }
    LS_CHECK_MSG(seen > 40, "only %d label rows examined", seen);
}

LS_CASE(a_raised_bar_centres_its_labels_too)
{
    g_wide = true;
    const ls_btn_t vals[] = {
        { .label = "GAIN", .value = "28.0", .key = 'g' },
        { .label = "SQL",  .value = "15",   .key = 's' },
        { .label = "VOL",  .value = "60",   .key = 'v' },
    };
    int seen = 0;
    for (int w = 40; w <= 130; w += 3) {
        const int h = ls_btn_raised_height(tui_rect_make(0, 0, w, 12), 3);
        if (h < 3) continue;
        surface();
        ls_btn_bar_raised(&s_sf, tui_rect_make(0, 0, w, h), vals, 3, -1);
        seen += check_interior("raised");
    }
    LS_CHECK_MSG(seen > 20, "only %d label rows examined", seen);
}

LS_CASE(lettering_never_lands_on_the_frame)
{
    /* A two-line button only has room for two lines inside a three-row box if
       the frame is not counted. Getting this wrong writes the label over the
       top border, which reads as a broken box rather than a shifted word. */
    g_wide = false;
    const ls_btn_t valued[] = {
        { .label = "GAIN", .value = "28.0" },
        { .label = "SQL",  .value = "15" },
    };
    for (int w = 30; w <= 120; w += 3)
        for (int h = 3; h <= 6; h++) {
            surface();
            ls_btn_bar(&s_sf, tui_rect_make(0, 0, w, h), valued, 2, -1);
            const int n = ls_btn_count_slot(LS_BTN_SLOT_SCREEN);
            for (int i = 0; i < n; i++) {
                int x = 0, y = 0, bw = 0, bh = 0;
                LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i,
                                          &x, &y, &bw, &bh));
                if (bh < 3) continue;
                int f = 0, l = 0;
                LS_CHECK_MSG(!ink_span(x + 1, y, bw - 2, &f, &l),
                             "w=%d h=%d button %d: lettering on the top frame "
                             "row at [%d,%d]", w, bh, i, f, l);
                LS_CHECK_MSG(!ink_span(x + 1, y + bh - 1, bw - 2, &f, &l),
                             "w=%d h=%d button %d: lettering on the bottom "
                             "frame row at [%d,%d]", w, bh, i, f, l);
            }
        }
}

LS_CASE(buttons_never_overlap_or_leave_the_bar)
{
    g_wide = true;
    for (int w = 30; w <= 130; w += 3)
        for (int h = 2; h <= 8; h++) {
            surface();
            const tui_rect bar = tui_rect_make(2, 1, w, h);
            ls_btn_bar(&s_sf, bar, MIXED, MIXED_N, -1);
            const int n = ls_btn_count_slot(LS_BTN_SLOT_SCREEN);
            for (int i = 0; i < n; i++) {
                int ax = 0, ay = 0, aw = 0, ah = 0;
                LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i,
                                          &ax, &ay, &aw, &ah));
                LS_CHECK(ax >= bar.x && ax + aw <= bar.x + bar.w);
                LS_CHECK(ay >= bar.y && ay + ah <= bar.y + bar.h);
                for (int j = i + 1; j < n; j++) {
                    int bx = 0, by = 0, bw = 0, bh = 0;
                    LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, j,
                                              &bx, &by, &bw, &bh));
                    const bool x_hit = ax < bx + bw && bx < ax + aw;
                    const bool y_hit = ay < by + bh && by < ay + ah;
                    LS_CHECK(!(x_hit && y_hit));
                }
            }
        }
}

LS_CASE(a_tap_anywhere_in_a_button_finds_that_button)
{
    /* The rects this file measures are the ones touch uses, so if centring
       work ever moves a box without moving its hit rect, this fails rather
       than the panel going quietly dead. */
    g_wide = true;
    surface();
    ls_btn_bar(&s_sf, tui_rect_make(0, 0, 60, 3), MIXED, 3, -1);
    const int n = ls_btn_count_slot(LS_BTN_SLOT_SCREEN);
    LS_EQ_INT(3, n);
    for (int i = 0; i < n; i++) {
        int x = 0, y = 0, w = 0, h = 0;
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i, &x, &y, &w, &h));
        LS_EQ_INT(i, ls_btn_hit_slot(x, y, LS_BTN_SLOT_SCREEN));
        LS_EQ_INT(i, ls_btn_hit_slot(x + w - 1, y + h - 1, LS_BTN_SLOT_SCREEN));
    }
}


/* A key grid (WARDRIVE's 3D D-pad: twelve keys, four rows of three) takes
   the bar's whole width, rows as asked, and every key answers its own taps.
   The capped bar left five empty columns either side of a 52-column panel. */
static bool grid_has(const char *want);
LS_CASE(a_key_grid_fills_the_width_in_the_rows_asked)
{
    static const ls_btn_t K[12] = {
        {"ZOOM -",NULL,0,false,false,false}, {"TILT ^",NULL,0,false,false,false}, {"ZOOM +",NULL,0,false,false,false},
        {"< TURN",NULL,0,false,false,false}, {"FOLLOW",NULL,0,false,false,false}, {"TURN >",NULL,0,false,false,false},
        {"FIT ALL",NULL,0,false,false,false}, {"TILT v",NULL,0,false,false,false}, {"CHASE",NULL,0,false,false,false},
        {"BACK",NULL,0,false,false,false}, {"LIGHT MAP",NULL,0,false,false,false}, {"HIDE",NULL,0,false,false,false},
    };
    g_wide = false;
    surface();
    ls_btn_bar_grid_slot(&s_sf, tui_rect_make(0, 10, 52, 24), K, 12, -1, LS_BTN_SLOT_SCREEN, 4, NULL);
    LS_EQ_INT(12, ls_btn_count_slot(LS_BTN_SLOT_SCREEN));
    for (int r = 0; r < 4; r++) {
        int x0 = 0, y0 = 0, w0 = 0, h0 = 0, x2 = 0, y2 = 0, w2 = 0, h2 = 0;
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, r * 3, &x0, &y0, &w0, &h0));
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, r * 3 + 2, &x2, &y2, &w2, &h2));
        LS_CHECK_MSG(x0 <= 1 && x2 + w2 >= 51, "row %d spans %d..%d of 52", r, x0, x2 + w2);
        LS_EQ_INT(y0, y2);
        LS_CHECK_MSG(h0 >= 5, "row %d is %d tall", r, h0);
    }
    for (int i = 0; i < 12; i++) {
        int x = 0, y = 0, w = 0, h = 0;
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, i, &x, &y, &w, &h));
        LS_EQ_INT(i, ls_btn_hit_slot(x + w / 2, y + h / 2, LS_BTN_SLOT_SCREEN));
    }
    LS_CHECK(grid_has("LIGHT MAP"));
    g_wide = true;
}

/* The grid runs down into the panel's rounded corners: on a row the curve
   reaches, the outer keys' frames step in by what the glass lacks there and
   what is under the curve stays empty; rows above it keep the full width.
   Each key fills in the colour it is given. */
LS_CASE(a_key_grid_fits_the_rounded_corners_and_takes_its_colours)
{
    static const ls_btn_t K[6] = {
        {"ZOOM -",NULL,0,false,false,false}, {"FOLLOW",NULL,0,false,false,false}, {"ZOOM +",NULL,0,false,false,false},
        {"BACK",NULL,0,false,false,false}, {"LIGHT",NULL,0,false,false,false}, {"HIDE",NULL,0,false,false,false},
    };
    static const uint8_t HUE[6] = { TUI_BLUE, TUI_GREEN, TUI_BLUE, TUI_RED, TUI_CYAN, TUI_RED };
    g_wide = false;
    surface();
    /* the bar ends on row 21; its last two rows are in the curve, 3 cells in */
    g_corner_row = 20; g_corner_pad = 3;
    const int W = s_sf.w;   /* the bar spans the panel, as on the board */
    ls_btn_bar_grid_slot(&s_sf, tui_rect_make(0, 10, W, 12), K, 6, -1, LS_BTN_SLOT_SCREEN, 2, HUE);
    g_corner_row = 1 << 20; g_corner_pad = 0;
    int x = 0, y = 0, w = 0, h = 0;
    LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 3, &x, &y, &w, &h));
    LS_EQ_INT(x,3);
    LS_EQ_INT(21, y + h - 1);
    /* Upper keys keep the full width. Both edges of the last row move
       together, including the part above the curve. */
    LS_CHECK(cell_at(0, 12) == '|');
    for (int r = y; r <= 21; r++) {
        for (int c = 0; c < 3; c++) {
            LS_CHECK(cell_at(c, r) == ' ');
            LS_CHECK(cell_at(W-1-c, r) == ' ');
        }
        LS_EQ_INT(cell_at(3, r), r==y || r==21 ? '+' : '|');
        const unsigned flags = s_sf.back[r*W+3].face;
        LS_CHECK(flags & TUI_LEFT);
        LS_EQ_INT(flags & TUI_TEXT, r==y ? TUI_TOP : r==21 ? TUI_BOTTOM : 0);
        LS_EQ_INT(cell_at(W-4, r), cell_at(3, r));
    }
    /* colours: BACK's frame is red, ZOOM -'s blue */
    LS_EQ_INT(TUI_RED, TUI_ATTR_FG(s_sf.back[(size_t)19 * s_sf.w + x].attr) & 7);
    int zx = 0, zy = 0, zw = 0, zh = 0;
    LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 0, &zx, &zy, &zw, &zh));
    LS_EQ_INT(TUI_BLUE, TUI_ATTR_FG(s_sf.back[(size_t)(zy + 1) * s_sf.w + zx].attr) & 7);
    g_wide = true;
}

/* The grid as text, so a test can ask whether a word survived the layout. */
static bool grid_has(const char *want)
{
    char line[MAX_W + 1];
    for (int y = 0; y < s_sf.h; y++) {
        for (int x = 0; x < s_sf.w; x++) line[x] = cell_at(x, y);
        line[s_sf.w] = 0;
        if (strstr(line, want)) return true;
    }
    return false;
}

/* WHETHER THE SHORT BAR CAN BE AFFORDED.

   Three rows is a frame plus one usable line, so a button carrying a value
   writes "LABEL VALUE" into it rather than giving the value a row of its own.
   That is what buys a landscape pane its height back, and what cuts a word in
   half when the pane is not wide enough. ls_btn_compact_fits is the question
   asked before the height is chosen, and it has to answer with the SAME
   numbers the renderer lays out with - a disagreement either wastes rows or
   clips a label, and the second one is silent.

   SUB-GHZ's own bar is the worked example: a full landscape pane gives each
   of five buttons sixteen columns and thirteen for the text, and the longest
   pair - SETUP CAPTURE - is exactly thirteen. The half-width split gives
   eleven and eight, and it does not. */
LS_CASE(the_compact_bar_is_offered_only_where_the_longest_pair_fits)
{
    const ls_btn_t bar[] = {
        {"TUNE","MHz",'f',false,false},
        {"SETUP","CAPTURE",'s',false,false},
        {"WATCH","OFF",'w',false,false},
        {"SCAN","OFF",'n',false,false},
        {"CAPTURE","MENU",'c',false,false},
    };
    g_ch=17;
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(1,2,113,3),bar,5)); /* 43 px */
    g_ch=18;
    LS_CHECK(ls_btn_compact_fits(tui_rect_make(1,2,113,3),bar,5));
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(1,2,56,3),bar,5));
    /* And what the renderer does with each answer, measured rather than
       assumed: the width it says yes at puts the pair on one line, and the
       width it says no at would have cut it. */
    for (int w = 40; w <= 130; w++) {
        const bool fits = ls_btn_compact_fits(tui_rect_make(1,2,w,3),bar,5);
        surface();
        ls_btn_bar_raised(&s_sf, tui_rect_make(0,0,w,3), bar, 5, -1);
        /* Every pair must fit its own equal slot in full. */
        const bool drawn = grid_has("SETUP CAPTURE") && grid_has("CAPTURE MENU") &&
                           grid_has("WATCH OFF") && grid_has("TUNE MHz");
        LS_CHECK_MSG(fits == drawn,
                     "w=%d: compact_fits said %d, the bar drew %d",
                     w, (int)fits, (int)drawn);
    }
    g_ch=17;
}

/* A button with no value needs no room for one, and an empty or impossible
   bar answers no rather than dividing by something. */
LS_CASE(the_compact_bar_refuses_what_it_should_not_get)
{
    const ls_btn_t labels[] = {
        {"HOME",NULL,'h',false,false},
        {"BACK",NULL,'b',false,false},
    };
    g_ch=17;
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(0,0,40,3),labels,2));
    g_ch=18;
    LS_CHECK(ls_btn_compact_fits(tui_rect_make(0,0,40,3),labels,2));
    /* Two four-letter labels with half a cell on either side and
       a gap need eleven columns. */
    LS_CHECK(ls_btn_compact_fits(tui_rect_make(0,0,11,3),labels,2));
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(0,0,10,3),labels,2));
    g_ch=17;
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(0,0,113,3),NULL,5));
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(0,0,113,3),labels,0));
    LS_CHECK(!ls_btn_compact_fits(tui_rect_make(0,0,2,3),labels,2));
}

/* A word that does not fit its share borrows from buttons that have room, and
   when the row is truly short it is abbreviated whole, never cut mid-word. */
LS_CASE(labels_borrow_room_and_abbreviate_instead_of_cutting_mid_word)
{
    g_wide = false;
    const ls_btn_t tabs[] = {
        {"VFO",NULL,'v',false,false}, {"STATION",NULL,'s',false,false},
        {"SPECTRUM",NULL,'p',false,false}, {"SCANNER",NULL,'c',false,false},
    };
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0,0,40,3), tabs, 4, -1);
    LS_CHECK(grid_has("SPECTRUM")); LS_CHECK(grid_has("STATION")); LS_CHECK(grid_has("SCANNER"));
    /* A value with a separator keeps its first word whole. */
    const ls_btn_t radio[] = { {"RADIO","RTL-SDR",'r',false,false}, {"OPTIONS","P25",'o',false,false} };
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0,0,26,3), radio, 2, -1);
    LS_CHECK(!grid_has("RTL-S ")); LS_CHECK(grid_has("RTL"));
    g_wide = true;
}

/* A screen may draw two bars in a frame on the one slot: an app's < NAME >
   strip, then its keys. Each overwrote the other's record of what a key
   said, so the second bar looked freshly pressed (lit cyan) on every frame. */
static uint8_t face_attr(int bar_y)
{
    int x, y, w, h;
    if (!ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 0, &x, &y, &w, &h)) return 0;
    (void)bar_y;
    return s_sf.back[(size_t)(y + h / 2) * s_sf.w + x + 1].attr;
}

LS_CASE(a_second_bar_in_the_frame_does_not_look_just_pressed)
{
    g_wide = false;
    ls_shim_time_set(5000000);      /* a change is remembered by its time; 0 means none */
    static const ls_btn_t strip[] = {{"<", NULL, 0, false, false, false},
                                     {"PING", "1/5", 0, false, false, false},
                                     {">", NULL, 0, false, false, false}};
    static const ls_btn_t keys[] = {{"START", NULL, 0, false, false, false},
                                    {"HOST", NULL, 0, false, false, false}};
    static const ls_btn_t keys2[] = {{"STOP", NULL, 0, false, false, false},
                                     {"HOST", NULL, 0, false, false, false}};
    /* The keys alone, drawn twice: their resting face. */
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys, 2, -1);
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys, 2, -1);
    const uint8_t rest = face_attr(20);
    LS_CHECK(rest != 0);
    /* Strip then keys, frame after frame: still resting. */
    for (int f = 0; f < 4; f++) {
        surface();
        ls_btn_bar_raised(&s_sf, tui_rect_make(0, 1, 40, 5), strip, 3, -1);
        ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys, 2, -1);
        LS_EQ_INT(face_attr(20), rest);
    }
    /* A tap on a key of the second bar still lights it. */
    int x, y, w, h;
    LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 0, &x, &y, &w, &h));
    LS_EQ_INT(ls_btn_hit_slot(x + 1, y + 1, LS_BTN_SLOT_SCREEN), 0);
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 1, 40, 5), strip, 3, -1);
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys, 2, -1);
    LS_CHECK(face_attr(20) != rest);
    /* And a bar on its own still lights a key whose words change. */
    ls_shim_time_set(9000000);
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys, 2, -1);
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys, 2, -1);
    LS_EQ_INT(face_attr(20), rest);
    surface();
    ls_btn_bar_raised(&s_sf, tui_rect_make(0, 20, 40, 5), keys2, 2, -1);
    LS_CHECK(face_attr(20) != rest);
    g_wide = true;
}
