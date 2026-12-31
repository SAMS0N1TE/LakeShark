/* LS_TEST_SOURCES: ${APP}/cell/lap_lte.c ${APP}/cell/lte_resample.c ${APP}/cell/lte_looks.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c */
/* LS_TEST_INCLUDE: ${APP}/cell */
/* Cells out of looks of a millisecond. The signal is made up from the standard's
   own sequences, the broadcast in it is the published one test_lte_mib uses. */
#include "ls_test.h"
#include "../../components/lakeshark/apps/cell/lte_sync.c"
#include "lte_looks.h"
#include "lte_recorded_mib.h"
#include "lte_recorded_sync.h"
#include "../../app-sdk/lib/lap_lte.h"
#include <stdlib.h>

#define SAMPLES 76800                   /* 40 ms, cut from anywhere */
#define LOOK 1950                       /* what 16,380 pairs at 16 MS/s leave */
static workspace_t *ref;
static void symbol(cx *acc,int at,const cx *t,float gain,int cfo)
{
    for(int n=-9;n<128;n++) {
        if(at+n<0 || at+n>=SAMPLES)continue;
        cx v=mul((cx){t[(n+128)%128].r*gain,t[(n+128)%128].i*gain},cis((float)(6.283185307179586*fmod((double)cfo*(at+n)/1920000.,1.))));
        acc[at+n].r+=v.r;acc[at+n].i+=v.i;
    }
}
static void add_cell(cx *acc,int pci,int frame,float gain,int cfo,bool tdd)
{
    const int nid2=pci%3,gap=tdd?412:137,first=frame+(tdd?2204:832);
    for(int h=-2;first+h*9600<SAMPLES;h++) {
        cx sss[128];memset(sss,0,sizeof(sss));
        for(int k=0;k<62;k++)sss[lte_fft_at(128,k<31?97+k:k-30)]=(cx){(float)ref->sss[nid2][2*(pci/3)+(h&1)][k],0};
        to_time(sss,128,ref->tw+3*N/4);
        symbol(acc,first+h*9600-gap,sss,gain,cfo);symbol(acc,first+h*9600,ref->td[nid2],gain,cfo);
    }
}
static void quantise(const cx *acc,uint8_t *iq,float sigma,unsigned seed)
{
    ls_rng_t r;ls_rng_seed(&r,seed);
    for(int n=0;n<SAMPLES;n++) {
        float i=acc[n].r+sigma*ls_rng_noise(&r)/.289f+127.5f,q=acc[n].i+sigma*ls_rng_noise(&r)/.289f+127.5f;
        iq[2*n]=(uint8_t)(i<0?0:i>255?255:i+.5f);iq[2*n+1]=(uint8_t)(q<0?0:q>255?255:q+.5f);
    }
}
static uint32_t seed;
static int anywhere(void){seed=1664525u*seed+1013904223u;return (int)((seed>>8)%(SAMPLES-LOOK));}
static struct { uint8_t *iq; void *ws; cx *acc; } t;
static void setup(void)
{
    ref=calloc(1,sizeof(*ref));t.iq=malloc(SAMPLES*2);t.ws=malloc(lte_looks_workspace_size());t.acc=calloc(SAMPLES,sizeof(cx));
    LS_CHECK(ref && t.iq && t.ws && t.acc);sequences(ref);seed=4711;
}
static void teardown(void){free(ref);free(t.iq);free(t.ws);free(t.acc);}
static bool stop(void *arg){(void)arg;return true;}

