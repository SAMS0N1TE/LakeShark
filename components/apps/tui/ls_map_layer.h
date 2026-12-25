#pragma once
/* One revision of remote reports for projection, hit testing and cards.
 * Snapshot stays UI-owned until the next successful nonblocking copy. */
#include "ls_observation.h"
typedef struct {
    char label[12],detail[22];
    unsigned revision,seconds;
    uint8_t members;
    bool selected;
} ls_report_caption;
typedef struct {
    ls_report_caption caption[LS_OBS_CAP];
    unsigned revision;
    int count;
    ls_obs_point point[LS_OBS_CAP];
    struct { double lat,lon; int16_t x,y; uint8_t members, next; } pin[LS_OBS_CAP];
} ls_map_layer;

static inline void ls_map_layer_refresh(ls_map_layer *layer)
{
    int n=ls_obs_snapshot(layer->point,&layer->revision);
    if(n>=0) layer->count=n;
}
