/* LEARN on this board: the signals a T-Beam 1W found, as it tells them. Lines
   in and out, the table, the orders it is shown in. No clock, radio, card or
   screen here, so the bench runs all of it. */
#ifndef LN_CORE_H
#define LN_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LN_ROWS 1000
#define LN_NAME 20
#define LN_LINE 512                     /* the format stays under 480 */
#define LN_TOLD 64                      /* ids kept apart from the table */

typedef enum { LN_UNKNOWN, LN_OOK, LN_2FSK, LN_GFSK, LN_4FSK, LN_LORA, LN_FLRC, LN_FM, LN_AM, LN_CW, LN_WIDE, LN_MODS } ln_mod_t;
typedef enum { LN_NEW, LN_LEARNING, LN_KNOWN, LN_STEADY, LN_OWN, LN_IGNORED, LN_STATES } ln_state_t;
typedef enum { LN_T_NONE, LN_T_NFM, LN_T_WFM, LN_T_AM, LN_T_PAGER, LN_T_P25, LN_T_DMR, LN_T_AIS, LN_T_LORA, LN_T_OOK, LN_T_FSK,
               LN_T_ZIGBEE, LN_T_BLE, LN_TUNES } ln_tune_t;

/* TIMED: the 1W timed it, so that ms 0 is a steady one. IGNORE: ignored,
   or taken back, here and the 1W has yet to hear of it. UNHEARD: a peak of
   its sweeps, which no visit has heard yet. */
enum { LN_F_TOLD = 1, LN_F_SAVED = 2, LN_F_DBM = 4, LN_F_IGNORE = 8, LN_F_TIMED = 16, LN_F_UNHEARD = 32 };

typedef struct {
    uint32_t id, hz, bw, bd, dev;
    uint32_t span;                      /* a family of channels: from the lowest to the highest */
    uint32_t seq, n, ms, every;
    uint32_t n0;                        /* the part of n from tables the 1W no longer has */
    uint32_t first, last;               /* UTC seconds, 0: the 1W had no clock */
    int16_t  dbm, max;
    uint8_t  mod, state, tune, conf;    /* conf 0..100 */
    uint8_t  flags;
    char     name[LN_NAME];
    uint8_t  hour[24];                  /* UTC, 0..9: how much of it falls in each hour */
} ln_row_t;

typedef enum { LN_BAD, LN_OTHER, LN_SIG, LN_FIND, LN_FINDS, LN_END, LN_GONE } ln_kind_t;
typedef struct {
    ln_row_t row;                       /* LN_SIG, LN_FIND */
    bool     hours;                     /* the line had them */
    uint32_t n, seq, into;              /* LN_FINDS; LN_END, LN_GONE; LN_GONE */
    bool     more;
    bool     test;                      /* LN_FIND: `learn test find`, there is no such signal */
    uint32_t tab;                       /* LN_END: which table this is, 0 if the 1W does not say */
} ln_msg_t;

/* One line, without its end. LN_BAD for anything that is not whole. */
ln_kind_t ln_parse(const char *line, ln_msg_t *out);
/* The row as such a line, with this board's own marks for the card. */
int  ln_format(const ln_row_t *r, char *out, size_t n);
/* The FIELD KIT frame that carries a find, its 10 bytes of head included. */
bool ln_frame(const uint8_t *b, size_t n, ln_row_t *out);

const char *ln_mod_name(int mod);       /* "2FSK" */
const char *ln_state_name(int state);
/* What to call it: its name, else its type, else what it looks like. */
bool ln_steady(const ln_row_t *r);
const char *ln_title(const ln_row_t *r);
/* What this part of the air is normally used for here, "" where that says
   nothing. It is the band, never what the signal is. */
const char *ln_band_use(uint32_t hz);
void ln_mhz(uint32_t hz, char *out, size_t n);      /* "433.920", "161.9750" */
void ln_khz(uint32_t hz, char *out, size_t n);      /* "12.5 kHz" */
void ln_span(uint32_t ms, char *out, size_t n);     /* "40 ms", "15 s", "6 min" */

typedef enum { LN_BY_NEW, LN_BY_STRONG, LN_BY_RARE, LN_BY_SEEN, LN_SORTS } ln_sort_t;

typedef struct {
    ln_row_t row[LN_ROWS];
    int      n;
    uint32_t seq;                       /* the last change this board has asked for and got */
    uint32_t tab;                       /* the 1W's table that seq counts in, 0 unknown */
    uint32_t change;                    /* one up with every change */
    uint32_t told[LN_TOLD];             /* a ring of ids already announced */
    uint32_t told_n;
} ln_store_t;

ln_row_t *ln_find(ln_store_t *s, uint32_t id);
/* Merge a row. NULL only for a row that may not be kept. */
ln_row_t *ln_put(ln_store_t *s, const ln_msg_t *m);
void ln_gone(ln_store_t *s, uint32_t id, uint32_t into);
/* Read all of the same table again. */
void ln_restart(ln_store_t *s);
/* The 1W made a new table: another `tab`, or a count below ours. */
bool ln_other_table(const ln_store_t *s, uint32_t tab, uint32_t seq, uint32_t from);
/* All of it is asked for again, and what is here stays: rows, counts, what was
   ignored. Every row here counts as announced. */
void ln_new_table(ln_store_t *s, uint32_t tab);
/* Whether this id was announced before, on this start or an earlier one. */
bool ln_was_told(ln_store_t *s, uint32_t id);
void ln_tell(ln_store_t *s, uint32_t id);
/* Worth a banner: not the board's own, not ignored. */
bool ln_tellable(const ln_row_t *r);
/* Row numbers in an order; own and ignored ones only with `all`. */
int  ln_order(const ln_store_t *s, ln_sort_t by, bool all, uint16_t *out, int max);

#ifdef __cplusplus
}
#endif
#endif
