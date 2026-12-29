/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_BOOK_H
#define LS_CELL_BOOK_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "lte_sib1.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Every cell heard, kept between searches and across restarts: who it says it
 * is, how strong, when, where, and what about it changed. Plain data with no
 * RTOS in it; cell_store.c holds the one the board uses. */
#define CELL_BOOK_MAX 256
#define CELL_BOOK_CHANNELS 96
#define CELL_LEVEL_NONE (-32768)
#define CELL_BOOK_SAMPLES 4096
enum { CELL_BY_RTL=1, CELL_BY_HACKRF=2, CELL_BY_LR=4, CELL_BY_C6=8, CELL_BY_NR=16 };
/* What is worth a look. Each says what was measured and nothing about why:
 * a network being worked on does most of these. */
enum { CELL_WHY_OPERATOR=1, CELL_WHY_AREA=2, CELL_WHY_NUMBER=4, CELL_WHY_UNKNOWN=8,
       CELL_WHY_TWICE=16, CELL_WHY_NEWCOMER=32, CELL_WHY_NEIGHBOURS=64 };
#define CELL_WHYS 7
typedef struct {
    uint32_t hz, eci;
    uint16_t pci, tac;
    uint16_t id;                        /* this entry's own, for its levels; not saved */
    uint8_t n_rb, ports;                /* 0 until a MIB was read */
    uint8_t plmns, sources;
    uint8_t band;                       /* the band number SIB1 gave, 0 not read */
    bool named, tdd, barred, fix;       /* named: SIB1 gave operator, area, number */
    lte_plmn_t plmn[LTE_SIB1_PLMNS];
    /* Received level per reference signal, tenths of a dBm as far as the gain
     * in force says; the receivers here are not calibrated. */
    int16_t level10, best10;
    uint16_t looks;                     /* captures it was heard in */
    uint32_t first, last;               /* unix seconds, 0 with no clock */
    uint32_t heard;                     /* uptime seconds, 0 when from a saved file */
    int32_t lat6, lon6;                 /* where it was strongest, 1e-6 degrees */
    uint8_t why;
    lte_plmn_t was_net; uint16_t was_tac; uint32_t was_eci;
    uint32_t twin_hz; uint16_t twin_pci;
    int16_t over_db;
    uint32_t why_at;                    /* unix seconds of the newest of them */
    uint32_t nr_mib;
    uint16_t nr_sfn;
    uint8_t nr_beam,nr_scs;
} cell_entry_t;
/* One cell in one capture. */
typedef struct {
    uint16_t pci; bool tdd;
    int16_t level10;
    uint8_t n_rb, ports; bool mib_sure; /* false: one message only, not backed */
    const lte_sib1_t *sib1;             /* NULL when not read */
    uint32_t nr_mib;
    uint16_t nr_sfn;
    uint8_t nr_beam,nr_scs;
    bool nr_barred;
} cell_heard_t;
/* The capture they were heard in. */
typedef struct {
    uint32_t hz, unix_s, uptime_s;
    uint8_t source;
    bool fix; int32_t lat6, lon6;
    bool identity_only;                /* a targeted SIB1 read, with no evidence about neighbours */
} cell_place_t;
/* What a channel usually holds here, for the newcomer and neighbour checks. */
typedef struct {
    uint32_t hz, uptime_s;
    bool fix; int32_t lat6, lon6;
    uint16_t looks;
    uint16_t usual[4]; uint8_t missed[4], usuals;
} cell_channel_t;
/* One level of one entry, in the order they came. */
typedef struct { uint32_t uptime_s; uint16_t id; int16_t level10; } cell_sample_t;
typedef struct {
    cell_entry_t *cell; unsigned n, max;
    cell_sample_t *sample; unsigned samples, sample_at, sample_max;     /* a ring, NULL without */
    uint16_t next_id;
    cell_channel_t channel[CELL_BOOK_CHANNELS]; unsigned channels;
    uint32_t revision;                  /* steps on every change */
    uint32_t noted;                     /* cells added since the start */
} cell_book_t;
void cell_book_init(cell_book_t *b, cell_entry_t *room, unsigned max);
/* Room for the levels of every capture, so a cell can show how it was heard
 * over time. Without it nothing else changes. */
void cell_book_samples(cell_book_t *b, cell_sample_t *room, unsigned max);
/* An entry's newest levels, oldest first. */
unsigned cell_book_levels(const cell_book_t *b, uint16_t id, cell_sample_t *out, unsigned max);
/* Takes one capture's cells. where[i], when given, gets the entry of each, or
 * -1. Returns how many entries are new. */
unsigned cell_book_look(cell_book_t *b, const cell_place_t *at, const cell_heard_t *heard, unsigned n, int *where);
/* A cell counts as heard once something backs the first sight of it: a MIB, a
 * SIB1 or a second capture. */
bool cell_entry_sure(const cell_entry_t *e);
/* The country code most of the named cells carry, those heard since the start
 * or any; codes that are no country's do not count. 0 when none is named. */
unsigned cell_book_country(const cell_book_t *b, bool heard);
/* "AT&T" for a known operator, "" otherwise. */
const char *cell_operator(const lte_plmn_t *p);
/* The operator is a test code, or its country is in the list and it is not. */
bool cell_operator_unknown(const lte_plmn_t *p);
/* "AT&T", "310-410" or "PCI 44": the shortest name there is. */
void cell_entry_name(const cell_entry_t *e, char *out, size_t n);
/* "310-410" */
void cell_plmn_text(const lte_plmn_t *p, char *out, size_t n);
/* One line for one CELL_WHY_ bit. */
void cell_why_text(const cell_entry_t *e, unsigned bit, char *out, size_t n);
/* The saved form, one line a cell without its newline. */
#define CELL_LINE_MAX 320
size_t cell_entry_line(const cell_entry_t *e, char *out, size_t n);
bool cell_entry_parse(const char *line, cell_entry_t *e);
/* Adds a saved cell unless it is there already. */
bool cell_book_restore(cell_book_t *b, const cell_entry_t *e);
typedef struct { unsigned total, named, why, now; } cell_counts_t;
/* The entries heard at or after uptime_s, from entry *from on; *from is where
 * to go on, 0 when that was all. again[i]: how many earlier entries share its
 * channel and PCI, which other masts far off can. */
unsigned cell_book_since(const cell_book_t *b, uint32_t uptime_s, unsigned *from, cell_entry_t *out, uint8_t *again, unsigned max);
/* From where it was strongest to a place, -1 with no position. */
float cell_entry_metres(const cell_entry_t *e, double lat, double lon);
/* Sure entries, how many of them named and flagged, and heard since uptime
 * `since`. */
cell_counts_t cell_book_counts(const cell_book_t *b, uint32_t since);
/* Entry numbers in the order a list shows them: flagged first when asked,
 * then by newest or strongest. Only sure ones. */
enum { CELL_ORDER_NEWEST, CELL_ORDER_LEVEL, CELL_ORDER_CHANNEL };
enum { CELL_SHOW_ALL, CELL_SHOW_NAMED, CELL_SHOW_WHY };
unsigned cell_book_list(const cell_book_t *b, int order, int show, uint16_t *out, unsigned max);
#ifdef __cplusplus
}
#endif
#endif
