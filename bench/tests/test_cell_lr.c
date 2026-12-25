/* The LR2021 as CELL's receiver: tower recordings through the chip's own
 * filter, the resampler and the search, and the chip lent and given back. */
#include "ls_test.h"
#ifdef LS_CELL_RECORDINGS
#include "expected.h"
#endif
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"
#undef xTaskCreatePinnedToCore
#define xSemaphoreTake test_take
#define xSemaphoreGive test_give
#define xSemaphoreCreateBinaryStatic(room) ((SemaphoreHandle_t)(room))
#define xTaskCreatePinnedToCore test_task
#define vTaskDelete test_delete
#define vTaskDelay test_delay
#define esp_timer_get_time test_time
static BaseType_t test_take(SemaphoreHandle_t h,TickType_t t);
static BaseType_t test_give(SemaphoreHandle_t h);
static BaseType_t test_task(TaskFunction_t f,const char *n,uint32_t st,void *a,UBaseType_t p,TaskHandle_t *t,BaseType_t c);
static void test_delete(TaskHandle_t t);
static void test_delay(TickType_t t);
static int64_t test_time(void);
#include "../../components/lakeshark/apps/cell/cell_lr.c"
#include "cell_core.h"
#include "cell_look.h"

/* ---- the board ---- */
static struct {
    int64_t us;
    bool allowed,stop;
    int busy;               /* answers "not yet" this many times */
    int want_at;            /* the look at the lease on which MESH asks */
    bool want;
    int looks,holds,drops,scanning,begins,ends,streams,gaps,configures,parks;
    bool bg,svc,configured,recovery_fails,no_memory,asleep,released_while_scanning;
    int refuse_begins,refuse_passes;    /* the chip busy: this many refused */
    int idle;               /* empty waits before the chip task is left */
    float dbm;
    uint32_t stack;
} b;
static jmp_buf left;
static bool op_waits;
static const int8_t *air;static size_t air_pairs;
static BaseType_t test_task(TaskFunction_t f,const char *n,uint32_t st,void *a,UBaseType_t p,TaskHandle_t *t,BaseType_t c)
{(void)f;(void)n;(void)a;(void)p;(void)c;b.stack=st;*t=(TaskHandle_t)&b;return pdPASS;}
static void test_delete(TaskHandle_t t){(void)t;longjmp(left,1);}
static void test_delay(TickType_t t){b.us+=(int64_t)(t?t:1)*1000;}
static int64_t test_time(void){return b.us;}
static BaseType_t test_give(SemaphoreHandle_t h)
{
    if(h==s.go){op_waits=true;if(!setjmp(left))chip_task(NULL);}
    return pdTRUE;
}
static BaseType_t test_take(SemaphoreHandle_t h,TickType_t t)
{
    (void)t;
    if(h!=s.go)return pdTRUE;
    if(op_waits){op_waits=false;return pdTRUE;}
    if(b.idle-->0)return pdFALSE;
    longjmp(left,1);
}
static bool cancel_now(void *arg){(void)arg;return b.stop;}

