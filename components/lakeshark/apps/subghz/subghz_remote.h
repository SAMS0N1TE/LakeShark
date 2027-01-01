#pragma once
/* A remote somebody put together: a page of keys, each sending one or more
   saved .sub files. Kept as text, one file a remote. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SGR_EXT     ".remote"
#define SGR_BUTTONS 32
#define SGR_STEPS   4
#define SGR_COLS    4
#define SGR_ROWS    64            /* more than 32 keys two rows tall can need */
#define SGR_TIMES   20
#define SGR_HUES    7
#define SGR_PATH    192           /* of a signal: SUB-GHZ keeps folders this deep */

typedef struct {
    char path[SGR_PATH];
    uint32_t hz;
    bool iq;                      /* an LR2021 I/Q recording */
} sgr_step_t;

typedef struct {
    char label[24];
    uint8_t hue;                  /* 0..SGR_HUES-1 */
    uint8_t w, h;                 /* columns and rows it takes */
    uint8_t times;                /* how often the whole of it is sent */
    uint8_t power;                /* 0 as SUB-GHZ is set, else the step + 1 */
    uint16_t gap_ms;              /* between two sends */
    bool space;                   /* an empty place, to set keys apart */
    uint8_t steps;
    sgr_step_t step[SGR_STEPS];
} sgr_button_t;

typedef struct {
    char name[41];
    uint8_t cols, hue, n;
    sgr_button_t b[SGR_BUTTONS];
} sgr_remote_t;

typedef struct { uint8_t col[SGR_BUTTONS], row[SGR_BUTTONS]; int rows; } sgr_places_t;

void sgr_new(sgr_remote_t *r, const char *name);
/* A new key at the end, NULL when the remote is full. */
sgr_button_t *sgr_add(sgr_remote_t *r, const char *label);
bool sgr_remove(sgr_remote_t *r, int i);
bool sgr_copy(sgr_remote_t *r, int i);
/* Takes key `from` out and puts it in at `to`; the others close up. */
bool sgr_move(sgr_remote_t *r, int from, int to);
/* Keys fill the rows from the left in order, each where it first fits. */
void sgr_place(const sgr_remote_t *r, sgr_places_t *out);

/* Writes beside the old file and swaps them, so a lost write loses nothing. */
bool sgr_save(const char *path, const sgr_remote_t *r);
bool sgr_load(const char *path, sgr_remote_t *r);
/* Finishes a save the power cut short, so the folder lists that remote. */
void sgr_recover(const char *dir);
/* The .sub files at or under `from` are now at `to`: every remote in `dir`
   that sends one is rewritten. Returns how many were. */
int sgr_repath(const char *dir, const char *from, const char *to);

#ifdef __cplusplus
}
#endif
