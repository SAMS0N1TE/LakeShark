/* The map's hand-placed markers and lines: naming, drawing a line point
   by point, and the text file they are kept in. */
#include "ls_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_map_marks.h"

static const char *scratch(void)
{
    static char path[512];
    const char *tmp = ".";
    snprintf(path, sizeof(path), "%s/test_map_marks.txt", tmp ? tmp : ".");
    return path;
}

static void fresh(void)
{
    char backup[540];snprintf(backup,sizeof(backup),"%s.bak",scratch());remove(backup);
    snprintf(backup,sizeof(backup),"%s.new",scratch());remove(backup);
    remove(scratch());
    ls_marks_use_file(scratch());
}

LS_CASE(mark_identity_survives_rename_and_list_compaction) {
    fresh();
    ls_marks_add(28,-81,LS_MARK_STAR,"same");
    ls_marks_add(28.1955,-80.9277,LS_MARK_STAR,"same");
    uint32_t first=ls_marks_at(0)->id,second=ls_marks_at(1)->id;
    LS_CHECK(first && second && first!=second);
    LS_CHECK(ls_marks_rename(1,"renamed"));
    LS_CHECK(ls_marks_delete(0));LS_EQ_UINT(second,ls_marks_at(0)->id);
    ls_marks_add(28.2955,-81.0103,LS_MARK_STAR,"same");
    LS_CHECK(ls_marks_at(1)->id!=first && ls_marks_at(1)->id!=second);
}

LS_CASE(unnamed_markers_number_themselves_after_the_highest_so_far)
{
    fresh();
    LS_EQ_INT(ls_marks_add(28.0955, -80.8450, LS_MARK_STAR, NULL), 0);
    LS_EQ_STR(ls_marks_at(0)->name, "MARK 1");
    LS_EQ_INT(ls_marks_add(28.1955, -80.9277, LS_MARK_CAMP, "MARK 7"), 1);
    LS_EQ_INT(ls_marks_add(28.2955, -81.0103, LS_MARK_STAR, ""), 2);
    LS_EQ_STR(ls_marks_at(2)->name, "MARK 8");
}

LS_CASE(markers_off_the_map_are_refused)
{
    fresh();
    LS_EQ_INT(ls_marks_add(91.0, 0.0, 0, NULL), -1);
    LS_EQ_INT(ls_marks_add(0.0, 181.0, 0, NULL), -1);
    LS_EQ_INT(ls_marks_count(), 0);
}

LS_CASE(a_line_needs_two_points_and_undo_takes_the_last)
{
    fresh();
    ls_sketch_begin();
    LS_CHECK(ls_sketch_drawing());
    LS_CHECK(ls_sketch_add_point(28.0955, -80.8450));
    LS_EQ_INT(ls_sketch_finish(), -1);
    LS_CHECK(ls_sketch_drawing());
    LS_EQ_INT(ls_sketch_open()->n,1);
    LS_EQ_INT(ls_sketch_count(), 0);

    ls_sketch_begin();
    ls_sketch_add_point(28.0955, -80.8450);
    ls_sketch_add_point(28.1955, -80.8450);
    ls_sketch_add_point(29.0955, -80.8450);
    LS_CHECK(ls_sketch_undo());
    LS_EQ_INT(ls_sketch_open()->n, 2);
    LS_EQ_INT(ls_sketch_finish(), 0);
    LS_EQ_STR(ls_sketch_at(0)->name, "LINE 1");
    /* A tenth of a degree of latitude is six nautical miles. */
    LS_NEAR(ls_sketch_length_m(ls_sketch_at(0)) / 1852.0, 6.0, 0.05);
}

LS_CASE(everything_survives_a_save_and_a_reload)
{
    fresh();
    ls_marks_add(28.5475, -81.3921, LS_MARK_HAZARD, "WASHOUT  ");
    ls_marks_add(28.5255, -81.4029, LS_MARK_WATER, NULL);
    ls_sketch_begin();
    ls_sketch_add_point(28.5455, -81.3905);
    ls_sketch_add_point(28.5355, -81.3740);
    ls_sketch_finish();
    LS_CHECK(ls_marks_save());

    ls_marks_reload();
    LS_EQ_INT(ls_marks_count(), 2);
    LS_EQ_STR(ls_marks_at(0)->name, "WASHOUT");
    LS_EQ_INT(ls_marks_at(0)->icon, LS_MARK_HAZARD);
    LS_NEAR(ls_marks_at(0)->lat, 28.5475, 1e-6);
    LS_EQ_STR(ls_marks_at(1)->name, "MARK 1");
    LS_EQ_INT(ls_sketch_count(), 1);
    LS_EQ_INT(ls_sketch_at(0)->n, 2);
    LS_NEAR(ls_sketch_at(0)->lon[1], -81.3740, 1e-5);
    /* Numbering carries on from what was loaded. */
    ls_marks_add(28.0955, -80.8450, 0, NULL);
    LS_EQ_STR(ls_marks_at(2)->name, "MARK 2");
}

