#include "lr_reader_detect.h"
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>

static void frames(lr_reader_detect_t *s, int ch, int count, int step)
{
    float dbm[LR_READER_BINS];
    for (int k = 0; k < count; k++) {
        for (int i = 0; i < LR_READER_BINS; i++)
            dbm[i] = -111 + (i + k) % 7;
        if (ch >= 0) dbm[ch] = -49 - k % 8;
        lr_reader_frame(s, s->last_us + step, dbm);
    }
}

int main(void)
{
    lr_reader_detect_t s;
    lr_reader_init(&s);
    frames(&s, -1, 20, 25000);
    assert(lr_reader_result(&s).kind == LR_READER_QUIET);
    for (unsigned i = 0; i < 50; i++) {
        frames(&s, 3 + 2 * ((i*13) % 50), 8 + i%8, 25000);
        if (i % 3 == 0) frames(&s, -1, 1, 25000);
    }
    lr_reader_result_t r = lr_reader_result(&s);
    assert(r.kind == LR_READER_HOPPING && r.confidence > 75 && s.good_dwells == 49);
    lr_reader_init(&s);
    frames(&s, 55, 50, 20000);  /* 915.75 MHz */
    r = lr_reader_result(&s);
    assert(r.kind == LR_READER_FIXED && r.channel == 55 && r.confidence < 50);

    lr_reader_init(&s);
    for (unsigned i = 0; i < 12; i++) frames(&s, i, 45, 25000);
    assert(lr_reader_result(&s).kind == LR_READER_ACTIVITY);
    lr_reader_init(&s);
    for (unsigned i = 0; i < 50; i++) frames(&s, i, 1, 25000);
    assert(lr_reader_result(&s).kind == LR_READER_ACTIVITY);
    lr_reader_init(&s);
    for (unsigned i = 0; i < 50; i++) frames(&s, 55, 1, 250000);
    assert(lr_reader_result(&s).kind == LR_READER_ACTIVITY);
    lr_reader_init(&s);
    for (unsigned i = 0; i < 15; i++) {
        frames(&s, i, 4, 20000);
        frames(&s, -1, 3, 20000);
    }
    assert(lr_reader_result(&s).kind == LR_READER_ACTIVITY);

    lr_reader_init(&s);
    for (int i = 0; i < 25; i++) frames(&s, 4 + 2*i, 8, 25000);
    assert(lr_reader_result(&s).kind == LR_READER_ACTIVITY);
    lr_reader_init(&s);
    frames(&s, LR_READER_BINS - 1, 60, 25000);
    assert(lr_reader_result(&s).channel == LR_READER_BINS - 1);

    float dbm[LR_READER_BINS];
    lr_reader_init(&s);
    for (int k = 0; k < 80; k++) {
        for (int i = 0; i < LR_READER_BINS; i++) dbm[i] = k < 20 ? -60 : -106;
        if (k >= 20) dbm[k%50] = k < 40 ? -93 : -51;
        if (k >= 40 && k < 60) dbm[(k+8)%50] = -54;
        if (k >= 60) dbm[(k+1)%50] = NAN;
        lr_reader_frame(&s, 1000 + k*20000, dbm);
    }
    assert(s.peaks == 0 && lr_reader_result(&s).kind == LR_READER_QUIET);
    puts("reader sweeps: hopping, fixed, dwell bounds, gaps, interference and invalid data passed");
}
