#include "star_dsp.h"

#include <string.h>

#define DCS_CODE_MASK 0x1ffu
#define DCS_MARK 0x800u

const uint16_t star_ctcss_tenths[STAR_CTCSS_COUNT] = {
    670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000,
    1035, 1072, 1109, 1148, 1188, 1230, 1273, 1318, 1365, 1413, 1462,
    1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835,
    1862, 1899, 1928, 1966, 1995, 2035, 2065, 2107, 2181, 2257, 2291,
    2336, 2418, 2503, 2541,
};

const uint16_t star_dcs_octal[STAR_DCS_COUNT] = {
    0023, 0025, 0026, 0031, 0032, 0036, 0043, 0047, 0051, 0053, 0054, 0065,
    0071, 0072, 0073, 0074, 0114, 0115, 0116, 0122, 0125, 0131, 0132, 0134,
    0143, 0145, 0152, 0155, 0156, 0162, 0165, 0172, 0174, 0205, 0212, 0223,
    0225, 0226, 0243, 0244, 0245, 0246, 0251, 0252, 0255, 0261, 0263, 0265,
    0266, 0271, 0274, 0306, 0311, 0315, 0325, 0331, 0332, 0343, 0346, 0351,
    0356, 0364, 0365, 0371, 0411, 0412, 0413, 0423, 0431, 0432, 0445, 0446,
    0452, 0454, 0455, 0462, 0464, 0465, 0466, 0503, 0506, 0516, 0523, 0526,
    0532, 0546, 0565, 0606, 0612, 0624, 0627, 0631, 0632, 0654, 0662, 0664,
    0703, 0712, 0723, 0731, 0732, 0734, 0743, 0754,
};

uint32_t star_dcs_word(uint16_t code)
{
    /* The twelve data bits go first on the air, least significant bit first. */
    uint32_t payload = DCS_MARK | (code & DCS_CODE_MASK);
    uint32_t remainder = 0;
    for (unsigned bit = 12; bit > 0; --bit) {
        bool feedback = ((payload >> (bit - 1)) ^ (remainder >> 10)) & 1u;
        remainder = (remainder << 1) & 0x7ffu;
        if (feedback)
            remainder ^= 0x475u;
    }
    return payload | (remainder << 12);
}



uint16_t star_ctcss_dhz(unsigned selection)
{
    return selection > 0 && selection <= STAR_CTCSS_TONES ? star_ctcss_tenths[selection - 1] : 0;
}

void star_tx_init(star_tx_t *tx, uint16_t tone)
{
    memset(tx, 0, sizeof(*tx));
    tx->gain = tx->level_gain = 1.0f;
    tx->voice_high = star_filter_coeff(280.0f, STAR_PCM_RATE, 0.707107f, true);
    tx->voice_low = star_filter_coeff(3000.0f, STAR_PCM_RATE, 0.707107f, false);
    tx->ctcss_tenths = star_ctcss_dhz(tone);
    if (tone > STAR_CTCSS_COUNT && tone < STAR_TONE_COUNT)
        tx->dcs_word = star_selected_dcs_word(tone);
}

void star_tx_set_gain(star_tx_t *tx, float gain)
{
    tx->gain = gain > 0.0f ? star_limit(gain, 16.0f) : 0.0f;
}

enum {
    MIC_MUTE_SAMPLES = STAR_PCM_RATE * 50 / 1000,
    MIC_RAMP_SAMPLES = STAR_PCM_RATE * 20 / 1000,
};

void star_tx_mic_start(star_tx_t *tx)
{
    tx->mic_fade = MIC_MUTE_SAMPLES + MIC_RAMP_SAMPLES;
}

static float tx_tone(star_tx_t *tx)
{
    if (tx->ctcss_tenths) {
        float tone = 0.15f * sinf(STAR_TAU * tx->tone_phase / (10u * STAR_PCM_RATE));
        tx->tone_phase += tx->ctcss_tenths;
        if (tx->tone_phase >= 10u * STAR_PCM_RATE)
            tx->tone_phase -= 10u * STAR_PCM_RATE;
        return tone;
    }
    if (tx->dcs_word) {
        float tone = (tx->dcs_word >> tx->dcs_bit) & 1u ? 0.19f : -0.19f;
        tx->tone_phase += STAR_DCS_PHASE_STEP;
        if (tx->tone_phase >= 10u * STAR_PCM_RATE) {
            tx->tone_phase -= 10u * STAR_PCM_RATE;
            if (++tx->dcs_bit == STAR_DCS_BITS)
                tx->dcs_bit = 0;
        }
        /* Round DCS transitions to keep the code below the voice band. */
        tx->dcs_shape += 0.094f * (tone - tx->dcs_shape);
        return tx->dcs_shape;
    }
    return 0.0f;
}

