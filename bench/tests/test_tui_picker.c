/* LS_TEST_SOURCES: ls_picker.c against its own drawn output */

#include "ls_test.h"

#include "ls_picker.h"
#include "tui_core.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------- surface -- */

/* Deliberately NOT 66 rows tall. At the real portrait height the window
   happens to fit eight rows... and the old broken constant was four, so a
   test run at a height where a page IS four would pass against the bug. */
#define W 48
#define H 40

static tui_cell g_back[W * H];
static tui_cell g_front[W * H];
static tui_surface g_sf;

/* Mirrors of ls_picker.c's layout. See the header comment. */
#define ROW_H     5
#define ROW_STEP  (ROW_H - 1)
#define BTN_H     4

static tui_rect area(void) { return tui_rect_make(0, 0, W, H); }

static int btn_row(void)   { return H - 1 - BTN_H + 1; }  /* inside the button */
static int page_up_col(void)   { return 1 + ((W - 2) / 3) / 2; }
static int page_dn_col(void)   { return 1 + (W - 2) / 3 + ((W - 2) / 3) / 2; }

/* First list row's middle. The body starts one row below the border. */
static int list_row_y(int i) { return 1 + i * ROW_STEP + ROW_H / 2; }

static void surface_reset(void)
{
    tui_surface_setup(&g_sf, g_back, g_front, W, H);
    tui_frame_begin(&g_sf);
}

static void row_text(int y, char *out, size_t n)
{
    size_t k = 0;
    for (int x = 0; x < W && k + 1 < n; x++) out[k++] = g_back[y * W + x].ch;
    while (k > 0 && out[k - 1] == ' ') k--;
    out[k] = 0;
}

/* --------------------------------------------------------------- fixture -- */

static int s_chosen;
static int s_done_calls;

static void on_done(int index) { s_chosen = index; s_done_calls++; }

static void open_with(int n)
{
    s_chosen = -1;
    s_done_calls = 0;
    ls_picker_open("PLACES", on_done);
    for (int i = 0; i < n; i++) {
        char label[24], detail[16];
        snprintf(label, sizeof(label), "place %02d", i);
        snprintf(detail, sizeof(detail), "%d mi", i);
        ls_picker_add(label, detail);
    }
    surface_reset();
    ls_picker_draw(&g_sf, area());
}

static void redraw(void)
{
    surface_reset();
    ls_picker_draw(&g_sf, area());
}

/* Choose whatever is drawn in the top row and report its index. This is the
   one-tap select, which is how the window position becomes observable. */
static int index_of_top_row(void)
{
    ls_picker_touch(W / 2, list_row_y(0));
    return s_chosen;
}

/* ----------------------------------------------------------------- cases -- */

LS_CASE(landscape_picker_centres_an_odd_last_choice_and_moves_its_hit_box)
{
    static tui_cell back[118 * 15], front[118 * 15];
    tui_surface sf;
    for (int w = 115; w <= 118; w += 3) {
        tui_surface_setup(&sf, back, front, w, 15);
        tui_frame_begin(&sf);
        ls_picker_open("BANDS", on_done);
        for (int i = 0; i < 5; i++) ls_picker_add("BAND", "700 MHz");
        ls_picker_draw(&sf, tui_rect_make(0, 0, w, 15));
        const tui_cell *row = back + 8*w;
        int l = 1, r = w-2;
        while (l < r && row[l].ch != '|') ++l;
        while (r > l && row[r].ch != '|') --r;
        LS_CHECK(l > 20 && r-l > 50);
        LS_EQ_INT(l+r, w-1);
        LS_CHECK(row[l+2].ch == 'B' && row[l+2].face == TUI_PAPER_LIGHT);
        s_chosen = -1;
        ls_picker_touch(5, 8);
        LS_EQ_INT(s_chosen, -1);
        ls_picker_touch(w/2+5, 8);
        LS_EQ_INT(s_chosen, 4);
    }
}

LS_CASE(the_page_button_moves_a_whole_window_not_a_fixed_four)
{
    /* The regression. Nineteen entries, eight rows visible: one press of
       PAGE DN must put entry eight at the top. Under the old code it moved
       the cursor by four, which was still on screen, so the window did not
       move at all and the top row was still entry zero. */
    open_with(19);
    LS_EQ_INT(index_of_top_row(), 0);

    open_with(19);
    ls_picker_touch(page_dn_col(), btn_row());
    redraw();
    const int top = index_of_top_row();

    LS_CHECK_MSG(top > 4,
                 "PAGE DN moved to entry %d - that is the old move(4), not a page",
                 top);
    LS_EQ_INT(top, 8);
}

