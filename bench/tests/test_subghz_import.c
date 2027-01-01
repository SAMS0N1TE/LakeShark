/* Bringing a folder or a .zip into the library of .sub files. */
#include "ls_test.h"
#include "subghz_import.h"
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CARD "sgi_test"
#define ROOT CARD "/subghz"
#define ZIP  CARD "/Flipper-main.zip"

/* A RAW file of 400 pulses, deflated by zlib at level 9. */
#define DEF_SIZE 1929
#define DEF_CRC  0x6b4f0557u
static const unsigned char DEF[] = {
    237, 204, 205, 10, 2, 33, 16, 0, 224, 187, 79, 49, 47, 176, 96, 109, 5, 122, 91, 8, 183, 91, 81, 80,
    199, 48, 25, 72, 18, 53, 127, 14, 246, 244, 41, 75, 47, 17, 14, 204, 48, 204, 55, 51, 66, 27, 76,
    197, 35, 7, 97, 180, 247, 24, 224, 146, 31, 243, 243, 3, 231, 233, 6, 162, 34, 185, 98, 136, 218,
    89, 14, 43, 34, 2, 190, 51, 90, 85, 56, 108, 198, 145, 173, 105, 13, 114, 10, 24, 49, 213, 251, 28,
    244, 65, 154, 229, 124, 25, 30, 221, 107, 183, 165, 83, 44, 86, 213, 53, 151, 156, 114, 134, 183,
    207, 164, 230, 125, 47, 147, 228, 192, 40, 133, 97, 172, 165, 229, 192, 126, 77, 43, 157, 58, 117,
    234, 212, 169, 211, 191, 19, 249, 2};

static uint64_t room = 1ull << 30;
static uint64_t room_hook(uint32_t *cluster) { *cluster = 32768; return room; }
static char moved_from[200], moved_to[200];
static void moved_hook(const char *a, const char *b) { snprintf(moved_from, 200, "%s", a); snprintf(moved_to, 200, "%s", b); }

static void text(char *t, size_t n, int mark)
{
    snprintf(t, n, "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
             "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: 400 -400 400 -400 400 -400 400 -%d\n", mark);
}
static void put(const char *path, int mark)
{
    char t[300];
    text(t, sizeof(t), mark);
    FILE *f = fopen(path, "wb");
    LS_CHECK_MSG(f != NULL, "%s", path);
    if (f) { fputs(t, f); fclose(f); }
}
static bool is(const char *path, int mark)
{
    char want[300], got[300] = "";
    text(want, sizeof(want), mark);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    got[fread(got, 1, sizeof(got) - 1, f)] = 0;
    fclose(f);
    return !strcmp(want, got);
}
static bool there(const char *path) { struct stat st; return stat(path, &st) == 0; }

/* ---- a small writer of archives */
static FILE *z;
static unsigned char cd[65536];
static unsigned cdn, entries;
static void u16(unsigned char *p, unsigned v) { p[0] = v & 255; p[1] = v >> 8 & 255; }
static void u32(unsigned char *p, unsigned v) { u16(p, v & 0xffff); u16(p + 2, v >> 16); }
static void zip_begin(const char *path) { z = fopen(path, "wb"); cdn = entries = 0; }
static void zip_raw(const char *name, const void *data, unsigned size, unsigned full, unsigned crc, unsigned method, unsigned flags)
{
    unsigned char h[30] = {'P', 'K', 3, 4}, *c = cd + cdn;
    const unsigned off = (unsigned)ftell(z), nl = (unsigned)strlen(name);
    u16(h + 4, 20); u16(h + 6, flags); u16(h + 8, method); u32(h + 14, crc); u32(h + 18, size); u32(h + 22, full); u16(h + 26, nl); u16(h + 28, 4);
    fwrite(h, 1, 30, z); fwrite(name, 1, nl, z); fwrite("\0\0\0\0", 1, 4, z); fwrite(data, 1, size, z);
    memset(c, 0, 46); memcpy(c, "PK\1\2", 4);
    u16(c + 8, flags); u16(c + 10, method); u32(c + 16, crc); u32(c + 20, size); u32(c + 24, full); u16(c + 28, nl); u32(c + 42, off);
    memcpy(c + 46, name, nl);
    cdn += 46 + nl; entries++;
}
static void zip_put(const char *name, int mark)
{
    char t[300];
    unsigned char d[320];
    text(t, sizeof(t), mark);
    const unsigned n = (unsigned)strlen(t), crc = sgl_crc32(0, t, n);
    if (mark & 1) { zip_raw(name, t, n, n, crc, 0, 0); return; }
    d[0] = 1; u16(d + 1, n); u16(d + 3, ~n & 0xffff); memcpy(d + 5, t, n);       /* one stored block of DEFLATE */
    zip_raw(name, d, n + 5, n, crc, 8, 0);
}
static void zip_end(void)
{
    unsigned char e[22] = {'P', 'K', 5, 6};
    const unsigned at = (unsigned)ftell(z);
    fwrite(cd, 1, cdn, z);
    u16(e + 8, entries); u16(e + 10, entries); u32(e + 12, cdn); u32(e + 16, at); u16(e + 20, 7);
    fwrite(e, 1, 22, z); fwrite("comment", 1, 7, z); fclose(z);
}

