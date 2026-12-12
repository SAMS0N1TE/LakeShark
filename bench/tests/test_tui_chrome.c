/* LS_TEST_SOURCES: ${FW}/components/apps/tui/ls_tui_chrome.c */
/* Chrome layout at every width, not just the two the hardware has. */

#include "ls_test.h"
#include "ls_text.h"
#include "ls_tui_chrome.h"
#include "ls_tui_screen.h"
#include "tui_core.h"

#include <string.h>

#define LANDSCAPE 115
#define PORTRAIT   48

/* Every placed field as [start, end). Returns how many were placed. */
static int spans(ls_tui_status_layout_t l, int brand, int name, int left,
                 int right, int (*out)[2])
{
    int n = 0;
    if (l.brand_x >= 0) { out[n][0] = l.brand_x; out[n][1] = l.brand_x + brand; n++; }
    if (l.name_x  >= 0) { out[n][0] = l.name_x;  out[n][1] = l.name_x  + name;  n++; }
    if (l.left_x  >= 0) { out[n][0] = l.left_x;  out[n][1] = l.left_x  + left;  n++; }
    if (l.right_x >= 0) { out[n][0] = l.right_x; out[n][1] = l.right_x + right; n++; }
    return n;
}

static int overlaps(int (*s)[2], int n)
{
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (s[i][0] < s[j][1] && s[j][0] < s[i][1]) return 1;
    return 0;
}

static int out_of_row(int (*s)[2], int n, int cols)
{
    for (int i = 0; i < n; i++)
        if (s[i][0] < 0 || s[i][1] > cols) return 1;
    return 0;
}

LS_CASE(status_fields_never_overlap_at_any_width)
{
    /* Lengths taken from what the running UI actually passes: the wordmark,
       the longest screen name, and the right field as "KBD Terminal Bay". */
    const int brand = 9, name = 4, left = 12, right = 16;

    for (int cols = 1; cols <= 200; cols++) {
        ls_tui_status_layout_t l =
            ls_tui_status_layout(cols, brand, name, left, right);
        int s[4][2];
        int n = spans(l, brand, name, left, right, s);
        LS_CHECK_MSG(!overlaps(s, n), "overlap at cols=%d", cols);
        LS_CHECK_MSG(!out_of_row(s, n, cols), "off-row at cols=%d", cols);
    }
}

LS_CASE(landscape_shows_everything)
{
    const int brand = 9, name = 4, left = 12, right = 16;
    ls_tui_status_layout_t l =
        ls_tui_status_layout(LANDSCAPE, brand, name, left, right);
    LS_CHECK(l.brand_x >= 0);
    LS_CHECK(l.name_x  >= 0);
    LS_CHECK(l.left_x  >= 0);
    LS_CHECK(l.right_x >= 0);
}

LS_CASE(portrait_keeps_the_screen_name_and_the_right_status)
{
    /* The two fields that carry information. The wordmark is the same on
       every screen and is what should go when 48 columns runs out. */
    const int brand = 9, name = 4, left = 12, right = 16;
    ls_tui_status_layout_t l =
        ls_tui_status_layout(PORTRAIT, brand, name, left, right);
    LS_CHECK(l.name_x  >= 0);
    LS_CHECK(l.right_x >= 0);
}

LS_CASE(the_wordmark_is_dropped_before_the_screen_name)
{
    /* Squeeze until only one of the two can fit and assert which survives. */
    const int brand = 9, name = 4, right = 16;
    for (int cols = 24; cols <= 40; cols++) {
        ls_tui_status_layout_t l =
            ls_tui_status_layout(cols, brand, name, 0, right);
        if (l.brand_x >= 0) LS_CHECK_MSG(l.name_x >= 0,
            "wordmark kept while the name was dropped at cols=%d", cols);
    }
}

LS_CASE(a_status_row_with_nothing_to_show_places_nothing)
{
    ls_tui_status_layout_t l = ls_tui_status_layout(LANDSCAPE, 0, 0, 0, 0);
    LS_EQ_INT(-1, l.brand_x);
    LS_EQ_INT(-1, l.name_x);
    LS_EQ_INT(-1, l.left_x);
    LS_EQ_INT(-1, l.right_x);
}

