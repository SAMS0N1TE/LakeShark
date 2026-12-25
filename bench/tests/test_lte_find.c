/* LS_TEST_SOURCES: ${APP}/cell/lte_crs.c ${APP}/cell/lte_sync.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_resample.c */
/* LS_TEST_INCLUDE: ${APP}/cell */
#include "ls_test.h"
#ifdef LS_CELL_RECORDINGS
#include "expected.h"
#endif
#include "lte_crs.h"
#include "lte_mib.h"
#include "lte_sib1.h"
#include "lte_resample.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *raw,*iq; size_t samples,n; uint32_t rate; } recording_t;
static void narrow(recording_t *r)
{
    r->n=lte_resample_count(r->samples,r->rate);
    if(!r->iq)r->iq=malloc(2*r->n);
    void *ws=malloc(lte_resample_workspace_size());LS_CHECK(r->iq && ws);
    LS_CHECK(lte_resample_u8(r->raw,r->samples,r->rate,r->iq,r->n,ws,NULL,NULL)==r->n);
    free(ws);
}
static void load(const char *name,recording_t *r)
{
    char path[512];snprintf(path,sizeof(path),"%s/%s",LS_CELL_RECORDINGS,name);
    FILE *f=fopen(path,"rb");LS_CHECK(f);
    fseek(f,0,SEEK_END);long bytes=ftell(f);rewind(f);
    memset(r,0,sizeof(*r));
    r->raw=malloc((size_t)bytes);r->samples=(size_t)bytes/2;r->rate=10000000;
    LS_CHECK(r->raw && fread(r->raw,1,(size_t)bytes,f)==(size_t)bytes);fclose(f);
    narrow(r);
}
static void drop(recording_t *r){free(r->raw);free(r->iq);}
static int find(const recording_t *r,lte_cell_found_t *out)
{
    void *ws=malloc(lte_cells_workspace_size());LS_CHECK(ws);
    int n=lte_cells_find(r->iq,r->n,ws,out,LTE_CELLS_MAX,NULL,NULL,0,40000);
    free(ws);return n;
}
static bool mib_of(const recording_t *r,const lte_cell_found_t *c,lte_mib_result_t *m,bool *certain)
{
    void *ws=malloc(lte_mib_workspace_size());LS_CHECK(ws);
    bool ok=*certain=lte_mib_confirm(r->iq,r->n,c->pci,c->frame_start,c->cfo_hz,ws,m,NULL,NULL);
    if(!ok)ok=lte_mib_combine(r->iq,r->n,c->pci,c->frame_start,c->cfo_hz,ws,m,certain,NULL,NULL);
    free(ws);return ok;
}
static bool sib1_of(const recording_t *r,const lte_cell_found_t *c,const lte_mib_result_t *m,
                    lte_sib1_memory_t *keep,uint32_t channel,lte_sib1_result_t *out)
{
    lte_sync_result_t s={.pci=c->pci,.cfo_hz=c->cfo_hz};
    void *ws=malloc(lte_sib1_workspace_size());LS_CHECK(ws);
    double at=lte_resample_input_position(c->frame_start,r->rate);
    bool ok=keep?lte_sib1_find_more(r->raw,r->samples,r->rate,&s,m,at,ws,keep,channel,out,NULL,NULL):
        lte_sib1_find(r->raw,r->samples,r->rate,&s,m,at,ws,out,NULL,NULL);
    free(ws);return ok;
}
/* Two sectors of one mast share their timing. PSS and SSS pick the one
 * whose reference signals are 7 dB under those of the other, which can be read. */
