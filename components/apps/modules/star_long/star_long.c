/* SPDX-License-Identifier: GPL-3.0-only */
#include "star_long.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>
#define TAU 6.28318530718f
#define T (1.f/SL_RATE)
enum { SL_SPEEDS=8, SL_TAG_SPEEDS=4, SL_PASSES=3 };
static const float tag_speeds[SL_TAG_SPEEDS]={2,15,50,110},speeds[SL_SPEEDS]={1,4,9,16,28,45,75,120};   /* Hz of fading */
static uint8_t info[SL_N],kind[SL_HOP];           /* kind: 0 guard, 1 pilot, 2 data */
static uint16_t place[SL_N],pilot_at[SL_PILOTS];
static int8_t word[SL_WORD],closing[SL_OPEN][SL_WORD],known[SL_HOPS][SL_HOP],tagged[SL_TAGS][SL_HOPS][SL_PILOTS];
static uint8_t age[SL_N];                         /* 0: in the block's own group, 1: in the next */
static uint32_t rnd(uint32_t *x){*x^=*x<<13;*x^=*x>>17;*x^=*x<<5;return *x;}
static uint16_t crc16(const uint8_t *b,int n){unsigned c=0xffff;while(n--){unsigned f=(c>>15^*b++)&1;c=c<<1&0xffff;if(f)c^=0x1021;}return (uint16_t)c;}
static int heavier(const void *a,const void *b){float d=((const float*)b)[0]-((const float*)a)[0];return d>0?1:d<0?-1:0;}
static float smooth[SL_TAG_SPEEDS][SL_PILOTS][SL_PILOTS],fit[SL_TAG_SPEEDS][SL_PILOTS],alike_[SL_SPEEDS][SL_PARTS];
static void smoother(void);
static void search_init(void);
void sl_init(void){
    static float w[SL_N][2];uint32_t x=0x51a7c3d9;
    for(int i=0;i<SL_N;i++){float s=0;for(int b=0;b<10;b++)if(i>>b&1)s+=powf(2,b/4.f);w[i][0]=s+i*1e-6f;w[i][1]=i;}
    qsort(w,SL_N,sizeof w[0],heavier);memset(info,0,sizeof info);for(int i=0;i<SL_K;i++)info[(int)w[i][1]]=1;
    memset(kind,2,sizeof kind);memset(kind,0,SL_GUARD);
    for(int i=0;i<SL_PILOTS;i++){pilot_at[i]=(uint16_t)(SL_GUARD+(int)((i+.5f)*(SL_HOP-SL_GUARD)/SL_PILOTS));kind[pilot_at[i]]=1;}
    for(int h=0;h<SL_HOPS;h++)for(int n=0;n<SL_HOP;n++)known[h][n]=rnd(&x)>>16&1?1:-1;
    /* sixteen sign patterns, the best spread of many tries */
    int least=0;for(int t=0;t<400;t++){static int8_t c[SL_TAGS][SL_HOPS][SL_PILOTS];int worst=0;
        for(int a=0;a<SL_TAGS;a++)for(int h=0;h<SL_HOPS;h++)for(int i=0;i<SL_PILOTS;i++)c[a][h][i]=a&&(rnd(&x)>>16&1)?-1:1;
        for(int a=0;a<SL_TAGS;a++)for(int b=0;b<a;b++){int e=0;for(int h=0;h<SL_HOPS;h++){int v=0;for(int i=0;i<SL_PILOTS;i++)v+=c[a][h][i]*c[b][h][i];e+=v*v;}if(e>worst)worst=e;}
        if(t==0||worst<least){least=worst;memcpy(tagged,c,sizeof c);}}
    int k=0;for(int h=0;h<SL_HOPS;h++)for(int n=0;n<SL_HOP;n++)if(kind[n]==2)place[k++]=(uint16_t)(h*SL_HOP+n);
    for(int i=SL_N-1;i>0;i--){int j=rnd(&x)%(i+1);uint16_t t=place[i];place[i]=place[j];place[j]=t;}
    for(int i=0;i<SL_N;i++){int k=0;for(int n=SL_GUARD;n<place[i]%SL_HOP;n++)k+=kind[n]==2;age[i]=k&1;}
    for(int i=0;i<SL_WORD;i++)word[i]=rnd(&x)>>16&1?1:-1;
    for(int k=0;k<SL_OPEN;k++)for(int i=0;i<SL_WORD;i++)closing[k][i]=rnd(&x)>>16&1?1:-1;
    smoother();search_init();
}
static void checks(const uint8_t *u,const sl_gate_t *g,int at,uint16_t c[SL_KINDS]){
    if(!g->seal){const unsigned v=crc16(u,SL_BITS)^g->group;c[SL_VOICES]=(uint16_t)v;c[SL_LAST]=(uint16_t)(v^0x5a5au);c[SL_FIRST]=(uint16_t)(v^0xc33cu);return;}
    uint8_t m[3+SL_BYTES]={(uint8_t)(g->group>>8),(uint8_t)g->group,(uint8_t)at},t[16];
    for(int i=0;i<SL_BITS;i++)m[3+i/8]|=(uint8_t)(u[i]<<(7-i%8));
    lap_seal_mac(g->seal,m,sizeof m,t);for(int k=0;k<SL_KINDS;k++)c[k]=(uint16_t)(t[2*k]<<8|t[2*k+1]);
}
static void encode(const uint8_t *u,int8_t *code){
    uint8_t x[SL_N]={0};for(int i=0,k=0;i<SL_N;i++)if(info[i])x[i]=u[k++];
    for(int s=1;s<SL_N;s*=2)for(int i=0;i<SL_N;i+=2*s)for(int j=0;j<s;j++)x[i+j]^=x[i+j+s];
    for(int i=0;i<SL_N;i++)code[i]=x[i]?-1:1;
}
void sl_block(const uint8_t *data,const sl_gate_t *gate,int at,int what,int8_t code[SL_N]){
    uint8_t u[SL_K];uint16_t c[SL_KINDS];for(int i=0;i<SL_BITS;i++)u[i]=data[i/8]>>(7-i%8)&1;
    checks(u,gate,at,c);for(int i=0;i<SL_CRC;i++)u[SL_BITS+i]=c[what]>>(SL_CRC-1-i)&1;
    encode(u,code);
}
void sl_weave(const int8_t *before,const int8_t *now,int tag,int8_t sym[SL_HOPS][SL_HOP]){
    memcpy(sym,known,sizeof known);
    for(int h=0;h<SL_HOPS;h++)for(int i=0;i<SL_PILOTS;i++)sym[h][pilot_at[i]]*=tagged[tag&15][h][i];
    for(int i=0;i<SL_N;i++){const int8_t *c=age[i]?before:now;if(c)sym[place[i]/SL_HOP][place[i]%SL_HOP]=c[i];}
}
void sl_sync(int left,int8_t sym[SL_HOP]){
    memcpy(sym,known[0],SL_GUARD);memcpy(sym+SL_GUARD,closing[left],SL_WORD);
    for(int k=1;k<4;k++)memcpy(sym+SL_GUARD+k*SL_WORD,word,SL_WORD);
}
/* The phase wanted is a straight ramp, a quarter turn a symbol. The bits
   follow it at a slightly wider swing and turn back one bit when they are
   ahead, which also lets the centre sit anywhere between synthesizer steps. */
