#pragma once

#include "lakeshark_app.h"

typedef struct {
    uint32_t clean, corrected, rejected;
} lap_fm_rds_errors_t;

/* Read the current WFM decoder's counters in one action. On failure the
   caller's snapshot stays intact. */
static inline int lap_fm_rds_errors(lap_fm_rds_errors_t *out)
{
    if (!out) return LAP_ACT_BADARG;
    char reply[40];
    const int status = lap_action("fm.broadcast", "errors", reply, sizeof(reply));
    if (status != LAP_ACT_OK) return status;

    uint32_t counts[3] = {0};
    const char *p = reply;
    for (int i = 0; i < 3; ++i) {
        if (*p < '0' || *p > '9') return LAP_ACT_FAILED;
        do {
            const uint32_t digit = (uint32_t)(*p++ - '0');
            if (counts[i] > (UINT32_MAX - digit) / 10u) return LAP_ACT_FAILED;
            counts[i] = counts[i] * 10u + digit;
        } while (*p >= '0' && *p <= '9');
        if (*p != (i == 2 ? '\0' : ' ')) return LAP_ACT_FAILED;
        ++p;
    }
    out->clean = counts[0];
    out->corrected = counts[1];
    out->rejected = counts[2];
    return LAP_ACT_OK;
}