LS_CASE(one_look_is_no_proof_and_two_that_agree_are)
{
    setup();add_cell(t.acc,411,3000,260,-7000,false);quantise(t.acc,t.iq,6,99);
    lte_looks_t l;lte_looks_begin(&l);
    /* The second half frame's pair: samples 10295..10560 after the frame. */
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*13000,LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);
    LS_EQ_UINT(l.n,1);LS_CHECK(lte_looks_cell(&l,0)==NULL);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),1);
    const lte_looks_cell_t *c=lte_looks_cell(&l,0);
    LS_CHECK(c);
    if(c){LS_EQ_INT(c->pci,411);LS_CHECK(abs(c->cfo_hz+7000)<=1000);LS_EQ_UINT(c->seen,2);LS_CHECK(!c->tdd);LS_EQ_UINT(c->mibs,0);}
    LS_CHECK(lte_looks_cell(&l,1)==NULL);LS_EQ_UINT(l.looks,2);
    /* Between the pairs there is nothing, and nothing is made of it. */
    lte_looks_begin(&l);LS_EQ_UINT(lte_looks_add(&l,t.iq+2*5000,LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);LS_EQ_UINT(l.n,0);
    teardown();
}
LS_CASE(looks_at_random_moments_find_two_sectors_and_a_tdd_cell_by_the_calculated_number)
{
    setup();
    add_cell(t.acc,411,3000,260,31000,false);add_cell(t.acc,97,3200,200,31000,false);add_cell(t.acc,200,9000,200,31000,true);
    quantise(t.acc,t.iq,6,7);
    lte_looks_t l;lte_looks_begin(&l);
    const unsigned enough=lte_looks_enough(LOOK,.95,false);
    unsigned sure=0;
    for(unsigned i=0;i<3*enough;i++){const int at=anywhere();sure=lte_looks_add(&l,t.iq+2*at,LOOK,i*40000.+at/1.92,t.ws,LTE_SYNC_FDD|LTE_SYNC_TDD,0,40000,NULL,NULL);}
    LS_EQ_UINT(sure,3);
    unsigned got=0;
    for(unsigned k=0;k<sure;k++){const lte_looks_cell_t *c=lte_looks_cell(&l,k);got|=c->pci==411 && !c->tdd?1u:c->pci==97 && !c->tdd?2u:c->pci==200 && c->tdd?4u:8u;LS_CHECK(abs(c->cfo_hz-31000)<=1500);}
    LS_EQ_UINT(got,7);
    teardown();
}
LS_CASE(the_wide_pass_confirms_a_cell_outside_the_initial_clock_search)
{
    setup();add_cell(t.acc,411,3000,260,73000,false);quantise(t.acc,t.iq,4,99);
    lte_looks_t l;lte_looks_begin(&l);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,0,t.ws,LTE_SYNC_FDD,0,35000,NULL,NULL),0);
    LS_EQ_UINT(l.sss_looks,0);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,10000,t.ws,LTE_SYNC_FDD,0,80000,NULL,NULL),0);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,20000,t.ws,LTE_SYNC_FDD,0,80000,NULL,NULL),1);
    const lte_looks_cell_t *c=lte_looks_cell(&l,0);
    LS_CHECK(c);
    if(c){LS_EQ_INT(c->pci,411);LS_CHECK(abs(c->cfo_hz-73000)<=1000);}
    LS_EQ_UINT(l.sss_looks,2);LS_EQ_UINT(l.pbch_looks,0);
    teardown();
}
LS_CASE(noise_and_a_clipped_carrier_give_no_cell)
{
    setup();quantise(t.acc,t.iq,30,1);
    lte_looks_t l;lte_looks_begin(&l);
    for(unsigned i=0;i<150;i++){const int at=anywhere();LS_EQ_UINT(lte_looks_add(&l,t.iq+2*at,LOOK,-1,t.ws,LTE_SYNC_FDD|LTE_SYNC_TDD,0,80000,NULL,NULL),0);}
    for(int n=0;n<SAMPLES;n++){t.iq[2*n]=n/7&1?255:0;t.iq[2*n+1]=n/5&1?255:0;}
    for(unsigned i=0;i<20;i++){const int at=anywhere();LS_EQ_UINT(lte_looks_add(&l,t.iq+2*at,LOOK,-1,t.ws,LTE_SYNC_FDD|LTE_SYNC_TDD,0,80000,NULL,NULL),0);}
    teardown();
}
LS_CASE(the_same_number_at_another_time_or_clock_error_is_another_sighting)
{
    setup();add_cell(t.acc,411,3000,260,0,false);quantise(t.acc,t.iq,6,3);
    lte_looks_t l;lte_looks_begin(&l);
    (void)lte_looks_add(&l,t.iq+2*3500,LOOK,1000,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,1000+10000*7+900,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);    /* 0.9 ms off its frames */
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,1000+10000*9+3,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),1);
    /* Half one can refer back to the same frame as half zero, even with
       a few samples of jitter. A frame 1 ms earlier is inconsistent. */
    lte_looks_begin(&l);
    (void)lte_looks_add(&l,t.iq+2*3500,LOOK,1000,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*13100,LOOK,5000,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);
    lte_looks_begin(&l);
    (void)lte_looks_add(&l,t.iq+2*3500,LOOK,1000,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*13100,LOOK,5997,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),1);
    lte_looks_begin(&l);
    (void)lte_looks_add(&l,t.iq+2*3500,LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    memset(t.acc,0,SAMPLES*sizeof(cx));add_cell(t.acc,411,3000,260,9000,false);quantise(t.acc,t.iq,6,3);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);LS_EQ_UINT(l.n,2);
    teardown();
}
static unsigned nibble(char c){return c<='9'?(unsigned)(c-'0'):(unsigned)(c-'a'+10);}
LS_CASE(the_broadcast_is_read_from_a_look_and_sure_after_two)
{
    setup();quantise(t.acc,t.iq,1,5);
    for(unsigned i=0;i<3;i++)for(unsigned j=0;recorded_sync[i].hex[2*j];j++)
        t.iq[recorded_sync[i].offset+j]=(uint8_t)(16*nibble(recorded_sync[i].hex[2*j])+nibble(recorded_sync[i].hex[2*j+1]));
    for(unsigned i=0;i<4;i++)for(unsigned j=0;recorded_mib[i].hex[2*j];j++)
        t.iq[recorded_mib[i].offset+j]=(uint8_t)(16*nibble(recorded_mib[i].hex[2*j])+nibble(recorded_mib[i].hex[2*j+1]));
    lte_looks_t l;lte_looks_begin(&l);
    (void)lte_looks_add(&l,t.iq+2*(7756+400),LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(l.n,1);LS_EQ_UINT(l.cell[0].mibs,1);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*(7756+19200+600),LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),1);
    const lte_looks_cell_t *c=lte_looks_cell(&l,0);
    LS_CHECK(c);
    if(c){LS_CHECK(!c->tdd);LS_EQ_UINT(c->mibs,2);LS_EQ_INT(c->mib.n_rb,100);LS_EQ_INT(c->mib.antenna_ports,2);LS_EQ_INT(c->mib.sfn,14);}
    /* A replay of the same broadcast at the next frame must not confirm it. */
    lte_looks_begin(&l);
    for(unsigned k=0;k<2;k++)
        lte_looks_add(&l,t.iq+2*(7756+400),LOOK,k*10000,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(l.cell[0].mibs,1);
    /* The second copy and the following frame agree on a new timeline.
       The next look starts 200 samples later within the frame. */
    lte_looks_add(&l,t.iq+2*(7756+19200+600),LOOK,20104,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(l.n,1);
    LS_EQ_UINT(l.cell[0].mibs,2);
    LS_EQ_INT(l.cell[0].mib.sfn,14);
    /* 676 samples of it have to be there: one that ends too early reads none. */
    lte_looks_begin(&l);(void)lte_looks_add(&l,t.iq+2*(7756+1640-LOOK),LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL);
    LS_EQ_UINT(l.n,1);LS_EQ_UINT(l.cell[0].mibs,0);
    teardown();
}
LS_CASE(how_many_looks_are_enough_and_a_look_too_short_never_is)
{
    LS_EQ_UINT(lte_looks_enough(LOOK,.95,false),26);LS_EQ_UINT(lte_looks_enough(LOOK,.95,true),90);
    LS_EQ_UINT(lte_looks_enough(3900,.95,false),11);LS_EQ_UINT(lte_looks_enough(770,.95,true),0);
    LS_EQ_UINT(lte_looks_enough(200,.95,false),0);LS_EQ_UINT(lte_looks_enough(9865+265,.95,false),2);
}
LS_CASE(a_stopped_or_impossible_look_leaves_the_rest_alone)
{
    setup();lte_looks_t l;lte_looks_begin(&l);
    LS_EQ_UINT(lte_looks_add(&l,t.iq,100,-1,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);
    add_cell(t.acc,411,3000,260,0,false);quantise(t.acc,t.iq,6,3);
    LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,-1,t.ws,LTE_SYNC_FDD,0,40000,stop,NULL),0);LS_EQ_UINT(l.n,0);
    lte_sync_seen_t s[2];
    LS_EQ_INT(lte_sync_look(NULL,LOOK,t.ws,s,2,NULL,NULL,LTE_SYNC_FDD,0,40000),0);
    LS_EQ_INT(lte_sync_look(t.iq,LOOK,t.ws,s,2,NULL,NULL,LTE_SYNC_FDD,0,90000),0);
    teardown();
}

