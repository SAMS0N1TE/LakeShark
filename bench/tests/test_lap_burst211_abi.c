#define LAP_TARGET_API_211
#include "../../app-sdk/include/lakeshark_app.h"

_Static_assert(LAP_API_MAJOR == 2 && LAP_API_MINOR == 11, "API target");
#ifndef LAP_API_211
#error API 2.11 is missing
#endif
#ifdef LAP_API_212
#error API 2.12 leaked into 2.11
#endif

/* These declarations would conflict if the 2.12 header exposed either call. */
extern int lap_tx_bits;
extern int lap_burst_start;

_Static_assert(sizeof(lap_rx_route_t) == 32, "API 2.11 route ABI");
