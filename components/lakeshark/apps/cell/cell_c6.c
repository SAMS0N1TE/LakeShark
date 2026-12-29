/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_c6.h"
#include "nr_ssb.h"
#include "cell_monitor.h"
#include "lte_looks.h"
#include "lte_resample.h"
#include "c6_sdr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define RATE 16000000u
#define PAIRS 16380
#define LTE_CFO_SPAN_HZ 60000
#define LTE_LOOK_PERIOD_US 50625u
#define NAME_MAX 5
#define NAME_US 3500000
typedef struct {uint32_t hz;int pci;bool tdd;float level;} name_target_t;
typedef struct {
    int16_t iq[2*PAIRS];
    uint8_t raw[2*PAIRS], narrow[4096];
    lte_looks_t track;
    lte_sib1_memory_t soft;
    cell_look_t result;
    ls_radio_session_t *rx;
    const cell_c6_io_t *io;
    uint64_t extended, arrival;
    uint64_t max_power;
    unsigned looks, clipped, sync, mib, sib, named, missed;
    uint32_t freq;
    int64_t name_deadline;
    bool clipped_now;
    unsigned names;
    name_target_t target[NAME_MAX];
    double work[];
} scan_t;

static bool scan_stop(void *arg)
{
    scan_t *s=arg;
    return s->io->stop(s->io->arg) ||
        (s->name_deadline && esp_timer_get_time()>=s->name_deadline);
}

static bool read_one(scan_t *s)
{
    size_t n=0;
    ls_radio_look_t l;
    ls_radio_err_t e=LS_RADIO_ERR_TIMEOUT;
    const int64_t until=esp_timer_get_time()+800000;
    while(e==LS_RADIO_ERR_TIMEOUT && esp_timer_get_time()<until && !scan_stop(s))
        e=ls_radio_iq_read_look(s->rx,s->iq,PAIRS,20,&n,&l);
    if(e!=LS_RADIO_OK || n!=PAIRS || l.first_pair || l.center_hz!=s->freq || l.sample_rate_hz!=RATE)return false;
    s->arrival=l.arrival_us;
    s->extended+= (uint32_t)(l.device_us-(uint32_t)s->extended);
    uint64_t power=0;
    for(unsigned i=0;i<2*PAIRS;i++){
        int v=s->iq[i]/64;
        power+=v*v;
    }
    if(power>s->max_power)s->max_power=power;
    s->looks++;
    s->clipped_now=(l.flags&LS_RADIO_LOOK_CLIPPED)!=0;
    s->clipped+=s->clipped_now;
    return true;
}
static float lte_bytes(scan_t *s)
{
    /* Fit the signed 10-bit values to the LTE decoder's byte input after
       removing I and Q DC. A shared scale preserves constellation angles. */
    int32_t sum[2]={0},low[2]={INT16_MAX,INT16_MAX},high[2]={INT16_MIN,INT16_MIN};
    for(unsigned i=0;i<2*PAIRS;i++){
        int v=s->iq[i],lane=i%2;
        sum[lane]+=v;
        if(v<low[lane])low[lane]=v;
        if(v>high[lane])high[lane]=v;
    }
    float mean[2]={(float)sum[0]/PAIRS,(float)sum[1]/PAIRS};
    float peak=128.f;
    for(int k=0;k<2;k++)peak=fmaxf(peak,fmaxf(high[k]-mean[k],mean[k]-low[k]));
    const float scale=120.f/peak;
    for(unsigned i=0;i<2*PAIRS;i++)s->raw[i]=(uint8_t)(128.f+(s->iq[i]-mean[i%2])*scale);
    return scale*256.f;
}
static void sync_one(scan_t *s)
{
    float scale=lte_bytes(s);
    size_t count=lte_resample_u8(s->raw,PAIRS,RATE,s->narrow,2048,s->work,scan_stop,s);
    if(!count)return;
    float correction=20*log10f(scale*lte_resample_scale(s->work));
    double first=(double)s->extended+lte_resample_input_position(0,RATE)/16.;
    unsigned before=s->track.looks;
    lte_looks_add(&s->track,s->narrow,count,first,s->work,LTE_SYNC_FDD|LTE_SYNC_TDD,0,LTE_CFO_SPAN_HZ,scan_stop,s);
    if(s->track.looks!=before)
        for(unsigned i=0;i<s->track.n;i++)
            if(s->track.cell[i].last==s->track.looks)s->track.cell[i].sss_dbfs-=correction;
}