LS_CASE(recording_is_cut_before_filtering_and_cancel_clears_results)
{
    setup();
    add_cell(t.acc,411,3000,260,3000,false);
    quantise(t.acc,t.iq,3,99);
    size_t bytes=lap_lte_workspace_size();
    void *ws=malloc(bytes);
    uint8_t *wide=malloc(2*SAMPLES*9);
    LS_CHECK(ws && wide);
    lte_looks_t l;
    for(int r=0;r<2;r++){
        uint32_t rate=r?16000000:1920000;
        size_t pairs=(uint64_t)SAMPLES*rate/1920000;
        for(size_t i=0;i<pairs;i++)
            memcpy(wide+2*i,t.iq+2*((uint64_t)i*1920000/rate),2);
        LS_CHECK(lap_lte_recording(&l,wide,pairs,rate,ws,bytes,NULL,NULL));
        const lte_looks_cell_t *c=lte_looks_cell(&l,0);
        LS_CHECK(c && c->pci==411 && c->seen>=2);
        /* 260 counts per SSS tone before the 128-point inverse transform. */
        if(c)LS_CHECK(fabsf(c->sss_dbfs-20*log10f(260.f/(128*127.5f)))<2.f);
        LS_CHECK(l.looks>=32 && l.looks<=40);
        LS_CHECK(!lap_lte_recording(&l,wide,pairs,rate,ws,bytes,stop,NULL));
        LS_CHECK(!l.looks && !l.n);
    }
    LS_CHECK(!lap_lte_recording(&l,wide,100,1920000,ws,bytes,NULL,NULL));
    LS_CHECK(!lap_lte_recording(&l,wide,SAMPLES,1920000,ws,bytes-1,NULL,NULL));
    for(int i=0;i<2;i++)LS_EQ_UINT(lte_looks_add(&l,t.iq+2*3500,LOOK,1000,t.ws,LTE_SYNC_FDD,0,40000,NULL,NULL),0);
    LS_EQ_UINT(l.looks,1);
    free(wide);free(ws);teardown();
}

LS_CASE(c6_conversion_centres_each_lane_with_one_scale)
{
    const int16_t iq[]={-768,256,1280,-768};
    uint8_t out[4]={0};
    LS_CHECK(!lap_lte_c6_cu8(iq,0,out,sizeof(out)));
    LS_CHECK(!lap_lte_c6_cu8(iq,2,out,3));
    LS_CHECK(!lap_lte_c6_cu8(iq,16381,out,sizeof(out)));
    LS_CHECK(!lap_lte_c6_cu8(NULL,2,out,sizeof(out)));
    LS_CHECK(lap_lte_c6_cu8(iq,2,out,sizeof(out))==30.f);
    LS_EQ_INT(out[0],8);
    LS_EQ_INT(out[1],188);
    LS_EQ_INT(out[2],248);
    LS_EQ_INT(out[3],68);
    LS_CHECK(lap_lte_c6_cu8(iq,1,out,sizeof(out))>0);
    LS_EQ_INT(out[0],128);
    LS_EQ_INT(out[1],128);
}