LS_CASE(absurd_widths_do_not_place_anything_off_the_row)
{
    static const int W[] = { 0, 1, 2, 3, -5 };
    for (unsigned i = 0; i < sizeof(W) / sizeof(W[0]); i++) {
        ls_tui_status_layout_t l = ls_tui_status_layout(W[i], 9, 4, 12, 16);
        int s[4][2];
        int n = spans(l, 9, 4, 12, 16, s);
        LS_CHECK_MSG(!out_of_row(s, n, W[i] > 0 ? W[i] : 0),
                     "placed a field on a %d-column row", W[i]);
    }
}

/* ------------------------------------------------------------------ hints */

LS_CASE(hint_text_never_reaches_the_tail_at_any_width)
{
    /* The bug this pins: the tail grew from "F10 help" to
       "F10 help  F11 turn" while the hint's stop column stayed at a
       hardcoded cols-11, so the two overlapped from column 29 in portrait. */
    for (int cols = 1; cols <= 200; cols++) {
        ls_tui_hint_layout_t l = ls_tui_hint_layout(cols);
        LS_CHECK(l.tail != NULL);
        if (l.tail_x < 0) continue;

        int tail_end = l.tail_x + (int)strlen(l.tail);
        LS_CHECK_MSG(l.hint_end_x <= l.tail_x,
                     "hint runs into the tail at cols=%d (%d > %d)",
                     cols, l.hint_end_x, l.tail_x);
        LS_CHECK_MSG(tail_end <= cols,
                     "tail runs off the row at cols=%d", cols);
        LS_CHECK_MSG(l.tail_x >= 1, "tail at column %d", l.tail_x);
    }
}

LS_CASE(both_real_geometries_keep_a_tail)
{
    ls_tui_hint_layout_t land = ls_tui_hint_layout(LANDSCAPE);
    ls_tui_hint_layout_t port = ls_tui_hint_layout(PORTRAIT);
    LS_CHECK(land.tail_x >= 0);
    LS_CHECK(port.tail_x >= 0);

    /* Landscape has room for the spelled-out version. */
    LS_EQ_STR("F10 help  F11 turn", land.tail);

    LS_CHECK_MSG(port.hint_end_x >= 20,
                 "portrait left only %d columns for the hint", port.hint_end_x);
}

LS_CASE(a_row_too_narrow_for_a_tail_gives_the_hint_the_whole_row)
{
    ls_tui_hint_layout_t l = ls_tui_hint_layout(10);
    LS_EQ_INT(-1, l.tail_x);
    LS_CHECK(l.hint_end_x >= 1);
    LS_CHECK(l.hint_end_x <= 10);
}

/* ------------------------------------------------------------------ split */

static void split_at(int w, int h, tui_rect *a, tui_rect *b)
{
    ls_tui_split(tui_rect_make(3, 5, w, h), a, b);
}

LS_CASE(the_two_halves_tile_the_area_exactly)
{
    for (int w = 0; w <= 130; w++)
        for (int h = 0; h <= 70; h += 7) {
            tui_rect a, b;
            split_at(w, h, &a, &b);

            int area_cells = (w > 0 && h > 0) ? w * h : 0;
            int a_cells = (a.w > 0 && a.h > 0) ? a.w * a.h : 0;
            int b_cells = (b.w > 0 && b.h > 0) ? b.w * b.h : 0;
            LS_CHECK_MSG(a_cells + b_cells == area_cells,
                         "%dx%d split into %d + %d cells, area is %d",
                         w, h, a_cells, b_cells, area_cells);
        }
}

LS_CASE(neither_half_leaves_the_area)
{
    for (int w = 0; w <= 130; w++)
        for (int h = 0; h <= 70; h += 7) {
            tui_rect a, b;
            split_at(w, h, &a, &b);
            const tui_rect *r[2] = { &a, &b };
            for (int i = 0; i < 2; i++) {
                if (r[i]->w <= 0 || r[i]->h <= 0) continue;
                LS_CHECK_MSG(r[i]->x >= 3 && r[i]->y >= 5 &&
                             r[i]->x + r[i]->w <= 3 + w &&
                             r[i]->y + r[i]->h <= 5 + h,
                             "half %d left a %dx%d area", i, w, h);
            }
        }
}

