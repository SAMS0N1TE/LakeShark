/* Why a radio does not run, in words a person can act on. Never a number.

       h = lap_rx_open(i, &cfg);
       if (h < 0) lap_rx_why(line, sizeof(line), h, i);
       ...
       lap_rx_status(h, &st);
       if (st.state < 0) lap_rx_why(line, sizeof(line), st.state, st.radio);
       "SENTRY is using the RTL-SDR. Stop it there first."

   err is any LAP_RX_E*, radio its index in lap_radio_list, -1 when none would
   do. The first sentence says what is, the second the way out; the second is
   shorter or left out where the text has no room for it or the page is too
   narrow, so that one line of the page always holds it.
   Older firmware does not know which app has the receiver: "Another app is
   using the RTL-SDR." Needs LAP_CAP_RADIO_RX, as lap_radio_list does. */
#ifndef LAP_RXWHY_H
#define LAP_RXWHY_H
#include "lakeshark_app.h"

#ifdef __cplusplus
extern "C" {
#endif

const char *lap_rx_why(char *out, size_t n, int err, int radio);         /* returns out */
/* The part of the air that never reached the app, "LOST 4%", or "" while nothing
   is missing: samples come faster than the app reads them. st from lap_rx_status.
   Say it in red; what is heard then has holes. */
const char *lap_rx_lost(char *out, size_t n, const lap_rx_status_t *st);
/* The same for lap_packet_open, lap_edges_open and lap_scan_start: packets do
   not wait for the I/Q session that all apps share. */
const char *lap_packet_why(char *out, size_t n, int err, int radio);
/* Who has this radio, or keeps this app from using it: "SENTRY", "FM". False
   when nobody does, or when the firmware does not say. */
bool lap_rx_holder(int radio, char *name, size_t n);

#ifdef __cplusplus
}
#endif
#endif
