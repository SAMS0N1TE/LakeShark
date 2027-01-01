/* The library of .sub files: folders, facts, and the index beside them. */
#include "ls_test.h"
#include "subghz_lib.h"
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

#define ROOT "sgl_test/subghz"
#define REC  "sgl_test/rec"

static const char *const RAW_OK = "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: %lu\n"
    "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: 400 -400 400 -400 400 -400 400 -%d\n";

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    LS_CHECK_MSG(f != NULL, "%s", path);
    if (f) { fputs(text, f); fclose(f); }
}
static void put_raw(const char *path, unsigned long hz, int last)
{
    char t[400];
    snprintf(t, sizeof(t), RAW_OK, hz, last);
    put(path, t);
}
static void key_file(char *t, size_t n, const char *proto, int bits, const char *key)
{
    snprintf(t, n, "Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
             "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: %s\nBit: %d\nKey: %s\nTE: 350\n", proto, bits, key);
}
static void wipe(void) { sgl_close(); (void)system("rmdir /s /q sgl_test 2>nul"); }
static int run(void)
{
    int n = 0;
    while (sgl_step() && n < 200000) n++;
    LS_CHECK(n < 200000);
    return n;
}
static void fresh(void)
{
    char t[400];
    wipe();
    _mkdir("sgl_test"); _mkdir(ROOT); _mkdir(REC);
    _mkdir(ROOT "/Garage"); _mkdir(ROOT "/Garage/North"); _mkdir(ROOT "/Empty"); _mkdir(ROOT "/Fans");
    put_raw(ROOT "/top.sub", 433920000, 401);
    put_raw(ROOT "/Garage/open.sub", 315000000, 402);
    put_raw(ROOT "/Garage/North/Gate 7.sub", 868350000, 403);
    key_file(t, sizeof(t), "Princeton", 24, "00 00 00 00 00 12 34 56"); put(ROOT "/Fans/fast.sub", t);
    key_file(t, sizeof(t), "KeeLoq", 64, "01 02 03 04 05 06 07 08"); put(ROOT "/Fans/rolling.sub", t);
    put(ROOT "/Fans/ReadMe.md", "no signal");
    put_raw(REC "/caught.sub", 433920000, 404);
    sgl_open(ROOT, REC);
    run();
}
static const sgl_file_t *at(const char *path)
{
    const uint16_t id = sgl_file_at(path);
    LS_CHECK_MSG(id != SGL_NONE, "%s is not in the library", path);
    return id == SGL_NONE ? NULL : &sgl_model()->file[id];
}
static sgl_view_t v;
static const char *name(int i)
{
    const sgl_model_t *m = sgl_model();
    return i >= v.n ? "" : m->names + (i < v.folders ? m->folder[v.id[i]].name : m->file[v.id[i]].name);
}

LS_CASE(the_whole_tree_is_found_with_its_facts)
{
    fresh();
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.phase, SGL_READY);
    LS_EQ_INT(st.files, 6);
    LS_EQ_INT(st.folders, 4);
    LS_EQ_INT(st.opened, 6);
    const sgl_file_t *f = at(ROOT "/Garage/North/Gate 7.sub");
    if (f) { LS_EQ_UINT(f->freq_hz, 868350000); LS_EQ_INT(f->mod, SGM_OOK); LS_EQ_INT(f->why, SGW_OK); LS_EQ_INT(f->edges, 8); }
    f = at(ROOT "/Fans/rolling.sub");
    if (f) { LS_EQ_INT(f->why, SGW_ROLLING); LS_CHECK(f->flags & SGF_KEY); }
    f = at(ROOT "/Fans/fast.sub");
    if (f) { LS_EQ_INT(f->why, SGW_OK); LS_CHECK(!strcmp(sgl_model()->proto[f->proto], "Princeton")); }
    LS_CHECK(at(REC "/caught.sub") != NULL);
    const uint16_t g = sgl_folder_at(ROOT "/Garage");
    LS_EQ_INT(sgl_model()->folder[g].files, 1);
    LS_EQ_INT(sgl_model()->folder[g].total, 2);
}

