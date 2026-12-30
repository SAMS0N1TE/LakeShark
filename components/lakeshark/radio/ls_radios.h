#ifndef LS_RADIOS_H
#define LS_RADIOS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "ls_lora.h"
#include "ls_radio_holders.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ls_radio ls_radio_t;

typedef struct {
    esp_err_t (*configure)(const ls_lora_cfg_t *cfg);
    const ls_lora_cfg_t *(*cfg)(void);
    esp_err_t (*receive)(void);
    bool (*is_receiving)(void);
    bool (*is_transmitting)(void);
    esp_err_t (*send)(const uint8_t *data, size_t len);
    bool (*send_done)(void);
    int (*poll)(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db);
    esp_err_t (*rssi_inst)(float *dbm);
    uint32_t (*airtime_ms)(int len);
    esp_err_t (*park)(void);
    bool (*present)(void);
    const char *(*chip_name)(void);
    bool (*fsk_active)(void);
    bool (*modes_active)(void);
    bool (*ook_active)(void);
    bool (*scanning)(void);
    int (*rx_peek)(void);
    bool (*rx_no_crc)(void);    /* ls_lora_rx_no_crc for this radio */
    esp_err_t (*rx_hop)(const ls_lora_cfg_t *cfg);
} ls_radio_lora_t;

typedef enum {
    LS_RADIO_JOB_NONE = 0,
    LS_RADIO_JOB_MESHCORE,
    LS_RADIO_JOB_MESHTASTIC,
    LS_RADIO_JOBS
} ls_radio_job_t;

#define LS_RADIO_VIA_REMOTE 0x40u
#define LS_RADIO_BG_QUIET_US (5 * 1000 * 1000)
#define LS_RADIO_BG_DROP_US  (30 * 1000 * 1000)
#define LS_RADIO_REMOTE_NODE_ID "tbeam_node"

typedef struct {
    char name[12];
    char chip[16];
    char bus[8];
    char owner[32];
    char mode[12];
    uint8_t via;
    ls_radio_job_t job;
    bool remote, present, held, blocked, receiving, transmitting, occupied;
} ls_radio_info_t;

int         ls_radio_count(void);
ls_radio_t *ls_radio_at(int i);
ls_radio_t *ls_radio_main(void);
int         ls_radio_index(const ls_radio_t *r);
const char *ls_radio_name(const ls_radio_t *r);
bool        ls_radio_remote(const ls_radio_t *r);
uint8_t     ls_radio_via(const ls_radio_t *r);
const ls_radio_lora_t *ls_radio_lora(const ls_radio_t *r);
void        ls_radio_info(ls_radio_t *r, ls_radio_info_t *out);
const char *ls_radio_job_name(ls_radio_job_t job);

ls_radio_job_t ls_radio_job(const ls_radio_t *r);
esp_err_t      ls_radio_assign(ls_radio_t *r, ls_radio_job_t job);
ls_radio_t    *ls_radio_for_job(ls_radio_job_t job);
void           ls_radio_job_bind(ls_radio_job_t job, bool (*running)(void), void (*wake)(void));

bool ls_radio_hold(ls_radio_t *r, bool on);
/* Ends the hold another task took: a worker that closes a receiver for the
   screen that opened it. hold(false) there would end only the worker's own. */
void ls_radio_hold_end(ls_radio_t *r, void *task);
bool ls_radio_held(ls_radio_t *r);
bool ls_radio_hold_bg(ls_radio_t *r, bool on);
bool ls_radio_wanted(ls_radio_t *r);
bool ls_radio_bg(ls_radio_t *r);
bool ls_radio_hold_svc(ls_radio_t *r, bool on);
bool ls_radio_held_svc(ls_radio_t *r);
bool ls_radio_svc_yield(ls_radio_t *r);
bool ls_radio_held_fg(ls_radio_t *r);
void ls_radio_front(ls_radio_t *r, bool on);
bool ls_radio_front_wanted(ls_radio_t *r);
void ls_radio_bg_allow(ls_radio_t *r, bool on);
bool ls_radio_bg_allowed(ls_radio_t *r);
void ls_radio_block(ls_radio_t *r, bool on);
bool ls_radio_blocked(ls_radio_t *r);

bool ls_radio_occupied(ls_radio_t *r);
bool ls_radio_claimed(ls_radio_t *r);
void ls_radio_paused(ls_radio_t *r, bool paused);
bool ls_radio_occupant_paused(ls_radio_t *r);
void ls_radio_want_for(ls_radio_t *r, int64_t us);
int64_t ls_radio_want_until(ls_radio_t *r);
void ls_radio_reap(ls_radio_t *r);
bool ls_radio_svc_holds(ls_radio_t *r);
void ls_radio_holders_copy(ls_radio_t *r, ls_radio_holders_t *fg, ls_radio_holders_t *bg);

bool ls_radio_remote_up(int n, char *name, size_t len);
void ls_radios_reset(void);

#ifdef __cplusplus
}
#endif

#endif