LS_CASE(the_readable_sector_is_found_where_sync_names_its_neighbour)
{
    recording_t r;load("pc-751-10ms-40ms.cu8",&r);
    void *ws=malloc(lte_sync_workspace_size());lte_sync_result_t old;
    LS_CHECK(lte_sync_find(r.iq,r.n,ws,&old,NULL,NULL));LS_EQ_INT(old.pci,REC751_BESIDE);free(ws);
    lte_cell_found_t c[LTE_CELLS_MAX];int n=find(&r,c);
    LS_CHECK(n>=1);LS_EQ_INT(c[0].pci,REC751_PCI);
    LS_CHECK(c[0].cfo_hz>50 && c[0].cfo_hz<250);
    LS_CHECK(c[0].sinr_db>1 && c[0].sinr_db<8 && c[0].level_dbfs<-30 && c[0].level_dbfs>-60);
    lte_mib_result_t m;bool certain;lte_sib1_result_t s;
    LS_CHECK(mib_of(&r,&c[0],&m,&certain));LS_CHECK(certain);
    LS_EQ_INT(m.n_rb,50);LS_EQ_INT(m.antenna_ports,4);
    LS_CHECK(sib1_of(&r,&c[0],&m,NULL,0,&s));
    char net[56];lte_sib1_operators(&s.info,net,sizeof(net));LS_EQ_STR(net,"311-480");
    LS_EQ_INT(s.info.tac,REC751_AREA);LS_EQ_INT(s.info.cell_id,REC751_CELL);
    drop(&r);
}
LS_CASE(three_cells_of_one_channel_are_each_read)
{
    recording_t r;load("pc-763-10ms-40ms.cu8",&r);
    lte_cell_found_t c[LTE_CELLS_MAX];int n=find(&r,c);unsigned seen=0,named=0;
    for(int i=0;i<n;i++) {
        lte_mib_result_t m;bool certain;lte_sib1_result_t s;
        LS_CHECK(c[i].pci==REC763_A || c[i].pci==REC763_B || c[i].pci==REC763_C);
        if(i)LS_CHECK(c[i].share<=c[i-1].share);
        LS_CHECK(mib_of(&r,&c[i],&m,&certain));LS_EQ_INT(m.n_rb,50);
        seen|=c[i].pci==REC763_A?1:c[i].pci==REC763_B?2:4;
        if(!sib1_of(&r,&c[i],&m,NULL,0,&s))continue;
        LS_EQ_INT(s.info.tac,REC763_AREA);
        LS_EQ_INT(s.info.cell_id,c[i].pci==REC763_A?REC763_A_CELL:REC763_B_CELL);named++;
    }
    LS_EQ_INT(seen,7);LS_EQ_INT(named,2);
    drop(&r);
}
LS_CASE(a_strong_cell_stands_alone)
{
    recording_t r;load("pc-739-10ms-80ms.cu8",&r);
    lte_cell_found_t c[LTE_CELLS_MAX];
    LS_EQ_INT(find(&r,c),1);LS_EQ_INT(c[0].pci,REC739_PCI);LS_CHECK(c[0].sinr_db>15);
    drop(&r);
}
static void add_noise(recording_t *r,const uint8_t *clean,float sigma,unsigned seed)
{
    ls_rng_t g;ls_rng_seed(&g,seed);
    for(size_t n=0;n<2*r->samples;n++) {
        float v=clean[n]+sigma*ls_rng_noise(&g)/.289f;
        r->raw[n]=(uint8_t)(v<0?0:v>255?255:v+.5f);
    }
    narrow(r);
}
/* The same second of air under fresh noise each time stands for looks at one
 * cell seconds apart: alone none gives SIB1, together they do. */