LS_CASE(pages_tile_without_skipping_an_entry)
{

    open_with(19);
    char before[W + 1];
    row_text(list_row_y(7), before, sizeof(before));
    LS_CHECK_MSG(strstr(before, "place 07") != NULL,
                 "expected eight rows visible, bottom row reads '%s'", before);

    ls_picker_touch(page_dn_col(), btn_row());
    redraw();
    char after[W + 1];
    row_text(list_row_y(0), after, sizeof(after));
    LS_CHECK_MSG(strstr(after, "place 08") != NULL,
                 "after a page the top row reads '%s' - a gap or an overlap",
                 after);
}

LS_CASE(the_down_key_still_moves_exactly_one_entry)
{
    /* The other half of the fault: two inputs called DOWN that disagree.
       Whatever the button does, the key means the next entry. */
    open_with(19);
    ls_picker_key(LS_TK_DOWN, 0);
    ls_picker_key(LS_TK_ENTER, 0);
    LS_EQ_INT(s_chosen, 1);
}

LS_CASE(paging_back_returns_to_where_it_started)
{
    open_with(19);
    ls_picker_touch(page_dn_col(), btn_row());
    redraw();
    ls_picker_touch(page_up_col(), btn_row());
    redraw();
    LS_EQ_INT(index_of_top_row(), 0);
}

LS_CASE(the_end_of_the_list_can_actually_be_reached)
{
    /* Nineteen entries and eight to a page is not a whole number of pages,
       so the last press has less than a page left to give. What matters is
       not where the cursor stops - it stops at the top of the final window -
       but that the LAST entry is on screen and under a thumb. A pager that
       clamps one row early leaves an entry nobody can choose. */
    open_with(19);
    for (int i = 0; i < 6; i++) {
        ls_picker_touch(page_dn_col(), btn_row());
        redraw();
    }
    char bottom[W + 1];
    row_text(list_row_y(7), bottom, sizeof(bottom));
    LS_CHECK_MSG(strstr(bottom, "place 18") != NULL,
                 "bottom row of the last page reads '%s'", bottom);

    ls_picker_touch(W / 2, list_row_y(7));
    LS_EQ_INT(s_chosen, 18);
}

LS_CASE(a_list_that_fits_has_no_page_buttons_to_press)
{

    open_with(4);
    ls_picker_touch(page_dn_col(), btn_row());
    LS_CHECK_MSG(!ls_picker_active(),
                 "the full-width button under a short list must be CLOSE");
    LS_EQ_INT(s_done_calls, 0);
}

LS_CASE(the_border_admits_the_list_runs_past_the_window)
{

    open_with(19);
    char top[W + 1];
    row_text(0, top, sizeof(top));
    LS_CHECK_MSG(strstr(top, "1-8 of 19") != NULL,
                 "top border reads '%s'", top);

    ls_picker_touch(page_dn_col(), btn_row());
    redraw();
    row_text(0, top, sizeof(top));
    LS_CHECK_MSG(strstr(top, "9-16 of 19") != NULL,
                 "after a page the top border reads '%s'", top);
}

LS_CASE(a_short_list_does_not_claim_a_position)
{
    /* The counter is a statement that something is hidden. When nothing is,
       it is noise on the one line that carries the title. */
    open_with(4);
    char top[W + 1];
    row_text(0, top, sizeof(top));
    LS_CHECK_MSG(strstr(top, " of ") == NULL,
                 "a list that fits printed a position: '%s'", top);
}

LS_CASE(switch_picker_keeps_filter_and_cursor_after_accept) {
    open_with(19);ls_picker_keep_open();
    ls_picker_key(LS_TK_CHAR,'1');ls_picker_key(LS_TK_DOWN,0);
    ls_picker_key(LS_TK_ENTER,0);LS_CHECK(ls_picker_active());
    int first=s_chosen;ls_picker_key(LS_TK_ENTER,0);
    LS_EQ_INT(first,s_chosen);LS_EQ_INT(2,s_done_calls);
    ls_picker_key(LS_TK_ESC,0);LS_CHECK(!ls_picker_active());
}

