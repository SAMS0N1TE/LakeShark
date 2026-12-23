/* A Bluetooth LE device list that stays usable in a busy room.

   Phones, earbuds and trackers change their random address every few
   minutes, and a crowd of them sends hundreds of adverts a second; listed by
   address they fill any screen with rows that come and go and jump about.
   This list keeps one row per device:

     - an address heard before (any of the last few a row used) lands on its
       own row;
     - a new address that changes (random, not static) joins a row whose
       advert has the same shape: maker, maker's sub-type and length, the
       services, the look, the name. Look-alikes in one room share a row,
       and the row counts the addresses it has heard;
     - public and static addresses never merge: they keep their own row.

   Order is stable: the rows sort (by signal, newest first or name) only
   when nobody has moved the cursor for a few seconds, a signal sort moves a
   row only past a clear margin, and HOLD freezes the order and the set of
   rows (new devices are counted, not added). Rows not heard for age_ms go,
   but never the pick and never while held.

   Filters (named only, strong only, by kind) apply to the shown view; the
   kinds come from the advert alone: trackers, phones, audio, wearables,
   beacons, other (known but none of those) and unknown (nothing to go on).

   Pure C: no lap calls, no allocation; the caller owns the table (about
   12 KB, put it on the heap). Addresses are in the radio's order (addr[5]
   is shown first), type 0 public, 1 random. */
#ifndef LAP_BLELIST_H
#define LAP_BLELIST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_BL_MAX 64           /* rows */
#define LAP_BL_ADDRS 4          /* addresses a row remembers */
#define LAP_BL_NAME 24
#define LAP_BL_AD 31            /* a legacy advert's bytes */
#define LAP_BL_SETTLE_MS 8000u  /* no re-sort this long after the cursor moved */
#define LAP_BL_SORT_MS 10000u   /* at most one re-sort this often: rows stay put long enough to read and pick */
#define LAP_BL_NEW_MS 15000u    /* a row this young is marked new */
#define LAP_BL_LIVE_MS 30000u   /* an address heard this recently counts as live */
#define LAP_BL_HYST 4           /* dB: a signal sort moves a row past another only by this much */
#define LAP_BL_STRONG (-70)     /* dBm: "strong only" */

enum { LAP_BL_K_UNKNOWN, LAP_BL_K_TRACKER, LAP_BL_K_PHONE, LAP_BL_K_AUDIO, LAP_BL_K_WEAR,
       LAP_BL_K_BEACON, LAP_BL_K_OTHER, LAP_BL_KINDS };
enum { LAP_BL_SORT_RSSI, LAP_BL_SORT_NEW, LAP_BL_SORT_NAME, LAP_BL_SORTS };
enum {
    LAP_BL_F_FULLNAME = 1,      /* its name came complete (AD 0x09) */
    LAP_BL_F_ROTATES = 2,       /* a random address that changes: may merge */
    LAP_BL_F_CONNECTABLE = 4,   /* reserved: the radio does not say yet */
};

/* What one advert says. */
typedef struct {
    char name[LAP_BL_NAME];
    uint8_t name_type;          /* 0x09 complete, 0x08 short, 0 none */
    uint16_t company;           /* 0xFFFF none */
    uint8_t sub;                /* the maker's own type byte (Apple continuity type), 0 none */
    uint16_t svc;               /* the first 16-bit service UUID heard, 0 none */
    uint16_t look;              /* appearance, 0 none */
    uint8_t kind;
    uint32_t fp;                /* the advert's shape */
} lap_bl_ad_t;

typedef struct {
    uint8_t addr[6], type;      /* the address heard last */
    uint8_t kind, flags;
    char name[LAP_BL_NAME];     /* its own name from an advert, "" none */
    int8_t rssi;                /* the latest advert */
    int16_t avg;                /* smoothed, in 1/16 dB */
    uint16_t company, svc, look;
    uint8_t sub;
    uint32_t fp, fp2;           /* the first shape heard, and the latest other one */
    uint32_t first, last, count, seq;
    uint16_t naddr;             /* addresses seen on this row */
    struct { uint8_t a[6]; uint32_t last; } ring[LAP_BL_ADDRS];
    uint8_t adv[LAP_BL_AD], adv_len, rsp[LAP_BL_AD], rsp_len;   /* the latest advert and scan response */
} lap_bl_row_t;

