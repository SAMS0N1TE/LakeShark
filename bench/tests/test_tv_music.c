/* A PC studio channel's soundtrack rides inside its pictures
 * (components/lakeshark/board/tv_music_sei.inc). The groups here are built
 * the way the studio builds them: access unit delimiter, then an SEI whose
 * bytes have emulation prevention applied (00 00 followed by 00..03 gets an
 * 03), then the picture. The board must get the five packets back byte for
 * byte, and the picture decoder must see exactly what it saw before the
 * studio added sound. A group that does not read whole is left alone. */
#include "ls_test.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "tv_music_sei.inc"

static const uint8_t AUD[6] = {0, 0, 0, 1, 9, 0xf0};
static const uint8_t SLICE[] = {0, 0, 0, 1, 0x65, 0x88, 0x84, 0x00, 0x21, 0xff, 0x00, 0x00, 0x03, 0x01, 0x7e};

/* The studio's embed(): rbsp = 05 len tag payload 80, then 03 after any
 * 00 00 that is followed by 00..03 (non-overlapping, left to right). */
static unsigned studio_sei(uint8_t *out, const uint8_t audio[MUSIC_BYTES])
{
    uint8_t rbsp[2 + 16 + MUSIC_BYTES + 1];
    unsigned n = 0;
    rbsp[n++] = 5;
    rbsp[n++] = 16 + MUSIC_BYTES;
    memcpy(rbsp + n, "LAKE-OPUS-24K-V1", 16);
    n += 16;
    memcpy(rbsp + n, audio, MUSIC_BYTES);
    n += MUSIC_BYTES;
    rbsp[n++] = 0x80;
    unsigned k = 0;
    out[k++] = 0; out[k++] = 0; out[k++] = 0; out[k++] = 1; out[k++] = 6;
    for (unsigned i = 0; i < n;) {
        if (i + 2 < n && rbsp[i] == 0 && rbsp[i + 1] == 0 && rbsp[i + 2] <= 3) {
            out[k++] = 0; out[k++] = 0; out[k++] = 3;
            i += 2;
        } else {
            out[k++] = rbsp[i++];
        }
    }
    return k;
}

/* One picture as it goes on the air: AUD, SEI, slice. -> its length. */
static unsigned studio_picture(uint8_t *pic, const uint8_t audio[MUSIC_BYTES], unsigned *sei_len)
{
    memcpy(pic, AUD, 6);
    *sei_len = studio_sei(pic + 6, audio);
    memcpy(pic + 6 + *sei_len, SLICE, sizeof SLICE);
    return 6 + *sei_len + sizeof SLICE;
}

static void check_round_trip(const uint8_t audio[MUSIC_BYTES], const char *what)
{
    uint8_t pic[1024], got[MUSIC_BYTES];
    unsigned sei = 0;
    const unsigned n = studio_picture(pic, audio, &sei);
    /* Two more pictures follow in the same group. */
    memcpy(pic + n, SLICE, sizeof SLICE);
    memcpy(pic + n + sizeof SLICE, SLICE, sizeof SLICE);
    const unsigned rest = n + 2 * sizeof SLICE;
    const unsigned cut = music_take(pic, n, got);
    printf("    %-34s SEI %u bytes on the air, %u taken\n", what, sei, cut);
    LS_CHECK(cut == sei);
    LS_CHECK(memcmp(got, audio, MUSIC_BYTES) == 0);
    const unsigned left = music_cut(pic, rest, cut);
    LS_CHECK(left == rest - sei);
    LS_CHECK(memcmp(pic, AUD, 6) == 0);
    LS_CHECK(memcmp(pic + 6, SLICE, sizeof SLICE) == 0);
    LS_CHECK(memcmp(pic + 6 + sizeof SLICE, SLICE, sizeof SLICE) == 0);
    LS_CHECK(memcmp(pic + 6 + 2 * sizeof SLICE, SLICE, sizeof SLICE) == 0);
}

LS_CASE(packets_come_back_byte_for_byte_and_the_picture_is_as_before)
{
    uint8_t a[MUSIC_BYTES];
    for (int i = 0; i < MUSIC_BYTES; i++) a[i] = (uint8_t)(0x40 + i * 7);
    check_round_trip(a, "no zero bytes");
    for (int i = 0; i < MUSIC_BYTES; i++) a[i] = (uint8_t)(i * 37 + 11);
    check_round_trip(a, "mixed bytes");
}

LS_CASE(zero_runs_that_need_emulation_bytes_read_back_exactly)
{
    uint8_t a[MUSIC_BYTES];
    memset(a, 0x55, sizeof a);
    const uint8_t runs[][5] = {{0, 0, 0, 0, 0}, {0, 0, 3, 0, 0}, {0, 0, 1, 0, 0}, {0, 0, 2, 0x99, 0}, {0, 0, 0, 3, 3}};
    for (int r = 0; r < 5; r++) memcpy(a + 10 + 30 * r, runs[r], 5);
    a[0] = 0; a[1] = 0; a[2] = 0;                       /* right after the tag */
    a[MUSIC_BYTES - 2] = 0; a[MUSIC_BYTES - 1] = 0;     /* right before the stop bit */
    check_round_trip(a, "zero runs everywhere");
    memset(a, 0, sizeof a);
    check_round_trip(a, "all zero (silence packets)");
}

LS_CASE(anything_that_does_not_read_whole_is_left_to_the_decoder)
{
    uint8_t a[MUSIC_BYTES], pic[1024], got[MUSIC_BYTES];
    for (int i = 0; i < MUSIC_BYTES; i++) a[i] = (uint8_t)(i * 13 + 1);
    unsigned sei = 0;
    const unsigned n = studio_picture(pic, a, &sei);
    LS_CHECK(music_take(pic, n, got) == sei);
    /* Cut short by a lost packet. */
    LS_CHECK(music_take(pic, 6 + sei - 1, got) == 0);
    LS_CHECK(music_take(pic, 40, got) == 0);
    /* Another tag, another SEI type, no delimiter first, a broken stop bit. */
    uint8_t t[1024];
    memcpy(t, pic, n); t[6 + 5 + 2 + 3] ^= 1;
    LS_CHECK(music_take(t, n, got) == 0);
    memcpy(t, pic, n); t[6 + 5] = 4;
    LS_CHECK(music_take(t, n, got) == 0);
    memcpy(t, pic, n); t[4] = 1;
    LS_CHECK(music_take(t, n, got) == 0);
    memcpy(t, pic, n); t[6 + sei - 1] = 0x81;
    LS_CHECK(music_take(t, n, got) == 0);
    /* A plain picture: no SEI at all. */
    memcpy(t, AUD, 6); memcpy(t + 6, SLICE, sizeof SLICE);
    LS_CHECK(music_take(t, 6 + sizeof SLICE, got) == 0);
}