static int preview_calls, stepped_value;
static tui_rect preview_area;
static void header_draw(tui_surface *sf, tui_rect r) { (void)sf; (void)r; }
static void name_step(int index, int dir) { (void)index; (void)dir; }
static bool screen_has(const char *s)
{
    char line[W + 1];
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (strstr(line, s)) return true;
    }
    return false;
}
LS_CASE(a_stepped_name_is_shown_whole_when_the_row_has_room)
{
    /* DETECTOR's rule stepper cut every rule id to eight letters. */
    for (int header = 0; header < 2; header++) {
        ls_picker_open("RULES", on_done);
        ls_picker_add(header ? "Rule (session edits)" : "Rule", "air-category-tracker");
        ls_picker_stepper(0, name_step);
        if (header) ls_picker_header(header_draw);
        redraw();
        LS_CHECK(screen_has("air-category-tracker"));
    }
}

static void preview_draw(tui_surface *sf, tui_rect r)
{
    preview_calls++; preview_area=r;
    tui_put_str(sf,r,r.x,r.y,"CONTEXT",0);
}
static void preview_step(int index, int dir) { (void)index; stepped_value+=dir; }
LS_CASE(context_preview_preserves_taps_and_resets_on_open)
{
    static tui_cell back[115*67], front[115*67];
    tui_surface sf;
    const int widths[]={52,115}, heights[]={60,27};
    for(int mode=0;mode<2;mode++) {
        int w=widths[mode],h=heights[mode];
        tui_surface_setup(&sf,back,front,w,h); tui_frame_begin(&sf);
        ls_picker_open("SURVEY",on_done); ls_picker_add("SCAN INTERVAL","10");
        ls_picker_stepper(0,preview_step); ls_picker_preview(preview_draw);
        preview_calls=0; stepped_value=0;
        ls_picker_draw(&sf,tui_rect_make(0,0,w,h));
        LS_EQ_INT(preview_calls,1);
        LS_CHECK(preview_area.w>=40 && preview_area.h>=15);
        int right=mode?w-46:w-2;
        /* All eight filled columns of the increment key are tappable. */
        for(int x=right-8;x<right;x++) ls_picker_touch(x,3);
        LS_EQ_INT(stepped_value,8);
        int before=s_done_calls;
        ls_picker_touch(preview_area.x+2,preview_area.y+2);
        LS_EQ_INT(s_done_calls,before);
        ls_picker_open("PLACES",on_done); ls_picker_add("one","");
        ls_picker_draw(&sf,tui_rect_make(0,0,w,h));
        LS_EQ_INT(preview_calls,1);
    }
}

/* Use the same rectangle as the router, including the missing column
   around the M5. Read the actual faces, never a copy of the slot math. */
static tui_cell tray_back[120*70], tray_front[120*70];
static int tray_width, tray_height;

static void panel(void)
{
    tui_surface sf;
    tui_surface_setup(&sf, tray_back, tray_front, tray_width, tray_height);
    tui_frame_begin(&sf);
    ls_picker_panel(&sf,tui_rect_make(0,(tray_height+1)/2,tray_width,tray_height/2));
}

static int faces(tui_rect *keys)
{
    int n=0;
    const int mask=TUI_FACE|TUI_LEFT|TUI_TEXT;
    for (int y=ls_picker_body_top();y<tray_height;y++) for (int x=0;x<tray_width;x++) {
        const tui_cell *a=tray_back+y*tray_width+x;
        if ((a->face&mask)!=(TUI_FACE|TUI_LEFT|TUI_TOP)) continue;
        int w=1,h=1;
        while (x+w<tray_width && !(a[w-1].face&TUI_RIGHT)) ++w;
        while (y+h<tray_height && (a[(h-1)*tray_width].face&TUI_TEXT)!=TUI_BOTTOM) ++h;
        if (n<32) keys[n]=tui_rect_make(x,y,w,h);
        ++n;
    }
    return n;
}

static void tap_face(tui_rect key)
{
    LS_CHECK(ls_picker_touch(key.x+key.w/2,key.y+key.h/2));
}

static void face_text(tui_rect key, char *out)
{
    for (int y=key.y;y<key.y+key.h;y++) {
        char *start=out;
        for (int x=key.x;x<key.x+key.w;x++) {
            const tui_cell cell=tray_back[y*tray_width+x];
            if ((cell.face&TUI_TEXT)==TUI_TEXT) *out++=(char)cell.ch;
        }
        if (out!=start) *out++='\n';
    }
    *out=0;
}

