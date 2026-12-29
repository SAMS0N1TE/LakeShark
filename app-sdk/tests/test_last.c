/* lap_last: what was found last time, one table for each setting. */
#include "../lib/lap_last.h"
#include "../include/lakeshark_app.h"
#include <stdio.h>
#include <string.h>

static uint8_t card[8192];
static size_t on_card;
static uint32_t card_schema;
static int64_t now = 1700000000;
static bool synced = true, no_card;
void lap_time(lap_time_t *t) { memset(t, 0, sizeof(*t)); t->unix = now; t->synced = synced; }
static int pending, writes;
int lap_sd_poll(int job) { return job == pending ? LAP_SD_PENDING : 0; }
int lap_save_write(const char *slot, const void *data, size_t len, uint32_t schema)
{
    (void)slot;
    if (no_card || len > sizeof(card)) return -1;
    memcpy(card, data, on_card = len);
    card_schema = schema;
    return ++writes;
}
int lap_save_read(const char *slot, void *data, size_t cap, uint32_t *schema)
{
    (void)slot;
    if (!on_card) return -1;
    memcpy(data, card, on_card < cap ? on_card : cap);
    *schema = card_schema;
    return (int)on_card;
}

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
typedef struct { int32_t hz; uint32_t every; } row_t;

int main(void)
{
    static lap_last_t L, M;
    static row_t many[200];
    char t[48];
    int n;
    const uint32_t a = 433920000, b = 868300000, ka = lap_last_key(&a, 4), kb = lap_last_key(&b, 4);
    const row_t r[2] = { { 1, 2 }, { 3, 4 } };
    lap_last_load(&L, "last");
    OK(!lap_last_rows(&L, ka, sizeof(row_t), &n) && n == 0);
    OK(lap_last_keep(&L, "last", ka, r, sizeof(row_t), 2));
    pending = L.job;
    OK(!lap_last_keep(&L, "last", ka, r, sizeof(row_t), 1));
    OK(writes == 1 && L.job == pending);
    pending = 0;
    OK(lap_last_keep(&L, "last", ka, r, sizeof(row_t), 2) && writes == 2);
    /* the other setting does not show it, and neither does another kind of row */
    OK(!lap_last_rows(&L, kb, sizeof(row_t), &n) && !lap_last_rows(&L, ka, sizeof(row_t) + 4, &n));
    now += 3 * 3600 + 5;
    lap_last_load(&M, "last");
    const row_t *back = lap_last_rows(&M, ka, sizeof(row_t), &n);
    OK(back && n == 2 && back[1].hz == 3);
    OK(!strcmp(lap_last_title(&M, ka, t, sizeof(t)), "LAST TIME HERE, 3 h ago"));
    /* a visit that found nothing leaves the table alone */
    lap_last_keep(&M, "last", ka, r, sizeof(row_t), 0);
    OK(lap_last_rows(&M, ka, sizeof(row_t), &n) && n == 2);
    /* a clock that is not set, now or then, gives no made-up age */
    synced = false;
    OK(!strcmp(lap_last_title(&M, ka, t, sizeof(t)), "LAST TIME HERE, some time ago"));
    lap_last_keep(&M, "last", kb, r, sizeof(row_t), 1);
    synced = true;
    OK(!strcmp(lap_last_title(&M, kb, t, sizeof(t)), "LAST TIME HERE, some time ago"));
    /* eight settings: the ninth takes the place of the one kept longest ago */
    for (uint32_t i = 0; i < 7; i++) lap_last_keep(&M, "last", 1000 + i, r, sizeof(row_t), 1);
    OK(!lap_last_rows(&M, ka, sizeof(row_t), &n) && lap_last_rows(&M, kb, sizeof(row_t), &n) && lap_last_rows(&M, 1006, sizeof(row_t), &n));
    /* more rows than fit, and no card */
    lap_last_keep(&M, "last", ka, many, sizeof(row_t), 200);
    OK(lap_last_rows(&M, ka, sizeof(row_t), &n) && n == LAP_LAST_ROOM / (int)sizeof(row_t));
    no_card = true;
    OK(!lap_last_keep(&M, "last", kb, r, sizeof(row_t), 2) && lap_last_rows(&M, kb, sizeof(row_t), &n) && n == 2);
    /* a file of another make is not read */
    card_schema = 7;
    lap_last_load(&M, "last");
    OK(!lap_last_rows(&M, ka, sizeof(row_t), &n));
    if (!bad) puts("last ok");
    return bad;
}
