/* SPDX-License-Identifier: GPL-3.0-or-later
 * Play a 10 MS/s LTE recording through the C6 sample packer, SDIO model,
 * P4 endpoint and CELL worker. Simulated centre and clock, no RF claims. */
#include "ls_test.h"
#include "c6_sdr_sim.h"
#include "cell_c6.h"
#include "cell_monitor.h"
#include "esp_timer.h"
#include <stdio.h>
#include "lte_recorded_sync.h"
#include "lte_recorded_mib.h"

#define FIXTURE_PAIRS 153600u
static uint8_t fixture[2*FIXTURE_PAIRS];
static cell_look_t acquired;
static unsigned gain_low,gain_high;

static unsigned digit(char c){return (unsigned)(c<='9'?c-'0':c-'a'+10);}
static void add_fixture(unsigned offset,const char *hex)
{
    for(unsigned i=0;hex[2*i];i++)fixture[offset+i]=(uint8_t)(16*digit(hex[2*i])+digit(hex[2*i+1]));
}
static void feed_fixture(uint32_t *out,unsigned pairs,uint64_t us)
{
    if((unsigned)S.gain<gain_low)gain_low=(unsigned)S.gain;
    if((unsigned)S.gain>gain_high)gain_high=(unsigned)S.gain;
    for(unsigned j=0;j<pairs;j++){
        const uint64_t sample=((us+6600)%80000)*16+j;
        const unsigned left=(unsigned)(sample*3/25)%FIXTURE_PAIRS;
        const unsigned right=(left+1)%FIXTURE_PAIRS;
        const int fraction=(int)(sample*3%25);
        int v[2];
        for(unsigned lane=0;lane<2;lane++){
            int a=fixture[2*left+lane]-128,b=fixture[2*right+lane]-128;
            int noise=(int)(sim_rand()%7)-3;
            int scale=1+(S.gain-40)/5;
            v[lane]=((25-fraction)*a+fraction*b)*scale/25+scale*noise;
        }
        out[j]=(uint32_t)(v[0]&1023)|((uint32_t)(-v[1]&1023)<<10)|((uint32_t)S.gain<<20);
    }
}
static bool fixture_cancel(void *ctx){(void)ctx;ls_shim_time_set(S.now);return false;}
static void fixture_progress(unsigned phase,unsigned i,unsigned n,uint32_t hz)
{(void)phase;(void)i;(void)n;(void)hz;fixture_cancel(NULL);}
static void fixture_found(uint32_t hz,const cell_look_t *look){(void)hz;acquired=*look;}

LS_CASE(recorded_sync_and_pbch_cross_gain_without_confirming_a_replayed_sfn)
{
    memset(fixture,128,sizeof(fixture));
    for(unsigned i=0;i<sizeof(recorded_sync)/sizeof(*recorded_sync);i++)
        add_fixture(recorded_sync[i].offset,recorded_sync[i].hex);
    for(unsigned i=0;i<sizeof(recorded_mib)/sizeof(*recorded_mib);i++)
        add_fixture(recorded_mib[i].offset,recorded_mib[i].hex);
    sim_begin();S.replay=feed_fixture;sim_sleep(0);
    ls_c6_sdr_tick();fixture_cancel(NULL);
    gain_low=79;gain_high=0;
    S.claim=LS_C6_SDR_ASK;
    S.who="wireless listener";
    cell_c6_io_t io={.stop=fixture_cancel,.progress=fixture_progress,.found=fixture_found};
    LS_EQ_STR(cell_c6_scan(2150000000u,&io),"C6 receiver unavailable or busy");
    LS_CHECK(!S.pauses && S.listening && !S.radio.taken);
    io.pause_allowed=true;
    LS_EQ_STR(cell_c6_scan(2150000000u,&io),"C6 search done");
    LS_CHECK(gain_low<gain_high);
    LS_CHECK(acquired.count>0);
    if(acquired.count){
        LS_EQ_INT(acquired.cell[0].pci,301);
        /* A short fixture loop repeats the same broadcast frame numbers on
           the simulated clock. CRCs decode, but its SFN cannot be confirmed. */
        LS_CHECK(!acquired.cell[0].mib_sure);
        LS_EQ_INT(acquired.cell[0].mib.n_rb,100);
        LS_CHECK(!acquired.cell[0].sib1_read);
    }
    LS_CHECK(S.listening && !S.radio.taken && S.resumes==S.pauses);
}

static unsigned burst_number,lower_gain;
static void clip_after_fit(uint32_t *out,unsigned pairs,uint64_t us)
{
    (void)us;
    ++burst_number;
    if(S.gain<40)++lower_gain;
    for(unsigned i=0;i<pairs;i++){
        int v=i%2?50:-50;
        if(!i && burst_number>1 && S.gain>=40)v=511;
        out[i]=(uint32_t)(v&1023)|((uint32_t)S.gain<<20);
    }
}

LS_CASE(two_late_rail_hits_reduce_gain_without_restarting_the_search)
{
    sim_begin();S.replay=clip_after_fit;sim_sleep(0);
    ls_c6_sdr_tick();fixture_cancel(NULL);
    burst_number=lower_gain=0;
    cell_c6_io_t io={.stop=fixture_cancel,.progress=fixture_progress,.found=fixture_found,.pause_allowed=true};
    LS_EQ_STR(cell_c6_scan(2150000000u,&io),"C6 search done");
    LS_CHECK(lower_gain>0 && lower_gain<burst_number);
    LS_CHECK(!S.radio.taken);
}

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
        out[j]=(v[0]&1023)|((-v[1]&1023)<<10)|((unsigned)S.gain<<20);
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
    unsigned reads=0;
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
        if(!cells.cell[0].mib_sure)LS_CHECK(!cells.cell[0].sib1_read);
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
    LS_CHECK(reads>=1);
}
#endif