LS_CASE(the_halves_never_overlap)
{
    for (int w = 0; w <= 130; w++)
        for (int h = 0; h <= 70; h += 7) {
            tui_rect a, b;
            split_at(w, h, &a, &b);
            if (a.w <= 0 || a.h <= 0 || b.w <= 0 || b.h <= 0) continue;
            bool overlap = a.x < b.x + b.w && b.x < a.x + a.w &&
                           a.y < b.y + b.h && b.y < a.y + a.h;
            LS_CHECK_MSG(!overlap, "halves overlap at %dx%d", w, h);
        }
}

LS_CASE(the_threshold_is_width_and_not_aspect)
{
    /* Pinned because a test once faked this as `w >= h * 2`, which splits a
       56x24 pane the other way from production. 60 is the width at which two
       panes each still hold a label and a value. */
    tui_rect a, b;

    split_at(60, 24, &a, &b);
    LS_EQ_INT(30, a.w);
    LS_EQ_INT(24, a.h);

    split_at(59, 24, &a, &b);
    LS_EQ_INT(59, a.w);
    LS_EQ_INT(12, a.h);

    /* Wide but not tall, and tall but not wide, both by the same rule. */
    split_at(56, 24, &a, &b);
    LS_EQ_INT(56, a.w);
    split_at(113, 24, &a, &b);
    LS_EQ_INT(56, a.w);
}

LS_CASE(a_null_output_pointer_is_allowed)
{
    /* Callers that want only one half pass NULL for the other. */
    tui_rect only;
    ls_tui_split(tui_rect_make(0, 0, 100, 20), &only, NULL);
    LS_EQ_INT(50, only.w);
    ls_tui_split(tui_rect_make(0, 0, 100, 20), NULL, &only);
    LS_EQ_INT(50, only.w);
    ls_tui_split(tui_rect_make(0, 0, 100, 20), NULL, NULL);
}

/* --------------------------------------------------------- hint fitting -- */

static const char *const REAL_HINTS[] = {
    "1 DECODE  2 SIGNAL  TAP mark  H hold",
    "1 VFO  2 PAGES  3 SWEEP  UP/DOWN select",
    "ARROWS pick  ENTER open  F1..F8 jump",
    "ENTER arms and disarms",
    "MIC arms  hold auto  LEFT/RIGHT page  ENTER sends",
    "RED is moving",
    "TAP mark  LEFT/RIGHT move  V source  H hold",
    "UP/DOWN aircraft  ENTER details",
    "UP/DOWN pick  ENTER change",
};
#define N_HINTS ((int)(sizeof(REAL_HINTS) / sizeof(REAL_HINTS[0])))

/* A whole-token match, so "F1" does not match inside "F1..F8". */
static bool contains_token(const char *hay, const char *tok, int n)
{
    const int len = (int)strlen(hay);
    for (int i = 0; i + n <= len; i++) {
        if (strncmp(hay + i, tok, (size_t)n) != 0) continue;
        const bool left  = (i == 0) || hay[i - 1] == ' ';
        const bool right = (i + n == len) || hay[i + n] == ' ';
        if (left && right) return true;
    }
    return false;
}

LS_CASE(a_hint_that_fits_is_drawn_whole)
{
    for (int i = 0; i < N_HINTS; i++) {
        const int len = (int)strlen(REAL_HINTS[i]);
        LS_CHECK_MSG(ls_tui_hint_fit(REAL_HINTS[i], len) == len,
                     "'%s' lost characters at its own length", REAL_HINTS[i]);
        LS_CHECK_MSG(ls_tui_hint_fit(REAL_HINTS[i], len + 40) == len,
                     "'%s' lost characters with room to spare", REAL_HINTS[i]);
    }
}

