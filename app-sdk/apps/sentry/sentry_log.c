#include "sentry_log.h"

#include <stdio.h>
#include <string.h>

static uint8_t level_byte(float level)
{
    if (!(level > 0.0f)) return 0;
    if (level >= (float)SENTRY_TOP_DB) return SENTRY_TOP_DB;
    return (uint8_t)(int)(level + 0.5f);
}

static void env_push(sentry_ev_t *e, uint8_t v)
{
    e->env[e->env_n++] = v;
    if (e->env_n < SENTRY_ENV) return;
    for (int i = 0; i < SENTRY_ENV / 2; i++) {
        const uint8_t a = e->env[2 * i], b = e->env[2 * i + 1];
        e->env[i] = a > b ? a : b;
    }
    e->env_n = SENTRY_ENV / 2;
    e->env_step *= 2;
}

void sentry_env_add(sentry_ev_t *e, float level)
{
    const uint8_t v = level_byte(level);
    if (!e->env_step) e->env_step = 1;
    if (v > e->acc) e->acc = v;
    if (++e->acc_n < e->env_step) return;
    env_push(e, e->acc);
    e->acc = 0;
    e->acc_n = 0;
}

void sentry_env_close(sentry_ev_t *e)
{
    if (e->acc_n) env_push(e, e->acc);
    e->acc = 0;
    e->acc_n = 0;
}

int sentry_env_points(const sentry_ev_t *e, float *out, int n)
{
    const int m = e->env_n + (e->acc_n ? 1 : 0);
    if (m <= 0 || n <= 0) return 0;
    for (int i = 0; i < n; i++) {
        int a = i * m / n, b = (i + 1) * m / n;
        if (b <= a) b = a + 1;
        uint8_t v = 0;
        for (int k = a; k < b && k < m; k++) {
            const uint8_t x = k < e->env_n ? e->env[k] : e->acc;
            if (x > v) v = x;
        }
        out[i] = (float)v;
    }
    return n;
}

void sentry_det_init(sentry_det_t *d, float threshold, uint32_t hold_ms, uint32_t min_ms)
{
    memset(d, 0, sizeof(*d));
    d->threshold = threshold;
    d->hold_ms = hold_ms;
    d->min_ms = min_ms;
}

uint32_t sentry_det_len(const sentry_det_t *d)
{
    return d->up || d->above ? d->last_ms - d->first_ms : 0;
}

int sentry_det_stop(sentry_det_t *d)
{
    int out = 0;
    if (d->up) {
        d->ev.len_ms = d->last_ms - d->first_ms;
        sentry_env_close(&d->ev);
        if (d->counted) out = SENTRY_DOWN;
        else {
            out = SENTRY_BLIP;
            d->blips++;
        }
    }
    d->up = d->counted = false;
    d->above = 0;
    d->npend = 0;
    return out;
}

int sentry_det_feed(sentry_det_t *d, uint32_t now, float level)
{
    int out = 0;
    if (level >= d->threshold) {
        if (!d->up) {
            if (d->above == 0) {
                memset(&d->ev, 0, sizeof(d->ev));
                d->ev.env_step = 1;
                d->first_ms = now;
                d->npend = 0;
                out |= SENTRY_START;
            }
            d->above++;
        } else {
            for (int i = 0; i < d->npend; i++) sentry_env_add(&d->ev, (float)d->pend[i]);
            d->npend = 0;
        }
        d->last_ms = now;
        if (level > d->ev.peak_db) d->ev.peak_db = level;
        sentry_env_add(&d->ev, level);
        d->ev.len_ms = d->last_ms - d->first_ms;
        if (!d->up && d->above >= 2) {
            d->up = true;
            out |= SENTRY_UP;
        }
        if (d->up && !d->counted && d->last_ms - d->first_ms >= d->min_ms) {
            d->counted = true;
            out |= SENTRY_COUNTED;
        }
        return out;
    }
    if (!d->up) {
        d->above = 0;
        return out;
    }
    if (now - d->last_ms > d->hold_ms) return out | sentry_det_stop(d);
    if (d->npend == SENTRY_PEND) {
        for (int i = 0; i < d->npend; i++) sentry_env_add(&d->ev, (float)d->pend[i]);
        d->npend = 0;
    }
    d->pend[d->npend++] = level_byte(level);
    return out;
}

void sentry_ring_clear(sentry_ring_t *r)
{
    memset(r, 0, sizeof(*r));
}

const sentry_ev_t *sentry_ring_push(sentry_ring_t *r, const sentry_ev_t *e)
{
    r->head = (r->head + 1) % SENTRY_RING;
    r->ev[r->head] = *e;
    r->ev[r->head].seq = ++r->total;
    if (r->n < SENTRY_RING) r->n++;
    return &r->ev[r->head];
}

const sentry_ev_t *sentry_ring_at(const sentry_ring_t *r, int i)
{
    if (i < 0 || i >= r->n) return NULL;
    return &r->ev[(r->head - i + SENTRY_RING) % SENTRY_RING];
}

static long day_key(int year, int month, int day)
{
    return (long)year * 10000L + month * 100L + day;
}

void sentry_day_clear(sentry_day_t *d)
{
    memset(d, 0, sizeof(*d));
}

