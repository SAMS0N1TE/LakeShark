/* SPDX-License-Identifier: GPL-3.0-or-later
 * 3GPP TS 38.211 sections 5.2, 7.3.3, 7.4 and TS 38.212
 * sections 5.3.1, 5.4.1 and 7.1. FR1 public SS/PBCH only. */
#include "nr_ssb.h"
#include "lte_fft.h"
#include <math.h>
#include <string.h>

typedef lte_cx z;
typedef struct {
    z input[7900],tw[256],fft[256],grid[4][240],ref[144];
    float soft[864],tree[1024];
    uint8_t hard[512],unfrozen[512],decoded[512];
} ssb_work_t;
size_t nr_ssb_bytes(void){return sizeof(ssb_work_t);}
static z times(z a,z b){return (z){a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
static z product(z a,z b){return times(a,(z){b.r,-b.i});}
static z unit(float a){return (z){cosf(a),sinf(a)};}
static float power(z a){return a.r*a.r+a.i*a.i;}
static void sum(z *a,z b){a->r+=b.r;a->i+=b.i;}
static int signbit_nr(unsigned bit){return 1-2*(int)(bit&1);}
typedef struct {uint32_t a,b;} gold_t;
static int next(gold_t *g)
{
    uint32_t a=g->a,b=g->b;
    g->a=(a>>1)|(((a^(a>>3))&1)<<30);
    g->b=(b>>1)|(((b^(b>>1)^(b>>2)^(b>>3))&1)<<30);
    return signbit_nr(a^b);
}
static gold_t gold(unsigned seed,unsigned skip)
{
    gold_t g={1,seed};
    for(unsigned j=0;j<1600+skip;j++)next(&g);
    return g;
}

// 512-bit mother code, 56 information positions derived from Table 5.3.1.2-1.
static const uint16_t info[56]={247,253,254,255,367,375,379,381,382,383,415,431,439,441,443,444,445,446,447,463,469,470,471,473,474,475,476,477,478,479,483,485,486,487,489,490,491,492,493,494,495,497,498,499,500,501,502,503,504,505,506,507,508,509,510,511};
static const uint8_t il[56]={0,2,3,5,7,10,11,12,14,15,18,19,21,24,26,30,31,32,1,4,6,8,13,16,20,22,25,27,33,9,17,23,28,34,29,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55};
static const uint8_t subblock[32]={0,1,2,4,3,5,6,7,8,16,9,17,10,18,11,19,12,20,13,21,14,22,15,23,24,25,26,28,27,29,30,31};
static const uint8_t order[32]={16,23,18,17,8,30,10,6,24,7,0,5,3,2,1,4,9,11,12,13,14,15,19,20,21,22,25,26,27,28,29,31};

static void decide(ssb_work_t *w,float *p,int at,int n)
{
    if(n==1){w->hard[at]=w->decoded[at]=w->unfrozen[at] && *p<0;return;}
    float *child=p+n;
    int half=n/2;
    for(int i=0;i<half;i++){
        float a=p[i],b=p[i+half];
        child[i]=copysignf(fminf(fabsf(a),fabsf(b)),a*b);
    }
    decide(w,child,at,half);
    for(int i=0;i<half;i++)child[i]=p[i+half]+(w->hard[at+i]?-p[i]:p[i]);
    decide(w,child,at+half,half);
    for(int i=0;i<half;i++)w->hard[at+i]^=w->hard[at+i+half];
}
static bool pbch(ssb_work_t *w,nr_ssb_t *out,unsigned beam)
{
    gold_t g=gold(out->pci,864*beam);
    memset(w->tree,0,sizeof(w->tree));
    for(int i=0;i<864;i++){
        int j=i%512;
        w->tree[16*subblock[j/16]+j%16]+=w->soft[i]*next(&g);
    }
    memset(w->unfrozen,0,512);
    for(int i=0;i<56;i++)w->unfrozen[info[i]]=1;
    decide(w,w->tree,0,512);
    uint8_t bits[56];
    for(int i=0;i<56;i++)bits[il[i]]=w->decoded[info[i]];
    uint32_t crc=0;
    for(int i=0;i<56;i++)crc=((crc<<1)&0xffffffu)^(((crc>>23)^bits[i])?0xb2b117u:0);
    if(crc)return false;
    unsigned v=2*bits[order[7]]+bits[order[8]];
    g=gold(out->pci,29*v);
    for(int i=0;i<32;i++)if(i!=order[7] && i!=order[8] && i!=order[10])bits[i]^=next(&g)<0;
    if(bits[order[14]] || bits[order[30]] || bits[order[31]])return false;
    out->sfn=out->mib=0;
    for(int i=0;i<10;i++)out->sfn=out->sfn*2+bits[order[i]];
    for(int i=0;i<23;i++)out->mib=out->mib*2+bits[order[i<6?i:i+9]];
    out->barred=!bits[order[29]];
    out->half=bits[order[10]];
    out->beam=beam;
    return true;
}

static bool broadcast(ssb_work_t *w,nr_ssb_t *out,lte_sync_yield_fn cancel,void *arg)
{
    // Lmax=4 includes the half frame in DM-RS. For Lmax=8 the
    // three index bits instead all select the scrambling sequence.
    unsigned pci=out->pci;
    for(unsigned index=0;index<8;index++){
        if(cancel && cancel(arg))return false;
        gold_t g=gold(2048*(index+1)*(pci/4+1)+64*(index+1)+pci%4,0);
        int count=0;
        for(int l=1;l<=3;l++){
            for(int k=0;k<240;k+=4){
                if(l==2 && k>=48 && k<192)continue;
                int pilot=k+(pci%4);
                float re=next(&g),im=next(&g);
                z h=product(w->grid[l][pilot],(z){re,im});
                for(int j=k;j<k+4;j++)if(j!=pilot){
                    z y=product(w->grid[l][j],h);
                    w->soft[count++]=y.r;w->soft[count++]=y.i;
                }
            }
        }
        if(pbch(w,out,index))return true;
        if(index>=4 && pbch(w,out,index%4) && out->half)return true;
    }
    return false;
}

static bool secondary(ssb_work_t *w,unsigned id2,nr_ssb_t *out,lte_sync_yield_fn cancel,void *arg)
{
    int a[127]={1},b[127]={1};
    for(int j=7;j<127;j++){a[j]=a[j-7]^a[j-3];b[j]=b[j-7]^b[j-6];}
    float best=0,total=0;
    for(int j=0;j<127;j++){
        w->ref[j]=product(w->grid[2][56+j],w->grid[0][56+j]);
        total+=power(w->ref[j]);
    }
    for(int id=0;id<336;id++){
        if(!(id%32) && cancel && cancel(arg))return false;
        z dot={0};
        for(int j=0;j<127;j++){
            int v=signbit_nr(a[(j+15*(id/112)+5*id2)%127]^b[(j+id%112)%127]);
            dot.r+=v*w->ref[j].r;dot.i+=v*w->ref[j].i;
        }
        if(power(dot)>best){best=power(dot);out->pci=id*3+id2;}
    }
    return best>0.20f*127*total;
}

bool nr_ssb_read(const int16_t *iq,unsigned pairs,unsigned scs,void *scratch,
                 nr_ssb_t *out,lte_sync_yield_fn cancel,void *arg)
{
    if(!iq || !scratch || !out || pairs>16380 || pairs<2 || (scs!=15 && scs!=30))return false;
    ssb_work_t *w=scratch;
    *out=(nr_ssb_t){.scs_khz=scs};
    int n=(pairs-1)*256*scs/16000;
    if(n<1080)return false;
    z dc={0};
    for(int j=0;j<n;j++){
        float at=(float)(j*16000)/(256*scs);
        int k=(int)at;
        float f=at-k;
        w->input[j]=(z){(iq[2*k]*(1-f)+iq[2*k+2]*f)/32768.f,(iq[2*k+1]*(1-f)+iq[2*k+3]*f)/32768.f};
        sum(&dc,w->input[j]);
    }
    dc.r/=-n;dc.i/=-n;
    for(int j=0;j<n;j++)sum(&w->input[j],dc);
    lte_fft_table(w->tw,256);
    int pss[127]={0,1,1,0,1,1,1};
    for(int i=7;i<127;i++)pss[i]=pss[i-3]^pss[i-7];
    int best_at=-1,id2=0;
    float best=.24f,phase=0;
    for(int id=0;id<3;id++){
        memset(w->fft,0,sizeof(w->fft));
        for(int j=0;j<127;j++)w->fft[lte_fft_at(256,(j+192)%256)].r=signbit_nr(pss[(j+43*id)%127]);
        lte_fft_inverse(w->fft,256,w->tw);
        /* Eighth-symbol correlations keep the phase step unambiguous
           over +/-60 kHz at 15 kHz spacing (20 ppm at 2.69 GHz is 53.8 kHz). */
        enum { sections=8, section=256/sections };
        float energy=0;
        for(int i=0;i<256;i++)energy+=power(w->input[i]);
        for(int at=0;at+1080<=n;at++){
            if(!(at%256) && cancel && cancel(arg))return false;
            z part[sections]={{0}};
            for(int j=0;j<256;j++)sum(&part[j/section],product(w->input[at+j],w->fft[j]));
            float score=0;
            z delta={0};
            for(int j=0;j<sections;j++){
                score+=power(part[j]);
                if(j)sum(&delta,product(part[j],part[j-1]));
            }
            score/=section*127*fmaxf(energy,1e-9f);
            if(score>best){best=score;best_at=at;id2=id;phase=atan2f(delta.i,delta.r)/section;}
            energy+=power(w->input[at+256])-power(w->input[at]);
        }
    }
    if(best_at<0)return false;
    out->cfo=(int)lroundf(phase*256*scs*1000/6.28318530718f);
    for(int l=0;l<4;l++){
        int start=best_at+((1097*l+2)/4);
        for(int j=0;j<256;j++)w->fft[j]=times(w->input[start+j],unit(-phase*j));
        lte_fft_forward(w->fft,256,w->tw);
        for(int j=0;j<240;j++)w->grid[l][j]=w->fft[lte_fft_at(256,(j+136)%256)];
    }
    for(int j=0;j<127;j++){
        int v=signbit_nr(pss[(j+43*id2)%127]);
        w->grid[0][56+j].r*=v;
        w->grid[0][56+j].i*=v;
    }
    return secondary(w,id2,out,cancel,arg) && broadcast(w,out,cancel,arg);
}
