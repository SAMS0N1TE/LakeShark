/* Flipper key files: what they are, which can be sent, and the pulses. */
#include "ls_test.h"
#include "subghz_keys.h"
#include "subghz_pwm.h"
#include "lap_press.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int32_t edge[4096];
static char line[SUBGHZ_FILE_LINE_BYTES];
static sgk_key_t k;
static subghz_file_t f;

static sgk_key_t key(const char *proto, unsigned bits, uint64_t v)
{
    sgk_key_t a = {.cls = (uint8_t)sgk_class(proto), .bits = (uint16_t)bits, .key = v, .has_key = true};
    snprintf(a.proto, sizeof(a.proto), "%s", proto);
    return a;
}

static bool sound(int n)
{
    if (n < 2 || n % 2 || edge[0] <= 0 || edge[n - 1] >= 0) return false;
    for (int i = 1; i < n; i++) if (!edge[i] || (edge[i] > 0) == (edge[i - 1] > 0)) return false;
    return n <= 4096 && subghz_span_us(edge, (size_t)n) <= 10000000u;
}

static bool write_file(const char *name, const char *text)
{
    FILE *o = fopen(name, "wb");
    if (!o) return false;
    fputs(text, o);
    return fclose(o) == 0;
}
static bool load(const char *text)
{
    LS_CHECK(write_file("sgk.sub", text));
    subghz_file_load("sgk.sub", &f, edge, 4096, line, sizeof(line));
    const bool ok = sgk_load("sgk.sub", &f, &k, edge, 4096, line, sizeof(line));
    unlink("sgk.sub");
    return ok;
}

LS_CASE(protocols_are_told_apart)
{
    LS_EQ_INT(sgk_class("RAW"), SGK_RAW);
    LS_EQ_INT(sgk_class("Princeton"), SGK_FIXED);
    LS_EQ_INT(sgk_class("BinRAW"), SGK_FIXED);
    static const char *const ROLL[] = {"KeeLoq", "Star Line", "Nice FloR-S", "Somfy Telis", "Somfy Keytis",
        "Security+ 1.0", "Security+ 2.0", "CAME Atomo", "Faac SLH", "Alutech AT-4N"};
    for (size_t i = 0; i < sizeof(ROLL) / sizeof(ROLL[0]); i++) {
        sgk_key_t a = key(ROLL[i], 64, 0x1234);
        LS_EQ_INT(a.cls, SGK_ROLLING);
        LS_CHECK(sgk_refusal(&a) && strstr(sgk_refusal(&a), "olling"));
        LS_EQ_INT(sgk_build(&a, edge, 4096), 0);
    }
    LS_EQ_INT(sgk_class("Nexus-TH"), SGK_OTHER);
    sgk_key_t a = key("Nexus-TH", 36, 1);
    LS_CHECK(sgk_refusal(&a) != NULL);
    LS_EQ_INT(sgk_build(&a, edge, 4096), 0);
}

LS_CASE(our_own_decoder_reads_princeton_back)
{
    for (unsigned v = 1; v < 0x1000000u; v = v * 5 + 3) {
        sgk_key_t a = key("Princeton", 24, v);
        a.te = 320;
        const int n = sgk_build(&a, edge, 4096);
        LS_CHECK(sound(n));
        LS_EQ_INT(a.frames, 10);
        LS_EQ_INT(n, 10 * 50);
        subghz_pwm_t p;
        LS_CHECK(subghz_pwm_decode(edge, n, &p));
        LS_EQ_INT(p.bits, 24);
        LS_EQ_UINT(p.value, v);
        LS_EQ_INT(p.unit_us, 320);
        LS_EQ_INT(p.preamble_units, 30);
    }
    sgk_key_t a = key("SMC5326", 25, 0x1555AAA);
    const int n = sgk_build(&a, edge, 4096);
    subghz_pwm_t p;
    LS_CHECK(subghz_pwm_decode(edge, n, &p));
    LS_EQ_INT(p.bits, 25);
    LS_EQ_UINT(p.value, 0x1555AAA);
}

/* A plain reader of the layout where a bit is a space and then a mark. */
static bool read_space(int n, int te, int ratio, int head, unsigned bits, uint64_t want)
{
    const int frame = 2 * (int)bits + 2;
    if (n % frame) return false;
    for (int at = 0; at < n; at += frame) {
        uint64_t v = 0;
        for (unsigned i = 0; i < bits; i++) {
            const int lo = -edge[at + 1 + 2 * i], hi = edge[at + 2 + 2 * i];
            v = v << 1 | (lo > hi);
            const int s = lo > hi ? hi : lo, l = lo > hi ? lo : hi;
            if (abs(s - te) > te / 10 || abs(l - ratio * te) > te / 5) return false;
        }
        if (v != want || abs(-edge[at + frame - 1] - head * te) > te) return false;
    }
    return true;
}