LS_CASE(the_second_start_opens_no_file_that_did_not_change)
{
    fresh();
    sgl_close();
    sgl_open(ROOT, REC);
    run();
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.opened, 0);
    LS_EQ_INT(st.files, 6);
    /* One changed, one gone, one new: two are opened. */
    put_raw(ROOT "/Garage/open.sub", 390000000, 40300);
    unlink(ROOT "/top.sub");
    put_raw(ROOT "/Empty/new.sub", 433920000, 777);
    sgl_close();
    sgl_open(ROOT, REC);
    run();
    sgl_status(&st);
    LS_EQ_INT(st.opened, 2);
    LS_EQ_INT(st.files, 6);
    LS_CHECK(sgl_file_at(ROOT "/top.sub") == SGL_NONE);
    const sgl_file_t *f = at(ROOT "/Garage/open.sub");
    if (f) LS_EQ_UINT(f->freq_hz, 390000000);
}

LS_CASE(a_broken_index_is_built_again)
{
    fresh();
    sgl_close();
    FILE *f = fopen(ROOT "/.lib/index", "r+b");
    LS_CHECK(f != NULL);
    if (f) { fseek(f, 700, SEEK_SET); fputc(0x5a, f); fputc(0x5a, f); fclose(f); }
    sgl_open(ROOT, REC);
    run();
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.opened, 6);
    sgl_close();
    truncate(ROOT "/.lib/index", 300);
    sgl_open(ROOT, REC);
    run();
    sgl_status(&st);
    LS_EQ_INT(st.files, 6);
    LS_EQ_INT(st.opened, 6);
}

LS_CASE(power_lost_between_the_two_renames_keeps_the_index)
{
    fresh();
    sgl_close();
    LS_EQ_INT(rename(ROOT "/.lib/index", ROOT "/.lib/index.new"), 0);
    sgl_open(ROOT, REC);
    run();
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.opened, 0);
}

LS_CASE(search_goes_by_words_folders_and_frequency)
{
    fresh();
    sgl_query_t q = {.what = SGV_ALL};
    LS_CHECK(sgl_view(&v, &q)); LS_EQ_INT(v.n, 6); LS_EQ_INT(v.folders, 0);
    strcpy(q.text, "gate"); sgl_view(&v, &q); LS_EQ_INT(v.n, 1); LS_CHECK(!strcmp(name(0), "Gate 7.sub"));
    strcpy(q.text, "GARAGE"); sgl_view(&v, &q); LS_EQ_INT(v.n, 2);
    q.what = SGV_FOLDER;                                            /* from the top it finds the folder too */
    sgl_view(&v, &q); LS_EQ_INT(v.folders, 1); LS_EQ_INT(v.n, 3);
    q.what = SGV_ALL;
    strcpy(q.text, "garage 868"); sgl_view(&v, &q); LS_EQ_INT(v.n, 1);
    strcpy(q.text, "433.92"); sgl_view(&v, &q); LS_EQ_INT(v.n, 4);
    strcpy(q.text, "nothing"); sgl_view(&v, &q); LS_EQ_INT(v.n, 0);
}

LS_CASE(a_folder_page_sorts_and_filters)
{
    fresh();
    sgl_query_t q = {.what = SGV_FOLDER};
    sgl_view(&v, &q);
    LS_EQ_INT(v.folders, 3); LS_EQ_INT(v.n, 5);             /* and REC's own recording at the top */
    LS_CHECK(!strcmp(name(0), "Empty") && !strcmp(name(1), "Fans") && !strcmp(name(2), "Garage"));
    LS_CHECK(!strcmp(name(3), "caught.sub") && !strcmp(name(4), "top.sub"));
    q.band = SGB_868;
    sgl_view(&v, &q); LS_EQ_INT(v.n, 1);                    /* a filter looks below the folder */
    q.band = 0; q.kind = SGK_ONLY_KEY;
    sgl_view(&v, &q); LS_EQ_INT(v.n, 2);
    q.sendable = true; q.ranges = 1; q.range[0] = (sgl_range_t){400000000, 500000000, true, true};
    sgl_view(&v, &q); LS_EQ_INT(v.n, 1); LS_CHECK(!strcmp(name(0), "fast.sub"));
    q.kind = 0;
    sgl_view(&v, &q); LS_EQ_INT(v.n, 3);
    q = (sgl_query_t){.what = SGV_ALL, .sort = SGS_FREQ};
    sgl_view(&v, &q); LS_CHECK(!strcmp(name(0), "open.sub") && !strcmp(name(5), "Gate 7.sub"));
    q.folder = sgl_folder_at(ROOT "/Garage"); q.what = SGV_FOLDER; q.sort = SGS_SIZE;
    sgl_view(&v, &q); LS_EQ_INT(v.folders, 1); LS_EQ_INT(v.n, 2);
}

