/* SPDX-License-Identifier: GPL-3.0-or-later
 * Original implementation from TS 36.211 and TS 36.212. */
#include "lte_code.h"
#include <math.h>
#include <string.h>

static unsigned parity(unsigned x){x^=x>>4;x^=x>>2;x^=x>>1;return x&1;}
void lte_gold(uint32_t seed,uint32_t skip,uint8_t *out,int count)
{
    uint32_t x1=1,x2=seed;
    skip+=1600;
    for(uint32_t n=0;n<skip+(uint32_t)count;n++) {
        if(n>=skip)out[n-skip]=(uint8_t)((x1^x2)&1);
        unsigned a=(x1^(x1>>3))&1,b=(x2^(x2>>1)^(x2>>2)^(x2>>3))&1;
        x1=(x1>>1)|(a<<30);x2=(x2>>1)|(b<<30);
    }
}
uint32_t lte_crc(const uint8_t *bits,int count,uint32_t poly,int width)
{
    uint32_t crc=0;
    for(int n=0;n<count;n++) {
        unsigned top=((crc>>(width-1))^bits[n])&1;
        crc=(crc<<1)&((1u<<width)-1);
        if(top)crc^=poly;
    }
    return crc;
}

/* --- tail-biting convolutional code --- */
/* The input is the low bit of the register, so the generators (133,171,165
 * octal) are written reversed. */
static unsigned tail_out(unsigned r){return 4*parity(r&0155)+2*parity(r&0117)+parity(r&0127);}
/* One pass over the trellis from w->score[0]; returns where it left the scores. */
static const float *tail_pass(lte_tail_t *w,const uint8_t *code,int bits)
{
    float *previous=w->score[0],*next=w->score[1];
    for(int t=0;t<bits;t++) {
        const float *g=w->gamma[t];uint64_t trace=0;
        /* The oldest bit is in every generator: the two branches into a
         * state carry opposite outputs. */
        for(int s=0;s<64;s++) {
            float m=g[code[s]],a=previous[s>>1]+m,b=previous[(s>>1)+32]-m;
            if(b>a){next[s]=b;trace|=(uint64_t)1<<s;}else next[s]=a;
        }
        w->trace[t]=trace;
        float *swap=previous;previous=next;next=swap;
    }
    return previous;
}
bool lte_tail_decode(const float (*coded)[3],int bits,float least,uint8_t *out,lte_tail_t *w)
{
    if(bits<8 || bits>LTE_TAIL_BITS)return false;
    uint8_t code[64];
    for(unsigned s=0;s<64;s++)code[s]=(uint8_t)tail_out(s);
    float energy=0;
    for(int t=0;t<bits;t++) {
        for(int c=0;c<8;c++)
            w->gamma[t][c]=(c&4?-1:1)*coded[t][0]+(c&2?-1:1)*coded[t][1]+(c&1?-1:1)*coded[t][2];
        energy+=fabsf(coded[t][0])+fabsf(coded[t][1])+fabsf(coded[t][2]);
    }
    if(!isfinite(energy) || energy<=0)return false;
    /* Free to start anywhere, the best path into a state scores at least as
     * well as the one that also started there. That bound leaves few of the
     * 64 states worth a pass of their own. */
    memset(w->score[0],0,sizeof(w->score[0]));
    memcpy(w->bound,tail_pass(w,code,bits),sizeof(w->bound));
    float best=least*energy;bool found=false;
    for(int tries=0;tries<64;tries++) {
        int initial=0;
        for(int s=1;s<64;s++)if(w->bound[s]>w->bound[initial])initial=s;
        if(w->bound[initial]<best || (found && w->bound[initial]<=best))break;
        w->bound[initial]=-INFINITY;
        for(int s=0;s<64;s++)w->score[0][s]=s==initial?0:-1e30f;
        float score=tail_pass(w,code,bits)[initial];
        if(score<best || (found && score<=best))continue;
        best=score;found=true;
        for(int t=bits-1,state=initial;t>=0;t--) {
            out[t]=(uint8_t)(state&1);
            state=(state>>1)|((int)((w->trace[t]>>state)&1)<<5);
        }
    }
    return found;
}
void lte_tail_map(int bits,uint16_t *map)
{
    static const uint8_t column[32]={1,17,9,25,5,21,13,29,3,19,11,27,7,23,15,31,0,16,8,24,4,20,12,28,2,18,10,26,6,22,14,30};
    int rows=(bits+31)/32,dummy=32*rows-bits,n=0;
    for(int stream=0;stream<3;stream++)for(int c=0;c<32;c++)for(int row=0;row<rows;row++) {
        int bit=32*row+column[c]-dummy;
        if(bit>=0)map[n++]=(uint16_t)(3*bit+stream);
    }
}

