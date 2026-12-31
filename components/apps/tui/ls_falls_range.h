/* What FALLS remembers and what its number pad says: the ranges the user
   named and the app last chosen for a frequency of each band (the view each
   radio was left in is ls_wf_source's). Pure but for the one save, so the bench runs
   all of it. */
#ifndef LS_FALLS_RANGE_H
#define LS_FALLS_RANGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_FR_SAVED   16                 /* ranges the user can keep */
#define LS_FR_NAME    13
#define LS_FR_BANDS   16

typedef struct { uint32_t lo, hi; char name[LS_FR_NAME]; } ls_fr_range_t;
typedef struct {
    uint16_t version, count;
    ls_fr_range_t range[LS_FR_SAVED];
    char app[LS_FR_BANDS][12];           /* "fm:NFM", by ls_fr_band_of */
} ls_fr_store_t;

/* The one copy, read from NVS the first time. */
ls_fr_store_t *ls_fr_store(void);
/* Write it if it changed since the last write. */
bool ls_fr_save(void);

bool ls_fr_add(ls_fr_store_t *s, uint32_t lo, uint32_t hi, const char *name);
bool ls_fr_delete(ls_fr_store_t *s, int i);
/* What was loaded is worth using; false leaves an empty store. */
bool ls_fr_check(ls_fr_store_t *s, size_t bytes);

/* MHz as typed, up to six places, to Hz; up to 6 GHz. False for no number. */
bool ls_fr_parse(const char *entry, uint32_t *hz);
/* Both ends of a range: the smaller first. False when they are the same. */
bool ls_fr_order(uint32_t *a, uint32_t *b);

/* "902-928", "2400-2483.5", "446.0-446.2": as short as says it. */
void ls_fr_text(uint32_t lo, uint32_t hi, char *out, size_t n);
void ls_fr_short(uint32_t lo, uint32_t hi, int max, char *out, size_t n);
/* "446.1000": what a page key has room for. */
void ls_fr_mhz(uint32_t hz, char *out, size_t n);
/* "2.4 MHz", "576 kHz". */
void ls_fr_span(uint32_t hz, char *out, size_t n);

/* Which of the LS_FR_BANDS a frequency is in, for the remembered app. */
int ls_fr_band_of(uint32_t hz);

/* The keys the screen has now, for the host tests: 0 page, 1 tray, 2 OPTIONS. */
typedef struct { int where; char id; const char *label; } ls_falls_control_t;
int ls_falls_controls(ls_falls_control_t *out, int max);

#ifdef __cplusplus
}
#endif
#endif
