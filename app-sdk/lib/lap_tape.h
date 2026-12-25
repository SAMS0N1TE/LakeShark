/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A tape of raw I/Q on the SD card, at the full rate of an RTL-SDR.
 *
 * Eight bits at 1.92 MS/s are 3.8 MB a second, more than the card takes through
 * lap_sd_write without holes. A tape keeps four bits of I and four of Q, with a
 * step of its own for every 2048 pairs: 1.94 MB a second. For signals near or
 * under the noise that costs about half a dB. Samples that were lost, by the
 * radio or by the card, stay lost and stay counted: every block says which
 * sample it starts at.
 *
 *     static lap_tape_t tape;
 *     lap_tape_info_t info = { .rate_hz = 1920000, .hz = 739000000 };
 *     void *mem = malloc(LAP_TAPE_MEM(16));                        half a second for a slow card
 *     lap_tape_record(&tape, "/sdcard/myapp/one.iq4", &info, mem, LAP_TAPE_MEM(16));     the folder must exist
 *     every frame: lap_tape_put(&tape, iq, pairs, meta.first_sample); lap_tape_work(&tape);
 *     lap_tape_stop(&tape);   and go on calling lap_tape_work until state is LAP_TAPE_IDLE
 *
 *     lap_tape_play(&tape, "/sdcard/myapp/one.iq4", mem, LAP_TAPE_MEM(4));
 *     every frame: lap_tape_work(&tape); while (lap_tape_get(&tape, iq, &first) > 0) ...
 *
 * The card stands still now and then: up to 0.8 s is usual, 2.5 s was seen. What
 * does not fit in the memory meanwhile is lost and counted.
 * Call lap_keep_awake(true): with the panel dark an app gets four frames a
 * second, and the tape is written from the app's frames.
 *
 * A tape does one thing at a time. The memory is the app's, from malloc, and in
 * use until state is LAP_TAPE_IDLE again (or LAP_TAPE_ENDED).
 * On the PC: app-sdk/tests/tape.py reads and writes the same files. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define LAP_TAPE_PAIRS 2048             /* pairs in a block; lap_tape_get wants room for this many */
#define LAP_TAPE_MEM(loads) ((loads) * 65536u)          /* 4 loads at least; one is 34 ms of signal at 1.92 MS/s */
#define LAP_TAPE_SIMULATED 1u           /* info.flags: something in it was never on the air */

typedef struct {                        /* the first 128 bytes of the file */
    char magic[8];                      /* "LSTAPE4", filled in */
    uint32_t header, block;             /* 128, 2064: filled in */
    uint32_t rate_hz;
    int32_t gain_tenths_db;
    uint64_t hz;
    int64_t unix_s;                     /* when it began, 0 unknown */
    uint32_t tag;                       /* the app's own: a cell number, say */
    uint32_t flags;                     /* LAP_TAPE_* */
    char name[24], note[40];
    uint32_t spare[4];
} lap_tape_info_t;

enum { LAP_TAPE_IDLE = 0, LAP_TAPE_OPENING, LAP_TAPE_PLAYING, LAP_TAPE_ENDED,
       LAP_TAPE_RECORDING, LAP_TAPE_CLOSING };

typedef struct {
    int state;                          /* LAP_TAPE_* */
    int error;                          /* 0, or the LAP_SD_E* that ended it */
    lap_tape_info_t info;
    uint32_t blocks;                    /* on the card, or in the file being played */
    uint32_t done;                      /* played so far */
    uint32_t lost;                      /* blocks the card was too slow for */
    uint32_t most, slowest_ms;          /* recording: the fullest the ring was, in blocks, and the longest write */
    /* the rest is the library's own */
    char path[96];
    uint8_t *ring;
    uint32_t room, in, out, next, size;
    int job[4];
    uint8_t what[4];
    int32_t got[4];
    uint32_t since[4];
} lap_tape_t;

int lap_tape_record(lap_tape_t *t, const char *path, const lap_tape_info_t *info, void *mem, size_t bytes);
/* Any number of pairs up to 2048; first counts pairs since the radio started. */
void lap_tape_put(lap_tape_t *t, const int16_t *iq, int pairs, uint64_t first);
int lap_tape_play(lap_tape_t *t, const char *path, void *mem, size_t bytes);
/* The next block: pairs copied, 0 not read yet, -1 at the end. */
int lap_tape_get(lap_tape_t *t, int16_t *iq, uint64_t *first);
void lap_tape_work(lap_tape_t *t);      /* every frame, whatever it is doing */
void lap_tape_stop(lap_tape_t *t);

#ifdef __cplusplus
}
#endif
