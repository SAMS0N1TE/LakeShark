/* Morse: finds every keyed carrier in a stretch of band and reads up to eight of
   them at the same time.

       static lap_cw_t *cw;                             // 2.4 MB at 48000, 3.6 MB at 250000, from malloc
       cw = lap_cw_open(rate);                          // 32000 to 400000 pairs a second
       lap_cw_feed(cw, iq, n);                          // what lap_rx_read gave
       lap_cw_work(cw);                                 // once a frame: searches and reads
       for (int i = 0; i < LAP_CW_MAX; i++) {
           const lap_cw_station_t *s = &cw->st[i];
           if (s->state != LAP_CW_READS) continue;
           // s->hz from the middle, s->wpm, s->snr_db in 500 Hz, s->letters in all;
           // the newest is lap_cw_at(s, 0)
       }

   The last three seconds of samples are kept, so a station that is found late is read
   from its first letter on.

   A letter is not cut out of the signal by a threshold. For each speed that is
   possible, all rows of letters are weighed against the samples: how much energy
   lies where a dot or a dash should be, and how well the lengths fit 1, 3 and 7
   dots. The likeliest row wins. `sure` is how likely the letter is against
   everything else that could have been there, in percent. The last few letters can
   still change; they are in `next` until they are settled. No word list and no
   guess from the language is used: a letter that is shown was heard.

   Plain C, no firmware calls. Times are milliseconds of the samples fed. */
#ifndef LAP_CW_H
#define LAP_CW_H
#include <stdbool.h>
#include <stdint.h>
#include "lap_fft.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_CW_MAX 8            /* stations at once */
#define LAP_CW_KEEP 96          /* letters kept of each */
#define LAP_CW_NEXT 24
#define LAP_CW_PARTS 15         /* mark, gap, mark ... of one letter */

enum { LAP_CW_FREE, LAP_CW_NEW, LAP_CW_READS, LAP_CW_CARRIER, LAP_CW_OTHER };
/* NEW: something is there, not proven yet. READS: it is Morse, with all its letters
   from the first one on. CARRIER: on all the time. OTHER: comes and goes, but no
   Morse fits it; its place is left alone for a minute. */

/* Codes that are no character: end of work, wait, and eight dots for a mistake. */
#define LAP_CW_SK 1
#define LAP_CW_AS 2
#define LAP_CW_HH 3

typedef struct {
    char c;                     /* 'A' to 'Z', digits, signs, or LAP_CW_SK and so on */
    uint8_t sure;               /* percent */
    bool space;                 /* a word begins with it */
    uint8_t parts;
    int32_t at_ms;              /* where its first mark begins */
    uint16_t len[LAP_CW_PARTS]; /* mark, gap, mark ... in ms */
} lap_cw_letter_t;

typedef struct {
    int id;                     /* 1, 2, 3 ... in the order they were found */
    uint8_t state;
    float hz;                   /* from the middle of the band */
    float wpm, snr_db, level_db;/* level in dBFS, SNR in 500 Hz */
    float drift_hz;             /* the tone against where it was found */
    float tone_hz, carrier_hz;  /* 0 for a keyed carrier. Else a tone keyed on a carrier, FM or AM, as
                                   repeaters and beacons send their call, and where that carrier is */
    int32_t found_ms, last_ms;  /* the last mark that was read */
    uint32_t letters;
    lap_cw_letter_t ring[LAP_CW_KEEP], next[LAP_CW_NEXT];
    int nnext;
} lap_cw_station_t;

/* How a hand keys, from the letters kept. Lengths in dots, 1, 3, 1, 3 and 7 by the book. */
typedef struct {
    int marks;                  /* what it rests on */
    float dot_ms, dash, gap, between, word;
    float swing;                /* how far a dot or dash is from its own mean, percent */
} lap_cw_fist_t;

struct lap_cw_reader;
typedef struct {
    uint32_t rate;
    int32_t now_ms;
    int nfft;
    float bin_hz;
    float *avg;                 /* nfft levels, lowest frequency first, a second of memory; 1.0 is full scale */
    float *floor;               /* the noise under them, one for 32 bins */
    lap_cw_station_t st[LAP_CW_MAX];
    int most;                   /* yours to set: hold no more stations than this, 0 is all of them */
    bool later;                 /* yours to set: speeds are tried in lap_cw_guess, not in lap_cw_work */
    /* the rest is its own */
    int8_t *past;
    uint8_t *shift, *ban;       /* ban: quarter seconds a place is left alone */
    uint32_t cap, block, hop, per_ms;
    uint64_t head, looked;
    int16_t *fill;
    int nfill, ids, turn, frames;
    int32_t ruled_ms, calmer_ms;
    int refused;
    int32_t guess;              /* steps left for trying speeds */
    int owed;                   /* speeds that wait for lap_cw_guess */
    struct lap_cw_reader *r;
    float *turns;
    void *bench;
    float *re, *im, *power, *window, *tc, *ts;
    lap_fft_t *fft;
    struct { float hz; int32_t until_ms; } not_now[8];
} lap_cw_t;

lap_cw_t *lap_cw_open(uint32_t rate);
void lap_cw_close(lap_cw_t *c);
void lap_cw_feed(lap_cw_t *c, const int16_t *iq, int n);
/* Search, then a share of the reading for each station. Call it after every feed. On the
   board at 250 kHz: 39 million instructions a second for an empty band, 60 with four
   stations, 100 with eight. A band full of voice or data takes up to 150 while it finds
   out that none of it is Morse. */
void lap_cw_work(lap_cw_t *c);
/* Finding the speed of a new station is the one part that can wait. With `later` set
   lap_cw_work leaves it, and this does a small piece (at most 128 steps) and says whether
   there was one. Call it when the queue of the radio is empty, as long as there is time:
       cw->later = true;
       do read_all(); while (time_left() && lap_cw_guess(cw));
   With time enough the letters are the same as without. */
bool lap_cw_guess(lap_cw_t *c);
/* What stands far above the noise and is in no st[], or in one that is still NEW, so that a
   page can say what it does not read. One for 5 kHz, in no order. Returns how many. */
enum { LAP_CW_WAITS, LAP_CW_REFUSED, LAP_CW_EDGE };   /* not looked at yet, told off a moment ago, too near the end of the band */
typedef struct { float hz, level; uint8_t why; } lap_cw_place_t;
int lap_cw_unread(const lap_cw_t *c, lap_cw_place_t *out, int max);
/* The band was retuned: every station goes, the numbers go on. */
void lap_cw_forget(lap_cw_t *c);
/* k letters back, NULL when that one is not kept. */
const lap_cw_letter_t *lap_cw_at(const lap_cw_station_t *s, uint32_t k);
/* What was there on the tone of st[i] in a stretch of the last 8 seconds, for a picture
   or a sidetone: 1 is as strong as its marks, near 0 is a pause, -1 is not kept. */
float lap_cw_level(const lap_cw_t *c, int i, int32_t at_ms, int ms);
void lap_cw_fist(const lap_cw_station_t *s, lap_cw_fist_t *out);
/* "A", "SK" ... */
const char *lap_cw_name(char c);
/* ".-" for 'A', NULL for none. */
const char *lap_cw_code(char c);

#ifdef __cplusplus
}
#endif
#endif