LS_CASE(a_hint_that_does_not_fit_stops_at_a_group_boundary)
{
    /* The defect: DIAG drew "counters are red once they" at 26 columns, which
       is a sentence cut mid-word and reads as damage. Every width from one
       column up to the string's own length is checked, because the boundary
       arithmetic is where an off-by-one would hide. */
    for (int i = 0; i < N_HINTS; i++) {
        const char *h = REAL_HINTS[i];
        const int len = (int)strlen(h);
        for (int w = 1; w <= len; w++) {
            const int n = ls_tui_hint_fit(h, w);
            LS_CHECK_MSG(n <= w, "'%s' at %d returned %d", h, w, n);
            if (n == 0 || n == len) continue;

            const bool at_boundary = (h[n] == ' ');
            int first_word = 0;
            while (h[first_word] && h[first_word] != ' ') first_word++;
            const bool no_choice = (first_word > w);

            LS_CHECK_MSG(at_boundary || no_choice,
                         "'%s' at %d stopped mid-word after %d: '%.*s'",
                         h, w, n, n, h);
        }
    }
}

LS_CASE(the_kept_part_of_a_hint_never_ends_in_a_space)
{
    /* A trailing space is invisible, so a boundary cut that included the
       separator would silently spend a column and, at the wrong width, would
       let the next group start one place further left than the arithmetic
       above believes. */
    for (int i = 0; i < N_HINTS; i++) {
        const char *h = REAL_HINTS[i];
        for (int w = 1; w <= (int)strlen(h); w++) {
            const int n = ls_tui_hint_fit(h, w);
            if (n > 0)
                LS_CHECK_MSG(h[n - 1] != ' ',
                             "'%s' at %d kept a trailing space", h, w);
        }
    }
}

LS_CASE(hint_fitting_survives_the_arguments_it_should_not_get)
{
    LS_CHECK(ls_tui_hint_fit(NULL, 40) == 0);
    LS_CHECK(ls_tui_hint_fit("", 40) == 0);
    LS_CHECK(ls_tui_hint_fit("anything", 0) == 0);
    LS_CHECK(ls_tui_hint_fit("anything", -5) == 0);
    /* Two spaces at the very start: the first group is empty, so there is
       nothing to keep and nothing to cut mid-word. */
    LS_CHECK(ls_tui_hint_fit("  trailing", 4) == 0);
}

/* Every screen's hint against the row portrait gives it, which is the check
   that would have caught this before it reached the panel. */
LS_CASE(no_real_hint_is_cut_mid_word_in_portrait)
{
    const ls_tui_hint_layout_t l = ls_tui_hint_layout(48);
    const int w = l.hint_end_x - 1;
    LS_CHECK_MSG(w > 0, "portrait leaves the hint %d columns", w);

    for (int i = 0; i < N_HINTS; i++) {
        const char *h = REAL_HINTS[i];
        const int n = ls_tui_hint_fit(h, w);
        if (n == 0 || n == (int)strlen(h)) continue;
        LS_CHECK_MSG(h[n] == ' ',
                     "portrait cuts '%s' mid-word to '%.*s'", h, n, h);
    }
}

LS_CASE(every_hint_separates_its_pairs_the_way_the_row_reads_them)
{
    for (int i = 0; i < N_HINTS; i++) {
        const char *h = REAL_HINTS[i];
        const int len = (int)strlen(h);

        LS_CHECK_MSG(len > 0 && h[0] != ' ' && h[len - 1] != ' ',
                     "'%s' starts or ends on a space", h);

        for (int j = 0; j + 2 < len; j++)
            LS_CHECK_MSG(!(h[j] == ' ' && h[j + 1] == ' ' && h[j + 2] == ' '),
                         "'%s' has three spaces at %d", h, j);

        /* Every pair has a key and something after it. A pair that is one
           token is a key with no label, which draws as a bare "TAP". */
        int start = 0;
        while (start < len) {
            int end = start;
            while (end < len && !(h[end] == ' ' && h[end + 1] == ' ')) end++;

            bool has_label = false;
            for (int j = start; j < end; j++)
                if (h[j] == ' ') { has_label = true; break; }

            LS_CHECK_MSG(has_label,
                         "'%s' has a pair with no label: '%.*s'",
                         h, end - start, h + start);
            start = end + 2;
        }
    }
}

/* The row is 26 columns in portrait. A legend that drops to nothing is worse
   than no legend at all, because the row is still there taking a row. */
