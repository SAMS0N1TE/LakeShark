/* SPDX-License-Identifier: GPL-3.0-or-later
 * Single producer in the Hosted worker. App buffers never cross tasks. */
#include "c6_client.h"
#include "c6_sdr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static struct {
    int owner,error;
    uint32_t generation, delivered;
    int64_t poll;
    bool open,ready,tx,finished;
    lap_c6_tx_t wave;
    lap_c6_result_t result;
    lap_c6_plan_t plan;
    lap_c6_look_t look;
    int16_t *iq;
} C;
static SemaphoreHandle_t guard;
static ls_radio_session_t *session;
static uint32_t serving, cancellation;

_Static_assert(sizeof(lap_c6_tx_t)==sizeof(ls_c6sdr_wave_t), "wire plan");
int ls_c6_send(int owner,const lap_c6_tx_t *p)
{
    if(!guard)return LAP_RX_ENODEV;
    ls_c6sdr_wave_t wire;
    memcpy(&wire,p,sizeof(wire));
    if(!ls_c6_tx_valid(&wire))return LAP_RX_ERANGE;
    xSemaphoreTake(guard,portMAX_DELAY);
    int e=LAP_RX_EBUSY;
    if(!C.open){
        C.owner=owner;C.wave=*p;C.tx=C.open=true;C.finished=C.ready=false;C.error=0;
        C.poll=esp_timer_get_time();C.generation++;
        e=0;
    }
    xSemaphoreGive(guard);
    return e;
}

int ls_c6_result(int owner,lap_c6_result_t *out)
{
    if(!guard)return LAP_RX_ENODEV;
    xSemaphoreTake(guard,portMAX_DELAY);
    int e=LAP_RX_EAGAIN;
    if(C.owner==owner && C.tx){
        if(C.finished)*out=C.result;
        e=C.error?C.error:C.finished?1:0;
    }
    xSemaphoreGive(guard);
    return e;
}

uint32_t ls_c6_delivered(void)
{
    if (!guard) return 0;
    xSemaphoreTake(guard,portMAX_DELAY);
    uint32_t count=C.delivered;
    xSemaphoreGive(guard);
    return count;
}

int ls_c6_request(int owner,const lap_c6_plan_t *p)
{
    if(!guard)return LAP_RX_ENODEV;
    if(!p || p->center_hz<1950000000u || p->center_hz%1000 || p->step_hz%1000 ||
       !p->steps || (p->steps>1 && !p->step_hz) ||
       p->center_hz+(uint64_t)(p->steps-1)*p->step_hz>2700000000u ||
       (p->rate_hz!=16000000 && p->rate_hz!=40000000 && p->rate_hz!=80000000) ||
       p->gain < -1 || p->gain>79 || (p->timed?p->jitter_us!=0:p->every_us!=0))return LAP_RX_EINVAL;
    xSemaphoreTake(guard,portMAX_DELAY);
    int e=LAP_RX_EBUSY;
    if(!C.open || (C.owner==owner && !C.tx)){
        C.tx=false;
        C.owner=owner;C.plan=*p;C.open=true;C.ready=false;C.error=0;
        C.poll=esp_timer_get_time();C.generation++;
        e=0;
    }
    xSemaphoreGive(guard);
    return e;
}

void ls_c6_close(int owner)
{
    if(!guard)return;
    xSemaphoreTake(guard,portMAX_DELAY);
    if(C.owner==owner && (C.open || C.tx)){
        if(C.tx){
            __atomic_add_fetch(&cancellation,1,__ATOMIC_RELEASE);
            ls_c6_sdr_interrupt();
        }
        C.open=C.ready=C.tx=false;C.generation++;
    }
    xSemaphoreGive(guard);
}

int ls_c6_poll(int owner,int16_t *iq,lap_c6_look_t *out)
{
    if(!guard)return LAP_RX_ENODEV;
    xSemaphoreTake(guard,portMAX_DELAY);
    int n=LAP_RX_EBUSY;
    if(C.owner==owner){
        C.poll=esp_timer_get_time();
        n=C.error?C.error:C.open?0:LAP_RX_EAGAIN;
        if(C.open && C.ready){
            *out=C.look;n=out->pairs;
            memcpy(iq,C.iq,4u*n);
            C.delivered++;
            C.ready=false;
            if(C.tx || (C.plan.timed && !C.plan.every_us))C.open=false;
        }
    }
    xSemaphoreGive(guard);
    return n;
}

