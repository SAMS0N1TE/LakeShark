#pragma once
#include "ls_tui.h"
#include "geo/ls_geo.h"

/* High word of the live label key for a weather station. */
enum { LS_MAP_WX_SITE = 72 };

typedef struct { const char *name,*unit; int mean,peak,n; } geo_here; /* tenths */

/* A worker resolves the installed module exactly once. UI callbacks have
 * no access to its mutable history and never load or wait for code. */
typedef struct {
    tui_surface *sf;
    tui_rect body,card,pad;
    tui_rect above; /* Legend of the layer on top, when two show. */
    double cx,cy,world;
    int pw,ph,dx,dy,z;
} ls_overlay_frame;
typedef struct {
    void (*tick)(void);
    bool (*active)(void);
    tui_rect (*paint)(const ls_overlay_frame *);
    void (*legend)(tui_surface *,tui_rect);
    bool (*tap)(int,int);
    void (*options)(int);
    void (*pick)(int);
    void (*replay)(int);
    void (*cost)(void);
    void (*sample)(const geo_sample *);
    /* What this board's radios have measured about a place, the most samples
       first. Worked out on the worker: 0 until it has, then the same call
       answers. NULL for weather. */
    int (*here)(double lat,double lon,geo_here *out,int max);
} ls_overlay;
const ls_overlay *ls_geo_bind(void);
extern const ls_overlay *ls_geo_overlay;
void ls_overlay_worker(void);
void ls_overlay_want(void);     /* MAP is opening: load its modules now */
static inline const ls_overlay *ls_heat(void)
{
    return __atomic_load_n(&ls_geo_overlay,__ATOMIC_ACQUIRE);
}
#include "../../lakeshark/core/ls_observation.h"
typedef bool (*ls_weather_label)(tui_surface *,tui_rect,int,int,int,const char *,const char *,
                                 uint8_t,bool,uint64_t,int);
typedef struct {
    ls_overlay layer;
    void (*beam)(const ls_obs_point *);
    void (*labels)(tui_surface *,tui_rect,ls_weather_label,int);
    bool (*ranges)(void);
    bool (*captioned)(uint64_t);
    bool (*points)(void); /* Stations only: coverage may show under them. */
    tui_rect (*box)(const ls_overlay_frame *);
    /* The station last tapped, and any station again by its number (a wx_site). */
    uint64_t (*picked)(double *lat,double *lon);
    bool (*site)(uint64_t id,void *out);
} ls_weather;
const ls_weather *ls_wx_bind(void);
const ls_overlay *ls_wx_layer(void);
const ls_overlay *ls_active_overlay(void);
void ls_overlay_paint(ls_overlay_frame *f,tui_rect legend[2]);
void ls_overlay_legends(tui_surface *sf,tui_rect body);
bool ls_overlay_tap(int col,int row);
bool ls_layer_menu(int base,int selected);