void sentry_day_roll(sentry_day_t *d, int year, int month, int day)
{
    if (d->year == year && d->month == month && d->day == day) return;
    sentry_day_clear(d);
    d->year = year;
    d->month = month;
    d->day = day;
}

bool sentry_day_add(sentry_day_t *d, const sentry_ev_t *e)
{
    const long have = day_key(d->year, d->month, d->day), at = day_key(e->year, e->month, e->day);
    if (at != have) {
        if (have && at < have) return false;
        sentry_day_roll(d, e->year, e->month, e->day);
    }
    if (!d->count || e->len_ms > d->longest_ms) {
        d->longest_ms = e->len_ms;
        d->longest_hour = e->hour;
        d->longest_minute = e->minute;
    }
    if (!d->count || e->peak_db > d->strongest_db) d->strongest_db = e->peak_db;
    d->count++;
    d->on_ms += e->len_ms;
    if (e->hour < 24) d->per_hour[e->hour]++;
    return true;
}

int sentry_day_busiest(const sentry_day_t *d, int *count)
{
    int best = -1, most = 0;
    for (int h = 0; h < 24; h++)
        if (d->per_hour[h] > most) {
            most = d->per_hour[h];
            best = h;
        }
    if (count) *count = most;
    return best;
}

bool sentry_quiet_hour(int hour, int from, int until)
{
    if (from == until) return false;
    if (from < until) return hour >= from && hour < until;
    return hour >= from || hour < until;
}

int sentry_fmt_len(char *out, size_t cap, uint32_t ms)
{
    const uint32_t tenths = (ms + 50u) / 100u, sec = (ms + 500u) / 1000u;
    if (tenths < 600u) return snprintf(out, cap, "%lu.%lu s", (unsigned long)(tenths / 10u), (unsigned long)(tenths % 10u));
    if (sec < 3600u) return snprintf(out, cap, "%lum%02lus", (unsigned long)(sec / 60u), (unsigned long)(sec % 60u));
    const uint32_t min = sec / 60u;
    return snprintf(out, cap, "%luh%02lum", (unsigned long)(min / 60u), (unsigned long)(min % 60u));
}

static int round_tenths(float v)
{
    return (int)(v * 10.0f + (v < 0.0f ? -0.5f : 0.5f));
}

static void fmt_tenths(char *out, size_t cap, int v)
{
    const unsigned a = (unsigned)(v < 0 ? -v : v);
    snprintf(out, cap, "%s%u.%u", v < 0 ? "-" : "", a / 10u, a % 10u);
}

int sentry_csv_line(const sentry_ev_t *e, char *out, size_t cap)
{
    char radio[sizeof(e->radio)], peak[16], floor_db[16];
    size_t k = 0;
    for (; k + 1 < sizeof(radio) && e->radio[k]; k++) {
        const char c = e->radio[k];
        radio[k] = c == ',' || c == '"' || c == '\n' || c == '\r' ? ' ' : c;
    }
    radio[k] = 0;
    fmt_tenths(peak, sizeof(peak), round_tenths(e->peak_db));
    fmt_tenths(floor_db, sizeof(floor_db), round_tenths(e->floor_db));
    const uint32_t len10 = (e->len_ms + 50u) / 100u;
    const uint32_t mhz = (uint32_t)(e->freq_hz / 1000000u), hz = (uint32_t)(e->freq_hz % 1000000u);
    const int n = snprintf(out, cap, "%04u-%02u-%02u,%02u:%02u:%02u,%lu.%lu,%s,%s,%lu.%06lu,%lu.%lu,%s,%u\n",
                           (unsigned)e->year, (unsigned)e->month, (unsigned)e->day, (unsigned)e->hour,
                           (unsigned)e->minute, (unsigned)e->second, (unsigned long)(len10 / 10u),
                           (unsigned long)(len10 % 10u), peak, floor_db, (unsigned long)mhz, (unsigned long)hz,
                           (unsigned long)(e->width_hz / 1000u), (unsigned long)(e->width_hz % 1000u / 100u), radio,
                           e->clock_set ? 1u : 0u);
    if (n < 0 || (size_t)n >= cap) {
        if (cap) out[0] = 0;
        return 0;
    }
    return n;
}

int sentry_csv_ring(const sentry_ring_t *r, char *out, size_t cap)
{
    const size_t head = sizeof(SENTRY_CSV_HEADER) - 1;
    if (cap <= head) return -1;
    memcpy(out, SENTRY_CSV_HEADER, head + 1);
    size_t at = head;
    for (int i = r->n - 1; i >= 0; i--) {
        const int n = sentry_csv_line(sentry_ring_at(r, i), out + at, cap - at);
        if (n <= 0) {
            out[at] = 0;
            return -1;
        }
        at += (size_t)n;
    }
    return (int)at;
}

int sentry_csv_name(char *out, size_t cap, const char *dir, const char *stem, int year, int month, int day,
                    int hour, int minute, int second)
{
    if (second < 0)
        return snprintf(out, cap, "%s/%s-%04d%02d%02d-%02d%02d.csv", dir, stem, year, month, day, hour, minute);
    return snprintf(out, cap, "%s/%s-%04d%02d%02d-%02d%02d%02d.csv", dir, stem, year, month, day, hour, minute,
                    second);
}