LS_CASE(gps_intervals_keep_their_units_on_square_and_tall_panels)
{
    static const struct {
        const char *distance, *time, *distance_value, *time_value, *distance_caption;
    } cases[] = {
        {"A point every", "A point every", "32.8 feet", "30 seconds", "DIST STEP\n32.8 ft\n"},
        {"A point every, feet", "A point every, seconds", "32.8", "30", "DIST STEP\n32.8 ft\n"},
        {"A point every, metres", "A point every, seconds", "10", "30", "DIST STEP\n10 m\n"},
    };
    for (unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++) {
        tray_width=i?52:47;
        tray_height=i?70:27;
        ls_picker_open("GPS OPTIONS",on_done);
        ls_picker_options(0,true);
        ls_picker_add(cases[i].distance,cases[i].distance_value);
        ls_picker_add(cases[i].time,cases[i].time_value);
        ls_picker_stepper(0,name_step);
        ls_picker_stepper(1,name_step);
        tui_rect keys[32]={0};
        panel();
        LS_EQ_INT(faces(keys),2);
        char text[120];
        /* The steppers paint their own glyphs on the same two lines. */
        for (int k=0;k<2;k++) {
            tui_rect caption=keys[k];
            caption.x+=5;
            caption.w-=10;
            face_text(caption,text);
            LS_EQ_STR(text,k ? "TIME STEP\n30 s\n" : cases[i].distance_caption);
        }
        ls_picker_close();
    }
}

LS_CASE(narrow_options_keep_whole_captions_and_distinguish_catch)
{
    static const struct { const char *name, *value, *caption; } options[] = {
        {"AUTO SCAN", "off", "AUTO SCAN\noff\n"},
        {"CATCH bursts", "off", "CATCH\noff\n"},
        {"RELOAD THE CARD", "after editing files", "RELOAD SD\nfile edits\n"},
        {"CLEAR", "meters not pinned or named", "CLEAR\nunmarked\n"},
        {"Control survey", "tap to start", "SURVEY\nstart\n"},
        {"Catch", "", "CATCH\n>\n"},
    };
    const int count=sizeof(options)/sizeof(*options);
    tray_width=47;
    tray_height=27;
    ls_picker_open("OPTIONS",on_done);
    ls_picker_options(0,true);
    for (int i=0;i<count;i++) ls_picker_add(options[i].name,options[i].value);
    ls_picker_kind(count-1,LS_PICK_OPEN,false);
    tui_rect keys[32]={0};
    panel();
    LS_EQ_INT(faces(keys),count);
    for (int i=0;i<count;i++) {
        char text[120];
        face_text(keys[i],text);
        LS_EQ_STR(text,options[i].caption);
    }
    ls_picker_close();
}

LS_CASE(keys_take_colour_and_order_from_their_kind)
{
    static const struct { const char *name, *value, *caption; ls_pick_kind_t kind; uint8_t hue; } rows[] = {
        {"CLEAR", "", "CLEAR\n", LS_PICK_ERASE, TUI_RED},
        {"SEND", "", "SEND\n", LS_PICK_DO, TUI_YELLOW},
        {"SOURCE", "", "SOURCE\n>\n", LS_PICK_OPEN, TUI_MAGENTA},
        {"STEREO", "on", "STEREO\non\n", LS_PICK_SWITCH, TUI_CYAN},
        {"BAND", "FM", "BAND\nfm\n", LS_PICK_SET, TUI_CYAN},
        {"TONE", "NFM", "TONE\nnfm\n", LS_PICK_SET, TUI_CYAN},
        /* the picker's own words never decide the colour */
        {"CLEAR ALL", "", "CLEAR ALL\n", LS_PICK_DO, TUI_YELLOW},
    };
    static const int order[]={4,5,3,2,1,6,0};
    const int count=sizeof(rows)/sizeof(*rows);
    for (int wide=0;wide<2;wide++) {
        tray_width=wide?52:47; tray_height=wide?70:27;
        ls_picker_open("OPTIONS",on_done);
        ls_picker_options(0,true);
        ls_picker_keep_open();
        for (int i=0;i<count;i++) {
            ls_picker_add(rows[i].name,rows[i].value);
            ls_picker_as(rows[i].kind);
        }
        tui_rect keys[32]={0};
        panel();
        LS_EQ_INT(faces(keys),count);
        for (int i=0;i<count;i++) {
            char text[120];
            face_text(keys[i],text);
            LS_EQ_STR(text,rows[order[i]].caption);
            LS_EQ_INT(TUI_ATTR_FG(tray_back[keys[i].y*tray_width+keys[i].x].attr)&7,rows[order[i]].hue);
            tap_face(keys[i]);
            LS_EQ_INT(s_chosen,order[i]);
        }
        ls_picker_close();
    }
}

