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