LS_CASE(a_hand_edited_file_with_junk_loads_what_it_can)
{
    FILE *f = fopen(scratch(), "w");
    LS_CHECK(f != NULL);
    fputs("# notes\nM 28.1955 -80.9277 2 CAMP ONE\nM nonsense\nM 99 0 0 OFF MAP\n"
          "S 2 LINE A\nP 28.0955 -80.8450\nS 1 SHORT\nP 28.0955 -80.8450\nP 28.1955 -80.8450\n", f);
    fclose(f);
    ls_marks_use_file(scratch());
    LS_EQ_INT(ls_marks_count(), 1);
    LS_EQ_STR(ls_marks_at(0)->name, "CAMP ONE");
    /* LINE A lost its second point, so it is not a line. */
    LS_EQ_INT(ls_sketch_count(), 1);
    LS_EQ_STR(ls_sketch_at(0)->name, "SHORT");
}

LS_CASE(delete_and_rename_keep_the_list_in_order)
{
    fresh();
    ls_marks_add(28.0955, -80.8450, 0, "A");
    ls_marks_add(28.1955, -80.8450, 0, "B");
    ls_marks_add(28.2955, -80.8450, 0, "C");
    LS_CHECK(ls_marks_delete(1));
    LS_EQ_STR(ls_marks_at(1)->name, "C");
    LS_CHECK(!ls_marks_rename(0, "   "));
    LS_CHECK(ls_marks_rename(0, "ALPHA"));
    LS_EQ_STR(ls_marks_at(0)->name, "ALPHA");
    LS_CHECK(!ls_marks_set_icon(0, LS_MARK__COUNT));
}

LS_CASE(full_sketch_list_keeps_unfinished_line) {
    fresh();
    for(int i=0;i<LS_SKETCH_MAX;i++) {
        ls_sketch_begin();ls_sketch_add_point(28,-81);ls_sketch_add_point(29,-81);
        LS_EQ_INT(i,ls_sketch_finish());
    }
    ls_sketch_begin();ls_sketch_add_point(28,-81);ls_sketch_add_point(29,-81);
    LS_EQ_INT(-2,ls_sketch_finish());LS_CHECK(ls_sketch_drawing());
    LS_EQ_INT(2,ls_sketch_open()->n);ls_sketch_delete(0);
    LS_EQ_INT(LS_SKETCH_MAX-1,ls_sketch_finish());
}
LS_CASE(interrupted_replacement_recovers_previous_file) {
    fresh();ls_marks_add(28,-81,0,"PREVIOUS");LS_CHECK(ls_marks_save());
    char backup[540],tmp[540];snprintf(backup,sizeof(backup),"%s.bak",scratch());
    snprintf(tmp,sizeof(tmp),"%s.new",scratch());remove(backup);
    LS_EQ_INT(0,rename(scratch(),backup));
    FILE *f=fopen(tmp,"w");LS_CHECK(f!=NULL);fputs("M 28 -81",f);fclose(f);
    ls_marks_reload();LS_EQ_STR("PREVIOUS",ls_marks_at(0)->name);
    LS_CHECK(ls_marks_rename(0,"RECOVERED"));LS_CHECK(ls_marks_save());
    ls_marks_reload();LS_EQ_STR("RECOVERED",ls_marks_at(0)->name);
    remove(backup);remove(tmp);
}

LS_CASE(selection_move_rename_delete_persist) {
    fresh();
    ls_marks_add(28,-81,0,"A");ls_marks_add(29,-82,0,"B");
    uint32_t a=ls_marks_at(0)->id,b=ls_marks_at(1)->id;
    LS_EQ_INT(ls_marks_next(0),0);LS_EQ_INT(ls_marks_next(a),1);LS_EQ_INT(ls_marks_next(b),0);
    LS_CHECK(ls_marks_move(1,45.12345,-73.54321));
    LS_CHECK(!ls_marks_move(1,NAN,0));LS_CHECK(!ls_marks_move(1,86,0));
    LS_CHECK(ls_marks_rename(1,"CAMP"));LS_CHECK(ls_marks_delete(0));
    LS_EQ_UINT(ls_marks_at(0)->id,b);LS_EQ_INT(ls_marks_next(a),0);
    LS_CHECK(ls_marks_save());ls_marks_reload();
    LS_EQ_INT(ls_marks_count(),1);LS_EQ_STR(ls_marks_at(0)->name,"CAMP");
    LS_NEAR(ls_marks_at(0)->lat,45.12345,1e-6);LS_NEAR(ls_marks_at(0)->lon,-73.54321,1e-6);
    ls_marks_clear();LS_CHECK(ls_marks_save());ls_marks_reload();LS_EQ_INT(ls_marks_count(),0);
    fresh();
}
