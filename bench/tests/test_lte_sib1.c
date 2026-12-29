/* SIB1: the message parser, then the whole receive chain on recorded cells. */
#include "ls_test.h"
#ifdef LS_CELL_RECORDINGS
#include "expected.h"
#endif
#include "lte_sib1.h"
#include "lte_resample.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct { uint8_t b[64]; int n; } bits_t;
static void put(bits_t *w,unsigned value,int count)
{
    while(count--) { if((value>>count)&1)w->b[w->n/8]|=(uint8_t)(0x80>>(w->n%8)); w->n++; }
}
/* TS 36.331 SystemInformationBlockType1, two operators, no optional parts. */
static bits_t message(int mnc_digit)
{
    bits_t w={{0},0};
    put(&w,0,1);put(&w,1,1);            /* c1, systemInformationBlockType1 */
    put(&w,0,3);                        /* no p-Max, tdd-Config, extension */
    put(&w,0,1);                        /* no csg-Identity */
    put(&w,1,3);                        /* two PLMNs */
    put(&w,1,1);put(&w,3,4);put(&w,1,4);put(&w,0,4);
    put(&w,1,1);put(&w,4,4);put(&w,(unsigned)mnc_digit,4);put(&w,0,4);put(&w,1,1);
    put(&w,0,1);                        /* same MCC as the one before */
    put(&w,0,1);put(&w,0,4);put(&w,7,4);put(&w,0,1);
    put(&w,4120,16);put(&w,17946383,28);
    put(&w,1,1);put(&w,0,1);put(&w,0,1); /* not barred, reselection allowed, no CSG */
    put(&w,0,1);put(&w,70-64,6);        /* q-RxLevMin -64 -> -128 dBm */
    put(&w,16,6);                       /* band 17 */
    put(&w,1,5);                        /* two SI messages */
    put(&w,1,3);put(&w,0,5);            /* rf16, SIB2 only */
    put(&w,2,3);put(&w,2,5);put(&w,0,1);put(&w,0,4);put(&w,0,1);put(&w,2,4); /* SIB3, SIB5 */
    put(&w,3,3);put(&w,21,5);           /* 10 ms window, tag 21 */
    return w;
}
LS_CASE(parser_reads_operators_area_cell_and_schedule)
{
    bits_t w=message(1);lte_sib1_t s;
    LS_CHECK(lte_sib1_parse(w.b,(size_t)(w.n+7)/8,&s));
    LS_EQ_INT(s.plmns,2);
    LS_EQ_INT(s.plmn[0].mcc,310);LS_EQ_INT(s.plmn[0].mnc,410);LS_EQ_INT(s.plmn[0].mnc_digits,3);
    LS_CHECK(!s.plmn[0].reserved);
    LS_EQ_INT(s.plmn[1].mcc,310);LS_EQ_INT(s.plmn[1].mnc,7);LS_EQ_INT(s.plmn[1].mnc_digits,2);
    LS_CHECK(s.plmn[1].reserved);
    LS_EQ_INT(s.tac,4120);LS_EQ_INT(s.cell_id,17946383);LS_CHECK(!s.barred);
    LS_CHECK(s.intra_freq_reselection);LS_CHECK(!s.csg);LS_CHECK(!s.tdd);
    LS_EQ_INT(s.band,17);LS_EQ_INT(s.q_rxlevmin_dbm,-128);
    LS_EQ_INT(s.schedules,2);LS_EQ_INT(s.sib_mask,(1<<2)|(1<<3)|(1<<5));
    LS_EQ_INT(s.si_window_ms,10);LS_EQ_INT(s.value_tag,21);
    LS_EQ_INT(s.tdd_config,-1);
}
LS_CASE(parser_refuses_truncated_foreign_and_impossible_messages)
{
    bits_t w=message(1);lte_sib1_t s;
    for(int n=0;n<(w.n+7)/8;n++) {
        LS_CHECK(!lte_sib1_parse(w.b,(size_t)n,&s));
        LS_EQ_INT(s.plmns,0);LS_EQ_INT(s.cell_id,0);
    }
    w=message(12);                      /* 12 is no decimal digit */
    LS_CHECK(!lte_sib1_parse(w.b,(size_t)(w.n+7)/8,&s));
    w=message(1);w.b[0]^=0x40;          /* a SystemInformation message */
    LS_CHECK(!lte_sib1_parse(w.b,(size_t)(w.n+7)/8,&s));
    LS_CHECK(!lte_sib1_parse(NULL,20,&s));
}

LS_CASE(operators_print_with_the_digits_they_were_sent_with)
{
    lte_sib1_t s={.plmns=3,.plmn={{310,410,3,false},{1,7,2,false},{313,5,3,false}}};
    char text[40];
    LS_EQ_INT(lte_sib1_operators(&s,text,sizeof(text)),3);LS_EQ_STR(text,"310-410 001-07 313-005");
    /* Whole operators only; the count says some are missing. */
    char tight[16];
    LS_EQ_INT(lte_sib1_operators(&s,tight,sizeof(tight)),2);LS_EQ_STR(tight,"310-410 001-07");
    s.plmns=0;
    LS_EQ_INT(lte_sib1_operators(&s,text,sizeof(text)),0);LS_EQ_STR(text,"");
}