LS_CASE(a_move_and_a_rename_need_no_reading)
{
    fresh();
    sgl_favourite(sgl_file_at(ROOT "/top.sub"), true);
    sgl_sent(ROOT "/Garage/open.sub");
    LS_EQ_INT(rename(ROOT "/top.sub", ROOT "/Fans/top 2.sub"), 0);
    sgl_moved(ROOT "/top.sub", ROOT "/Fans/top 2.sub");
    LS_EQ_INT(rename(ROOT "/Garage", ROOT "/Empty/Doors"), 0);
    sgl_moved(ROOT "/Garage", ROOT "/Empty/Doors");
    LS_CHECK(at(ROOT "/Fans/top 2.sub") && at(ROOT "/Empty/Doors/North/Gate 7.sub"));
    LS_EQ_INT(sgl_model()->folder[sgl_folder_at(ROOT "/Empty")].total, 2);
    run();
    sgl_close();
    sgl_open(ROOT, REC);
    run();
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.opened, 0);
    LS_EQ_INT(st.files, 6);
    const sgl_file_t *f = at(ROOT "/Fans/top 2.sub");
    LS_CHECK(f && (f->flags & SGF_FAV));
    uint16_t id[4];
    LS_EQ_INT(sgl_recent(id, 4), 1);
    LS_EQ_INT(id[0], sgl_file_at(ROOT "/Empty/Doors/open.sub"));
    sgl_query_t q = {.what = SGV_FAVOURITE};
    sgl_view(&v, &q); LS_EQ_INT(v.n, 1);
}

LS_CASE(the_time_in_a_recorders_name_orders_it)
{
    uint32_t t = 0;
    LS_CHECK(sgl_stamp("lriq_2026-11-10T22-33-09Z.sub", &t)); LS_EQ_UINT(t, 1794349989u);
    LS_CHECK(!sgl_stamp("gate_2026-11-10.sub", &t) && !sgl_stamp("x_2026-13-10T22-33-09Z.sub", &t));
    wipe();
    _mkdir("sgl_test"); _mkdir(ROOT); _mkdir(REC);
    put_raw(ROOT "/LS_2026-11-24T19-34-04Z.sub", 433920000, 501);
    put_raw(ROOT "/b.sub", 433920000, 502);
    /* The card says the recording is the older one; its name says newer. */
    struct utimbuf a = {1795000000, 1795000000}, b = {1795400000, 1795400000};
    utime(ROOT "/LS_2026-11-24T19-34-04Z.sub", &a); utime(ROOT "/b.sub", &b);
    sgl_open(ROOT, REC);
    run();
    sgl_query_t q = {.what = SGV_ALL, .sort = SGS_NEW};
    sgl_view(&v, &q); LS_CHECK(!strcmp(name(0), "LS_2026-11-24T19-34-04Z.sub"));
    q.sort = SGS_OLD;
    sgl_view(&v, &q); LS_CHECK(!strcmp(name(0), "b.sub"));
}

LS_CASE(what_other_apps_wrote_is_found_on_the_next_visit)
{
    fresh();
    const unsigned was = sgl_epoch();
    put_raw(ROOT "/Garage/North/new one.sub", 433920000, 503);
    unlink(ROOT "/Fans/fast.sub");
    sgl_check_all();
    run();
    LS_CHECK(at(ROOT "/Garage/North/new one.sub") != NULL);
    LS_CHECK(sgl_file_at(ROOT "/Fans/fast.sub") == SGL_NONE);
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.opened, 1);                                /* the new one; the rest is known */
    LS_EQ_INT(sgl_epoch(), was);                            /* numbers held by the page still mean the same */
}

LS_CASE(many_moves_at_once_count_right_at_the_end)
{
    fresh();
    sgl_batch(true);
    LS_EQ_INT(rename(ROOT "/Fans/fast.sub", ROOT "/Empty/fast.sub"), 0);
    sgl_moved(ROOT "/Fans/fast.sub", ROOT "/Empty/fast.sub");
    unlink(ROOT "/Fans/rolling.sub");
    sgl_gone(ROOT "/Fans/rolling.sub");
    sgl_batch(false);
    LS_EQ_INT(sgl_model()->folder[sgl_folder_at(ROOT "/Empty")].total, 1);
    LS_EQ_INT(sgl_model()->folder[sgl_folder_at(ROOT "/Fans")].total, 0);
    run();
    LS_EQ_INT(sgl_model()->folder[sgl_folder_at(ROOT "/Empty")].total, 1);
}

