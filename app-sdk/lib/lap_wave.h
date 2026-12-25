/* A sound as a picture: how loud it was, and how high. Samples go in, one mark
   comes out for every 256 of them (16 ms at 16 kHz), and any number of marks can be
   drawn into any width. The colour is the pitch, from the zero crossings: red is a
   hum, yellow and green a voice, cyan a whistle, blue and violet hiss. Two sounds
   that differ to the ear differ to the eye. Plain C, no lap_* calls.

       static lap_mark_t mark[1000];
       lap_wave_t w;
       lap_wave_init(&w, mark, 1000, 16000);
       lap_wave_put(&w, pcm, n);                     // whenever there is more: w.n marks so far
       for (int x = 0; x < width; x++) {
           lap_mark_t m = lap_wave_at(&w, x, width, 0, w.n);
           draw a line of m.peak / 255 of the height in lap_wave_ink(m.pitch);
       }

   With `ring` set the marks go round: w.total counts on, mark i is at i % cap. */
#ifndef LAP_WAVE_H
#define LAP_WAVE_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_WAVE_STEP 256
typedef struct {
    uint8_t peak;               /* 0..255, 255 is full scale */
    uint8_t pitch;              /* 0..7, low to high; LAP_WAVE_STILL for nothing to hear */
} lap_mark_t;
#define LAP_WAVE_STILL 255
typedef struct {
    lap_mark_t *mark;
    int cap, n;                 /* marks there are */
    uint32_t total;             /* marks ever, for a ring */
    bool ring;
    uint32_t rate;
    int in, peak, turns;        /* of the mark being filled */
    int32_t last, mean;
} lap_wave_t;
void lap_wave_init(lap_wave_t *w, lap_mark_t *mark, int cap, uint32_t rate);
void lap_wave_put(lap_wave_t *w, const int16_t *pcm, int n);
/* Column x of `width` over marks from..to (of a ring: counted by total). */
lap_mark_t lap_wave_at(const lap_wave_t *w, int x, int width, uint32_t from, uint32_t to);
uint8_t lap_wave_ink(uint8_t pitch);            /* one of the sixteen theme colours */
/* The last sound with quiet around it, in marks: true and from/to. A gap under
   `gap` marks belongs to it. What counts as quiet comes from the marks themselves. */
bool lap_wave_last(const lap_wave_t *w, int gap, uint32_t *from, uint32_t *to);
bool lap_wave_around(const lap_wave_t *w, uint32_t at, int gap, uint32_t *from, uint32_t *to);  /* the one at mark `at` */
#ifdef __cplusplus
}
#endif
#endif
