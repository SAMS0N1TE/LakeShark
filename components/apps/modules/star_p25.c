/* SPDX-License-Identifier: GPL-3.0-or-later
 * StarLight conventional clear voice. P25 and DMR share an audio queue. */
#include "../../../app-sdk/include/lap_p25.h"
#if defined(LS_MODULE_BUILD) || defined(STAR_DMR_RX) || defined(STAR_P25_BUILTIN)
#define STAR_DMR_ENABLED 1
#include "star_dmr/star_dmr_stream.h"
#endif
#include "../../imbe_vocoder/imbe_shim.h"
#include "../../mbelib/mbelib.h"
#include "../../lakeshark/apps/p25/p25p1_check_hdu.h"
#include "../../lakeshark/apps/p25/p25p1_check_ldu.h"
#include "../../lakeshark/apps/p25/p25p1_check_nid.h"
#include "../../lakeshark/apps/p25/p25p1_const.h"
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "../../lakeshark/core/ls_mem_plain.h"
#else
#define EXT_RAM_BSS_ATTR
#define ls_mem_plain(x) (x)
#define heap_caps_malloc(n,c) malloc(n)
#endif
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define SYM_RATE 4800
#define OUT_RATE 16000
#define DEV_HZ 2500u
#include "../../lakeshark/apps/p25/p25_air.inc"

enum { OUT_N=32768, INPUT_N=32, HALF=12, LOUD_N=25 };
typedef struct {
    unsigned epoch;
    int op,n;
    lap_p25_config_t config;
    int16_t pcm[256];
} packet_t;
static EXT_RAM_BSS_ATTR struct {
    packet_t input[INPUT_N];
    int16_t output[OUT_N];
    atomic_uint head,tail,w,r,epoch,ready,done,stats_seq;
    lap_p25_stats_t stats;
    int error;
    unsigned owner;
} bus;
static EXT_RAM_BSS_ATTR struct {
    int mode;
#ifdef STAR_DMR_ENABLED
    bool dmr;
#endif
    p25id_t id;
    lap_p25_stats_t stats;
    int16_t pcm[160];
    bool raw;
    int16_t fir[2*HALF];
    int n,v;
    uint8_t voice[9][11],good[11];
    int8_t sym[864],ring[C4FM_RING];
    c4fm_t mod;
    int16_t hz[4096];
    int samples,at,need,scan,duid,last_nid,held;
    float dc,slope,phase;
    float loud[LOUD_N],gain,rate;   /* voice peaks of the last half second, volume, bit error rate */
    int loud_at;
    bool clear;
    int16_t half[HALF];
} state;
static void *voc;
static void emit_pcm(const int16_t *p,int n) {
    unsigned w=atomic_load(&bus.w);
    if(w-atomic_load(&bus.r)+n>OUT_N) {state.stats.errors++;return;}
    for(int i=0;i<n;i++) bus.output[(w+i)&(OUT_N-1)]=p[i];
    atomic_store(&bus.w,w+n);
}
/* 8 to 16 kHz through a half-band filter: straight-line steps leave a
   mirror of the voice above 4 kHz that the speaker plays as grit. */
static void emit_8k(const int16_t *in) {
    static const int16_t c[HALF/2]={-172,503,-1249,2784,-6433,20839};
    int16_t x[HALF+160],out[320];
    memcpy(x,state.half,sizeof state.half);memcpy(x+HALF,in,320);
    for(int i=0;i<160;i++) {
        int64_t a=0;
        for(int k=0;k<HALF/2;k++)a+=(int64_t)c[k]*(x[i+1+k]+x[i+HALF-k]);
        int v=(int)((a+16384)>>15);
        out[2*i]=x[i+HALF/2];
        out[2*i+1]=v>32767?32767:v<-32768?-32768:v;
    }
    memcpy(state.half,x+160,sizeof state.half);
    emit_pcm(out,320);
}
/* 16 to 8 kHz with the matching half-band, so nothing above 4 kHz folds back
   into the voice. fir holds the last 24 samples, newest at the end. */
