#include "ls_mapkit.h"
#include "ls_action.h"
#include "ls_picker.h"
#include "esp_timer.h"
#include <math.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif
#if CONFIG_LS_APP_MODULES
#include "ls_mod.h"
#endif
const ls_overlay *ls_geo_overlay;
const ls_mapkit *ls_mapkit_now;
#if !CONFIG_LS_APP_MODULES
extern const ls_overlay *ls_geo_module(void);
extern const ls_weather *ls_wx_module(void);
extern const ls_mapkit *ls_mapkit_module(void);
const ls_mapkit *ls_mapkit_bind(void) { return ls_mapkit_module(); }
const ls_weather *ls_wx_bind(void) { return ls_wx_module(); }
const ls_overlay *ls_geo_bind(void) { return ls_geo_module(); }
void ls_overlay_want(void) {}
#else
void ls_overlay_want(void)
{
    static const char *const ids[]={"mapkit","wx","geo"};
    for(int i=0;i<3;i++) ls_mod_want(ids[i]);
}
#endif

static const ls_weather *weather;
const ls_overlay *ls_wx_layer(void)
{
    const ls_weather *p=__atomic_load_n(&weather,__ATOMIC_ACQUIRE);
    return p?&p->layer:NULL;
}

const ls_overlay *ls_active_overlay(void)
{
    const ls_overlay *wx=ls_wx_layer();
    return wx && wx->active()?wx:ls_heat();
}

/* Weather stations are points, so learned coverage stays visible under
   them. Every other weather view fills the plane itself. */
static const ls_overlay *coverage(void)
{
    const ls_weather *wx=__atomic_load_n(&weather,__ATOMIC_ACQUIRE);
    const ls_overlay *heat=ls_heat();
    if(!heat || !heat->active() || (wx && wx->layer.active() && !wx->points())) return NULL;
    return heat;
}

void ls_overlay_paint(ls_overlay_frame *f,tui_rect legend[2])
{
    const ls_weather *wx=__atomic_load_n(&weather,__ATOMIC_ACQUIRE);
    const ls_overlay *heat=coverage();
    if(wx && !wx->layer.active()) wx=NULL;
    f->above=legend[0]=legend[1]=(tui_rect){0};
    if(heat) {
        if(wx) f->above=wx->box(f);
        legend[1]=heat->paint(f);
    }
    if(wx) legend[0]=wx->layer.paint(f);
}

void ls_overlay_legends(tui_surface *sf,tui_rect body)
{
    const ls_overlay *wx=ls_wx_layer(),*heat=coverage();
    if(heat) heat->legend(sf,body);
    if(wx && wx->active()) wx->legend(sf,body);
}

bool ls_overlay_tap(int col,int row)
{
    const ls_overlay *wx=ls_wx_layer(),*heat=coverage();
    return (wx && wx->tap(col,row)) || (heat && heat->tap(col,row));
}

static void layers_again(void)
{
    ls_val_t out;
    ls_action_call("map.layers",&(ls_args_t){0},&out,LS_CAP_UI);
}

/* Always add rows in the same order. Choosing a coverage channel leaves
   a weather view that hides it, and keeps the weather stations. */
bool ls_layer_menu(int base,int selected)
{
    const ls_overlay *heat=ls_heat(),*wx=ls_wx_layer();
    int start=base+(heat?3:0);
    if(selected>=0) {
        if(selected<base) return false;
        if(selected<start) {
            if(wx && wx->active() && !((const ls_weather *)wx)->points()) wx->pick(-1);
            heat->pick(selected-base);
            /* Each opens a list over this one, as the weather's first does. */
            ls_picker_back(layers_again);return true;
        } else if(wx) {
            wx->pick(selected-start);
            if(selected==start) { ls_picker_back(layers_again);return true; }
        }
    }
    if(heat) heat->options(selected<0?base:-base);
    if(wx) wx->options(selected<0?start:-start);
    return true;
}

void ls_wx_observation(const ls_obs_point *p)
{
    const ls_weather *wx=__atomic_load_n(&weather,__ATOMIC_ACQUIRE);
    if(wx)wx->beam(p);
}

void ls_overlay_worker(void)
{
    const ls_overlay *geo=ls_heat();
    if(!geo) {
        geo=ls_geo_bind();
        if(geo) __atomic_store_n(&ls_geo_overlay,geo,__ATOMIC_RELEASE);
    }
    if(geo) geo->tick();
    const ls_weather *wx=__atomic_load_n(&weather,__ATOMIC_ACQUIRE);
    if(!wx) {
        wx=ls_wx_bind();
        if(wx) __atomic_store_n(&weather,wx,__ATOMIC_RELEASE);
    }
    if(wx) wx->layer.tick();
    const ls_mapkit *kit=ls_kit();
    if(!kit) {
        kit=ls_mapkit_bind();
        if(kit) __atomic_store_n(&ls_mapkit_now,kit,__ATOMIC_RELEASE);
    }
    if(kit) kit->tick();
}

#ifndef ls_geo_feed
void ls_geo_feed(unsigned series,double lat,double lon,float value,int flags)
{
    const ls_overlay *geo=ls_heat();
    if(!geo || !(lat>=-90 && lat<=90 && lon>=-180 && lon<=180 &&
                 value>=-200 && value<=3200)) return;
    geo_sample p={.lat_e7=(int32_t)(lat*1e7),.lon_e7=(int32_t)(lon*1e7),
        .series=series,.value=(int16_t)lroundf(value*10),.flags=flags,
        .utc=(uint32_t)(esp_timer_get_time()/1000)};
    geo->sample(&p);
}
#endif