LS_CASE(every_hint_keeps_at_least_one_whole_pair_in_portrait)
{
    const ls_tui_hint_layout_t l = ls_tui_hint_layout(48);
    const int w = l.hint_end_x - 1;

    for (int i = 0; i < N_HINTS; i++) {
        const char *h = REAL_HINTS[i];
        const int n = ls_tui_hint_fit(h, w);
        LS_CHECK_MSG(n > 0, "portrait drops all of '%s'", h);

        bool has_label = false;
        for (int j = 0; j < n; j++)
            if (h[j] == ' ') { has_label = true; break; }
        LS_CHECK_MSG(has_label,
                     "portrait keeps only a bare key from '%s': '%.*s'",
                     h, n, h);
    }
}

/* Word wrapping, which had one implementation and needed two callers.

   Pure arithmetic over a string, which is the bench's whole purpose, and the
   defect it exists to stop is silent: a line that does not fit is drawn
   clipped, and clipped text still looks like text. The GPS diagnosis line was
   cut for exactly that long. */
LS_CASE(text_wraps_at_words_and_never_past_the_width)
{
    char lines[4][64];

    /* The GPS sentence that was being cut: fifty-one characters into the
       forty-two the portrait POSITION panel has inside its border. */
    const char *why = "sentences are good, no position yet - antenna or sky";
    const int n = ls_wrap_text(why, 42, (char *)lines, sizeof(lines[0]), 4);
    LS_CHECK(n >= 2);
    for (int i = 0; i < n; i++)
        LS_CHECK_MSG((int)strlen(lines[i]) <= 42,
                     "line %d is %d wide: '%s'", i, (int)strlen(lines[i]), lines[i]);

    /* Nothing is lost. Rejoining with single spaces has to give the original
       back - a wrap that drops a word is worse than one that clips, because
       clipping is visible. */
    char joined[128] = {0};
    for (int i = 0; i < n; i++) {
        if (i) strncat(joined, " ", sizeof(joined) - strlen(joined) - 1);
        strncat(joined, lines[i], sizeof(joined) - strlen(joined) - 1);
    }
    LS_CHECK_MSG(!strcmp(joined, why), "rejoined to '%s'", joined);

    LS_CHECK(lines[0][strlen(lines[0]) - 1] != ' ');
}

LS_CASE(a_word_longer_than_the_line_is_cut_rather_than_dropped)
{
    char lines[3][64];
    /* No spaces at all, so there is nowhere to break. Cutting keeps the
       information; refusing to emit anything loses it. */
    const int n = ls_wrap_text("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", 10,
                               (char *)lines, sizeof(lines[0]), 3);
    LS_CHECK(n > 0);
    LS_EQ_INT(10, (int)strlen(lines[0]));
}

LS_CASE(wrapping_refuses_nonsense_rather_than_writing_somewhere)
{
    char lines[2][64];
    LS_EQ_INT(0, ls_wrap_text(NULL, 40, (char *)lines, sizeof(lines[0]), 2));
    LS_EQ_INT(0, ls_wrap_text("text", 40, NULL, sizeof(lines[0]), 2));
    LS_EQ_INT(0, ls_wrap_text("text", 0, (char *)lines, sizeof(lines[0]), 2));
    LS_EQ_INT(0, ls_wrap_text("text", 40, (char *)lines, sizeof(lines[0]), 0));
}

/* A short string is one line and is not padded or split. */
LS_CASE(text_that_already_fits_is_left_alone)
{
    char lines[3][64];
    LS_EQ_INT(1, ls_wrap_text("short enough", 40, (char *)lines,
                              sizeof(lines[0]), 3));
    LS_CHECK(!strcmp(lines[0], "short enough"));
}