LS_CASE(space_first_codes_have_their_published_timings)
{
    static const struct { const char *p; unsigned bits; uint64_t v; int te, head; } T[] = {
        {"CAME", 12, 0xA5C, 320, 47}, {"CAME", 24, 0x123456, 320, 76}, {"CAME", 18, 0x2A5A5, 320, 47},
        {"Nice FLO", 12, 0x801, 700, 36}, {"Nice FLO", 24, 0xABCDEF, 700, 36},
        {"Holtek", 40, 0x5123456789ull, 430, 36}, {"Holtek_HT12X", 12, 0x0FE, 320, 36},
        {"GateTX", 24, 0x00FF31, 350, 49}, {"Ansonic", 12, 0xBE7, 555, 35},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        sgk_key_t a = key(T[i].p, T[i].bits, T[i].v);
        const int n = sgk_build(&a, edge, 4096);
        LS_CHECK_MSG(sound(n), "%s %u bits: %d edges", T[i].p, T[i].bits, n);
        const uint64_t v = strcmp(T[i].p, "Ansonic") ? T[i].v : ~T[i].v & 0xFFF;      /* its one is the short space */
        LS_CHECK_MSG(read_space(n, T[i].te, 2, T[i].head, T[i].bits, v), "%s %u bits", T[i].p, T[i].bits);
        LS_EQ_INT(edge[0], !strcmp(T[i].p, "GateTX") ? 700 : T[i].te);
        lap_press_t l;                      /* and CAUGHT's reader finds the frame in it */
        LS_CHECK_MSG(lap_press_read(edge, n, &l) && l.n == 2 * T[i].bits + 1 && l.times >= 6 &&
                     abs(l.short_us - T[i].te) < T[i].te / 10,
                     "%s: %d pulses, %d times, %d us", T[i].p, l.n, l.times, l.short_us);
    }
    sgk_key_t a = key("Holtek_HT12X", 12, 0x555);
    a.te = 208;
    LS_CHECK(read_space(sgk_build(&a, edge, 4096), 208, 2, 36, 12, 0x555));
}

LS_CASE(linear_ends_on_the_gap_its_last_bit_sets)
{
    sgk_key_t a = key("Linear", 10, 0x2A5);          /* 10 1010 0101 */
    int n = sgk_build(&a, edge, 4096);
    LS_CHECK(sound(n));
    LS_EQ_INT(edge[0], 1500); LS_EQ_INT(edge[1], -500);
    LS_EQ_INT(edge[2], 500); LS_EQ_INT(edge[3], -1500);
    LS_EQ_INT(edge[18], 1500); LS_EQ_INT(edge[19], -21000);
    a = key("Linear", 10, 0x2A4);
    n = sgk_build(&a, edge, 4096);
    LS_EQ_INT(edge[18], 500); LS_EQ_INT(edge[19], -22000);
    a = key("LinearDelta3", 8, 0x81);
    LS_CHECK(sound(sgk_build(&a, edge, 4096)));
    LS_EQ_INT(edge[1], -3500); LS_EQ_INT(edge[2], 2000); LS_EQ_INT(edge[15], -36500);
}

LS_CASE(megacode_marks_stand_where_their_bits_say)
{
    sgk_key_t a = key("MegaCode", 24, 0xB24F31);
    const int n = sgk_build(&a, edge, 4096);
    LS_CHECK(sound(n));
    LS_EQ_INT(n % 48, 0);
    int t = 5;                              /* the first bit is a one: its mark is the sixth unit */
    uint64_t v = 0;
    for (int i = 0; i < 24; i++) {
        LS_EQ_INT(t / 6, i);
        LS_CHECK(t % 6 == 5 || t % 6 == 2);
        v = v << 1 | (t % 6 == 5);
        t += (edge[2 * i] - edge[2 * i + 1]) / 1000;
    }
    LS_EQ_UINT(v, 0xB24F31);
}

LS_CASE(intertechno_sends_each_bit_as_two_pairs)
{
    sgk_key_t a = key("Intertechno_V3", 32, 0x3F86C598);
    const int n = sgk_build(&a, edge, 4096);
    LS_CHECK(sound(n));
    const int frame = 2 + 64 * 2 + 2;
    LS_EQ_INT(n % frame, 0);
    LS_EQ_INT(edge[1], -2750);
    uint64_t v = 0;
    for (int i = 0; i < 32; i++) {
        const int a1 = -edge[3 + 4 * i], a2 = -edge[5 + 4 * i];
        LS_CHECK((a1 == 1375 && a2 == 275) || (a1 == 275 && a2 == 1375));
        v = v << 1 | (a1 > a2);
    }
    LS_EQ_UINT(v, 0x3F86C598);
    LS_EQ_INT(edge[frame - 1], -10450);
}

LS_CASE(the_rest_of_the_table_builds_sound_pulses)
{
    static const struct { const char *p; unsigned bits; } T[] = {
        {"Doitrand", 37}, {"Clemsa", 18}, {"BETT", 18}, {"Hormann HSM", 44}, {"Dooya", 40},
        {"Cham_Code", 7}, {"Cham_Code", 8}, {"Cham_Code", 9}, {"Princeton", 64}, {"Intertechno_V3", 36}};
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++)
        for (int w = 0; w < 3; w++) {
            const uint64_t all = T[i].bits == 64 ? ~0ull : (1ull << T[i].bits) - 1;
            sgk_key_t a = key(T[i].p, T[i].bits, w == 0 ? 0 : w == 1 ? all : all / 3);
            const int n = sgk_build(&a, edge, 4096);
            LS_CHECK_MSG(sound(n), "%s %u bits: %d", T[i].p, T[i].bits, n);
            LS_CHECK(a.frames >= 3);
        }
}

