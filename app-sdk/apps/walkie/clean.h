/* SPDX-License-Identifier: GPL-3.0-only
 * Speaker only. Keep the discriminator, carrier and tone detectors raw.
 * 16 ms sine windows overlap by half, so unity gain reconstructs the input.
 * Groups of four bins avoid isolated musical tones between words. */
#include "lap_fft.h"
#include "star_dsp.h"
#include <math.h>
enum { NR_N=256, NR_H=128, NR_BANDS=16 };
static lap_fft_t nr_fft;
static bool reduction=true;
static struct {
    float window[NR_N];
    float noise[NR_BANDS], gain[NR_BANDS], overlap[NR_H];
    int16_t input[NR_N], delayed[NR_H];
    unsigned pos,frames;
    bool lr;
    float reference,raw,clean,base,wide;
    float output_peak;
    int16_t align[NR_N];
    unsigned at,count,before,after,low_in,low_out;
} nr;

static void nr_start(bool sx,int tone) {
    if(nr_fft.n!=NR_N) lap_fft_init(&nr_fft,NR_N);
    memset(&nr,0,sizeof nr);
    nr.lr=!sx;
    for(int i=0;i<NR_N;i++) nr.window[i]=sinf(3.14159265f*i/NR_N);
    /* Seed from quiet-carrier measurements. SX slope reception has a
       higher low-band floor with tone modulation. Track each call anew. */
    float rms=sx?(tone?660.f:340.f):390.f;
    nr.base=rms*rms;
    nr.wide=.28f;
    for(int b=0;b<NR_BANDS;b++) {
        float weight=b==0?.06f:b==1?.27f:b==2?.15f:b<5?.09f:.032f;
        nr.noise[b]=rms*rms*weight;
        nr.gain[b]=.10f;
    }
    nr.reference=-200;
}
static float nr_ramp(float x) {
    return x<=0?0:x>=1?1:x*x*(3-2*x);
}
/* LR discriminator noise pulses can exceed the quiet floor for several
   windows. Their energy is spread across many bins. Keep weak voiced
   harmonics, loud unvoiced sounds and sharp attacks independently. */