static void library(void) { sgl_open(ROOT, NULL); while (sgl_step()) { } }
static void wipe(void)
{
    sgi_close(); sgl_close();
    (void)system("rmdir /s /q " CARD " 2>nul");
    _mkdir(CARD); _mkdir(ROOT);
    static const sgi_hooks_t H = {room_hook, moved_hook};
    sgi_hooks(&H);
    room = 1ull << 30;
    moved_from[0] = 0;
}
static sgi_status_t st;
static sgi_phase_t until(sgi_phase_t a)
{
    for (int i = 0; i < 100000; i++) {
        sgi_status(&st);
        if (st.phase == a || st.phase >= SGI_DONE) break;
        if (!sgi_step() && !sgl_step() && st.phase != SGI_LISTING) break;
    }
    sgi_status(&st);
    return st.phase;
}
static sgi_phase_t look_at(const char *path, const char *into)
{
    library();
    LS_CHECK(sgi_open(path, into));
    return until(SGI_READY);
}
static sgi_phase_t bring(void)
{
    sgi_start();
    const sgi_phase_t p = until(SGI_DONE);
    while (sgl_step()) { }
    return p;
}
static unsigned in_library(void)
{
    sgl_status_t s;
    sgl_check_all();
    while (sgl_step()) { }
    sgl_status(&s);
    return s.files;
}

LS_CASE(names_are_made_fit_for_the_card)
{
    static const struct { const char *in, *out; } T[] = {
        {"Gate.sub", "Gate.sub"}, {"a<b>:\"|?*.sub", "a_b______.sub"}, {"end. ", "end"}, {" lead.sub", "lead.sub"},
        {"CON", "_CON"}, {"com1.sub", "_com1.sub"}, {"T\x01\x1fx.sub", "T__x.sub"}, {"caf\xc3\xa9.sub", "caf_.sub"}, {"console.sub", "console.sub"}};
    char o[64];
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        LS_CHECK(sgi_clean(T[i].in, strlen(T[i].in), o, sizeof(o)));
        LS_CHECK_MSG(!strcmp(o, T[i].out), "%s -> %s, not %s", T[i].in, o, T[i].out);
    }
    LS_CHECK(!sgi_clean("..", 2, o, sizeof(o)));
    LS_CHECK(!sgi_clean("...", 3, o, sizeof(o)));
    LS_CHECK(!sgi_clean("", 0, o, sizeof(o)));
    char longish[200];
    memset(longish, 'x', 150); strcpy(longish + 150, ".sub");
    LS_CHECK(sgi_clean(longish, 154, o, sizeof(o)));
    LS_CHECK(strlen(o) < sizeof(o) && !strcmp(o + strlen(o) - 4, ".sub"));
}

