/* The quick look: what it says is in a file, read a piece at a time. */
#include "ls_test.h"
#include "files_look.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static look_t L;
static void put(const char *path, const void *data, size_t n) { FILE *f = fopen(path, "wb"); fwrite(data, 1, n, f); fclose(f); }
static int run(void) { int n = 0; while (look_step(&L) && n < 10000) n++; return n; }
static void u16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void u32(uint8_t *p, uint32_t v) { u16(p, v & 0xffff); u16(p + 2, v >> 16); }

LS_CASE(a_capture_shows_its_frequency_and_pulses)
{
    const char *t = "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\nPreset: FuriHalSubGhzPresetOok650Async\n"
                    "Protocol: RAW\nRAW_Data: 350 -1050 1050 -350\nRAW_Data: 350 -10000\n";
    put("look.sub", t, strlen(t));
    look_open(&L, "look.sub", false, 1, 0, 0);
    LS_EQ_INT(L.kind, LOOK_PULSES);
    LS_EQ_STR(L.head, "433.920 MHz  RAW");
    LS_EQ_INT(L.pulses, 6);
    LS_EQ_INT(L.pulse[1], -1050);
    LS_EQ_INT(L.pulse[5], -10000);
    LS_CHECK(!look_step(&L));
    /* a key file has no pulses: it is shown as the text it is */
    t = "Filetype: Flipper SubGhz Key File\nFrequency: 315000000\nProtocol: Princeton\nKey: 00 11\n";
    put("look.sub", t, strlen(t));
    look_open(&L, "look.sub", false, 1, 0, 0);
    LS_EQ_INT(L.kind, LOOK_TEXT);
    LS_CHECK(strstr(L.raw, "Princeton") != NULL);
    look_close(&L);
    remove("look.sub");
}

LS_CASE(a_sound_has_the_shape_of_its_level)
{
    enum { N = 16000 };
    static uint8_t w[44 + N * 2];
    memcpy(w, "RIFF", 4); memcpy(w + 8, "WAVEfmt ", 8); u32(w + 16, 16);
    u16(w + 20, 1); u16(w + 22, 1); u32(w + 24, 8000); u32(w + 28, 16000); u16(w + 32, 2); u16(w + 34, 16);
    memcpy(w + 36, "data", 4); u32(w + 40, 0xffffffff);           /* a recording cut short */
    for (int i = 0; i < N; i++) u16(w + 44 + i * 2, (uint16_t)(int16_t)((i < N / 2 ? 3000 : 30000) * sin(i * 0.3)));
    put("look.wav", w, sizeof(w));
    look_open(&L, "look.wav", false, sizeof(w), 0, 0);
    LS_EQ_INT(L.kind, LOOK_SOUND);
    LS_EQ_STR(L.head, "2.0 s  8000 Hz mono");
    LS_CHECK(run() > 5);                                           /* in pieces, not at once */
    LS_EQ_INT(L.waves_done, LOOK_WAVE_MAX);
    LS_CHECK(fabsf(L.wave[10] - 0.0915f) < 0.01f && fabsf(L.wave[120] - 0.915f) < 0.02f);
    LS_CHECK(L.f == NULL);
    remove("look.wav");
}

static void bmp(const char *path, int w, int h, int bpp, bool top_down)
{
    const int stride = (w * bpp + 3) & ~3;
    uint8_t *b = calloc(1, 54 + (size_t)stride * h);
    memcpy(b, "BM", 2); u32(b + 10, 54); u32(b + 14, 40); u32(b + 18, (uint32_t)w); u32(b + 22, (uint32_t)(top_down ? -h : h)); u16(b + 26, 1); u16(b + 28, (unsigned)bpp * 8);
    if (bpp == 2) u32(b + 30, 3);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {       /* red top left quarter, blue elsewhere */
        uint8_t *p = b + 54 + (size_t)(top_down ? y : h - 1 - y) * stride + x * bpp;
        const bool red = x < w / 2 && y < h / 2;
        if (bpp == 2) u16(p, red ? 0xf800 : 0x001f);
        else { p[0] = red ? 0 : 255; p[2] = red ? 255 : 0; }
    }
    put(path, b, 54 + (size_t)stride * h);
    free(b);
}
LS_CASE(a_picture_is_made_small_the_right_way_up)
{
    for (int k = 0; k < 6; k++) {
        bmp("look.bmp", 568, 1232, 2 + k / 2, k % 2);
        look_open(&L, "look.bmp", false, 1, 200, 220);
        LS_EQ_INT(L.kind, LOOK_PICTURE);
        LS_EQ_STR(L.head, "568 x 1232");
        LS_EQ_INT(L.ph, 220);
        LS_EQ_INT(L.pw, 101);
        LS_CHECK(run() > 10);
        LS_EQ_INT(L.rows_done, 220);
        LS_EQ_INT(L.px[5 * 101 + 5], 0xf800);
        LS_EQ_INT(L.px[5 * 101 + 95], 0x001f);
        LS_EQ_INT(L.px[215 * 101 + 5], 0x001f);
    }
    look_close(&L);
    LS_CHECK(L.px == NULL);
    bmp("look.bmp", 40, 20, 3, false);                              /* never made larger */
    look_open(&L, "look.bmp", false, 1, 200, 200);
    LS_EQ_INT(L.pw, 40);
    LS_EQ_INT(L.ph, 20);
    look_close(&L);
    remove("look.bmp");
}

LS_CASE(anything_else_is_its_bytes_and_a_missing_file_says_so)
{
    static const uint8_t png[32] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 2, 0x38, 0, 0, 4, 0xd0 };
    put("look.png", png, sizeof(png));
    look_open(&L, "look.png", false, sizeof(png), 100, 100);
    LS_EQ_INT(L.kind, LOOK_BYTES);
    LS_EQ_STR(L.head, "PNG 568 x 1232");
    remove("look.png");
    put("look.bin", "\x01\x02\xff", 3);
    look_open(&L, "look.bin", false, 3, 100, 100);
    LS_EQ_INT(L.kind, LOOK_BYTES);
    LS_EQ_INT(L.raw_n, 3);
    put("look.bmp", "BM short", 8);                                 /* a broken picture is bytes too */
    look_open(&L, "look.bmp", false, 8, 100, 100);
    LS_EQ_INT(L.kind, LOOK_BYTES);
    remove("look.bmp");
    remove("look.bin");
    look_open(&L, "nothing.here", false, 0, 0, 0);
    LS_EQ_INT(L.kind, LOOK_UNREADABLE);
    LS_CHECK(!look_step(&L));
    LS_EQ_INT(look_is("a.WAV"), LOOK_IS_SOUND);
    LS_EQ_INT(look_is("nyc.ctile"), LOOK_IS_MAP);
    LS_EQ_INT(look_is("README"), LOOK_IS_OTHER);
}