static int16_t half_rate(int16_t a,int16_t b) {
    static const int16_t c[HALF/2]={-172,503,-1249,2784,-6433,20839};
    int16_t *x=state.fir;
    memmove(x,x+2,(2*HALF-2)*sizeof *x);x[2*HALF-2]=a;x[2*HALF-1]=b;
    int64_t y=(int64_t)x[HALF-1]*32768;
    for(int k=0;k<HALF/2;k++)y+=(int64_t)c[k]*(x[2*k]+x[2*HALF-2-2*k]);
    const int v=(int)((y+32768)>>16);
    return v>32767?32767:v<-32768?-32768:v;
}
static void flush_tx(bool finish) {
    int16_t buf[256];
    int n;
    while((n=c4fm_render(&state.mod,buf,256,finish))) emit_pcm(buf,n);
}
static void send_frame(int type) {
    emit_t e={.sym=state.sym,.max=864};
    if(type==DUID_HDU) hdu(&e,&state.id);
    if(type==DUID_LDU1) ldu1(&e,&state.id,state.voice);
    if(type==DUID_LDU2) ldu2(&e,&state.id,state.voice);
    if(type==DUID_TDU) tdu(&e,&state.id);
    c4fm_push(&state.mod,e.sym,e.n);
}
static void encode_pcm(void) {
    imbe_shim_encode_88(voc,state.pcm,state.voice[state.v++]);
    state.n=0;
    if(state.raw) {
        int16_t out[6]={0};
        memcpy(out,state.voice[0],11);
        state.v=0;state.stats.frames++;
        emit_pcm(out,6);
        return;
    }
    if(state.v!=9)return;
    if(!state.stats.ldu) {
        /* Allow the receiver AFC to settle before the first sync. */
        int8_t pre[480];
        for(int i=0;i<480;i++) pre[i]=(i&1)?3:-3;
        c4fm_push(&state.mod,pre,480);
        send_frame(DUID_HDU);
    }
    send_frame(state.stats.ldu&1?DUID_LDU2:DUID_LDU1);
    state.stats.ldu++;state.stats.frames+=9;state.v=0;
    flush_tx(false);
}
static void transmit(const int16_t *x,int n) {
    for(int i=0;i+1<n;i+=2) {
        state.pcm[state.n++]=half_rate(x[i],x[i+1]);
        if(state.n==160) encode_pcm();
    }
}
static void finish_voice(void) {
    if(state.raw) {
        if(state.n) {
            memset(state.pcm+state.n,0,(160-state.n)*sizeof(int16_t));
            encode_pcm();
        }
        return;
    }
    while(state.n || state.v || state.stats.ldu%2) {
        memset(state.pcm+state.n,0,(160-state.n)*sizeof(int16_t));
        encode_pcm();
    }
    send_frame(DUID_TDU);
    flush_tx(true);
    int16_t silence[256]={0};
    for(int k=0;k<12;k++) emit_pcm(silence,256);
}
/* Integrate the discriminator over one symbol. Time is relative to
   frame sync, never a growing float sample counter. */
#define PERIOD (15625.f/4800.f)
static float sample_symbol(int at,float t) {
    int k=(int)t;
    float f=t-k;
    const int16_t *q=state.hz;
    float sum=q[(at+k)&4095]*(1-f)+q[(at+k+1)&4095]+q[(at+k+2)&4095];
    float tail=PERIOD-3+f;
    sum+=q[(at+k+3)&4095]*(tail>1?1:tail);
    if(tail>1)sum+=q[(at+k+4)&4095]*(tail-1);
    return sum/PERIOD;
}
/* Link control is only 24 short blocks per LDU. Reuse the encoder
 * to score all 64 words against the measured, unsliced C4FM levels. */
