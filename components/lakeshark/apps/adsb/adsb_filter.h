/* Which aircraft the ADS-B pages show. Nothing is thrown away: the table goes
   on tracking all of them, and the pages say how many are hidden. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "adsb_state.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { ADSB_KIND_ALL, ADSB_KIND_ROTOR, ADSB_KIND_LIGHT, ADSB_KIND_AIRLINER, ADSB_KIND_N };

typedef struct {
    int32_t below_ft, above_ft;     /* 0: any height */
    float   within_nm;              /* from adsb_state_here(); 0: any distance */
    uint8_t kind;                   /* ADSB_KIND_ */
    uint8_t source;                 /* 0 any, else bits of adsb_aircraft_t.sources */
    bool    airborne, placed;       /* not on the ground; has sent a position */
} adsb_filter_t;

extern adsb_filter_t adsb_filter;

bool adsb_filter_on(void);
void adsb_filter_clear(void);
/* An emergency and the selected aircraft always pass. What an aircraft has not
   said (its height, its kind) does not pass a filter that asks for it. */
bool adsb_filter_shows(int slot, int64_t now_us);
int  adsb_filter_hidden(int64_t now_us);

#ifdef __cplusplus
}
#endif
