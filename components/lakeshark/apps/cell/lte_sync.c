/* SPDX-License-Identifier: GPL-3.0-or-later
 * Original implementation of 3GPP TS 36.211 6.11 PSS/SSS generation.
 * Deliberately conservative: 3 individually matched SSS observations with
 * 5 ms timing and alternating half-frame identities. Never a CSS verdict.
 */
#include "lte_sync.h"
#include "lte_fft.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>
#define N 512
#define STEP (N-127)
#define PEAKS 64
#ifndef LTE_SYNC_SEARCH_SAMPLES
#define LTE_SYNC_SEARCH_SAMPLES 10240
#endif
#ifndef LTE_SYNC_LOOK_PEAKS
#define LTE_SYNC_LOOK_PEAKS 8
#endif
#define SEARCH_BLOCKS ((LTE_SYNC_SEARCH_SAMPLES+STEP-1)/STEP)
#define TAU 6.2831853071795864769f
#define AT128 (w->tw+3*N/4)             /* the table for 128 points is the tail of the one for 512 */
typedef lte_cx cx;
typedef struct {float score;int pos,nid2,fo;} peak_t;
typedef struct {
    cx tw[LTE_FFT_TABLE(N)],b[N],ref[N],pss[3][62],td[3][128];
    cx p[128],s[128],h[62],sm[62],eq[62];
    /* The same input blocks serve all 51 PSS/CFO templates. Keeping these
     * transforms also preserves the original template/peak traversal order. */
    cx input_fft[SEARCH_BLOCKS][N];
    float input_energy[SEARCH_BLOCKS][STEP];
    int8_t sss[3][336][62];
    peak_t peaks[PEAKS],seeds[PEAKS];int count;
    int counts[504],pairs[504],last[504],half_last[504];
    int frame_start;
    lte_sync_set_t set;
} workspace_t;
static cx mul(cx a,cx b){return (cx){a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
static cx conjx(cx a){return (cx){a.r,-a.i};}
static float power(cx a){return a.r*a.r+a.i*a.i;}
static cx cis(float a){return (cx){cosf(a),sinf(a)};}
/* Scrambled in, in order out, over n: what one symbol of a template needs. */
static void to_time(cx *x,int n,const cx *tw)
{
    lte_fft_inverse(x,n,tw);
    for(int i=0;i<n;i++){x[i].r/=n;x[i].i/=n;}
}
static void primary(workspace_t *w)
{
    lte_fft_table(w->tw,N);
    const int roots[3]={25,29,34};
    for(int j=0;j<3;j++) {
        memset(w->td[j],0,sizeof(w->td[j]));
        for(int k=0;k<62;k++) {
            int m=k<31?k*(k+1):(k+1)*(k+2);
            w->pss[j][k]=cis(-TAU*.5f*roots[j]*m/63);
            w->td[j][lte_fft_at(128,k<31?97+k:k-30)]=w->pss[j][k];
        }
        to_time(w->td[j],128,AT128);
    }
}
static void sequences(workspace_t *w)
{
    primary(w);
    int s[31]={0,0,0,0,1},c[31]={0,0,0,0,1},z[31]={0,0,0,0,1};
    for(int n=0;n<26;n++) {
        s[n+5]=(s[n]+s[n+2])&1;c[n+5]=(c[n]+c[n+3])&1;
        z[n+5]=(z[n]+z[n+1]+z[n+2]+z[n+4])&1;
    }
    for(int n=0;n<31;n++){s[n]=1-2*s[n];c[n]=1-2*c[n];z[n]=1-2*z[n];}
    for(int j=0;j<3;j++)for(int id=0;id<168;id++) {
        int qp=id/30,q=(id+qp*(qp+1)/2)/30,mp=id+q*(q+1)/2;
        int m0=mp%31,m1=(m0+mp/31+1)%31;
        for(int half=0;half<2;half++)for(int n=0;n<31;n++) {
            int a=half?m1:m0,b=half?m0:m1;
            w->sss[j][2*id+half][2*n]=s[(n+a)%31]*c[(n+j)%31];
            w->sss[j][2*id+half][2*n+1]=s[(n+b)%31]*c[(n+j+3)%31]*z[(n+a%8)%31];
        }
    }
}
static void peak(workspace_t *w,float score,int pos,int nid2,int fo)
{
    if(score<.12f || pos<140)return;
    int weakest=0;
    for(int i=0;i<w->count;i++) {
        int delta=w->peaks[i].pos-pos;
        if(w->peaks[i].nid2==nid2 && delta>-40 && delta<40) {
            if(w->peaks[i].score<score)w->peaks[i]=(peak_t){score,pos,nid2,fo};
            return;
        }
        if(w->peaks[i].score<w->peaks[weakest].score)weakest=i;
    }
    if(w->count<PEAKS)weakest=w->count++;
    else if(w->peaks[weakest].score>=score)return;
    w->peaks[weakest]=(peak_t){score,pos,nid2,fo};
}
static void extract(workspace_t *w,const uint8_t *iq,int pos,int fo,cx *out)
{
    cx phase={1,0},step=cis(-TAU*fo/1920000);
    for(int n=0;n<128;n++) {
        cx x={(float)iq[2*(pos+n)]-127.5f,(float)iq[2*(pos+n)+1]-127.5f};
        out[n]=mul(x,phase);phase=mul(phase,step);
    }
    lte_fft_forward(out,128,AT128);
}
/* Remember a cell that has three consistent SSS observations. Later events
 * for the same PCI carry more pairs, so they replace; a full table drops the
 * weakest. */
static void remember(workspace_t *w,const lte_sync_result_t *r,int frame_start)
{
    lte_sync_set_t *s=&w->set;
    int slot=-1;
    for(int i=0;i<s->count;i++) if(s->cell[i].r.pci==r->pci){slot=i;break;}
    if(slot<0) {
        if(s->count<LTE_SYNC_MAX_CELLS) slot=s->count++;
        else {
            slot=0;
            for(int i=1;i<s->count;i++) if(s->cell[i].r.pairs<s->cell[slot].r.pairs) slot=i;
            if(s->cell[slot].r.pairs>r->pairs) return;
        }
    }
    s->cell[slot].r=*r;s->cell[slot].frame_start=frame_start;
}
/* The SSS beside one PSS peak, over +-2 samples and +-2.5 kHz. It must beat
 * every competing cell sequence; a maximum alone is not evidence. */
typedef struct { int pci,half,pos,fo; float score; } match_t;
static bool match(workspace_t *w,const uint8_t *iq,size_t samples,const peak_t *peak,int gap,const uint8_t *bins,match_t *out,
                  lte_sync_yield_fn yield,void *arg)
{
    const peak_t p=*peak;
    float best=0,best_ratio=0;int id_best=-1,pos_best=0,fo_best=0;
    for(int delta=-2;delta<=2;delta++)for(int fo=p.fo-2500;fo<=p.fo+2500;fo+=500) {
        if(fo==p.fo-2500 && yield && yield(arg))return false;
        int pos=p.pos+delta;if(pos<gap || pos+128>(int)samples)continue;
        extract(w,iq,pos,fo,w->p);extract(w,iq,pos-gap,fo,w->s);
        for(int k=0;k<62;k++)w->h[k]=mul(w->p[bins[k]],conjx(w->pss[p.nid2][k]));
        float energy=0;
        for(int k=0;k<62;k++) {
            cx sum={0,0};for(int d=-2;d<=2;d++){int m=k+d;if(m<0)m=0;if(m>61)m=61;sum.r+=w->h[m].r;sum.i+=w->h[m].i;}
            sum.r*=.2f;sum.i*=.2f;
            w->eq[k]=mul(w->s[bins[k]],conjx(sum));energy+=power(w->eq[k]);
        }
        float first=0,second=0;int winner=-1;
        for(int id=0;id<336;id++) {
            cx sum={0,0};for(int k=0;k<62;k++){sum.r+=w->eq[k].r*w->sss[p.nid2][id][k];sum.i+=w->eq[k].i*w->sss[p.nid2][id][k];}
            float v=power(sum);if(v>first){second=first;first=v;winner=id;}else if(v>second)second=v;
        }
        float score=first/(62*energy+1e-9f);
        if(score>best){best=score;best_ratio=first/(second+1e-9f);id_best=winner;pos_best=pos;fo_best=fo;}
    }
    if(!(best>.3f && best_ratio>2 && id_best>=0))return false;
    *out=(match_t){3*(id_best/2)+p.nid2,id_best&1,pos_best,fo_best,best};
    return true;
}
/* The strongest places a PSS could be in the first `samples`, every root and
 * frequency step. False when stopped. */
static bool primary_peaks(workspace_t *w,const uint8_t *iq,size_t search_samples,int fo_centre,int fo_span,lte_sync_yield_fn yield,void *arg)
{
    size_t block=0;
    for(size_t off=0;off+128<=search_samples;off+=STEP,block++) {
        cx *input=w->input_fft[block];
        memset(input,0,sizeof(w->input_fft[block]));
        int available=(int)(search_samples-off);if(available>N)available=N;
        float energy=0;
        for(int n=0;n<available;n++) {
            input[n]=(cx){(float)iq[2*(off+n)]-127.5f,(float)iq[2*(off+n)+1]-127.5f};
            if(n<128)energy+=power(input[n]);
        }
        int count=available-127;
        for(int n=0;n<count;n++) {
            w->input_energy[block][n]=energy;
            if(n+128<available)energy+=power(input[n+128])-power(input[n]);
        }
        lte_fft_forward(input,N,w->tw);
        if(yield && yield(arg))return false;
    }
    for(int j=0;j<3;j++)for(int fo=fo_centre-fo_span;fo<=fo_centre+fo_span;fo+=5000) {
        memset(w->ref,0,sizeof(w->ref));
        for(int n=0;n<128;n++)w->ref[127-n]=conjx(mul(w->td[j][n],cis(TAU*fo*n/1920000)));
        lte_fft_forward(w->ref,N,w->tw);
        block=0;
        for(size_t off=0;off+128<=search_samples;off+=STEP,block++) {
            int available=(int)(search_samples-off);if(available>N)available=N;
            int count=available-127;
            for(int n=0;n<N;n++)w->b[n]=mul(w->input_fft[block][n],w->ref[n]);
            to_time(w->b,N,w->tw);
            for(int n=0;n<count;n++)peak(w,power(w->b[n+127])/(w->input_energy[block][n]*(62.f/128)+1e-9f),(int)off+n,j,fo);
            if(yield && yield(arg))return false;
        }
    }
    return true;
}
static void sync_bins(uint8_t *bins){for(int k=0;k<62;k++)bins[k]=(uint8_t)lte_fft_at(128,k<31?97+k:k-30);}
int lte_sync_look(const uint8_t *iq,size_t samples,void *memory,lte_sync_seen_t *out,int max,
                  lte_sync_yield_fn yield,void *arg,unsigned duplex,int fo_centre,int fo_span)
{
    if(!iq || !memory || !out || max<1 || samples<280 || fo_span<0 || fo_span>80000 || fo_centre<-80000 || fo_centre>80000)return 0;
    workspace_t *w=memory;memset(w,0,sizeof(*w));w->frame_start=-1;sequences(w);
    if(samples>LTE_SYNC_SEARCH_SAMPLES)samples=LTE_SYNC_SEARCH_SAMPLES;
    if(!primary_peaks(w,iq,samples,fo_centre,fo_span,yield,arg))return 0;
    /* A symbol that is there is among the best few, and each one costs. */
    for(int i=1;i<w->count;i++) {peak_t p=w->peaks[i];int k=i;while(k && w->peaks[k-1].score<p.score){w->peaks[k]=w->peaks[k-1];k--;}w->peaks[k]=p;}
    if(w->count>LTE_SYNC_LOOK_PEAKS)w->count=LTE_SYNC_LOOK_PEAKS;
    uint8_t bins[62];sync_bins(bins);
    int n=0;
    for(int tdd=0;tdd<2;tdd++) {
        if(!(duplex&(tdd?LTE_SYNC_TDD:LTE_SYNC_FDD)))continue;
        for(int i=0;i<w->count;i++) {
            match_t m;
            if(yield && yield(arg))return 0;
            if(!match(w,iq,samples,&w->peaks[i],tdd?412:137,bins,&m,yield,arg))continue;
            /* Despread adjacent SSS tones before measuring power. A fractional
               sample delay rotates the tones across the band and can cancel
               a sum over all 62. Adjacent pairs have the same phase step,
               except across the unused DC bin. Uncorrelated noise averages
               out. Full scale at this FFT size is 128 * 127.5 per tone. */
            extract(w,iq,m.pos-(tdd?412:137),m.fo,w->s);
            const int8_t *seq=w->sss[m.pci%3][2*(m.pci/3)+m.half];
            cx sum={0,0};
            for(int k=1;k<62;k++){
                if(k==31)continue;
                cx pair=mul(w->s[bins[k]],conjx(w->s[bins[k-1]]));
                int sign=seq[k]*seq[k-1];
                sum.r+=sign*pair.r;
                sum.i+=sign*pair.i;
            }
            const float full=128*127.5f;
            const float dbfs=10*log10f(fmaxf(sqrtf(power(sum))/(60*full*full),1e-20f));
            const lte_sync_seen_t s={m.pci,m.half,m.pos-(tdd?2204:832)-9600*m.half,m.fo,w->peaks[i].score,m.score,tdd,dbfs};
            int k=0;
            while(k<n && (out[k].pci!=s.pci || out[k].tdd!=s.tdd))k++;
            if(k<n){if(out[k].sss_score<s.sss_score)out[k]=s;}
            else if(n<max)out[n++]=s;
        }
    }
    return n;
}
unsigned lte_sync_look_peaks(const void *workspace)
{
    const workspace_t *w=workspace;
    return (unsigned)w->count;
}
size_t lte_sync_workspace_size(void){return sizeof(workspace_t);}
int lte_sync_frame_start(const void *memory)
{
    return memory?((const workspace_t *)memory)->frame_start:-1;
}
static bool find(const uint8_t *iq,size_t samples,void *memory,lte_sync_result_t *out,
                 lte_sync_set_t *set,lte_sync_yield_fn yield,void *arg,int fo_centre,int fo_span,unsigned duplex)
{
    if(memory)((workspace_t *)memory)->frame_start=-1;
    if(set)set->count=0;
    if(!out)return false;
    memset(out,0,sizeof(*out));out->pci=-1;
    if(!iq || !memory || !(duplex&(LTE_SYNC_FDD|LTE_SYNC_TDD)) || samples<28800 || samples>153600 || fo_span<0 || fo_span>40000 ||
       fo_centre<-40000 || fo_centre>40000)return false;
    workspace_t *w=memory;memset(w,0,sizeof(*w));w->frame_start=-1;sequences(w);
    /* Overlap-save matched filtering, 128-sample useful OFDM symbol.
     * Search the oscillator error in 5 kHz steps: +/-40 kHz when it is not
     * known, a narrow window around the expected offset once it is. */
    /* One full half-frame plus boundary margin locates timing candidates.
     * Check their repetitions against the remaining IQ, rather than doing
     * every expensive frequency search again for each identical occasion. */
    /* The PC build searches the full capture: USB recordings can contain
     * timing discontinuities before a later, usable continuous segment. */
    const size_t search_samples=samples<LTE_SYNC_SEARCH_SAMPLES?samples:LTE_SYNC_SEARCH_SAMPLES;
    if(!primary_peaks(w,iq,search_samples,fo_centre,fo_span,yield,arg))return false;
    int seed_count=w->count;
    memcpy(w->seeds,w->peaks,sizeof(w->seeds));w->count=0;
    for(int i=0;i<seed_count;i++) {
        peak_t p=w->seeds[i];
        for(int pos=p.pos%9600;pos+128<=(int)samples;pos+=9600) {
            if(pos<140)continue;
            cx sum={0,0},phase={1,0},step=cis(-TAU*p.fo/1920000);float energy=0;
            for(int n=0;n<128;n++) {
                cx x={(float)iq[2*(pos+n)]-127.5f,(float)iq[2*(pos+n)+1]-127.5f};
                energy+=power(x);
                cx v=mul(mul(x,phase),conjx(w->td[p.nid2][n]));
                sum.r+=v.r;sum.i+=v.i;phase=mul(phase,step);
            }
            peak(w,power(sum)/(energy*(62.f/128)+1e-9f),pos,p.nid2,p.fo);
        }
        if(yield && yield(arg))return false;
    }
    /* Sort peaks in time. */
    for(int i=1;i<w->count;i++) {peak_t p=w->peaks[i];int k=i;while(k && w->peaks[k-1].pos>p.pos){w->peaks[k]=w->peaks[k-1];k--;}w->peaks[k]=p;}
    int *counts=w->counts,*pairs=w->pairs,*last=w->last,*half_last=w->half_last;
    for(int tdd=0;tdd<2;tdd++) {
    if(!(duplex&(tdd?LTE_SYNC_TDD:LTE_SYNC_FDD)) || out->pci>=0)continue;
    /* SSS is the symbol before PSS on an FDD cell. On a TDD one it closes
     * subframe 0 (or 5), and PSS is the third symbol of the next. */
    uint8_t bins[62];sync_bins(bins);
    const int gap=tdd?412:137,pss_at=tdd?2204:832;
    memset(counts,0,sizeof(w->counts));memset(pairs,0,sizeof(w->pairs));
    for(int pi=0;pi<w->count;pi++) {
        const peak_t p=w->peaks[pi];match_t m;
        if(match(w,iq,samples,&p,gap,bins,&m,yield,arg)) {
            const int pci=m.pci,half=m.half,pos_best=m.pos;
            int dt=pos_best-last[pci],n=(dt+4800)/9600;
            if(counts[pci] && n>0 && abs(dt-n*9600)<=5+n*2 && (half^half_last[pci])==(n&1))pairs[pci]++;
            counts[pci]++;last[pci]=pos_best;half_last[pci]=half;
            if(pairs[pci]>=2) {
                lte_sync_result_t r={pci,counts[pci],pairs[pci],m.fo,p.score,m.score,tdd};
                int frame=(pos_best-pss_at-half*9600)%19200;
                if(frame<0)frame+=19200;
                remember(w,&r,frame);
                if(pairs[pci]>=out->pairs){*out=r;w->frame_start=frame;}
            }
        }
        if(yield && yield(arg)){memset(out,0,sizeof(*out));out->pci=-1;w->frame_start=-1;return false;}
    }
    }
    if(set) {
        *set=w->set;
        /* Strongest first: most repeated pairs, then the better SSS match. */
        for(int i=1;i<set->count;i++) {
            lte_sync_cell_t c=set->cell[i];int k=i;
            while(k && (set->cell[k-1].r.pairs<c.r.pairs ||
                        (set->cell[k-1].r.pairs==c.r.pairs && set->cell[k-1].r.sss_score<c.r.sss_score))) {set->cell[k]=set->cell[k-1];k--;}
            set->cell[k]=c;
        }
    }
    return out->pci>=0;
}
bool lte_sync_find(const uint8_t *iq,size_t samples,void *memory,
                   lte_sync_result_t *out,lte_sync_yield_fn yield,void *arg)
{
    return find(iq,samples,memory,out,NULL,yield,arg,0,40000,LTE_SYNC_FDD);
}
bool lte_sync_find_cells(const uint8_t *iq,size_t samples,void *memory,lte_sync_set_t *set,
                         lte_sync_yield_fn yield,void *arg,int fo_centre,int fo_span)
{
    lte_sync_result_t best;
    if(!set)return false;
    return find(iq,samples,memory,&best,set,yield,arg,fo_centre,fo_span,LTE_SYNC_FDD);
}
bool lte_sync_find_duplex(const uint8_t *iq,size_t samples,void *memory,lte_sync_result_t *out,
                          lte_sync_yield_fn yield,void *arg,unsigned duplex)
{
    return find(iq,samples,memory,out,NULL,yield,arg,0,40000,duplex);
}

/* --- timing from every half frame together --- */
#define HALF 9600
#define SETS 3                  /* frequency steps searched in one go */
#define Z_MIN 9.f
typedef struct {
    workspace_t w;              /* tables, transforms */
    float energy[STEP];
    float sum[3*SETS][HALF];
} timing_t;
size_t lte_sync_timing_workspace_size(void){return sizeof(timing_t);}
static bool accumulate(timing_t *t,const uint8_t *iq,size_t samples,const int *fo,int sets,lte_sync_yield_fn yield,void *arg)
{
    workspace_t *w=&t->w;
    /* One reference spectrum a template, kept where the peak search keeps its
     * input blocks. */
    for(int k=0;k<3*sets;k++) {
        cx *ref=w->input_fft[k];
        memset(ref,0,sizeof(w->input_fft[0]));
        for(int n=0;n<128;n++)ref[127-n]=conjx(mul(w->td[k/sets][n],cis(TAU*fo[k%sets]*n/1920000)));
        lte_fft_forward(ref,N,w->tw);
    }
    memset(t->sum,0,sizeof(t->sum));
    size_t off=0;
    for(;off+N<=samples;off+=STEP) {
        float energy=0;
        for(int n=0;n<N;n++) {
            w->ref[n]=(cx){(float)iq[2*(off+n)]-127.5f,(float)iq[2*(off+n)+1]-127.5f};
            if(n<128)energy+=power(w->ref[n]);
        }
        for(int n=0;n<STEP;n++) {
            t->energy[n]=(1.f/N/N)/(energy*(62.f/128)+1e-3f);  /* the transform back is not scaled */
            if(n+128<N)energy+=power(w->ref[n+128])-power(w->ref[n]);
        }
        lte_fft_forward(w->ref,N,w->tw);
        const int at=(int)(off%HALF),before=HALF-at<STEP?HALF-at:STEP;
        for(int k=0;k<3*sets;k++) {
            const cx *ref=w->input_fft[k];
            for(int n=0;n<N;n++)w->b[n]=mul(w->ref[n],ref[n]);
            lte_fft_inverse(w->b,N,w->tw);
            float *sum=t->sum[k];
            for(int n=0;n<before;n++)sum[at+n]+=power(w->b[n+127])*t->energy[n];
            for(int n=before;n<STEP;n++)sum[n-before]+=power(w->b[n+127])*t->energy[n];
        }
        if(yield && yield(arg))return false;
    }
    /* The last half frame may be short: a mean, not a sum. */
    for(int k=0;k<3*sets;k++)for(int n=0;n<HALF;n++)
        t->sum[k][n]/=(float)(off/HALF+(n<(int)(off%HALF)));
    return true;
}
int lte_sync_timings(const uint8_t *iq,size_t samples,void *memory,lte_sync_timing_t *out,int max,
                     lte_sync_yield_fn yield,void *arg,int fo_centre,int fo_span)
{
    _Static_assert(3*SETS<=SEARCH_BLOCKS,"a place for every template");
    if(!iq || !memory || !out || max<1 || samples<28800 || samples>153600 || fo_span<0 || fo_span>40000 ||
       fo_centre<-40000 || fo_centre>40000)return 0;
    timing_t *t=memory;primary(&t->w);
    for(int reach=0,count=0;;reach+=2) {
        /* 0 and +-5 kHz, then two more steps on both sides, and so on. */
        int fo[2][SETS],sets[2]={0,0};
        if(!reach) {
            fo[0][sets[0]++]=fo_centre;
            if(fo_span>=5000){fo[0][sets[0]++]=fo_centre-5000;fo[0][sets[0]++]=fo_centre+5000;}
        } else for(int n=0;n<2;n++) {
            int step=5000*(reach+n);
            if(step<=fo_span){fo[0][sets[0]++]=fo_centre-step;fo[1][sets[1]++]=fo_centre+step;}
        }
        if(!sets[0])return 0;
        for(int side=0;side<2 && sets[side];side++) {
            if(!accumulate(t,iq,samples,fo[side],sets[side],yield,arg))return 0;
            for(;count<max;) {
                lte_sync_timing_t best={0,0,0,0};
                for(int k=0;k<3*sets[side];k++) {
                    /* In rows, so that single precision keeps the digits. */
                    float mean=0,square=0,top=0;int at=0;
                    const float *v=t->sum[k];
                    for(int from=0;from<HALF;from+=96) {
                        float a=0,b=0;
                        for(int n=from;n<from+96;n++){float x=v[n];a+=x;b+=x*x;if(x>top){top=x;at=n;}}
                        mean+=a;square+=b;
                    }
                    mean/=HALF;
                    float spread=sqrtf(fmaxf(square/HALF-mean*mean,0));
                    float z=spread>0?(top-mean)/spread:0;
                    if(z>best.z)best=(lte_sync_timing_t){at,k/sets[side],fo[side][k%sets[side]],z};
                }
                if(best.z<Z_MIN)break;
                out[count++]=best;
                /* Its other roots, frequency steps and echoes are not cells. */
                for(int k=0;k<3*sets[side];k++)for(int d=-140;d<=140;d++)t->sum[k][(best.pos+d+HALF)%HALF]=0;
            }
            if(count)return count;
        }
    }
}
