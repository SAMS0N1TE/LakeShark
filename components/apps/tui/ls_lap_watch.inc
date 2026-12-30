/* SPDX-License-Identifier: GPL-3.0-or-later
 * One USB SDR as a second receiver beside the onboard radio (lap_p25.h,
 * LAP_WATCH_*). The capture task owns the dongle: raw blocks go into a delay
 * line, a spectrum comes off the newest one and the tapped channel off the
 * oldest, so a tap can start before the moment its channel was seen to open. */
#if CONFIG_LS_STARLIGHT_RX
#include "../../../app-sdk/include/lap_p25.h"
#include "ls_lap_net_audio.h"
#include "spectrum.h"
#include <math.h>
_Static_assert(LAP_WATCH_BINS==SPEC_FFT_N,"watch bins follow the spectrum");
enum { WATCH_PAIRS=8192, WATCH_BLOCKS=21, WATCH_OUT=16384, WATCH_DIV=32, WATCH_AVG=4 };
typedef struct {
    unsigned slot,epoch;
    int h,want_gain;
    atomic_bool stop;
    atomic_int state;                    /* 0 starting, 1 running, <0 why it stopped */
    atomic_uint tap,center,wanted,seq,head,tail;
    atomic_bool gain_new;
    spectrum_t fft;
    int8_t line[LAP_WATCH_BINS];
    int16_t wave[1024];                  /* one turn of a cosine */
    uint32_t tapped,phase,step;
    uint32_t sum[2][4],last[2][4];       /* the decimator, wrapping on purpose */
    unsigned count;
    uint32_t out_hz[WATCH_OUT/256];
    int16_t out[2*WATCH_OUT];
    uint8_t raw[WATCH_BLOCKS][2*WATCH_PAIRS];
} watch_t;
static watch_t *watching;                /* app side; the task frees what the app let go */
static portMUX_TYPE watch_mux=portMUX_INITIALIZER_UNLOCKED;
static int watch_serial;

static void watch_spectrum(watch_t *w,const uint8_t *raw)
{
    spectrum_context_reset(&w->fft);
    for(int k=0;k<WATCH_AVG;k++) {
        const uint8_t *p=raw+k*(2*WATCH_PAIRS/WATCH_AVG);
        for(int i=0;i<SPEC_FFT_N;i++) {
            w->fft.re[i]=(p[2*i]-127.5f)*(1.f/128)*w->fft.win[i];
            w->fft.im[i]=(p[2*i+1]-127.5f)*(1.f/128)*w->fft.win[i];
        }
        spectrum_context_accum(&w->fft);
    }
    static EXT_RAM_BSS_ATTR float db[SPEC_FFT_N];
    if(!spectrum_context_read_db(&w->fft,db,SPEC_FFT_N)) return;
    atomic_fetch_add(&w->seq,1);
    for(int i=0;i<SPEC_FFT_N;i++) w->line[i]=(int8_t)(db[i]<-127?-127:db[i]>0?0:db[i]);
    atomic_fetch_add(&w->seq,1);
}
/* Mix the channel to zero and take every 32nd sample behind four running
   sums. The app's channel filter finishes the job at 31.25 kHz. */