LS_CASE(a_github_archive_comes_in_with_its_folders)
{
    wipe();
    zip_begin(ZIP);
    zip_raw("Flipper-main/", "", 0, 0, 0, 0, 0);
    zip_raw("Flipper-main/ReadMe.md", "hello", 5, 5, sgl_crc32(0, "hello", 5), 0, 0);
    zip_raw("Flipper-main/Sub-GHz/", "", 0, 0, 0, 0, 0);
    zip_put("Flipper-main/Sub-GHz/Garages/Linear/open.sub", 500);
    zip_put("Flipper-main/Sub-GHz/Garages/close.sub", 501);
    zip_put("Flipper-main/Sub-GHz/Fans/fast.sub", 502);
    zip_raw("Flipper-main/Sub-GHz/Fans/real.sub", DEF, sizeof(DEF), DEF_SIZE, DEF_CRC, 8, 0);
    zip_raw("__MACOSX/Flipper-main/Sub-GHz/Fans/._fast.sub", "x", 1, 1, 0, 0, 0);
    zip_end();
    LS_EQ_INT(look_at(ZIP, NULL), SGI_READY);
    LS_EQ_INT(st.files, 4); LS_EQ_INT(st.todo, 4); LS_EQ_INT(st.known, 0); LS_EQ_INT(st.others, 2);
    LS_CHECK_MSG(!strcmp(st.into, "Sub-GHz"), "%s", st.into);
    LS_CHECK(st.need >= 4 * 32768u);
    LS_EQ_INT(in_library(), 0);                             /* looking changes nothing */
    LS_EQ_INT(bring(), SGI_DONE);
    LS_EQ_INT(st.done, 4); LS_EQ_INT(st.failed, 0);
    LS_CHECK(is(ROOT "/Sub-GHz/Garages/Linear/open.sub", 500) && is(ROOT "/Sub-GHz/Garages/close.sub", 501));
    LS_CHECK(is(ROOT "/Sub-GHz/Fans/fast.sub", 502));
    const uint16_t id = sgl_file_at(ROOT "/Sub-GHz/Fans/real.sub");
    LS_CHECK(id != SGL_NONE);
    if (id != SGL_NONE) { LS_EQ_UINT(sgl_model()->file[id].crc, DEF_CRC); LS_EQ_INT(sgl_model()->file[id].edges, 400); }
    sgl_status_t l;
    sgl_status(&l);
    LS_EQ_INT(l.opened, 0);                                 /* the facts came along with the files */
    LS_EQ_INT(in_library(), 4);
    LS_CHECK(!there(ROOT "/.lib/part") && !there(ROOT "/.lib/import"));
}

LS_CASE(names_that_lead_outside_are_left_out)
{
    wipe();
    zip_begin(ZIP);
    zip_put("../../evil1.sub", 600);
    zip_put("a/../../evil2.sub", 601);
    zip_put("/etc/evil3.sub", 602);
    zip_put("C:\\evil4.sub", 603);
    zip_put("a\\..\\..\\evil5.sub", 604);
    zip_put("a\\b\\good.sub", 605);
    zip_put("a/b:c?/go*od.sub", 606);
    zip_end();
    LS_EQ_INT(look_at(ZIP, "New"), SGI_READY);
    LS_EQ_INT(st.unsafe, 5); LS_EQ_INT(st.files, 2);
    LS_EQ_INT(bring(), SGI_DONE);
    LS_CHECK(is(ROOT "/New/b/good.sub", 605) && is(ROOT "/New/b_c_/go_od.sub", 606));
    LS_CHECK(!there("evil1.sub") && !there(CARD "/evil1.sub") && !there(CARD "/evil2.sub") && !there("/etc/evil3.sub") && !there(ROOT "/evil2.sub"));
    LS_EQ_INT(in_library(), 2);
}

LS_CASE(nothing_is_written_over_and_the_same_bytes_come_once)
{
    wipe();
    _mkdir(ROOT "/Set");
    put(ROOT "/Set/gate.sub", 700);
    put(ROOT "/elsewhere.sub", 701);
    zip_begin(ZIP);
    zip_put("gate.sub", 702);                               /* another signal by that name */
    zip_put("GATE.SUB", 703);                               /* one name to a FAT card */
    zip_put("other name.sub", 701);                         /* the library has it */
    zip_put("x/first.sub", 704);
    zip_put("x/second.sub", 704);                           /* twice in the archive */
    zip_end();
    LS_EQ_INT(look_at(ZIP, "Set"), SGI_READY);
    LS_EQ_INT(st.files, 5); LS_EQ_INT(st.known, 1); LS_EQ_INT(st.twice, 1); LS_EQ_INT(st.todo, 3);
    LS_EQ_INT(bring(), SGI_DONE);
    LS_EQ_INT(st.renamed, 2);
    LS_CHECK(is(ROOT "/Set/gate.sub", 700) && is(ROOT "/Set/gate_2.sub", 702) && is(ROOT "/Set/GATE_3.SUB", 703));
    LS_CHECK(is(ROOT "/Set/x/first.sub", 704) && !there(ROOT "/Set/x/second.sub") && !there(ROOT "/Set/other name.sub"));
    LS_EQ_INT(in_library(), 5);
    /* The same archive again brings nothing. */
    sgi_close();
    LS_EQ_INT(look_at(ZIP, "Set"), SGI_READY);
    LS_EQ_INT(st.todo, 0); LS_EQ_INT(st.known, 5);
}

