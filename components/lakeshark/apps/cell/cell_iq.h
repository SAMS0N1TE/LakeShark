/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_IQ_H
#define LS_CELL_IQ_H
#include <stdbool.h>
#include <stdint.h>
#include "ls_imu.h"
#include "lte_sync.h"
#include "lte_mib.h"
#include "lte_sib1.h"
#include "cell_session.h"
#include "radio_endpoint.h"

typedef enum { CELL_IQ_IDLE, CELL_IQ_RECEIVING, CELL_IQ_FILTERING,
               CELL_IQ_SYNCHRONIZING, CELL_IQ_DECODING_MIB, CELL_IQ_DECODING_SIB1, CELL_IQ_SAVING, CELL_IQ_WAITING,
               CELL_IQ_SURVEYING } cell_iq_phase_t;
typedef enum { CELL_IQ_STORAGE_OK, CELL_IQ_STORAGE_MISSING, CELL_IQ_STORAGE_WRITE,
               CELL_IQ_STORAGE_QUOTA } cell_iq_storage_t;
/* What AUTO walks: every channel of every band, of one band, the presets, or
 * one channel. The last two keep their raw samples on SD, within a budget. */
typedef enum { CELL_PLAN_ALL, CELL_PLAN_BAND, CELL_PLAN_PRESETS, CELL_PLAN_CHANNEL, CELL_PLANS } cell_plan_t;
typedef struct {
    bool busy,complete,imu_valid,gps_valid;
    bool automatic, stopping, raw_saved, metadata_saved, multi;
    uint32_t sequence, attempts, decoded, wait_ms;
    uint64_t raw_bytes, started_us;
    int64_t unix_time;
    float speed_kts, hdop;
    unsigned satellites;
    bool end_imu_valid, end_gps_valid;
    ls_imu_sample_t end_imu;
    double end_latitude, end_longitude;
    bool lte_checked,lte_found;
    bool mib_checked,mib_found;
    bool sib1_checked,sib1_found;
    cell_iq_phase_t phase;
    uint32_t hz,rate,bytes,elapsed_us,active_hz,requested_ms;
    uint32_t analysis_ms;
    uint32_t acquire_ms,resample_ms,sync_ms,raw_save_ms;
    bool config_valid,raw_stats_valid;
    ls_radio_iq_config_t config;
    float dc_i_codes,dc_q_codes,ac_power_codes2,rail_fraction;
    /* The walk: stop `at` of `stops`, how often it has been round, extra looks
     * taken here, and the receiver gain in force (LNA + VGA). */
    cell_plan_t plan; unsigned band;
    unsigned stops, at, round, extra;
    int gain_db;
    /* This look: cells found, how many gave their number, how many could but
     * have not yet, how many the book did not have. */
    unsigned cells, named, unread, added;
    lte_sync_result_t lte;              /* the cell the fields below are of */
    lte_mib_result_t mib;
    uint32_t mib_ms;
    lte_sib1_result_t sib1;
    uint32_t sib1_ms;
    uint64_t dropped;
    ls_radio_iq_health_t radio_health;
    ls_radio_err_t radio_health_result, stop_result, acquire_result;
    bool timing_rejected, device_loss;
    cell_iq_storage_t storage_result;
    ls_imu_sample_t imu;
    float heading;
    double latitude,longitude;
    uint8_t envelope[64];
    char raw_file[80];
    char message[96];
} cell_iq_status_t;
#ifdef __cplusplus
extern "C" {
#endif
int cell_iq_command(int argc, char **argv);
bool cell_iq_hackrf_begin(uint32_t hz,uint32_t rate,uint32_t ms);
/* band is a cell_bands row, used by CELL_PLAN_BAND; hz by CELL_PLAN_CHANNEL. */
bool cell_iq_auto_begin(cell_plan_t plan, unsigned band, uint32_t hz);
void cell_iq_stop(void);
void cell_iq_get_status(cell_iq_status_t *out);
#ifdef __cplusplus
}
#endif
#endif
