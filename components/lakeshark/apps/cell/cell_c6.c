/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_c6.h"
#include "nr_ssb.h"
#include "cell_monitor.h"
#include "../../../../app-sdk/lib/lap_lte.h"
#include "lte_resample.h"
#include "c6_sdr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define RATE 16000000u
#define PAIRS 16380
#define LTE_LOOK_PERIOD_US 50625u
#define LTE_LOOKS_WIDE_AFTER 16
#define LTE_LOOKS_TOTAL 48
#define PBCH_TRIES 8
#define SIB1_TRIES 8
#define NAME_MAX 5
#define NAME_US 5000000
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
    double max_power, level_dbfs;
    unsigned looks, clipped, sync, mib, sib, named, missed;
    unsigned pss_looks, sss_looks, pbch_looks, gain_changes, rail;
    unsigned phase_bins;
    int gain_min, gain_max, gain_step;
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
    int64_t total[2]={0},power=0;
    s->rail=0;
    for(unsigned i=0;i<2*PAIRS;i++){
        int v=s->iq[i]/64;
        total[i%2]+=v;
        power+=v*v;
        s->rail+=v<=-511 || v>=511;
    }
    const double dc=((double)total[0]*total[0]+(double)total[1]*total[1])/PAIRS;
    const double ac=fmax(0,(power-dc)/(PAIRS*512.0*512.0));
    if(ac>s->max_power)s->max_power=ac;
    s->level_dbfs=10*log10(fmax(ac,1e-12));
    s->gain_step=l.gain_step;
    if(!s->looks || s->gain_step<s->gain_min)s->gain_min=s->gain_step;
    if(!s->looks || s->gain_step>s->gain_max)s->gain_max=s->gain_step;
    s->looks++;
    s->clipped_now=(l.flags&LS_RADIO_LOOK_CLIPPED)!=0;
    s->clipped+=s->clipped_now;
    return true;
}
static void sync_one(scan_t *s,int cfo_centre,int cfo_span)
{
    if(s->rail>2*PAIRS/1000)return;
    float scale=lap_lte_c6_cu8(s->iq,PAIRS,s->raw,2*PAIRS);
    size_t count=lte_resample_u8(s->raw,PAIRS,RATE,s->narrow,2048,s->work,scan_stop,s);
    if(!count)return;
    float correction=20*log10f(scale*lte_resample_scale(s->work));
    double first=(double)s->extended+lte_resample_input_position(0,RATE)/16.;
    unsigned before=s->track.looks;
    unsigned pss=s->track.pss_looks,sss=s->track.sss_looks,pbch=s->track.pbch_looks;
    lte_looks_add(&s->track,s->narrow,count,first,s->work,LTE_SYNC_FDD|LTE_SYNC_TDD,cfo_centre,cfo_span,scan_stop,s);
    s->phase_bins|=1u<<((s->extended%5000u)/625u);
    s->pss_looks+=s->track.pss_looks-pss;
    s->sss_looks+=s->track.sss_looks-sss;
    s->pbch_looks+=s->track.pbch_looks-pbch;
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
    if(!sib){sync_one(s,cell->cfo_hz,5000);return true;}
    (void)lap_lte_c6_cu8(s->iq,PAIRS,s->raw,2*PAIRS);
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

static const lte_looks_cell_t *strongest_sighting(const scan_t *s,const name_target_t *target)
{
    const lte_looks_cell_t *best=NULL;
    for(unsigned i=0;i<s->track.n;i++){
        const lte_looks_cell_t *cell=&s->track.cell[i];
        if(target && (cell->pci!=target->pci || cell->tdd!=target->tdd))continue;
        if(!best || cell->score>best->score)best=cell;
    }
    return best;
}

static bool fit_gain(scan_t *s)
{
    /* The gain field is a device step. Pick headroom using the ADC values
       after DC removal, and leave a hot passband alone once it stops clipping. */
    int direction=0;
    for(int k=0;k<4 && !scan_stop(s);k++){
        int delta=s->rail>2*PAIRS/1000 || s->level_dbfs>-9 ? -12 :
                  s->level_dbfs<-30 ? 10 : 0;
        if(!delta || direction*delta<0)break;
        direction=delta;
        int gain=s->gain_step+delta;
        if(gain<0)gain=0;
        if(gain>79)gain=79;
        if(gain==s->gain_step)break;
        int actual;
        if(ls_radio_iq_set_gain(s->rx,LS_RADIO_GAIN_MANUAL,gain*10,&actual)!=LS_RADIO_OK)return false;
        if(actual==s->gain_step*10)break;
        s->gain_changes++;
        if(!read_one(s))return false;
    }
    return !scan_stop(s);
}
static bool sync_carrier(scan_t *s,const name_target_t *target)
{
    lte_looks_begin(&s->track);
    s->phase_bins=0;
    if(ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK ||
       ls_radio_iq_sweep(s->rx,s->freq,0,1)!=LS_RADIO_OK)return false;
    int actual;
    if(ls_radio_iq_set_gain(s->rx,LS_RADIO_GAIN_AUTO,0,&actual)!=LS_RADIO_OK ||
       !read_one(s) || !fit_gain(s))return false;
    /* Use the first look as a clock anchor. A 625 us step covers the LTE
       half-frame in eight looks, including the longer TDD sync pair. */
    bool timed=ls_radio_iq_timing(s->rx,true,(uint32_t)receiver_deadline(s),LTE_LOOK_PERIOD_US,0)==LS_RADIO_OK;
    if(!timed && ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK)return false;
    int clips=0,last_clip=-6,backoffs=0;
    for(int n=0;n<LTE_LOOKS_TOTAL && !scan_stop(s);n++){
        if(n && !read_one(s)){
            if(scan_stop(s))break;
            if(!timed || ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK || !read_one(s))return false;
            timed=false;
            s->missed++;
        }
        sync_one(s,0,n<LTE_LOOKS_WIDE_AFTER?35000:80000);
        if(tracked(s,target))break;
        /* Auto gain can change between looks after the initial fit. A
           second rail hit in six looks warrants a manual step down. Keep
           the observations already collected on the same receiver clock. */
        if(s->clipped_now && backoffs<3 && n+1<LTE_LOOKS_TOTAL && s->gain_step>0){
            clips=n-last_clip<6?clips+1:1;
            last_clip=n;
            if(clips<2)continue;
            if(timed && ls_radio_iq_timing(s->rx,false,0,0,5000)!=LS_RADIO_OK)return false;
            timed=false;
            const int gain=s->gain_step>6?s->gain_step-6:0;
            if(ls_radio_iq_set_gain(s->rx,LS_RADIO_GAIN_MANUAL,gain*10,&actual)!=LS_RADIO_OK)return false;
            if(actual!=s->gain_step*10)s->gain_changes++;
            clips=0;
            backoffs++;
        }
    }
    /* A single SSS still needs a second observation. Its frame prediction
       gives the next attempts a better chance than blind phase coverage. */
    if(!tracked(s,target) && !scan_stop(s)){
        const lte_looks_cell_t *candidate=strongest_sighting(s,target);
        for(int attempt=0;candidate && attempt<PBCH_TRIES && !scan_stop(s);attempt++){
            appoint(s,candidate,NULL,NULL);
            if(tracked(s,target))break;
        }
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
        for(int k=0;k<PBCH_TRIES && cell->mibs<2 && !scan_stop(s);k++)
            appoint(s,cell,NULL,NULL);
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
            for(int k=0;cell && k<PBCH_TRIES && cell->mibs<2 && !scan_stop(s);k++)
                appoint(s,cell,NULL,NULL);
            if(cell && cell->mibs>=2 && !scan_stop(s)){
                memset(&s->soft,0,sizeof(s->soft));
                memset(&s->result,0,sizeof(s->result));
                s->result.count=1;
                cell_seen_t *row=&s->result.cell[0];
                *row=(cell_seen_t){.pci=cell->pci,.tdd=cell->tdd,.cfo_hz=cell->cfo_hz,.level_dbfs=-200,
                                   .mib=cell->mib,.mib_read=true,.mib_sure=true};
                for(int k=0;k<SIB1_TRIES && !row->sib1_read && !scan_stop(s);k++){
                    float pilot=NAN;
                    if(!appoint(s,cell,row,&pilot))continue;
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
                              .gain_mode=nr?LS_RADIO_GAIN_MANUAL:LS_RADIO_GAIN_AUTO,.gain_tenths_db=490}, actual;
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
                int priority=hz%1000000==0?0:hz%500000==0?1:2;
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
    printf("CELL_C6 %s looks=%u clipped=%u pss_candidates=%u sss_matches=%u pbch_crc=%u sync=%u mib=%u sib1_tries=%u sib1=%u missed=%u gain_min=%d gain_max=%d gain_changes=%u phase_mask=%u",
           nr?"NR":"LTE",s->looks,s->clipped,s->pss_looks,s->sss_looks,s->pbch_looks,s->sync,s->mib,s->sib,s->named,s->missed,
           s->gain_min,s->gain_max,s->gain_changes,s->phase_bins);
    if(s->max_power)printf(" strongest_ac_dbfs=%.1f",10*log10(s->max_power));
    puts("");
    heap_caps_free(s);
    return message;
}
