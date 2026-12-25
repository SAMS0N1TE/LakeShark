/* Is B better than A, and is the difference real? Two antennas, two places, two
   settings: feed readings of each, get the difference and how far it can be off.

       static lap_ab_t A, B;
       lap_ab_clear(&A, 1000, 10);                  // blocks of a second, the last ten count
       lap_ab_add(&A, level, now_ms);               // as often as readings come
       ...                                          // change the antenna, the same with B
       lap_ab_answer_t r = lap_ab_compare(lap_ab_mean(&A), lap_ab_error(&A),
                                          lap_ab_mean(&B), lap_ab_error(&B), 0.5f);
       // r.diff +4.2, r.error 0.6, r.verdict LAP_AB_MORE

   Readings that follow each other quickly are alike, so counting them all would
   make the answer look surer than it is. Here a block counts once, whatever is in
   it, and the error comes from how much the blocks differ, and whether neighbours
   still hang together (95 %, small numbers allowed for). On made-up readings with
   1 dB of scatter, ten blocks each, a difference that is none is called one in 1 to 6 %.
   A signal that fades over minutes shows only when A is measured again. */
#ifndef LAP_AB_H
#define LAP_AB_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_AB_BLOCKS 32
#define LAP_AB_OPEN 999.0f                          /* the error while there are fewer than three blocks */
typedef struct {
    uint32_t block_ms, from;
    float sum, v[LAP_AB_BLOCKS];
    int in;                                         /* readings in the block that is filling */
    uint8_t keep, n, at;
} lap_ab_t;

void lap_ab_clear(lap_ab_t *a, uint32_t block_ms, int keep);    /* keep: the latest 3 to 32 blocks */
void lap_ab_add(lap_ab_t *a, float v, uint32_t now_ms);
int lap_ab_blocks(const lap_ab_t *a);               /* whole ones, to keep */
float lap_ab_mean(const lap_ab_t *a);               /* with none whole yet: of what is there */
float lap_ab_error(const lap_ab_t *a);              /* the mean is right to within this, 95 % */

enum { LAP_AB_UNSURE, LAP_AB_SAME, LAP_AB_MORE, LAP_AB_LESS };  /* unsure: too few blocks, or too much scatter to say */
typedef struct { float diff, error; int verdict; } lap_ab_answer_t;     /* b - a */
/* least: a difference that matters to you. SAME means: surely smaller than 2 * least. */
lap_ab_answer_t lap_ab_compare(float a, float a_error, float b, float b_error, float least);

#ifdef __cplusplus
}
#endif
#endif
