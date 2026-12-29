/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_look.h"
#include "lte_resample.h"
#include <math.h>
#include <string.h>

#define NARROW 1920000u
#define LOOK_MS 80
#define SHORTEST 38400                  /* 20 ms at the narrow rate */
/* Below this the control channel has not been read here, however many looks. */
#define SIB1_SINR_DB (-7.f)

static size_t aligned(size_t n){return (n+63)&~(size_t)63;}
static size_t larger(size_t a,size_t b){return a>b?a:b;}
static size_t stage_size(void)
{
    return aligned(larger(larger(lte_cells_workspace_size(),lte_sync_workspace_size()),
        larger(larger(lte_mib_workspace_size(),lte_sib1_workspace_size()),lte_resample_workspace_size())));
}
static size_t raw_samples(uint32_t rate){return (size_t)((uint64_t)rate*LOOK_MS/1000);}
size_t cell_look_workspace_size(uint32_t rate)
{
    return stage_size()+(rate==NARROW?0:2*lte_resample_count(raw_samples(rate),rate));
}
static lte_sib1_memory_t *remember(cell_look_memory_t *m,int pci,uint32_t hz)
{
    int at=0;
    if(!m)return NULL;
    for(int i=0;i<CELL_LOOK_MEMORIES;i++) {
        if(m->cell[i].bits && m->cell[i].pci==pci && m->cell[i].channel==hz){at=i;break;}
        if(m->used[i]<m->used[at])at=i;
    }
    m->used[at]=++m->clock;
    return &m->cell[at];
}
static uint32_t now(const cell_look_io_t *io){return io->ms?io->ms():0;}
bool cell_look(const uint8_t *raw,size_t samples,uint32_t rate,uint32_t hz,unsigned duplex,
               int cfo_centre,int cfo_span,void *workspace,cell_look_memory_t *memory,
               const cell_look_io_t *io,cell_look_t *out)
{
    memset(out,0,sizeof(*out));
    if(!raw || !workspace)return false;
    if(samples>raw_samples(rate))samples=raw_samples(rate);
    const uint8_t *iq=raw;size_t n=samples;float scale_db=0;
    uint32_t began=now(io);
    if(rate!=NARROW) {
        if(io->step)io->step(CELL_STEP_FILTER);
        uint8_t *room=(uint8_t *)workspace+stage_size();
        n=lte_resample_u8(raw,samples,rate,room,lte_resample_count(samples,rate),workspace,io->yield,io->arg);
        if(!n)return false;
        scale_db=20*log10f(lte_resample_scale(workspace));
        iq=room;
        out->resample_ms=now(io)-began;
    }
    if(n<SHORTEST)return false;
    if(io->step)io->step(CELL_STEP_FIND);
    began=now(io);
    if(duplex&LTE_SYNC_FDD) {
        lte_cell_found_t found[LTE_CELLS_MAX];
        out->count=lte_cells_find(iq,n,workspace,found,LTE_CELLS_MAX,io->yield,io->arg,cfo_centre,cfo_span);
        for(int i=0;i<out->count;i++)out->cell[i]=(cell_seen_t){.pci=found[i].pci,.cfo_hz=found[i].cfo_hz,
            .frame_start=found[i].frame_start,.sinr_db=found[i].sinr_db,.level_dbfs=found[i].level_dbfs-scale_db};
    }
    if(!out->count && (duplex&LTE_SYNC_TDD) && !(io->yield && io->yield(io->arg))) {
        /* The reference signal search knows the FDD frame only. */
        lte_sync_result_t r;float db;
        if(lte_sync_find_duplex(iq,n,workspace,&r,io->yield,io->arg,LTE_SYNC_TDD)) {
            int start=lte_sync_frame_start(workspace);
            bool level=lte_mib_crs_power(iq,n,r.pci,start,r.cfo_hz,workspace,&db);
            out->cell[out->count++]=(cell_seen_t){.pci=r.pci,.cfo_hz=r.cfo_hz,.frame_start=start,.tdd=true,
                .level_dbfs=level?db-scale_db:-200};
        }
    }
    out->find_ms=now(io)-began;
    for(int i=0;i<out->count;i++) {
        cell_seen_t *c=&out->cell[i];
        if(io->yield && io->yield(io->arg))goto stopped;
        if(io->step)io->step(CELL_STEP_MIB);
        began=now(io);
        c->mib_read=c->mib_sure=lte_mib_confirm(iq,n,c->pci,c->frame_start,c->cfo_hz,workspace,&c->mib,io->yield,io->arg);
        if(!c->mib_read && !c->tdd)
            c->mib_read=lte_mib_combine(iq,n,c->pci,c->frame_start,c->cfo_hz,workspace,&c->mib,&c->mib_sure,io->yield,io->arg);
        out->mib_ms+=now(io)-began;
        if(rate==NARROW || !c->mib_read)continue;
        if(io->yield && io->yield(io->arg))goto stopped;
        if(io->step)io->step(CELL_STEP_SIB1);
        began=now(io);
        lte_sync_result_t cell={.pci=c->pci,.cfo_hz=c->cfo_hz,.tdd=c->tdd};
        lte_sib1_memory_t *kept=c->mib_sure?remember(memory,c->pci,hz):NULL;
        const double at=lte_resample_input_position(c->frame_start,rate);
        c->sib1_tried=true;
        c->sib1_read=kept?lte_sib1_find_more(raw,samples,rate,&cell,&c->mib,at,workspace,kept,hz,&c->sib1,io->yield,io->arg):
            lte_sib1_find(raw,samples,rate,&cell,&c->mib,at,workspace,&c->sib1,io->yield,io->arg);
        out->sib1_ms+=now(io)-began;
        if(c->sib1_read)c->mib_sure=true;
        else if(c->tdd || c->sinr_db>=SIB1_SINR_DB)out->unread++;
    }
    /* Without a MIB yet, a cell this strong still has one to give. */
    for(int i=0;i<out->count;i++)if(rate!=NARROW && !out->cell[i].mib_read && out->cell[i].sinr_db>=SIB1_SINR_DB)out->unread++;
    if(io->yield && io->yield(io->arg))goto stopped;
    return true;
stopped:
    memset(out,0,sizeof(*out));
    return false;
}