LS_CASE(a_wrong_length_is_refused_and_bits_above_it_are_left_out)
{
    sgk_key_t a = key("Holtek", 24, 1);
    LS_CHECK(sgk_refusal(&a) != NULL);
    a = key("CAME", 12, 0x1FFF);                    /* collections hold these; a Flipper sends the twelve */
    const int n = sgk_build(&a, edge, 4096);
    LS_CHECK(sound(n) && read_space(n, 320, 2, 47, 12, 0xFFF));
    char t[64];
    sgk_text(&a, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "CAME, 12 bits, FFF"), "%s", t);
    a = key("CAME", 0, 0);
    LS_CHECK(sgk_refusal(&a) != NULL);
    a = key("Princeton", 24, 5);
    a.te = 4000000000u;
    LS_CHECK(sgk_refusal(&a) != NULL);
    a = key("Princeton", 24, 5);
    LS_EQ_INT(sgk_build(&a, edge, 20), 0);          /* no room for one frame */
    LS_CHECK(sgk_build(&a, edge, 120) <= 120);
}

LS_CASE(a_princeton_file_loads_as_pulses)
{
    LS_CHECK(load("Filetype: Flipper SubGhz Key File\r\nVersion: 1\r\nFrequency: 433920000\r\n"
                  "Preset: FuriHalSubGhzPresetOok650Async\r\nProtocol: Princeton\r\nBit: 24\r\n"
                  "Key: 00 00 00 00 00 40 52 03\r\nTE: 348\r\nGuard_time: 31\r\n"));
    LS_CHECK(!strcmp(k.proto, "Princeton"));
    LS_EQ_UINT(k.key, 0x405203);
    LS_CHECK(subghz_file_is_ook(&f));
    LS_EQ_INT(f.edges, 500);
    LS_EQ_INT(edge[49], -348 * 31);
    char t[64];
    sgk_text(&k, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "Princeton, 24 bits, 405203"), "%s", t);
}

LS_CASE(a_2fsk_key_file_goes_the_fsk_way)
{
    LS_CHECK(load("Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 434075000\n"
                  "Preset: FuriHalSubGhzPreset2FSKDev476Async\nProtocol: Ansonic\nBit: 12\n"
                  "Key: 00 00 00 00 00 00 05 5A\n"));
    LS_CHECK(!subghz_file_is_ook(&f) && subghz_file_is_cc_fsk(&f) && subghz_file_is_fsk(&f));
}

LS_CASE(a_rolling_file_gives_no_pulses)
{
    LS_CHECK(!load("Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
                   "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: KeeLoq\nBit: 64\n"
                   "Key: 12 34 56 78 9A BC DE F0\nManufacture: Unknown\n"));
    LS_EQ_INT(k.cls, SGK_ROLLING);
    LS_CHECK(!subghz_file_is_ook(&f));
}

LS_CASE(binraw_bits_become_their_runs)
{
    LS_CHECK(load("Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
                  "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: BinRAW\nBit: 20\nTE: 100\n"
                  "Bit_RAW: 12\nData_RAW: 0C 53\nBit_RAW: 8\nData_RAW: F0\n"));
    /* 1100 0101 0011 then 1111 0000 */
    static const int32_t W[] = {200, -300, 100, -100, 100, -200, 600, -400};
    for (int i = 0; i < 8; i++) LS_EQ_INT(edge[i], W[i]);
    LS_EQ_INT(f.edges, 80);
    LS_CHECK(subghz_file_is_ook(&f));
}

LS_CASE(broken_files_are_refused_and_do_not_crash)
{
#define H "Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\nPreset: FuriHalSubGhzPresetOok650Async\n"
    LS_CHECK(!load(H "Protocol: BinRAW\nBit: 20\nTE: 100\nBit_RAW: 400\nData_RAW: 0C 53\n"));
    LS_CHECK(!load(H "Protocol: BinRAW\nBit: 20\nTE: 100\nBit_RAW: 99999999\nData_RAW: 0C 53\n"));
    LS_CHECK(!load(H "Protocol: BinRAW\nBit: 20\nBit_RAW: 8\nData_RAW: 55\n"));
    LS_CHECK(!load(H "Protocol: Princeton\nBit: 24\nTE: 300\n"));
    LS_CHECK(!load(H "Protocol: Princeton\nBit: 24\nKey: 00 00 00 zz\nTE: 300\n"));
    LS_CHECK(!load(H "Protocol: Princeton\nBit: 65560\nKey: 00 00 00 00 00 00 00 01\nTE: 300\n"));
    LS_CHECK(!load(H "Bit: 24\nKey: 00 00 00 00 00 00 00 01\n"));
    LS_CHECK(!load("FlipperSubGhzKeyFile1Frequency433920000"));
}