static void watch_tap(watch_t *w,const uint8_t *raw)
{
    const uint32_t tap=atomic_load(&w->tap);
    if(!tap) return;
    const uint32_t center=atomic_load(&w->center);
    if(tap!=w->tapped) {
        w->tapped=tap;
        memset(w->sum,0,sizeof w->sum);memset(w->last,0,sizeof w->last);
        w->count=0;
    }
    w->step=(uint32_t)(int32_t)(((int64_t)(int32_t)(center-tap)<<32)/(int64_t)LAP_WATCH_SPAN);
    uint32_t phase=w->phase;
    const uint32_t step=w->step;
    uint32_t a0=w->sum[0][0],a1=w->sum[0][1],a2=w->sum[0][2],a3=w->sum[0][3];
    uint32_t b0=w->sum[1][0],b1=w->sum[1][1],b2=w->sum[1][2],b3=w->sum[1][3];
    unsigned head=atomic_load(&w->head);
    for(int n=0;n<WATCH_PAIRS;) {
        for(int end=n+WATCH_DIV;n<end;n++) {
            const int i=2*raw[2*n]-255,q=2*raw[2*n+1]-255;
            const int c=w->wave[phase>>22],s=w->wave[((phase>>22)-256)&1023];
            phase+=step;
            a0+=(uint32_t)((i*c-q*s)>>13);b0+=(uint32_t)((i*s+q*c)>>13);
            a1+=a0;b1+=b0;a2+=a1;b2+=b1;a3+=a2;b3+=b2;
        }
        uint32_t x=a3,y=b3;
        for(int k=0;k<4;k++) {
            const uint32_t u=x,v=y;
            x-=w->last[0][k];y-=w->last[1][k];
            w->last[0][k]=u;w->last[1][k]=v;
        }
        if(w->count<8) {w->count++;continue;}
        if(head-atomic_load(&w->tail)>=WATCH_OUT) continue;      /* the app is behind */
        const unsigned at=head%WATCH_OUT;
        w->out[2*at]=(int16_t)((int32_t)x>>16);w->out[2*at+1]=(int16_t)((int32_t)y>>16);
        w->out_hz[at/256]=tap;
        head++;
    }
    atomic_store(&w->head,head);
    w->phase=phase;
    w->sum[0][0]=a0;w->sum[0][1]=a1;w->sum[0][2]=a2;w->sum[0][3]=a3;
    w->sum[1][0]=b0;w->sum[1][1]=b1;w->sum[1][2]=b2;w->sum[1][3]=b3;
}
static bool watch_live(const watch_t *w)
{
    return !atomic_load(&w->stop) && atomic_load(&ls_lap_av_epochs[w->slot])==w->epoch;
}
static void watch_task(void *context)
{
    watch_t *w=context;
    ls_radio_session_t *session=NULL;
    ls_radio_err_t e=LS_RADIO_ERR_BUSY;
    ls_iq_control_t *control=heap_caps_calloc(1,sizeof *control,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    uint32_t center=atomic_load(&w->wanted);
    if(!control) { atomic_store(&w->state,LAP_RX_ENOMEM);goto out; }
    static const char *const ids[]={LS_RADIO_ENDPOINT_RTL_USB,LS_RADIO_ENDPOINT_HACKRF_USB};
    for(int i=0;i<2 && !session;i++) {
        e=ls_lap_sdr_acquire(ids[i],center,LAP_WATCH_SPAN,&session);
        if(e!=LS_RADIO_OK) session=NULL;
    }
    if(!session) { atomic_store(&w->state,ls_lap_sdr_error(e));goto out; }
    ls_iq_control_reset(control);
    ls_iq_control_set_initial(control,center,w->want_gain==LAP_GAIN_AUTO?0:w->want_gain,LAP_WATCH_SPAN);
    ls_radio_iq_config_t got;
    e=ls_lap_sdr_start_stream(control,session,center,LAP_WATCH_SPAN,LAP_WATCH_SPAN,w->want_gain,&got);
    if(e==LS_RADIO_OK && (got.sample_rate_hz<LAP_WATCH_SPAN-500 || got.sample_rate_hz>LAP_WATCH_SPAN+500)) e=LS_RADIO_ERR_UNSUPPORTED;
    if(e!=LS_RADIO_OK) { atomic_store(&w->state,ls_lap_sdr_error(e));goto out; }
    atomic_store(&w->center,(uint32_t)got.center_hz);
    atomic_store(&w->state,1);
    unsigned block=0,filled=0;
    size_t have=0;
    int64_t ran=esp_timer_get_time();
    while(watch_live(w)) {
        const uint32_t want=atomic_load(&w->wanted);
        if(want!=center) {
            uint64_t now_hz=0;
            if(ls_radio_iq_retune(session,want,false,&now_hz)==LS_RADIO_OK) {
                atomic_store(&w->center,(uint32_t)now_hz);
                filled=0;have=0;w->tapped=0;
            }
            center=want;
        }
        if(atomic_exchange(&w->gain_new,false)) {
            int applied=0;
            (void)ls_radio_iq_set_gain(session,w->want_gain==LAP_GAIN_AUTO?LS_RADIO_GAIN_AUTO:LS_RADIO_GAIN_MANUAL,
                                       w->want_gain==LAP_GAIN_AUTO?0:w->want_gain,&applied);
        }
        size_t n=0;
        e=ls_radio_iq_read(session,w->raw[block]+have,2*WATCH_PAIRS-have,50,&n);
        if(e!=LS_RADIO_OK && e!=LS_RADIO_ERR_TIMEOUT) { atomic_store(&w->state,ls_lap_sdr_error(e));break; }
        have+=n;
        if(!n) ran=esp_timer_get_time();
        if(have>=2*WATCH_PAIRS) {
            have=0;
            if(!(block%5)) watch_spectrum(w,w->raw[block]);
            block=(block+1)%WATCH_BLOCKS;             /* now the oldest */
            if(++filled>=WATCH_BLOCKS) {filled=WATCH_BLOCKS;watch_tap(w,w->raw[block]);}
        }
        if(esp_timer_get_time()-ran>=YIELD_US) { vTaskDelay(1);ran=esp_timer_get_time(); }
    }
out:
    if(session) { ls_radio_iq_stop(session);ls_radio_release(session); }
    heap_caps_free(control);
    while(watch_live(w)) vTaskDelay(pdMS_TO_TICKS(20));      /* the app reads why */
    portENTER_CRITICAL(&watch_mux);
    if(watching==w) watching=NULL;
    portEXIT_CRITICAL(&watch_mux);
    heap_caps_free(w);
    vTaskDelete(NULL);
}
int ls_lap_watch(int op,void *buf)
{
    lap_watch_config_t c;
    memcpy(&c,buf,sizeof c);
    const unsigned slot=ls_lap_context_index();
    if(op==LAP_WATCH_OPEN) {
        if(watching) return LAP_RX_EBUSY;
        if(ls_lap_service_on() && !ls_lap_service_shown()) return LAP_RX_EBUSY;
        watch_t *w=heap_caps_calloc(1,sizeof *w,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!w) return LAP_RX_ENOMEM;
        w->slot=slot;w->epoch=atomic_load(&ls_lap_av_epochs[slot]);
        w->want_gain=c.gain;
        atomic_store(&w->wanted,c.center);atomic_store(&w->center,c.center);atomic_store(&w->tap,c.tap_hz);
        spectrum_context_init(&w->fft);
        for(int i=0;i<1024;i++) w->wave[i]=(int16_t)lrintf(32767.f*cosf(6.2831853f*i/1024));
        w->h=watch_serial=watch_serial%0x3fffffff+1;
        watching=w;
        const int h=w->h;
        /* Internal stack: USB must not run on a PSRAM stack. */
        if(xTaskCreatePinnedToCore(watch_task,"lap_watch",4096,w,5,NULL,0)!=pdPASS) {
            watching=NULL;heap_caps_free(w);return LAP_RX_ENOMEM;
        }
        return h;
    }
    int rc=LAP_RX_EINVAL;
    watch_t *w=watching;
    /* The app's own open handle keeps its block alive. */
    if(!w || w->h!=c.h || w->slot!=slot || !watch_live(w)) return rc;
    const int state=atomic_load(&w->state);
    if(op==LAP_WATCH_CLOSE) { atomic_store(&w->stop,true);return 1; }
    if(state<0) return state;
    if(op==LAP_WATCH_SET) {
        if(c.center) atomic_store(&w->wanted,c.center);
        atomic_store(&w->tap,c.tap_hz);
        if(c.gain!=w->want_gain) { w->want_gain=c.gain;atomic_store(&w->gain_new,true); }
        return 1;
    }
    if(!state) return 0;
    if(op==LAP_WATCH_LINE) {
        lap_watch_line_t *l=buf;
        const unsigned seq=atomic_load(&w->seq);
        if(!seq || (seq&1) || seq==l->seq) return 0;
        memcpy(l->db,w->line,sizeof l->db);
        l->center=atomic_load(&w->center);
        if(atomic_load(&w->seq)!=seq) return 0;
        l->seq=seq;
        return 1;
    }
    lap_watch_iq_t *q=buf;
    const unsigned tail=atomic_load(&w->tail),head=atomic_load(&w->head);
    unsigned n=head-tail,at=tail%WATCH_OUT;
    if(n>256-at%256) n=256-at%256;                 /* one tuning per read */
    if(n) {
        memcpy(q->iq,w->out+2*at,n*4);
        q->tap_hz=w->out_hz[at/256];
        atomic_store(&w->tail,tail+n);
    }
    q->pairs=(int)n;
    return (int)n;
}
#else
int ls_lap_watch(int op,void *buf) { (void)op;(void)buf;return LAP_RX_EUNSUPPORTED; }
#endif