static float lr_window_gain(const float *re,const float *im,float power,float peak) {
    float a=0,b=0,c=0,sum=1;
    for(int i=4;i<56;i++) {
        float p=re[i]*re[i]+im[i]*im[i];
        sum+=p;
        if(p>a) {c=b;b=a;a=p;}
        else if(p>b) {c=b;b=p;}
        else if(p>c) c=p;
    }
    float voiced=nr_ramp(((a+b+c)/sum-.39f)/.30f);
    float loud=nr_ramp((power/nr.base-4.0f)/5.0f);
    float sharp=nr_ramp((peak*peak/(power+1)-14.f)/10.f)*nr_ramp((peak-2100)/1600);
    float keep=1-(1-voiced)*(1-loud)*(1-sharp);
    return .065f+.935f*keep;
}
static void nr_frame(void) {
    float *re=nr_fft.re,*im=nr_fft.im;
    float energy=0,peak=0;
    for(int i=0;i<NR_N;i++) {
        re[i]=nr.input[i]*nr.window[i];im[i]=0;
        energy+=re[i]*re[i];
        if(fabsf(re[i])>peak) peak=fabsf(re[i]);
    }
    /* A quiet carrier can still have a few strong, moving bins. Ease
       them down together. A transient opens the current window. */
    float power=energy*(2.f/NR_N);
    float loud=(power/nr.base-1.35f)/3.5f;
    loud=loud<0?0:loud>1?1:loud;
    float wide=.28f+.72f*loud;
    lap_fft_run(&nr_fft,re,im);
    if(nr.lr) {
        wide=lr_window_gain(re,im,power,peak);
        nr.wide+=(wide-nr.wide)*(wide>nr.wide?1.f:.48f);
    } else nr.wide+=(wide-nr.wide)*(wide>nr.wide?1.f:.17f);
    for(int b=0;b<NR_BANDS;b++) {
        float p=0;
        for(int k=b*4;k<b*4+4;k++) p+=re[k]*re[k]+im[k]*im[k];
        p*=4.f/(NR_N*NR_N);
        float noise=nr.noise[b];
        /* Follow a quieter floor quickly. A syllable must not set the
           noise estimate for the next one. */
        float ratio=p/(noise+1.f);
        if(ratio<3.5f) {
            float rate=nr.frames<10?.12f:p<noise?.032f:.016f;
            nr.noise[b]+=rate*(p-noise);
        }
        float open=(ratio-1.5f)/5.f;
        open=open<0?0:open>1?1:open;
        float target=.10f+.90f*open*open*(3-2*open);
        /* Fast opening for clicks and consonants, slower closing. */
        nr.gain[b]+=(target-nr.gain[b])*(target>nr.gain[b]?.94f:.23f);
    }
    nr.frames++;
    for(int k=0;k<=NR_H;k++) {
        float g=0;
        if(k>=4 && k<56) {
            int b=k/4;
            float blend=(k%4)*.25f;
            g=nr.gain[b]+blend*(nr.gain[b+1]-nr.gain[b]);
            if(k==4) g*=.30f;
            if(k>47) g*=(56-k)/9.f;
        }
        re[k]*=g;im[k]*=-g;
        if(k && k!=NR_H) {re[NR_N-k]=re[k];im[NR_N-k]=-im[k];}
    }
    lap_fft_run(&nr_fft,re,im);
    float wide_gain=nr.wide;
    for(int i=0;i<NR_H;i++) {
        /* Scale each window before overlap-add to smooth gain changes. */
        float v=nr.overlap[i]+wide_gain*re[i]*nr.window[i]/NR_N;
        /* Spectral reconstruction can overshoot the incoming PCM peaks. */
        nr.delayed[i]=(int16_t)star_voice_limit(v,31750.f,&nr.output_peak);
        nr.overlap[i]=wide_gain*re[i+NR_H]*nr.window[i+NR_H]/NR_N;
        nr.input[i]=nr.input[i+NR_H];
    }
}
static void nr_process(int16_t *p,int n,float db,bool good) {
    /* One block may straddle unkeying. Drop the buffered tail on loss
       before demodulated noise can reach the live speaker ring. */
    float loss_floor=nr.lr?nr.reference-16:-106.f;
    if(level && (!good || db<loss_floor)) {
        memset(p,0,n*sizeof *p);
        memset(nr.input,0,sizeof nr.input);
        memset(nr.delayed,0,sizeof nr.delayed);
        memset(nr.overlap,0,sizeof nr.overlap);
        memset(nr.align,0,sizeof nr.align);
        nr.count=0;nr.raw=nr.clean=0;
        nr.pos=attack=0;
        nr.output_peak=0;
        nr.reference-=1;
        return;
    }
    if(nr.reference< -150) nr.reference=db;
    else nr.reference+=.16f*(db-nr.reference);
    if(!reduction) return;
    for(int i=0;i<n;i++) {
        int v=p[i];
        nr.input[NR_H+nr.pos]=v;
        p[i]=nr.delayed[nr.pos];
        if(++nr.pos==NR_H) {nr.pos=0;nr_frame();}
        int original=nr.align[nr.at];
        nr.align[nr.at]=v;
        nr.at=(nr.at+1)%NR_N;
        nr.raw+=(float)original*original;
        nr.clean+=(float)p[i]*p[i];
        if(++nr.count==1600) {
            nr.before=sqrtf(nr.raw/1600);
            nr.after=sqrtf(nr.clean/1600);
            if(nr.frames>20 && nr.before && (!nr.low_in || nr.low_in>nr.before)) {
                nr.low_in=nr.before;nr.low_out=nr.after;
            }
            nr.raw=nr.clean=0;nr.count=0;
        }
    }
}