LS_CASE(an_import_goes_on_after_the_power_was_cut)
{
    wipe();
    char n[64];
    zip_begin(ZIP);
    for (int i = 0; i < 40; i++) { snprintf(n, sizeof(n), "Repo/d%d/s%02d.sub", i % 7, i); zip_put(n, 800 + i); }
    zip_end();
    LS_EQ_INT(look_at(ZIP, NULL), SGI_READY);
    sgi_start();
    for (int i = 0; i < 1000 && st.done < 17; i++) { sgi_step(); sgi_status(&st); }
    LS_EQ_INT(st.done, 17);
    /* The cut: memory gone, half a file in the scratch place. */
    sgi_close(); sgl_close();
    FILE *f = fopen(ROOT "/.lib/part", "wb");
    if (f) { fputs("Filetype: Flip", f); fclose(f); }
    library();
    sgi_left_t left;
    LS_CHECK(sgi_left(&left));
    LS_CHECK(!strcmp(left.source, ZIP) && !strcmp(left.into, "Repo"));
    LS_EQ_INT(left.total, 40);
    LS_EQ_INT(look_at(left.source, left.into), SGI_READY);
    LS_EQ_INT(st.known, 17); LS_EQ_INT(st.todo, 23);
    LS_EQ_INT(bring(), SGI_DONE);
    LS_EQ_INT(st.renamed, 0);
    LS_EQ_INT(in_library(), 40);
    for (int i = 0; i < 40; i++) { snprintf(n, sizeof(n), ROOT "/Repo/d%d/s%02d.sub", i % 7, i); LS_CHECK_MSG(is(n, 800 + i), "%s", n); }
    LS_CHECK(!sgi_left(&left));
}

LS_CASE(pause_holds_and_cancel_keeps_what_is_there)
{
    wipe();
    char n[64];
    zip_begin(ZIP);
    for (int i = 0; i < 20; i++) { snprintf(n, sizeof(n), "s%02d.sub", i); zip_put(n, 900 + i); }
    zip_end();
    look_at(ZIP, "P");
    sgi_start();
    for (int i = 0; i < 5; i++) sgi_step();
    sgi_pause(true);
    sgi_step();
    sgi_status(&st);
    const unsigned at = st.done;
    LS_EQ_INT(st.phase, SGI_PAUSED);
    for (int i = 0; i < 5; i++) LS_CHECK(!sgi_step());
    sgi_status(&st);
    LS_EQ_INT(st.done, at);
    sgi_pause(false);
    sgi_step(); sgi_step();
    sgi_cancel();
    while (sgi_step()) { }
    sgi_status(&st);
    LS_EQ_INT(st.phase, SGI_CANCELLED);
    LS_CHECK(st.done > at && st.done < 20);
    LS_EQ_INT(in_library(), st.done);
    sgi_left_t left;
    LS_CHECK(!sgi_left(&left));
}

LS_CASE(a_full_card_is_said_before_anything_is_written)
{
    wipe();
    zip_begin(ZIP); zip_put("a.sub", 1000); zip_put("b.sub", 1001); zip_end();
    room = 100000;
    LS_EQ_INT(look_at(ZIP, "F"), SGI_READY);
    LS_CHECK(st.need > st.room);
    sgi_start();
    until(SGI_DONE);
    LS_CHECK(st.phase == SGI_READY && st.why[0]);
    LS_CHECK(!there(ROOT "/F"));
}