LS_CASE(what_was_sent_before_the_library_loaded_is_kept)
{
    fresh();
    sgl_sent(ROOT "/top.sub");
    run();
    sgl_close();
    sgl_open(ROOT, REC);
    sgl_sent(ROOT "/Fans/fast.sub");                        /* the notes are not read yet */
    run();
    uint16_t id[4];
    LS_EQ_INT(sgl_recent(id, 4), 2);
    LS_EQ_INT(id[0], sgl_file_at(ROOT "/Fans/fast.sub"));
    LS_EQ_INT(id[1], sgl_file_at(ROOT "/top.sub"));
}

LS_CASE(a_deleted_folder_takes_its_files_along)
{
    fresh();
    (void)system("rmdir /s /q sgl_test\\subghz\\Garage");
    sgl_look(0);
    run();
    LS_CHECK(sgl_folder_at(ROOT "/Garage") == SGL_NONE);
    sgl_status_t st;
    sgl_status(&st);
    LS_EQ_INT(st.files, 4);
}

LS_CASE(the_same_bytes_are_found_by_size_and_crc)
{
    fresh();
    const sgl_file_t *f = at(ROOT "/Garage/open.sub");
    if (!f) return;
    LS_CHECK(f->flags & SGF_CRC);
    LS_EQ_INT(sgl_same_bytes(f->size, f->crc), sgl_file_at(ROOT "/Garage/open.sub"));
    LS_EQ_INT(sgl_same_bytes(f->size, f->crc ^ 1), SGL_NONE);
    LS_EQ_INT(sgl_same_bytes(f->size + 1, f->crc), SGL_NONE);
}

static sgl_file_t facts(const char *text, char proto[24])
{
    static sgl_reader_t r;
    sgl_file_t f = {0};
    sgl_read_begin(&r);
    for (size_t i = 0; text[i]; i++) sgl_read_feed(&r, text + i, 1);      /* any cut will do */
    sgl_read_end(&r, true, &f, proto);
    return f;
}
LS_CASE(the_streaming_reader_agrees_with_the_one_that_sends)
{
    static int32_t e[8192];
    static char line[SUBGHZ_FILE_LINE_BYTES];
    static char big[200000];
#define OOK "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\nPreset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
    int n = snprintf(big, sizeof(big), OOK);
    for (int i = 0; i < 5000; i++) n += snprintf(big + n, sizeof(big) - (size_t)n, "%s%d", i % 500 ? " " : i ? "\nRAW_Data: " : "RAW_Data: ", i % 2 ? -300 : 300);
    const char *const T[] = {
        OOK "RAW_Data: 400 -400 400 -400 400 -400 400 -400\n", OOK "RAW_Data: 400 -400 400 -400 400 -400 400 -400",
        OOK "RAW_Data: 400 -400 400 400 -400 400 -400 400 -400\n", OOK "RAW_Data: 400 -400 0 -400 400 -400 400 -400\n",
        OOK "RAW_Data: 400 -400\n", OOK "RAW_Data: 400 -400 400 x -400 400 -400 400 -400\r\n",
        OOK "RAW_Data: 400 -400 400\r\nRAW_Data: -400 400 -400 400 -400\r\n", OOK "RAW_Data: 9000000 -9000000 400 -400 400 -400 400 -400\n",
        OOK "RAW_Data: 400 -400 400 -400 - 400 -400 400 -400\n", "not a file\n", "", big};
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        char proto[24];
        subghz_file_t f;
        const sgl_file_t got = facts(T[i], proto);
        put("sgl_one.sub", T[i]);
        const bool ok = subghz_file_load("sgl_one.sub", &f, e, 8192, line, sizeof(line)) && subghz_file_is_ook(&f);
        LS_CHECK_MSG((got.why == SGW_OK) == ok, "file %d: why %d, the sender says %d", (int)i, got.why, ok);
    }
    unlink("sgl_one.sub");
}
