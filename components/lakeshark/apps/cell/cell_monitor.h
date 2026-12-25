#ifndef LS_CELL_MONITOR_H
#define LS_CELL_MONITOR_H
#include "cell_core.h"
#ifdef __cplusplus
extern "C" {
#endif
/* One cell heard on one carrier. rsrp10 is an RSRP-like level in tenths of
 * dBFS (CELL_NO_POWER when not measured), sinr10 how far its reference signals
 * stand over the rest; n_rb is 0 until a MIB decodes. */
#define CELL_MAX_CELLS 32
#define CELL_NO_POWER (-32768)
enum { CELL_MIB_NONE, CELL_MIB_FAILED, CELL_MIB_OK };
typedef struct {
    uint32_t hz;
    uint32_t earfcn; uint16_t pci;
    int16_t cfo, rsrp10, sinr10, sfn;
    uint8_t n_rb, ports, mib;
} cell_lte_t;
enum { CELL_PH_IDLE, CELL_PH_OCCUPANCY, CELL_PH_SYNC, CELL_PH_MIB };
typedef struct {
    bool busy, learning, baseline, located, quiet, sd, external;
    bool manual_site, compared, baseline_saved;
    bool receiver_missing, needs_relearn;
    bool lte, walk;                      /* walk: every band in turn */
    bool failed, stopped;                /* the last job: no receiver for it; told to stop */
    bool no_decoder;                     /* failed for want of the CELL app's file: asking again does not help */
    bool searched;                       /* the last search ran to its end */
    /* A bit for each cell_bands row: searched whole since the last walk began,
     * and those the receiver refused. A row in neither was not reached. */
    uint32_t band_done, band_missed, search_at;     /* search_at: uptime seconds, 0 never */
    /* On the LR2021: levels are dBm (rsrp10 too), the clock error is the
     * chip's, and lr_waiting says MESH or another app has the chip. */
    bool lr, lr_waiting;
    unsigned lte_count, lte_sure;        /* cells of this search; those whose broadcast was read */
    unsigned lte_attempted, lte_usable, lte_discarded;
    /* Latest cell found, for the LoRa report. The list is cell_monitor_cells. */
    struct {uint32_t hz;int pci;} last;
    /* LTE scan plan and progress: phase, plateaus the occupancy pass found,
     * raster points chosen to look at, cells whose MIB was tried and read. */
    unsigned phase, plateaus, candidates, mib_tried, mib_done;
    bool gated;                          /* setting in force */
    bool ppm_known, ppm_applied;
    float ppm, ppm_spread;               /* the receiver's clock error from cells heard */
    unsigned ppm_cells;
    int ppm_value;                       /* what the tuner is already corrected by */
    uint32_t scan_ms;                    /* since the search began */
    unsigned band, tune, tunes, passes, changed, rows;
    uint32_t frequency, elapsed_ms;
    struct { uint32_t hz; int power, delta; bool flagged; } row[8];
    unsigned spectrum_count;
    int8_t spectrum[96], reference[96]; /* peak held columns from a complete pass */
    /* Per column of the LTE search: bit 0 occupied, 1 raster point searched,
     * 2 cell found. A survey pass sets bit 0 on its carriers. */
    uint8_t mark[96];
    /* The noise floor of the pass the spectrum is from (cell_floor),
     * CELL_MISSING with no spectrum. */
    int floor;
    /* The pass's most clipped tune: I/Q bytes on a rail out of those it
     * folded in, and its centre. overload when that refused the pass. */
    bool overload;
    uint32_t overload_hz, rails, rail_samples;
    int gain;                            /* RTL gain in force, tenths of dB */
    char message[80];
} cell_status_t;
/* CELL_LTE searches one band, CELL_LTE_ALL every band the RTL-SDR reaches,
 * beginning with it. CELL_LTE_DRIVE is WARDRIVE's: one band of many, so the
 * card is written once a minute and not after each, and on the RTL-SDR only,
 * since the drive uses the LR2021 for other things. */
enum { CELL_WATCH=1, CELL_LEARN, CELL_LOAD, CELL_LTE, CELL_PPM_ZERO, CELL_LTE_ALL, CELL_LTE_DRIVE, CELL_LTE_CHANNEL };
void cell_monitor_init(void);
/* What a search would run on now: the radio picked for CELL when it is there,
 * else the other one. The power survey is the RTL-SDR's. */
enum { CELL_RX_NONE, CELL_RX_RTL, CELL_RX_LR };
int cell_monitor_receiver(void);
/* The band rows a search on it takes: the LR2021 also tunes the ones above
 * the RTL-SDR (CELL_LTE_ALL keeps to the common ones). */
unsigned cell_monitor_bands(void);
bool cell_monitor_request(int command, unsigned band, bool manual_site);
/* One channel looked at again and again until stopped, for a level that follows
 * the antenna. hz is on the raster of a band the receiver reaches. */
bool cell_monitor_request_channel(uint32_t hz);
void cell_monitor_stop(void);
void cell_monitor_wait_stopped(void);
void cell_monitor_get(cell_status_t *out);
/* The cells found by the last LTE search, in the order found. */
unsigned cell_monitor_cells(cell_lte_t *out, unsigned max);
/* LTE search setting, kept until the next boot. Gated looks at the occupied
 * carriers and the usual channels; full tries every 100 kHz raster point. */
void cell_monitor_set_full_scan(bool full);
/* RTL gain for the survey and the LTE search, one of cell_gains; kept until
 * the next boot. A baseline is only compared at the gain it was learned at.
 * False for a gain not in the list. */
bool cell_monitor_set_gain(int tenths);
/* Forget the dongle's measured clock error and take the tuner correction back
 * to zero, as a short job on the worker. False while a job runs. */
bool cell_monitor_clear_ppm(void);
#ifdef __cplusplus
}
#endif
#endif
