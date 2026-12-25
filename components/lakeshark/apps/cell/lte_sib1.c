/* SPDX-License-Identifier: GPL-3.0-or-later
 * Original implementation of the downlink path to SIB1: TS 36.211 6.3-6.10,
 * TS 36.212 5.1/5.3, TS 36.213 7.1 and TS 36.331. No heap, no global state.
 */
#include "lte_sib1.h"
#include "lte_code.h"
#include "lte_fft.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TAU 6.2831853071795864769
#define MAX_SC 1200
#define MAX_FFT 4096
#define SYMBOLS 14
#define SI_RNTI 0xffffu
typedef lte_cx cx;
typedef struct { uint16_t k; uint8_t l; } reg_t;
typedef struct {
    int pci,n_rb,sc,ports,phich_extended,phich_resource;
    bool tdd;
    uint32_t rate;
    int window,fft;                         /* samples per symbol, transform size */
    cx tw[LTE_FFT_TABLE(MAX_FFT)],chirp[MAX_FFT],kernel[MAX_FFT],buf[MAX_FFT],post[MAX_SC+1];
    cx grid[SYMBOLS][MAX_SC];               /* subframe 5, one occasion */
    cx h[4][MAX_SC],raw[MAX_SC];
    float hits[MAX_SC],weight[MAX_SC],err[MAX_SC];
    cx crs[4][4][2*MAX_SC/12];              /* [port][its CRS symbol] */
    bool seen[MAX_SC];                      /* inside the received band */
    reg_t reg[16*100];uint16_t order[16*100];
    uint8_t taken[4][MAX_SC];
    uint8_t scramble[2*12*14*3];
    uint16_t map[LTE_TURBO_MAP],tail[3*LTE_TAIL_BITS];
    float coded[LTE_TAIL_BITS][3],llr[576];
    uint8_t bits[LTE_TAIL_BITS];
    lte_tail_t viterbi;
    lte_turbo_t turbo;
} workspace_t;

