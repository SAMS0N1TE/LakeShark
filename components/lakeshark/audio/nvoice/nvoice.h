#ifndef NVOICE_H
#define NVOICE_H

/* A small neural voice: sounds (phoneme signs) in, 24 kHz speech out.

   The nets and the arithmetic are those of sanoTTS (MIT runtime, Copyright
   (c) 2026 Ampixa); see NOTICE. This is a runtime of its own for the P4: one
   int8 file per voice (app-sdk/voice/make_nvoice.py), speech as a stream whose
   memory does not grow with its length, and work in small steps.

   Nothing is allocated here, and the only global state is which vector unit
   the chip has (nv_dot.h). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NV_RATE     24000
#define NV_HOP      256                 /* samples of one frame */
#define NV_IDS_MAX  400
#define NV_CTL      66

typedef enum {
    NV_MORE = 0, NV_DONE = 1,
    NV_E_FILE = -1, NV_E_MEM = -2, NV_E_IDS = -3, NV_E_STOPPED = -4,
} nv_result_t;

/* n samples in -1..1; false stops the speech. */
typedef bool (*nv_pcm_fn)(const float *pcm, int n, void *ctx);

typedef struct nv nv_t;

/* Bytes nv_init() needs for this voice, 0 for a file that is not one. */
size_t nv_mem(const void *voice, size_t len);

/* The voice (16-byte aligned) stays in use until the last nv_step(). mem is
   16-byte aligned. hot: a block of fast memory for the weights in work, or
   NULL to read them where they are, hot_len of them at a time for all 8 frames
   (0: all of a layer), which suits a cache of that size. */
nv_t *nv_init(const void *voice, size_t len, void *mem, size_t mem_len, void *hot, size_t hot_len);

/* Another fast block, for one held on the caller's stack during nv_step(). */
void nv_hot(nv_t *v, void *hot, size_t hot_len);

/* speed 1 is the voice's own, 1.2 slower. */
int nv_begin(nv_t *v, const uint8_t *ids, int n, float slower, nv_pcm_fn out, void *ctx);

/* Another way of speaking, from the next nv_begin() on; NULL is the voice's own.
   pitch: 0.58 lies as low as a man's voice. melody: 0 stays on one tone. size:
   of the throat, 1.16 for a man's. even: 0 to 1, sounds of equal length. */
typedef struct { float pitch, melody, size, even; } nv_style_t;
void nv_style(nv_t *v, const nv_style_t *how);

/* One piece of work: at most 8 frames of one layer. */
int nv_step(nv_t *v);

typedef struct {
    int      frames;                    /* of the whole speech, known after the first steps */
    uint32_t macs;                      /* multiply-adds of the int8 layers so far, in thousands */
    int      part;                      /* what the last step did: 0 sounds, 1 front, 2 decoder, 3 waveform */
} nv_stats_t;
void nv_stats(const nv_t *v, nv_stats_t *out);
/* Frames each sound got; valid once .frames is not 0. */
const int16_t *nv_durations(const nv_t *v);
/* For tests: sees the 66 controls of every frame. */
void nv_tap(nv_t *v, void (*fn)(int frame, const float *ctl, void *ctx), void *ctx);

#ifdef __cplusplus
}
#endif

#endif
