#include "star_dsp.h"

#include <string.h>

#define TONE_RATE 1000u
#define DCS_CODE_MASK 0x1ffu
#define DCS_MARK 0x800u
#define DCS_MARK_MASK 0xe00u
#define DCS_PHASE_PERIOD 10000u
#define CTCSS_HOP 50u

static uint16_t dcs_selection(uint32_t word)
{
    unsigned marker = word & DCS_MARK_MASK;
    bool inverted = marker == (DCS_MARK ^ DCS_MARK_MASK);
    if (marker != DCS_MARK && !inverted)
        return 0;
    if (inverted)
        word ^= STAR_DCS_MASK;

    uint16_t code = word & DCS_CODE_MASK;
    if (star_dcs_word(code) != word)
        return 0;
    for (unsigned i = 0; i < STAR_DCS_COUNT; ++i) {
        if (star_dcs_octal[i] == code)
            return STAR_CTCSS_COUNT + 1u + i + (inverted ? STAR_DCS_COUNT : 0u);
    }
    return 0;
}

static uint32_t rotate_dcs(uint32_t word)
{
    return (word >> 1) | ((word & 1u) << (STAR_DCS_BITS - 1));
}

bool star_tone_matches(uint16_t required, uint16_t observed)
{
    if (required == 0)
        return true;
    if (!observed || required >= STAR_TONE_COUNT || observed >= STAR_TONE_COUNT)
        return false;
    if (required == observed)
        return true;
    if (required <= STAR_CTCSS_COUNT || observed <= STAR_CTCSS_COUNT)
        return false;

    uint32_t want = star_selected_dcs_word(required);
    uint32_t got = star_selected_dcs_word(observed);
    for (unsigned i = 0; i < STAR_DCS_BITS; ++i) {
        if (want == got)
            return true;
        got = rotate_dcs(got);
    }
    return false;
}

static uint16_t canonical_dcs(uint32_t word, uint16_t selection)
{
    /* Rotated aliases have the same waveform. Prefer the lowest octal code. */
    unsigned lowest = (selection - (STAR_CTCSS_COUNT + 1u)) % STAR_DCS_COUNT;
    for (unsigned i = 1; i < STAR_DCS_BITS; ++i) {
        word = rotate_dcs(word);
        uint16_t alias = dcs_selection(word);
        if (!alias)
            continue;
        unsigned index = (alias - (STAR_CTCSS_COUNT + 1u)) % STAR_DCS_COUNT;
        if (index < lowest || (index == lowest && alias < selection)) {
            lowest = index;
            selection = alias;
        }
    }
    return selection;
}

static void track_dcs(star_tone_t *tone, float sample)
{
    for (unsigned i = 0; i < STAR_DCS_PHASES; ++i) {
        star_dcs_clock_t *clock = &tone->clock[i];
        clock->sum += sample;
        ++clock->count;
        clock->phase += STAR_DCS_PHASE_STEP;
        if (clock->phase < DCS_PHASE_PERIOD)
            continue;

        clock->phase -= DCS_PHASE_PERIOD;
        float symbol = clock->sum;
        unsigned count = clock->count;
        clock->sum = 0.0f;
        clock->count = 0;
        if (fabsf(symbol) < 0.012f * count) {
            clock->bits = 0;
            clock->repeat_in = 0;
            continue;
        }

        clock->word >>= 1;
        if (symbol > 0.0f)
            clock->word |= 1u << (STAR_DCS_BITS - 1);
        if (clock->bits < STAR_DCS_BITS && ++clock->bits < STAR_DCS_BITS)
            continue;
        if (clock->repeat_in && --clock->repeat_in == 0 && clock->word == clock->candidate) {
            tone->dcs = clock->selection;
            tone->dcs_hold = 270;
            clock->repeat_in = STAR_DCS_BITS;
            continue;
        }
        if (!clock->repeat_in) {
            uint16_t selection = dcs_selection(clock->word);
            if (selection) {
                clock->repeat_in = STAR_DCS_BITS;
                clock->candidate = clock->word;
                clock->selection = canonical_dcs(clock->word, selection);
            }
        }
    }
}

