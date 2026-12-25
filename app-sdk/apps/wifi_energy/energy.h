/* What fills 2.4 GHz, from looks of a narrow receiver.

   The receiver goes round 33 frequencies and stays two thousandths of a second
   on each. What a look gives is the strongest reading in it. From many of those
   come: how often each frequency is busy, which Wi-Fi channel is left alone, and
   what kind of sender it is, where the pattern leaves no doubt. No firmware
   calls here, so the bench can test it. */
#ifndef ENERGY_H
#define ENERGY_H
#include <stdbool.h>
#include <stdint.h>

#define EN_BINS 33
#define EN_CHANNELS 13
#define EN_LOOKS 4096                   /* the last looks, 10 to 20 s of them */
#define EN_WINDOW 20                    /* seconds the figures look back */
#define EN_ROWS 180                     /* history: one row for every 5 s, 15 minutes */
#define EN_ROW_S 5
#define EN_LANES 8
#define EN_NONE INT16_MIN

typedef struct { uint32_t t_us; int16_t db10; uint8_t bin, hit; } en_look_t;
typedef struct { uint16_t n, hits; int16_t top; int32_t sum; } en_slot_t;         /* sum of the levels that counted */

enum { EN_WIFI, EN_BLE, EN_HOPPER, EN_OVEN, EN_CONSTANT, EN_UNKNOWN, EN_KINDS };
typedef struct {
    uint8_t kind, ch;                   /* ch: the Wi-Fi channel, for EN_WIFI */
    bool used, now;                     /* now: there in the last seconds */
    float lo_mhz, hi_mhz;               /* where */
    float share;                        /* of the looks there that found something, 0..1 */
    int16_t top;                        /* strongest, tenths of dBm */
    int hz;                             /* EN_OVEN: the beat, 50 or 60 (100, 120) */
    uint32_t first_s, last_s;
    uint8_t lane[EN_ROWS];              /* share in percent + 1 by history row, 0: not there */
} en_source_t;

typedef struct { uint8_t busy; int16_t top; bool seen; } en_cell_t;     /* busy in percent */

typedef struct {
    en_look_t look[EN_LOOKS];
    uint32_t looks;                     /* ever */
    en_slot_t slot[EN_WINDOW][EN_BINS];
    uint32_t slot_s[EN_WINDOW];
    float quiet[EN_BINS];               /* the level with nothing there, dBm */
    float band_quiet;
    bool known;                         /* the quiet levels are measured */
    float over;                         /* dB above quiet that count as energy */
    en_cell_t row[EN_ROWS][EN_BINS];    /* newest at row_n - 1 */
    uint32_t row_n, row_s;
    en_source_t lane[EN_LANES];
    uint8_t nets[EN_CHANNELS + 1];      /* networks heard by channel, and the strongest of them */
    int8_t near[EN_CHANNELS + 1];
    uint32_t now_s, started_s;
    bool started;
    int odd_s;                          /* seconds something unexplained has been there */
    int event;                          /* a kind + 1 that has just appeared */
} energy_t;

extern const float EN_MHZ[EN_BINS];     /* rising, the 13 channel centres among them */
int en_bin(int channel);                /* the bin on a channel's centre, 1..13 */

void en_init(energy_t *e, float over);
void en_look(energy_t *e, int bin, int16_t db10, uint32_t t_us, uint32_t now_s);
void en_networks(energy_t *e, const uint8_t *channels, const int8_t *dbm, int n);
void en_tick(energy_t *e, uint32_t now_s);              /* once a frame; works once a second */

/* Of the looks in the last 20 s; n: how many there were. */
float en_level(const energy_t *e, int bin);              /* their usual strength, tenths of dBm */
float en_share(const energy_t *e, int bin, int *n, int16_t *top);
/* A 20 MHz channel is as busy as its busiest 5 MHz. -1: not enough looks yet. */
float en_busy(const energy_t *e, int channel);
/* The least busy of 1, 6 and 11, or of all up to `last`, when one of those is
   clearly better. 0: not known yet. */
int en_freest(const energy_t *e, int last);
/* A row of the past, 0 the newest; NULL before it began. */
const en_cell_t *en_row(const energy_t *e, int ago);
int en_lane(const en_source_t *s, const energy_t *e, int ago);
#endif