static EXT_RAM_BSS_ATTR int8_t levels[64][5];
static EXT_RAM_BSS_ATTR float measured[864];
static void soft_hamm(rd_t *r,char w[6]) {
    if(!levels[0][0]) {
        for(int i=0;i<64;i++){
            char d[6];
            for(int j=0;j<6;j++)d[j]=(i>>(5-j))&1;
            emit_t e={.sym=levels[i],.max=5};hamming_word(&e,d);
        }
    }
    float x[5];
    for(int j=0;j<5;j++){rd_data(r);x[j]=measured[r->pos-1];}
    int word=0;
    float best=1e9f;
    for(int i=0;i<64;i++) {
        float d=0;
        for(int j=0;j<5;j++) {
            float e=x[j]-levels[i][j];d+=e*e;
        }
        if(d<best){word=i;best=d;}
    }
    for(int j=0;j<6;j++)w[j]=(word>>(5-j))&1;
}
static int slice_at(int k) {
    float x=(sample_symbol(state.at,state.phase+k*PERIOD)-state.dc)*state.slope;
    measured[k]=x;
    return x>=2?1:x>=0?0:x>=-2?2:3;
}
/* Fit the offset, polarity and deviation from the actual sync pattern. */
static float fit(int at,float t,float *dc,float *gain) {
    float sum=0,sq=0,cross=0,sign=0;
    for(int j=0;j<24;j++) {
        float v=sample_symbol(at,t+j*PERIOD);
        int p=SYNC[j]=='1'?1:-1;
        sum+=v;sq+=v*v;sign+=p;cross+=p*v;
    }
    float a=cross-sum*sign/24;
    float b=24-sign*sign/24;
    *gain=a/b;*dc=(sum-*gain*sign)/24;
    return a*a/(b*(sq-sum*sum/24+1));
}
static bool find_sync(int from) {
    float dc,gain;
    if(fit(from,0,&dc,&gain)<.60f)return false;
    float best=0;
    for(int k=0;k<=16;k++) {
        float f=k*.125f;
        float quality=fit(from,f,&dc,&gain);
        if(quality>best && fabsf(gain)>200 && fabsf(gain)<6500) {
            state.at=from;state.phase=f;state.dc=dc;state.slope=3/gain;best=quality;
        }
    }
    return best>.70f;
}
static int read_nid(void) {
    char cw[63],duid[3]={0};int n=0,nac=0,fixed=0;
    for(int i=24;i<=55;i++) if(i!=35) {
        int d=slice_at(i);cw[n++]=d>>1;cw[n++]=d&1;
    }
    int last=slice_at(56);
    cw[62]=last>>1;
    const int gap=state.at-state.last_nid;
    if(check_NID_ec(cw,&nac,duid,last&1,&fixed)) {
        state.duid=((duid[0]-'0')<<2)|(duid[1]-'0');
    } else {
        /* Voice units follow each other every 2812.5 samples and alternate.
           A sync that lands on that grid needs no readable NID. */
        const int k=(gap+1406)/2812;
        if((state.duid!=DUID_LDU1 && state.duid!=DUID_LDU2) || k<1 || k>3 ||
           abs(gap-(k*5625+1)/2)>40)return 0;
        nac=state.stats.nac;
        if(k&1)state.duid=state.duid==DUID_LDU1?DUID_LDU2:DUID_LDU1;
    }
    state.stats.nid++;state.stats.offset=(int16_t)state.dc;
    /* A new system or a pause of more than three voice units is a new call. */
    if(nac!=state.stats.nac || gap>9000) {
        state.clear=false;state.stats.tg=0;state.stats.unit=0;state.stats.alg=0;state.rate=0;
    }
    state.stats.nac=nac;state.stats.duid=state.duid;
    if(state.id.nac && nac!=state.id.nac) return 0;
    state.last_nid=state.at;
    if(state.duid==DUID_TDU || state.duid==15) {state.clear=false;state.last_nid=-5000;return 0;}
    if(state.duid==DUID_HDU) {state.clear=false;state.stats.tg=0;state.stats.unit=0;state.stats.alg=0;return 396;}
    return state.duid==DUID_LDU1 || state.duid==DUID_LDU2?864:0;
}
/* Recover timing over the entire block. The SX clock can slip by more
 * than one symbol. Score short groups at quarter-sample offsets, then
 * backtrack so a brief glitch cannot move the rest of the call. */
enum { PHASES=41, STEP=12, CHUNKS=(864+STEP-1)/STEP };
static EXT_RAM_BSS_ATTR int8_t path[CHUNKS][PHASES];
/* The P25 app's volume: calls arrive at any level, so the loudest peak of the
   last half second goes to 70% of full scale. Down at once, up a tenth of the
   way each frame. */