static void correlate(float c, const float *samples, unsigned n, float *a, float *b)
{
    for (unsigned i = 0; i < n; ++i) {
        float next = samples[i] + c * *a - *b;
        *b = *a;
        *a = next;
    }
}

static void estimate_ctcss(star_tone_t *tone, const float *coeff)
{
    if (tone->energy < 0.0002f * STAR_CTCSS_WINDOW)
        return;

    float best = 0.0f;
    float runner_up = 0.0f;
    unsigned selection = 0;
    for (unsigned i = 0; i < STAR_CTCSS_COUNT; ++i) {
        float a = 0.0f;
        float b = 0.0f;
        correlate(coeff[i], tone->samples + tone->pos, STAR_CTCSS_WINDOW - tone->pos, &a, &b);
        correlate(coeff[i], tone->samples, tone->pos, &a, &b);
        float power = a * a + b * b - coeff[i] * a * b;
        if (power > best) {
            runner_up = best;
            best = power;
            selection = i + 1;
        } else if (power > runner_up) {
            runner_up = power;
        }
    }

    /* Require both low-band energy concentrated in the tone and a clear
       winner among the standard frequencies. */
    if (best > 0.24f * STAR_CTCSS_WINDOW * tone->energy && best > 1.65f * runner_up) {
        tone->ctcss = selection;
        tone->ctcss_hold = 115;
    }
}

static void tone_sample(star_tone_t *tone, const float *coeff, float x)
{
    tone->dc += 0.0187f * (x - tone->dc); /* about 3 Hz */
    x -= tone->dc;
    if (tone->ctcss_hold && --tone->ctcss_hold == 0)
        tone->ctcss = 0;
    if (tone->dcs_hold && --tone->dcs_hold == 0)
        tone->dcs = 0;

    tone->dcs_low += 0.58f * (x - tone->dcs_low);
    track_dcs(tone, tone->dcs_low);

    float old = tone->samples[tone->pos];
    tone->energy += x * x - old * old;
    tone->samples[tone->pos++] = x;
    if (tone->pos == STAR_CTCSS_WINDOW)
        tone->pos = 0;
    if (tone->filled < STAR_CTCSS_WINDOW)
        ++tone->filled;
    if (++tone->hop == CTCSS_HOP) {
        tone->hop = 0;
        if (tone->filled == STAR_CTCSS_WINDOW)
            estimate_ctcss(tone, coeff);
    }
}

static void tone_reset(star_tone_t *tone)
{
    memset(tone, 0, sizeof(*tone));
    for (unsigned i = 0; i < STAR_DCS_PHASES; ++i)
        tone->clock[i].phase = DCS_PHASE_PERIOD * i / STAR_DCS_PHASES;
}



#define IQ_STRIDE (STAR_IQ_RATE / STAR_DISC_RATE)
#define DISC_PER_TURN 32768.0f
#define DISC_FULL_DEVIATION (65536.0f * STAR_TX_DEVIATION / (2u * STAR_DISC_RATE))
#define CENTERED_HZ 3500u
#define CENTERED_COUNTS (CENTERED_HZ * 65536u / (2u * STAR_DISC_RATE))

uint32_t star_channel_hz(unsigned channel)
{
    if (channel < 1u || channel > 16u)
        return 0;
    return 446006250u + (channel - 1u) * 12500u;
}

void star_rx_tone_reset(star_rx_t *rx)
{
    tone_reset(&rx->tone);
    memset(rx->tone_history, 0, sizeof(rx->tone_history));
    rx->tone_phase = 0;
}