ls_radio_t *ls_radio_main(void){return (ls_radio_t *)&b;}
static void drop(void){if(b.bg || b.svc){b.drops++;if(b.scanning)b.released_while_scanning=true;}b.bg=b.svc=false;}
static bool hold(bool on,bool *which)
{
    if(!on){if(*which)drop();return false;}
    if(b.busy>0){b.busy--;return false;}
    b.want=false;b.holds++;return *which=true;
}
bool ls_radio_hold_bg(ls_radio_t *r,bool on){(void)r;return on && !b.allowed?false:hold(on,&b.bg);}
bool ls_radio_hold_svc(ls_radio_t *r,bool on){(void)r;return hold(on,&b.svc);}
static bool asked(void){if(b.want_at && ++b.looks==b.want_at)b.want=true;return b.want;}
bool ls_radio_wanted(ls_radio_t *r){(void)r;return asked();}
bool ls_radio_held_svc(ls_radio_t *r){(void)r;return b.svc && !asked();}
bool ls_radio_bg_allowed(ls_radio_t *r){(void)r;return b.allowed;}
static ls_lora_chip_t chip=LS_LORA_CHIP_LR20XX;static const char *chip_name="LR2021";
ls_lora_chip_t ls_lora_fitted(void){return chip;}
const char *ls_lora_fitted_name(void){return chip_name;}
ls_lora_chip_t ls_lora_chip(void){return chip;}
bool ls_lora_present(void){return !b.asleep;}
esp_err_t ls_lora_start(void){b.asleep=false;return ESP_OK;}
esp_err_t ls_lora_park(void){LS_CHECK(b.bg || b.svc);b.asleep=true;b.parks++;return ESP_OK;}
static ls_lora_cfg_t cfg_now;
const ls_lora_cfg_t *ls_lora_cfg(void){return b.configured?&cfg_now:NULL;}
void ls_lora_cfg_default(ls_lora_cfg_t *o){memset(o,0,sizeof(*o));}
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c){(void)c;b.configured=true;b.configures++;return ESP_OK;}
static uint32_t scan_low,scan_high;static int half;
esp_err_t ls_lora_scan_begin(uint32_t lo,uint32_t hi)
{LS_CHECK((b.bg || b.svc) && b.configured && !b.scanning);if(b.refuse_begins){b.refuse_begins--;return ESP_ERR_TIMEOUT;}scan_low=lo;scan_high=hi;half=0;b.scanning=1;b.begins++;return ESP_OK;}
esp_err_t ls_lora_scan_end(void){LS_CHECK(b.scanning);b.scanning=0;b.ends++;return ESP_OK;}
/* Half a row a pass; a 9 MHz carrier 30 dB up at 741 to 750 MHz. */
int ls_lora_scan_pass(float *dbm,int n,bool *row)
{
    LS_CHECK(b.scanning);
    if(b.refuse_passes){b.refuse_passes--;for(int i=0;i<n/2;i++)dbm[i]=0;*row=false;return 0;}
    for(int i=0;i<n;i++) {
        const double hz=scan_low+(double)(scan_high-scan_low)*i/(n-1);
        dbm[i]=(hz>741.5e6 && hz<750.5e6?b.dbm+30:b.dbm)+(float)((i*7+half*3)%5-2);
    }
    *row=(half^=1)==0;b.us+=20000;return n;
}
void lr20xx_scan_plan(uint32_t lo,uint32_t hi,int n,ls_lora_scan_plan_t *p,lr20xx_rx_bw_t *rung)
{(void)lo;(void)hi;(void)n;(void)rung;memset(p,0,sizeof(*p));p->bw_hz=100000;}
lr20xx_rx_path_t lr20xx_path_for_hz(uint32_t hz){(void)hz;return (lr20xx_rx_path_t)0;}
esp_err_t lr20xx_stream(const lr20xx_iq_config_t *c,unsigned ms,lr20xx_iq_block_sink_t take_block,void *ctx,lr20xx_stream_result_t *res)
{
    LS_CHECK(!b.scanning && (b.bg || b.svc));LS_EQ_INT(c->route,LR20XX_IQ_SOURCE0_576);LS_CHECK(ms>=84);
    memset(res,0,sizeof(*res));b.streams++;
    if(b.recovery_fails){res->recovery_error=ESP_FAIL;return ESP_FAIL;}
    if(b.no_memory)return ESP_ERR_NO_MEM;
    const bool gap=b.gaps>0;if(gap)b.gaps--;
    int8_t block[1024];uint64_t at=0;
    for(;;) {
        for(int i=0;i<512;i++) {
            const uint64_t p=at+i;
            /* The gain settling: samples at another level, which must not count. */
            if(p<SKIP){block[2*i]=(int8_t)(p&1?120:-120);block[2*i+1]=110;}
            else {const size_t k=(p-SKIP)%air_pairs;block[2*i]=air[2*k];block[2*i+1]=air[2*k+1];}
        }
        if(gap && at>20000)at+=512;
        if(!take_block(ctx,(const uint8_t *)block,sizeof(block),at,576000,LR20XX_IQ8))return ESP_OK;
        at+=512;
        if(at>576u*ms)return ESP_OK;
    }
}
static void fresh(void)
{
    memset(&b,0,sizeof(b));memset(&s,0,sizeof(s));half=0;b.allowed=true;b.dbm=-110;b.configured=true;
    chip=LS_LORA_CHIP_LR20XX;chip_name="LR2021";cell_lr_front(true);
}

/* ---- the air ---- */