LS_CASE(no_hint_names_a_key_the_tail_already_names)
{
    static const int WIDTHS[] = { 48, 115, 40, 80, 200 };

    for (unsigned wi = 0; wi < sizeof(WIDTHS) / sizeof(WIDTHS[0]); wi++) {
        const ls_tui_hint_layout_t l = ls_tui_hint_layout(WIDTHS[wi]);
        if (!l.tail || l.tail_x < 0) continue;

        /* Every whitespace-separated token of the tail that looks like a key,
           checked against every hint. Keys are the tokens the tail names
           first in each pair, which for every tail this returns is an F-key. */
        for (const char *t = l.tail; *t; ) {
            while (*t == ' ') t++;
            int n = 0;
            while (t[n] && t[n] != ' ') n++;
            if (n == 0) break;

            if (n >= 2 && (t[0] == 'F' || t[0] == 'f') &&
                t[1] >= '0' && t[1] <= '9') {
                for (int i = 0; i < N_HINTS; i++)
                    LS_CHECK_MSG(!contains_token(REAL_HINTS[i], t, n),
                                 "'%s' names %.*s, which the tail '%s' "
                                 "already names", REAL_HINTS[i], n, t, l.tail);
            }
            t += n;
        }
    }
}

/* ---------------------------------------------- padded status -- */

LS_CASE(a_padded_status_row_is_the_same_row_moved_in)
{
    const int brand = 9, name = 4, left = 12, right = 16;
    for (int w = 1; w <= 130; w++)
        for (int x0 = 0; x0 <= 5; x0++) {
            const ls_tui_status_layout_t a =
                ls_tui_status_layout(w, brand, name, left, right);
            const ls_tui_status_layout_t b =
                ls_tui_status_layout_at(x0, w, brand, name, left, right);

            const int was[6] = { a.clock_x, a.help_x, a.brand_x,
                                 a.name_x, a.left_x, a.right_x };
            const int now[6] = { b.clock_x, b.help_x, b.brand_x,
                                 b.name_x, b.left_x, b.right_x };
            for (int i = 0; i < 6; i++)
                LS_CHECK_MSG(was[i] < 0 ? now[i] < 0 : now[i] == was[i] + x0,
                             "field %d at width %d, pad %d: %d became %d",
                             i, w, x0, was[i], now[i]);

            int s[4][2];
            const int n = spans(b, brand, name, left, right, s);
            for (int i = 0; i < n; i++)
                LS_CHECK_MSG(s[i][0] >= x0 && s[i][1] <= x0 + w,
                             "a field left the span [%d,%d) at width %d",
                             x0, x0 + w, w);
            /* The clock took the turn control's slot. */
            if (b.clock_x >= 0)
                LS_CHECK(b.clock_x >= x0 &&
                         b.clock_x + LS_TUI_CLOCK_W <= x0 + w);
            if (b.help_x >= 0)
                LS_CHECK(b.help_x >= x0 &&
                         b.help_x + LS_TUI_HELP_W <= x0 + w);
        }
}

/* ------------------------------------------------------- camera hole -- */

LS_CASE(the_status_row_splits_around_the_hole)
{
    /* The 52 column TFT portrait row: span 2..50, hole cells 23..28. */
    const int x0 = 2, g0 = 22, g1 = 30, x1 = 50;
    ls_tui_status_layout_t l =
        ls_tui_status_layout_split(x0, g0, g1, x1, 9, 4, 0, 0, "");
    /* Clock and [?] where the unsplit row puts them. */
    const ls_tui_status_layout_t u = ls_tui_status_layout_at(x0, x1 - x0, 9, 4, 0, 0);
    LS_EQ_INT(u.clock_x, l.clock_x);
    LS_EQ_INT(u.help_x, l.help_x);
    /* Wordmark ends before the gap, name starts after it. */
    LS_CHECK(l.brand_x >= 0 && l.brand_x + 9 <= g0);
    LS_EQ_INT(g1, l.name_x);

    /* A long left text: the wordmark goes, the name moves left, the text
       is cut at a word inside the right span, leading spaces dropped. */
    const char *left = "  OFFLINE z12 9.06 mi across";
    l = ls_tui_status_layout_split(x0, g0, g1, x1, 9, 3, (int)strlen(left), 0, left);
    LS_EQ_INT(-1, l.brand_x);
    LS_CHECK(l.name_x >= 0 && l.name_x + 3 <= g0);
    LS_EQ_INT(g1 - 2, l.left_x);
    LS_EQ_INT(2 + (int)strlen("OFFLINE z12 9.06 mi"), l.left_n);
    LS_CHECK(l.left_x + l.left_n <= x1 - 1);

    /* Every field clear of the gap, at every hole position that leaves
       room either side. */
    for (int h0 = 12; h0 <= 34; h0++) {
        const int a = h0 - 1, b = h0 + 7;
        l = ls_tui_status_layout_split(x0, a, b, x1, 9, 5, 13, 4, "  ABC DEF GHI");
        const int xs[] = { l.clock_x, l.help_x, l.brand_x, l.name_x, l.left_x, l.right_x };
        const int ws[] = { LS_TUI_CLOCK_W, LS_TUI_HELP_W, 9, 5,
                           l.left_n ? l.left_n : 13, 4 };
        for (int i = 0; i < 6; i++) {
            if (xs[i] < 0) continue;
            int s = xs[i], e = xs[i] + ws[i];
            if (i == 4) s += 2;                    /* the leading spaces */
            LS_CHECK_MSG(e <= a || s >= b,
                         "field %d [%d,%d) under the gap [%d,%d)", i, s, e, a, b);
        }
    }
}

