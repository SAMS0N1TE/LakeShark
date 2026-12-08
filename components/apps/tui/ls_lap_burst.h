#ifndef LS_LAP_BURST_H
#define LS_LAP_BURST_H
#include "ls_lap_radio.h"

typedef struct ls_lap_burst ls_lap_burst_t;

/* Capture context. The worker owns the session until the backend joins. */
bool ls_lap_burst_push(ls_lap_burst_t *b, const int8_t *iq, size_t pairs, uint64_t us);
void ls_lap_burst_gap(ls_lap_burst_t *b);
/* Selected endpoint kind is stable for the lifetime of a burst handle. */
uint8_t ls_lap_burst_kind(const ls_lap_burst_t *b);
void ls_lap_burst_sdr_ready(ls_lap_burst_t *b, uint64_t hz, uint32_t bw, int gain);
bool ls_lap_burst_sdr_idle_floor(const ls_lap_burst_t *b, uint32_t *power_q8);
void ls_lap_burst_sx_status(lap_burst_status_t *out);
void ls_lap_burst_sx_ready(ls_lap_burst_t *b, uint32_t bandwidth_hz);
bool ls_lap_burst_edges(ls_lap_burst_t *b, const int32_t *runs, size_t count,
                        uint32_t deviation_hz, uint64_t first_us, bool truncated);

/* Worker backend. A gain of zero selects initial chip AGC. */
int ls_lap_burst_hw_start(ls_lap_burst_t *b, int radio, const lap_burst_config_t *cfg, int gain_step);
int ls_lap_burst_hw_poll(int radio, int *gain_step);
void ls_lap_burst_hw_stop(ls_lap_burst_t *b, int radio);
bool ls_lap_burst_radio_busy(int radio);
/* Console diagnostics for the fitted socket radio and its burst worker. */
void ls_lap_burst_hw_gates(char *out, size_t cap);
/* `app burst`, second line: the spectral trigger of the first live capture
   (last block / baseline, largest moves since the last read, starts by rule).
   Reading clears the maxima. */
void ls_lap_burst_trig_stats(char *out, size_t cap);
/* LR2021 A capture rate: 250000 (s0-250, B's 192 kHz tap, the default) or
   576000 (s0-576, 513 kHz, power held steady, spectral trigger). Bench switch
   `app burst route 250|576`; it applies to the next LISTEN start. */
extern uint32_t ls_lap_burst_a_rate;
/* `app burst route s1`: source 1 at 250 kS/s (code 27), the converter input.
   Source 0 comes out of the FSK chain level-normalised, so OOK chips refill
   and the envelope is lost; source 1 keeps it (lrb urh listens there for OOK). */
extern bool ls_lap_burst_a_s1;
bool ls_lap_radio_b(const lap_radio_info_t *info);
bool ls_lap_burst_range(int radio, uint64_t hz);

#if !defined(ESP_PLATFORM) || defined(LS_LAP_HOST_TEST)
bool ls_lap_burst_sim_step(const char *command);
void ls_lap_burst_sim_bits(int radio, int tx, const lap_bits_config_t *cfg,
                           const uint8_t *bits, uint64_t us);
void ls_lap_burst_sim_iq(int radio, int tx, uint64_t hz, uint32_t rate,
                         const int8_t *iq, size_t pairs, uint64_t us);
#endif
#endif
