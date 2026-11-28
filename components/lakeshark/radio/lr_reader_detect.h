#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LR_READER_BINS = 105, LR_READER_FIRST_HZ = 902000000, LR_READER_STEP_HZ = 250000 };
typedef enum { LR_READER_QUIET, LR_READER_ACTIVITY, LR_READER_FIXED, LR_READER_HOPPING } lr_reader_kind_t;
typedef struct {
    unsigned frames, peaks, hits[LR_READER_BINS], good_dwells, dwells;
    uint64_t dwell_bins;
    int current, fixed_channel;
    int64_t dwell_seen_us, fixed_seen_us;
    int dwell_channel;
    int64_t start_us, last_us, last_peak_us, longest_us;
    unsigned run_frames, missing;
} lr_reader_detect_t;
typedef struct { lr_reader_kind_t kind; unsigned confidence; int channel; } lr_reader_result_t;

void lr_reader_init(lr_reader_detect_t *s);
/* us is the midpoint of a complete sweep, in monotonic microseconds. */
void lr_reader_frame(lr_reader_detect_t *s, int64_t us, const float dbm[LR_READER_BINS]);
lr_reader_result_t lr_reader_result(const lr_reader_detect_t *s);

#ifdef __cplusplus
}
#endif
