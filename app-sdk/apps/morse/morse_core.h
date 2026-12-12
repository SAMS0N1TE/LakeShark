#ifndef MORSE_CORE_H
#define MORSE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MORSE_MSG_MAX 200
#define MORSE_RING_MAX 64

char morse_lookup(const char *code);
const char *morse_code_of(char c);
int morse_tape(const char *text, int len, char *out, size_t cap);

typedef struct {
    float thr_on, thr_off, snr_min, fixed_dot_ms;
    float floor_e, peak_e;
    bool key;
    uint32_t run_ms;
    float dot_ms;
    char sym[8];
    int nsym;
    bool letter_done, word_done;
} morse_dec_t;

void morse_dec_init(morse_dec_t *d);
void morse_dec_tune(morse_dec_t *d, int thr_pct, int snr_db, int fixed_wpm);
void morse_dec_rest(morse_dec_t *d);
char morse_dec_ms(morse_dec_t *d, float e);
int morse_dec_wpm(const morse_dec_t *d);
float morse_dec_snr_db(const morse_dec_t *d);

typedef struct {
    uint32_t seq;
    int16_t year;
    uint8_t month, day, hour, minute, second;
    bool synced;
    uint64_t freq_hz;
    int32_t tone_hz;
    uint8_t wpm;
    int8_t snr_db;
    uint16_t len;
    char text[MORSE_MSG_MAX + 1];
} morse_msg_t;

typedef struct {
    morse_msg_t m;
    uint32_t last_ms, wpm_sum;
    int32_t snr_sum;
    uint16_t letters;
} morse_seg_t;

void morse_seg_reset(morse_seg_t *g);
bool morse_seg_empty(const morse_seg_t *g);
bool morse_seg_full(const morse_seg_t *g);
bool morse_seg_add(morse_seg_t *g, char c, uint32_t now_ms, int wpm, int snr_db);
bool morse_seg_due(const morse_seg_t *g, uint32_t now_ms, uint32_t gap_ms, bool keyed);
int morse_seg_take(morse_seg_t *g, morse_msg_t *out);

typedef struct {
    morse_msg_t *m;
    int cap, head, count;
    uint32_t total;
} morse_ring_t;

void morse_ring_init(morse_ring_t *r, morse_msg_t *store, int cap);
void morse_ring_clear(morse_ring_t *r);
const morse_msg_t *morse_ring_push(morse_ring_t *r, const morse_msg_t *m);
const morse_msg_t *morse_ring_at(const morse_ring_t *r, int k);

int morse_csv_header(char *out, size_t cap);
int morse_csv_line(char *out, size_t cap, const morse_msg_t *m);
int morse_csv_path(char *out, size_t cap, const char *dir, const char *stem, int year, int month, int day,
                   int hour, int minute, int second);
int morse_wrap(const char *text, int len, int width, int *start, int *count, int max);

#endif
