/* RGB565 SRM jobs use 32-row input bands (also whole 16-row bands).
   DIG-734 applies to the scaled tail. Check both macroblock heights. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline bool map_scale_safe(int w,int h,int sixteenths)
{
    if(w<1 || h<32 || (h&31) || sixteenths<1 || sixteenths>=256) return false;
    int tail=((w*sixteenths/16-1)&63)+1;
    return tail*sixteenths>96;
}

#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
#include "driver/ppa.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static ppa_client_handle_t scale_client;
static SemaphoreHandle_t scale_done;
static bool scale_late;
static uint16_t *scale_io;
static size_t scale_room;

static bool IRAM_ATTR scale_complete(ppa_client_handle_t c,ppa_event_data_t *e,void *u)
{
    BaseType_t wake=pdFALSE;
    xSemaphoreGiveFromISR(scale_done,&wake);
    return wake==pdTRUE;
}
static void scale_release(void)
{
    if(scale_late && !xSemaphoreTake(scale_done,0)) return;
    scale_late=false;
    heap_caps_free(scale_io); scale_io=NULL; scale_room=0;
    if(scale_client) { ppa_unregister_client(scale_client); scale_client=NULL; }
    if(scale_done) { vSemaphoreDelete(scale_done); scale_done=NULL; }
}
static bool map_scale(const uint16_t *src,uint16_t *dst,int w,int h,double ax,double ay,double k,uint16_t ground)
{
    if(scale_late) return false;
    int q=(int)lround(16/k);
    if(q<1 || q>=256 || fabs(q*k-16)>0.001 || fabs(ax)>w*16.0 || fabs(ay)>h*16.0) return false;
    /* Only stage the visible source. DMA never borrows a UI buffer, even
       if the peripheral times out and finishes after MAP closes. */
    int x0=(int)floor(ax+.5),y0=(int)floor(ay+.5);
    int iw=((int)ceil(w*k)+15)&~15, ih=((int)ceil(h*k)+31)&~31;
    if(iw>2*w+32 || ih>2*h+32) return false;
    int limit=iw+64;
    while(iw<limit && !map_scale_safe(iw,ih,q)) iw+=16;
    if(!map_scale_safe(iw,ih,q)) return false;
    int ow=iw*q/16, oh=ih*q/16;
    size_t bytes=((size_t)ow*oh*2+127)&~(size_t)127;
    size_t total=bytes+(size_t)iw*ih*2;
    if(total>2*1024*1024) return false;
    if(total>scale_room) {
        heap_caps_free(scale_io);
        scale_io=heap_caps_aligned_alloc(128,total,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        scale_room=scale_io?total:0;
        if(!scale_io) return false;
    }
    if(!scale_client) {
        if(!scale_done && !(scale_done=xSemaphoreCreateBinary())) return false;
        const ppa_client_config_t cfg={.oper_type=PPA_OPERATION_SRM,.max_pending_trans_num=1,
                                       .data_burst_length=PPA_DATA_BURST_LENGTH_64};
        const ppa_event_callbacks_t cb={.on_trans_done=scale_complete};
        if(ppa_register_client(&cfg,&scale_client)!=ESP_OK) return false;
        if(ppa_client_register_event_callbacks(scale_client,&cb)!=ESP_OK) { scale_release();return false; }
    }
    uint16_t *in=scale_io+bytes/2;
    for(int y=0;y<ih;y++) {
        int sy=y+y0, first=x0<0?-x0:0, end=w-x0<iw?w-x0:iw;
        uint16_t *line=in+y*iw;
        if(sy<0 || sy>=h || first>=end) first=end=0;
        for(int x=0;x<first;x++) line[x]=ground;
        if(end>first) memcpy(line+first,src+sy*w+(x0+first),(end-first)*2);
        for(int x=end;x<iw;x++) line[x]=ground;
    }
    const ppa_srm_oper_config_t op={
        .in={.buffer=in,.pic_w=iw,.pic_h=ih,.block_w=iw,.block_h=ih,.srm_cm=PPA_SRM_COLOR_MODE_RGB565},
        .out={.buffer=scale_io,.buffer_size=bytes,.pic_w=ow,.pic_h=oh,.srm_cm=PPA_SRM_COLOR_MODE_RGB565},
        .scale_x=q/16.f,.scale_y=q/16.f,.mode=PPA_TRANS_MODE_NON_BLOCKING
    };
    int64_t start=esp_timer_get_time();
    if(ppa_do_scale_rotate_mirror(scale_client,&op)!=ESP_OK) return false;
    if(!xSemaphoreTake(scale_done,pdMS_TO_TICKS(20))) {
        scale_late=true; ls_map_trace("PPA timeout",iw,ih); return false;
    }
    for(int y=0;y<h;y++) memcpy(dst+y*w,scale_io+y*ow,w*2);
    ls_map_trace("PPA us",q,(int)(esp_timer_get_time()-start));
    return true;
}
#else
#define scale_release() ((void)0)
#define map_scale(...) false
#endif