/* --- turbo code --- */
/* TS 36.212 table 5.1.3-3: the block sizes that format 1A's transport blocks
 * (two or three resource block columns) need, CRC included. */
static const uint16_t qpp[][3]={
    {56,19,42},{80,11,20},{96,11,24},{112,41,84},{128,15,32},{144,17,108},{168,101,84},{200,13,50},
    {232,85,58},{248,33,62},{280,103,210},{320,21,120},{352,21,44},{400,151,40},{416,25,52},{464,247,58},
    {480,89,180},{512,31,64},{528,17,66},{576,65,96},{608,37,76},{624,41,234},{656,185,82},{704,155,44},
    {720,79,120},{768,217,48},{800,17,80},{864,17,48},{928,15,58},{992,65,124},{1024,31,64},{1088,171,204},
    {1152,35,72},{1184,19,74},{1216,39,76},{1280,199,240},{1312,21,82},{1408,43,88},{1504,49,846},
    {1632,25,102},{1760,27,110},{1824,29,114},{1888,45,354},{2240,209,420}};
static const uint16_t *block(int k)
{
    for(size_t i=0;i<sizeof(qpp)/sizeof(qpp[0]);i++)if(qpp[i][0]==k)return qpp[i];
    return NULL;
}
bool lte_turbo_size(int k){return block(k)!=NULL;}
int lte_turbo_map(int k,uint16_t *map)
{
    static const uint8_t column[32]={0,16,8,24,4,20,12,28,2,18,10,26,6,22,14,30,1,17,9,25,5,21,13,29,3,19,11,27,7,23,15,31};
    int rows=(k+4+31)/32,size=32*rows,dummy=size-k-4;
    for(int n=0;n<size;n++) {
        int y=column[n/rows]+32*(n%rows),z=(y+1)%size;
        map[n]=y<dummy?0xffff:(uint16_t)(3*(y-dummy));
        map[size+2*n]=y<dummy?0xffff:(uint16_t)(3*(y-dummy)+1);
        map[size+2*n+1]=z<dummy?0xffff:(uint16_t)(3*(z-dummy)+2);
    }
    return 3*size;
}
/* One recursive encoder, feedback 1+D^2+D^3, parity 1+D+D^3; the newest
 * register bit is bit 2 of the state. */
static inline unsigned step(unsigned s,unsigned u,unsigned *parity_bit)
{
    unsigned a1=s>>2,a2=(s>>1)&1,a3=s&1,a=u^a2^a3;
    *parity_bit=a^a1^a3;
    return (a<<2)|(s>>1);
}
/* Max-log-MAP over k bits and the three that end the trellis in state 0.
 * sys already holds the a priori part; ext gets what the parity adds. */