void sl_hop_bits(const int8_t *s,float hz,uint8_t out[SL_HOP_BYTES]){
    const float quarter=SL_BITRATE/(4.f*SL_SUB)/SL_DEV_HZ,trim=hz/SL_DEV_HZ;float want=0;
    memset(out,0,SL_HOP_BYTES);int at=0;
    for(int n=SL_GUARD;n<SL_HOP;n++)for(int k=0;k<SL_SUB;k++,at++){
        want+=(s[n]==s[n-1]?quarter:-quarter)+trim;
        if(want>=0){out[at/8]|=(uint8_t)(0x80>>at%8);want-=1;}else want+=1;}
}
/* Successive cancellation list decoder. Lists keep their own copy of the tree. */
typedef struct { float a[SL_N],m; uint8_t b[SL_N],u[SL_K]; } path_t;
static path_t store[2*SL_LIST];
/* Copy what bits after i still read: soft values whose right half is to come,
   hard sums whose right half is under way. */
static void copy_path(path_t *d,const path_t *s,int i,int k){
    d->m=s->m;memcpy(d->u,s->u,k);
    for(int t=1;t<10;t++)if(!(i>>(t-1)&1))memcpy(d->a+(1<<t),s->a+(1<<t),sizeof(float)<<t);
    for(int t=0;t<10;t++)if(i>>t&1)memcpy(d->b+(1<<t),s->b+(1<<t),1u<<t);
}
static int decode(const float *llr,uint8_t *best,const sl_gate_t *gate,int at,uint8_t *what){
    int id[SL_LIST]={0},spare[2*SL_LIST],ns=0,np=1,k=0;for(int i=2*SL_LIST-1;i>0;i--)spare[ns++]=i;
    store[0].m=0;
    for(int i=0;i<SL_N;i++){
        const int top=i?__builtin_ctz(i):10;uint8_t bit[SL_LIST]={0};
        for(int p=0;p<np;p++){path_t *q=&store[id[p]];
            if(i){const int s=1<<top;const float *A=s==SL_N/2?llr:q->a+2*s;float *o=q->a+s;const uint8_t *b=q->b+s;for(int j=0;j<s;j++)o[j]=A[j+s]+(b[j]?-A[j]:A[j]);}
            for(int t=top-1;t>=0;t--){const int s=1<<t;const float *A=s==SL_N/2?llr:q->a+2*s;float *o=q->a+s;
                for(int j=0;j<s;j++){const float x=A[j],y=A[j+s],m=fminf(fabsf(x),fabsf(y));o[j]=(x<0)!=(y<0)?-m:m;}}}
        if(!info[i]){for(int p=0;p<np;p++){path_t *q=&store[id[p]];if(q->a[1]<0)q->m-=q->a[1];}}
        else{
            struct{float m;uint8_t p,v;}c[2*SL_LIST],t;int nc=0;
            for(int p=0;p<np;p++){const path_t *q=&store[id[p]];const uint8_t h=q->a[1]<0;
                c[nc].m=q->m;c[nc].p=(uint8_t)p;c[nc++].v=h;c[nc].m=q->m+fabsf(q->a[1]);c[nc].p=(uint8_t)p;c[nc++].v=!h;}
            for(int x=1;x<nc;x++){t=c[x];int y=x;while(y>0&&c[y-1].m>t.m){c[y]=c[y-1];y--;}c[y]=t;}
            const int nn=nc<SL_LIST?nc:SL_LIST;int use[SL_LIST]={0},nid[SL_LIST]={0};for(int x=0;x<nn;x++)use[c[x].p]++;
            for(int p=0;p<np;p++)if(!use[p])spare[ns++]=id[p];
            for(int x=0;x<nn;x++){const int p=c[x].p;if(--use[p]){nid[x]=spare[--ns];copy_path(&store[nid[x]],&store[id[p]],i,k);}else nid[x]=id[p];}
            for(int x=0;x<nn;x++){path_t *q=&store[nid[x]];q->m=c[x].m;q->u[k]=bit[x]=c[x].v;}
            memcpy(id,nid,sizeof id);np=nn;k++;}
        for(int p=0;p<np;p++){path_t *q=&store[id[p]];uint8_t cur[SL_N],nx[SL_N];cur[0]=bit[p];int t=0;
            while(t<10&&(i>>t&1)){const int s=1<<t;const uint8_t *l=q->b+s;if(t==9)break;for(int j=0;j<s;j++){nx[j]=l[j]^cur[j];nx[j+s]=cur[j];}memcpy(cur,nx,2*s);t++;}
            if(t<10&&!(i>>t&1))memcpy(q->b+(1<<t),cur,1<<t);}
    }
    for(int done=0;done<np;done++){int b=-1;for(int p=0;p<np;p++)if(id[p]>=0&&(b<0||store[id[p]].m<store[id[b]].m))b=p;
        const uint8_t *u=store[id[b]].u;unsigned c=0;uint16_t want[SL_KINDS];for(int i=0;i<SL_CRC;i++)c=c*2+u[SL_BITS+i];
        checks(u,gate,at,want);for(int k=0;k<SL_KINDS;k++)if(c==want[k]&&(k!=SL_FIRST||!at)){*what=(uint8_t)k;memcpy(best,u,SL_K);return done+1;}
        id[b]=-1;}
    return 0;
}
static sl_c mul(sl_c a,sl_c b){return (sl_c){a.re*b.re-a.im*b.im,a.re*b.im+a.im*b.re};}
static sl_c turn(float a){return (sl_c){cosf(a),sinf(a)};}
/* A pilot's channel from the pilots of its hop: the least squares
   smoother for a given fading speed at the weakest signal that still decodes. */
