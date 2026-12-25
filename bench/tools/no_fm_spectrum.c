/* The FM spectrum for the tests that draw ls_square_tune.c with no receiver. */
#include "apps/fm/fm_spectrum.h"
bool fm_spectrum_read(float *bins, int n, uint32_t now_ms, fm_spectrum_snapshot_t *snapshot)
{
    (void)bins; (void)n; (void)now_ms; (void)snapshot;
    return false;
}