static uint64_t receiver_deadline(const scan_t *s)
{
    return s->extended+(esp_timer_get_time()-s->arrival)+60000u;
}

/* lte_looks stores the next frame boundary (+10 ms) to keep it positive.
 * Host time only supplies lead time. Phase stays on the receiver clock. */
static bool appoint(scan_t *s,const lte_looks_cell_t *cell,cell_seen_t *row,float *pilot)
{
    const bool sib=row!=NULL;
    double frame=(sib?cell->mib_us:cell->frame_us)-10000.;
    double after=(double)receiver_deadline(s);
    int advance=(int)ceil((after-frame)/10000.);
    if(sib && ((cell->mib.sfn+advance)&1))advance++;
    double start=frame+advance*10000.+(sib?5000.:0.);
    uint32_t trigger=(uint32_t)(uint64_t)round(start+(sib?-12.:cell->tdd?320.:160.));
    if(ls_radio_iq_timing(s->rx,true,trigger,0,0)!=LS_RADIO_OK || !read_one(s)){
        s->missed++;
        return false;
    }
    if(!sib){sync_one(s);return true;}
    lte_bytes(s);
    lte_mib_result_t mib=cell->mib;
    mib.sfn=(mib.sfn+advance)%1024;
    mib.first_frame=0;
    lte_sync_result_t sync={.pci=cell->pci,.cfo_hz=cell->cfo_hz,.tdd=cell->tdd};
    row->sib1_tried=true;
    s->sib++;
    row->sib1_read=lte_sib1_subframe(s->raw,PAIRS,RATE,&sync,&mib,(start-s->extended)*16.,
                                    s->work,&s->soft,s->freq,&row->sib1,pilot,scan_stop,s);
    if(s->clipped_now)*pilot=NAN;
    if(row->sib1_read)s->named++;
    return true;
}
static const lte_looks_cell_t *tracked(const scan_t *s,const name_target_t *target)
{
    for(unsigned i=0;i<LTE_LOOKS_CELLS;i++){
        const lte_looks_cell_t *cell=lte_looks_cell(&s->track,i);
        if(!cell || !target || (cell->pci==target->pci && cell->tdd==target->tdd))return cell;
    }
    return NULL;
}
static bool sync_carrier(scan_t *s,const name_target_t *target)
{
    lte_looks_begin(&s->track);
    if(ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK ||
       ls_radio_iq_sweep(s->rx,s->freq,0,1)!=LS_RADIO_OK || !read_one(s))return false;
    /* Use the first look as a clock anchor. A 625 us step covers the LTE
       half-frame in eight looks, including the longer TDD sync pair. */
    bool timed=ls_radio_iq_timing(s->rx,true,(uint32_t)receiver_deadline(s),LTE_LOOK_PERIOD_US,0)==LS_RADIO_OK;
    if(!timed && ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK)return false;
    for(int n=0;n<36 && !scan_stop(s);n++){
        if(n && !read_one(s)){
            if(scan_stop(s))break;
            if(!timed || ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK || !read_one(s))return false;
            timed=false;
            s->missed++;
        }
        sync_one(s);
        if(tracked(s,target))break;
    }
    return true;
}
static void keep_target(scan_t *s,const lte_looks_cell_t *cell)
{
    unsigned pos=0;
    while(pos<s->names && s->target[pos].level>=cell->sss_dbfs)pos++;
    if(pos==NAME_MAX)return;
    if(s->names<NAME_MAX)s->names++;
    memmove(s->target+pos+1,s->target+pos,(s->names-pos-1)*sizeof(s->target[0]));
    s->target[pos]=(name_target_t){s->freq,cell->pci,cell->tdd,cell->sss_dbfs};
}
static bool search(scan_t *s,unsigned index,unsigned total)
{
    s->io->progress(CELL_PH_SYNC,index,total,s->freq);
    memset(&s->result,0,sizeof(s->result));
    if(!sync_carrier(s,NULL))return false;
    for(unsigned i=0;i<LTE_CELLS_MAX && !scan_stop(s);i++){
        const lte_looks_cell_t *cell=lte_looks_cell(&s->track,i);
        if(!cell)break;
        s->sync++;
        s->io->progress(CELL_PH_MIB,index,total,s->freq);
        for(int k=0;k<5 && cell->mibs<2 && !scan_stop(s);k++)
            if(!appoint(s,cell,NULL,NULL))break;
        cell_seen_t *row=&s->result.cell[s->result.count++];
        row->pci=cell->pci;row->tdd=cell->tdd;row->cfo_hz=cell->cfo_hz;
        row->level_dbfs=-200;
        row->mib=cell->mib;
        row->mib_read=row->mib_sure=cell->mibs>=2;
        if(row->mib_sure){s->mib++;keep_target(s,cell);}
    }
    if(s->result.count)s->io->found(s->freq,&s->result);
    return true;
}
static void read_names(scan_t *s,bool one_carrier)
{
    for(unsigned i=0;i<s->names && !scan_stop(s);i++) {
        const name_target_t *target=&s->target[i];
        const int64_t started=esp_timer_get_time();
        s->name_deadline=started+NAME_US;
        s->freq=target->hz;
        s->io->progress(CELL_PH_NAMES,i+1,s->names,s->freq);
        float best=-INFINITY;
        unsigned measured=0;
        bool read=false;
        if(one_carrier || sync_carrier(s,target)){
            const lte_looks_cell_t *cell=tracked(s,target);
            for(int k=0;cell && k<5 && cell->mibs<2 && !scan_stop(s);k++)
                if(!appoint(s,cell,NULL,NULL))break;
            if(cell && cell->mibs>=2 && !scan_stop(s)){
                memset(&s->soft,0,sizeof(s->soft));
                memset(&s->result,0,sizeof(s->result));
                s->result.count=1;
                cell_seen_t *row=&s->result.cell[0];
                *row=(cell_seen_t){.pci=cell->pci,.tdd=cell->tdd,.cfo_hz=cell->cfo_hz,.level_dbfs=-200,
                                   .mib=cell->mib,.mib_read=true,.mib_sure=true};
                for(int k=0;k<3 && !row->sib1_read && !scan_stop(s);k++){
                    float pilot=NAN;
                    if(!appoint(s,cell,row,&pilot))break;
                    if(isfinite(pilot)){best=fmaxf(best,pilot);measured++;}
                }
                read=row->sib1_read;
            }
        }
        /* An appointment or grant can miss at any signal level. Report a
         * measured deficit only after repeated valid grants. */
        if(!read && !scan_stop(s) && measured>=2 && best<0)
            s->io->progress(CELL_PH_NAME_WEAK,(unsigned)lroundf(-best*10),0,0);
        printf("CELL_C6_NAME attempt=%u read=%d measured=%u pilot_db=%.1f ms=%lu\n",
               i+1,read,measured,measured?(double)best:NAN,
               (unsigned long)((esp_timer_get_time()-started)/1000));
        s->name_deadline=0;
        if(read)s->io->found(s->freq,&s->result);
    }
}
/* FR1 synchronisation raster (TS 38.104 5.4.3). Each observation
 * contains an entire SSB or is discarded. A miss is not an empty cell. */
