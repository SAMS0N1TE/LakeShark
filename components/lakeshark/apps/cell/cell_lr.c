/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_lr.h"
#include "../../core/ls_mem_plain.h"
#include "lte_upsample.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "ls_radios.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

/* The chip's gain control settles in the first 3 ms, which are dropped. */
#define SKIP (LTE_UPSAMPLE_RATE*3/1000)
#define PAIRS (CELL_LR_SAMPLES*3/10+LTE_UPSAMPLE_TAPS)
#define RAW_BYTES (2*(SKIP+PAIRS))
#define STREAM_MS 150u                  /* the bound; the sink ends it at 83 ms */
#define FILTER_HZ 513000.f
/* The search takes a cell's level over twelve pilot tones, and the filter
 * leaves six of them: it reads this much low against the same recordings at
 * full width (3.5 to 5.9 dB over four cells). */
#define PILOTS_CUT_DB 4.4f
#define SWEEP_ROWS 4
#define SWEEP_TRIES 4                   /* setups or passes the chip refused before a sweep gives up */
#define NEAR_POINTS 5                   /* levels across the filter before a capture */
#define TAKE_US 20000000
/* Internal RAM: the driver may write its settings while it brings the chip back. */
#define STACK 6144

enum { OP_LEVELS, OP_CAPTURE, OP_CLOSE };
static struct {
    TaskHandle_t task;
    SemaphoreHandle_t go, done;
    StaticSemaphore_t go_room, done_room;
    cell_lr_cancel_fn cancel; void *arg;
    int op;
    ls_radio_err_t result;
    uint32_t low, high, hz;
    float *dbm; unsigned n;
    double *sum;
    int8_t *raw; size_t bytes;          /* what the capture has taken in, the skipped start included */
    bool gap, whole;
    float channel_dbm;                  /* in the chip's filter, before the capture */
    void *filter;
    bool held, bg, woke;
} s;
static atomic_uint s_at, s_of;
static atomic_bool s_front, s_waiting;

bool cell_lr_fitted(void)
{
    return ls_lora_fitted()==LS_LORA_CHIP_LR20XX && ls_lora_fitted_name() && !strcmp(ls_lora_fitted_name(),"LR2021");
}
bool cell_lr_borrows(const char *screen){return screen && !strcmp(screen,"CELL WATCH") && cell_lr_fitted();}
void cell_lr_front(bool on){atomic_store(&s_front,on);}
bool cell_lr_waiting(void){return atomic_load(&s_waiting);}

/* ---- on the chip's task ---- */

static bool cancelled(void){return s.cancel && s.cancel(s.arg);}
static bool lent(void)                  /* still ours to use; also keeps the lease alive */
{
    ls_radio_t *r=ls_radio_main();
    return s.held && (s.bg?!ls_radio_wanted(r):ls_radio_held_svc(r));
}
static void give_back(void)
{
    ls_radio_t *r=ls_radio_main();
    ls_radio_hold_bg(r,false);ls_radio_hold_svc(r,false);
    s.held=false;
}
/* On screen the search holds the chip as any receiver app does; an app's
 * search in the background stands below all of them. */
