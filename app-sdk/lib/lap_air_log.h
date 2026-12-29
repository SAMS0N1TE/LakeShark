/* The air log: every 1090 and 978 MHz frame that passed its check, as text, one
   frame a line, and the same file played back through the decoder.

     # air log 1
     T 0 1766600000              clock: ms since the log began, Unix seconds (0: not set)
     1090 1520 -71.5 8D4840D6202CC371C32CE0576098
     1090 1533 -18.2fs 5D4840D6F8740F r
     978 2107 - 08A1B2C3...       the 18 or 34 bytes under the Reed-Solomon code

   Level: dBm as the LR2021 measures it, "fs" for dB under full scale of an SDR, "-"
   for none. "r": one or two bits were repaired. A line counts only with its end, so
   a file cut off by a dead battery reads up to its last whole line. */
#ifndef LAP_AIR_LOG_H
#define LAP_AIR_LOG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_AIR_BAND_1090, LAP_AIR_BAND_978 };
enum { LAP_AIR_F_DBFS = 1, LAP_AIR_F_REPAIRED = 2 };
#define LAP_AIR_LEVEL_NONE INT16_MIN
#define LAP_AIR_DATA_MAX   34
#define LAP_AIR_LINE_MAX   104

typedef struct {
    uint32_t ms;                 /* since the log began */
    int16_t  level10;            /* tenths of a dB, or LAP_AIR_LEVEL_NONE */
    uint8_t  band, n, flags;
    uint8_t  data[LAP_AIR_DATA_MAX]; /* 7 or 14 bytes at 1090, 18 or 34 at 978 */
} lap_air_frame_t;

/* The line with its '\n'; 0 when it does not fit or the frame is none. */
int lap_air_log_line(const lap_air_frame_t *f, char *out, size_t cap);

typedef enum { LAP_AIR_LINE_OTHER, LAP_AIR_LINE_FRAME, LAP_AIR_LINE_CLOCK, LAP_AIR_LINE_BAD } lap_air_line_t;
/* One line without its end. A clock line fills f->ms and *unix_s. */
lap_air_line_t lap_air_log_read(const char *line, lap_air_frame_t *f, int64_t *unix_s);

#ifdef __cplusplus
}
#endif
#endif
