/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_drone_wide.h"
#include "esp_attr.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void ls_drone_level(ls_drone_watch_entry_t *e, float dbm, int64_t now)
{
    e->rssi_dbm = dbm;
    e->peak_dbm = fmaxf(e->peak_dbm, dbm);
    e->last_us = now;
    unsigned h = e->history_count;
    if (h && now - e->history[h - 1].us < 1000000) return;
    if (h == LS_DW_HISTORY) { memmove(e->history, e->history + 1, (h - 1) * sizeof(e->history[0])); h--; }
    e->history[h] = (ls_dw_rssi_t){ now, dbm };
    e->history_count = ++h;
    e->db_per_10s = 0;
    if (h >= 8) {                   /* the last four against the four before */
        const ls_dw_rssi_t *p = &e->history[h - 8];
        const float s = (float)(p[6].us - p[2].us) / 1e6f;
        e->db_per_10s = (p[4].dbm + p[5].dbm + p[6].dbm + p[7].dbm - p[0].dbm - p[1].dbm - p[2].dbm - p[3].dbm) / 4 * 10 / s;
    }
    e->trend = e->db_per_10s >= 6 ? LS_DW_APPROACHING : e->db_per_10s <= -6 ? LS_DW_RECEDING : LS_DW_STEADY;
}

static EXT_RAM_BSS_ATTR ls_drone_watch_entry_t s_wide[LS_DRONE_WIDES];
static EXT_RAM_BSS_ATTR lap_wide_past_t s_past;
static unsigned s_round;            /* the last one looked at, counted from 1 */

static void look(const lap_wide_t *w, int64_t at)
{
    lap_wide_say_t say[LAP_WIDE_SAYS];
    int n = lap_wide_find(w, 2400, 83.5f / (float)(w->bins - 1), say, LAP_WIDE_SAYS);
    n = lap_wide_again(&s_past, say, n);
    for (int i = 0; i < n; i++) {
        if (say[i].kind != LAP_WIDE_NARROW && say[i].kind != LAP_WIDE_OFFSET) continue;
        ls_drone_watch_entry_t *e = NULL, *old = s_wide;
        for (int k = 0; k < LS_DRONE_WIDES; k++) {
            if (s_wide[k].id && s_wide[k].link_hits == say[i].kind && fabsf((float)(s_wide[k].centre_hz / 1e6) - say[i].mhz) < 3) e = &s_wide[k];
            if (s_wide[k].last_us < old->last_us) old = &s_wide[k];
        }
        if (!e || at - e->last_us > 60000000) {
            if (!e) e = old;
            *e = (ls_drone_watch_entry_t){ .id = (uint64_t)(LS_DW_WIDE24 + 1) << 56 | (uint64_t)say[i].kind << 16 | (uint32_t)say[i].mhz,
                                           .source = LS_DW_WIDE24, .confidence = LS_DW_SEEN, .band_mhz = 2400, .calibrated = true,
                                           .first_us = at, .peak_dbm = -128, .link_hits = say[i].kind };
        }
        e->centre_hz = (uint64_t)(say[i].mhz * 1000) * 1000;
        snprintf(e->channel, sizeof(e->channel), "%.0f MHz at %.0f", say[i].width, say[i].mhz);
        ls_drone_level(e, say[i].dbm, at);
    }
}

int ls_drone_wide(ls_drone_watch_entry_t *out, int cap, int64_t now)
{
    static EXT_RAM_BSS_ATTR lap_wide_t w;
    int64_t last;
    const unsigned round = ls_drone_watch_wide(&w, &last) + 1;
    /* A round is over when the radio has gone on to another source, or, with this source alone, before it starts anew. */
    if (round != s_round && ((w.rows >= LS_DW_WIDE_ROWS && now - last > 1000000) || w.rows >= LS_DW_WIDE_FULL - 20)) {
        s_round = round;
        look(&w, last);
    }
    int n = 0;
    for (int i = 0; i < LS_DRONE_WIDES && n < cap; i++)
        if (s_wide[i].id && now - s_wide[i].last_us < 60000000) out[n++] = s_wide[i];
    return n;
}
