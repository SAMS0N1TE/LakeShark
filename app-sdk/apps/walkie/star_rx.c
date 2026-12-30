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



#define CENTERED_HZ 3500.0f
#define HZ_PER_RADIAN (STAR_CHANNEL_RATE / STAR_TAU)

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

static void lowpass(float *taps, unsigned n, float cutoff, float rate)
{
    float sum = 0.0f;
    for (unsigned k = 0; k < n; ++k) {
        float t = k - 0.5f * (n - 1u);
        float x = STAR_TAU * cutoff / rate * t;
        float w = 0.54f - 0.46f * cosf(STAR_TAU * k / (n - 1u));
        taps[k] = w * (fabsf(t) < 0.01f ? 1.0f : sinf(x) / x);
        sum += taps[k];
    }
    for (unsigned k = 0; k < n; ++k)
        taps[k] /= sum;
}

void star_rx_init(star_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));

    /* The first filter only has to keep 31.25 kHz aliases off the channel.
       The second one is the channel. */
    lowpass(rx->wide, STAR_WIDE_TAPS, 14000.0f, STAR_IQ_RATE);
    lowpass(rx->channel, STAR_CHANNEL_TAPS, 6000.0f, STAR_CHANNEL_RATE);
    rx->deemphasis_step = 1.0f - expf(-1.0f / (STAR_CHANNEL_RATE * STAR_EMPHASIS_S));
    /* Keep the body of the voice until there is a tone to take out. */
    for (unsigned tone = 0; tone < 2; ++tone) {
        float cutoff = tone ? 320.0f : 180.0f;
        rx->voice_high[tone][0] = star_filter_coeff(cutoff, STAR_CHANNEL_RATE, 0.541196f, true);
        rx->voice_high[tone][1] = star_filter_coeff(cutoff, STAR_CHANNEL_RATE, 1.306563f, true);
    }
    rx->voice_low[0] = star_filter_coeff(3400.0f, STAR_CHANNEL_RATE, 0.541196f, false);
    rx->voice_low[1] = star_filter_coeff(3400.0f, STAR_CHANNEL_RATE, 1.306563f, false);
    rx->tone_low[0] = star_filter_coeff(295.0f, STAR_CHANNEL_RATE, 0.541196f, false);
    rx->tone_low[1] = star_filter_coeff(295.0f, STAR_CHANNEL_RATE, 1.306563f, false);
    rx->noise = 1.0e8f;
    rx->level = 0.55f;
    rx->talker = 0.8f;

    for (unsigned i = 0; i < STAR_CTCSS_COUNT; ++i)
        rx->tone_coeff[i] = 2.0f * cosf(STAR_TAU * star_ctcss_tenths[i] / (10u * TONE_RATE));
    tone_reset(&rx->tone);
}

static int16_t pcm_sample(star_rx_t *rx, float low, float voice)
{
    if (++rx->tone_phase == STAR_PCM_RATE / TONE_RATE) {
        rx->tone_phase = 0;
        tone_sample(&rx->tone, rx->tone_coeff, low);
    }
    /* Level the call, not the syllable: the gain follows the talker's peaks
       over seconds, so speech keeps its shape and only a shout is limited. */
    float size = fabsf(voice);
    rx->talker += (size > rx->talker ? 0.002f : 0.00002f) * (size - rx->talker);
    rx->talker = rx->talker < 0.45f ? 0.45f : rx->talker > 4.0f ? 4.0f : rx->talker;
    rx->level += 0.0002f * (0.44f / rx->talker - rx->level);
    return (int16_t)star_voice_limit(voice * rx->level * 32768.0f, 31000.0f, &rx->voice_peak);
}

/* hz: one discriminator sample at STAR_CHANNEL_RATE. */
static void voice_sample(star_rx_t *rx, float hz, int16_t *out, int capacity, int *written)
{
    float x = hz * (1.0f / STAR_TX_DEVIATION);
    float low = star_filter(&rx->tone_low[0], &rx->tone_history[0], x);
    low = star_filter(&rx->tone_low[1], &rx->tone_history[1], low);
    rx->deemphasis += rx->deemphasis_step * (x * STAR_EMPHASIS_1K - rx->deemphasis);
    const star_filter_coeff_t *high = rx->voice_high[rx->tone.ctcss || rx->tone.dcs];
    float voice = star_filter(&high[0], &rx->high_history[0], rx->deemphasis);
    voice = star_filter(&high[1], &rx->high_history[1], voice);
    voice = star_filter(&rx->voice_low[0], &rx->low_history[0], voice);
    voice = star_filter(&rx->voice_low[1], &rx->low_history[1], voice);

    /* 16000 / 31250 = 64 / 125. Keep the sample instants across reads. */
    rx->audio_phase += 64u;
    if (rx->audio_phase >= 125u) {
        rx->audio_phase -= 125u;
        float back = rx->audio_phase * (1.0f / 64.0f);
        int16_t pcm = pcm_sample(rx, low + (rx->last_tone - low) * back,
                                 voice + (rx->last_voice - voice) * back);
        if (*written < capacity)
            out[(*written)++] = pcm;
    }
    rx->last_tone = low;
    rx->last_voice = voice;
}

static void fir(const float *taps, unsigned n, const float *i, const float *q, float *oi, float *oq)
{
    float a = 0.0f, b = 0.0f;
    for (unsigned k = 0; k < n; ++k) {
        a += taps[k] * i[k];
        b += taps[k] * q[k];
    }
    *oi = a;
    *oq = b;
}