void star_rx_init(star_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));

    /* Six-pole low-pass selects the NFM channel before 8:1 decimation.
       Set the gain at DC to unity so the channel power has dBFS units. */
    rx->channel[0] = star_filter_coeff(6400.0f, STAR_IQ_RATE, 0.517638f, false);
    rx->channel[1] = star_filter_coeff(6400.0f, STAR_IQ_RATE, 0.707107f, false);
    rx->channel[2] = star_filter_coeff(6400.0f, STAR_IQ_RATE, 1.931852f, false);
    rx->voice_high[0] = star_filter_coeff(310.0f, STAR_PCM_RATE, 0.541196f, true);
    rx->voice_high[1] = star_filter_coeff(310.0f, STAR_PCM_RATE, 1.306563f, true);
    rx->voice_low = star_filter_coeff(3100.0f, STAR_PCM_RATE, 0.707107f, false);
    rx->tone_low[0] = star_filter_coeff(295.0f, STAR_PCM_RATE, 0.541196f, false);
    rx->tone_low[1] = star_filter_coeff(295.0f, STAR_PCM_RATE, 1.306563f, false);

    for (unsigned i = 0; i < STAR_CTCSS_COUNT; ++i)
        rx->tone_coeff[i] = 2.0f * cosf(STAR_TAU * star_ctcss_tenths[i] / (10u * TONE_RATE));
    tone_reset(&rx->tone);
}

static int16_t pcm_sample(star_rx_t *rx, float disc)
{
    float low = star_filter(&rx->tone_low[0], &rx->tone_history[0], disc);
    low = star_filter(&rx->tone_low[1], &rx->tone_history[1], low);
    if (++rx->tone_phase == STAR_PCM_RATE / TONE_RATE) {
        rx->tone_phase = 0;
        tone_sample(&rx->tone, rx->tone_coeff, low);
    }

    /* A 75 us de-emphasis followed by a speech-band filter. */
    rx->deemphasis += 0.5654f * (disc - rx->deemphasis);
    float voice = star_filter(&rx->voice_high[0], &rx->high_history[0], rx->deemphasis);
    voice = star_filter(&rx->voice_high[1], &rx->high_history[1], voice);
    voice = star_filter(&rx->voice_low, &rx->low_history, voice);
    /* Bring up low-deviation speech and reserve headroom for loud peaks. */
    return (int16_t)star_voice_limit(voice * 42500.0f, 31750.0f, &rx->voice_peak);
}

static void process_disc_sample(star_rx_t *rx, int16_t disc, int16_t *out, int capacity, int *written)
{
    /* 16000 / 15625 = 128 / 125. Keep the same sample instants across reads. */
    float next = disc / DISC_FULL_DEVIATION;
    float slope = (next - rx->disc_previous) * (1.0f / 128.0f);
    for (unsigned phase = 125u - rx->audio_phase; phase <= 128u; phase += 125u) {
        int16_t pcm = pcm_sample(rx, rx->disc_previous + slope * phase);
        if (*written < capacity)
            out[(*written)++] = pcm;
    }
    rx->audio_phase = (rx->audio_phase + 128u) % 125u;
    rx->disc_previous = next;
}

static bool iq_discriminator(star_rx_t *rx, const int16_t *iq, int16_t *disc, float *power)
{
    float i = iq[0] * (1.0f / 32768.0f);
    float q = iq[1] * (1.0f / 32768.0f);
    for (unsigned p = 0; p < 3; ++p) {
        i = star_filter(&rx->channel[p], &rx->i_history[p], i);
        q = star_filter(&rx->channel[p], &rx->q_history[p], q);
    }

    ++rx->iq_phase;
    if (rx->iq_phase == IQ_STRIDE / 2u) {
        rx->mid_i = i;
        rx->mid_q = q;
    }
    if (rx->iq_phase < IQ_STRIDE)
        return false;
    rx->iq_phase = 0;
    *power += i * i + q * q;

    if (rx->have_iq) {
        float cross = rx->iq_i * q - rx->iq_q * i;
        float dot = rx->iq_i * i + rx->iq_q * q;
        float radians = cross == 0.0f && dot == 0.0f ? 0.0f : atan2f(cross, dot);
        *disc = (int16_t)star_limit(radians * (DISC_PER_TURN / STAR_TAU), 32767.0f);

        /* Count phase jumps outside twice the nominal voice deviation.
           DC-biased noise can pass the short-step centering check. */
        if (fabsf(radians) > STAR_TAU * (2.0f * STAR_TX_DEVIATION / STAR_DISC_RATE))
            ++rx->excursions;

        /* Check the shorter phase step for scan qualification. At 15.625
           kS/s an adjacent 12.5 kHz carrier can alias into the passband. */
        float short_cross = rx->mid_i * q - rx->mid_q * i;
        float short_dot = rx->mid_i * i + rx->mid_q * q;
        if (short_dot > 0.0f && fabsf(short_cross) <= 0.8492f * short_dot)
            ++rx->centered; /* tan(2 pi * 3500 / 31250) */
        ++rx->measured;
    } else {
        *disc = 0;
        rx->have_iq = true;
    }
    rx->iq_i = i;
    rx->iq_q = q;
    return true;
}

