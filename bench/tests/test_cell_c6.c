/* SPDX-License-Identifier: GPL-3.0-or-later
 * Play a 10 MS/s LTE recording through the C6 sample packer, SDIO model,
 * P4 endpoint and CELL worker. Simulated centre and clock, no RF claims. */
#include "ls_test.h"
#include "c6_sdr_sim.h"
#include "cell_c6.h"
#include "cell_monitor.h"
#include "esp_timer.h"
#include <stdio.h>
#ifdef LS_CELL_RECORDINGS
#include "expected.h"
static uint8_t raw[1600000];
static int phase;
static cell_look_t cells;
static bool cancel_on_name, cancelled, saw_name;
static const uint32_t center=2150000000u;
static void feed(uint32_t *out,unsigned pairs,uint64_t us)
{
    for(unsigned j=0;j<pairs;j++){
        unsigned sample=((us+phase)%80000)*16+j;
        int v[2];
        for(unsigned k=0;k<2;k++){
            unsigned p=sample*5/8%800000,q=(p+1)%800000,f=sample*5%8;
            v[k]=((8-f)*raw[2*p+k]+f*raw[2*q+k]+1)/2-512;
        }
        out[j]=(v[0]&1023)|((-v[1]&1023)<<10)|(49u<<20);
    }
}
static bool stop(void *ctx){ls_shim_time_set(S.now);return ctx!=&cells || cancelled;}
static void progress(unsigned p,unsigned i,unsigned total,uint32_t hz)
{
    (void)hz;stop(NULL);
    if(p==CELL_PH_NAMES){
        LS_EQ_INT(i,1);LS_EQ_INT(total,1);
        LS_CHECK(cells.count && cells.cell[0].mib_sure && !cells.cell[0].sib1_read);
        saw_name=true;
        cancelled=cancel_on_name;
    }
}
static void found(uint32_t hz,const cell_look_t *look){(void)hz;cells=*look;}
LS_CASE(recorded_sync_and_identity_cross_the_link)
{
    FILE *f=fopen(LS_CELL_RECORDINGS "/pc-739-10ms-80ms.cu8","rb");
    LS_CHECK(f);
    if(!f)return;
    LS_EQ_INT(fread(raw,1,sizeof(raw),f),sizeof(raw));
    fclose(f);
    cell_c6_io_t io={.stop=stop,.arg=&cells,.progress=progress,.found=found};
    /* The loop resets SFN every 80 ms. Transfer time changes which
     * alignment can confirm the MIB. Check both outcomes and compare
     * every successful decode with the recording. */
    const int phases[]={0,50000};
    unsigned reads=0,unconfirmed=0;
    for(unsigned i=0;i<sizeof(phases)/sizeof(phases[0]);i++){
        phase=phases[i];
        saw_name=false;
        sim_begin();S.replay=feed;sim_sleep(0);
        ls_c6_sdr_tick();stop(NULL);
        memset(&cells,0,sizeof(cells));
        const char *result=cell_c6_scan(center,&io);
        ls_note("%s %d cells=%d MIB=%d SIB=%d",result,phase,cells.count,cells.cell[0].mib_sure,cells.cell[0].sib1_read);
        LS_CHECK(S.listening && !S.radio.taken && S.resumes==S.pauses);
        LS_EQ_STR(result,"C6 search done");
        LS_CHECK(cells.count>0);
        if(!cells.count)continue;
        if(!cells.cell[0].mib_sure){
            unconfirmed++;
            LS_CHECK(!cells.cell[0].sib1_read);
        }
        LS_EQ_INT(saw_name,cells.cell[0].mib_sure);
        if(cells.cell[0].sib1_read){
            reads++;
            LS_CHECK(cells.cell[0].mib_sure);
            LS_CHECK(cells.cell[0].sib1.info.cell_id==REC739_CELL);
            LS_CHECK(cells.cell[0].sib1.info.tac==REC739_AREA);
            const int good_phase=phase;
            sim_begin();S.replay=feed;sim_sleep(0);phase=good_phase;
            ls_c6_sdr_tick();stop(NULL);
            memset(&cells,0,sizeof(cells));
            saw_name=false;cancel_on_name=true;
            LS_EQ_STR(cell_c6_scan(center,&io),"C6 search stopped");
            LS_CHECK(saw_name && cells.cell[0].mib_sure && !cells.cell[0].sib1_read);
            LS_CHECK(S.listening && !S.radio.taken && S.resumes==S.pauses);
            cancel_on_name=cancelled=false;
        }
    }
    LS_EQ_INT(reads,1);
    LS_EQ_INT(unconfirmed,1);
}
#endif
