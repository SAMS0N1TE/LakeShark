/* No radio or microphone. Exercise the module through its block interface. */
#include "lap_p25.h"
#include <math.h>
#include <stdio.h>
#undef NDEBUG
#include <assert.h>
#include "ls_test.h"
#include <stdlib.h>
int autoscan_bch_ok_flag,dsd_bch_fail_counter;
void dsd_yield(void){}
void sys_log(unsigned char color,const char *fmt,...){(void)color;(void)fmt;}
void audio_beep_request(int kind){(void)kind;}
int star_p25_io(unsigned,int,void *,int);
#define io(cmd,b,n) star_p25_io(1,LAP_P25_##cmd,b,n)
static int16_t rf[80000],pcm[256];
static int end;
static lap_p25_config_t cfg={0x293,1,1001};
static void drain(void) {
    int n;while((n=io(PULL,rf+end,256))>0)end+=n;
}
extern void star_sx_frontend(int16_t *,int,int);
static void run(int polarity,int off,int wrong,int slip) {
    lap_p25_config_t rx=cfg;rx.nac+=wrong==1;rx.tg+=wrong==2;
    if(!polarity)rx.unit|=LAP_P25_RX_FIXED_CLOCK;
    assert(io(RX,&rx,sizeof rx)>0);
    int peak=0,samples=0;
    for(int i=0;i+258<end*15625/16000;i+=240) {
        for(int j=0;j<240;j++) {
            double t=(i+j)*16000./15625;
            /* Deterministic missing and stretched synthesizer ticks. */
            if(slip && i+j>4100 && i+j<21700)t+=slip;
            int k=t;double f=t-k;
            double hz=((1-f)*rf[k]+f*rf[k+1])*2500./32767;
            if(polarity)pcm[j]=off+polarity*hz;
            else {
                /* Simulate a compressed SX edge in half-dB steps. */
                double z=hz/1800.;
                pcm[j]=100*lrint(off+10*z-1.6*z*z);
            }
        }
        if(!polarity)star_sx_frontend(pcm,240,i==0);
        assert(io(PUSH,pcm,240)==240);
        int n;
        while((n=io(PULL,pcm,256))>0) {
            samples+=n;
            for(int j=0;j<n;j++) if(abs(pcm[j])>peak)peak=abs(pcm[j]);
        }
    }
    lap_p25_stats_t s={0};
    io(STATS,&s,sizeof s);
    printf("pol %d off %d mismatch %d slip %d sync %u nid %u hdu %u ldu %u clear %u voice %u fixes %u errors %u nac %x tg %u unit %u samples %d peak %d\n",
            polarity,off,wrong,slip,s.sync,s.nid,s.hdu,s.ldu,s.clear,s.frames,s.fixed,s.errors,s.nac,s.tg,s.unit,samples,peak);
    fflush(stdout);
    if(wrong) {assert(!samples && !s.frames);if(wrong==2)assert(s.muted && s.ldu>0);}
    else assert(peak>100 && s.frames>=90 && s.tg==cfg.tg && s.unit==cfg.unit && s.nac==cfg.nac);
}
LS_CASE(clear_c4fm_voice) {
    assert(io(TX,&cfg,sizeof cfg)>0);
    assert(io(PUSH,pcm,255)<0);
    for(int j=0;j<135;j++) {
        for(int i=0;i<256;i++) pcm[i]=9000*sin(2*3.14159265*760*(j*256+i)/16000.);
        assert(io(PUSH,pcm,256)==256);drain();
    }
    io(FINISH,NULL,0);drain();
    run(1,0,0,0);run(-1,440,0,0);
    run(1,0,1,0);run(-1,600,2,0);
    run(0,-163,0,0);run(0,-188,2,0);
    run(1,580,0,2);run(1,580,0,-2);
    const char *raw=getenv("STAR_P25_SX");
    const char *capture=raw?raw:getenv("STAR_P25_HZ");
    if(capture) {
        FILE *f=fopen(capture,"rb");assert(f);
        lap_p25_config_t input=cfg;
        if(raw)input.unit|=LAP_P25_RX_FIXED_CLOCK;
        assert(io(RX,&input,sizeof input)>0);
        int first=1;
        int n;
        while((n=fread(pcm,2,240,f))>0) {
            if(raw){star_sx_frontend(pcm,n,first);first=0;}
            assert(io(PUSH,pcm,n)==n);
            while(io(PULL,pcm,256)>0){}
        }
        fclose(f);
        lap_p25_stats_t a={0};
        io(STATS,&a,sizeof a);
        printf("capture sync %u nid %u hdu %u ldu %u clear %u voice %u fixes %u errors %u nac %x tg %u unit %u\n",
            a.sync,a.nid,a.hdu,a.ldu,a.clear,a.frames,a.fixed,a.errors,a.nac,a.tg,a.unit);
    }
    io(STOP,NULL,0);

}
extern void star_card_test(void);
LS_CASE(digital_microphone_hold_and_release) { star_card_test(); }
