/* When the sun rises and sets at a place, and the light either side of it,
   from ls_sun's position. Good to about a minute away from the poles, as the
   refraction of the day's air is not known. Pure. */
#ifndef LS_SUNTIMES_H
#define LS_SUNTIMES_H

#include <stdbool.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    time_t noon;                  /* the sun at its highest */
    float  noon_deg;
    bool   rises;                 /* false: up or down all day, noon_deg says which */
    time_t rise, set;             /* the upper edge on the horizon */
    bool   twilight;
    time_t dawn, dusk;            /* civil: 6 degrees under */
} ls_suntimes_t;

/* The day whose solar noon is nearest to `utc`. */
bool ls_suntimes(time_t utc, double lat, double lon, ls_suntimes_t *out);
/* How much of the moon is lit, 0..1; `age` its days since new. */
float ls_moon_lit(time_t utc, float *age);

#ifdef __cplusplus
}
#endif
#endif