static void went_back(void) { s_chosen=-2; }
LS_CASE(back_is_the_first_key_and_only_below_another_list)
{
    tray_width=47; tray_height=27;
    tui_rect keys[32]={0};
    char text[120];
    ls_picker_open("OPTIONS",on_done);
    ls_picker_options(0,true);
    ls_picker_add("BAND","FM");
    panel(); LS_EQ_INT(faces(keys),1);
    face_text(keys[0],text); LS_EQ_STR(text,"BAND\nfm\n");
    ls_picker_open("OPTIONS > SOURCE",on_done);
    ls_picker_options(1,true);
    ls_picker_back(went_back);
    ls_picker_add("BAND","FM");
    panel(); LS_EQ_INT(faces(keys),2);
    face_text(keys[0],text); LS_EQ_STR(text,"BACK\n");
    LS_EQ_INT(TUI_ATTR_FG(tray_back[keys[0].y*47+keys[0].x].attr)&7,TUI_GREEN);
    tap_face(keys[0]); LS_EQ_INT(s_chosen,-2);
    ls_picker_close();
}

LS_CASE(a_sheet_is_as_tall_as_its_keys)
{
    /* Two rows at the most on this wide glass. test_options_rules.py has the
       other two. */
    tray_width=118; tray_height=31;
    int columns=0;
    for (int n=1;n<=20;n++) {
        ls_picker_open("OPTIONS",on_done);
        ls_picker_options(0,true);
        for (int i=0;i<n;i++) ls_picker_add("BAND","ON");
        tui_rect keys[32]={0};
        panel();
        const int count=faces(keys);
        int rows=1;
        for (int i=1;i<count;i++) if (keys[i].y!=keys[i-1].y) rows++;
        if (rows==1) { LS_EQ_INT(count,n); columns=n; }
        else { LS_EQ_INT(rows,2); LS_EQ_INT(count,n<2*columns?n:2*columns); }
        LS_EQ_INT(keys[count-1].y+keys[0].h,tray_height);
        ls_picker_close();
    }
    LS_CHECK(columns>=4);
}

LS_CASE(opening_a_tray_keeps_the_picture_above_it)
{
    tui_surface sf;
    tui_surface_setup(&sf,tray_back,tray_front,47,27);
    tui_frame_begin(&sf);
    tui_fill(&sf,tui_rect_make(0,0,47,27),'A',TUI_ATTR(TUI_CYAN,TUI_BLACK));
    ls_picker_open("OPTIONS",on_done);
    ls_picker_options(0,true);
    LS_CHECK(ls_picker_add("BAND","ON"));
    ls_picker_panel(&sf,tui_rect_make(0,14,47,13));
    const int top=ls_picker_tray_top();
    LS_CHECK(top>=13);
    for (int i=0;i<47*top;i++) {
        LS_EQ_INT(tray_back[i].ch,'A');
        LS_EQ_INT(tray_back[i].attr,TUI_ATTR(TUI_CYAN,TUI_BLACK));
    }
    ls_picker_close();
}