LS_CASE(damaged_and_locked_entries_do_not_come_in)
{
    wipe();
    char t[300];
    text(t, sizeof(t), 1100);
    zip_begin(ZIP);
    zip_raw("bad crc.sub", t, (unsigned)strlen(t), (unsigned)strlen(t), 0x1234, 0, 0);
    zip_raw("short.sub", DEF, sizeof(DEF) / 2, DEF_SIZE, DEF_CRC, 8, 0);
    zip_raw("bomb.sub", DEF, sizeof(DEF), 100, DEF_CRC, 8, 0);
    zip_raw("locked.sub", t, 10, 10, 1, 0, 1);
    zip_raw("lzma.sub", t, 10, 10, 1, 14, 0);
    zip_put("good.sub", 1101);
    zip_end();
    LS_EQ_INT(look_at(ZIP, "D"), SGI_READY);
    LS_EQ_INT(st.locked, 2); LS_EQ_INT(st.files, 4);
    LS_EQ_INT(bring(), SGI_DONE);
    LS_EQ_INT(st.done, 1); LS_EQ_INT(st.failed, 3);
    LS_CHECK(is(ROOT "/D/good.sub", 1101));
    LS_EQ_INT(in_library(), 1);
}

LS_CASE(what_is_no_archive_is_refused_with_its_reason)
{
    wipe();
    put(ZIP, 5);
    library();
    sgi_open(ZIP, NULL);
    LS_EQ_INT(until(SGI_READY), SGI_FAILED);
    LS_CHECK(st.why[0]);
    sgi_close();
    zip_begin(ZIP); zip_put("a.sub", 1000); zip_put("b.sub", 1001); zip_end();
    truncate(ZIP, 500);
    sgi_open(ZIP, NULL);
    LS_EQ_INT(until(SGI_READY), SGI_FAILED);
    sgi_close();
    sgi_open(CARD "/nothing here", NULL);
    LS_EQ_INT(until(SGI_READY), SGI_FAILED);
}

LS_CASE(a_folder_on_the_card_moves_in_whole)
{
    wipe();
    _mkdir(CARD "/Flipper"); _mkdir(CARD "/Flipper/Sub-GHz"); _mkdir(CARD "/Flipper/Sub-GHz/Gates"); _mkdir(CARD "/Flipper/NFC");
    put(CARD "/Flipper/Sub-GHz/Gates/a.sub", 1200);
    put(CARD "/Flipper/Sub-GHz/b.sub", 1201);
    LS_EQ_INT(look_at(CARD "/Flipper", NULL), SGI_READY);
    LS_CHECK(!strcmp(st.into, "Sub-GHz"));
    LS_EQ_INT(st.todo, 2); LS_EQ_INT((int)st.need, 0);
    LS_EQ_INT(bring(), SGI_DONE);
    LS_CHECK(is(ROOT "/Sub-GHz/Gates/a.sub", 1200) && is(ROOT "/Sub-GHz/b.sub", 1201));
    LS_CHECK(!there(CARD "/Flipper/Sub-GHz") && there(CARD "/Flipper/NFC"));
    LS_CHECK(!strcmp(moved_from, CARD "/Flipper/Sub-GHz") && !strcmp(moved_to, ROOT "/Sub-GHz"));
    sgl_status_t l;
    sgl_status(&l);
    LS_EQ_INT(l.files, 2); LS_EQ_INT(l.opened, 0);
    LS_EQ_INT(in_library(), 2);
}

LS_CASE(a_folder_with_known_files_leaves_those_where_they_are)
{
    wipe();
    _mkdir(CARD "/Mine"); _mkdir(CARD "/Mine/Gates"); _mkdir(ROOT "/Mine"); _mkdir(ROOT "/Mine/Gates");
    put(ROOT "/Mine/Gates/a.sub", 1300);
    put(CARD "/Mine/Gates/a.sub", 1301);
    put(CARD "/Mine/Gates/same.sub", 1300);
    put(CARD "/Mine/c.sub", 1302);
    LS_EQ_INT(look_at(CARD "/Mine", NULL), SGI_READY);
    LS_EQ_INT(st.known, 1); LS_EQ_INT(st.todo, 2);
    LS_EQ_INT(bring(), SGI_DONE);
    LS_CHECK(is(ROOT "/Mine/Gates/a.sub", 1300) && is(ROOT "/Mine/Gates/a_2.sub", 1301) && is(ROOT "/Mine/c.sub", 1302));
    LS_CHECK(is(CARD "/Mine/Gates/same.sub", 1300) && !there(CARD "/Mine/c.sub"));
    LS_EQ_INT(in_library(), 3);
}

LS_CASE(the_library_itself_is_no_source)
{
    wipe();
    library();
    LS_CHECK(!sgi_open(ROOT, NULL));
    LS_CHECK(!sgi_open(ROOT "/Sub", NULL));
    LS_CHECK(!sgi_open(CARD, NULL));
}