static bool tx_has_room(const star_tx_t *tx)
{
    unsigned next_bits = (tx->phase + 25u) / 4u;
    return tx->used + (tx->bit_count + next_bits) / 8u <= STAR_TX_FIFO;
}

static void tx_symbol(star_tx_t *tx, float deviation)
{
    tx->error += deviation;
    bool high = tx->error >= 0.0f;
    tx->error += high ? -1.0f : 1.0f;
    tx->partial = (uint8_t)((tx->partial << 1) | high);
    if (++tx->bit_count == 8u) {
        tx->fifo[(tx->head + tx->used) % STAR_TX_FIFO] = tx->partial;
        ++tx->used;
        tx->bit_count = 0;
        tx->partial = 0;
    }
}

static void tx_deviation(star_tx_t *tx, float next)
{
    /* 100000 / 16000 = 25 / 4. Interpolate at each symbol instant and carry
       the phase, fractional FSK error and partial byte across calls. */
    float slope = (next - tx->last_deviation) * (1.0f / 25.0f);
    for (unsigned phase = 4u - tx->phase; phase <= 25u; phase += 4u)
        tx_symbol(tx, tx->last_deviation + slope * phase);
    tx->phase = (tx->phase + 25u) % 4u;
    tx->last_deviation = next;
}

/* Speech keeps an even loudness on the air. Without this a quiet voice moved
   the carrier 100 to 300 Hz of the 2500 there are, and the noise came along.
   The gain falls in 3 ms, rises over 200 ms and stays put in the pauses. */
static float tx_level(star_tx_t *tx, float x)
{
    const float power = x * x;
    tx->level_power += (power > tx->level_power ? 0.02f : 0.0012f) * (power - tx->level_power);
    if (tx->level_power > 0.004f * 0.004f) {
        float want = 0.34f / sqrtf(tx->level_power);
        want = want > 24.0f ? 24.0f : want < 0.5f ? 0.5f : want;
        tx->level_gain += (want < tx->level_gain ? 0.03f : 0.0004f) * (want - tx->level_gain);
    }
    return x * tx->level_gain;
}

int star_tx_push(star_tx_t *tx, const int16_t *pcm, int count)
{
    int consumed = 0;
    for (; consumed < count && tx_has_room(tx); ++consumed) {
        float voice = pcm ? pcm[consumed] * (1.0f / 32768.0f) : 0.0f;
        voice = star_filter(&tx->voice_high, &tx->high_history, voice);
        voice = star_filter(&tx->voice_low, &tx->low_history, voice);
        float emphasized = (voice + STAR_EMPHASIS_S * STAR_PCM_RATE * (voice - tx->last_voice)) *
                           (1.0f / STAR_EMPHASIS_1K);
        tx->last_voice = voice;
        if (tx->mic_fade) {
            /* Let the PCM filters settle while the tone and symbols run. */
            float ramp = 0.f;
            if (tx->mic_fade <= MIC_RAMP_SAMPLES) {
                ramp = (MIC_RAMP_SAMPLES + 1 - tx->mic_fade) * (1.f / MIC_RAMP_SAMPLES);
                ramp *= ramp * (3.f - 2.f * ramp);
            }
            emphasized *= ramp;
            --tx->mic_fade;
        }
        float headroom = tx->ctcss_tenths || tx->dcs_word ? 0.78f : 0.98f;
        float limited = star_voice_limit(tx_level(tx, emphasized * tx->gain), headroom, &tx->voice_peak);
        tx_deviation(tx, limited + tx_tone(tx));
    }
    return consumed;
}

bool star_tx_baseband(star_tx_t *tx, float deviation)
{
    if (!tx_has_room(tx))
        return false;
    tx_deviation(tx, deviation == deviation ? star_limit(deviation, 1.0f) : 0.0f);
    return true;
}

int star_tx_pull(star_tx_t *tx, uint8_t *packed, int capacity)
{
    if (!packed || capacity <= 0)
        return 0;

    unsigned count = tx->used < (unsigned)capacity ? tx->used : (unsigned)capacity;
    unsigned first = STAR_TX_FIFO - tx->head;
    if (first > count)
        first = count;
    memcpy(packed, tx->fifo + tx->head, first);
    memcpy(packed + first, tx->fifo, count - first);
    tx->head = (tx->head + count) % STAR_TX_FIFO;
    tx->used -= count;
    return (int)count;
}
