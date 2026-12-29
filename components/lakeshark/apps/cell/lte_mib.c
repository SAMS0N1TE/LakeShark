/* SPDX-License-Identifier: GPL-3.0-or-later
 * Original implementation of TS 36.211 6.6/6.10 and TS 36.212 5.1/5.3.1.
 * Bounded, single-frame PBCH decoding. No heap allocations or global state.
 */
#include "lte_mib.h"
#include "lte_code.h"
#include "lte_fft.h"
#include <math.h>
#include <string.h>

#define TAU 6.2831853071795864769f
typedef lte_cx cx;
typedef struct {
    cx fft[128], tw[LTE_FFT_TABLE(128)], grid[5][72], ce[4][5][72];
    cx pilots[3][12], rx[240], h[4][240];
    float llr[480], coded[40][3];
    lte_tail_t tail;
    uint8_t bits[40], scramble[1920];
    uint16_t map[120];
    lte_mib_result_t candidates[12];
    int candidate_count;
    cx row[2][3][12];           /* pilots of both slots, for combine */
    cx half[2][5][72];          /* both slots of subframe 0, for combine */
    float soft[8][3][480];      /* [frame][1, 2 or 4 ports] */
    uint8_t bin[72];            /* where the middle subcarriers come out */
} workspace_t;
static cx add(cx a,cx b){return (cx){a.r+b.r,a.i+b.i};}
static cx sub(cx a,cx b){return (cx){a.r-b.r,a.i-b.i};}
static cx scale(cx a,float b){return (cx){a.r*b,a.i*b};}
static cx mul(cx a,cx b){return (cx){a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
static cx cj(cx a){return (cx){a.r,-a.i};}
static cx cis(float a){return (cx){cosf(a),sinf(a)};}
static void initialize(workspace_t *w,int pci)
{
    lte_fft_table(w->tw,128);
    for(int sc=0;sc<72;sc++)w->bin[sc]=(uint8_t)lte_fft_at(128,sc<36?92+sc:sc-35);
    /* CRS for slot 1, symbols 0/1/4. Central 6 RBs use m'=104..115. */
    for(int t=0;t<3;t++) {
        int symbol=t==2?4:t;
        lte_gold((uint32_t)(1024*(14+symbol+1)*(2*pci+1)+2*pci+1),0,w->scramble,440);
        for(int m=0;m<12;m++) {
            int b=2*(104+m);
            w->pilots[t][m]=(cx){(1-2*w->scramble[b])*.7071067812f,(1-2*w->scramble[b+1])*.7071067812f};
        }
    }
    lte_gold((uint32_t)pci,0,w->scramble,1920);
    lte_tail_map(40,w->map);
}
static void transform(workspace_t *w,const uint8_t *iq,int start,int cfo,cx *out)
{
    cx phase=cis(-TAU*(float)((double)cfo*start/1920000.0)),step=cis(-TAU*cfo/1920000);
    for(int n=0;n<128;n++) {
        cx x={(float)iq[2*(start+n)]-127.5f,(float)iq[2*(start+n)+1]-127.5f};
        w->fft[n]=mul(x,phase);phase=mul(phase,step);
    }
    lte_fft_forward(w->fft,128,w->tw);
    for(int sc=0;sc<72;sc++)out[sc]=w->fft[w->bin[sc]];
}
static void estimate(workspace_t *w,int pci,int port,int symbol,int pilot_symbol)
{
    int v;
    if(port<2)v=(port*3+(symbol==4?3:0))%6;
    else v=port==2?3:0; /* odd slot */
    int shift=(pci+v)%6;
    cx pilot[12];
    for(int m=0;m<12;m++)pilot[m]=mul(w->grid[symbol][6*m+shift],cj(w->pilots[pilot_symbol][m]));
    for(int sc=0;sc<72;sc++) {
        float x=(sc-shift)/6.f;int left=(int)floorf(x);float t=x-left;
        if(left<0)w->ce[port][symbol][sc]=pilot[0];
        else if(left>=11)w->ce[port][symbol][sc]=pilot[11];
        else w->ce[port][symbol][sc]=add(scale(pilot[left],1-t),scale(pilot[left+1],t));
    }
}
static void extract(workspace_t *w,const uint8_t *iq,int start,int cfo,int pci)
{
    /* Move two samples into the CP to tolerate small sync timing errors. */
    for(int l=0;l<5;l++)transform(w,iq,start+968+137*l,cfo,w->grid[l]);
    for(int p=0;p<2;p++) {estimate(w,pci,p,0,0);estimate(w,pci,p,4,2);}
    cx rotation={0,0};
    for(int p=0;p<2;p++)for(int sc=0;sc<72;sc++)
        rotation=add(rotation,mul(w->ce[p][4][sc],cj(w->ce[p][0][sc])));
    float phase=atan2f(rotation.i,rotation.r)/4;
    for(int l=1;l<5;l++)for(int sc=0;sc<72;sc++)w->grid[l][sc]=mul(w->grid[l][sc],cis(-phase*l));
    for(int p=0;p<2;p++) {
        estimate(w,pci,p,4,2);
        for(int l=1;l<4;l++)for(int sc=0;sc<72;sc++)
            w->ce[p][l][sc]=add(scale(w->ce[p][0][sc],1-l*.25f),scale(w->ce[p][4][sc],l*.25f));
    }
    for(int p=2;p<4;p++) {
        estimate(w,pci,p,1,1);
        for(int l=0;l<4;l++)if(l!=1)memcpy(w->ce[p][l],w->ce[p][1],sizeof(w->ce[p][1]));
    }
    int n=0;
    for(int l=0;l<4;l++)for(int sc=0;sc<72;sc++) {
        if(l<2 && sc%3==pci%3)continue;
        w->rx[n]=w->grid[l][sc];
        for(int p=0;p<4;p++)w->h[p][n]=w->ce[p][l][sc];
        n++;
    }
}
static void demodulate(workspace_t *w,int ports)
{
    for(int n=0;n<240;n+=2) {
        cx d[2];
        if(ports==1) {
            d[0]=mul(cj(w->h[0][n]),w->rx[n]);
            d[1]=mul(cj(w->h[0][n+1]),w->rx[n+1]);
        } else {
            int a=ports==2?0:(n%4==0?0:1),b=ports==2?1:(n%4==0?2:3);
            cx h0=scale(add(w->h[a][n],w->h[a][n+1]),.5f),h1=scale(add(w->h[b][n],w->h[b][n+1]),.5f);
            d[0]=add(mul(cj(h0),w->rx[n]),mul(h1,cj(w->rx[n+1])));
            d[1]=sub(mul(cj(h0),w->rx[n+1]),mul(h1,cj(w->rx[n])));
        }
        /* Unnormalized soft values retain channel reliability in fades. */
        for(int k=0;k<2;k++){w->llr[2*(n+k)]=d[k].r;w->llr[2*(n+k)+1]=d[k].i;}
    }
}
static void take(workspace_t *w,const float *llr,int quarter)
{
    for(int n=0;n<480;n++) {
        int m=w->map[n%120];
        w->coded[m/3][m%3]+=llr[n]*(w->scramble[quarter*480+n]?-1:1);
    }
}
static bool read_message(workspace_t *w,int quarter,int ports,lte_mib_result_t *out)
{
    /* All-zero soft input has a valid all-zero CRC. Require measured soft
     * evidence and codeword agreement, not just that algebraic coincidence. */
    float energy=0;
    for(int t=0;t<40;t++)for(int s=0;s<3;s++)energy+=fabsf(w->coded[t][s]);
    if(!isfinite(energy) || energy<1 ||
       !lte_tail_decode((const float (*)[3])w->coded,40,.55f,w->bits,&w->tail))return false;
    uint16_t crc=(uint16_t)lte_crc(w->bits,24,LTE_CRC16,16),received=0;uint32_t payload=0;
    for(int n=0;n<24;n++)payload=(payload<<1)|w->bits[n];
    for(int n=24;n<40;n++)received=(uint16_t)((received<<1)|w->bits[n]);
    uint16_t mask=ports==1?0:ports==2?0xffff:0x5555;
    int packed=(int)(payload>>21);
    if((uint16_t)(crc^mask)!=received || packed>5)return false;
    const int rb[6]={6,15,25,50,75,100};
    *out=(lte_mib_result_t){.n_rb=rb[packed],.antenna_ports=ports,.phich_duration=(payload>>20)&1,
        .phich_resource=(payload>>18)&3,.sfn=(int)(((payload>>10)&255)*4+quarter),.payload=payload,.frames=1};
    return true;
}
static bool decode(workspace_t *w,int quarter,int ports,lte_mib_result_t *out)
{
    memset(w->coded,0,sizeof(w->coded));
    take(w,w->llr,quarter);
    return read_message(w,quarter,ports,out);
}
size_t lte_mib_workspace_size(void){return sizeof(workspace_t);}
bool lte_mib_crs_power(const uint8_t *iq,size_t samples,int pci,int frame_start,
                       int cfo_hz,void *memory,float *dbfs)
{
    if(!dbfs)return false;
    *dbfs=-200.f;
    if(!iq || !memory || samples<28800 || samples>153600 || pci<0 || pci>503 ||
       frame_start<0 || frame_start>=19200 || cfo_hz<-50000 || cfo_hz>50000)return false;
    workspace_t *w=memory;memset(w,0,sizeof(*w));initialize(w,pci);
    double sum=0;int count=0;
    for(int frame=0;frame<8;frame++) {
        int start=frame_start+19200*frame;
        if((size_t)(start+1644)>samples)break;
        for(int t=0;t<2;t++) {
            int l=t?4:0,shift=(pci+(t?3:0))%6;
            transform(w,iq,start+968+137*l,cfo_hz,w->grid[l]);
            for(int m=0;m<12;m++){cx x=w->grid[l][6*m+shift];sum+=x.r*x.r+x.i*x.i;}
            count+=12;
        }
    }
    if(!count)return false;
    /* The transform is not normalised: a full-scale tone (127.5 counts) on
     * one subcarrier reads 128 * 127.5. */
    const double full=128.0*127.5;
    double mean=sum/count/(full*full);
    if(!(mean>0) || !isfinite(mean))return false;
    *dbfs=(float)(10.0*log10(mean));
    return true;
}
static bool find(const uint8_t *iq,size_t samples,int pci,int frame_start,
                 int cfo_hz,void *memory,lte_mib_result_t *out,lte_sync_yield_fn yield,void *arg,bool confirm)
{
    if(!out)return false;
    memset(out,0,sizeof(*out));
    if(!iq || !memory || samples<28800 || samples>153600 || pci<0 || pci>503 ||
       frame_start<0 || frame_start>=19200 || cfo_hz < -50000 || cfo_hz>50000)return false;
    workspace_t *w=memory;memset(w,0,sizeof(*w));initialize(w,pci);
    for(int frame=0;frame<8;frame++) {
        int start=frame_start+19200*frame;
        if((size_t)(start+1644)>samples)break;
        extract(w,iq,start,cfo_hz,pci);
        for(int ports=1;ports<=4;ports*=2) {
            demodulate(w,ports);
            for(int q=0;q<4;q++) {
                if(yield && yield(arg)){memset(out,0,sizeof(*out));return false;}
                lte_mib_result_t r;
                if(!decode(w,q,ports,&r))continue;
                bool matched=false;
                for(int n=0;n<w->candidate_count;n++) {
                    lte_mib_result_t *prior=&w->candidates[n];
                    if(frame<=prior->first_frame || ports!=prior->antenna_ports ||
                       (r.payload&0xfc03ff)!=(prior->payload&0xfc03ff) ||
                       ((r.sfn-prior->sfn+1024)%1024)!=frame-prior->first_frame)continue;
                    prior->frames++;matched=true;
                    if(prior->frames>out->frames)*out=*prior;
                    if(confirm && out->frames>=2)return true;
                    break;
                }
                if(!matched && w->candidate_count<12) {
                    r.first_frame=frame;w->candidates[w->candidate_count++]=r;
                }
            }
        }
    }
    if(out->frames>=2)return true;
    memset(out,0,sizeof(*out));return false;
}
bool lte_mib_once(const uint8_t *iq,size_t samples,int pci,int frame_start,int cfo_hz,
                  void *memory,lte_mib_result_t *out)
{
    if(!out)return false;
    memset(out,0,sizeof(*out));
    if(!iq || !memory || pci<0 || pci>503 || frame_start< -968 || (int64_t)frame_start+1644>(int64_t)samples ||
       cfo_hz<-85000 || cfo_hz>85000)return false;
    workspace_t *w=memory;memset(w,0,sizeof(*w));initialize(w,pci);
    extract(w,iq,frame_start,cfo_hz,pci);
    for(int ports=1;ports<=4;ports*=2) {
        demodulate(w,ports);
        for(int q=0;q<4;q++)if(decode(w,q,ports,out))return true;
    }
    memset(out,0,sizeof(*out));
    return false;
}
bool lte_mib_find(const uint8_t *iq,size_t samples,int pci,int frame_start,
                  int cfo_hz,void *memory,lte_mib_result_t *out,lte_sync_yield_fn yield,void *arg)
{
    return find(iq,samples,pci,frame_start,cfo_hz,memory,out,yield,arg,false);
}
bool lte_mib_confirm(const uint8_t *iq,size_t samples,int pci,int frame_start,
                     int cfo_hz,void *memory,lte_mib_result_t *out,lte_sync_yield_fn yield,void *arg)
{
    return find(iq,samples,pci,frame_start,cfo_hz,memory,out,yield,arg,true);
}
/* The channel and the soft bits of one frame, from the reference signals of
 * both slots of subframe 0. */
static void soften(workspace_t *w,const uint8_t *iq,int start,int cfo,int pci,int frame)
{
    enum{REACH=12};
    cx (*grid)[5][72]=w->half,slope={0,0};
    for(int s=0;s<2;s++)for(int l=0;l<5;l++)if(s || l==0 || l==1 || l==4)
        transform(w,iq,start+8+960*s+137*l,cfo,grid[s][l]);
#define SHIFT(port,s,t) ((pci+(port<2?3*((port+(t==2))&1):3*((port+s)&1)))%6)
#define PILOT(port,s,t,m) mul(grid[s][t==2?4:t][6*(m)+SHIFT(port,s,t)],cj(w->row[s][t][m]))
    for(int port=0;port<2;port++)for(int s=0;s<2;s++)for(int t=0;t<3;t+=2)for(int m=1;m<12;m++)
        if(m!=6)slope=add(slope,mul(PILOT(port,s,t,m),cj(PILOT(port,s,t,m-1))));
    float turn=atan2f(slope.i,slope.r)/6,noise=0;int counted=0;
    for(int s=0;s<2;s++)for(int l=0;l<5;l++)if(s || l==0 || l==1 || l==4)
        for(int sc=0;sc<72;sc++)grid[s][l][sc]=mul(grid[s][l][sc],cis(-turn*sc));
    for(int port=0;port<4;port++) {
        cx raw[72],h[72];float seen[72];
        memset(raw,0,sizeof(raw));memset(seen,0,sizeof(seen));
        for(int s=0;s<2;s++)for(int t=0;t<3;t++)if((t==1)==(port>1))for(int m=0;m<12;m++) {
            int k=6*m+SHIFT(port,s,t);
            raw[k]=add(raw[k],PILOT(port,s,t,m));seen[k]++;
        }
        for(int k=0;k<72;k++) {
            cx sum={0,0};float total=0;
            for(int d=-REACH+1;d<REACH;d++)if(k+d>=0 && k+d<72 && seen[k+d]>0) {
                float g=(float)(REACH-(d<0?-d:d));
                sum=add(sum,scale(raw[k+d],g));total+=g*seen[k+d];
            }
            h[k]=scale(sum,1/total);
        }
        for(int s=0;s<2;s++)for(int t=0;t<3;t++)if((t==1)==(port>1) && port<2)for(int m=0;m<12;m++) {
            cx e=sub(PILOT(port,s,t,m),h[6*m+SHIFT(port,s,t)]);
            noise+=e.r*e.r+e.i*e.i;counted++;
        }
        for(int l=0,n=0;l<4;l++)for(int sc=0;sc<72;sc++) {
            if(l<2 && sc%3==pci%3)continue;
            w->rx[n]=grid[1][l][sc];w->h[port][n++]=h[sc];
        }
    }
#undef PILOT
#undef SHIFT
    float weight=counted/(noise+1e-3f);
    for(int p=0;p<3;p++) {
        demodulate(w,1<<p);
        for(int n=0;n<480;n++)w->soft[frame][p][n]=w->llr[n]*weight;
    }
}
static bool same_cell(const lte_mib_result_t *a,const lte_mib_result_t *b)
{
    return a->antenna_ports==b->antenna_ports && (a->payload&0xfc03ff)==(b->payload&0xfc03ff);
}
bool lte_mib_combine(const uint8_t *iq,size_t samples,int pci,int frame_start,int cfo_hz,
                     void *memory,lte_mib_result_t *out,bool *certain,lte_sync_yield_fn yield,void *arg)
{
    if(!out || !certain)return false;
    memset(out,0,sizeof(*out));*certain=false;
    if(!iq || !memory || samples<28800 || samples>153600 || pci<0 || pci>503 ||
       frame_start<0 || frame_start>=19200 || cfo_hz<-50000 || cfo_hz>50000)return false;
    workspace_t *w=memory;memset(w,0,sizeof(*w));initialize(w,pci);
    for(int s=0;s<2;s++)for(int t=0;t<3;t++) {
        int l=t==2?4:t;
        lte_gold((uint32_t)(1024*(7*(s+1)+l+1)*(2*pci+1)+2*pci+1),0,w->scramble,440);
        for(int m=0;m<12;m++) {
            int b=2*(104+m);
            w->row[s][t][m]=(cx){(1-2*w->scramble[b])*.7071067812f,(1-2*w->scramble[b+1])*.7071067812f};
        }
    }
    lte_gold((uint32_t)pci,0,w->scramble,1920);
    int frames=0;
    for(;frames<8 && (size_t)(frame_start+19200*frames+1644)<=samples;frames++) {
        soften(w,iq,frame_start+19200*frames,cfo_hz,pci,frames);
        if(yield && yield(arg)){memset(out,0,sizeof(*out));return false;}
    }
    /* Which of the four transmissions comes first is not known: each guess
     * splits the capture into messages, and only the right one decodes. */
    for(int p=0;p<3;p++)for(int first=0;first<4;first++) {
        lte_mib_result_t found[3];int got=0;
        for(int message=0;4*message-first<frames;message++) {
            int from=4*message-first,to=from+4;
            if(from<0)from=0;
            if(to>frames)to=frames;
            if(to-from<2)continue;              /* confirm has been over single ones */
            if(yield && yield(arg)){memset(out,0,sizeof(*out));*certain=false;return false;}
            memset(w->coded,0,sizeof(w->coded));
            for(int f=from;f<to;f++)take(w,w->soft[f][p],(first+f)%4);
            lte_mib_result_t r;
            if(!read_message(w,(first+from)%4,1<<p,&r))continue;
            r.first_frame=from;r.frames=to-from;
            found[got++]=r;
        }
        for(int n=0;n<got;n++) {
            if(out->frames && !same_cell(out,&found[n]))continue;
            /* Two messages of one capture count when the frame numbers go on. */
            for(int k=0;k<n;k++)if(same_cell(&found[k],&found[n]) &&
                (found[n].sfn-found[k].sfn+1024)%1024==found[n].first_frame-found[k].first_frame) {
                *out=found[k];out->frames+=found[n].frames;*certain=true;return true;
            }
        }
        if(got && !out->frames)*out=found[0];
    }
    return out->frames>0;
}