static int start(const lap_c6_plan_t *p,int owner)
{
    ls_radio_requirements_t q={.required_caps=LS_RADIO_RX_IQ_LOOKS,.sample_rate_hz=p->rate_hz};
    ls_radio_iq_config_t cfg={.center_hz=p->center_hz,.sample_rate_hz=p->rate_hz,
        .gain_mode=p->gain<0?LS_RADIO_GAIN_AUTO:LS_RADIO_GAIN_MANUAL,.gain_tenths_db=p->gain*10},actual;
    if(ls_radio_acquire(owner==C6_FALLS?"FALLS":owner==C6_SWEEP?"SWEEP":owner==C6_DRONES?"DRONES":"lap",&q,&session)!=LS_RADIO_OK)
        return LAP_RX_EBUSY;
    if(ls_radio_iq_configure(session,&cfg,&actual)!=LS_RADIO_OK ||
       ls_radio_iq_sweep(session,p->center_hz,p->step_hz,p->steps)!=LS_RADIO_OK ||
       ls_radio_iq_timing(session,p->timed,p->first_us,p->every_us,p->jitter_us)!=LS_RADIO_OK)
        return LAP_RX_EUNSUPPORTED;
    if(owner<0)ls_c6_sdr_consent();
    return ls_radio_iq_start(session)==LS_RADIO_OK?0:LAP_RX_EBUSY;
}

static int burst(int owner,const lap_c6_tx_t *p, uint32_t token,
                 lap_c6_result_t *result, ls_radio_look_t *l)
{
    ls_radio_requirements_t q={.required_caps=LS_RADIO_RX_IQ_LOOKS,.sample_rate_hz=16000000};
    if(ls_radio_acquire(owner==C6_TOOLS?"SUB-GHZ":"lap",&q,&session)!=LS_RADIO_OK)
        return LAP_RX_EBUSY;
    ls_c6sdr_wave_t w;
    memcpy(&w,p,sizeof(w));
    ls_c6sdr_report_t r={0};
    ls_radio_err_t e=ls_c6_sdr_send(&w,&r,C.iq,l,&cancellation,token);
    ls_radio_release(session);
    session=NULL;
    *result=(lap_c6_result_t){r.first_us,r.off_us,r.rx_us,r.bursts};
    return e==LS_RADIO_OK?0:e==LS_RADIO_ERR_BUSY?LAP_RX_EBUSY:
        e==LS_RADIO_ERR_UNSUPPORTED?LAP_RX_EUNSUPPORTED:LAP_RX_EIO;
}

bool ls_c6_serve(void)
{
    static int64_t data_deadline;
    if(!guard)guard=xSemaphoreCreateMutex();
    if(!guard)return false;
    xSemaphoreTake(guard,portMAX_DELAY);
    if(C.open && esp_timer_get_time()-C.poll>3000000){
        C.open=false;C.ready=false;C.generation++;C.error=LAP_RX_EIO;
    }
    const bool open=C.open,ready=C.ready;
    const uint32_t generation=C.generation;
    const int owner=C.owner;
    lap_c6_plan_t p=C.plan;
    bool tx=C.tx;
    lap_c6_tx_t wave=C.wave;
    uint32_t token=__atomic_load_n(&cancellation,__ATOMIC_ACQUIRE);
    xSemaphoreGive(guard);
    if(!open || generation!=serving){
        if(session){ls_radio_release(session);session=NULL;}
        heap_caps_free(C.iq);C.iq=NULL;
        serving=generation;
    }
    if(!open || ready)return open;
    int err=0;
    lap_c6_result_t result={0};
    ls_radio_look_t l={0};
    if(tx){
        if(wave.listen)C.iq=heap_caps_malloc(4*LAP_C6_PAIRS,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        err=wave.listen && !C.iq?LAP_RX_ENOMEM:burst(owner,&wave,token,&result,&l);
    } else if(!session){
        data_deadline=0;
        C.iq=heap_caps_malloc(4*LAP_C6_PAIRS,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        err=C.iq?start(&p,owner):LAP_RX_ENOMEM;
    }
    size_t n=0;
    if(!err && !tx){
        ls_radio_err_t e=ls_radio_iq_read_look(session,C.iq,LAP_C6_PAIRS,50,&n,&l);
        if(e==LS_RADIO_ERR_TIMEOUT){
            /* HELLO replies and UI polls can keep both leases alive even
               when the sample queue drops every look. Both the first
               trigger and the period are bounded to 500 ms on the C6. */
            int64_t now=esp_timer_get_time();
            if(!data_deadline)data_deadline=now+3000000;
            if(now<data_deadline)return true;
        }
        data_deadline=0;
        if(e!=LS_RADIO_OK || !n || n!=l.pairs || l.first_pair)err=LAP_RX_EIO;
    }
    /* A one-shot is complete even if the app never collects its result.
       The owned PSRAM copy can outlive the wireless lease. */
    if(session && (err || (p.timed && !p.every_us))){
        ls_radio_release(session);
        session=NULL;
    }
    xSemaphoreTake(guard,portMAX_DELAY);
    if(C.generation==generation){
        if(tx){C.result=result;C.finished=true;n=l.pairs;}
        if(err || (tx && !wave.listen)){C.error=err;C.open=false;}
        else {
            C.look=(lap_c6_look_t){l.device_us,(uint32_t)l.center_hz,l.sample_rate_hz,
                l.bandwidth_hz,l.look,l.lost,l.gain_step,!!(l.flags&LS_RADIO_LOOK_CLIPPED),l.step,n};
            C.ready=true;
        }
    }
    xSemaphoreGive(guard);
    return true;
}
