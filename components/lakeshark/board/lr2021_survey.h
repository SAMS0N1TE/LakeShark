#pragma once

#include "esp_err.h"
#include "lr_link_detect.h"
#include "lr_reader_detect.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    lr_link_detect_t cad[2][5];  /* FCC915, EU868; SF5 through SF9 */
    lr_link_detect_t energy[2];
} lr_link_survey_t;

/* App windows run under the caller's lease. keep is checked between passes. */
typedef bool (*lr_survey_keep_t)(void);
typedef struct {
    unsigned profile, band, bank, energy_channel;
    int64_t evidence_since_us;
} lr_link_cursor_t;
typedef struct {
    lr_link_result_t result;
    unsigned sf, band_mhz, channel, channel_hits;
    uint32_t hz, lo_hz, hi_hz;
    int64_t seen_us;
} lr_link_window_t;
esp_err_t lr20xx_link_window(lr_link_detect_t *link, lr_link_cursor_t *cursor, int64_t end,
                             lr_survey_keep_t keep, lr_link_window_t *out);
esp_err_t lr20xx_reader_window(int64_t end, lr_survey_keep_t keep, lr_reader_detect_t *out);

/* Caller supplies PSRAM storage. Each survey holds and returns the mesh radio. */
esp_err_t lr20xx_detect_links(unsigned seconds, lr_link_survey_t *out);
esp_err_t lr20xx_detect_readers(unsigned seconds, lr_reader_detect_t *out);
int lr20xx_detect_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif
