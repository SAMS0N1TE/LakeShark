/* See lap_last.h. */
#include "lap_last.h"
#include "lakeshark_app.h"
#include <stdio.h>
#include <string.h>

#define SCHEMA 1
static const lap_last_table_t *find(const lap_last_t *l, uint32_t key)
{
    for (int i = 0; i < LAP_LAST_SETTINGS; i++) if (l->t[i].n && l->t[i].key == key) return &l->t[i];
    return NULL;
}
void lap_last_load(lap_last_t *l, const char *name)
{
    uint32_t schema = 0;
    if (lap_save_read(name, l->t, sizeof(l->t), &schema) != (int)sizeof(l->t) || schema != SCHEMA) memset(l->t, 0, sizeof(l->t));
    for (int i = 0; i < LAP_LAST_SETTINGS; i++)
        if (!l->t[i].size || (uint32_t)l->t[i].n * l->t[i].size > LAP_LAST_ROOM) l->t[i].n = 0;
    l->job = -1;
}
uint32_t lap_last_key(const void *setting, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)setting)[i]) * 16777619u;
    return h;
}
int lap_last_keep(lap_last_t *l, const char *name, uint32_t key, const void *rows, int size, int n)
{
    if (n < 1 || size < 1 || size > LAP_LAST_ROOM) return 0;
    if (n > LAP_LAST_ROOM / size) n = LAP_LAST_ROOM / size;
    lap_last_table_t *t = (lap_last_table_t *)find(l, key);
    uint32_t seq = 0;
    for (int i = 0; i < LAP_LAST_SETTINGS; i++) if (l->t[i].seq > seq) seq = l->t[i].seq;
    if (!t) { t = &l->t[0]; for (int i = 1; i < LAP_LAST_SETTINGS; i++) if (l->t[i].seq < t->seq) t = &l->t[i]; }
    lap_time_t now;
    memset(&now, 0, sizeof(now));
    lap_time(&now);
    memset(t, 0, sizeof(*t));
    *t = (lap_last_table_t){ .key = key, .at = now.synced ? (uint32_t)now.unix : 0, .seq = seq + 1, .n = (uint16_t)n, .size = (uint16_t)size };
    memcpy(t->data, rows, (size_t)n * (size_t)size);
    /* A pending job still owns a queue slot. Keep its handle until a
       later poll can release it, even if another visit ends quickly. */
    if (l->job >= 0 && lap_sd_poll(l->job) == LAP_SD_PENDING) return 0;
    l->job = lap_save_write(name, l->t, sizeof(l->t), SCHEMA);
    return l->job >= 0;
}
const void *lap_last_rows(const lap_last_t *l, uint32_t key, int size, int *n)
{
    const lap_last_table_t *t = find(l, key);
    *n = t && t->size == size ? t->n : 0;
    return *n ? t->data : NULL;
}
const char *lap_last_title(const lap_last_t *l, uint32_t key, char *out, size_t cap)
{
    const lap_last_table_t *t = find(l, key);
    lap_time_t now;
    char a[24] = "some time ago";                           /* the clock was not set then, or is not now */
    memset(&now, 0, sizeof(now));
    lap_time(&now);
    if (t && t->at && now.synced && (uint32_t)now.unix >= t->at) {
        const uint32_t s = (uint32_t)now.unix - t->at;
        if (s < 60) snprintf(a, sizeof(a), "just now");
        else if (s < 3600) snprintf(a, sizeof(a), "%u min ago", (unsigned)(s / 60));
        else if (s < 172800) snprintf(a, sizeof(a), "%u h ago", (unsigned)(s / 3600));
        else snprintf(a, sizeof(a), "%u days ago", (unsigned)(s / 86400));
    }
    snprintf(out, cap, "LAST TIME HERE, %s", a);
    return out;
}
