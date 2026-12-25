#pragma once
#include "../ls_map_overlay.h"
#include <stdatomic.h>

#define HEAT_BINS 192
typedef struct {
    uint32_t x,y,age,n;
    int16_t mean,peak;
} heat_bin;
typedef struct {
    unsigned choice,revision,drops;
    int count;
    heat_bin bin[HEAT_BINS];
} heat_view;

extern atomic_uint heat_choice;
extern const uint32_t heat_span[4];
bool heat_copy(heat_view *view);
void heat_feed(const geo_sample *p);
void heat_tick(void);
/* Readings and places held, a radio: for the list to choose from. */
extern atomic_uint heat_have[GEO_COUNT][2];
int heat_here(double lat,double lon,geo_here *out,int max);
void heat_replay(int scene);
unsigned heat_mode(int k,int period,int z);
