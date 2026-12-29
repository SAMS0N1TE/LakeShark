/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Experimental receive only. See docs/AIR_RX.md for supported packet subsets. */
#ifndef LAP_AIR_RX_H
#define LAP_AIR_RX_H
#include "lakeshark_app.h"

typedef enum {
    LAP_FANET_868, LAP_FANET_920, LAP_ADSL_8682, LAP_ADSL_8684, LAP_PFLAA
} lap_air_input_t;
typedef struct {
    lap_air_input_t input;
    uint32_t address;
    uint8_t address_type, aircraft_type;
    bool relayed, relative;
    double lat, lon;  /* absolute reports only */
    int north_m, east_m, vertical_m; /* PFLAA, relative to the reporting device */
} lap_air_report_t;
typedef struct {
    int handle;
    lap_air_input_t input;
    char line[128];
    unsigned used;
    bool open;
} lap_air_rx_t;
bool lap_air_parse(lap_air_input_t input, const uint8_t *p, size_t n, lap_air_report_t *out);
int lap_air_listen(lap_air_rx_t *rx, lap_air_input_t input, int radio, const char *uart, uint32_t baud);
int lap_air_next(lap_air_rx_t *rx, lap_air_report_t *out);
void lap_air_close(lap_air_rx_t *rx);
#endif