/* Discovery already supplied the cell and oscillator estimate. The name pass
 * needs only a fresh frame clock, so the centre look starts at that CFO and
 * skips the wide-channel SIB1 transform. */
static bool rtl_frame(const uint8_t *iq,size_t samples,int pci,int cfo,bool tdd,
                      void *workspace,const cell_rtl_name_io_t *io,cell_seen_t *cell)
{
    const uint32_t rate=CELL_RTL_NAME_RATE;
    const size_t limit=rate/1000*48;
    if(samples>limit)samples=limit;
    uint8_t *narrow=(uint8_t *)workspace+stage_size();
    size_t n=lte_resample_u8(iq,samples,rate,narrow,lte_resample_count(samples,rate),workspace,io->stop,io->arg);
    if(n<38400)return false;
    const float scale_db=20*log10f(lte_resample_scale(workspace));
    cell->pci=pci;cell->tdd=tdd;cell->level_dbfs=-200;
    bool found=false;
    if(tdd) {
        lte_sync_seen_t sync[LTE_SYNC_MAX_CELLS];
        const int count=lte_sync_look(narrow,19200,workspace,sync,LTE_SYNC_MAX_CELLS,io->stop,io->arg,LTE_SYNC_TDD,cfo,0);
        for(int i=0;i<count;i++)if(sync[i].pci==pci) {
            cell->frame_start=sync[i].frame_start;
            while(cell->frame_start<0)cell->frame_start+=19200;
            cell->cfo_hz=sync[i].cfo_hz;
            found=true;break;
        }
    } else {
        lte_cell_found_t sync[LTE_CELLS_MAX];
        for(int pass=0;pass<2 && !found;pass++) {
            const size_t length=pass?n:38400;
            int count=lte_cells_find(narrow,length,workspace,sync,LTE_CELLS_MAX,io->stop,io->arg,cfo,pass?5000:0);
            for(int i=0;i<count;i++)if(sync[i].pci==pci) {
                cell->frame_start=sync[i].frame_start;cell->cfo_hz=sync[i].cfo_hz;
                cell->level_dbfs=sync[i].level_dbfs-scale_db;cell->sinr_db=sync[i].sinr_db;
                found=true;break;
            }
        }
    }
    if(!found)return false;
    cell->mib_sure=lte_mib_confirm(narrow,n,pci,cell->frame_start,cell->cfo_hz,workspace,&cell->mib,io->stop,io->arg);
    if(!cell->mib_sure && !tdd)
        lte_mib_combine(narrow,n,pci,cell->frame_start,cell->cfo_hz,workspace,&cell->mib,&cell->mib_sure,io->stop,io->arg);
    cell->mib_read=cell->mib_sure;
    return cell->mib_sure;
}

