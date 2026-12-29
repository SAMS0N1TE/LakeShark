/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../core/ls_mem_plain.h"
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
#ifdef ESP_PLATFORM
#include "../../core/ls_location.h"
#include "../../core/ls_nvs_safe.h"
#include "nvs.h"
#endif
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FILE_NOW "/sdcard/cell/cells.txt"
#define FILE_NEW "/sdcard/cell/cells.new"
#define VISITS_NOW "/sdcard/cell/visits.txt"
#define VISITS_NEW "/sdcard/cell/visits.new"
#define BEARINGS "/sdcard/spin/bearings.txt"

static EXT_RAM_BSS_ATTR cell_book_t book;
static StaticSemaphore_t mutex_room;
static SemaphoreHandle_t mutex;
static portMUX_TYPE once=portMUX_INITIALIZER_UNLOCKED;
static bool loaded;
static uint32_t saved_revision;
static lap_visits_t visits;
static uint32_t visits_revision;
static EXT_RAM_BSS_ATTR cell_bearing_t bearing[CELL_BEARINGS];
static unsigned bearings;
static time_t bearings_time;
static long bearings_size=-1;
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
    cell_entry_t *room=ls_mem_plain(heap_caps_calloc(CELL_BOOK_MAX,sizeof(*room),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!room)return false;
    cell_book_init(&book,room,CELL_BOOK_MAX);
    cell_book_samples(&book,heap_caps_malloc(CELL_BOOK_SAMPLES*sizeof(cell_sample_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT),CELL_BOOK_SAMPLES);
    /* Without room for them there is nothing to compare with, and nothing else changes. */
    lap_visit_t *places=ls_mem_plain(heap_caps_malloc(LAP_VISITS*sizeof(*places),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    lap_visits_init(&visits,places,places?LAP_VISITS:0);
    return true;
}
bool cell_store_open(void){lock();bool ok=open_locked();unlock();return ok;}
uint32_t cell_store_uptime(void){return (uint32_t)(esp_timer_get_time()/1000000);}
static uint32_t clock_s(void){time_t t=time(NULL);return t>1735689600?(uint32_t)t:0;}
static unsigned store_look(uint32_t hz,uint8_t source,float gain_db,const cell_look_t *look,bool identity_only)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t gps;
    cell_heard_t heard[LTE_CELLS_MAX];
    lock();
    if(!open_locked()){unlock();return 0;}
    ls_gps_get(&gps);
    cell_place_t at={.hz=hz,.unix_s=clock_s(),.uptime_s=cell_store_uptime(),.source=source,.identity_only=identity_only};
    at.fix=cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop);
    if(at.fix){at.lat6=(int32_t)lround(gps.lat_deg*1e6);at.lon6=(int32_t)lround(gps.lon_deg*1e6);}
    for(int i=0;i<look->count;i++) {
        const cell_seen_t *c=&look->cell[i];
        float dbm=(c->level_dbfs-gain_db)*10;
        heard[i]=(cell_heard_t){.pci=(uint16_t)c->pci,.tdd=c->tdd,
            .nr_mib=c->nr_mib,.nr_sfn=c->nr_sfn,.nr_beam=c->nr_beam,.nr_scs=c->nr_scs,.nr_barred=c->nr_barred,
            .level10=!identity_only && c->level_dbfs>-190?(int16_t)lroundf(dbm):CELL_LEVEL_NONE,
            .n_rb=c->mib_read?(uint8_t)c->mib.n_rb:0,.ports=c->mib_read?(uint8_t)c->mib.antenna_ports:0,
            .mib_sure=c->mib_sure,.sib1=c->sib1_read?&c->sib1.info:NULL};
    }
    unsigned added=cell_book_look(&book,&at,heard,(unsigned)look->count,NULL);
    /* Only what something backs, as the list has it: noise would come and go. */
    const lap_visit_here_t here={at.uptime_s,at.unix_s,at.fix,at.lat6,at.lon6};
    const uint32_t ended=visits.revision;
    for(int i=0;i<look->count;i++) {
        if(heard[i].level10==CELL_LEVEL_NONE)continue;
        for(unsigned k=0;k<book.n;k++) {
            const cell_entry_t *e=&book.cell[k];
            if(e->hz!=hz || e->pci!=heard[i].pci || e->tdd!=heard[i].tdd || e->heard!=at.uptime_s || !cell_entry_sure(e))continue;
            if(lap_visits_put(&visits,&here,CELL_VISIT_KEY(hz,e->tdd,e->pci),heard[i].level10,source))visits_revision++;
            break;
        }
    }
    if(visits.revision!=ended)visits_revision++;
    unlock();
    return added;
}
unsigned cell_store_look(uint32_t hz,uint8_t source,float gain_db,const cell_look_t *look)
{
    return store_look(hz,source,gain_db,look,false);
}
void cell_store_name(uint32_t hz,uint8_t source,const cell_look_t *look)
{
    if(look->count==1 && look->cell[0].sib1_read)store_look(hz,source,0,look,true);
}
static unsigned list_locked(int order,int show,cell_entry_t *out,unsigned max)
{
    static EXT_RAM_BSS_ATTR uint16_t index[CELL_BOOK_MAX];
    unsigned n=cell_book_list(&book,order,show,index,CELL_BOOK_MAX);
    if(n>max)n=max;
    for(unsigned i=0;i<n;i++)out[i]=book.cell[index[i]];
    return n;
}
unsigned cell_store_snapshot(cell_entry_t out[CELL_BOOK_MAX],unsigned *n,lap_visit_t *now,lap_visit_t *last)
{
    lock();
    *n=list_locked(CELL_ORDER_CHANNEL,CELL_SHOW_ALL,out,CELL_BOOK_MAX);
    const lap_visit_t *prior=visits.open?lap_visits_here(&visits,0):NULL;
    unsigned count=prior?2:visits.open?1:0;
    if(count)*now=visits.now;
    if(prior)*last=*prior;
    unlock();
    return count;
}
unsigned cell_store_list(int order,int show,cell_entry_t *out,unsigned max)
{
    lock();
    unsigned n=list_locked(order,show,out,max);
    unlock();
    return n;
}
unsigned cell_store_levels(uint16_t id,cell_sample_t *out,unsigned max){lock();unsigned n=cell_book_levels(&book,id,out,max);unlock();return n;}
unsigned cell_store_since(uint32_t uptime_s,unsigned *from,cell_entry_t *out,uint8_t *again,unsigned max)
{
    lock();unsigned n=cell_book_since(&book,uptime_s,from,out,again,max);unlock();
    return n;
}
void cell_store_searched(unsigned row,uint8_t source)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t gps;
    lock();
    if(open_locked()) {
        ls_gps_get(&gps);
        lap_visit_here_t here={cell_store_uptime(),clock_s(),cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop),0,0};
        if(here.placed){here.lat6=(int32_t)lround(gps.lat_deg*1e6);here.lon6=(int32_t)lround(gps.lon_deg*1e6);}
        lap_visits_put(&visits,&here,CELL_VISIT_BAND(row),0,source);
        visits_revision++;
    }
    unlock();
}
static uint8_t region_set;
static bool region_read;
#ifdef ESP_PLATFORM
static esp_err_t region_nvs(void *write)
{
    nvs_handle_t h;
    esp_err_t e=nvs_open("cellwatch",write?NVS_READWRITE:NVS_READONLY,&h);
    if(e)return e;
    e=write?nvs_set_u8(h,"region",region_set):nvs_get_u8(h,"region",&region_set);
    if(write && !e)e=nvs_commit(h);
    nvs_close(h);
    return e;
}
static void region_keep(bool write){(void)ls_nvs_run(region_nvs,write?&region_set:NULL,0);}
static unsigned region_here(void)
{
    double lat,lon;char place[8];
    return ls_location_here(&lat,&lon)!=LS_LOC_SRC_NONE && ls_location_region(lat,lon,place)?cell_region_for_place(place):CELL_REGION_AUTO;
}
#else
static void region_keep(bool write){(void)write;}
static unsigned region_here(void){return CELL_REGION_AUTO;}
#endif
unsigned cell_store_region(void)
{
    if(!region_read){region_read=true;region_keep(false);if(region_set>=CELL_REGIONS)region_set=CELL_REGION_AUTO;}
    return region_set;
}
void cell_store_set_region(unsigned region)
{
    if(region>=CELL_REGIONS || region==cell_store_region())return;
    region_set=(uint8_t)region;region_keep(true);
    cell_store_region_refresh();
}
void cell_store_region_refresh(void)
{
    unsigned r=cell_store_region();
    /* A cell heard since the start knows best, then where the board is, then
     * the cells of the saved list, which may be from a trip. */
    for(int step=0;step<3 && r==CELL_REGION_AUTO;step++) {
        if(step==1){r=region_here();continue;}
        lock();const unsigned mcc=cell_book_country(&book,step==0);unlock();
        r=cell_region_for_mcc(mcc);
    }
    cell_region_use(r);
}
bool cell_store_visit(int back,lap_visit_t *out)
{
    lock();
    const lap_visit_t *v=!visits.open?NULL:back<=0?&visits.now:lap_visits_here(&visits,back-1);
    if(v)*out=*v;
    unlock();
    return v!=NULL;
}
uint32_t cell_store_visits_revision(void){return visits_revision;}
uint32_t cell_store_revision(void){return book.revision;}
cell_counts_t cell_store_counts(uint32_t since){lock();cell_counts_t c=cell_book_counts(&book,since);unlock();return c;}
bool cell_bearing_parse(const char *line,cell_bearing_t *b)
{
    double v[7];char *end;
    if(strncmp(line,"bearing1 ",9))return false;
    line+=9;
    for(int i=0;i<7;i++){v[i]=strtod(line,&end);if(end==line || *end!=' ')return false;line=end+1;}
    if(*line!='.')return false;         /* a torn line has no end */
    if(!(v[0]>=0 && v[0]<4294967296. && v[1]>=400e6 && v[1]<4294967296. && v[2]>=0 && v[2]<1008))return false;
    *b=(cell_bearing_t){.at=(uint32_t)v[0],.hz=(uint32_t)v[1],.pci=(uint16_t)v[2],.deg=(float)v[3],.sigma=(float)v[4],.lat=v[5],.lon=v[6]};
    return b->deg>=0 && b->deg<=360 && b->sigma>0 && b->sigma<=90 &&
           fabs(b->lat)<=90 && fabs(b->lon)<=180;
}
static void bearings_load(void)
{
    char line[128];struct stat st;
    if(stat(BEARINGS,&st)!=0 || (st.st_mtime==bearings_time && (long)st.st_size==bearings_size))return;
    FILE *f=fopen(BEARINGS,"rb");
    if(!f)return;
    lock();bearings=0;unlock();
    while(fgets(line,sizeof(line),f)) {
        cell_bearing_t b;
        if(!cell_bearing_parse(line,&b))continue;
        lock();if(bearings<CELL_BEARINGS)bearing[bearings++]=b;unlock();
    }
    fclose(f);
    bearings_time=st.st_mtime;bearings_size=(long)st.st_size;
    visits_revision++;
}
unsigned cell_store_bearings(cell_bearing_t *out,unsigned max)
{
    lock();
    const unsigned n=bearings<max?bearings:max;
    memcpy(out,bearing,n*sizeof(*out));
    unlock();
    return n;
}
static void visits_load(void)
{
    static EXT_RAM_BSS_ATTR char line[LAP_VISIT_LINE];
    FILE *f=fopen(VISITS_NOW,"rb");
    if(!f)f=fopen(VISITS_NEW,"rb");
    if(!f)return;
    while(fgets(line,sizeof(line),f)){lock();lap_visits_parse(&visits,line);unlock();}
    fclose(f);
    visits_revision++;
}
/* The finished ones and the one going on: after a power cut that is one too. */
static bool visits_save(void)
{
    static EXT_RAM_BSS_ATTR char line[LAP_VISIT_LINE];
    FILE *f=fopen(VISITS_NEW,"wb");
    if(!f)return false;
    bool ok=true;
    for(int i=0;ok;i++) {
        size_t len=0;
        lock();
        const bool last=i>=visits.n;
        const lap_visit_t *v=!last?&visits.room[i]:visits.open && visits.now.placed && visits.now.stay>=LAP_VISIT_STAY_S?&visits.now:NULL;
        if(v)len=lap_visits_line(v,line,sizeof(line)-1);
        unlock();
        if(len){line[len]='\n';ok=fwrite(line,1,len+1,f)==len+1;}
        if(last)break;
    }
    if(fflush(f)!=0 || fsync(fileno(f))!=0)ok=false;
    if(fclose(f)!=0)ok=false;
    if(ok){remove(VISITS_NOW);ok=rename(VISITS_NEW,VISITS_NOW)==0;}
    return ok;
}
void cell_store_load(void)
{
    static EXT_RAM_BSS_ATTR char line[CELL_LINE_MAX];
    if(!ls_sdcard_mounted() || !cell_store_open())return;
    bearings_load();
    if(loaded)return;
    loaded=true;
    visits_load();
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
    if(ok && visits.max)ok=visits_save();
    if(ok)saved_revision=revision;
    return ok;
}
void cell_store_clear(void)
{
    lock();
    if(book.max){cell_entry_t *room=book.cell;cell_sample_t *levels=book.sample;uint32_t next=book.revision+1;
        cell_book_init(&book,room,CELL_BOOK_MAX);cell_book_samples(&book,levels,CELL_BOOK_SAMPLES);book.revision=next;loaded=true;
        lap_visits_init(&visits,visits.room,visits.max);visits_revision++;}
    unlock();
}
void cell_store_seen(uint32_t hz,unsigned pci)
{
    lock();
    for(unsigned i=0;i<book.n;i++)if(!hz || (book.cell[i].hz==hz && book.cell[i].pci==pci))book.cell[i].why=0;
    book.revision++;
    unlock();
}