LS_CASE(every_tray_index_is_reachable_by_finger_on_every_grid)
{
    static const int grids[][2]={{47,27},{52,70},{118,31},{52,67},{115,30},{31,17}};
    for (unsigned g=0;g<sizeof(grids)/sizeof(*grids);g++) {
        tray_width=grids[g][0]; tray_height=grids[g][1];
        for (int n=1;n<=LS_PICKER_MAX;n++) {
            ls_picker_open("OPTIONS",on_done);
            ls_picker_options(0,true);
            ls_picker_keep_open();
            for (int i=0;i<n;i++) {
                char name[20]; snprintf(name,sizeof(name),"BAND %d",i);
                LS_CHECK(ls_picker_add(name,"ON"));
            }
            bool seen[LS_PICKER_MAX]={0};
            tui_rect keys[32];
            int reached=0;
            for (int page=0;page<n && reached<n;page++) {
                panel();
                const int count=faces(keys);
                LS_CHECK(count>0 && count<=32);
                for (int j=0;j<count && j<32;j++) {
                    LS_CHECK(keys[j].y>=tray_height/2);
                    s_chosen=-1;
                    tap_face(keys[j]);
                    LS_CHECK(s_chosen>=0 && s_chosen<n);
                    if (s_chosen>=0 && s_chosen<n) {
                        LS_CHECK(!seen[s_chosen]);
                        if (!seen[s_chosen]) reached++;
                        seen[s_chosen]=true;
                    }
                }
                if (reached<n) ls_picker_swipe(-10,0);
            }
            for (int i=0;i<n;i++) LS_CHECK_MSG(seen[i],"grid %u of %d missing %d",g,n,i);
            ls_picker_touch(2,2);
            LS_CHECK(!ls_picker_active());
        }
    }
}

LS_CASE(partial_page_keeps_the_same_columns)
{
    tray_width=47; tray_height=27;
    ls_picker_open("SYMBOL",on_done);
    for (int i=0;i<9;i++) {
        char glyph[2]={(char)('!'+i),0};
        LS_CHECK(ls_picker_add(glyph,""));
    }
    tui_rect keys[32];
    panel(); LS_EQ_INT(faces(keys),8);
    const tui_rect first=keys[0];
    ls_picker_swipe(-10,0);
    panel(); LS_EQ_INT(faces(keys),1);
    LS_EQ_INT(keys[0].x,first.x);
    LS_EQ_INT(keys[0].y,first.y);
    LS_EQ_INT(keys[0].w,first.w);
    LS_EQ_INT(keys[0].h,first.h);
    tap_face(keys[0]); LS_EQ_INT(s_chosen,8);
}

LS_CASE(grouped_rows_keep_the_selected_value_and_the_back_cell)
{
    tray_width=47; tray_height=27;
    ls_picker_open("WHERE",on_done);
    for (int i=0;i<39;i++) {
        char label[24]; snprintf(label,sizeof(label),"B%d",i);
        ls_picker_add(label,"700 MHz");
        ls_picker_group(i<13?"LOW":i<26?"MID":"HIGH");
    }
    ls_picker_select(38);
    tui_rect keys[32];
    panel(); LS_EQ_INT(faces(keys),3);
    const int first_x=keys[0].x;
    tap_face(keys[2]);
    panel();
    const int first_y=ls_picker_body_top();   /* BACK, right below the title */
    const int count=faces(keys);
    LS_EQ_INT(count,7);
    LS_EQ_INT(keys[0].x,first_x);
    LS_EQ_INT(keys[0].y,first_y);
    LS_CHECK(tray_back[keys[6].y*47+keys[6].x].face&TUI_LIT);
    ls_picker_swipe(10,0);
    panel(); LS_EQ_INT(faces(keys),8);
    LS_EQ_INT(keys[0].x,first_x);
    LS_EQ_INT(keys[0].y,first_y);
    tap_face(keys[0]);
    panel(); LS_EQ_INT(faces(keys),3);
    ls_picker_close();
}

LS_CASE(tray_swipes_page_and_the_header_closes)
{
    tray_width=47; tray_height=27;
    ls_picker_open("OPTIONS",on_done);
    ls_picker_options(0,true);
    ls_picker_keep_open();
    for (int i=0;i<21;i++) LS_CHECK(ls_picker_add("BAND","ON"));
    tui_rect keys[32];
    panel(); LS_EQ_INT(faces(keys),8);
    ls_picker_swipe(-10,0);
    panel(); LS_EQ_INT(faces(keys),8);
    tap_face(keys[0]); LS_EQ_INT(s_chosen,8);
    ls_picker_swipe(-10,0);
    panel(); LS_EQ_INT(faces(keys),5);
    tap_face(keys[4]); LS_EQ_INT(s_chosen,20);
    ls_picker_swipe(10,0);
    panel(); LS_EQ_INT(faces(keys),8);
    tap_face(keys[0]); LS_EQ_INT(s_chosen,8);
    ls_picker_touch(23,ls_picker_tray_top()+1);
    LS_CHECK(!ls_picker_active());
}