bool cell_look_rtl_name(const cell_rtl_name_io_t *io,uint32_t hz,int pci,int cfo,bool tdd,
                       void *workspace,cell_look_t *out)
{
    const uint32_t rate=CELL_RTL_NAME_RATE;
    const size_t samples=rate/1000*CELL_RTL_NAME_MS;
    int64_t stamp;
    memset(out,0,sizeof(*out));
    if(io->diag)*io->diag=(cell_rtl_name_diag_t){0};
    const uint8_t *iq=io->read(io->arg,hz,&stamp);
    cell_seen_t *cell=&out->cell[0];
    if(!iq || !rtl_frame(iq,samples,pci,cfo,tdd,workspace,io,cell))return false;
    out->count=1;
    double frame_sample=lte_resample_input_position(cell->frame_start,rate);
    int rb=cell->mib.n_rb;
    if(rb<=15) {
        const lte_sync_result_t sync={.pci=pci,.cfo_hz=cell->cfo_hz,.tdd=tdd};
        cell->sib1_read=lte_sib1_find(iq,samples,rate,&sync,&cell->mib,frame_sample,workspace,&cell->sib1,io->stop,io->arg);
        if(cell->sib1_read)return true;
    }
    /* Up to eleven RBs in the useful part of each 2.4 MS/s capture. A narrow
     * cell already got its complete read in the centre pass. */
    int slices=(rb+10)/11;
    if(slices<=1)return false;
    const int64_t period=80000;
    int64_t frame_stamp=stamp+llround(1e6*frame_sample/rate);
    int base_sfn=(cell->mib.sfn-cell->mib.first_frame+1024)%1024;
    for(int pass=0;pass<4;pass++) {
        if(!lte_sib1_slices_begin(workspace,&cell->mib,pci,tdd))return false;
        int frames=(base_sfn&1)+2*pass;
        int sfn=(base_sfn+frames)%1024;
        int64_t target=frame_stamp+10000*frames+5000;
        bool ready=true;
        for(int i=0;i<slices;i++) {
            if(io->stop && io->stop(io->arg))return false;
            if(io->progress)io->progress(io->arg,(unsigned)i+1,(unsigned)slices,(unsigned)pass+1);
            int first=12*(i*rb/slices),end=12*((i+1)*rb/slices);
            int offset=(first+end-12*rb)/2;
            iq=io->read(io->arg,(uint32_t)((int64_t)hz+offset*15000),&stamp);
            if(!iq)return false;
            /* The capture exceeds one SIB1 period, with room to search
             * either side of its predicted position and still keep a full subframe. */
            int64_t relative=(target-stamp-3500)%period;
            if(relative<0)relative+=period;
            double predicted=(relative+3500)*(rate/1e6);
            if(!lte_sib1_slice(workspace,iq,samples,rate,predicted,(int)(rate/400),offset,
                               cell->cfo_hz,first,end,io->stop,io->arg)){ready=false;break;}
        }
        if(!ready)continue;
        bool grant_ok;
        cell->sib1_read=lte_sib1_slices_end(workspace,sfn,&cell->sib1,&grant_ok,io->stop,io->arg);
        if(io->diag){io->diag->complete_grids++;io->diag->valid_grants+=grant_ok;}
        if(cell->sib1_read)return true;
    }
    return false;
}
