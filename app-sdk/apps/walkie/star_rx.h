#ifndef STAR_RX_H
#define STAR_RX_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STAR_IQ_RATE 125000u      /* LR2021 */
#define STAR_CHANNEL_RATE 31250u  /* SX1262, and the LR2021 after its first filter */
#define STAR_DISC_RATE 15625u     /* what the digital decoders take */
#define STAR_PCM_RATE 16000u
#define STAR_TX_RATE 100000u
#define STAR_TX_DEVIATION 2500u
#define STAR_CTCSS_TONES 50u
#define STAR_CTCSS_COUNT STAR_CTCSS_TONES
#define STAR_DCS_COUNT 104u
#define STAR_TONE_COUNT (1u + STAR_CTCSS_TONES + 2u * STAR_DCS_COUNT)

#define STAR_DCS_PHASES 8u
#define STAR_CTCSS_WINDOW 400u
#define STAR_TX_FIFO 256u
#define STAR_WIDE_TAPS 24u
#define STAR_CHANNEL_TAPS 41u
/* Two-way radio speech is pre-emphasized 6 dB an octave over the whole voice
   band. Unity gain at 1 kHz. */
#define STAR_EMPHASIS_S 530.0e-6f
#define STAR_EMPHASIS_1K 3.477f

typedef struct {
    float b0, b1, a1, a2;
} star_filter_coeff_t;

typedef struct {
    float one, two;
} star_filter_state_t;

typedef struct {
    uint32_t word, candidate;
    unsigned phase, count, bits, repeat_in;
    uint16_t selection;
    float sum;
} star_dcs_clock_t;

typedef struct {
    float samples[STAR_CTCSS_WINDOW], energy, dc, dcs_low;
    unsigned pos, filled, hop, ctcss_hold, dcs_hold;
    uint16_t ctcss, dcs;
    star_dcs_clock_t clock[STAR_DCS_PHASES];
} star_tone_t;

typedef struct {
    unsigned measured, centered, excursions;

    float wide[STAR_WIDE_TAPS], channel[STAR_CHANNEL_TAPS];
    float wide_i[2 * STAR_WIDE_TAPS], wide_q[2 * STAR_WIDE_TAPS];
    float line_i[2 * STAR_CHANNEL_TAPS], line_q[2 * STAR_CHANNEL_TAPS];
    unsigned wide_at, wide_phase, line_at;
    float last_i, last_q, last_step, power, noise;
    float hiss[3], digital[2];
    bool have_iq, odd;
    bool burst;     /* set for a carrier of 27 ms bursts: the meter follows one */

    star_filter_coeff_t voice_high[2][2], voice_low[2], tone_low[2];
    star_filter_state_t high_history[2], low_history[2], tone_history[2];
    float deemphasis, deemphasis_step, last_voice, last_tone;
    float voice_peak, talker, level, tone_coeff[STAR_CTCSS_COUNT];
    unsigned audio_phase, tone_phase;
    star_tone_t tone;
} star_rx_t;

typedef struct {
    star_filter_coeff_t voice_high, voice_low;
    star_filter_state_t high_history, low_history;
    float last_voice, last_deviation, error, dcs_shape, gain, voice_peak, level_power, level_gain;
    uint32_t dcs_word;
    unsigned phase, tone_phase, dcs_bit;
    uint16_t ctcss_tenths, mic_fade;
    unsigned head, used, bit_count;
    uint8_t partial, fifo[STAR_TX_FIFO];
} star_tx_t;

/* Tone selections start with Off = 0, then CTCSS, normal DCS and inverted DCS.
   DCS codes are nine-bit integers conventionally displayed in octal. */
extern const uint16_t star_ctcss_tenths[STAR_CTCSS_COUNT];
extern const uint16_t star_dcs_octal[STAR_DCS_COUNT];
uint16_t star_ctcss_dhz(unsigned selection);
uint32_t star_dcs_word(uint16_t code);
bool star_tone_matches(uint16_t required, uint16_t observed);
uint32_t star_channel_hz(unsigned channel);

void star_rx_init(star_rx_t *rx);
void star_rx_tone_reset(star_rx_t *rx);

/* rate is STAR_IQ_RATE or STAR_CHANNEL_RATE, iq interleaved signed 16-bit
   I/Q. PCM output is signed mono at STAR_PCM_RATE. Samples above capacity
   are dropped after processing. */
int star_rx_process(star_rx_t *rx, const int16_t *iq, int pairs, unsigned rate, int16_t *out, int capacity);

/* The discriminator at STAR_DISC_RATE in Hz, DC included, for the digital
   decoders. No voice or tone processing. */
int star_rx_disc(star_rx_t *rx, const int16_t *iq, int pairs, unsigned rate, int16_t *out, int capacity);

/* Carrier to noise in the channel, dB, from the hiss above the voice band.
   Works on both radios, whatever the level. About 0 with no carrier. */
float star_rx_quality_db(const star_rx_t *rx);
/* The noise squelch: level 0 is always open, 9 wants a full-quieting signal. */
bool star_rx_carrier(const star_rx_t *rx, int level, bool open);

/* Narrow-channel RMS power in dBFS and the tone heard in the latest stream. */
float star_rx_power_db(const star_rx_t *rx);
uint16_t star_rx_ctcss_heard(const star_rx_t *rx);
uint16_t star_rx_tone_heard(const star_rx_t *rx);

void star_tx_init(star_tx_t *tx, uint16_t tone);
void star_tx_set_gain(star_tx_t *tx, float gain);
/* Fade only voice deviation at the start of an analog microphone capture. */
void star_tx_mic_start(star_tx_t *tx);

/* Push 16 kHz PCM (NULL inserts silence) and get the number consumed. */
int star_tx_push(star_tx_t *tx, const int16_t *pcm, int count);

/* Append one 16 kHz deviation sample in the range [-1, 1], bypassing the
   speech filters, gain and squelch tone. False means the queue is full. */
bool star_tx_baseband(star_tx_t *tx, float deviation);

/* Drain complete, MSB-first bytes of packed 100 kbit/s 2-FSK symbols. */
int star_tx_pull(star_tx_t *tx, uint8_t *packed, int capacity);

#ifdef __cplusplus
}
#endif

#endif