static void level_voice(int16_t *x) {
    float peak=0;
    for(int i=0;i<160;i++) {const float a=fabsf((float)x[i]);if(a>peak)peak=a;}
    state.loud[state.loud_at]=peak;state.loud_at=(state.loud_at+1)%LOUD_N;
    for(int i=0;i<LOUD_N;i++) if(state.loud[i]>peak)peak=state.loud[i];
    float want=peak>0?22937.f/peak:50.f;
    want=want>200.f?200.f:want<1.f?1.f:want;
    state.gain=want>state.gain?state.gain+(want-state.gain)*.1f:want;
    for(int i=0;i<160;i++) x[i]=(int16_t)(x[i]*state.gain);
}
/* TIA-102.BABA: a frame with errors in its first word and many in all gives
   way to the last good one, and past a steady error rate nothing plays. */
static bool good_frame(int first,int fixed) {
    state.rate=.95f*state.rate+.000365f*fixed;
    if(state.rate>.0875f) {state.held=3;return false;}
    return first<2 || fixed<10.f+40.f*state.rate;
}
/* A damaged frame repeats the last good one, fading over 60 ms. */
static void play_frame(const uint8_t *frame) {
    if(frame) {memcpy(state.good,frame,11);state.held=0;state.stats.frames++;}
    else {state.held++;state.stats.errors++;}
    if(state.held>3 || !state.stats.frames)memset(state.pcm,0,sizeof state.pcm);
    else {
        imbe_shim_decode_88_with(voc,state.good,state.pcm);
        for(int i=0;state.held && i<160;i++)state.pcm[i]=state.pcm[i]*(4-state.held)/4;
    }
    if(!state.raw)level_voice(state.pcm);
    emit_8k(state.pcm);
}
static void receive_raw(const int16_t *x,int n) {
    for(;n>=6;n-=6,x+=6) {
        bool lost=true;
        for(int k=0;k<6;k++)lost&=x[k]==LAP_CODEC_LOST;
        play_frame(lost?NULL:(const uint8_t *)x);
    }
}
static void decode_frame(void) {
    int8_t dib[864];
    float prev[PHASES],cost[PHASES];
    const float initial=state.phase;
    const int mid=PHASES/2;
    const int chunks=(state.need-57+STEP-1)/STEP;
    /* Direct SX sampling runs on the hardware timer. Keep its timing
     * anchored to sync so a noisy symbol can't move the rest of the LDU.
     * The IQ paths still need to track actual clock slips. */
    const bool locked=(state.id.src&LAP_P25_RX_FIXED_CLOCK)!=0;
    const float step=locked?1.4f:.3f, jump=locked?50.f:2.5f;
    for(int m=0;m<PHASES;m++)prev[m]=m==mid?0:locked?100.f:4.f;
    for(int g=0;g<chunks;g++) {
        int start=57+g*STEP;
        int best=0;
        for(int m=1;m<PHASES;m++)if(prev[m]<prev[best])best=m;
        for(int m=0;m<PHASES;m++) {
            float phase=initial+(m-mid)*.25f;
            int at=m;float score=prev[m];
            if(m && prev[m-1]+step<score){at=m-1;score=prev[at]+step;}
            if(m+1<PHASES && prev[m+1]+step<score){at=m+1;score=prev[at]+step;}
            if(prev[best]+jump<score){at=best;score=prev[at]+jump;}
            path[g][m]=at;
            for(int k=start;k<start+STEP && k<state.need;k++) {
                float x=(sample_symbol(state.at,phase+k*PERIOD)-state.dc)*state.slope;
                float e=fabsf(fabsf(x)-2)-1;
                score+=e*e;
            }
            cost[m]=score;
        }
        memcpy(prev,cost,sizeof prev);
    }
    int winner=0;
    for(int m=1;m<PHASES;m++)if(prev[m]<prev[winner])winner=m;
    for(int g=chunks-1;g>=0;g--) {
        state.phase=initial+(winner-mid)*.25f;
        int start=57+g*STEP;
        for(int k=start;k<start+STEP && k<state.need;k++)dib[k]=slice_at(k);
        winner=path[g][winner];
    }
    rd_t r={dib,57,21};
    char d[20][6],p[16][6];
    if(state.duid==DUID_HDU) {
        for(int i=35;i>=0;i--) {
            char parity[12];int errors=0;
            char *s=i>=16?d[i-16]:p[i];
            rd_bits(&r,s,6);rd_bits(&r,parity,12);
            check_and_fix_golay_24_6(s,parity,&errors);
        }
        if(!check_and_fix_redsolomon_36_20_17((char*)d,(char*)p)) {
            state.stats.hdu++;state.stats.tg=get_bits(d,19,104,16);
            state.stats.unit=0;
            state.stats.alg=get_bits(d,19,80,8);
            state.clear=state.stats.alg==0x80;
        } else state.stats.errors++;
        return;
    }
    bool one=state.duid==DUID_LDU1;
    int bad[9],first[9];
    for(int v=0;v<9;v++) {
        bad[v]=rd_imbe_split(&r,state.voice[v],&first[v]);
        state.stats.fixed+=bad[v];
        if(v>=1 && v<=6) {
            int k=4*(v-1);
            for(int j=0;j<4;j++,k++) {
                int m=one?12:16;
                soft_hamm(&r,k<m?d[m-1-k]:p[23-k]);
            }
        }
        if(v==7)for(int j=0;j<16;j++)rd_data(&r);
    }
    state.stats.ldu++;
    if(one) {
        if(!check_and_fix_reedsolomon_24_12_13((char*)d,(char*)p)) {
            /* Group (0) and unit-to-unit (3) calls name the parties. Other
               link control words (alias, position, vendor data) say nothing
               about this voice, so the call keeps what it knows. */
            const int lcf=get_bits(d,11,0,8);
            if(lcf==0 || lcf==3) {
                if(get_bits(d,11,16,8)&0x40)state.clear=false;
                else if(!state.stats.alg)state.clear=true;
                state.stats.tg=lcf?get_bits(d,11,32,16)&0xffff:get_bits(d,11,32,16);
                state.stats.unit=get_bits(d,11,48,24);
            }
        } else state.stats.errors++;
    } else {
        if(!check_and_fix_reedsolomon_24_16_9((char*)d,(char*)p)) {
            state.stats.alg=get_bits(d,15,72,8);state.clear=state.stats.alg==0x80;
        } else state.stats.errors++;
    }
    /* Encrypted voice stays silent. Group 0 in the settings hears every group. */
    if(!state.clear || (state.id.tg && state.stats.tg!=state.id.tg)) {state.stats.muted++;return;}
    state.stats.clear++;
    for(int k=0;k<9;k++)play_frame(good_frame(first[k],bad[k])?state.voice[k]:NULL);
}
static void receive(const int16_t *x,int n) {
    for(int k=0;k<n;k++) state.hz[(state.samples++)&4095]=x[k];
    for(;;) {
        if(!state.need) {
            while(state.scan+84<state.samples && !find_sync(state.scan)) state.scan++;
            if(state.scan+84>=state.samples)break;
            state.stats.sync++;state.need=57;
        }
        if(state.at+(int)(state.need*PERIOD)+32>=state.samples)break;
        if(state.need==57) {
            state.need=read_nid();
            if(!state.need)state.scan=state.at+16;
            continue;
        }
        decode_frame();
        state.scan=state.at+(int)(state.need*PERIOD)-12;
        state.need=0;
    }
    if(state.samples>100000000) {
        int delta=state.samples&~8191;
        state.samples-=delta;state.scan-=delta;state.at-=delta;
        state.last_nid=state.last_nid>delta-4096?state.last_nid-delta:-5000;
    }
}
static void work(const packet_t *in) {
    if(in->epoch!=atomic_load(&bus.epoch))return;
    if(in->op==LAP_P25_RX || in->op==LAP_P25_TX || in->op==LAP_P25_STOP) {
        if(voc)imbe_shim_encoder_free(voc);
        voc=NULL;
        memset(&state,0,sizeof state);
        state.mode=in->op;
        state.id=(p25id_t){in->config.nac,in->config.tg,in->config.unit};
        state.raw=(state.id.src&LAP_CODEC_IMBE)!=0;
        if(state.mode==LAP_P25_TX)state.id.src&=0xffffffu;
        state.mod.ring=state.ring;state.gain=25;
        atomic_store(&bus.r,0);atomic_store(&bus.w,0);
        atomic_store(&bus.done,0);
        bus.error=0;
        if(state.mode!=LAP_P25_STOP) {
#ifdef STAR_DMR_ENABLED
            state.dmr=state.mode==LAP_P25_RX && (state.id.src&LAP_DMR_RX);
            if(state.dmr) star_dmr_stream_reset(&in->config);
            else
#endif
            {
                voc=imbe_shim_encoder_new();
                if(!voc || (state.mode==LAP_P25_TX && !build_pulse())) bus.error=-1;
            }
        }
#ifdef STAR_DMR_ENABLED
    } else if(state.dmr) {
        if(in->op==LAP_P25_PUSH)
            star_dmr_stream_push(in->pcm,in->n,&state.stats,emit_pcm);
#endif
    } else if(!bus.error && voc) {
        if(in->op==LAP_P25_FINISH && state.mode==LAP_P25_TX) {
            finish_voice();atomic_store(&bus.done,1);
        } else if(state.mode==LAP_P25_TX) transmit(in->pcm,in->n);
        else if(state.raw) receive_raw(in->pcm,in->n);
        else receive(in->pcm,in->n);
    }
#ifdef STAR_DMR_ENABLED
    if(state.dmr) state.stats.alg|=LAP_DMR_STATS_MARKER;
#endif
    atomic_fetch_add(&bus.stats_seq,1);
    bus.stats=state.stats;
    atomic_fetch_add(&bus.stats_seq,1);
    atomic_store(&bus.ready,in->epoch);
}
#ifdef ESP_PLATFORM
static TaskHandle_t worker;
static void thread(void *unused) {
    for(;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        for(;;) {
            unsigned t=atomic_load(&bus.tail);
            if(t==atomic_load(&bus.head))break;
            work(&bus.input[t%INPUT_N]);
            atomic_store(&bus.tail,t+1);
        }
    }
}
#endif
int star_p25_io(unsigned owner,int op,void *buf,int count) {
    bool init=op==LAP_P25_RX || op==LAP_P25_TX;
#ifndef STAR_DMR_ENABLED
    if(op==LAP_P25_RX) {
        lap_p25_config_t config;
        memcpy(&config,buf,sizeof config);
        if(config.unit&LAP_DMR_RX)return -1;
    }
#endif
    unsigned epoch=atomic_load(&bus.epoch);
    if(!init && (!epoch || owner!=bus.owner))return -1;
    if(!init && op!=LAP_P25_STOP) {
        if(atomic_load(&bus.ready)!=epoch)return 0;
        if(bus.error)return -1;
    }
    if(op==LAP_P25_STATS) {
        unsigned seq=atomic_load(&bus.stats_seq);
        if(seq&1)return 0;
        memcpy(buf,&bus.stats,sizeof bus.stats);
        return seq==atomic_load(&bus.stats_seq)?count:0;
    }
    if(op==LAP_P25_PULL) {
        unsigned r=atomic_load(&bus.r),n=atomic_load(&bus.w)-r;
        if(n<(unsigned)count) {
            if(!atomic_load(&bus.done))return 0;
            n=atomic_load(&bus.w)-r;
        }
        if(n>(unsigned)count)n=count;
        if(!n)return LAP_P25_DRAINED;
        for(unsigned j=0;j<n;j++) ((int16_t*)buf)[j]=bus.output[(r+j)&(OUT_N-1)];
        atomic_store(&bus.r,r+n);
        return n;
    }
    if(op==LAP_P25_PUSH && (count&1) && state.mode==LAP_P25_TX)return -1;
    if(op==LAP_P25_PUSH && atomic_load(&bus.w)-atomic_load(&bus.r)>16000)return 0;
#ifdef ESP_PLATFORM
    if(!worker && xTaskCreatePinnedToCoreWithCaps(thread,"star_imbe",32768,NULL,5,&worker,1,
          MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS) return -1;
#endif
    unsigned h=atomic_load(&bus.head),depth=h-atomic_load(&bus.tail);
    if(depth>=(init||op==LAP_P25_STOP?INPUT_N:INPUT_N-4))return 0;
    packet_t *q=&bus.input[h%INPUT_N];
    if(init || op==LAP_P25_STOP) {
        epoch=atomic_fetch_add(&bus.epoch,1)+1;bus.owner=owner;
        if(init)memcpy(&q->config,buf,sizeof q->config);
    }
    q->op=op;q->n=count;q->epoch=epoch;
    if(op==LAP_P25_PUSH)memcpy(q->pcm,buf,count*sizeof(int16_t));
    atomic_store(&bus.head,h+1);
#ifdef ESP_PLATFORM
    xTaskNotifyGive(worker);
#else
    work(q);atomic_store(&bus.tail,h+1);
#endif
    return count?count:1;
}