/* The words NAME sort uses for a row: the caller's label (owner names,
   remembered names, a maker). NULL: the row's own name. */
typedef const char *(*lap_bl_label_t)(const lap_bl_row_t *r, char *buf, size_t cap);

typedef struct {
    lap_bl_row_t row[LAP_BL_MAX];
    bool used[LAP_BL_MAX];
    int16_t ord[LAP_BL_MAX];    /* every row in shown order, filters aside */
    int nord;
    int16_t view[LAP_BL_MAX];   /* the rows shown, filters applied */
    int nview;
    /* settings, the caller's to change (then lap_bl_dirty) */
    uint8_t sort;
    uint16_t kinds;             /* a bit per kind shown; 0 all */
    bool named, strong, hold;
    uint32_t age_ms;            /* forget a row not heard this long; 0 never */
    lap_bl_label_t label;
    /* state */
    uint32_t touched, sorted, viewed, seq;
    bool dirty;
    uint32_t held_out;          /* new devices not added while held or full */
    uint32_t merged;            /* adverts that joined a row by their shape */
    uint32_t adverts, evicted;
    uint32_t rate_sec, rate_now, rate_last;    /* adverts this second and the last */
    char key[LAP_BL_MAX][12];   /* NAME sort keys */
} lap_bl_t;

void lap_bl_init(lap_bl_t *L);
/* Read an advert's AD records. False: malformed. */
bool lap_bl_parse(const uint8_t *ad, size_t n, lap_bl_ad_t *o);
/* One advert. pick: the row under the cursor (never evicted), -1 none.
   Returns the row it landed on, or -1 (held and new, or a scan response
   from an address not seen). *made: a new row (the caller clears its own
   per-row data for that index). */
int lap_bl_heard(lap_bl_t *L, const uint8_t addr[6], uint8_t type, int rssi, const uint8_t *ad, size_t n,
                 bool scan_response, uint32_t now, int pick, bool *made);
/* The cursor moved or the list was touched: no re-sort for a while. */
void lap_bl_touch(lap_bl_t *L, uint32_t now);
/* Settings changed: rebuild the view at the next tick. */
void lap_bl_dirty(lap_bl_t *L);
/* Once a frame: ages rows out, re-sorts when allowed, rebuilds the view at
   most every 250 ms (or at once when dirty). True when the view changed. */
bool lap_bl_tick(lap_bl_t *L, uint32_t now, int pick);
/* Would this row be shown under the filters? */
bool lap_bl_wanted(const lap_bl_t *L, const lap_bl_row_t *r);
/* Where a row is in the view, or -1. */
int lap_bl_view_index(const lap_bl_t *L, int slot);
/* The row an address is on (any address it remembers), or -1. */
int lap_bl_find(const lap_bl_t *L, const uint8_t addr[6], uint8_t type);
/* Addresses of this row heard in the last LAP_BL_LIVE_MS. */
int lap_bl_live(const lap_bl_row_t *r, uint32_t now);
bool lap_bl_is_new(const lap_bl_row_t *r, uint32_t now);
int lap_bl_count(const lap_bl_t *L);   /* rows held */
/* Words for a kind: "tracker", ...; a letter for its column: T P A W B O ?. */
const char *lap_bl_kind_word(int kind);
char lap_bl_kind_letter(int kind);
const char *lap_bl_sort_word(int sort);
/* An advert's records copied whole, padding and broken tails left out, at
   most 31 bytes: ready to send as a legacy advert. Returns bytes. */
int lap_bl_ad_clean(const uint8_t *in, size_t n, uint8_t out[LAP_BL_AD]);

#ifdef __cplusplus
}
#endif
#endif