static float bessel0(float x){float s=0;for(int i=0;i<16;i++)s+=cosf(x*sinf((i+.5f)*(TAU/2/16)));return s/16;}
static void smoother(void){
    static float g[SL_PILOTS][SL_PILOTS];const float noise=4;     /* one over Es/N0 */
    for(int w=0;w<SL_TAG_SPEEDS;w++){
        for(int i=0;i<SL_PILOTS;i++)for(int j=0;j<=i;j++){float x=bessel0(TAU*tag_speeds[w]*T*(pilot_at[i]-pilot_at[j]))+(i==j?noise:0);
            for(int k=0;k<j;k++)x-=g[i][k]*g[j][k];g[i][j]=i==j?sqrtf(x):x/g[j][j];}
        for(int n=0;n<SL_PILOTS;n++){float r[SL_PILOTS];
            for(int i=0;i<SL_PILOTS;i++){r[i]=bessel0(TAU*tag_speeds[w]*T*(pilot_at[i]-pilot_at[n]));for(int k=0;k<i;k++)r[i]-=g[i][k]*r[k];r[i]/=g[i][i];}
            for(int i=SL_PILOTS-1;i>=0;i--){for(int k=i+1;k<SL_PILOTS;k++)r[i]-=g[k][i]*r[k];r[i]/=g[i][i];}
            for(int i=0;i<SL_PILOTS;i++)smooth[w][n][i]=r[i];}
        float sum=0;for(int p=0;p<SL_PILOTS;p++)for(int i=0;i<SL_PILOTS;i++)if(i!=p)sum+=smooth[w][p][i]*smooth[w][p][i];
        for(int p=0;p<SL_PILOTS;p++)fit[w][p]=1/sqrtf(sum);}
    for(int w=0;w<SL_SPEEDS;w++)for(int d=0;d<SL_PARTS;d++)alike_[w][d]=bessel0(TAU*speeds[w]*T*SL_PART*d);
}
void sl_hear(sl_heard_t *b,float span){
    /* Every hop is brought to the same power first: a hop full of somebody
       else's signal must not drown the others. */
    const float hz=0;
    for(int q=0;q<SL_HOPS;q++){float e=0;for(int n=SL_GUARD;n<SL_HOP;n++)e+=b->z[q][n].re*b->z[q][n].re+b->z[q][n].im*b->z[q][n].im;
        e=1/sqrtf(e/SL_AIR+1e-20f);for(int n=SL_GUARD;n<SL_HOP;n++){b->z[q][n].re*=e;b->z[q][n].im*=e;}}
    enum{FINE=32};static sl_c spun[FINE][SL_HOPS][SL_PILOTS];int tunings=0;
    for(float f=hz-span;f<=hz+span+.01f&&tunings<FINE;f+=1.f,tunings++)for(int i=0;i<SL_PILOTS;i++){const sl_c w=turn(-TAU*f*pilot_at[i]*T);for(int q=0;q<SL_HOPS;q++){const float k=known[q][pilot_at[i]];spun[tunings][q][i]=mul(b->z[q][pilot_at[i]],(sl_c){w.re*k,w.im*k});}}
    struct{float e,hz;int tag;}top[2]={{-1e9f,0,0},{-1e9f,0,0}};
    for(int g=0;g<SL_TAGS;g++){float best=-1e9f,at=hz;int pick=0;
        for(int f=0;f<tunings;f++){float e=0;for(int q=0;q<SL_HOPS;q++){sl_c part[4]={{0,0}};
                /* quarters of a hop, so a fast car does not cancel itself */
                for(int i=0;i<SL_PILOTS;i++){sl_c *s=&part[i*4/SL_PILOTS];if(tagged[g][q][i]>0){s->re+=spun[f][q][i].re;s->im+=spun[f][q][i].im;}else{s->re-=spun[f][q][i].re;s->im-=spun[f][q][i].im;}}
                for(int t=0;t<4;t++)for(int r=0;r<t;r++)e+=(part[t].re*part[r].re+part[t].im*part[r].im)*(t-r==1?1.f:.6f);}
            if(e>best){best=e;pick=f;}}
        at=hz-span+pick;
        /* How well the pilots predict each other tells the patterns apart, at
           whatever fading speed fits. */
        static sl_c v[SL_HOPS][SL_PILOTS];
        for(int q=0;q<SL_HOPS;q++)for(int i=0;i<SL_PILOTS;i++){const float k=tagged[g][q][i];v[q][i]=(sl_c){spun[pick][q][i].re*k,spun[pick][q][i].im*k};}
        best=-1e9f;for(int w=0;w<SL_TAG_SPEEDS;w++){float e=0;for(int q=0;q<SL_HOPS;q++)for(int p=0;p<SL_PILOTS;p++){const float *k=smooth[w][p];sl_c a={0,0};
                for(int i=0;i<SL_PILOTS;i++){a.re+=k[i]*v[q][i].re;a.im+=k[i]*v[q][i].im;}
                a.re-=k[p]*v[q][p].re;a.im-=k[p]*v[q][p].im;e+=(a.re*v[q][p].re+a.im*v[q][p].im)*fit[w][p];}
            if(e>best)best=e;}
        if(best>top[0].e){top[1]=top[0];top[0].e=best;top[0].hz=at;top[0].tag=g;}else if(best>top[1].e){top[1].e=best;top[1].hz=at;top[1].tag=g;}}
    b->hz=top[0].hz;b->tag=(uint8_t)top[0].tag;
    for(int q=0;q<SL_HOPS;q++){float p=0;sl_c last={0,0};for(int n=SL_GUARD;n<SL_HOP;n++)b->z[q][n]=mul(b->z[q][n],turn(-TAU*b->hz*n*T));
        for(int i=0;i<SL_PILOTS;i++){const int n=pilot_at[i],s=known[q][n]*tagged[b->tag][q][i];const sl_c v={b->z[q][n].re*s,b->z[q][n].im*s};p+=v.re*last.re+v.im*last.im;last=v;}
        b->power[q]=p/(SL_PILOTS-1);}
}
/* The code's own opinion of every symbol: soft cancellation over the same
   tree. right keeps the lower halves from pass to pass. */
