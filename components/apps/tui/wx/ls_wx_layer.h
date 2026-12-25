#pragma once
#include "ls_wx.h"
#include "../ls_map_overlay.h"
#include <stdatomic.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif
enum { WX_OFF, WX_POINTS, WX_WARN, WX_RADAR, WX_RANGE, WX_PRESS, WX_TEMP, WX_MODES };
enum { WX_WIDTH=180, WX_HEIGHT=90, WX_ALERTS=12 };
enum { WX_CLEAR=1, WX_GAP=9, WX_RING, WX_AREA, WX_FIELD=2 };
typedef struct {
    double x,y,sx,sy;
    int w,h;
    int imperial,unused; /* Part of the request: a unit change redraws at once. */
} wx_camera;
enum { WX_MARKS=256 };
typedef struct { uint8_t x,y,code; } wx_mark;
typedef struct {
    wx_camera camera;
    unsigned mode;
    uint32_t utc;
    int64_t now,expires;
    bool replay;
    int count,alerts,blocks,oldest,nearest,rejected;
    int low,high; /* Ends of the colour scale, in the unit of the site. */
    wx_alert alert[WX_ALERTS];
    wx_site site[WX_SITES];
    int16_t x[WX_SITES],y[WX_SITES];
    char reading[WX_SITES][16];
    int marks;
    wx_mark ink[WX_MARKS];
    wx_estimate estimate;
    bool estimated;
} wx_view;
/* Hundredths of a degree C and Pa in, tenths of F or C and inHg*100 or hPa*10 out. */
static inline int wx_degrees(int c,bool imperial) { return lround(imperial?c*.18+320:c*.1); }
static inline void wx_reading(char *out,size_t n,int tenths) {
    snprintf(out,n,"%s%d.%d",tenths<0?"-":"",abs(tenths)/10,abs(tenths)%10);
}
static inline void wx_barometer(char *out,size_t n,int pa,bool imperial) {
    int v=lround(imperial?pa*.02952998:pa*.1);
    if(imperial)snprintf(out,n,"%d.%02d",v/100,v%100);
    else snprintf(out,n,"%d.%d",v/10,v%10);
}
extern atomic_uint wx_choice;
void wx_tick(void);
void wx_cost(void);
void wx_offer(const ls_obs_point *p);
void wx_replay(int id);
const wx_view *wx_front(const wx_camera *camera);
void wx_pair(int band,char detail[40],bool toggle);

void wx_approve(const wx_site *s,char detail[40],bool toggle);