/* LR2021 first stage, 125 to 31.25 kS/s. */
static bool narrow(star_rx_t *rx, float *i, float *q)
{
    unsigned at = rx->wide_at;
    rx->wide_i[at] = rx->wide_i[at + STAR_WIDE_TAPS] = *i;
    rx->wide_q[at] = rx->wide_q[at + STAR_WIDE_TAPS] = *q;
    rx->wide_at = at + 1u == STAR_WIDE_TAPS ? 0u : at + 1u;
    if (++rx->wide_phase < STAR_IQ_RATE / STAR_CHANNEL_RATE)
        return false;
    rx->wide_phase = 0;
    fir(rx->wide, STAR_WIDE_TAPS, rx->wide_i + rx->wide_at, rx->wide_q + rx->wide_at, i, q);
    return true;
}

/* Channel filter and discriminator, Hz out for every sample in. */
static bool discriminate(star_rx_t *rx, float i, float q, float *hz, float *power)
{
    unsigned at = rx->line_at;
    rx->line_i[at] = rx->line_i[at + STAR_CHANNEL_TAPS] = i;
    rx->line_q[at] = rx->line_q[at + STAR_CHANNEL_TAPS] = q;
    rx->line_at = at + 1u == STAR_CHANNEL_TAPS ? 0u : at + 1u;
    fir(rx->channel, STAR_CHANNEL_TAPS, rx->line_i + rx->line_at, rx->line_q + rx->line_at, &i, &q);
    *power += i * i + q * q;

    float cross = rx->last_i * q - rx->last_q * i;
    float dot = rx->last_i * i + rx->last_q * q;
    rx->last_i = i;
    rx->last_q = q;
    if (!rx->have_iq) {
        rx->have_iq = true;
        return false;
    }
    float step = cross == 0.0f && dot == 0.0f ? 0.0f : HZ_PER_RADIAN * atan2f(cross, dot);
    *hz = step;

    /* Hiss is what a high-pass leaves above the voice: about 5 to 12 kHz. */
    float bend = step - 3.0f * rx->hiss[0] + 3.0f * rx->hiss[1] - rx->hiss[2];
    rx->hiss[2] = rx->hiss[1];
    rx->hiss[1] = rx->hiss[0];
    rx->hiss[0] = step;
    rx->noise += (rx->burst ? 0.01f : 0.0016f) * (bend * bend - rx->noise);

    if (fabsf(step) <= CENTERED_HZ)
        ++rx->centered;
    rx->odd = !rx->odd;
    if (!rx->odd && fabsf(step + rx->last_step) > 4.0f * STAR_TX_DEVIATION)
        rx->excursions += 2;
    rx->last_step = step;
    ++rx->measured;
    return true;
}

static int process_iq(star_rx_t *rx, const int16_t *iq, int pairs, unsigned rate, int16_t *out,
                      int capacity, bool pcm)
{
    rx->measured = 0;
    rx->centered = rx->excursions = 0;
    if (pairs <= 0 || !iq)
        return 0;
    if (!out)
        capacity = 0;

    float power = 0.0f;
    int written = 0;
    for (int n = 0; n < pairs; ++n, iq += 2) {
        float i = iq[0] * (1.0f / 32768.0f), q = iq[1] * (1.0f / 32768.0f), hz;
        if (rate == STAR_IQ_RATE && !narrow(rx, &i, &q))
            continue;
        if (!discriminate(rx, i, q, &hz, &power))
            continue;
        if (pcm) {
            voice_sample(rx, hz, out, capacity, &written);
            continue;
        }
        /* [1 2 1] / 4 has its null at the aliasing frequency. */
        float smooth = 0.25f * (hz + 2.0f * rx->digital[0] + rx->digital[1]);
        rx->digital[1] = rx->digital[0];
        rx->digital[0] = hz;
        if (rx->odd && written < capacity)
            out[written++] = (int16_t)smooth;
    }
    if (rx->measured)
        rx->power = power / rx->measured;
    return written;
}

int star_rx_process(star_rx_t *rx, const int16_t *iq, int pairs, unsigned rate, int16_t *out, int capacity)
{
    return process_iq(rx, iq, pairs, rate, out, capacity, true);
}

int star_rx_disc(star_rx_t *rx, const int16_t *iq, int pairs, unsigned rate, int16_t *out, int capacity)
{
    return process_iq(rx, iq, pairs, rate, out, capacity, false);
}

float star_rx_power_db(const star_rx_t *rx)
{
    return rx->power > 1.0e-12f ? 4.34294482f * logf(rx->power) : -120.0f;
}

float star_rx_quality_db(const star_rx_t *rx)
{
    /* Above threshold the hiss power falls dB for dB with C/N. */
    float db = 82.0f - 4.34294482f * logf(rx->noise + 1.0f);
    return db < 0.0f ? 0.0f : db;
}

bool star_rx_carrier(const star_rx_t *rx, int level, bool open)
{
    if (level <= 0)
        return true;
    float need = 3.0f + 2.7f * (level > 9 ? 9 : level);
    return star_rx_quality_db(rx) >= need - (open ? 2.5f : 0.0f);
}

uint16_t star_rx_ctcss_heard(const star_rx_t *rx)
{
    return rx->tone.ctcss;
}

uint16_t star_rx_tone_heard(const star_rx_t *rx)
{
    return rx->tone.dcs ? rx->tone.dcs : rx->tone.ctcss;
}