#ifdef LS_CELL_RECORDINGS
/* A 10 MS/s recording behind the chip's 513 kHz filter, at 576 kS/s, int8. */
static int8_t *narrow(const char *name,size_t *pairs)
{
    char path[512];snprintf(path,sizeof(path),"%s/%s",LS_CELL_RECORDINGS,name);
    FILE *f=fopen(path,"rb");LS_CHECK(f);
    fseek(f,0,SEEK_END);const long bytes=ftell(f);rewind(f);
    uint8_t *raw=malloc((size_t)bytes);LS_CHECK(raw && fread(raw,1,(size_t)bytes,f)==(size_t)bytes);fclose(f);
    const long n=bytes/2;
    enum { HALF=700 };          /* 140 us: 256 kHz passes, 288 kHz does not */
    static float h[36][2*HALF];
    for(int p=0;p<36;p++)for(int k=0;k<2*HALF;k++) {
        const double x=k-HALF+1-p/36.,c=2*266e3/1e7,w=(x+HALF)/(2*HALF);
        h[p][k]=(float)((fabs(x)<1e-9?c:sin(M_PI*c*x)/(M_PI*x))*(.42-.5*cos(2*M_PI*w)+.08*cos(4*M_PI*w)));
    }
    const size_t m=(size_t)((double)n*36/625);
    float *y=malloc(2*m*sizeof(*y));double e=0;
    for(size_t i=0;i<m;i++) {
        const long at=(long)(i*625/36);const int p=(int)(i*625%36);
        float a=0,q=0;
        for(int k=0;k<2*HALF;k++) {
            const long j=at+k-HALF+1;if(j<0 || j>=n)continue;
            a+=h[p][k]*((float)raw[2*j]-127.5f);q+=h[p][k]*((float)raw[2*j+1]-127.5f);
        }
        y[2*i]=a;y[2*i+1]=q;e+=a*a+q*q;
    }
    const float g=20.f/(float)sqrt(e/m);
    int8_t *out=malloc(2*m);
    for(size_t i=0;i<2*m;i++){const float v=roundf(y[i]*g+3);out[i]=(int8_t)(v<-128?-128:v>127?127:v);}   /* and a DC of 3 */
    free(raw);free(y);*pairs=m;return out;
}
static void look_at(const char *name,uint32_t hz,cell_look_t *look,float *gain)
{
    size_t n;int8_t *samples=narrow(name,&n);
    air=samples;air_pairs=n;
    /* The recordings are 40 ms long. */
    const size_t want=lte_upsample_count(n);
    uint8_t *iq=malloc(2*want);bool whole;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_capture(hz,iq,want,gain,&whole),LS_RADIO_OK);LS_CHECK(whole);
    cell_lr_close();
    void *ws=malloc(cell_look_workspace_size(1920000));
    LS_CHECK(cell_look(iq,want,1920000,hz,LTE_SYNC_FDD,0,40000,ws,NULL,&(cell_look_io_t){0},look));
    free(ws);free(iq);free(samples);
}
static const cell_seen_t *pci(const cell_look_t *l,int id)
{for(int i=0;i<l->count;i++)if(l->cell[i].pci==id)return &l->cell[i];return NULL;}

LS_CASE(three_real_cells_are_found_in_what_the_chip_hears)
{
    fresh();cell_look_t look;float gain;
    look_at("pc-763-10ms-40ms.cu8",763000000,&look,&gain);
    LS_CHECK(pci(&look,REC763_A) && pci(&look,REC763_C) && pci(&look,REC763_B));
    int read=0;
    for(int i=0;i<look.count;i++)if(look.cell[i].mib_read){read++;LS_EQ_INT(look.cell[i].mib.n_rb,50);}
    LS_CHECK(read>=2);
    /* 34 subcarriers share the channel, and three cells: at full width a
     * reference signal of the strongest is 18.6 dB under these 513 kHz. */
    float best=-200;
    for(int i=0;i<look.count;i++)best=fmaxf(best,look.cell[i].level_dbfs-gain);
    LS_CHECK(fabsf(best-(s.channel_dbm-18.6f))<1.5f);
    fresh();
    look_at("pc-751-10ms-40ms.cu8",751000000,&look,&gain);
    LS_CHECK(pci(&look,REC751_PCI) && pci(&look,REC751_PCI)->mib_read);
}
#else
LS_CASE(the_recorded_cells_through_the_narrow_filter)
{
    LS_SKIP("no cell recordings (integrations/cell-recordings)");
}
#endif

/* ---- the resampler ---- */