static float soft_l[10][SL_N],soft_b[11][SL_N];
static float nearer(float a,float b){const float m=fminf(fabsf(a),fabsf(b));return (a<0)!=(b<0)?-m:m;}
static void opinion(int t,int at,const float *L,float *B){
    if(!t){B[0]=info[at]?0:1e6f;return;}
    const int h=1<<(t-1);float *l=soft_l[t-1]+at,*b=soft_b[t-1]+at,*right=b+h;
    for(int j=0;j<h;j++)l[j]=nearer(L[j],L[j+h]+right[j]);
    opinion(t-1,at,l,b);
    for(int j=0;j<h;j++)l[j]=L[j+h]+nearer(L[j],b[j]);
    opinion(t-1,at+h,l,right);
    for(int j=0;j<h;j++){B[j]=nearer(b[j],right[j]+L[j+h]);B[j+h]=right[j]+nearer(L[j],b[j]);}
}
/* The channel in the middle of each part of a hop, for one speed of fading,
   from the symbols that are known, wholly or by halves. sum: them times what
   was heard, weight: their energy. Returns how well this speed explains it. */
static float follow_hop(int w,const sl_c *sum,const float *weight,float noise,float power,sl_c *h){
    float g[SL_PARTS][SL_PARTS],e=0;sl_c x[SL_PARTS];const float *like=alike_[w];
    for(int i=0;i<SL_PARTS;i++){const float in=1/(weight[i]+1e-3f);
        for(int j=0;j<=i;j++){float v=power*like[i-j]+(i==j?noise*in:0);for(int k=0;k<j;k++)v-=g[i][k]*g[j][k];g[i][j]=i==j?sqrtf(fmaxf(v,1e-9f)):v/g[j][j];}
        sl_c r={sum[i].re*in,sum[i].im*in};for(int k=0;k<i;k++){r.re-=g[i][k]*x[k].re;r.im-=g[i][k]*x[k].im;}
        x[i]=(sl_c){r.re/g[i][i],r.im/g[i][i]};e-=x[i].re*x[i].re+x[i].im*x[i].im+2*logf(g[i][i]);}
    for(int i=SL_PARTS-1;i>=0;i--){for(int k=i+1;k<SL_PARTS;k++){x[i].re-=g[k][i]*x[k].re;x[i].im-=g[k][i]*x[k].im;}x[i].re/=g[i][i];x[i].im/=g[i][i];}
    for(int i=0;i<SL_PARTS;i++){sl_c s={0,0};for(int k=0;k<SL_PARTS;k++){const float c=like[i<k?k-i:i-k];s.re+=c*x[k].re;s.im+=c*x[k].im;}h[i]=(sl_c){s.re*power,s.im*power};}
    return e;
}
static sl_c between(const sl_c *h,int n){float x=(n-SL_GUARD-(SL_PART-1)*.5f)/SL_PART;int i=(int)floorf(x);i=i<0?0:i>SL_PARTS-2?SL_PARTS-2:i;x-=i;return (sl_c){h[i].re+x*(h[i+1].re-h[i].re),h[i].im+x*(h[i+1].im-h[i].im)};}
enum { SPAN=2*SL_HOPS };                                  /* the hops of a block */
static void gather(const sl_heard_t *g,int q,const float *soft,sl_c *sum,float *weight){
    for(int k=0;k<SL_PARTS;k++){sl_c a={0,0};float w=0;for(int n=SL_GUARD+k*SL_PART;n<SL_GUARD+(k+1)*SL_PART;n++){const float s=soft[n];a.re+=s*g->z[q][n].re;a.im+=s*g->z[q][n].im;w+=s*s;}sum[k]=a;weight[k]=w;}
}
bool sl_decode(sl_heard_t *a,const sl_heard_t *b,const int8_t *before,const sl_gate_t *gate,int at,uint8_t *data,int8_t *code,sl_info_t *out){
    static float llr[SL_N],soft[SPAN][SL_HOP],weight[SPAN][SL_PARTS];static sl_c sum[SPAN][SL_PARTS],h[SPAN][SL_PARTS],one[SPAN][SL_PARTS];
    float power[SPAN],noise[SPAN];uint8_t u[SL_K];int speed=0;const sl_heard_t *const from[2]={a,b};
    memset(soft,0,sizeof soft);memset(soft_b,0,sizeof soft_b);
    for(int q=0;q<SPAN;q++){const sl_heard_t *g=from[q/SL_HOPS];const int k=q%SL_HOPS;
        for(int i=0;i<SL_PILOTS;i++)soft[q][pilot_at[i]]=known[k][pilot_at[i]]*tagged[g->tag][k][i];
        power[q]=fminf(fmaxf(g->power[k],.03f),.95f);noise[q]=1-power[q];}
    if(before)for(int i=0;i<SL_N;i++)if(age[i])soft[place[i]/SL_HOP][place[i]%SL_HOP]=before[i];
    for(int pass=0;pass<SL_PASSES;pass++){
        float best=-1e30f;const int lo=pass&&speed?speed-1:0,hi=pass&&speed<SL_SPEEDS-1?speed+1:SL_SPEEDS-1;
        for(int q=0;q<SPAN;q++)gather(from[q/SL_HOPS],q%SL_HOPS,soft[q],sum[q],weight[q]);
        for(int w=lo;w<=hi;w++){float e=0;for(int q=0;q<SPAN;q++)e+=follow_hop(w,sum[q],weight[q],noise[q],power[q],one[q]);if(e>best){best=e;speed=w;memcpy(h,one,sizeof h);}}
        float all=0,mean=0;
        for(int q=0;q<SPAN;q++){float p=0;for(int k=0;k<SL_PARTS;k++)p+=h[q][k].re*h[q][k].re+h[q][k].im*h[q][k].im;
            power[q]=fminf(fmaxf(.5f*(power[q]+p/SL_PARTS),.02f),.97f);noise[q]=1-power[q];all+=power[q];mean+=noise[q];if(q<SL_HOPS)out->share[q]=power[q];}
        for(int i=0;i<SL_N;i++){const int q=place[i]/SL_HOP,n=place[i]%SL_HOP,o=q+SL_HOPS*age[i];const sl_c c=between(h[o],n),z=from[age[i]]->z[q][n];llr[i]=4*(c.re*z.re+c.im*z.im)/noise[o];}
        out->tries=pass+1;out->spread=speeds[speed];out->hz=b->hz;out->tag=a->tag;out->snr_db=10*log10f(all/mean*SL_RATE);
        if(decode(llr,u,gate,at,&out->kind)){
            memset(data,0,SL_BYTES);for(int i=0;i<SL_BITS;i++)data[i/8]|=(uint8_t)(u[i]<<(7-i%8));
            encode(u,code);
            /* Now that the first group is known, its tag is read against all of it. */
            float score[SL_TAGS]={0};
            for(int q=0;q<SL_HOPS;q++){for(int i=0;i<SL_PILOTS;i++)soft[q][pilot_at[i]]=0;}
            for(int i=0;i<SL_N;i++)if(!age[i]||before)soft[place[i]/SL_HOP][place[i]%SL_HOP]=age[i]?before[i]:code[i];else soft[place[i]/SL_HOP][place[i]%SL_HOP]=0;
            for(int q=0;q<SL_HOPS;q++){gather(a,q,soft[q],sum[q],weight[q]);follow_hop(speed,sum[q],weight[q],noise[q],power[q],h[q]);
                for(int i=0;i<SL_PILOTS;i++){const int n=pilot_at[i];const sl_c c=between(h[q],n),z=a->z[q][n];const float v=(c.re*z.re+c.im*z.im)*known[q][n]/noise[q];for(int t=0;t<SL_TAGS;t++)score[t]+=v*tagged[t][q][i];}}
            for(int t=0;t<SL_TAGS;t++)if(score[t]>score[out->tag])out->tag=(uint8_t)t;
            a->tag=out->tag;
            /* The middle of its tuning: how far the phase turns from part to part. */
            sl_c by={0,0};
            for(int q=0;q<SL_HOPS;q++){for(int i=0;i<SL_PILOTS;i++)soft[q][pilot_at[i]]=known[q][pilot_at[i]]*tagged[a->tag][q][i];
                gather(a,q,soft[q],sum[q],weight[q]);for(int k=1;k<SL_PARTS;k++){const sl_c x=sum[q][k],y=sum[q][k-1];by.re+=(x.re*y.re+x.im*y.im)/noise[q];by.im+=(x.im*y.re-x.re*y.im)/noise[q];}}
            out->hz=a->hz+atan2f(by.im,by.re)/(TAU*T*SL_PART);
            return true;
        }
        if(pass==SL_PASSES-1)break;
        for(int k=0;k<2;k++)opinion(10,0,llr,soft_b[10]);
        for(int i=0;i<SL_N;i++)soft[place[i]/SL_HOP+SL_HOPS*age[i]][place[i]%SL_HOP]=tanhf(.5f*soft_b[10][i]);
    }
    return false;
}
#include "star_long_rx.inc"
