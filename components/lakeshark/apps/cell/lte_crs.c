/* SPDX-License-Identifier: GPL-3.0-or-later
 * Original implementation from TS 36.211 6.10.1 and 7.2. No heap, no globals. */
#include "lte_crs.h"
#include "lte_fft.h"
#include <math.h>
#include <string.h>

#define TAU 6.2831853071795864769f
#define FRAMES 8
#define KINDS 16                /* (subframe, symbol) pairs in a frame */
#define MOVING_HZ 350.f
#define TONES 12                /* of each port, in the middle 72 subcarriers */
typedef lte_cx cx;
typedef struct {
    cx tw[LTE_FFT_TABLE(128)],fft[128];
    uint8_t bin[72];            /* where the middle subcarriers come out */
    cx grid[FRAMES][KINDS][72];
    cx h[72];
    cx pair[KINDS][6][TONES-1]; /* neighbouring tones multiplied, over all frames */
    uint32_t base,basis[8][16]; /* what each four bits of a seed add */
    float energy[6];            /* all pilot-tone power, by first tone */
    float score[504];
} workspace_t;
/* These subframes always carry reference signals; the others may be given
 * over to broadcast television. */
static const uint8_t subframe[4]={0,4,5,9},symbol[4]={0,4,7,11};

static cx mul(cx a,cx b){return (cx){a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
static cx by_conj(cx a,cx b){return (cx){a.r*b.r+a.i*b.i,a.i*b.r-a.r*b.i};}
static cx cis(float a){return (cx){cosf(a),sinf(a)};}
static float power(cx a){return a.r*a.r+a.i*a.i;}

size_t lte_crs_workspace_size(void){return sizeof(workspace_t);}

/* The 24 bits every pilot row needs sit at one place in the sequence, and the
 * seed enters it linearly: one window for each seed bit covers them all. */
static uint32_t window(uint32_t x,bool second)
{
    uint32_t out=0;
    for(int n=0;n<1600+208+24;n++) {
        if(n>=1600+208)out=(out<<1)|(x&1);
        unsigned b=second?(x^(x>>1)^(x>>2)^(x>>3))&1:(x^(x>>3))&1;
        x=(x>>1)|(b<<30);
    }
    return out;
}
static uint32_t row(const workspace_t *w,int pci,int kind)
{
    int l=symbol[kind%4],slot=2*subframe[kind/4]+l/7;
    uint32_t seed=((uint32_t)(7*(slot+1)+l%7+1)*(uint32_t)(2*pci+1)<<10)+(uint32_t)(2*pci+1),bits=w->base;
    for(int n=0;n<8;n++)bits^=w->basis[n][seed>>4*n&15];
    return bits;
}
/* The received tone times the conjugate of what was sent there. */
static cx seen(cx x,uint32_t bits,int m)
{
    unsigned two=bits>>(22-2*m)&3;
    cx p={two&2?-.70710678f:.70710678f,two&1?-.70710678f:.70710678f};
    return by_conj(x,p);
}
static int shift(int pci,int port,int kind){return (pci+3*((port+kind)&1))%6;}
static void transform(workspace_t *w,const uint8_t *iq,int start,int cfo,cx *out)
{
    cx phase=cis(-TAU*(float)fmod((double)cfo*start/1920000.0,1.)),step=cis(-TAU*cfo/1920000);
    for(int n=0;n<128;n++) {
        cx x={(float)iq[2*(start+n)]-127.5f,(float)iq[2*(start+n)+1]-127.5f};
        w->fft[n]=mul(x,phase);phase=mul(phase,step);
    }
    lte_fft_forward(w->fft,128,w->tw);
    for(int sc=0;sc<72;sc++)out[sc]=w->fft[w->bin[sc]];
}
/* What every identity shares: each tone times the one six before it, summed
 * over the frames, and the power by first tone. */
static void survey(workspace_t *w,int frames)
{
    memset(w->energy,0,sizeof(w->energy));
    memset(w->pair,0,sizeof(w->pair));
    for(int f=0;f<frames;f++)for(int k=0;k<KINDS;k++) {
        const cx *g=w->grid[f][k];
        for(int s=0;s<6;s++) {
            float all=power(g[s]);
            for(int m=1;m<TONES;m++) {
                cx a=g[6*m+s],v=by_conj(a,g[6*m-6+s]);
                w->pair[k][s][m-1].r+=v.r;w->pair[k][s][m-1].i+=v.i;
                all+=power(a);
            }
            w->energy[(s+3*(k&1))%6]+=all;
        }
    }
}
/* Neighbouring pilots agree in phase when they are this cell's, whatever the
 * delay: the sum of their products, against the power on those tones. */
static cx agreement(const workspace_t *w,int pci)
{
    cx sum={0,0};
    for(int k=0;k<KINDS;k++) {
        uint32_t bits=row(w,pci,k);
        const cx *a=w->pair[k][shift(pci,0,k)],*b=w->pair[k][shift(pci,1,k)];
        for(int m=1;m<TONES;m++) {
            if(m==TONES/2)continue;     /* the empty middle carrier is between them */
            /* Two pilots are quarter turns apart: 0, 1, 3, 2 by their bits. */
            const unsigned now=bits>>(22-2*m)&3,was=bits>>(24-2*m)&3;
            float r=a[m-1].r+b[m-1].r,i=a[m-1].i+b[m-1].i;
            switch(((now^now>>1)-(was^was>>1))&3) {
            case 0:sum.r+=r;sum.i+=i;break;
            case 1:sum.r-=i;sum.i+=r;break;
            case 2:sum.r-=r;sum.i-=i;break;
            default:sum.r+=i;sum.i-=r;
            }
        }
    }
    return sum;
}
/* The cell's frequency error, and which way its delay leans. Pilots six tones
 * apart leave the delay open by a sixth of a symbol, and with it the turn over
 * four symbols (whose pilots sit three tones over) by half a cycle. Half a
 * millisecond repeats the tones exactly: only one of the two readings agrees
 * with it, or with the frequency of the cells already found. */
static float frequency(const workspace_t *w,int pci,int frames,float *slope,const float *common)
{
    cx near={0,0},far={0,0};
    for(int k=0;k<KINDS;k+=2)for(int port=0;port<2;port++) {
        int a=shift(pci,port,k),b=shift(pci,port,k+1);
        uint32_t x=row(w,pci,k),y=row(w,pci,k+1),z=k%4?0:row(w,pci,k+2);
        for(int f=0;f<frames;f++)for(int m=0;m<TONES;m++) {
            cx now=seen(w->grid[f][k][6*m+a],x,m);
            int other=b>a?m:m+1;
            for(int n=other-1;n<=other;n++)if(n>=0 && n<TONES) {
                int gap=6*n+b-6*m-a;
                cx t=mul(by_conj(seen(w->grid[f][k+1][6*n+b],y,n),now),cis(-*slope*gap));
                near.r+=t.r;near.i+=t.i;
            }
            if(k%4)continue;
            cx t=by_conj(seen(w->grid[f][k+2][6*m+a],z,m),now);
            far.r+=t.r;far.i+=t.i;
        }
    }
    float best=0,least=INFINITY,fine=atan2f(far.i,far.r)/TAU*2000;
    bool other=false;
    for(int half=0;half<2;half++) {
        float coarse=(atan2f(near.i,near.r)/TAU-.5f*half)*(1920000.f/548);
        if(coarse<-1752)coarse+=3504;
        if(common)coarse+=3504*roundf((*common-coarse)/3504);
        float hz=fine+2000*roundf(((common?*common:coarse)-fine)/2000),miss=fabsf(hz-coarse);
        if(miss<least){least=miss;best=hz;other=half;}
    }
    if(other)*slope+=*slope>0?-TAU/6:TAU/6;
    return best;
}
/* Takes the cell out: its channel, smoothed over nearby pilots of one half
 * millisecond, times what it sent. */
static void remove_cell(workspace_t *w,int pci,int frames,float slope,float hz)
{
    enum{REACH=15};
    float turn=TAU*hz*548/1920000;              /* between the two symbols used */
    for(int port=0;port<2;port++)for(int f=0;f<frames;f++)for(int k0=0;k0<KINDS;k0+=2) {
        bool heard[72]={false};
        memset(w->h,0,sizeof(w->h));
        for(int n=0;n<2;n++) {
            int at=shift(pci,port,k0+n);uint32_t bits=row(w,pci,k0+n);
            for(int m=0;m<TONES;m++) {
                int c=6*m+at;
                w->h[c]=mul(seen(w->grid[f][k0+n][c],bits,m),cis(-slope*c-turn*n));heard[c]=true;
            }
        }
        for(int n=0;n<2;n++) {
            int at=shift(pci,port,k0+n);uint32_t bits=row(w,pci,k0+n);
            for(int m=0;m<TONES;m++) {
                int c=6*m+at;cx sum={0,0};float total=0;
                for(int d=-REACH+1;d<REACH;d++) {
                    if(c+d<0 || c+d>=72 || !heard[c+d])continue;
                    float g=(float)(REACH-(d<0?-d:d));
                    sum.r+=g*w->h[c+d].r;sum.i+=g*w->h[c+d].i;total+=g;
                }
                sum.r/=total;sum.i/=total;
                cx sent=seen((cx){1,0},bits,m);sent.i=-sent.i;
                cx back=mul(mul(sum,cis(slope*c+turn*n)),sent);
                w->grid[f][k0+n][c].r-=back.r;w->grid[f][k0+n][c].i-=back.i;
            }
        }
    }
}
/* The grid of up to `most` whole frames; returns how many, -1 when stopped. */
static int load(workspace_t *w,const uint8_t *iq,size_t samples,int frame_start,int cfo,int most,lte_sync_yield_fn yield,void *arg)
{
    int frames=0;
    for(;frames<most;frames++) {
        int start=frame_start+19200*frames;
        if((size_t)(start+19200)>samples)break;
        for(int k=0;k<KINDS;k++) {
            /* Two samples into the cyclic prefix, for a small timing error. */
            int l=symbol[k%4],at=start+1920*subframe[k/4]+960*(l/7)+8+137*(l%7);
            transform(w,iq,at,cfo,w->grid[frames][k]);
        }
        if(yield && yield(arg))return -1;
    }
    survey(w,frames);
    return frames;
}
/* The identity the pilots agree with best, out of those not in `out` yet.
 * -1 when stopped. */
static int strongest(const workspace_t *w,const lte_cell_found_t *out,int count,float *share,cx *phase,
                     lte_sync_yield_fn yield,void *arg)
{
    int best=0;*share=0;
    for(int pci=0;pci<504;pci++) {
        if(pci%16==0 && yield && yield(arg))return -1;
        bool known=false;
        for(int n=0;n<count;n++)known|=out[n].pci==pci;
        if(known)continue;
        cx sum=agreement(w,pci);
        /* Each port has its own tones. 10 products come from 12 pilots. */
        float all=w->energy[pci%6]+w->energy[(pci+3)%6],size=sqrtf(power(sum))*1.2f/(all+1e-9f);
        if(size>*share){*share=size;best=pci;*phase=sum;}
    }
    return best;
}
/* What a cell found on another one's timing measures on its own. */
static void measure_cell(const workspace_t *w,int frames,lte_cell_found_t *c)
{
    float all=w->energy[c->pci%6]+w->energy[(c->pci+3)%6];
    float share=sqrtf(power(agreement(w,c->pci)))*1.2f/(all+1e-9f);
    if(share>.999f)share=.999f;
    if(share<1e-4f)share=1e-4f;
    c->share=share;c->sinr_db=10*log10f(share/(1-share));
    c->level_dbfs=10*log10f(share*all/(float)(frames*KINDS*2*TONES)/(128*127.5f*128*127.5f)+1e-20f);
}
/* Noise alone averages 1/sqrt(320 frames). The same pilots come in every
 * frame, so what is left of a stronger cell does not average down with more
 * of them: the fixed part is for that. */
static float least(int frames){return .10f+.16f/sqrtf((float)frames);}
static void tables(workspace_t *w)
{
    memset(w,0,sizeof(*w));
    lte_fft_table(w->tw,128);
    for(int sc=0;sc<72;sc++)w->bin[sc]=(uint8_t)lte_fft_at(128,sc<36?92+sc:sc-35);
    w->base=window(1,false);
    for(int b=0;b<31;b++) {
        uint32_t one=window(1u<<b,true);
        for(int v=0;v<16;v++)if(v>>(b&3)&1)w->basis[b/4][v]^=one;
    }
}
static int scan(workspace_t *w,const uint8_t *iq,size_t samples,int frame_start,int cfo_hz,
                lte_cell_found_t *out,int max,lte_sync_yield_fn yield,void *arg)
{
    int frames=load(w,iq,samples,frame_start,cfo_hz,FRAMES,yield,arg);
    if(frames<1)return 0;
    float common=0;
    int count=0;bool settled=false;
    while(count<max) {
        float top;cx phase={0,0};
        int best=strongest(w,out,count,&top,&phase,yield,arg);
        if(best<0)return 0;
        if(top<least(frames))break;
        float slope=atan2f(phase.i,phase.r)/6,hz=frequency(w,best,frames,&slope,count?&common:NULL);
        /* How much later this cell's frame starts. The transform already
         * opens two samples early. */
        int late=(int)lroundf(-slope*128/TAU)-2;
        if(!count && !settled && (late<-1 || late>1 || hz<-600 || hz>600)) {
            /* Measure again on the strongest cell's own timing and frequency. */
            settled=true;
            frame_start=(frame_start+late+19200)%19200;cfo_hz+=(int)lroundf(hz);
            frames=load(w,iq,samples,frame_start,cfo_hz,FRAMES,yield,arg);
            if(frames<1)return 0;
            continue;
        }
        /* Every tower keeps its frequency to a few hertz, so all of them are
         * off by what this receiver is off, give or take the Doppler shift.
         * What does not agree is left over from a stronger cell. */
        if(!count)common=hz;
        else if(fabsf(hz-common)>MOVING_HZ)break;
        lte_cell_found_t *c=&out[count++];
        c->pci=best;c->frame_start=(frame_start+(late>1 || late<-1?late:0)+19200)%19200;
        c->cfo_hz=cfo_hz+(int)lroundf(hz);
        remove_cell(w,best,frames,slope,hz);
        survey(w,frames);
    }
    /* Shares and levels come from the capture as it was, on each cell's own
     * timing: more than a cyclic prefix off, a cell looks weaker than it is. */
    for(int pass=0,at=-1;pass<count;pass++) {
        for(int n=0;n<count;n++) {
            if(n<pass || (n>pass && out[n].frame_start!=out[pass].frame_start))continue;
            bool done=false;
            for(int k=0;k<pass;k++)done|=out[k].frame_start==out[n].frame_start;
            if(done)continue;
            if(at!=out[n].frame_start) {
                at=out[n].frame_start;
                frames=load(w,iq,samples,at,cfo_hz,FRAMES,yield,arg);
                if(frames<1)return 0;
            }
            measure_cell(w,frames,&out[n]);
        }
    }
    return count;
}
int lte_crs_scan(const uint8_t *iq,size_t samples,int frame_start,int cfo_hz,void *memory,
                 lte_cell_found_t *out,int max,lte_sync_yield_fn yield,void *arg)
{
    if(!iq || !memory || !out || max<1 || samples<28800 || samples>153600 ||
       frame_start<0 || frame_start>=19200 || cfo_hz<-50000 || cfo_hz>50000)return 0;
    tables(memory);
    return scan(memory,iq,samples,frame_start,cfo_hz,out,max,yield,arg);
}
size_t lte_cells_workspace_size(void)
{
    size_t a=lte_sync_timing_workspace_size(),b=sizeof(workspace_t);
    return a>b?a:b;
}
int lte_cells_find(const uint8_t *iq,size_t samples,void *memory,lte_cell_found_t *out,int max,
                   lte_sync_yield_fn yield,void *arg,int fo_centre,int fo_span)
{
    if(!iq || !memory || !out || max<1 || samples<38400)return 0;
    if(max>LTE_CELLS_MAX)max=LTE_CELLS_MAX;
    lte_sync_timing_t at[LTE_SYNC_MAX_TIMINGS];
    int timings=lte_sync_timings(iq,samples,memory,at,LTE_SYNC_MAX_TIMINGS,yield,arg,fo_centre,fo_span),count=0;
    workspace_t *w=memory;
    if(timings)tables(w);
    for(int n=0;n<timings && count<max;n++) {
        /* The symbol is in both halves of a frame: which one it was shows in
         * two frames, or in all of them for a weak cell. */
        int start[2];float top[2];
        for(int half=0;half<2;half++)start[half]=((at[n].pos-832-half*9600)%19200+19200)%19200;
        for(int most=2;;most=FRAMES) {
            for(int half=0;half<2;half++) {
                int frames=load(w,iq,samples,start[half],at[n].fo,most,yield,arg);
                cx phase;
                if(frames<0)return 0;
                top[half]=0;
                if(frames && strongest(w,NULL,0,&top[half],&phase,yield,arg)<0)return 0;
                if(top[half]<least(frames?frames:1))top[half]=0;
            }
            if(top[0]>0 || top[1]>0 || most==FRAMES)break;
        }
        if(top[0]<=0 && top[1]<=0)continue;
        lte_cell_found_t here[LTE_CELLS_MAX];
        int found=scan(w,iq,samples,start[top[1]>top[0]],at[n].fo,here,LTE_CELLS_MAX,yield,arg);
        if(yield && yield(arg))return 0;
        for(int i=0;i<found && count<max;i++) {
            /* One frequency error for all of them, as within one timing. */
            bool skip=count && fabsf((float)(here[i].cfo_hz-out[0].cfo_hz))>MOVING_HZ;
            for(int k=0;k<count;k++)skip|=out[k].pci==here[i].pci;
            if(!skip)out[count++]=here[i];
        }
    }
    for(int i=1;i<count;i++) {
        lte_cell_found_t c=out[i];int k=i;
        while(k && out[k-1].level_dbfs<c.level_dbfs){out[k]=out[k-1];k--;}
        out[k]=c;
    }
    return count;
}
