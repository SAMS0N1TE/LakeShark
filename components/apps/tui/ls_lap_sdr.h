/* Shared USB endpoint setup and session-owned native burst capture. */
#ifndef LS_LAP_SDR_H
#define LS_LAP_SDR_H

#include "ls_lap_burst.h"
#include "iq_app_control.h"

#define LS_LAP_SDR_OWNER "lap"

ls_radio_err_t ls_lap_sdr_acquire(const char *id, uint64_t hz, uint32_t rate,
                                  ls_radio_session_t **session);
ls_radio_err_t ls_lap_sdr_start_stream(ls_iq_control_t *control, ls_radio_session_t *session,
                                       uint64_t hz, uint32_t rate, uint32_t bw, int gain,
                                       ls_radio_iq_config_t *actual);
int ls_lap_sdr_error(ls_radio_err_t error);

typedef struct ls_lap_sdr_burst ls_lap_sdr_burst_t;
int ls_lap_sdr_burst_start(ls_lap_sdr_burst_t **slot, ls_lap_burst_t *burst,
                           const lap_burst_config_t *cfg);
int ls_lap_sdr_burst_poll(const ls_lap_sdr_burst_t *stream);
void ls_lap_sdr_burst_stop(ls_lap_sdr_burst_t **slot, ls_lap_burst_t *burst);
#endif