static bool nr_search(scan_t *s)
{
    static const struct {unsigned lo,hi,step,spacing;} raster[]={
        {4875,4981,1,15},{5279,5494,1,15},{5285,5488,1,30},
        {5762,5989,1,30},{6252,6714,3,30},{6246,6717,3,15},{6554,6718,1,15}
    };
    unsigned total=0,index=0;
    for(unsigned i=0;i<sizeof(raster)/sizeof(*raster);i++)total+=1+(raster[i].hi-raster[i].lo)/raster[i].step;
    for(unsigned i=0;i<sizeof(raster)/sizeof(*raster);i++){
        for(unsigned g=raster[i].lo;g<=raster[i].hi && !s->io->stop(s->io->arg);g+=raster[i].step){
            unsigned n=(g+1)/3,m=3+2*g-6*n;
            s->freq=1200000*n+50000*m;
            s->io->progress(CELL_PH_SYNC,++index,total,s->freq);
            if(ls_radio_iq_sweep(s->rx,s->freq,0,1)!=LS_RADIO_OK)return false;
            for(int k=0;k<24 && !s->io->stop(s->io->arg);k++){
                if(!read_one(s))return false;
                nr_ssb_t b;
                if(!nr_ssb_read(s->iq,PAIRS,raster[i].spacing,s->work,&b,s->io->stop,s->io->arg))continue;
                s->sync++;
                s->mib++;
                memset(&s->result,0,sizeof(s->result));
                s->result.count=1;
                s->result.cell[0]=(cell_seen_t){.pci=b.pci,.cfo_hz=b.cfo,.nr_mib=b.mib,.nr_sfn=b.sfn,
                    .nr_beam=b.beam,.nr_scs=b.scs_khz,.nr_barred=b.barred,.level_dbfs=-200,.mib_sure=true};
                s->io->found(s->freq,&s->result);
                break;
            }
        }
    }
    return true;
}
const char *cell_c6_scan(uint32_t only,const cell_c6_io_t *io)
{
    bool nr=only==UINT32_MAX;
    if(nr)only=0;
    if(only && !cell_c6_lte_hz(only))return "Outside C6 downlink raster";
    size_t bytes=lte_sib1_workspace_size();
    if(bytes<nr_ssb_bytes())bytes=nr_ssb_bytes();
    if(bytes<lte_looks_workspace_size())bytes=lte_looks_workspace_size();
    if(bytes<lte_resample_workspace_size())bytes=lte_resample_workspace_size();
    scan_t *s=heap_caps_calloc(1,sizeof(*s)+bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!s)return "C6 search needs free PSRAM";
    s->io=io;
    ls_radio_requirements_t req={.required_caps=LS_RADIO_RX_IQ_LOOKS,.sample_rate_hz=RATE,
                                .preferred_endpoint_id=LS_RADIO_ENDPOINT_COPROCESSOR};
    ls_radio_iq_config_t cfg={.sample_rate_hz=RATE,.center_hz=only?only:1950000000u,
                              .gain_mode=LS_RADIO_GAIN_MANUAL,.gain_tenths_db=490}, actual;
    const char *message="C6 receiver unavailable or busy";
    if(io->stop(io->arg))goto done;
    if(ls_radio_acquire("CELL WATCH",&req,&s->rx)!=LS_RADIO_OK)goto done;
    if(io->stop(io->arg))goto done;
    if(ls_radio_iq_configure(s->rx,&cfg,&actual)!=LS_RADIO_OK)goto done;
    if(io->stop(io->arg))goto done;
    if(io->pause_allowed)ls_c6_sdr_consent();
    if(ls_radio_iq_start(s->rx)!=LS_RADIO_OK)goto done;
    message="C6 look missed or link lost";
    if(nr){if(ls_radio_iq_timing(s->rx,false,0,0,20000)!=LS_RADIO_OK || !nr_search(s))goto done;}
    else if(only){s->freq=only;if(!search(s,1,1))goto done;}
    else {
        unsigned index=0,total=0;
        for(unsigned f=19500;f<26900;f++)total+=cell_c6_lte_hz(f*100000u);
        for(int pass=0;pass<3;pass++){
            for(unsigned f=19500;f<26900 && !io->stop(io->arg);f++){
                unsigned hz=f*100000u;
                if(!cell_c6_lte_hz(hz))continue;
                int priority=hz==1981200000 || hz==1992500000 || hz==2150000000?0:hz%500000==0?1:2;
                if(priority!=pass)continue;
                s->freq=hz;
                if(!search(s,++index,total))goto done;
            }
            if(pass==1){
                read_names(s,false);
                s->names=0;
            }
        }
    }
    if(!nr)read_names(s,only!=0);
    message=io->stop(io->arg)?"C6 search stopped":"C6 search done";
done:
    if(s->rx)ls_radio_release(s->rx);
    if(io->stop(io->arg))message="C6 search stopped";
    /* One line per search. The strongest whole look includes noise and
       other signals in the passband. It is not a cell power estimate. */
    if(s->looks){
        printf("CELL_C6 %s looks=%u clipped=%u sync=%u mib=%u sib1_tries=%u names=%u missed=%u",
               nr?"NR":"LTE",s->looks,s->clipped,s->sync,s->mib,s->sib,s->named,s->missed);
        if(s->max_power)printf(" strongest_look_dbfs=%d",(int)round(10*log10(s->max_power/(PAIRS*512.0*512.0))));
        puts("");
    }
    heap_caps_free(s);
    return message;
}
