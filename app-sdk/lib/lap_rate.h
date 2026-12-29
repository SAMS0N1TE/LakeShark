/* The sample rate to ask a radio for. Radios have gaps: the RTL-SDR takes 225,001
   to 300,000 and 900,001 to 3,200,000 samples a second and nothing in between, the
   LR2021 hands over 125,000 and only that, the HackRF 100,000 to 20,000,000. A rate
   out of a gap is not refused by lap_rx_open but by the radio, a moment later, as
   LAP_RX_ENODEV.

       const uint32_t rate = lap_rate(radio, 312500, 250000);     // RTL-SDR: 1000000, HackRF: 500000, LR2021: 125000
       const lap_rx_config_t cfg = { hz, rate, LAP_GAIN_AUTO, 0 };

   The slowest rate that is `least` or more and a whole number of `step`, so that
   averaging rate / step samples gives you exactly `step` a second; step 0 when that
   does not matter. When the radio has no such rate you get the slowest it has from
   `least` on, and when it is too slow for that, its fastest. So look at what came
   back before you count on it. 0: no such radio, or none of its rates is known.
   lap_listen asks for its rate through this. Needs LAP_CAP_RADIO_RX and API 2.4. */
#ifndef LAP_RATE_H
#define LAP_RATE_H
#include "lakeshark_app.h"

#ifdef __cplusplus
extern "C" {
#endif

uint32_t lap_rate(int radio, uint32_t least, uint32_t step);
/* The same from ranges you have, lowest first. */
uint32_t lap_rate_in(const lap_radio_range_t *r, int n, uint32_t least, uint32_t step);

#ifdef __cplusplus
}
#endif
#endif