static ls_radio_err_t take(void)
{
    if(lent())return LS_RADIO_OK;
    if(s.held)give_back();
    ls_radio_t *r=ls_radio_main();
    const int64_t until=esp_timer_get_time()+TAKE_US;
    bool asked=false;
    while(!cancelled()) {
        const bool bg=atomic_load(&s_front) && ls_radio_bg_allowed(r);
        if(asked && bg!=s.bg)give_back();
        s.bg=bg;asked=true;
        /* Refused, the request stands: MESH hands over once its frame is out. */
        if(bg?ls_radio_hold_bg(r,true):ls_radio_hold_svc(r,true)){s.held=true;break;}
        if(esp_timer_get_time()>until)break;
        atomic_store(&s_waiting,true);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    atomic_store(&s_waiting,false);
    if(!s.held){give_back();return cancelled()?LS_RADIO_ERR_STOPPED:LS_RADIO_ERR_BUSY;}
    /* MESH switched off leaves the part in reset, and never configured it. */
    if(!ls_lora_present())s.woke=true;
    if(ls_lora_start()!=ESP_OK || ls_lora_chip()!=LS_LORA_CHIP_LR20XX){give_back();return LS_RADIO_ERR_UNAVAILABLE;}
    if(!ls_lora_cfg()) {
        ls_lora_cfg_t cfg;ls_lora_cfg_default(&cfg);
        if(ls_lora_configure(&cfg)!=ESP_OK){give_back();return LS_RADIO_ERR_IO;}
    }
    return LS_RADIO_OK;
}
/* `rows` passes over low..high, their mean power in s.dbm. */
static ls_radio_err_t sweep(uint32_t low,uint32_t high,unsigned n,unsigned rows)
{
    memset(s.sum,0,n*sizeof(*s.sum));
    atomic_store(&s_of,rows*n);
    bool open=false;
    unsigned refused=0;
    ls_radio_err_t e=LS_RADIO_OK;
    for(unsigned row=0;row<rows && e==LS_RADIO_OK;) {
        if(cancelled()){e=LS_RADIO_ERR_STOPPED;break;}
        if(!lent()) {
            if(open){ls_lora_scan_end();open=false;}
            e=take();
            if(e!=LS_RADIO_OK)break;
        }
        if(!open) {
            const esp_err_t begun=ls_lora_scan_begin(low,high);
            if(begun!=ESP_OK && begun!=ESP_ERR_INVALID_STATE && ++refused<SWEEP_TRIES){vTaskDelay(pdMS_TO_TICKS(20));continue;}
            if(begun!=ESP_OK){e=begun==ESP_ERR_INVALID_STATE?LS_RADIO_ERR_BUSY:LS_RADIO_ERR_IO;break;}
            open=true;
        }
        bool done=false;
        if(ls_lora_scan_pass(s.dbm,(int)n,&done)<=0) {
            /* One refusal is not the band: set the sweep up again, and take
             * the row from its start. */
            if(++refused>=SWEEP_TRIES){e=LS_RADIO_ERR_IO;break;}
            ls_lora_scan_end();open=false;
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if(done) {
            for(unsigned i=0;i<n;i++)s.sum[i]+=pow(10,s.dbm[i]/10.);
            row++;atomic_store(&s_at,row*n);
        }
        vTaskDelay(1);                  /* a pass spins for up to 20 ms */
    }
    if(open)ls_lora_scan_end();
    if(e==LS_RADIO_OK)for(unsigned i=0;i<n;i++)s.dbm[i]=(float)(10*log10(s.sum[i]/rows));
    return e;
}
static bool sink(void *ctx,const uint8_t *iq,size_t bytes,uint64_t first,uint32_t rate,lr20xx_iq_format_t format)
{
    (void)ctx;
    if(cancelled())return false;
    if(format!=LR20XX_IQ8 || rate!=LTE_UPSAMPLE_RATE || first!=s.bytes/2){s.gap=true;return false;}
    size_t n=RAW_BYTES-s.bytes;
    if(n>bytes)n=bytes;
    memcpy(s.raw+s.bytes,iq,n);s.bytes+=n;
    return s.bytes<RAW_BYTES;
}
static ls_radio_err_t capture(void)
{
    ls_radio_err_t e=take();
    if(e!=LS_RADIO_OK)return e;
    /* The samples come at whatever gain the chip chose, which it does not
     * say. Its level readings are in dBm, so the channel is measured first. */
    float level[NEAR_POINTS];double sum[NEAR_POINTS];
    s.dbm=level;s.sum=sum;s.channel_dbm=NAN;
    const uint32_t low=s.hz-200000,high=s.hz+200000;
    e=sweep(low,high,NEAR_POINTS,SWEEP_ROWS);
    s.dbm=NULL;s.sum=NULL;
    if(e==LS_RADIO_ERR_STOPPED)return e;
    if(e==LS_RADIO_OK) {
        ls_lora_scan_plan_t plan;double mw=0;
        lr20xx_scan_plan(low,high,NEAR_POINTS,&plan,NULL);
        for(int i=0;i<NEAR_POINTS;i++)mw+=pow(10,level[i]/10.);
        if(plan.bw_hz && mw>0)s.channel_dbm=(float)(10*log10(mw/NEAR_POINTS*FILTER_HZ/plan.bw_hz));
    }
    const lr20xx_iq_config_t cfg={.route=LR20XX_IQ_SOURCE0_576,.frequency_hz=s.hz,.path=lr20xx_path_for_hz(s.hz)};
    static EXT_RAM_BSS_ATTR lr20xx_stream_result_t res;
    s.whole=false;
    for(int tries=0;tries<3 && !s.whole;tries++) {
        if(cancelled())return LS_RADIO_ERR_STOPPED;
        if((e=take())!=LS_RADIO_OK)return e;
        s.bytes=0;s.gap=false;
        const UBaseType_t prio=uxTaskPriorityGet(NULL);
        vTaskDelay(1);
        vTaskPrioritySet(NULL,configMAX_PRIORITIES-2);     /* 1.15 MB/s out of a 1 KB FIFO */
        const esp_err_t got=lr20xx_stream(&cfg,STREAM_MS,sink,NULL,&res);
        vTaskPrioritySet(NULL,prio);
        if(res.recovery_error!=ESP_OK)return LS_RADIO_ERR_IO;
        if(cancelled())return LS_RADIO_ERR_STOPPED;
        s.whole=s.bytes==RAW_BYTES && !s.gap;
        if(!s.whole && got==ESP_ERR_INVALID_STATE && tries==2)return LS_RADIO_ERR_BUSY;
        if(!s.whole && got==ESP_ERR_NO_MEM && tries==2)return LS_RADIO_ERR_NO_MEMORY;
        if(!s.whole)vTaskDelay(pdMS_TO_TICKS(20));
    }
    return LS_RADIO_OK;
}
static void chip_task(void *arg)
{
    (void)arg;
    for(;;) {
        if(xSemaphoreTake(s.go,pdMS_TO_TICKS(100))!=pdTRUE) {
            /* The search is working on samples. A message that waits to go
             * out gets the chip now; the next capture asks for it again. */
            if(s.held && !lent())give_back();
            continue;
        }
        if(s.op==OP_CLOSE)break;
        s.result=s.op==OP_LEVELS?sweep(s.low,s.high,s.n,SWEEP_ROWS):capture();
        xSemaphoreGive(s.done);
    }
    if(s.woke && lent())ls_lora_park();  /* asleep before the search, asleep after it */
    give_back();
    xSemaphoreGive(s.done);
    vTaskDelete(NULL);
}

/* ---- on the search's task ---- */

static ls_radio_err_t run(int op,cell_lr_progress_fn progress)
{
    if(!s.task)return LS_RADIO_ERR_INVALID;
    atomic_store(&s_at,0);atomic_store(&s_of,0);
    s.op=op;
    xSemaphoreGive(s.go);
    while(xSemaphoreTake(s.done,pdMS_TO_TICKS(100))!=pdTRUE)
        if(progress && atomic_load(&s_of))progress(atomic_load(&s_at),atomic_load(&s_of));
    return s.result;
}
ls_radio_err_t cell_lr_open(cell_lr_cancel_fn cancel,void *arg)
{
    if(!cell_lr_fitted())return LS_RADIO_ERR_UNAVAILABLE;
    if(s.task)return LS_RADIO_ERR_BUSY;
    if(!s.go)s.go=xSemaphoreCreateBinaryStatic(&s.go_room);
    if(!s.done)s.done=xSemaphoreCreateBinaryStatic(&s.done_room);
    s.cancel=cancel;s.arg=arg;s.held=s.woke=false;
    s.raw=ls_mem_plain(heap_caps_malloc(RAW_BYTES,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    s.filter=heap_caps_malloc(lte_upsample_workspace_size(),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!s.raw || !s.filter || xTaskCreatePinnedToCore(chip_task,"cell_lr",STACK,NULL,5,&s.task,0)!=pdPASS) {
        s.task=NULL;heap_caps_free(s.raw);heap_caps_free(s.filter);s.raw=NULL;s.filter=NULL;
        return LS_RADIO_ERR_NO_MEMORY;
    }
    return LS_RADIO_OK;
}
void cell_lr_close(void)
{
    if(!s.task)return;
    run(OP_CLOSE,NULL);
    s.task=NULL;
    heap_caps_free(s.raw);heap_caps_free(s.filter);s.raw=NULL;s.filter=NULL;
}
ls_radio_err_t cell_lr_levels(uint32_t low,uint32_t high,float *dbm,unsigned n,cell_lr_progress_fn progress)
{
    if(!dbm || n<2 || high<=low)return LS_RADIO_ERR_INVALID;
    s.sum=heap_caps_malloc(n*sizeof(*s.sum),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!s.sum)return LS_RADIO_ERR_NO_MEMORY;
    s.low=low;s.high=high;s.dbm=dbm;s.n=n;
    const ls_radio_err_t e=run(OP_LEVELS,progress);
    heap_caps_free(s.sum);s.sum=NULL;
    return e;
}
static bool stopped(void *arg)
{
    int64_t *last=arg,now=esp_timer_get_time();
    if(now-*last>20000){vTaskDelay(1);*last=now;}
    return cancelled();
}
ls_radio_err_t cell_lr_capture(uint32_t hz,uint8_t *iq,size_t samples,float *gain_db,bool *whole)
{
    *whole=false;*gain_db=NAN;
    if(!iq || !samples || samples>CELL_LR_SAMPLES)return LS_RADIO_ERR_INVALID;
    s.hz=hz;
    const ls_radio_err_t e=run(OP_CAPTURE,NULL);
    if(e!=LS_RADIO_OK || !s.whole)return e;
    float dbfs;int64_t last=esp_timer_get_time();
    if(lte_upsample_s8(s.raw+2*SKIP,PAIRS,iq,samples,s.filter,&dbfs,stopped,&last)!=samples)
        return cancelled()?LS_RADIO_ERR_STOPPED:LS_RADIO_ERR_INVALID;
    if(!isnan(s.channel_dbm))*gain_db=dbfs-s.channel_dbm-PILOTS_CUT_DB;
    *whole=true;
    return LS_RADIO_OK;
}
