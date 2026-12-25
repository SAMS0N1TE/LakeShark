#ifndef RS41_STORE_H
#define RS41_STORE_H
#include "rs41_decode.h"
#define RS41_SONDES 8
#define RS41_POINTS 128
typedef struct { double lat, lon; float alt; int64_t us; } rs41_point_t;
typedef struct {
    rs41_report_t report;
    int64_t heard_us, fix_us;
    uint16_t fix_frame;
    unsigned count;
    rs41_point_t track[RS41_POINTS];
} rs41_sonde_t;
void rs41_store_put(const rs41_report_t *r, int64_t now);
bool rs41_store_copy(int slot, rs41_sonde_t *out, int64_t now);
/* All but the track, for a list. */
bool rs41_store_head(int slot, rs41_sonde_t *out, int64_t now);
/* Sondes filed since boot, and the newest one's serial. */
unsigned rs41_store_seen(char serial[9]);
bool rs41_store_any(void);
void rs41_store_clear(void);
int rs41_keep_hours(void);
void rs41_set_keep_hours(int hours);
bool rs41_show_map(void);
void rs41_set_show_map(bool show);
#endif
