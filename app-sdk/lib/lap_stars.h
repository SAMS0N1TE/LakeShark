/* What stands in the sky over a place: the sun, the moon with its phase and the
   bright stars by name, for any time. No network, no tables on the card.

       lap_gps_t g;
       lap_star_t s[LAP_STARS_MAX];
       if (lap_gps(&g) && g.fix) {
           lap_stars_pos_t sun = lap_stars_sun(g.utc, g.lat, g.lon);
           int n = lap_stars_up(g.utc, g.lat, g.lon, s, LAP_STARS_MAX);
       }

   Azimuth is degrees from true north through east, elevation degrees over the
   horizon. Good to about half a degree, the sun's own width: right for a
   picture, for finding north and for when the sun goes down (a minute or two,
   more far north), not for a telescope. */
#ifndef LAP_STARS_H
#define LAP_STARS_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { float az, el; } lap_stars_pos_t;
typedef struct {
    float az, el;
    float lit;              /* the lit part, 0 new to 1 full */
    bool waxing;            /* growing: lit on the side of the evening sun */
} lap_stars_moon_t;
typedef struct {
    const char *name;
    float az, el, mag;      /* brightness: the smaller the brighter, Sirius -1.5 */
    uint8_t warm;           /* 1 a red or orange star, 2 a blue one, 0 white */
    uint8_t index;          /* the same star the next time, for lap_stars_line */
} lap_star_t;

lap_stars_pos_t lap_stars_sun(int64_t utc, double lat, double lon);
lap_stars_moon_t lap_stars_moon(int64_t utc, double lat, double lon);

/* The stars over the horizon now, brightest first. */
#define LAP_STARS_MAX 80
int lap_stars_up(int64_t utc, double lat, double lon, lap_star_t *out, int max);
/* The lines people see between them (the Dipper, Orion, ...): star indexes of
   line i, false past the last one. */
bool lap_stars_line(int i, uint8_t *a, uint8_t *b);

/* When the sun next goes through `el` degrees upward or downward, within a day;
   0 when it does not (midsummer far north). Here el is without the air's
   lift, as almanacs count: sunrise and sunset are -0.83, the end of civil
   twilight -6. */
int64_t lap_stars_sun_at(int64_t utc, double lat, double lon, float el, bool rising);

#ifdef __cplusplus
}
#endif
#endif