LS_CASE(the_resampler_is_flat_where_the_chip_hears_and_adds_no_image)
{
    enum { N=6000 };
    int8_t *in=malloc(2*N);const size_t m=lte_upsample_count(N);uint8_t *out=malloc(2*m);void *ws=malloc(lte_upsample_workspace_size());
    LS_CHECK(lte_upsample_count(lte_upsample_input(CELL_LR_SAMPLES))>=CELL_LR_SAMPLES);LS_EQ_INT(lte_upsample_input(CELL_LR_SAMPLES),PAIRS);
    for(double f=-250e3;f<=250e3;f+=50e3) {
        if(fabs(f)<1)continue;
        for(int i=0;i<N;i++){in[2*i]=(int8_t)lround(80*cos(2*M_PI*f*i/576e3)+20);in[2*i+1]=(int8_t)lround(80*sin(2*M_PI*f*i/576e3)-10);}
        float dbfs;LS_EQ_INT(lte_upsample_s8(in,N,out,m,ws,&dbfs,NULL,NULL),m);
        /* The tone where it was, its image 576 kHz away, and no DC. */
        double t[3][2]={{0}};const double at[3]={f,f>0?f-576e3:f+576e3,0};
        for(size_t k=0;k<m;k++)for(int j=0;j<3;j++) {
            const double a=2*M_PI*at[j]*k/1.92e6,x=out[2*k]-127.5,y=out[2*k+1]-127.5;
            t[j][0]+=x*cos(a)+y*sin(a);t[j][1]+=y*cos(a)-x*sin(a);
        }
        double db[3];for(int j=0;j<3;j++)db[j]=20*log10(hypot(t[j][0],t[j][1])/m/127.5+1e-9);
        LS_CHECK(fabs(db[0]-dbfs)<.3);LS_CHECK(db[1]<db[0]-45);LS_CHECK(db[2]<db[0]-38);
    }
    free(in);free(out);free(ws);
}

/* ---- which channels carry power ---- */

LS_CASE(a_carrier_stands_out_of_the_chips_levels)
{
    fresh();
    const uint32_t low=729000000,high=756000000;const unsigned n=(high-low)/100000+1,bins=(high-low)/CELL_BIN;
    float *dbm=malloc(n*sizeof(*dbm));int8_t *db=malloc(bins);
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(low,high,dbm,n,NULL),LS_RADIO_OK);
    cell_lr_close();
    LS_EQ_INT(b.begins,1);LS_EQ_INT(b.ends,1);LS_CHECK(!b.bg && !b.svc);
    cell_bins_from_levels(dbm,n,low,high,db,bins,CELL_BIN);
    int8_t col[96];uint8_t mark[96];cell_plateau_t pl[CELL_PLATEAU_MAX];int fl;uint32_t cand[32];
    LS_EQ_INT(cell_columns(db,bins,low,CELL_BIN,col,mark,96,pl,CELL_PLATEAU_MAX,&fl),1);
    LS_CHECK(abs(fl+110)<=2);LS_CHECK(abs(pl[0].level+80)<=2);
    LS_CHECK(abs((int)(pl[0].lo/1000)-741500)<200 && abs((int)(pl[0].hi/1000)-750500)<200);
    const unsigned nc=cell_candidates(pl,1,low+700000,high-700000,cand,32);
    bool centre=false;for(unsigned i=0;i<nc;i++)centre|=cand[i]==746000000;
    LS_CHECK(centre && nc<=4);
    /* Nothing to read is nothing found, and out of range is clamped. */
    cell_bins_from_levels(NULL,n,low,high,db,bins,CELL_BIN);LS_EQ_INT(db[0],CELL_MISSING);
    const float odd[2]={-190,12};cell_bins_from_levels(odd,2,low,high,db,bins,CELL_BIN);
    LS_EQ_INT(db[0],-127);LS_EQ_INT(db[bins-1]<=0,1);
    free(dbm);free(db);
}

/* ---- sharing the chip ---- */

