/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lap_wide.h"
#include <string.h>

void lap_wide_begin(lap_wide_t *w, unsigned bins)
{
    memset(w, 0, sizeof(*w));
    w->bins = (uint8_t)(bins > LAP_WIDE_BINS ? LAP_WIDE_BINS : bins);
}

void lap_wide_row(lap_wide_t *w, const float *dbm)
{
    for (int i = 0; i < w->bins; i++) w->dbm[w->at][i] = (int8_t)(dbm[i] < -127 ? -127 : dbm[i] > 0 ? 0 : dbm[i]);
    w->at = (uint8_t)((w->at + 1) % LAP_WIDE_KEPT);
    if (w->rows < 255) w->rows++;
}

int lap_wide_held(const lap_wide_t *w, unsigned bin, int percent)
{
    uint8_t count[128] = {0};
    const int rows = w->rows < LAP_WIDE_KEPT ? w->rows : LAP_WIDE_KEPT;
    if (bin >= LAP_WIDE_BINS) return -127;
    for (int r = 0; r < rows; r++) count[-w->dbm[r][bin] & 127]++;
    int k = 0;
    for (int seen = count[0]; k < 127 && (!seen || seen * 100 < percent * rows); seen += count[k]) k++;
    return -k;
}
