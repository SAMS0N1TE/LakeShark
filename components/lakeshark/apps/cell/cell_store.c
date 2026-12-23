/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_store.h"
#include "cell_core.h"
#include "ls_gps.h"
#include "ls_sdcard.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ls_textpack.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FILE_NOW "/sdcard/cell/cells.txt"
#define FILE_NEW "/sdcard/cell/cells.new"

static EXT_RAM_BSS_ATTR cell_book_t book;
static StaticSemaphore_t mutex_room;
static SemaphoreHandle_t mutex;
static portMUX_TYPE once=portMUX_INITIALIZER_UNLOCKED;
static bool loaded;
static uint32_t saved_revision;
static int64_t saved_us;

static void lock(void)
{
    portENTER_CRITICAL(&once);
    if(!mutex)mutex=xSemaphoreCreateMutexStatic(&mutex_room);
    portEXIT_CRITICAL(&once);
    xSemaphoreTake(mutex,portMAX_DELAY);
}
static void unlock(void){xSemaphoreGive(mutex);}
static bool open_locked(void)
{
    if(book.max)return true;
    cell_entry_t *room=heap_caps_calloc(CELL_BOOK_MAX,sizeof(*room),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!room)return false;
    cell_book_init(&book,room,CELL_BOOK_MAX);
    cell_book_samples(&book,heap_caps_malloc(CELL_BOOK_SAMPLES*sizeof(cell_sample_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT),CELL_BOOK_SAMPLES);
    return true;
}
bool cell_store_open(void){lock();bool ok=open_locked();unlock();return ok;}
uint32_t cell_store_uptime(void){return (uint32_t)(esp_timer_get_time()/1000000);}
static uint32_t clock_s(void){time_t t=time(NULL);return t>1735689600?(uint32_t)t:0;}
unsigned cell_store_look(uint32_t hz,uint8_t source,float gain_db,const cell_look_t *look)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t gps;
    cell_heard_t heard[LTE_CELLS_MAX];
    lock();
    if(!open_locked()){unlock();return 0;}
    ls_gps_get(&gps);
    cell_place_t at={.hz=hz,.unix_s=clock_s(),.uptime_s=cell_store_uptime(),.source=source};
    at.fix=cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop);
    if(at.fix){at.lat6=(int32_t)lround(gps.lat_deg*1e6);at.lon6=(int32_t)lround(gps.lon_deg*1e6);}
    for(int i=0;i<look->count;i++) {
        const cell_seen_t *c=&look->cell[i];
        float dbm=(c->level_dbfs-gain_db)*10;
        heard[i]=(cell_heard_t){.pci=(uint16_t)c->pci,.tdd=c->tdd,
            .level10=c->level_dbfs>-190?(int16_t)lroundf(dbm):CELL_LEVEL_NONE,
            .n_rb=c->mib_read?(uint8_t)c->mib.n_rb:0,.ports=c->mib_read?(uint8_t)c->mib.antenna_ports:0,
            .mib_sure=c->mib_sure,.sib1=c->sib1_read?&c->sib1.info:NULL};
    }
    unsigned added=cell_book_look(&book,&at,heard,(unsigned)look->count,NULL);
    unlock();
    return added;
}
unsigned cell_store_list(int order,int show,cell_entry_t *out,unsigned max)
{
    static EXT_RAM_BSS_ATTR uint16_t index[CELL_BOOK_MAX];
    lock();
    unsigned n=cell_book_list(&book,order,show,index,CELL_BOOK_MAX);
    if(n>max)n=max;
    for(unsigned i=0;i<n;i++)out[i]=book.cell[index[i]];
    unlock();
    return n;
}
unsigned cell_store_levels(uint16_t id,cell_sample_t *out,unsigned max){lock();unsigned n=cell_book_levels(&book,id,out,max);unlock();return n;}
unsigned cell_store_since(uint32_t uptime_s,unsigned *from,cell_entry_t *out,uint8_t *again,unsigned max)
{
    lock();unsigned n=cell_book_since(&book,uptime_s,from,out,again,max);unlock();
    return n;
}
uint32_t cell_store_revision(void){return book.revision;}
cell_counts_t cell_store_counts(uint32_t since){lock();cell_counts_t c=cell_book_counts(&book,since);unlock();return c;}
void cell_store_load(void)
{
    static EXT_RAM_BSS_ATTR char line[CELL_LINE_MAX];
    if(loaded || !ls_sdcard_mounted() || !cell_store_open())return;
    loaded=true;
    FILE *f=fopen(FILE_NOW,"rb");
    if(!f)f=fopen(FILE_NEW,"rb");   /* power went between the remove and the rename: this one is whole */
    if(!f)return;
    unsigned got=0;
    while(fgets(line,sizeof(line),f)) {
        cell_entry_t e;
        if(!cell_entry_parse(line,&e))continue;
        lock();got+=cell_book_restore(&book,&e);unlock();
    }
    fclose(f);
    saved_revision=book.revision;
    LS_PRINTF(t_cell_store_loaded, "CELLS %u saved cells loaded\n",got);
}
bool cell_store_save(bool now)
{
    static EXT_RAM_BSS_ATTR char line[CELL_LINE_MAX];
    int64_t t=esp_timer_get_time();
    if(!book.max || book.revision==saved_revision || !ls_sdcard_mounted())return true;
    if(!now && t-saved_us<60000000)return true;
    /* What the card holds comes first: a save must not lose it. */
    if(!loaded)cell_store_load();
    saved_us=t;
    if(mkdir("/sdcard/cell",0775)!=0 && errno!=EEXIST)return false;
    FILE *f=fopen(FILE_NEW,"wb");
    if(!f)return false;
    bool ok=true;const uint32_t revision=book.revision;
    for(unsigned i=0;ok;i++) {
        size_t len=0;
        lock();
        bool more=i<book.n;
        if(more && cell_entry_sure(&book.cell[i]))len=cell_entry_line(&book.cell[i],line,sizeof(line)-1);
        unlock();
        if(!more)break;
        if(!len)continue;
        line[len]='\n';ok=fwrite(line,1,len+1,f)==len+1;
    }
    if(fflush(f)!=0 || fsync(fileno(f))!=0)ok=false;
    if(fclose(f)!=0)ok=false;
    if(ok){remove(FILE_NOW);ok=rename(FILE_NEW,FILE_NOW)==0;}
    if(ok)saved_revision=revision;
    return ok;
}
void cell_store_clear(void)
{
    lock();
    if(book.max){cell_entry_t *room=book.cell;cell_sample_t *levels=book.sample;uint32_t next=book.revision+1;
        cell_book_init(&book,room,CELL_BOOK_MAX);cell_book_samples(&book,levels,CELL_BOOK_SAMPLES);book.revision=next;loaded=true;}
    unlock();
}
void cell_store_seen(uint32_t hz,unsigned pci)
{
    lock();
    for(unsigned i=0;i<book.n;i++)if(!hz || (book.cell[i].hz==hz && book.cell[i].pci==pci))book.cell[i].why=0;
    book.revision++;
    unlock();
}
