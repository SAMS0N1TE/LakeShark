#ifndef LS_LAP_SX_OOK_H
#define LS_LAP_SX_OOK_H

#include <stdbool.h>
#include <stdint.h>

/* Timestamp RSSI transitions on the socket. Keep a clipped prefix until
   the closing gap so a stuck carrier cannot turn into a train of bursts. */
typedef struct {
    int32_t *runs;
    unsigned capacity, count;
    uint32_t gap_us, max_us;
    float threshold_db, floor, upper, previous_dbm, peak;
    uint64_t first_us, changed_us, pending_us, last_us;
    bool active, high, clipped, have_floor, have_sample, pending;
} ls_sx_ook_t;

static inline void ls_sx_ook_append(ls_sx_ook_t *s, uint64_t now)
{
    uint64_t end = s->first_us + s->max_us;
    uint64_t until = now < end ? now : end;
    if (s->count < s->capacity && until > s->changed_us) {
        int32_t duration = (int32_t)(until - s->changed_us);
        s->runs[s->count++] = s->high ? duration : -duration;
    } else if (until > s->changed_us) {
        s->clipped = true;
    }
    if (now > end) s->clipped = true;
}

/* Sign steps track the median and 15/16 quantile of all idle samples.
   Use larger steps during radio warm-up, then freeze both during a burst. */
static inline void ls_sx_ook_track_idle(ls_sx_ook_t *s, float dbm, float step)
{
    if (!s->have_floor) {
        s->floor = s->upper = dbm;
        s->have_floor = true;
        return;
    }
    if (dbm > s->floor) s->floor += step;
    else if (dbm < s->floor) s->floor -= step;
    if (dbm > s->upper) s->upper += 3.75f * step;
    else s->upper -= 0.25f * step;
}

#define LS_SX_OOK_PERSIST_US 96u
/* Inside a burst, slice this far under its peak: a close transmitter's
   spaces (carrier leak) sit far over the idle floor but well under its marks. */
#define LS_SX_OOK_PEAK_DROP_DB 6.0f

/* True once per completed envelope. The caller consumes count and runs
   before the next sample. A terminal quiet gap is outside the signal. */
static inline bool ls_sx_ook_sample(ls_sx_ook_t *s, uint64_t now, float dbm)
{
    if (!s->have_floor) {
        ls_sx_ook_track_idle(s, dbm, 0.03125f);
        return false;
    }
    float start = s->floor + s->threshold_db;
    if (start < s->upper + 1.5f) start = s->upper + 1.5f;
    /* Average adjacent polls. Discard history across a task yield or missed
       reads, so a single spike cannot satisfy the persistence interval. */
    bool adjacent = s->have_sample && now - s->last_us < LS_SX_OOK_PERSIST_US;
    float level = adjacent ? 0.5f * (s->previous_dbm + dbm) : dbm;
    if (!adjacent) s->pending = false;
    s->previous_dbm = dbm;
    s->last_us = now;
    s->have_sample = true;

    /* Idle acquisition needs the full start level throughout. Within a
       frame, debounce the Schmitt output so weaker marks can survive dips. */
    float threshold = start;
    if (s->active) {
        if (level > s->peak) s->peak = level;
        if (threshold < s->peak - LS_SX_OOK_PEAK_DROP_DB) threshold = s->peak - LS_SX_OOK_PEAK_DROP_DB;
        bool was_high = s->pending ? !s->high : s->high;
        threshold -= was_high ? 4.0f : 2.0f;
    } else {
        ls_sx_ook_track_idle(s, dbm, 0.03125f);
    }
    bool high = level >= threshold;
    if (s->active && !s->high) {
        uint64_t gap_end = s->changed_us + s->gap_us;
        /* Let a mark that began before the deadline finish qualifying. */
        bool mark_in_gap = high && s->pending && s->pending_us < gap_end;
        if (now >= gap_end && !mark_in_gap) {
            s->active = false;
            s->pending = level >= start;
            s->pending_us = now;
            return true;
        }
    }
    if (high == s->high) {
        s->pending = false;
    } else if (!s->pending) {
        s->pending = true;
        s->pending_us = now;
    } else if (now - s->pending_us >= LS_SX_OOK_PERSIST_US) {
        /* Date a confirmed edge at the first crossing, on either polarity. */
        if (!s->active) {
            s->active = true;
            s->peak = level;
            s->first_us = s->pending_us;
            s->count = 0;
            s->clipped = false;
        } else {
            ls_sx_ook_append(s, s->pending_us);
        }
        s->high = high;
        s->changed_us = s->pending_us;
        s->pending = false;
    }
    return false;
}

#endif