static cx add(cx a,cx b){return (cx){a.r+b.r,a.i+b.i};}
static cx sub(cx a,cx b){return (cx){a.r-b.r,a.i-b.i};}
static cx mul(cx a,cx b){return (cx){a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
static cx cj(cx a){return (cx){a.r,-a.i};}
static cx scale(cx a,float b){return (cx){a.r*b,a.i*b};}
static cx cis(double a){return (cx){(float)cos(a),(float)sin(a)};}
static float power(cx a){return a.r*a.r+a.i*a.i;}

/* ---- message ---- */
typedef struct { const uint8_t *p; size_t left,at; bool bad; } reader_t;
static unsigned take(reader_t *r,int count)
{
    unsigned v=0;
    while(count--) {
        if(!r->left){r->bad=true;return 0;}
        v=(v<<1)|((r->p[r->at/8]>>(7-r->at%8))&1);r->at++;r->left--;
    }
    return v;
}
static unsigned limited(reader_t *r,int bits,unsigned last)
{
    unsigned v=take(r,bits);
    if(v>last)r->bad=true;
    return v;
}
static bool parse(reader_t *r,lte_sib1_t *s)
{
    if(take(r,1) || !take(r,1))return false;    /* c1: systemInformationBlockType1 */
    bool p_max=take(r,1);s->tdd=take(r,1);take(r,1);
    bool csg_identity=take(r,1);
    s->plmns=(int)limited(r,3,LTE_SIB1_PLMNS-1)+1;
    for(int n=0;n<s->plmns && !r->bad;n++) {
        lte_plmn_t *p=&s->plmn[n];
        if(take(r,1))for(int d=0;d<3;d++)p->mcc=(uint16_t)(p->mcc*10+limited(r,4,9));
        else if(n)p->mcc=p[-1].mcc;
        else return false;                      /* the first one has to say */
        p->mnc_digits=(uint8_t)(2+take(r,1));
        for(int d=0;d<p->mnc_digits;d++)p->mnc=(uint16_t)(p->mnc*10+limited(r,4,9));
        p->reserved=!take(r,1);
    }
    if(r->bad)return false;
    s->tac=(uint16_t)take(r,16);s->cell_id=take(r,28);
    s->barred=!take(r,1);s->intra_freq_reselection=!take(r,1);s->csg=take(r,1);
    if(csg_identity)take(r,27);
    bool offset=take(r,1);
    s->q_rxlevmin_dbm=2*((int)limited(r,6,48)-70);
    if(offset)take(r,3);
    if(p_max)take(r,6);
    s->band=(int)take(r,6)+1;
    s->schedules=(int)take(r,5)+1;s->sib_mask=1u<<2;
    for(int n=0;n<s->schedules && !r->bad;n++) {
        limited(r,3,6);
        for(int m=(int)take(r,5);m>0 && !r->bad;m--) {
            unsigned type;
            if(!take(r,1))type=3+take(r,4);
            else if(!take(r,1))type=19+take(r,6);
            else return false;
            if(type<32)s->sib_mask|=1u<<type;
        }
    }
    s->tdd_config=s->tdd_special=-1;
    if(s->tdd){s->tdd_config=(int)limited(r,3,6);s->tdd_special=(int)limited(r,4,8);}
    static const uint8_t window[7]={1,2,5,10,15,20,40};
    unsigned w=limited(r,3,6);
    s->value_tag=(int)take(r,5);
    if(r->bad)return false;
    s->si_window_ms=window[w];
    return true;
}
bool lte_sib1_parse(const uint8_t *message,size_t bytes,lte_sib1_t *out)
{
    if(!out)return false;
    memset(out,0,sizeof(*out));
    if(!message || bytes>4096)return false;
    reader_t r={message,bytes*8,0,false};
    if(parse(&r,out))return true;
    memset(out,0,sizeof(*out));
    return false;
}
int lte_sib1_operators(const lte_sib1_t *info,char *text,size_t size)
{
    if(!text || !size)return 0;
    text[0]=0;
    int shown=0;size_t used=0;
    for(;info && shown<info->plmns;shown++) {
        const lte_plmn_t *p=&info->plmn[shown];
        char one[12];
        int n=snprintf(one,sizeof(one),"%s%03u-%0*u",shown?" ":"",p->mcc%1000u,p->mnc_digits==3?3:2,p->mnc%1000u);
        if(used+(size_t)n>=size)break;
        memcpy(text+used,one,(size_t)n+1);used+=(size_t)n;
    }
    return shown;
}

/* ---- resource grid ---- */
/* The receiver's rate is rarely a multiple of 15 kHz, so each symbol goes
 * through a chirp-z transform: it lands on the subcarriers at any rate,
 * without a resampler. The window is short of 1/15000 s by under one sample,
 * which costs about -36 dB of leakage: far below what QPSK needs. */
/* e^(j 2 pi at / whole) for 0 <= at < whole. The remainder is exact, so single
 * precision is enough here: the P4 does double sines in software, and there
 * are thousands of these for every cell. */
static cx part(int64_t at,int64_t whole)
{
    float a=(float)TAU*((float)at/(float)whole);
    return (cx){cosf(a),sinf(a)};
}
/* e^(j pi 15000 i^2 / rate), exact however large i is. */
static cx chirp(const workspace_t *w,int64_t i)
{
    int64_t period=2*(int64_t)w->rate;
    return part((i*i%period)*15000%period,period);
}
static void prepare_transform(workspace_t *w)
{
    int outputs=w->sc+1;
    w->window=(int)(w->rate/15000);
    w->fft=256;while(w->fft<w->window+outputs-1)w->fft*=2;
    lte_fft_table(w->tw,w->fft);
    for(int n=0;n<w->window;n++)
        w->chirp[n]=mul(cj(chirp(w,n)),part((int64_t)(w->sc/2)*n*15000%w->rate,w->rate));
    memset(w->kernel,0,sizeof(w->kernel));
    for(int n=0;n<outputs;n++)w->kernel[n]=chirp(w,n);
    for(int n=1;n<w->window;n++)w->kernel[w->fft-n]=chirp(w,n);
    lte_fft_forward(w->kernel,w->fft,w->tw);
    for(int n=0;n<outputs;n++)w->post[n]=cj(chirp(w,n));
}
/* One symbol whose window should open at `at` input samples. */
static void transform(workspace_t *w,const uint8_t *iq,double at,int cfo,cx *out)
{
    int64_t start=(int64_t)ceil(at);
    cx phase=cis(-TAU*fmod((double)cfo*(double)start/w->rate,1.)),step=cis(-TAU*cfo/w->rate);
    for(int n=0;n<w->window;n++) {
        cx x={(float)iq[2*(start+n)]-127.5f,(float)iq[2*(start+n)+1]-127.5f};
        w->buf[n]=mul(mul(x,phase),w->chirp[n]);phase=mul(phase,step);
    }
    memset(w->buf+w->window,0,(size_t)(w->fft-w->window)*sizeof(cx));
    lte_fft_forward(w->buf,w->fft,w->tw);
    for(int n=0;n<w->fft;n++)w->buf[n]=mul(w->buf[n],w->kernel[n]);
    lte_fft_inverse(w->buf,w->fft,w->tw);
    float gain=1.f/(float)w->fft;
    double late=((double)start-at)*15000./w->rate;
    cx turn=cis(TAU*late*(w->sc/2)),turn_step=cis(-TAU*late);
    for(int n=0,k=0;n<=w->sc;n++) {
        if(n!=w->sc/2)out[k++]=scale(mul(mul(w->buf[n],w->post[n]),turn),gain);
        turn=mul(turn,turn_step);
    }
}

/* ---- reference signals and channel ---- */
static int crs_symbol(int port,int n){return port<2?(int[]){0,4,7,11}[n]:(n?8:1);}
static int crs_shift(int pci,int port,int n){return (3*((n+port)&1)+pci)%6;}
static void prepare_crs(workspace_t *w)
{
    for(int port=0;port<w->ports;port++)for(int n=0;n<(port<2?4:2);n++) {
        int symbol=crs_symbol(port,n),slot=10+symbol/7,l=symbol%7;
        lte_gold(((uint32_t)(7*(slot+1)+l+1)*(uint32_t)(2*w->pci+1)<<10)+(uint32_t)(2*w->pci+1),
                 (uint32_t)(2*(110-w->n_rb)),w->scramble,4*w->n_rb);
        for(int m=0;m<2*w->n_rb;m++)
            w->crs[port][n][m]=(cx){(1-2*w->scramble[2*m])*.70710678f,(1-2*w->scramble[2*m+1])*.70710678f};
    }
}
static cx pilot(const workspace_t *w,int port,int n,int m)
{
    return mul(w->grid[crs_symbol(port,n)][6*m+crs_shift(w->pci,port,n)],cj(w->crs[port][n][m]));
}
/* Takes the common delay and frequency error out of the grid, then holds the
 * channel constant over the millisecond. False when nothing was received. */
static bool estimate(workspace_t *w)
{
    cx slope={0,0},turn={0,0};
    int tones=2*w->n_rb;
    for(int port=0;port<w->ports && port<2;port++)for(int n=0;n<4;n++) {
        int shift=crs_shift(w->pci,port,n);
        for(int m=1;m<tones;m++)if(m!=w->n_rb && w->seen[6*m+shift] && w->seen[6*m-6+shift])
            slope=add(slope,mul(pilot(w,port,n,m),cj(pilot(w,port,n,m-1))));
        if(n<2)for(int m=0;m<tones;m++)if(w->seen[6*m+shift])
            turn=add(turn,mul(pilot(w,port,n+2,m),cj(pilot(w,port,n,m))));
    }
    if(!isfinite(slope.r) || power(slope)<=0)return false;
    float delay=atan2f(slope.i,slope.r)/6,drift=atan2f(turn.i,turn.r)/7;
    cx step=cis(-delay);
    for(int l=0;l<SYMBOLS;l++) {
        cx p=cis(-drift*l);
        for(int k=0;k<w->sc;k++){w->grid[l][k]=mul(w->grid[l][k],p);p=mul(p,step);}
    }
    memset(w->err,0,sizeof(w->err));memset(w->weight,0,sizeof(w->weight));
    for(int port=0;port<w->ports;port++) {
        int count=port<2?4:2;
        memset(w->raw,0,sizeof(w->raw));memset(w->hits,0,sizeof(w->hits));
        for(int n=0;n<count;n++)for(int m=0;m<tones;m++) {
            int k=6*m+crs_shift(w->pci,port,n);
            if(w->seen[k]){w->raw[k]=add(w->raw[k],pilot(w,port,n,m));w->hits[k]++;}
        }
        for(int k=0;k<w->sc;k++) {
            enum{REACH=9};
            cx sum={0,0};float total=0;
            for(int d=-REACH+1;d<REACH;d++) {
                int at=k+d;
                if(at<0 || at>=w->sc || !w->hits[at])continue;
                float g=(float)(REACH-(d<0?-d:d));
                sum=add(sum,scale(w->raw[at],g));total+=g*w->hits[at];
            }
            w->h[port][k]=total>0?scale(sum,1/total):(cx){0,0};
        }
        for(int n=0;n<count;n++)for(int m=0;m<tones;m++) {
            int k=6*m+crs_shift(w->pci,port,n);
            if(w->seen[k]){w->err[k]+=power(sub(pilot(w,port,n,m),w->h[port][k]));w->weight[k]++;}
        }
    }
    /* Noise as it is around each subcarrier: a receiver filter's skirt and
     * what folds in over the edge make the outer ones worse. */
    enum{SPAN=30};
    float sum=0,number=0;
    for(int k=0;k<w->sc && k<SPAN;k++){sum+=w->err[k];number+=w->weight[k];}
    for(int k=0;k<w->sc;k++) {
        if(k+SPAN<w->sc){sum+=w->err[k+SPAN];number+=w->weight[k+SPAN];}
        w->raw[k].r=w->seen[k] && number>0?number/(fmaxf(sum,0)+1e-6f*number+1e-9f):0;
        if(k>=SPAN){sum-=w->err[k-SPAN];number-=w->weight[k-SPAN];}
    }
    for(int k=0;k<w->sc;k++)w->weight[k]=w->raw[k].r;
    return true;
}
/* Soft QPSK bits from the resource elements of one transmit-diversity block
 * (TS 36.211 6.3.4.3): two of them, or one at a time on a one-port cell.
 * `pair` picks the antenna pair on a four-port cell. */
static void soft(const workspace_t *w,int l0,int k0,int l1,int k1,int pair,float *out)
{
    cx r0=scale(w->grid[l0][k0],w->weight[k0]),r1=scale(w->grid[l1][k1],w->weight[k1]),d0,d1;
    if(w->ports==1){d0=mul(cj(w->h[0][k0]),r0);d1=mul(cj(w->h[0][k1]),r1);}
    else {
        int a=w->ports==4?pair:0,b=w->ports==4?pair+2:1;
        d0=add(mul(cj(w->h[a][k0]),r0),mul(w->h[b][k1],cj(r1)));
        d1=sub(mul(cj(w->h[a][k1]),r1),mul(w->h[b][k0],cj(r0)));
    }
    out[0]=d0.r;out[1]=d0.i;out[2]=d1.r;out[3]=d1.i;
}
static bool reference(const workspace_t *w,int l,int k)
{
    int s=l%7;
    if(s==0 || s==4)return w->ports==1?k%6==crs_shift(w->pci,0,l==4 || l==11):k%3==w->pci%3;
    return s==1 && w->ports==4 && k%3==w->pci%3;
}

/* ---- control region ---- */
/* The four data elements of a resource element group, as eight soft bits. */
static void group_soft(const workspace_t *w,reg_t g,float *out)
{
    int at[4],n=0;
    bool pilots=g.l==0 || (g.l==1 && w->ports==4);
    for(int k=g.k;n<4;k++)if(!pilots || k%3!=w->pci%3)at[n++]=k;
    soft(w,g.l,at[0],g.l,at[1],0,out);
    soft(w,g.l,at[2],g.l,at[3],1,out+4);
}
static int format_group(const workspace_t *w,int i){return (6*(w->pci%(2*w->n_rb))+6*(i*w->n_rb/2))%w->sc;}
static void format_scores(workspace_t *w,float score[3])
{
    lte_gold((uint32_t)(6*(2*w->pci+1)<<9)+(uint32_t)w->pci,0,w->scramble,32);
    score[0]=score[1]=score[2]=0;
    for(int i=0;i<4;i++) {
        float bits[8];
        group_soft(w,(reg_t){(uint16_t)format_group(w,i),0},bits);
        for(int b=0;b<8;b++) {
            int n=8*i+b;float v=w->scramble[n]?-bits[b]:bits[b];
            /* The three codewords are 011, 101 and 110 repeated. */
            for(int c=0;c<3;c++)score[c]+=n%3==c?v:-v;
        }
    }
}
static int groups_in(const workspace_t *w,int l){return w->n_rb*(l==0 || (l==1 && w->ports==4)?2:3);}
/* Marks PHICH, which the MIB sizes (TS 36.211 6.9), `times` over: once on an
 * FDD cell, none to twice on a TDD one. PCFICH is marked before and after. */
static void reserve_phich(workspace_t *w,int times)
{
    int fixed[4];
    for(int i=0;i<4;i++)fixed[i]=format_group(w,i);
    memset(w->taken,0,sizeof(w->taken));
    for(int i=0;i<4;i++)w->taken[0][fixed[i]]=1;
    static const uint8_t sixths[4]={1,3,6,12};
    int groups=times*((sixths[w->phich_resource]*w->n_rb+47)/48);
    int free_groups[3];
    for(int l=0;l<3;l++)free_groups[l]=groups_in(w,l)-(l?0:4);
    /* Position among symbol 0's groups that PCFICH left. */
    uint16_t *first=w->order;int n=0;
    for(int k=0;k<w->sc;k+=6)if(!w->taken[0][k])first[n++]=(uint16_t)k;
    for(int m=0;m<groups;m++)for(int i=0;i<3;i++) {
        int l=w->phich_extended?i:0,size=free_groups[l];
        int at=(w->pci*size/free_groups[0]+m+i*size/3)%size;
        w->taken[l][l==0?first[at]:at*(l==1 && w->ports==4?6:4)]=1;
    }
}
/* Control-channel groups in transmission order; returns how many. */
static int control_map(workspace_t *w,int symbols)
{
    static const uint8_t column[32]={1,17,9,25,5,21,13,29,3,19,11,27,7,23,15,31,0,16,8,24,4,20,12,28,2,18,10,26,6,22,14,30};
    int count=0;
    for(int k=0;k<w->sc;k++)for(int l=0;l<symbols;l++) {
        int size=l==0 || (l==1 && w->ports==4)?6:4;
        if(k%size==0 && !w->taken[l][k])w->reg[count++]=(reg_t){(uint16_t)k,(uint8_t)l};
    }
    int rows=(count+31)/32,dummy=32*rows-count,n=0;
    for(int c=0;c<32;c++)for(int row=0;row<rows;row++) {
        int from=32*row+column[c]-dummy;
        if(from>=0)w->order[from]=(uint16_t)((n+++count-w->pci%count)%count);
    }
    return count;
}
typedef struct { int start,length,rv,mcs,column; bool distributed,wide_gap; } grant_t;
static int riv_bits(int rb){int n=0;while((1<<n)<rb*(rb+1)/2)n++;return n;}
static int dci_bits(int rb,bool tdd)
{
    int n=(tdd?18:15)+riv_bits(rb);
    /* Sizes the standard pads by one to keep them unambiguous. */
    static const uint8_t bad[]={12,14,16,20,24,26,32,40,44,56};
    for(size_t i=0;i<sizeof(bad);i++)if(n==bad[i])return n+1;
    return n;
}
static unsigned field(const uint8_t **bits,int count){unsigned v=0;while(count--)v=(v<<1)|*(*bits)++;return v;}
static bool read_grant(const uint8_t *b,int rb,bool tdd,grant_t *g)
{
    if(!field(&b,1))return false;               /* format 0 */
    g->distributed=field(&b,1);
    int riv=(int)field(&b,riv_bits(rb));
    g->length=riv/rb+1;g->start=riv%rb;
    if(g->start+g->length>rb){g->length=rb-g->length+2;g->start=rb-1-g->start;}
    if(g->length<1 || g->start<0 || g->start+g->length>rb)return false;
    g->mcs=(int)field(&b,5);field(&b,tdd?4:3);
    g->wide_gap=!field(&b,1);                   /* the gap, on SI grants */
    g->rv=(int)field(&b,2);field(&b,1);g->column=(int)field(&b,1);
    return g->mcs<=26;
}

/* ---- shared channel ---- */
/* Physical block of a distributed virtual one (TS 36.211 6.2.3.2). */
static int distributed_block(int rb,bool wide,int n,int slot)
{
    int gap=rb<=10?(rb+1)/2:rb==11?4:rb<=19?8:rb<=26?12:rb<=44?18:rb<=63?27:rb<=79?32:48;
    if(rb>=50 && !wide)gap=rb<=63?9:16;
    int total=rb<50 || wide?2*(gap<rb-gap?gap:rb-gap):rb/(2*gap)*2*gap;
    int unit=rb<50 || wide?total:2*gap;
    if(n>=total)return -1;
    int p=rb<=10?1:rb<=26?2:rb<=63?3:4;
    int rows=(unit+4*p-1)/(4*p)*p,null=4*rows-unit,v=n%unit,base=unit*(n/unit),at;
    if(null && v>=unit-null)at=2*rows*(v%2)+v/2-rows+(v%2?0:null/2);
    else at=rows*(v%4)+v/4-(null && v%4>=2?null/2:0);
    if(slot)at=(at+unit/2)%unit;
    return at+base+(at<unit/2?0:gap-unit/2);
}
static const uint16_t block_size[2][27]={
    {32,56,72,104,120,144,176,224,256,296,328,376,440,488,552,600,632,696,776,840,904,1000,1064,1128,1192,1256,1480},
    {56,88,144,176,208,224,256,328,392,456,504,584,680,744,840,904,968,1064,1160,1288,1384,1480,1608,1736,1800,1864,2216}};
/* Adds one transmission to the soft buffer. */
static bool collect(workspace_t *w,const grant_t *g,int control)
{
    static const int batch=(int)(sizeof(w->scramble));
    int size=lte_turbo_map(block_size[g->column][g->mcs]+24,w->map);
    int at=size/96*(24*g->rv+2),bit=0,held=0,l_of[4],k_of[4],pair=0;
    uint32_t seed=(SI_RNTI<<14)+(5u<<9)+(uint32_t)w->pci;
    for(int l=control;l<SYMBOLS;l++) {
        /* Sorted by frequency: a distributed block's place is not in order. */
        bool used[100]={false};
        for(int n=0;n<g->length;n++) {
            int b=g->distributed?distributed_block(w->n_rb,g->wide_gap,g->start+n,l/7):g->start+n;
            if(b<0 || b>=w->n_rb)return false;
            used[b]=true;
        }
        for(int k=0;k<w->sc;k++) {
            if(!used[k/12]){k+=11;continue;}
            if(reference(w,l,k) || ((w->tdd?l==13:l==5 || l==6) && k>=w->sc/2-36 && k<w->sc/2+36))continue;
            l_of[held]=l;k_of[held++]=k;
            if(held<2)continue;
            float v[4];
            soft(w,l_of[0],k_of[0],l_of[1],k_of[1],pair,v);
            held=0;pair^=1;
            for(int i=0;i<4;i++,bit++) {
                if(bit%batch==0)lte_gold(seed,(uint32_t)bit,w->scramble,batch);
                while(w->map[at]==0xffff)at=(at+1)%size;
                int to=w->map[at];at=(at+1)%size;
                w->turbo.d[to%3][to/3]+=w->scramble[bit%batch]?-v[i]:v[i];
            }
        }
    }
    return bit>0;
}

size_t lte_sib1_workspace_size(void){return sizeof(workspace_t);}

typedef struct { lte_sync_yield_fn call; void *arg; bool stopped; } stop_t;
static bool stop(stop_t *s){return s->stopped || (s->call && (s->stopped=s->call(s->arg)));}

/* Looks for the grant with one reading of the control region's length. */
static bool find_grant(workspace_t *w,int control,grant_t *g,int *aggregation,stop_t *s)
{
    int count=control_map(w,control),elements=count/9,bits=dci_bits(w->n_rb,w->tdd)+16;
    lte_tail_map(bits,w->tail);
    for(int level=8;level>=4;level/=2)for(int first=0;first+level<=elements && first<16;first+=level) {
        if(stop(s))return false;
        lte_gold((5u<<9)+(uint32_t)w->pci,(uint32_t)(72*first),w->scramble,72*level);
        memset(w->coded,0,sizeof(w->coded));
        for(int q=0;q<9*level;q++) {
            float v[8];
            group_soft(w,w->reg[w->order[9*first+q]],v);
            for(int b=0;b<8;b++) {
                int n=8*q+b,to=w->tail[n%(3*bits)];
                w->coded[to/3][to%3]+=w->scramble[n]?-v[b]:v[b];
            }
        }
        if(!lte_tail_decode((const float (*)[3])w->coded,bits,.5f,w->bits,&w->viterbi))continue;
        uint32_t check=0;
        for(int n=bits-16;n<bits;n++)check=(check<<1)|w->bits[n];
        if((lte_crc(w->bits,bits-16,LTE_CRC16,16)^SI_RNTI)!=check || !read_grant(w->bits,w->n_rb,w->tdd,g))continue;
        *aggregation=level;
        return true;
    }
    return false;
}

#define MOST_COMBINED 24
static bool find(const uint8_t *iq,size_t samples,uint32_t rate,
                 const lte_sync_result_t *cell,const lte_mib_result_t *mib,double frame_start,
                 void *memory,lte_sib1_memory_t *kept,uint32_t channel,lte_sib1_result_t *out,lte_sync_yield_fn yield,void *arg)
{
    if(!out)return false;
    memset(out,0,sizeof(*out));
    if(!iq || !cell || !mib || !memory)return false;
    int pci=cell->pci,cfo_hz=cell->cfo_hz;
    if(rate<2000000 || rate>20000000 || pci<0 || pci>503 ||
       !(frame_start>=0) || frame_start>2e6 || samples>4000000 || cfo_hz<-50000 || cfo_hz>50000)return false;
    int rb=mib->n_rb,ports=mib->antenna_ports;
    if((rb!=6 && rb!=15 && rb!=25 && rb!=50 && rb!=75 && rb!=100) || (ports!=1 && ports!=2 && ports!=4) ||
       mib->phich_resource<0 || mib->phich_resource>3)return false;
    workspace_t *w=memory;memset(w,0,sizeof(*w));
    w->pci=pci;w->n_rb=rb;w->sc=12*rb;w->ports=ports;w->rate=rate;w->tdd=cell->tdd;
    w->phich_extended=mib->phich_duration;w->phich_resource=mib->phich_resource;
    for(int k=0;k<w->sc;k++) {
        int tone=k-w->sc/2;if(tone>=0)tone++;
        w->seen[k]=fabs(tone*15000.)<.49*rate;
    }
    prepare_transform(w);prepare_crs(w);
    stop_t s={yield,arg,false};
    int occasions=0,combined=0,period=-1,size=0;
    if(kept && (kept->pci!=pci || kept->channel!=channel || kept->combined>=MOST_COMBINED)) {
        memset(kept,0,sizeof(*kept));kept->pci=pci;kept->channel=channel;
    }
    if(kept && kept->bits) {
        memcpy(w->turbo.d,kept->d,sizeof(w->turbo.d));
        size=kept->bits;combined=kept->combined;
    }
    for(int frame=0;;frame++) {
        double start=frame_start+frame*(rate/100.)+5*(rate/1000.);
        if(start+rate/1000.>(double)samples)break;
        int sfn=(mib->sfn+frame-mib->first_frame+1024)%1024;
        if(sfn&1)continue;
        occasions++;
        for(int l=0;l<SYMBOLS;l++) {
            if(stop(&s))return false;
            /* Open the window inside the cyclic prefix. */
            double at=(15360*(l/7)+160+2192*(l%7)-60)/30.72e6;
            transform(w,iq,start+at*rate,cfo_hz,w->grid[l]);
        }
        if(!estimate(w))continue;
        float score[3];format_scores(w,score);
        /* The likeliest length first; the check bits settle it. */
        grant_t g={0};int cfi=0,aggregation=0;bool found=false;
        for(int turn=0;turn<3 && !found;turn++) {
            int best=0;
            for(int c=1;c<3;c++)if(score[c]>score[best])best=c;
            score[best]=-INFINITY;cfi=best+1;
            /* How often TDD repeats PHICH here depends on the up/down split,
             * which is what SIB1 is about to say: most cells send none. */
            for(int times=w->tdd?0:1;times<(w->tdd?3:2) && !found;times++) {
                reserve_phich(w,times);
                found=find_grant(w,cfi+(rb<=10),&g,&aggregation,&s);
                if(s.stopped)return false;
            }
        }
        if(!found)continue;
        int bits=block_size[g.column][g.mcs]+24;
        /* The same message goes out four times in 80 ms, differently coded. */
        if((period!=sfn/8 && !kept) || size!=bits){memset(w->turbo.d,0,sizeof(w->turbo.d));combined=0;}
        period=sfn/8;size=bits;
        if(!collect(w,&g,cfi+(rb<=10)))continue;
        combined++;
        if(kept){kept->bits=bits;kept->combined=combined;memcpy(kept->d,w->turbo.d,sizeof(kept->d));}
        if(stop(&s))return false;
        if(!lte_turbo_decode(&w->turbo,bits,8))continue;
        lte_sib1_result_t r={.sfn=sfn,.occasions=occasions,.cfi=cfi,.aggregation=aggregation,.rb_start=g.start,
            .n_prb=g.length,.tbs=bits-24,.rv=g.rv,.combined=combined,.distributed=g.distributed,.message_bytes=(bits-24)/8};
        for(int n=0;n<bits-24;n++)r.message[n/8]|=(uint8_t)(w->turbo.bits[n]<<(7-n%8));
        if(!lte_sib1_parse(r.message,(size_t)r.message_bytes,&r.info))continue;
        *out=r;
        if(kept)memset(kept,0,sizeof(*kept));
        return true;
    }
    return false;
}
bool lte_sib1_find(const uint8_t *iq,size_t samples,uint32_t rate,
                   const lte_sync_result_t *cell,const lte_mib_result_t *mib,double frame_start,
                   void *memory,lte_sib1_result_t *out,lte_sync_yield_fn yield,void *arg)
{
    return find(iq,samples,rate,cell,mib,frame_start,memory,NULL,0,out,yield,arg);
}
bool lte_sib1_find_more(const uint8_t *iq,size_t samples,uint32_t rate,
                        const lte_sync_result_t *cell,const lte_mib_result_t *mib,double frame_start,
                        void *memory,lte_sib1_memory_t *kept,uint32_t channel,lte_sib1_result_t *out,lte_sync_yield_fn yield,void *arg)
{
    return find(iq,samples,rate,cell,mib,frame_start,memory,kept,channel,out,yield,arg);
}
