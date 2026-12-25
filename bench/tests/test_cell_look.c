/* LS_TEST_SOURCES: ${APP}/cell/cell_look.c ${APP}/cell/lte_crs.c ${APP}/cell/lte_sync.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_resample.c */
/* LS_TEST_INCLUDE: ${APP}/cell */
#include "ls_test.h"
#ifdef LS_CELL_RECORDINGS
#include "expected.h"
#endif
#include "cell_look.h"
#include "lte_resample.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *load(const char *name,size_t *samples)
{
    char path[512];snprintf(path,sizeof(path),"%s/%s",LS_CELL_RECORDINGS,name);
    FILE *f=fopen(path,"rb");LS_CHECK(f);
    fseek(f,0,SEEK_END);long bytes=ftell(f);rewind(f);
    uint8_t *raw=malloc((size_t)bytes);LS_CHECK(raw && fread(raw,1,(size_t)bytes,f)==(size_t)bytes);fclose(f);
    *samples=(size_t)bytes/2;return raw;
}
static unsigned steps;
static void step(int s){steps|=1u<<s;}
static const cell_look_io_t PLAIN={.step=step};
LS_CASE(a_wide_capture_names_every_cell_it_can)
{
    size_t n;uint8_t *raw=load("pc-763-10ms-40ms.cu8",&n);
    void *ws=malloc(cell_look_workspace_size(10000000));cell_look_memory_t *keep=calloc(1,sizeof(*keep));cell_look_t look;
    steps=0;
    LS_CHECK(cell_look(raw,n,10000000,763000000,LTE_SYNC_FDD,0,40000,ws,keep,&PLAIN,&look));
    LS_EQ_INT(steps,15);LS_EQ_INT(look.count,3);LS_EQ_INT(look.unread,1);
    int named=0;
    for(int i=0;i<look.count;i++) {
        const cell_seen_t *c=&look.cell[i];
        LS_CHECK(c->mib_read);LS_EQ_INT(c->mib.n_rb,50);LS_CHECK(!c->tdd);
        /* The capture averages 32 dB under full scale over 600 tones, the pilots a little over their share. */
        LS_CHECK(c->level_dbfs<-52 && c->level_dbfs>-72);
        if(c->sib1_read){named++;LS_CHECK(c->mib_sure);LS_EQ_INT(c->sib1.info.tac,REC763_AREA);}
    }
    LS_EQ_INT(named,2);
    free(raw);free(ws);free(keep);
}
/* What the RTL-SDR hands over: the middle 1.92 MS/s. */
LS_CASE(a_narrow_capture_gives_cells_and_bandwidth_but_no_number)
{
    size_t n;uint8_t *raw=load("pc-751-10ms-40ms.cu8",&n);
    size_t m=lte_resample_count(n,10000000);uint8_t *iq=malloc(2*m);void *f=malloc(lte_resample_workspace_size());
    LS_CHECK(lte_resample_u8(raw,n,10000000,iq,m,f,NULL,NULL)==m);
    void *ws=malloc(cell_look_workspace_size(1920000));cell_look_t look;steps=0;
    LS_CHECK(cell_look(iq,m,1920000,751000000,LTE_SYNC_FDD,0,5000,ws,NULL,&PLAIN,&look));
    LS_CHECK(look.count>=1);LS_EQ_INT(look.cell[0].pci,REC751_PCI);LS_CHECK(look.cell[0].mib_sure);LS_EQ_INT(look.cell[0].mib.antenna_ports,4);
    LS_CHECK(!look.cell[0].sib1_tried);LS_EQ_INT(look.unread,0);
    LS_EQ_INT(steps,(1<<CELL_STEP_FIND)|(1<<CELL_STEP_MIB));
    free(raw);free(iq);free(f);free(ws);
}
static bool stop_after(void *arg){return --*(int *)arg<=0;}
LS_CASE(a_stopped_or_short_look_is_empty)
{
    size_t n;uint8_t *raw=load("pc-751-10ms-40ms.cu8",&n);
    void *ws=malloc(cell_look_workspace_size(10000000));cell_look_t look;
    for(int when=1;when<4000;when=when*3+1) {
        int left=when;cell_look_io_t io={.yield=stop_after,.arg=&left};
        bool ok=cell_look(raw,n,10000000,751000000,LTE_SYNC_FDD,0,40000,ws,NULL,&io,&look);
        if(ok)break;
        LS_EQ_INT(look.count,0);
    }
    LS_CHECK(!cell_look(raw,n/3,10000000,751000000,LTE_SYNC_FDD,0,40000,ws,NULL,&PLAIN,&look));LS_EQ_INT(look.count,0);
    free(raw);free(ws);
}
