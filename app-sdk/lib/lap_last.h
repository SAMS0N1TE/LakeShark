/* What was found last time, for an empty page: a table kept on the card for
   each setting, with its age. Eight settings are kept, the oldest goes first.

       typedef struct { int32_t hz; uint32_t every_us; } row_t;        // yours, up to 480 bytes in all
       static lap_last_t L;
       lap_last_load(&L, "last");                                      // at the start
       const uint32_t key = lap_last_key(&setting, sizeof(setting));   // frequency, filter, all that matters
       lap_last_keep(&L, "last", key, rows, sizeof(row_t), n);         // when it ends

       const row_t *r = lap_last_rows(&L, key, sizeof(row_t), &n);     // NULL: nothing from this setting
       if (r) lap_put_str(1, y, lap_last_title(&L, key, t, sizeof(t)), LAP_UI_DIM);   // "LAST TIME HERE, 3 h ago"

   Draw it dimmer than what is live, and always with its title: old must not look
   like new. A setting is only ever shown its own table. */
#ifndef LAP_LAST_H
#define LAP_LAST_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_LAST_SETTINGS 8
#define LAP_LAST_ROOM 480
typedef struct { uint32_t key, at, seq; uint16_t n, size; uint32_t data[LAP_LAST_ROOM / 4]; } lap_last_table_t;   /* at: unix time, 0 without a clock */
typedef struct { lap_last_table_t t[LAP_LAST_SETTINGS]; int job; } lap_last_t;

void lap_last_load(lap_last_t *l, const char *name);
uint32_t lap_last_key(const void *setting, size_t n);
/* Rows past the room are left out. Zero rows keep the previous visit.
   False means no write was queued. If the card was busy, retry with the same rows later. */
int lap_last_keep(lap_last_t *l, const char *name, uint32_t key, const void *rows, int size, int n);
const void *lap_last_rows(const lap_last_t *l, uint32_t key, int size, int *n);
const char *lap_last_title(const lap_last_t *l, uint32_t key, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