LS_CASE(looks_that_each_fail_add_up_to_sib1)
{
    recording_t r;load("pc-739-10ms-80ms.cu8",&r);
    /* One occasion per look, so no look can add up on its own. */
    r.samples=300000;
    uint8_t *clean=malloc(2*r.samples);memcpy(clean,r.raw,2*r.samples);narrow(&r);
    lte_cell_found_t c[LTE_CELLS_MAX];LS_CHECK(find(&r,c)>=1);
    lte_mib_result_t m;bool certain;LS_CHECK(mib_of(&r,&c[0],&m,&certain));
    float sigma=8;lte_sib1_result_t s;int alone=1;
    /* The noise at which four separate looks fail. */
    for(;sigma<60 && alone;sigma*=1.12f) {
        alone=0;
        for(unsigned k=0;k<4;k++){add_noise(&r,clean,sigma,100+k);alone+=sib1_of(&r,&c[0],&m,NULL,0,&s);}
        if(!alone)break;
    }
    LS_CHECK(!alone);
    lte_sib1_memory_t *keep=calloc(1,sizeof(*keep));bool got=false;int looks=0;
    while(!got && looks<16){add_noise(&r,clean,sigma,100+(unsigned)looks);got=sib1_of(&r,&c[0],&m,keep,1,&s);looks++;}
    printf("  sigma %.1f: SIB1 after %d looks, %d added\n",(double)sigma,looks,s.combined);
    LS_CHECK(got);LS_CHECK(looks>1);LS_CHECK(s.combined>1);LS_EQ_INT(s.info.cell_id,REC739_CELL);
    LS_EQ_INT(keep->bits,0);
    /* What was added for one channel or cell never helps another. */
    keep->pci=c[0].pci;keep->channel=1;keep->bits=100;keep->combined=3;
    LS_CHECK(!sib1_of(&r,&c[0],&m,keep,2,&s) || s.combined==1);
    LS_CHECK(keep->channel==2 || keep->channel==0);
    free(keep);free(clean);drop(&r);
}
LS_CASE(a_message_sent_four_times_is_read_under_more_noise)
{
    recording_t r;load("pc-739-10ms-80ms.cu8",&r);
    uint8_t *clean=malloc(2*r.samples);memcpy(clean,r.raw,2*r.samples);
    lte_cell_found_t c[LTE_CELLS_MAX];LS_CHECK(find(&r,c)>=1);
    void *ws=malloc(lte_mib_workspace_size());int single=0,summed=0;
    for(unsigned k=0;k<8;k++) {
        lte_mib_result_t m;bool certain;
        add_noise(&r,clean,36+3.f*k,7+k);
        single+=lte_mib_confirm(r.iq,r.n,c[0].pci,c[0].frame_start,c[0].cfo_hz,ws,&m,NULL,NULL);
        if(lte_mib_combine(r.iq,r.n,c[0].pci,c[0].frame_start,c[0].cfo_hz,ws,&m,&certain,NULL,NULL)) {
            summed++;LS_EQ_INT(m.n_rb,50);LS_EQ_INT(m.antenna_ports,2);
            LS_EQ_INT((m.sfn-m.first_frame+1024)%1024,241);
        }
        LS_CHECK(!lte_mib_combine(r.iq,r.n,(c[0].pci+7)%504,c[0].frame_start,c[0].cfo_hz,ws,&m,&certain,NULL,NULL));
        LS_CHECK(!certain);
    }
    printf("  confirm %d of 8, combine %d of 8\n",single,summed);
    LS_CHECK(summed>single);
    free(ws);free(clean);drop(&r);
}
static bool stop_after(void *arg){return --*(int *)arg<=0;}
LS_CASE(noise_silence_short_and_cancelled_searches_find_nothing)
{
    enum{N=57600};
    uint8_t *iq=malloc(2*N);void *ws=malloc(lte_cells_workspace_size());lte_cell_found_t c[LTE_CELLS_MAX];
    for(unsigned seed=1;seed<=5;seed++) {
        ls_rng_t g;ls_rng_seed(&g,seed);
        for(int n=0;n<2*N;n++)iq[n]=(uint8_t)(127.5f+24.f*ls_rng_noise(&g)/.289f);
        LS_EQ_INT(lte_cells_find(iq,N,ws,c,LTE_CELLS_MAX,NULL,NULL,0,40000),0);
    }
    memset(iq,128,2*N);
    LS_EQ_INT(lte_cells_find(iq,N,ws,c,LTE_CELLS_MAX,NULL,NULL,0,40000),0);
    LS_EQ_INT(lte_cells_find(iq,20000,ws,c,LTE_CELLS_MAX,NULL,NULL,0,40000),0);
    LS_EQ_INT(lte_cells_find(NULL,N,ws,c,LTE_CELLS_MAX,NULL,NULL,0,40000),0);
    LS_EQ_INT(lte_cells_find(iq,N,ws,c,0,NULL,NULL,0,40000),0);
    recording_t r;load("pc-751-10ms-40ms.cu8",&r);
    for(int when=1;when<60;when+=11) {
        int left=when;
        LS_EQ_INT(lte_cells_find(r.iq,r.n,ws,c,LTE_CELLS_MAX,stop_after,&left,0,40000),0);
    }
    /* At most what the caller has room for, the strongest first. */
    LS_EQ_INT(lte_cells_find(r.iq,r.n,ws,c,1,NULL,NULL,0,40000),1);LS_EQ_INT(c[0].pci,REC751_PCI);
    /* A window on the known clock finds the same cell. */
    LS_CHECK(lte_cells_find(r.iq,r.n,ws,c,LTE_CELLS_MAX,NULL,NULL,0,5000)>=1);LS_EQ_INT(c[0].pci,REC751_PCI);
    drop(&r);free(iq);free(ws);
}