#ifdef LS_CELL_RECORDINGS
typedef struct { uint8_t *raw; size_t samples; uint32_t rate; lte_sync_result_t sync; lte_mib_result_t mib; double start; } cell_t;
static bool load(const char *name,uint32_t rate,cell_t *c)
{
    char path[512];snprintf(path,sizeof(path),"%s/%s",LS_CELL_RECORDINGS,name);
    FILE *f=fopen(path,"rb");
    memset(c,0,sizeof(*c));
    if(!f)return false;
    fseek(f,0,SEEK_END);long bytes=ftell(f);rewind(f);
    c->raw=malloc((size_t)bytes);c->samples=(size_t)bytes/2;c->rate=rate;
    bool ok=c->raw && fread(c->raw,1,(size_t)bytes,f)==(size_t)bytes;fclose(f);
    if(!ok)return false;
    size_t n=lte_resample_count(c->samples,rate);
    uint8_t *iq=malloc(2*n);void *a=malloc(lte_resample_workspace_size()),*b=malloc(lte_sync_workspace_size()),*m=malloc(lte_mib_workspace_size());
    ok=lte_resample_u8(c->raw,c->samples,rate,iq,n,a,NULL,NULL)==n && lte_sync_find(iq,n,b,&c->sync,NULL,NULL);
    int frame=lte_sync_frame_start(b);
    ok=ok && lte_mib_confirm(iq,n,c->sync.pci,frame,c->sync.cfo_hz,m,&c->mib,NULL,NULL);
    c->start=lte_resample_input_position(frame,rate);
    free(iq);free(a);free(b);free(m);
    return ok;
}
static void check_local_cell(const lte_sib1_result_t *r)
{
    /* Decoded independently from the same transmitter by LTE-Cell-Scanner. */
    LS_EQ_INT(r->info.plmns,2);
    LS_EQ_INT(r->info.plmn[0].mcc,310);LS_EQ_INT(r->info.plmn[0].mnc,410);
    LS_EQ_INT(r->info.plmn[1].mcc,313);LS_EQ_INT(r->info.plmn[1].mnc,100);
    LS_EQ_INT(r->info.tac,REC739_AREA);LS_EQ_INT(r->info.cell_id,REC739_CELL);LS_CHECK(!r->info.barred);
}
static bool find(const cell_t *c,int pci,lte_sib1_result_t *r,lte_sync_yield_fn yield,void *arg)
{
    void *ws=malloc(lte_sib1_workspace_size());
    lte_sync_result_t cell=c->sync;cell.pci=pci;
    bool ok=lte_sib1_find(c->raw,c->samples,c->rate,&cell,&c->mib,c->start,ws,r,yield,arg);
    free(ws);return ok;
}
LS_CASE(recorded_10_mhz_cell_gives_its_identity)
{
    cell_t c;lte_sib1_result_t r;
    LS_CHECK(load("pc-739-10ms-80ms.cu8",10000000,&c));
    LS_CHECK(find(&c,c.sync.pci,&r,NULL,NULL));
    check_local_cell(&r);LS_EQ_INT(r.sfn%2,0);
    free(c.raw);
}
LS_CASE(only_the_appointed_even_subframe_is_available)
{
    cell_t c; lte_sib1_result_t result;
    LS_CHECK(load("pc-739-10ms-80ms.cu8",10000000,&c));
    void *ws=malloc(lte_sib1_workspace_size());
    bool got=false;
    for(int k=0;k<7 && !got;k++){
        lte_mib_result_t m=c.mib;
        m.sfn=(m.sfn+1024+k-m.first_frame)%1024;
        m.first_frame=0;
        double at=c.start+100000*k+50000;
        size_t begin=(size_t)at-118;
        if(begin+10237>c.samples || (m.sfn&1))continue;
        const uint8_t *look=c.raw+2*begin;
        float pilot;
        LS_CHECK(!lte_sib1_subframe(look,9999,c.rate,&c.sync,&m,at-begin,ws,NULL,1,&result,&pilot,NULL,NULL));
        LS_CHECK(isnan(pilot));
        got=lte_sib1_subframe(look,10237,c.rate,&c.sync,&m,at-begin,ws,NULL,1,&result,&pilot,NULL,NULL);
        if(got)LS_CHECK(isfinite(pilot));
    }
    LS_CHECK(got);
    if(got)check_local_cell(&result);
    free(ws);free(c.raw);
}
/* 8 MS/s holds 8 of the 9 MHz this cell uses. */
LS_CASE(board_capture_narrower_than_the_channel_still_gives_it)
{
    cell_t c;lte_sib1_result_t r;
    LS_CHECK(load("p4-739-8ms-30ms.cu8",8000000,&c));
    LS_CHECK(find(&c,c.sync.pci,&r,NULL,NULL));
    check_local_cell(&r);
    free(c.raw);
}
static bool stop_at(void *arg){return --*(int *)arg==0;}
LS_CASE(wrong_cell_noise_and_cancellation_publish_nothing)
{
    cell_t c;lte_sib1_result_t r;
    LS_CHECK(load("p4-739-8ms-30ms.cu8",8000000,&c));
    LS_CHECK(!find(&c,REC739_PCI+1,&r,NULL,NULL));LS_EQ_INT(r.info.plmns,0);
    int left=3;
    LS_CHECK(!find(&c,c.sync.pci,&r,stop_at,&left));LS_EQ_INT(r.info.plmns,0);
    uint32_t seed=77;
    for(size_t i=0;i<2*c.samples;i++){seed=1664525u*seed+1013904223u;c.raw[i]=(uint8_t)(seed>>24);}
    LS_CHECK(!find(&c,c.sync.pci,&r,NULL,NULL));LS_EQ_INT(r.info.plmns,0);
    c.mib.n_rb=49;LS_CHECK(!find(&c,c.sync.pci,&r,NULL,NULL));
    free(c.raw);
}
#else
LS_CASE(the_recorded_cells)
{
    LS_SKIP("no cell recordings (integrations/cell-recordings)");
}
#endif
