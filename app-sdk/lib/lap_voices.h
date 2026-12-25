/* Several sounds at once, and one that starts the moment it is asked for.

   A mixer channel holds 128 ms, and what is in it plays first: a sound added behind
   it comes late. lap_voices takes back what has not been played yet, mixes it again
   with the new sound in it, and hands that over. A sound is then as late as one
   frame. Every sound can run faster or slower, backwards, or round and round.

       static lap_voices_t v;                        // zeroed
       enter: lap_voices_open(&v, LAP_MIX_EFFECTS, 100);
       press: int id = lap_voices_play(&v, &(lap_sound_t){ .pcm = pcm, .n = n, .speed = 1, .loud = 1 });
       draw:  lap_voices_step(&v);                   // once a frame
              lap_voices_at(&v, id)                  // 0..1 through it, below 0 when it is over
       leave: lap_voices_close(&v);

   pcm is the app's own and has to stay while it plays: lap_voices_stop first, then
   free. While live radio audio has the speaker the board plays none of it, and
   v.lost counts on. Needs API 2.4 and a speaker (LAP_HW_SPEAKER). */
#ifndef LAP_VOICES_H
#define LAP_VOICES_H
#include "lakeshark_app.h"
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_VOICES 8
#define LAP_VOICES_QUEUE 2048
typedef struct {
    const int16_t *pcm;         /* 16 kHz mono */
    int n;
    float speed;                /* 1 as recorded, below 0 backwards */
    float loud;                 /* 0..4; the sum is limited, not cut */
    bool loop;
    uint32_t in;                /* samples from now until it starts */
} lap_sound_t;
typedef struct {
    lap_sound_t s[LAP_VOICES];
    uint32_t from[LAP_VOICES];  /* where in the stream it began */
    int id[LAP_VOICES];         /* 0: free */
    int next, channel, volume;
    bool on, empty;             /* the mixer has taken us; nothing of ours waits in it */
    uint32_t out, played;       /* samples handed over, and heard */
    uint32_t base, lost, lost0;
    bool again;
    bool keep;                  /* yours to set: go on through silence, so v.played is a clock */
} lap_voices_t;
/* False: the mixer is busy, as it nearly always is while an app opens. lap_voices_step
   asks again, and a sound asked for meanwhile starts as soon as it answers. */
bool lap_voices_open(lap_voices_t *v, int channel, int volume);
int  lap_voices_play(lap_voices_t *v, const lap_sound_t *s);    /* an id above 0; the oldest gives way when all are taken */
void lap_voices_stop(lap_voices_t *v, int id);                  /* 0: all of them */
float lap_voices_at(const lap_voices_t *v, int id);
void lap_voices_step(lap_voices_t *v);
void lap_voices_close(lap_voices_t *v);
/* The mix itself, n samples from stream position `at`: for a file, or a test. */
void lap_voices_mix(const lap_voices_t *v, uint32_t at, int16_t *out, int n);
#ifdef __cplusplus
}
#endif
#endif