LS_CASE(tabs_split_evenly_either_side_of_the_hole)
{
    int x[8], w[8];
    LS_CHECK(ls_tui_tab_split(52, 4, 22, 30, x, w));
    /* Two a side, one width per side, flush with the outer edges. */
    LS_EQ_INT(0, x[0]);
    LS_EQ_INT(w[0], w[1]);
    LS_EQ_INT(x[0] + w[0] - 1, x[1]);          /* shared border */
    LS_CHECK(x[1] + w[1] <= 22);
    LS_EQ_INT(w[2], w[3]);
    LS_EQ_INT(x[2] + w[2] - 1, x[3]);
    LS_EQ_INT(52, x[3] + w[3]);
    LS_CHECK(x[2] >= 30);
    /* The gap is centred when the hole is. */
    LS_EQ_INT(x[0], 52 - (x[3] + w[3]));
    LS_EQ_INT(w[0], w[3]);
    /* Odd counts put the extra tab right; too narrow refuses. */
    LS_CHECK(ls_tui_tab_split(52, 5, 22, 30, x, w));
    LS_EQ_INT(52, x[4] + w[4]);
    LS_CHECK(!ls_tui_tab_split(20, 4, 6, 14, x, w));
}

static tui_cell g_cells[40 * 12];
static tui_cell g_front[40 * 12];

static tui_surface *grid(const char *const *rows)
{
    static tui_surface sf;
    tui_surface_setup(&sf, g_cells, g_front, 40, 12);
    tui_frame_begin(&sf);
    for (int r = 0; r < 12 && rows[r]; r++)
        tui_put_str(&sf, tui_surface_rect(&sf), 0, r, rows[r], TUI_DEFAULT_ATTR);
    return &sf;
}

static void row_text(const tui_surface *sf, int r, char *out)
{
    for (int c = 0; c < sf->w; c++) out[c] = (char)sf->back[r * sf->w + c].ch;
    out[sf->w] = 0;
}

static void expect(const tui_surface *sf, const char *const *want)
{
    char got[64];
    for (int r = 0; r < 12 && want[r]; r++) {
        row_text(sf, r, got);
        char w[64];
        snprintf(w, sizeof(w), "%-40s", want[r]);
        LS_CHECK_MSG(!strcmp(got, w), "row %d\n got  '%s'\n want '%s'", r, got, w);
    }
}

LS_CASE(a_border_bends_round_a_hole_on_the_right)
{
    static const char *const in[] = {
        "        +------------------------------+",
        "        | INTERNAL                0 KB |",
        "        | PSRAM                   0 KB |",
        "        | UPTIME               0:02:00 |",
        "        |                              |",
        "        |                              |",
        "        |                              |",
        "        +------------------------------+",
        NULL };
    tui_surface *sf = grid(in);
    ls_tui_cutout_runaround(sf, tui_rect_make(36, 3, 4, 2));
    static const char *const want[] = {
        "        +------------------------------+",
        "        | INTERNAL                0 KB |",
        "        | PSRAM              0 KB +----+",
        "        | UPTIME          0:02:00 |",
        "        |                         |",
        "        |                         +----+",
        "        |                              |",
        "        +------------------------------+",
        NULL };
    expect(sf, want);
}

