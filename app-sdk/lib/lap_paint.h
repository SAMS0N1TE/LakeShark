/* A picture in the board's own 65536 colours, for lap_image: skies, water, the
   scenery behind a gauge. Rows, bands, discs, light that adds up and a small
   3 x 5 type, all in whole numbers, and it stays inside the picture whatever is
   asked of it.

       static uint16_t px[LAP_PAINT_MAX];
       lap_paint_t p = lap_paint_fit(px, LAP_PAINT_MAX, 22000);
       lap_paint_band(&p, 0, p.h, 0x0b1236, 0xff9959);
       lap_paint_glow(&p, 30, 20, 9, 0xffab4e, 80);
       lap_image(0, 0, lap_cols(), lap_rows(), px, p.w, p.h, ++serial);

   Colours are 0xRRGGBB where they are mixed and lap_paint_ink's 565 where they
   are laid down. Keep a picture at or under LAP_PAINT_MAX: up to there the board
   sends the screen only what changed, above it every cell at every frame. */
#ifndef LAP_PAINT_H
#define LAP_PAINT_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_PAINT_MAX 65536
typedef struct { uint16_t *px; int w, h; } lap_paint_t;

/* A picture of about `want` pixels with the shape of the app's screen, so a
   circle is one on every board. want is held to cap, the room in px. */
lap_paint_t lap_paint_fit(uint16_t *px, int cap, int want);

uint16_t lap_paint_ink(uint32_t rgb);
/* a turning into b, k of m; both ends are held. */
uint32_t lap_paint_fade(uint32_t a, uint32_t b, int k, int m);
uint16_t lap_paint_mix(uint32_t a, uint32_t b, int k, int m);
/* The colour c laid over what is there, k of 8. */
uint16_t lap_paint_over(uint16_t under, uint16_t c, int k);

void lap_paint_dot(const lap_paint_t *p, int x, int y, uint16_t c);
void lap_paint_veil(const lap_paint_t *p, int x, int y, uint16_t c, int k);     /* a dot, k of 8 */
void lap_paint_row(const lap_paint_t *p, int x, int y, int n, uint16_t c);
void lap_paint_line(const lap_paint_t *p, int x, int y, int u, int v, uint16_t c);
void lap_paint_band(const lap_paint_t *p, int y0, int y1, uint32_t top, uint32_t bottom);
void lap_paint_disc(const lap_paint_t *p, int x, int y, int r, uint16_t c);
/* A lamp: its light is added to what is there. power 0..255. */
void lap_paint_glow(const lap_paint_t *p, int x, int y, int r, uint32_t rgb, int power);

/* 3 x 5 type, 4 pixels a letter: A-Z, 0-9 and  . , : - + / % > ' and blanks;
   small letters are written large. Answers the width. */
int lap_paint_text(const lap_paint_t *p, int x, int y, const char *s, uint16_t c);
int lap_paint_text_w(const char *s);
/* The same letters laid over the picture, k of 8. */
void lap_paint_text_veil(const lap_paint_t *p, int x, int y, const char *s, uint16_t c, int k);
/* Two quiet lines laid over the picture from y down, k of 8, from x or in the
   middle for x < 0. Pick colours the picture has already: words that are the
   brightest thing in it are all anybody sees. */
void lap_paint_note(const lap_paint_t *p, int x, int y, int k, const char *a, const char *b, uint32_t rgb_a, uint32_t rgb_b);
/* When to: twice for nine seconds as the picture opens, then once every ten
   minutes. *turn counts them from 0, *k is the fade for lap_paint_note. ms:
   since the picture opened. */
bool lap_paint_note_due(uint32_t ms, int *turn, int *k);

/* Whole-number motion: a wave of 256 steps, -64..64; a number that belongs to
   another one, for scenery that is the same every time; and a slow wander,
   -128..127, that takes `period` steps from one value to the next. */
int lap_paint_wave(int n);
uint32_t lap_paint_hash(uint32_t n);
int lap_paint_wander(uint32_t key, int t, int period);

#ifdef __cplusplus
}
#endif
#endif
