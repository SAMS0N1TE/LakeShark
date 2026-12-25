/* LSSIM_NXDN: a call on the air through the real decoder (1), or one that is
   encrypted (enc). Built from the same generator the NXDN tests use. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "nxdn_gen.h"
#include "nxdn_watch.h"

void lssim_seed_nxdn(const char *how)
{
    static uint8_t dibits[8192];
    static float dev[8192], iq[2 * 240000 * 4];
    static int16_t audio[48000 * 4];
    ls_rng_t rng;
    ls_rng_seed(&rng, 7);
    memset(dibits, 0xFF, 120);
    const int site = nxdn_gen_control(dibits, 120, 8192, 8, 5, 1, 3045, 12);
    const nxdn_gen_call_t c = { .ran = 5, .src = 1207, .dst = 4410, .call_type = 1, .cipher = !strcmp(how, "enc") ? 1 : 0,
                                .voice_frames = 24, .outbound = 1, .preamble = 24 };
    int n = nxdn_gen_call(dibits, site, 8192, &c, &rng, NULL, NULL, 0);
    /* Cut before its end, so it is still talking. */
    n = n > 4 * 192 ? n - 4 * 192 : n;
    nxdn_iq_dev(dibits, n, 2400, dev);
    for (int i = 0; i < 120; i++) dev[i] = 1e9f;
    const nxdn_iq_channel_t ch = { .baud = 2400, .cn_db = 30.0f, .start_sym = 0.37f };
    const int pairs = nxdn_iq_render(dev, n, &ch, &rng, iq, 240000 * 4);
    int out = 0;
    float sum = 0;
    for (int i = 1; i < pairs; i++) {
        const float *a = iq + 2 * (i - 1), *b = iq + 2 * i;
        sum += atan2f(b[1] * a[0] - b[0] * a[1], b[0] * a[0] + b[1] * a[1]) * (240000.0f / 6.2831853f);
        if (i % 5 == 0) { audio[out++] = (int16_t)(sum < -32000 ? -32000 : sum > 32000 ? 32000 : sum); sum = 0; }
    }
    nxdn_watch_reset();
    for (int off = 0; off < out; off += 1024) nxdn_watch_samples(audio + off, out - off < 1024 ? out - off : 1024);
}