LS_CASE(text_beside_a_hole_on_the_left_moves_as_one_block)
{
    static const char *const in[] = {
        "+--------------------------------------+",
        "| MEMORY                               |",
        "| internal     0 B                     |",
        "| largest blk  0 B                     |",
        "| psram        0 B                     |",
        "| ALERTS                               |",
        "| haptic       no driver               |",
        "|                                      |",
        "+--------------------------------------+",
        NULL };
    tui_surface *sf = grid(in);
    ls_tui_cutout_runaround(sf, tui_rect_make(0, 3, 3, 3));
    static const char *const want[] = {
        "+--------------------------------------+",
        "| MEMORY                               |",
        "+---+ internal     0 B                 |",
        "    | largest blk  0 B                 |",
        "    | psram        0 B                 |",
        "    | ALERTS                           |",
        "+---+ haptic       no driver           |",
        "|                                      |",
        "+--------------------------------------+",
        NULL };
    expect(sf, want);
}

LS_CASE(a_hole_over_a_picture_or_a_top_bar_only_loses_ink)
{
    /* A tile with art in the notch cannot bend: only the covered text and
       lines go, and the art stays. */
    static const char *const in[] = {
        "+-------------+",
        "|  ab  cd     |",
        "|  ef  gh     |",
        "|  ij  kl     |",
        "+-------------+",
        NULL };
    tui_surface *sf = grid(in);
    sf->back[2 * 40 + 4].ch = (int16_t)0x93;           /* a full block */
    ls_tui_cutout_runaround(sf, tui_rect_make(0, 2, 2, 1));
    char got[64];
    row_text(sf, 2, got);
    LS_CHECK(!strncmp(got, "  ", 2));                  /* line and nothing else */
    LS_EQ_INT(0x93, (uint8_t)sf->back[2 * 40 + 4].ch);
    row_text(sf, 1, got);
    LS_CHECK(!strncmp(got, "|  ab  cd     |", 15));

    /* Portrait: a top-edge hole only blanks its own cells and keeps the
       bar's colour under them. */
    static const char *const bar[] = { "  [?] LAKESHARK  HOME              ", NULL };
    sf = grid(bar);
    for (int c = 0; c < 40; c++) sf->back[c].attr = TUI_ATTR(TUI_BLACK, TUI_CYAN);
    ls_tui_cutout_runaround(sf, tui_rect_make(17, 0, 4, 2));
    row_text(sf, 0, got);
    LS_CHECK(!strncmp(got, "  [?] LAKESHARK  ", 17));
    LS_CHECK(!strncmp(got + 17, "    ", 4));
    LS_EQ_INT(TUI_ATTR(TUI_BLACK, TUI_CYAN), sf->back[18].attr);
}

LS_CASE(the_unread_badge_and_the_mesh_tx_warning_share_the_wordmark)
{
    char w[16], b[16];
    ls_tui_status_brand(NULL, 0, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("", w); LS_EQ_STR("", b);
    ls_tui_status_brand("MESH ARM", 0, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("MESH ARM", w); LS_EQ_STR("", b);
    ls_tui_status_brand(NULL, 2, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("", w); LS_EQ_STR("2 MSG", b);
    ls_tui_status_brand(NULL, 250, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("99 MSG", b);

    ls_tui_status_brand("MESH ARM", 2, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("ARM", w); LS_EQ_STR("2 MSG", b);
    ls_tui_status_brand("MESH ARM", 42, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("ARM", w); LS_EQ_STR("42MSG", b);
    ls_tui_status_brand("MESH TX", 42, 12, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("TX", w); LS_EQ_STR("42 MSG", b);
    ls_tui_status_brand("MESH ARM", 42, 6, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("ARM", w); LS_EQ_STR("42", b);
    ls_tui_status_brand("SENDEN", 3, 9, w, sizeof(w), b, sizeof(b));
    LS_EQ_STR("SENDEN", w); LS_EQ_STR("3", b);

    for (int width = 6; width <= 12; width++)
        for (int n = 1; n <= 120; n++) {
            ls_tui_status_brand("MESH ARM", n, width, w, sizeof(w), b, sizeof(b));
            LS_CHECK(w[0] && b[0]);
            LS_CHECK((int)(strlen(w) + 1 + strlen(b)) <= width);
        }
}