static bool constituent(lte_turbo_t *t,int k,const float *own,bool (*stop)(void *),void *arg)
{
    uint8_t to[8][2],z[8][2];
    for(unsigned s=0;s<8;s++)for(unsigned u=0;u<2;u++){unsigned p;to[s][u]=(uint8_t)step(s,u,&p);z[s][u]=(uint8_t)p;}
    float beta[8],back[8];
    for(int s=0;s<8;s++)t->alpha[0][s]=s?-1e9f:0;
    for(int n=0;n<k;n++) {
        if(!(n%256) && stop && stop(arg))return false;
        float *a=t->alpha[n],*b=t->alpha[n+1];
        for(int s=0;s<8;s++)b[s]=-1e9f;
        for(int s=0;s<8;s++)for(int u=0;u<2;u++) {
            float m=a[s]+.5f*((u?-t->sys[n]:t->sys[n])+(z[s][u]?-t->par[n]:t->par[n]));
            if(m>b[to[s][u]])b[to[s][u]]=m;
        }
        float base=b[0];for(int s=1;s<8;s++)if(b[s]>base)base=b[s];
        for(int s=0;s<8;s++)b[s]-=base;
    }
    for(int s=0;s<8;s++)beta[s]=s?-1e9f:0;
    for(int n=k+2;n>=k;n--) {
        for(int s=0;s<8;s++) {
            unsigned u=((s>>1)^s)&1;            /* the input that feeds in a 0 */
            back[s]=beta[to[s][u]]+.5f*((u?-t->sys[n]:t->sys[n])+(z[s][u]?-t->par[n]:t->par[n]));
        }
        memcpy(beta,back,sizeof(beta));
    }
    for(int n=k-1;n>=0;n--) {
        if(!(n%256) && stop && stop(arg))return false;
        float zero=-1e9f,one=-1e9f;
        for(int s=0;s<8;s++) {
            float p0=(z[s][0]?-.5f:.5f)*t->par[n]+beta[to[s][0]],p1=(z[s][1]?-.5f:.5f)*t->par[n]+beta[to[s][1]];
            if(t->alpha[n][s]+p0>zero)zero=t->alpha[n][s]+p0;
            if(t->alpha[n][s]+p1>one)one=t->alpha[n][s]+p1;
            float a=p0+.5f*t->sys[n],b=p1-.5f*t->sys[n];
            back[s]=a>b?a:b;
        }
        float base=back[0];for(int s=1;s<8;s++)if(back[s]>base)base=back[s];
        for(int s=0;s<8;s++)beta[s]=back[s]-base;
        t->ext[n]=.75f*(zero-one);              /* max-log overstates it */
        t->bits[n]=t->ext[n]/.75f+own[n]<0;
    }
    return true;
}
bool lte_turbo_decode_cancel(lte_turbo_t *t,int k,int iterations,bool (*stop)(void *),void *arg)
{
    const uint16_t *q=block(k);
    if(!q)return false;
    memset(t->pri,0,sizeof(t->pri));
    for(int round=0;round<iterations;round++) {
        /* First encoder: natural order, tail in the first six values. */
        for(int n=0;n<k;n++){t->sys[n]=t->d[0][n]+t->pri[n];t->par[n]=t->d[1][n];}
        t->sys[k]=t->d[0][k];t->par[k]=t->d[1][k];t->sys[k+1]=t->d[2][k];
        t->par[k+1]=t->d[0][k+1];t->sys[k+2]=t->d[1][k+1];t->par[k+2]=t->d[2][k+1];
        if(!constituent(t,k,t->sys,stop,arg))return false;
        if(lte_crc(t->bits,k,LTE_CRC24A,24)==0)return true;
        /* Second encoder: interleaved. pri holds the first one's extrinsic. */
        memcpy(t->pri,t->ext,(size_t)k*sizeof(float));
        uint32_t p=0,delta=(uint32_t)(q[1]+q[2])%(uint32_t)k;
        for(int n=0;n<k;n++) {
            t->sys[n]=t->d[0][p]+t->pri[p];t->par[n]=t->d[2][n];
            p=(p+delta)%(uint32_t)k;delta=(delta+2u*q[2])%(uint32_t)k;
        }
        t->sys[k]=t->d[0][k+2];t->par[k]=t->d[1][k+2];t->sys[k+1]=t->d[2][k+2];
        t->par[k+1]=t->d[0][k+3];t->sys[k+2]=t->d[1][k+3];t->par[k+2]=t->d[2][k+3];
        if(!constituent(t,k,t->sys,stop,arg))return false;
        /* Back to natural order; par is free to hold the decisions. */
        memset(t->par,0,(size_t)k*sizeof(float));
        p=0;delta=(uint32_t)(q[1]+q[2])%(uint32_t)k;
        for(int n=0;n<k;n++) {
            t->pri[p]=t->ext[n];t->par[p]=t->bits[n];
            p=(p+delta)%(uint32_t)k;delta=(delta+2u*q[2])%(uint32_t)k;
        }
        for(int n=0;n<k;n++)t->bits[n]=t->par[n]!=0;
        if(lte_crc(t->bits,k,LTE_CRC24A,24)==0)return true;
    }
    return false;
}
bool lte_turbo_decode(lte_turbo_t *t,int k,int iterations)
{
    return lte_turbo_decode_cancel(t,k,iterations,NULL,NULL);
}