static int process_iq(star_rx_t *rx, const int16_t *iq, int pairs, int16_t *out,
                      int capacity, bool pcm)
{
    rx->measured = 0;
    rx->centered = rx->excursions = 0;
    if (pairs <= 0 || !iq)
        return 0;
    if (!out)
        capacity = 0;

    float power = 0.0f;
    unsigned demodulated = 0;
    int written = 0;
    for (int i = 0; i < pairs; ++i, iq += 2) {
        int16_t disc;
        if (!iq_discriminator(rx, iq, &disc, &power))
            continue;

        ++demodulated;
        if (pcm)
            process_disc_sample(rx, disc, out, capacity, &written);
        else if (written < capacity)
            out[written++] = disc;
    }
    if (demodulated)
        rx->power = power / demodulated;
    return written;
}

int star_rx_process(star_rx_t *rx, const int16_t *iq, int pairs, int16_t *out, int capacity)
{
    return process_iq(rx, iq, pairs, out, capacity, true);
}

int star_rx_disc(star_rx_t *rx, const int16_t *iq, int pairs, int16_t *out, int capacity)
{
    return process_iq(rx, iq, pairs, out, capacity, false);
}

int star_rx_process_fm(star_rx_t *rx, const int16_t *disc, int count, int16_t *out, int capacity)
{
    rx->measured = 0;
    rx->centered = rx->excursions = 0;
    if (count <= 0 || !disc)
        return 0;
    if (!out)
        capacity = 0;

    rx->measured = (unsigned)count;
    int written = 0;
    for (int i = 0; i < count; ++i) {
        int sample = disc[i];
        if (sample >= -(int)CENTERED_COUNTS && sample <= (int)CENTERED_COUNTS)
            ++rx->centered;
        process_disc_sample(rx, disc[i], out, capacity, &written);
    }
    return written;
}

float star_rx_power_db(const star_rx_t *rx)
{
    return rx->power > 1.0e-12f ? 4.34294482f * logf(rx->power) : -120.0f;
}

uint16_t star_rx_ctcss_heard(const star_rx_t *rx)
{
    return rx->tone.ctcss;
}

uint16_t star_rx_tone_heard(const star_rx_t *rx)
{
    return rx->tone.dcs ? rx->tone.dcs : rx->tone.ctcss;
}

void star_squelch_init(star_squelch_t *gate)
{
    memset(gate, 0, sizeof(*gate));
}

bool star_squelch_update(star_squelch_t *gate, float db, int level, uint32_t now_ms)
{
    if (level <= 0) {
        gate->open = true;
        gate->pending = false;
        return true;
    }
    if (level > 9)
        level = 9;
    float threshold = -104.0f + 4.0f * level;
    bool desired = db >= threshold - (gate->open ? 3.0f : 0.0f);
    if (desired == gate->open) {
        gate->pending = false;
    } else if (!gate->pending) {
        gate->pending = true;
        gate->pending_ms = now_ms;
    } else if (now_ms - gate->pending_ms >= (desired ? 20u : 40u)) {
        gate->open = desired;
        gate->pending = false;
    }
    return gate->open;
}
