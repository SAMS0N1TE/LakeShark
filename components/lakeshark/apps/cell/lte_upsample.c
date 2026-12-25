/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lte_upsample.h"
#include <math.h>
#include <stdbool.h>
#define UP 10
#define DOWN 3
#define TAPS LTE_UPSAMPLE_TAPS
#define PI 3.14159265358979f
typedef struct { float h[UP][TAPS]; } filter_t;
size_t lte_upsample_workspace_size(void){return sizeof(filter_t);}
size_t lte_upsample_count(size_t in){return in<TAPS+1?0:((in-TAPS)*UP)/DOWN;}
size_t lte_upsample_input(size_t out){return (out*DOWN+UP-1)/UP+TAPS;}
size_t lte_upsample_s8(const int8_t *input,size_t n,uint8_t *output,size_t capacity,
                       void *workspace,float *dbfs,lte_sync_yield_fn yield,void *arg)
{
    size_t count=lte_upsample_count(n);
    if(!input || !output || !workspace || !count || !capacity)return 0;
    if(count>capacity)count=capacity;
    filter_t *f=workspace;
    /* A windowed sinc at the input's own Nyquist rate: flat to the edge of the
     * chip's filter (256 kHz), down before its image (320 kHz). */
    for(int p=0;p<UP;p++) {
        float sum=0;
        for(int k=0;k<TAPS;k++) {
            const float x=(float)(k-(TAPS/2-1))-(float)p/UP;
            const float sinc=fabsf(x)<1e-6f?1.f:sinf(PI*x)/(PI*x);
            const float at=(x+TAPS/2)/TAPS;                   /* 0..1 over the window */
            const float w=at<=0 || at>=1?0:.42f-.5f*cosf(2*PI*at)+.08f*cosf(4*PI*at);
            sum+=(f->h[p][k]=sinc*w);
        }
        for(int k=0;k<TAPS;k++)f->h[p][k]/=sum;
    }
    int64_t si=0,sq=0;uint64_t energy=0;int lo_i=127,hi_i=-128,lo_q=127,hi_q=-128;
    for(size_t i=0;i<n;i++) {
        const int a=input[2*i],b=input[2*i+1];
        si+=a;sq+=b;energy+=(uint64_t)(a*a+b*b);
        if(a<lo_i)lo_i=a;
        if(a>hi_i)hi_i=a;
        if(b<lo_q)lo_q=b;
        if(b>hi_q)hi_q=b;
        if((i&4095)==0 && yield && yield(arg))return 0;
    }
    const float mi=(float)si/(float)n,mq=(float)sq/(float)n;
    const float peak=fmaxf(fmaxf((float)hi_i-mi,mi-(float)lo_i),fmaxf((float)hi_q-mq,mq-(float)lo_q));
    const float gain=90.f/fmaxf(peak,1.f);
    if(dbfs) {
        const float mean=(float)((double)energy/(double)n)-mi*mi-mq*mq;
        *dbfs=10*log10f(fmaxf(mean*gain*gain,1e-6f)/(127.5f*127.5f));
    }
    for(size_t m=0;m<count;m++) {
        const size_t at=m*DOWN,start=at/UP;
        const float *h=f->h[at%UP];
        const int8_t *x=input+2*start;
        float a=0,b=0;
        for(int k=0;k<TAPS;k++){a+=h[k]*x[2*k];b+=h[k]*x[2*k+1];}
        const int ai=(int)lroundf((a-mi)*gain+127.5f),bi=(int)lroundf((b-mq)*gain+127.5f);
        output[2*m]=(uint8_t)(ai<0?0:ai>255?255:ai);
        output[2*m+1]=(uint8_t)(bi<0?0:bi>255?255:bi);
        if((m&1023)==0 && yield && yield(arg))return 0;
    }
    return count;
}
