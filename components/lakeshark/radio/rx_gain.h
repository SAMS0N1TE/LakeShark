#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>

/* One writer per physical input. Publish the gain only after a successful
   driver operation. A zero manual setting and AUTO are distinct. For RTL,
   read_step is negative when the driver has no tuner gain readback. */
typedef struct {
    atomic_int applied, read_step, automatic, lna, vga, amp, stamp, peak, noise, clips;
    atomic_int levelpm, noisepm;
    unsigned count, high, diff, rails;
    uint32_t since;
} rx_meter_t;

static inline bool rx_meter_live(const rx_meter_t *m, uint32_t now)
{
    uint32_t stamp = m ? (uint32_t)m->stamp : 0;
    return stamp && now - stamp < 750000;
}

enum { RX_FM, RX_P25, RX_FALLS, RX_SURVEY, RX_LAP, RX_GAIN_APPS };
rx_meter_t *rx_lr_meter(void);
rx_meter_t *rx_rtl_meter(void);
rx_meter_t *rx_hack_meter(void);
void rx_lr_bind(int app, bool active);
void rx_lr_choose(int app, int step, bool save);
int rx_lr_choice(int app);

/* Observe raw components before decimation or audio AGC. Sample at most
   64 pairs per drain. Mean absolute first difference on each channel is
   a noise proxy, also sensitive to off-centre carriers. Full scale is
   route dependent. Keep the count for the whole display interval. */
static inline void rx_meter_block(rx_meter_t *m, const uint8_t *d, size_t n,
                                  int stride, int bias, int full, uint32_t now)
{
    const size_t pair = 2 * stride;
    const size_t skip = (1 + n / (64 * pair)) * pair;
    for (size_t i = 0; i + pair * 2 <= n; i += skip) {
        for (size_t j = i; j < i + pair; j += stride) {
            int a = bias ? d[j] - bias : (int8_t)d[j];
            int b = bias ? d[j+pair] - bias : (int8_t)d[j+pair];
            unsigned mag = a < 0 ? -a : a;
            if (mag > m->high) m->high = mag;
            m->rails += a <= -full || a >= full-1;
            m->diff += a > b ? a-b : b-a;
            m->count++;
        }
    }
    if (now - m->since >= 125000 && m->count) {
        unsigned peak = m->high * 1000 / full;
        unsigned noise = (uint64_t)m->diff * 1000 / m->count / full;
        m->levelpm = peak;
        m->noisepm = noise;
        m->peak = peak / 10;
        m->noise = noise / 10;
        m->clips = m->rails;
        m->stamp = (int)now;
        m->count = m->high = m->diff = m->rails = 0;
        m->since = now;
    }
}
