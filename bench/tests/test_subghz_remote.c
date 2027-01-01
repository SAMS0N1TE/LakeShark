#include "ls_test.h"
#include "subghz_remote.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <direct.h>

#define DIR_ "sgr_test"
static sgr_remote_t a, b;

static bool room(void)
{
    _mkdir(DIR_);
    sgr_new(&a, "Living room");
    a.cols = 3; a.hue = 5;
    sgr_button_t *k = sgr_add(&a, "Light: on");
    k->w = 2; k->h = 2; k->times = 4; k->gap_ms = 250; k->power = 3; k->hue = 6; k->steps = 2;
    strcpy(k->step[0].path, "/sdcard/subghz/lights/on.sub"); k->step[0].hz = 433920000;
    strcpy(k->step[1].path, "/sdcard/subghz/fan.sub"); k->step[1].hz = 315000000; k->step[1].iq = true;
    sgr_add(&a, "")->space = true;
    return sgr_save(DIR_ "/room" SGR_EXT, &a);
}

LS_CASE(a_remote_comes_back_as_it_was_saved)
{
    LS_CHECK(room());
    LS_CHECK(room());                                      /* over the one there */
    LS_CHECK(sgr_load(DIR_ "/room" SGR_EXT, &b));
    LS_CHECK(!memcmp(&a, &b, sizeof(a)));
}

LS_CASE(a_moved_file_or_folder_is_followed)
{
    unlink(DIR_ "/cut" SGR_EXT);
    LS_CHECK(room());
    LS_EQ_INT(sgr_repath(DIR_, "/sdcard/subghz/lights/o", "/x"), 0);
    LS_EQ_INT(sgr_repath(DIR_, "/sdcard/subghz/lights/on.sub", "/sdcard/subghz/lamp/hall.sub"), 1);
    LS_EQ_INT(sgr_repath(DIR_, "/sdcard/subghz/lamp/", "/sdcard/subghz/lamps/"), 1);
    LS_CHECK(sgr_load(DIR_ "/room" SGR_EXT, &b));
    LS_CHECK(!strcmp(b.b[0].step[0].path, "/sdcard/subghz/lamps/hall.sub"));
    LS_CHECK(!strcmp(b.b[0].step[1].path, "/sdcard/subghz/fan.sub"));
}

LS_CASE(a_save_cut_short_still_loads)
{
    LS_CHECK(room());
    unlink(DIR_ "/cut" SGR_EXT ".old");
    LS_CHECK(sgr_save(DIR_ "/cut" SGR_EXT, &a));
    unlink(DIR_ "/cut" SGR_EXT ".old");
    LS_CHECK(!rename(DIR_ "/cut" SGR_EXT, DIR_ "/cut" SGR_EXT ".old"));
    LS_CHECK(sgr_load(DIR_ "/cut" SGR_EXT, &b));
    LS_EQ_INT(b.n, a.n);
    /* put back under its name; the newer of the two when both are there */
    sgr_recover(DIR_);
    struct stat st;
    LS_CHECK(!stat(DIR_ "/cut" SGR_EXT, &st) && stat(DIR_ "/cut" SGR_EXT ".old", &st));
    LS_CHECK(!rename(DIR_ "/cut" SGR_EXT, DIR_ "/cut" SGR_EXT ".old"));
    snprintf(a.name, sizeof(a.name), "newer");
    LS_CHECK(sgr_save(DIR_ "/new" SGR_EXT, &a));
    LS_CHECK(!rename(DIR_ "/new" SGR_EXT, DIR_ "/cut" SGR_EXT ".new"));
    sgr_recover(DIR_);
    LS_CHECK(sgr_load(DIR_ "/cut" SGR_EXT, &b) && !strcmp(b.name, "newer"));
    LS_CHECK(stat(DIR_ "/cut" SGR_EXT ".old", &st) && stat(DIR_ "/cut" SGR_EXT ".new", &st));
    FILE *f = fopen(DIR_ "/other" SGR_EXT, "w");
    fputs("Filetype: Flipper SubGhz RAW File\nKey: x\n", f);
    fclose(f);
    LS_CHECK(!sgr_load(DIR_ "/other" SGR_EXT, &b));
}

LS_CASE(keys_fill_the_rows_and_never_overlap)
{
    for (int cols = 1; cols <= SGR_COLS; cols++) {
        sgr_new(&a, "x");
        a.cols = (uint8_t)cols;
        for (int i = 0; i < SGR_BUTTONS; i++) {
            sgr_button_t *k = sgr_add(&a, "k");
            k->w = (uint8_t)(1 + i * 7 % SGR_COLS);
            k->h = (uint8_t)(1 + i % 2);
        }
        LS_CHECK(!sgr_add(&a, "one too many"));
        sgr_places_t p;
        sgr_place(&a, &p);
        bool taken[SGR_ROWS + 4][SGR_COLS] = {{0}};
        for (int i = 0; i < a.n; i++) {
            const int w = a.b[i].w > cols ? cols : a.b[i].w;
            LS_CHECK(p.col[i] + w <= cols);
            LS_CHECK(p.row[i] + a.b[i].h <= p.rows);
            for (int y = 0; y < a.b[i].h; y++) for (int x = 0; x < w; x++) {
                LS_CHECK(!taken[p.row[i] + y][p.col[i] + x]);
                taken[p.row[i] + y][p.col[i] + x] = true;
            }
        }
    }
}

LS_CASE(keys_move_copy_and_go)
{
    sgr_new(&a, "x");
    sgr_add(&a, "a"); sgr_add(&a, "b"); sgr_add(&a, "c");
    LS_CHECK(sgr_move(&a, 0, 2));
    LS_CHECK(a.b[0].label[0] == 'b' && a.b[1].label[0] == 'c' && a.b[2].label[0] == 'a');
    LS_CHECK(sgr_move(&a, 2, 0));
    LS_CHECK(sgr_copy(&a, 1));
    LS_CHECK(a.n == 4 && a.b[1].label[0] == 'b' && a.b[2].label[0] == 'b' && a.b[3].label[0] == 'c');
    LS_CHECK(sgr_remove(&a, 0));
    LS_CHECK(a.n == 3 && a.b[0].label[0] == 'b');
    LS_CHECK(!sgr_move(&a, 0, 3));
}

