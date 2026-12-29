/* One contact pair in client pixels. Use the first result to anchor a
   place under the midpoint, then keep that place under x,y until lift. */
#pragma once
#include <stdbool.h>
#include <math.h>

typedef struct {
    float x,y,span,scale;
    int zoom;
} lap_map_pinch_t;

/* Pass span0=0 on the first sample. Hold that first span and starting
   zoom for the entire gesture. Scale is relative to the chosen zoom. */
static inline bool lap_map_pinch(float x,float y,float x2,float y2,float span0,
                                 int z0,int lo,int hi,lap_map_pinch_t *out)
{
    float d=hypotf(x-x2,y-y2);
    if(!out || !(d>=12 && d<=65536) || !(span0>=0 && span0<=65536) ||
       lo<0 || hi>24 || lo>hi || z0<0 || z0>24) return false;
    if(span0<12) span0=d;
    float factor=d/span0;
    int z=z0;
    while(factor>=1.41421356f && z<hi) { factor*=.5f;z++; }
    while(factor<.70710678f && z>lo) { factor*=2;z--; }
    if(z<lo || z>hi || (z==lo && factor<1) || (z==hi && factor>1)) {
        z=z<lo?lo:z>hi?hi:z;
        factor=1;
    }
    out->x=(x+x2)*.5f;out->y=(y+y2)*.5f;out->span=d;
    out->zoom=z;out->scale=factor;
    return true;
}
