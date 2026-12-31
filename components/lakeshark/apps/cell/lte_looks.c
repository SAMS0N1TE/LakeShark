/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lte_looks.h"
#include <math.h>
#include <string.h>

#define SURE 2
#define CFO_AGREE 2000                  /* Hz between two looks at one cell */
#define NEAR 5000                       /* the search once the clock error is known */
#define FRAME_US 10000.
#define FRAME_AGREE_US 20.              /* how well a device says when a look began */
#define CLOCK_PPM 40e-6                 /* its crystal against the network's */
#define PSS_FDD (832+128)               /* a frame's first sync pair is over by here */
#define PBCH_TO 1644
#define PAIR_FDD (137+128)
#define FRAME 19200

void lte_looks_begin(lte_looks_t *l){memset(l,0,sizeof(*l));}
size_t lte_looks_workspace_size(void)
{
    const size_t a=lte_sync_workspace_size(),b=lte_mib_workspace_size();
    return a>b?a:b;
}
static double between(double a,double b){double d=fmod(a-b,FRAME_US);return fabs(d>FRAME_US/2?d-FRAME_US:d<-FRAME_US/2?d+FRAME_US:d);}
static bool same(const lte_looks_cell_t *c,const lte_sync_seen_t *s,double frame_us)
{
    if(c->pci!=s->pci || c->tdd!=s->tdd || c->cfo_hz-s->cfo_hz>CFO_AGREE || s->cfo_hz-c->cfo_hz>CFO_AGREE)return false;
    if(c->frame_us<0 || frame_us<0)return true;
    /* Both halves can estimate the same frame start. The second estimate
       can be slightly earlier, but still has to agree with the first. */
    const double loose=FRAME_AGREE_US+fabs(frame_us-c->frame_us)*CLOCK_PPM;
    return loose>=FRAME_US/2 || between(frame_us,c->frame_us)<=loose;
}
static lte_looks_cell_t *entry(lte_looks_t *l,const lte_sync_seen_t *s,double frame_us)
{
    unsigned at=0;
    for(unsigned i=0;i<l->n;i++)if(same(&l->cell[i],s,frame_us))return &l->cell[i];
    if(l->n<LTE_LOOKS_CELLS)at=l->n++;
    else {                              /* the one seen once longest ago makes room */
        bool found=false;
        for(unsigned i=0;i<l->n;i++)if(l->cell[i].seen<SURE && (!found || l->cell[i].last<l->cell[at].last)){at=i;found=true;}
        if(!found)return NULL;
    }
    l->cell[at]=(lte_looks_cell_t){.pci=s->pci,.tdd=s->tdd,.cfo_hz=s->cfo_hz,.frame_us=-1};
    return &l->cell[at];
}
static unsigned confirmed(const lte_looks_t *l)
{
    unsigned n=0;
    for(unsigned i=0;i<l->n;i++)n+=l->cell[i].seen>=SURE;
    return n;
}
unsigned lte_looks_add(lte_looks_t *l,const uint8_t *iq,size_t samples,double at_us,void *workspace,
                       unsigned duplex,int cfo_centre,int cfo_span,lte_sync_yield_fn yield,void *arg)
{
    if(!l)return 0;
    if(!iq || !workspace || !isfinite(at_us) || samples<280 || samples>10240 ||
       cfo_span<0 || cfo_span>80000 || cfo_centre<-80000 || cfo_centre>80000 ||
       (at_us>=0 && at_us+.001<l->end_us))return confirmed(l);
    lte_sync_seen_t seen[4];
    const lte_looks_cell_t *known=lte_looks_cell(l,0);
    if(known && cfo_span>NEAR){cfo_centre=known->cfo_hz;cfo_span=NEAR;}
    const int n=lte_sync_look(iq,samples,workspace,seen,4,yield,arg,duplex,cfo_centre,cfo_span);
    l->pss_looks+=lte_sync_look_peaks(workspace)>0;
    l->sss_looks+=n>0;
    bool pbch=false;
    if(at_us>=0)l->end_us=at_us+samples/1.92;
    l->looks++;
    for(int i=0;i<n;i++) {
        const double frame_us=at_us<0?-1:at_us+FRAME_US+seen[i].frame_start/1.92;     /* never below 0 */
        lte_looks_cell_t *c=entry(l,&seen[i],frame_us);
        if(!c)continue;
        c->seen++;c->last=l->looks;c->frame_us=frame_us;
        c->sss_dbfs=seen[i].sss_dbfs;
        if(seen[i].sss_score>=c->score){c->score=seen[i].sss_score;c->cfo_hz=seen[i].cfo_hz;}
        lte_mib_result_t m;
        if(!lte_mib_once(iq,samples,c->pci,seen[i].frame_start,seen[i].cfo_hz,workspace,&m))continue;
        pbch=true;
        if(c->mibs && (c->mib.n_rb!=m.n_rb || c->mib.antenna_ports!=m.antenna_ports || c->mib.phich_duration!=m.phich_duration ||
                       c->mib.phich_resource!=m.phich_resource)) {
            if(c->mibs>=SURE)continue;
            c->mibs=0;
        }
        if(c->mibs && c->mib_us>=0 && frame_us>=0) {
            double frames=round((frame_us-c->mib_us)/FRAME_US);
            if(frames<=0)continue;
            if(fmod(frames,1024)!=(m.sfn-c->mib.sfn+1024)%1024) {
                /* A lone bad frame number must not veto every later pair.
                   Start a fresh candidate and still require a second match. */
                if(c->mibs>=SURE)continue;
                c->mibs=0;
            }
        }
        c->mib=m;c->mib_us=frame_us;c->mibs++;
    }
    l->pbch_looks+=pbch;
    return confirmed(l);
}
const lte_looks_cell_t *lte_looks_cell(const lte_looks_t *l,unsigned k)
{
    for(unsigned i=0;i<l->n;i++) {
        unsigned before=0;
        if(l->cell[i].seen<SURE)continue;
        for(unsigned j=0;j<l->n;j++)
            before+=l->cell[j].seen>l->cell[i].seen || (l->cell[j].seen==l->cell[i].seen && j<i);
        if(before==k)return &l->cell[i];
    }
    return NULL;
}
unsigned lte_looks_enough(size_t samples,double chance,bool broadcast)
{
    /* Room for what has to be whole in the look, over how often it comes. */
    const int need=broadcast?PBCH_TO-(PSS_FDD-PAIR_FDD):PAIR_FDD;
    if((int)samples<=need || !(chance>0) || !(chance<1))return 0;
    const double p=((double)samples-need)/(broadcast?FRAME:FRAME/2);
    if(p>=1)return SURE;
    /* 1 - (none in n) - (one in n) */
    for(unsigned n=SURE;n<100000;n++)
        if(1-pow(1-p,n)-n*p*pow(1-p,n-1)>=chance)return n;
    return 0;
}