LS_CASE(mesh_gets_the_chip_in_the_middle_of_a_search_and_the_search_goes_on)
{
    fresh();b.want_at=4;b.busy=0;float dbm[64];
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
    LS_EQ_INT(b.holds,2);LS_EQ_INT(b.begins,2);LS_EQ_INT(b.ends,2);
    LS_CHECK(!b.released_while_scanning);
    for(int i=0;i<64;i++)LS_CHECK(fabsf(dbm[i]+110)<4);
    /* While the search works on samples the lease is watched, and lent. */
    fresh();static const int8_t quiet[4]={1,0,0,1};air=quiet;air_pairs=2;b.want_at=60;b.idle=100;
    static uint8_t iq[2*CELL_LR_SAMPLES];float gain;bool whole;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_capture(746000000,iq,CELL_LR_SAMPLES,&gain,&whole),LS_RADIO_OK);
    LS_CHECK(whole && !b.bg && b.drops==1);
    cell_lr_close();
}
LS_CASE(a_chip_in_other_hands_is_waited_for_then_reported)
{
    float dbm[64];
    fresh();b.busy=30;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
    LS_CHECK(!cell_lr_waiting());cell_lr_close();
    fresh();b.busy=1<<30;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_ERR_BUSY);
    LS_CHECK(b.us>=20000000 && b.us<22000000 && !b.begins && !cell_lr_waiting());
    b.stop=true;LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_ERR_STOPPED);
    cell_lr_close();
}
LS_CASE(a_sweep_the_chip_refuses_is_set_up_again)
{
    float dbm[64];
    for(int setup=0;setup<2;setup++) {
        fresh();if(setup)b.refuse_begins=2;else b.refuse_passes=2;
        LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
        LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
        LS_EQ_INT(b.begins,setup?1:3);LS_EQ_INT(b.ends,b.begins);
        for(int i=0;i<64;i++)LS_CHECK(fabsf(dbm[i]+110)<4);     /* nothing of the refused pass */
        cell_lr_close();LS_CHECK(!b.released_while_scanning);
    }
    /* A chip that never takes one is reported, and soon. */
    fresh();b.refuse_passes=1000;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_ERR_IO);
    LS_CHECK(b.us<1000000);LS_EQ_INT(b.ends,b.begins);
    cell_lr_close();LS_CHECK(!b.bg && !b.svc);
}
LS_CASE(an_apps_search_behind_the_screen_takes_the_lower_hold)
{
    float dbm[64];
    fresh();cell_lr_front(false);
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
    LS_CHECK(b.svc && !b.bg);
    cell_lr_close();LS_CHECK(!b.svc);
    /* CELL on screen where the screen may not keep the chip: the same. */
    fresh();b.allowed=false;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
    LS_CHECK(b.svc && !b.bg);cell_lr_close();
}
LS_CASE(mesh_switched_off_leaves_a_chip_the_search_sets_up_itself)
{
    float dbm[64];fresh();b.configured=false;b.asleep=true;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
    LS_EQ_INT(b.configures,1);LS_CHECK(!b.asleep);
    cell_lr_close();LS_CHECK(b.asleep && b.parks==1 && !b.bg && !b.svc);
    /* MESH had it running: it stays awake for MESH. */
    fresh();
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_levels(700000000,706300000,dbm,64,NULL),LS_RADIO_OK);
    cell_lr_close();LS_CHECK(!b.asleep && !b.parks);
}
LS_CASE(dropped_samples_are_taken_again_and_never_used)
{
    static const int8_t quiet[4]={9,-9,-9,9};air=quiet;air_pairs=2;
    static uint8_t iq[2*CELL_LR_SAMPLES];float gain;bool whole;
    fresh();b.gaps=1;
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_OK);
    LS_EQ_INT(cell_lr_capture(746000000,iq,CELL_LR_SAMPLES,&gain,&whole),LS_RADIO_OK);
    LS_CHECK(whole);LS_EQ_INT(b.streams,2);
    b.gaps=9;b.streams=0;
    LS_EQ_INT(cell_lr_capture(746000000,iq,CELL_LR_SAMPLES,&gain,&whole),LS_RADIO_OK);
    LS_CHECK(!whole);LS_EQ_INT(b.streams,3);
    b.gaps=0;b.no_memory=true;
    LS_EQ_INT(cell_lr_capture(746000000,iq,CELL_LR_SAMPLES,&gain,&whole),LS_RADIO_ERR_NO_MEMORY);LS_CHECK(!whole);
    b.no_memory=false;b.recovery_fails=true;
    LS_EQ_INT(cell_lr_capture(746000000,iq,CELL_LR_SAMPLES,&gain,&whole),LS_RADIO_ERR_IO);LS_CHECK(!whole);
    cell_lr_close();LS_CHECK(!b.bg && !b.svc);
}
LS_CASE(only_an_lr2021_hears_cells)
{
    fresh();LS_CHECK(cell_lr_fitted() && cell_lr_borrows("CELL WATCH") && !cell_lr_borrows("MESH") && !cell_lr_borrows(NULL));
    chip=LS_LORA_CHIP_SX126X;chip_name="SX1262";
    LS_CHECK(!cell_lr_fitted() && !cell_lr_borrows("CELL WATCH"));
    LS_EQ_INT(cell_lr_open(cancel_now,NULL),LS_RADIO_ERR_UNAVAILABLE);
    chip=LS_LORA_CHIP_LR20XX;chip_name="LR1121";LS_CHECK(!cell_lr_fitted());
}
