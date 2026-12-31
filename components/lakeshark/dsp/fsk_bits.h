/* 2-FSK bits out of a narrow I/Q stream: channel filter, discriminator,
   offset tracking, bit clock and a 32-bit sync search that takes either
   polarity. No allocation, no waits; the caller owns the state. */
#ifndef LS_FSK_BITS_H
#define LS_FSK_BITS_H
#include <stdbool.h>
#include <stdint.h>
#define FSK_BITS_TAPS 25
#define FSK_BITS_BOX  16
/* Whole bytes behind a sync word, first bit in the top. `restarted` marks the
   first of a new frame; `inverted` says the sync matched upside down, and the
   bytes are then as received, not turned round. */
typedef void (*fsk_bits_fn)(void *ctx, uint8_t byte, bool restarted, bool inverted);
typedef struct {
    float fir[FSK_BITS_TAPS], i[2 * FSK_BITS_TAPS], q[2 * FSK_BITS_TAPS];
    float box[FSK_BITS_BOX], sum, prev_i, prev_q, mean, last, phase, step, slow;
    unsigned at, box_n, box_at, warm;
    uint32_t sync, shift;
    uint8_t byte, bits;
    bool taken, framed, inverted, first;
    fsk_bits_fn out;
    void *ctx;
} fsk_bits_t;
/* False when the rate gives under 2.5 or over 20 samples a bit. */
bool fsk_bits_init(fsk_bits_t *s, uint32_t rate_hz, uint32_t bitrate, uint32_t deviation_hz,
                   uint32_t sync, fsk_bits_fn out, void *ctx);
void fsk_bits_reset(fsk_bits_t *s);           /* a gap in the stream */
void fsk_bits_feed(fsk_bits_t *s, const int16_t *pairs, int n);
/* How far the carrier sits from the middle of the channel, Hz. */
float fsk_bits_offset(const fsk_bits_t *s, uint32_t rate_hz);
#endif
