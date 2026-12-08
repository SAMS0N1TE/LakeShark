#include "lap_sig_private.h"

/* Wire values of LAP_BITS_FSK and LAP_BITS_OOK in the app ABI. */
enum { LAP_SIG_TX_FSK = 1, LAP_SIG_TX_OOK = 3 };

int lap_sig_tx_settings(const lap_sig_params_t *p, uint64_t capture_hz, uint8_t *modulation,
                        uint32_t *bitrate, uint32_t *deviation_hz, uint64_t *frequency_hz)
{
    if (!p || !modulation || !bitrate || !deviation_hz || !frequency_hz) return LAP_SIG_EINVAL;
    unsigned needed = LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_SPS;
    if (p->mod == LAP_SIG_FSK) needed |= LAP_SIG_HAVE_FSK;
    else if (!lap_sig_amplitude(p->mod)) return LAP_SIG_EUNSURE;
    float baud = roundf(p->baud), offset = roundf(p->offset_hz);
    float dev = p->mod == LAP_SIG_FSK ? roundf(p->deviation_hz) : 0.0f;
    if ((p->have & needed) != needed || !(baud >= 1.0f && baud < 4294967296.0f) ||
        !(dev >= 0.0f && dev < 4294967296.0f) || (p->mod == LAP_SIG_FSK && dev == 0.0f) || !(fabsf(offset) < 18446744073709551616.0f))
        return LAP_SIG_EUNSURE;
    uint64_t delta = lap_sig_float_to_u64(fabsf(offset));
    if (offset < 0.0f ? delta > capture_hz : delta > UINT64_MAX - capture_hz) return LAP_SIG_EINVAL;
    *modulation = p->mod == LAP_SIG_FSK ? LAP_SIG_TX_FSK : LAP_SIG_TX_OOK;
    *bitrate = (uint32_t)baud;
    *deviation_hz = (uint32_t)dev;
    *frequency_hz = offset < 0.0f ? capture_hz - delta : capture_hz + delta;
    return LAP_SIG_OK;
}

/* Modulator.modulate: phase accumulates across FSK symbol boundaries. */
int lap_sig_modulate(const uint8_t *bit, uint32_t n, uint8_t mod, float baud, float dev_hz,
                     uint32_t rate_hz, int amp, uint32_t pause, int8_t *iq, uint32_t max_pairs)
{
    if ((!bit && n) || !iq || !rate_hz || amp < 1 || amp > 127 ||
        !(baud > 0.0f && baud <= (float)rate_hz) ||
        (mod != LAP_SIG_OOK && mod != LAP_SIG_FSK) ||
        (mod == LAP_SIG_FSK && !(dev_hz > 0.0f && dev_hz < (float)rate_hz * 0.5f)))
        return LAP_SIG_EINVAL;
    float period = (float)rate_hz / baud;
    if ((n && !(period <= (float)INT_MAX)) || pause > INT_MAX ||
        (float)n * period > (float)INT_MAX) return LAP_SIG_ESPACE;
    uint64_t ticks = n ? lap_sig_float_to_u64(roundf(period * LAP_SIG_TICK)) : 0;
    uint64_t count = ((uint64_t)n * ticks + LAP_SIG_TICK / 2u) / LAP_SIG_TICK + pause;
    if (count > max_pairs || count > INT_MAX || count > SIZE_MAX / 2) return LAP_SIG_ESPACE;
    uint32_t step = mod == LAP_SIG_FSK ? (uint32_t)roundf(dev_hz / (float)rate_hz * 4294967296.0f) : 0;
    uint32_t phase = 0, i = 0;
    uint64_t edge = LAP_SIG_TICK / 2u;
    for (uint32_t j = 0; j < n; ++j) {
        edge += ticks;
        uint32_t end = (uint32_t)(edge / LAP_SIG_TICK);
        uint32_t change = bit[j] ? step : 0u - step;
        int level = mod == LAP_SIG_OOK && !bit[j] ? 0 : amp;
        for (; i < end; ++i) {
            phase += change;
            int a = level * lap_sig_sin_q15(phase + UINT32_C(0x40000000));
            int b = level * lap_sig_sin_q15(phase);
            iq[2u * (size_t)i] = (int8_t)((a + (a < 0 ? -16383 : 16383)) / 32767);
            iq[2u * (size_t)i + 1u] = (int8_t)((b + (b < 0 ? -16383 : 16383)) / 32767);
        }
    }
    memset(iq + 2u * (size_t)i, 0, (size_t)pause * 2u);
    return (int)count;
}
