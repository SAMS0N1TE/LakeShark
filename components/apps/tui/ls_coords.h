/* One place on the ground, written the ways people write it: decimal degrees,
   degrees and minutes, degrees minutes and seconds, UTM, MGRS and the
   Maidenhead locator; and read back from any of them. WGS 84. No state, no
   allocation, no hardware. */
#ifndef LS_COORDS_H
#define LS_COORDS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LS_COORD_DECIMAL, LS_COORD_DDM, LS_COORD_DMS, LS_COORD_MGRS, LS_COORD_UTM, LS_COORD_GRID,
    LS_COORD_FORMATS
} ls_coord_fmt_t;

typedef struct {
    int zone;                /* 1..60 */
    char band;               /* C..X without I and O */
    bool north;
    double easting, northing;
} ls_utm_t;

/* False past 84 N or 80 S, where neither UTM nor its MGRS exists. */
bool ls_utm_from(double lat, double lon, ls_utm_t *out);
bool ls_utm_to(const ls_utm_t *u, double *lat, double *lon);
/* "18SUJ2338506519". digits 1..5 a side: 5 is a metre, 4 ten. Truncated, as
   the grid is, never rounded into the next square. */
bool ls_mgrs_from(double lat, double lon, int digits, char *out, size_t cap);
/* "FN43ek26rp": pairs 1..5 of characters. */
bool ls_maidenhead_from(double lat, double lon, int pairs, char *out, size_t cap);

const char *ls_coord_name(ls_coord_fmt_t f);
/* The place on one line, as it would be said or pasted. */
bool ls_coord_text(ls_coord_fmt_t f, double lat, double lon, char *out, size_t cap);
/* The same in two short lines, for large figures. */
bool ls_coord_pair(ls_coord_fmt_t f, double lat, double lon, char *a, size_t an, char *b, size_t bn);
/* Any of the above, typed by a person: "40.7580 -73.9855", "40 45.48N 73
   59.13W", "18T WL 85632 12388", "18T 585632 4512388", "FN30as". A square
   answers its middle. */
bool ls_coord_parse(const char *text, double *lat, double *lon);

#ifdef __cplusplus
}
#endif
#endif
