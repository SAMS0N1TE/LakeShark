#include "lr_reader_detect.h"

#include <math.h>
#include <string.h>

void lr_reader_init(lr_reader_detect_t *s)
{
    memset(s, 0, sizeof(*s));
    s->current = s->fixed_channel = -1;
}

static int carrier(const float *dbm)
{
    float peak = -200, second = -200, sum = 0;
    int bin = -1;
    for (int i = 0; i < LR_READER_BINS; i++) {
        float v = dbm[i];
        if (!isfinite(v) || v < -160 || v > 0) return -1;
        sum += v;
        if (v > peak) {
            second = peak;
            peak = v;
            bin = i;
        } else if (v > second) second = v;
    }
    /* A broadband rise or two simultaneous strong carriers cannot give a dwell. */
    return peak >= -78 && peak - second >= 7 && peak - sum / LR_READER_BINS >= 14 ? bin : -1;
}

void lr_reader_frame(lr_reader_detect_t *s, int64_t us, const float dbm[LR_READER_BINS])
{
    if (us < 0 || (s->frames && us <= s->last_us)) return;
    int ch = carrier(dbm);
    int64_t gap = us - s->last_us;
    /* A hop during a sequential sweep can give either two peaks or none. */
    if (gap > 160000 || us - s->last_peak_us > 160000) s->current = -1;
    if (ch < 0 && ++s->missing >= 2) s->current = -1;
    if (ch >= 0) {
        s->missing = 0;
        s->hits[ch]++;
        s->peaks++;
        if (ch != s->current) {
            if (s->current >= 0) {
                int64_t seen = s->last_peak_us - s->start_us;
                s->dwells++;
                /* The two sweeps straddling a hop only bound its time. */
                int offset = s->current - 3;  /* US reader grid starts at 902.75 MHz. */
                if (offset >= 0 && offset < 100 && !(offset & 1) &&
                    s->run_frames >= 2 && seen >= 12000 && seen <= 400000) {
                    s->good_dwells++;
                    s->dwell_seen_us = s->last_peak_us;
                    s->dwell_channel = s->current;
                    s->dwell_bins |= UINT64_C(1) << (offset / 2);
                }
            }
            s->start_us = us;
            s->run_frames = 0;
        }
        s->run_frames++;
        if (s->run_frames >= 6 && us - s->start_us > s->longest_us) {
            s->longest_us = us - s->start_us;
            s->fixed_channel = ch;
            s->fixed_seen_us = us;
        }
        s->current = ch;
        s->last_peak_us = us;
    }
    s->last_us = us;
    s->frames++;
}

lr_reader_result_t lr_reader_result(const lr_reader_detect_t *s)
{
    lr_reader_result_t r = {.kind = s->peaks ? LR_READER_ACTIVITY : LR_READER_QUIET, .channel = -1};
    unsigned channels = 0;
    for (uint64_t bits = s->dwell_bins; bits; bits &= bits - 1) channels++;
    if (channels >= 4 && s->good_dwells * 4ull >= s->dwells * 3ull &&
        s->peaks * 2ull >= s->frames) {
        r.kind = LR_READER_HOPPING;
        r.confidence = 55 + (channels > 20 ? 20 : channels) +
                       (s->good_dwells > 18 ? 18 : s->good_dwells);
    } else if (s->longest_us >= 800000 && s->fixed_channel >= 0 &&
               s->hits[s->fixed_channel] * 4ull >= s->frames * 3ull) {
        r.kind = LR_READER_FIXED;
        r.confidence = 35;  /* Many unrelated devices produce the same carrier. */
        r.channel = s->fixed_channel;
    }
    return r;
}
