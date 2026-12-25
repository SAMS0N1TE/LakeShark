/* JPEG for apps (API 2.19), on the P4's codec. The two engine calls at the
   end are the board's; bench/shims/ls_lap_jpeg_sim.c has them for a PC. */
#ifndef LS_LAP_JPEG_H
#define LS_LAP_JPEG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { int w, h, comps, across, down; bool baseline; size_t size_at; } ls_jpeg_head_t;
/* The frame header: false when there is none, or it is cut short. size_at is
   the offset of its height and width. */
bool ls_jpeg_head(const uint8_t *d, size_t n, ls_jpeg_head_t *out);

/* RGB565, in rows of `*stride` pixels: more than w, as the codec writes whole
   blocks. Free with ls_jpeg_free. NULL when it cannot be read; *room when it
   was memory that was missing. */
uint16_t *ls_jpeg_engine_decode(const uint8_t *d, size_t n, const ls_jpeg_head_t *h, int *stride, bool *room);
/* w and h are whole blocks (16, or 8 with `full`). Bytes written, 0 on failure. */
size_t ls_jpeg_engine_encode(const uint16_t *px, int w, int h, int quality, bool full, uint8_t *out, size_t cap);
void *ls_jpeg_alloc(size_t n);
void ls_jpeg_free(void *p);
#endif
