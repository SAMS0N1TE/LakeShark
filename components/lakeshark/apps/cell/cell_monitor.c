#include "cell_monitor.h"
#include "cell_c6.h"
#include "../../core/ls_mem_plain.h"
#include "cell_report.h"
#include "cell_look.h"
#include "cell_store.h"
#include "cell_lr.h"
#include "radio_choice.h"
#include "rtl-sdr.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "ls_sweep.h"
#include "ls_gps.h"
#include "ls_imu.h"
#include "ls_sdcard.h"
#include "ls_board_hw.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdatomic.h>
#include "ls_textpack.h"

static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static _Atomic(TaskHandle_t) worker;
static atomic_flag starting = ATOMIC_FLAG_INIT;
static StaticTask_t worker_tcb;
static bool endpoint_subscribed;
static cell_status_t state;   /* floor is read only with a spectrum, which sets it */
static int command;
static bool manual, pause_allowed, c6_trial;
static bool stopped;
static bool app_job;
static atomic_bool iq_closing;
static uint32_t channel;    /* CELL_LTE_CHANNEL's */
static bool walk_job(int job){return job==CELL_LTE_ALL || job==CELL_LTE_COMMON;}
static bool lte_job(int job){return job==CELL_C6 || job==CELL_C6_NR || job==CELL_LTE || walk_job(job) || job==CELL_LTE_DRIVE || job==CELL_LTE_CHANNEL;}
static uint32_t receiver_epoch, job_epoch;
EXT_RAM_BSS_ATTR static cell_baseline_t baseline, disk;
EXT_RAM_BSS_ATTR static int8_t measured[CELL_MAX_BINS];
EXT_RAM_BSS_ATTR static uint8_t streak[CELL_MAX_BINS];
static ls_sweep_plan_t plan;
static int tile_lat,tile_lon;
static bool located, external, context_ok, quiet, baseline_saved;
static const char *context_reason;
static int64_t last_motion;
static int64_t last_imu_sample;
static cell_motion_t motion;
/* The last LTE search. Cells live in PSRAM; the lock guards them with state.
 * The clock error belongs to the dongle: a replug starts it over (ppm_stale),
 * since the tuner's correction is back at zero. */
static EXT_RAM_BSS_ATTR cell_lte_t cells[CELL_MAX_CELLS];
static unsigned cell_n;
static cell_ppm_t ppm_acc;
/* The LR2021's crystal, from the same cells. It only narrows the search: the
 * chip's own correction belongs to `lora lrfcorr`. */
static cell_ppm_t lr_ppm;
static bool job_lr;         /* the job running now is on the LR2021 */
static int applied_ppm;
static bool ppm_verify;     /* a correction was applied and no cell has confirmed it yet */
static float ppm_before;    /* the estimate it was applied for */
static EXT_RAM_BSS_ATTR cell_status_t snapshot;   /* the worker's own copy, to keep its stack small */
static bool full_scan;
/* The setting, and what the job running now took at its start. */
static int gain_tenths=CELL_GAIN,job_gain=CELL_GAIN;
/* Channels this job has looked at: bands overlap, and a walk needs each once. */
static EXT_RAM_BSS_ATTR uint32_t looked[256];
static unsigned looked_n;
static volatile bool ppm_stale;
static int64_t scan_t0;
#define LTE_CANDIDATES 48
#define LTE_PLAN_POINTS 96

/* A lost receiver invalidates live evidence even while the worker is blocked
 * in USB I/O. Do not touch worker-owned baseline/streak storage here. */
static void invalidate_locked(void)
{
    state.compared=false;state.changed=0;
    for(unsigned i=0;i<state.rows;i++)state.row[i].flagged=false;
}
static void ppm_publish_locked(void)
{
    if(state.c6){state.ppm_known=state.ppm_applied=false;state.ppm_value=0;return;}
    cell_ppm_est_t e;
    state.ppm_known=cell_ppm_estimate(state.lr?&lr_ppm:&ppm_acc,&e);
    state.ppm=state.ppm_known?e.ppm:0;state.ppm_spread=state.ppm_known?e.spread:0;
    state.ppm_cells=state.ppm_known?e.n:0;
    state.ppm_value=state.lr?0:applied_ppm;state.ppm_applied=state.ppm_value!=0;
}
static void receiver_event(const ls_radio_endpoint_event_t *event,void *arg)
{
    (void)arg;
    if(strcmp(event->endpoint_id,LS_RADIO_ENDPOINT_RTL_USB))return;
    portENTER_CRITICAL(&lock);
    if(event->kind==LS_RADIO_ENDPOINT_DETACHED) {
        receiver_epoch++;state.receiver_missing=true;state.needs_relearn=true;
        state.baseline=false;state.baseline_saved=false;invalidate_locked();
        ppm_stale=true;
        if(!state.lr && !state.c6) {   /* another receiver goes on listening */
            state.ppm_known=state.ppm_applied=false;state.ppm=state.ppm_spread=0;
            state.ppm_cells=0;state.ppm_value=0;
            LS_SNPUTS(t_cell_monitor_receiver_removed_comparison_invalidated, state.message, sizeof(state.message), "Receiver removed; comparison invalidated");
        }
    } else if(state.receiver_missing) {
        state.receiver_missing=false;
        if(!state.lr && !state.c6)LS_SNPUTS(t_cell_monitor_receiver_restored_learn_after, state.message, sizeof(state.message), "Receiver restored; LEARN after antenna changes");
    }
    portEXIT_CRITICAL(&lock);
}
static void invalidate(void)
{
    memset(streak,0,sizeof(streak));
    portENTER_CRITICAL(&lock);invalidate_locked();portEXIT_CRITICAL(&lock);
}

static void message(const char *text)
{
    portENTER_CRITICAL(&lock);
    snprintf(state.message,sizeof(state.message),"%s",text);
    portEXIT_CRITICAL(&lock);
}
void cell_monitor_get(cell_status_t *out)
{
    portENTER_CRITICAL(&lock);
    *out=state;
    out->lte_count=cell_n;out->lte_sure=0;
    for(unsigned i=0;i<cell_n;i++)out->lte_sure+=cells[i].mib==CELL_MIB_OK;
    out->gated=!full_scan;out->gain=gain_tenths;out->stopped=stopped;
    out->lr_waiting=state.busy && state.lr && cell_lr_waiting();
    portEXIT_CRITICAL(&lock);
}
unsigned cell_monitor_cells(cell_lte_t *out,unsigned max)
{
    portENTER_CRITICAL(&lock);
    unsigned n=cell_n<max?cell_n:max;
    memcpy(out,cells,n*sizeof(cells[0]));
    portEXIT_CRITICAL(&lock);
    return n;
}
void cell_monitor_set_full_scan(bool full){portENTER_CRITICAL(&lock);full_scan=full;portEXIT_CRITICAL(&lock);}
bool cell_monitor_set_gain(int tenths)
{
    if(!cell_gain_valid(tenths))return false;
    portENTER_CRITICAL(&lock);gain_tenths=tenths;portEXIT_CRITICAL(&lock);
    return true;
}
/* The handheld tray edits a calibrated preset only between passes. */
int ls_cell_gain_steps(int *steps, int *setting)
{
    portENTER_CRITICAL(&lock);
    bool busy = state.busy;
    *setting = gain_tenths;
    portEXIT_CRITICAL(&lock);
    if (busy) return 0;
    for (int i=0; i<CELL_GAINS; i++) steps[i]=cell_gains[i];
    return CELL_GAINS;
}
void ls_cell_gain_set(int v)
{
    if (!v) v=CELL_GAIN;
    if (!cell_gain_valid(v)) return;
    portENTER_CRITICAL(&lock);
    if (!state.busy) gain_tenths=v;
    portEXIT_CRITICAL(&lock);
}
static bool cancel(void *arg)
{
    (void)arg;
    portENTER_CRITICAL(&lock); bool stop=stopped || (!state.lr && !state.c6 && receiver_epoch!=job_epoch); portEXIT_CRITICAL(&lock);
    return stop;
}

/* The stop notification interrupts a retry or an idle period between passes. */
static void pause_search(unsigned ms)
{
    const int64_t until=esp_timer_get_time()+1000LL*ms;
    for(int64_t left=until-esp_timer_get_time();left>0 && !cancel(NULL);left=until-esp_timer_get_time())
        ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS((left+999)/1000)+1);
}
static bool position(int *lat,int *lon)
{
    if(manual) {*lat=0;*lon=0;return false;}
    ls_gps_state_t g; ls_gps_get(&g);
    bool valid=cell_gps_valid(g.fix,g.last_fix_us,esp_timer_get_time(),g.lat_deg,g.lon_deg,g.hdop);
    *lat=valid?(int)floor(g.lat_deg*1000):0;
    *lon=valid?(int)floor(g.lon_deg*1000):0;
    return valid;
}
static void check_context(void)
{
    int lat,lon; bool fix=position(&lat,&lon);
    if(fix!=located) {context_ok=false;context_reason="GPS fix changed: retry or use SITE: LOCAL";}
    if(lat!=tile_lat || lon!=tile_lon) {context_ok=false;context_reason="GPS area changed: retry or use SITE: LOCAL";}
    if(ls_board_hw_antenna_is_external()!=external) {context_ok=false;context_reason="Antenna route changed: start a new baseline";}
    ls_imu_sample_t s;
    int64_t now=esp_timer_get_time();
    if(ls_imu_read(&s)) {
        last_imu_sample=now;
        if(!cell_motion_step(&motion,s.ax,s.ay,s.az,s.gx,s.gy,s.gz)) quiet=false;
    } else if(now-last_imu_sample>1000000) quiet=false;
}
static void progress(uint32_t tune,uint32_t tunes,void *arg)
{
    (void)arg;
    int64_t now=esp_timer_get_time();
    if(now-last_motion>=250000) {check_context();last_motion=now;}
    portENTER_CRITICAL(&lock);
    state.tune=tune; state.tunes=tunes;
    state.frequency=(uint32_t)ls_sweep_tune_center(&plan,tune-1);
    state.quiet=quiet;
    portEXIT_CRITICAL(&lock);
}
static void path(char *out,size_t n,const char *suffix,unsigned band)
{
    LS_SNPRINTF(t_cell_monitor_sdcard_cell_s_d, out,n,"/sdcard/cell/%s_%d_%d_b%u_a%u.%s",located?"gps":"local",
             tile_lat,tile_lon,band,external,suffix);
}
static bool read_baseline(unsigned band)
{
    if(!ls_sdcard_mounted()) return false;
    const char *ext[]={"bin","bak"}; char file[128];
    for(unsigned i=0;i<2;i++) {
        path(file,sizeof(file),ext[i],band);
        FILE *f=fopen(file,"rb"); if(!f) continue;
        bool ok=fread(&disk,1,sizeof(disk),f)==sizeof(disk) && fgetc(f)==EOF;
        fclose(f);
        if(ok && cell_baseline_valid(&disk,band,job_gain,tile_lat,tile_lon,located,external)) {
            baseline=disk; baseline_saved=true; return true;
        }
    }
    return false;
}
static bool save_baseline(unsigned band)
{
    if(!ls_sdcard_mounted()) return false;
    if(mkdir("/sdcard/cell",0775)!=0 && errno!=EEXIST) return false;
    char file[128],tmp[128],bak[128];
    path(file,sizeof(file),"bin",band); path(tmp,sizeof(tmp),"new",band); path(bak,sizeof(bak),"bak",band);
    FILE *f=fopen(tmp,"wb"); if(!f) return false;
    bool ok=fwrite(&baseline,1,sizeof(baseline),f)==sizeof(baseline);
    if(fflush(f)!=0 || fsync(fileno(f))!=0) ok=false;
    if(fclose(f)!=0) ok=false;
    if(!ok) {remove(tmp);return false;}
    struct stat st;
    bool had=stat(file,&st)==0;
    if(had) {
        if(remove(bak)!=0 && errno!=ENOENT) {remove(tmp);return false;}
        if(rename(file,bak)!=0) {remove(tmp);return false;}
    }
    if(rename(tmp,file)==0) return true;
    if(had) rename(bak,file);
    return false;
}
static void publish_rows(bool comparable,unsigned changed,uint32_t elapsed)
{
    cell_status_t next; cell_monitor_get(&next);
    next.rows=0; next.changed=changed;next.elapsed_ms=elapsed;next.compared=comparable;
    next.baseline=baseline.passes==3;next.quiet=quiet;
    next.spectrum_count=96;
    /* The same floor and carrier reading the LTE pre-pass makes, so the chart
     * can be drawn against the receiver's own noise rather than fixed dBFS. */
    cell_plateau_t carriers[CELL_PLATEAU_MAX];
    next.plateaus=cell_columns(measured,plan.n_bins,(uint32_t)plan.start_hz,CELL_BIN,next.spectrum,next.mark,96,
                               carriers,CELL_PLATEAU_MAX,&next.floor);
    memset(next.reference,CELL_MISSING,sizeof(next.reference));
    for(unsigned i=0;i<plan.n_bins;i++) {
        if(measured[i]==CELL_MISSING) continue;
        unsigned column=i*96/plan.n_bins;
        if(comparable && baseline.power[i]>next.reference[column])next.reference[column]=baseline.power[i];
        int delta=comparable?(int)measured[i]-baseline.power[i]:0;
        int score=comparable?delta:measured[i]; unsigned j=0;
        for(;j<next.rows;j++) {
            int other=comparable?next.row[j].delta:next.row[j].power;
            if(score>other) break;
        }
        if(j>=8) continue;
        if(next.rows<8) next.rows++;
        for(unsigned k=next.rows-1;k>j;k--) next.row[k]=next.row[k-1];
        next.row[j].hz=(uint32_t)ls_sweep_out_hz(&plan,i);
        next.row[j].power=measured[i];next.row[j].delta=delta;
        next.row[j].flagged=streak[i]>=3;
    }
    portENTER_CRITICAL(&lock);
    if(receiver_epoch==job_epoch) {
        state.rows=next.rows;state.changed=next.changed;state.elapsed_ms=next.elapsed_ms;
        state.compared=next.compared;state.baseline=next.baseline;state.quiet=next.quiet;
        state.baseline_saved=next.baseline && baseline_saved;
        memcpy(state.row,next.row,sizeof(state.row));
        state.spectrum_count=next.spectrum_count;
        memcpy(state.spectrum,next.spectrum,sizeof(state.spectrum));
        memcpy(state.reference,next.reference,sizeof(state.reference));
        memcpy(state.mark,next.mark,sizeof(state.mark));
        state.floor=next.floor;state.plateaus=next.plateaus;
    }
    portEXIT_CRITICAL(&lock);
    LS_PRINTF(fmt_cell_monitor_cell_pass_band_floor, "CELL_PASS band=%u floor=%d carriers=%u compared=%d changed=%u\n",
        cell_bands[next.band<cell_band_total?next.band:0].band,next.floor,next.plateaus,comparable,changed);
}
/* A pass that clipped the converter anywhere is the receiver's reading, not
 * the site's: it is neither learned nor compared. Published either way, so
 * the screen says when it clears. */
static bool clipped(unsigned band,const ls_sweep_rails_t *r)
{
    bool over=cell_overloaded(r->worst_rails,r->worst_samples);
    portENTER_CRITICAL(&lock);
    if(receiver_epoch==job_epoch) {
        state.overload=over;state.overload_hz=(uint32_t)r->worst_hz;
        state.rails=r->worst_rails;state.rail_samples=r->worst_samples;
    }
    portEXIT_CRITICAL(&lock);
    LS_PRINTF(fmt_cell_monitor_cell_rails_band_gain, "CELL_RAILS band=%u gain=%d worst_hz=%lu worst=%lu/%lu pass=%lu/%lu overload=%d\n",
        cell_bands[band].band,job_gain,(unsigned long)r->worst_hz,(unsigned long)r->worst_rails,
        (unsigned long)r->worst_samples,(unsigned long)r->rails,(unsigned long)r->samples,over);
    return over;
}
static void overload_message(void)
{
    portENTER_CRITICAL(&lock);uint32_t hz=state.overload_hz;portEXIT_CRITICAL(&lock);
    char text[80];
    LS_SNPRINTF(t_cell_monitor_rtl_overloaded_at_lower, text,sizeof(text),"RTL overloaded at %lu MHz - lower gain",(unsigned long)((hz+500000)/1000000));
    message(text);
}
static bool lte_yield(void *arg)
{
    int64_t *last=arg,now=esp_timer_get_time();
    if(now-*last>20000){vTaskDelay(1);*last=now;}
    return cancel(NULL);
}
static FILE *lte_journal(void)
{
    if(!ls_sdcard_mounted())return NULL;
    mkdir("/sdcard/cell",0775);
    const char *path="/sdcard/cell/lte.jsonl";struct stat st;
    if(stat(path,&st)==0 && st.st_size>1024*1024) {
        if(remove("/sdcard/cell/lte.previous.jsonl")!=0 && errno!=ENOENT)return NULL;
        if(rename(path,"/sdcard/cell/lte.previous.jsonl")!=0)return NULL;
    }
    return fopen(path,"ab");
}
static void journal_line(const char *text)
{
    if(!ls_sdcard_mounted())return;
    FILE *f=lte_journal();if(!f){message(LS_TEXT(t_cell_monitor_lte_found_sd_journal, "LTE found; SD journal unavailable"));return;}
    bool ok=fputs(text,f)>=0;
    if(fflush(f) || fsync(fileno(f)))ok=false;
    if(fclose(f))ok=false;
    if(!ok)message(LS_TEXT(t_cell_monitor_lte_found_sd_journal_2, "LTE found; SD journal write failed"));
}
static unsigned long long journal_epoch(void)
{
    time_t epoch=time(NULL);
    return (unsigned long long)(epoch>1735689600?epoch:0);
}
static void log_lte(unsigned band,const cell_seen_t *r,const cell_lte_t *c)
{
    if(!ls_sdcard_mounted())return;
    ls_gps_state_t g;ls_gps_get(&g);
    bool fix=cell_gps_valid(g.fix,g.last_fix_us,esp_timer_get_time(),g.lat_deg,g.lon_deg,g.hdop);
    char gps[96]="null",power[16]="null",ppm[16]="null",text[360];
    if(fix)snprintf(gps,sizeof(gps),"[%.6f,%.6f]",g.lat_deg,g.lon_deg);
    if(c->rsrp10!=CELL_NO_POWER)snprintf(power,sizeof(power),"%.1f",c->rsrp10/10.);
    portENTER_CRITICAL(&lock);bool known=state.ppm_known;float value=state.ppm;portEXIT_CRITICAL(&lock);
    if(known)snprintf(ppm,sizeof(ppm),"%.2f",(double)value);
    LS_SNPRINTF(fmt_cell_monitor_kind_lte_cell_epoch, text,sizeof(text),"{\"kind\":\"LTE_CELL\",\"epoch\":%llu,\"hz\":%lu,\"pci\":%d,\"sinr_db\":%.1f,\"cfo_hz\":%d,\"mib\":%s,\"n_rb\":%d,\"ports\":%d,\"sfn\":%d,\"band\":%u,\"earfcn\":%lu,\"rsrp_%s\":%s,\"ppm\":%s,\"gps\":%s}\n",
        journal_epoch(),(unsigned long)c->hz,r->pci,(double)r->sinr_db,r->cfo_hz,r->mib_sure?"true":"false",
        c->n_rb,c->ports,c->sfn,cell_bands[band].band,(unsigned long)c->earfcn,job_lr?"dbm":"dbfs",power,ppm,gps);
    journal_line(text);
}
static unsigned mark_col(unsigned band,uint32_t hz)
{
    uint32_t low=cell_bands[band].low,span=cell_bands[band].high-low;
    if(hz<low)return 0;
    unsigned col=(unsigned)((uint64_t)(hz-low)*96/span);
    return col>95?95:col;
}
static void mark_hz(unsigned band,uint32_t hz,uint8_t bit)
{
    portENTER_CRITICAL(&lock);state.mark[mark_col(band,hz)]|=bit;portEXIT_CRITICAL(&lock);
}
static void store_cell(const cell_lte_t *c)
{
    portENTER_CRITICAL(&lock);
    unsigned i=0;
    for(;i<cell_n;i++) if(cells[i].hz==c->hz && cells[i].pci==c->pci)break;
    if(i<CELL_MAX_CELLS) {
        if(i==cell_n)cell_n++;
        cells[i]=*c;
        state.last.hz=c->hz;state.last.pci=c->pci;
    }
    portEXIT_CRITICAL(&lock);
}
static void scan_progress(unsigned phase,unsigned tune,unsigned tunes,uint32_t hz)
{
    portENTER_CRITICAL(&lock);
    if(phase==CELL_PH_NAME_WEAK){
        const int margin=-(int)tune;
        if(!state.name_weak || margin>state.name_margin10)state.name_margin10=margin;
        state.name_weak++;
        portEXIT_CRITICAL(&lock);
        return;
    }
    state.phase=phase;
    if(phase==CELL_PH_NAMES){state.name_at=tune;state.name_total=tunes;}
    else {state.tune=tune;state.tunes=tunes;}
    if(hz)state.frequency=hz;
    state.scan_ms=(uint32_t)((esp_timer_get_time()-scan_t0)/1000);state.elapsed_ms=state.scan_ms;
    portEXIT_CRITICAL(&lock);
}
static void occupancy_progress(uint32_t tune,uint32_t tunes,void *arg)
{
    const ls_sweep_plan_t *p=arg;
    scan_progress(CELL_PH_OCCUPANCY,tune,tunes,(uint32_t)ls_sweep_tune_center(p,tune-1));
}
/* Which raster points of a pass sit on a carrier wide enough to
 * be LTE, and the pass for the screen. */
static void occupancy_read(unsigned band,const int8_t *pass,unsigned bins,uint32_t bin_hz,cell_plateau_t *pl,unsigned *np,uint32_t *cand,unsigned *nc)
{
    const uint32_t low=cell_bands[band].low,high=cell_bands[band].high;
    int floor_db;int8_t spectrum[96];uint8_t mark[96];
    *np=cell_columns(pass,bins,low,bin_hz,spectrum,mark,96,pl,CELL_PLATEAU_MAX,&floor_db);
    *nc=cell_candidates(pl,*np,low+700000,high-700000,cand,LTE_CANDIDATES);
    portENTER_CRITICAL(&lock);
    state.spectrum_count=96;memcpy(state.spectrum,spectrum,sizeof(spectrum));
    memset(state.reference,CELL_MISSING,sizeof(state.reference));memcpy(state.mark,mark,sizeof(mark));
    state.plateaus=*np;state.candidates=*nc;state.floor=floor_db;
    portEXIT_CRITICAL(&lock);
}
static unsigned lr_band;
static void lr_progress(unsigned at,unsigned of)
{
    const cell_band_t *b=&cell_bands[lr_band];
    scan_progress(CELL_PH_OCCUPANCY,at,of,b->low+(uint32_t)((uint64_t)(b->high-b->low)*at/of));
}
/* The same pass on the LR2021, which reads one 100 kHz slice at a time. */
static ls_radio_err_t lr_occupancy(unsigned band,cell_plateau_t *pl,unsigned *np,uint32_t *cand,unsigned *nc)
{
    const uint32_t low=cell_bands[band].low,high=cell_bands[band].high;
    const uint32_t bin=(high-low)/CELL_BIN<=CELL_MAX_BINS?CELL_BIN:CELL_RASTER_HZ;
    const unsigned points=(high-low)/CELL_RASTER_HZ+1,bins=(high-low)/bin;
    float *dbm=ls_mem_plain(heap_caps_malloc(points*sizeof(*dbm),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    /* A band up to 194 MHz wide has more of them than a survey pass. */
    int8_t *pass=bins<=CELL_MAX_BINS?measured:heap_caps_malloc(bins,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!dbm || !pass){free(dbm);if(pass!=measured)free(pass);return LS_RADIO_ERR_NO_MEMORY;}
    lr_band=band;
    scan_progress(CELL_PH_OCCUPANCY,0,points,low);
    message(LS_TEXT(t_cell_monitor_lte_measuring_which_carriers, "LTE: measuring which carriers are on air"));
    const ls_radio_err_t result=cell_lr_levels(low,high,dbm,points,lr_progress);
    if(result==LS_RADIO_OK) {
        cell_bins_from_levels(dbm,points,low,high,pass,bins,bin);
        occupancy_read(band,pass,bins,bin,pl,np,cand,nc);
    }
    free(dbm);if(pass!=measured)free(pass);
    return cancel(NULL)?LS_RADIO_ERR_STOPPED:result;
}
/* The cheap pass: 1.92 MS/s energy sweep over the band, then which raster
 * points sit on a carrier wide enough to be LTE. */
static ls_radio_err_t lte_occupancy(unsigned band,cell_plateau_t *pl,unsigned *np,uint32_t *cand,unsigned *nc)
{
    if(job_lr)return lr_occupancy(band,pl,np,cand,nc);
    ls_sweep_plan_t op;
    const uint32_t low=cell_bands[band].low,high=cell_bands[band].high;
    if(!ls_sweep_plan(low,high,CELL_BIN,1920000,&op) || op.n_bins>CELL_MAX_BINS)return LS_RADIO_ERR_INVALID;
    scan_progress(CELL_PH_OCCUPANCY,0,op.n_tunes,0);
    message(LS_TEXT(t_cell_monitor_lte_measuring_which_carriers, "LTE: measuring which carriers are on air"));
    ls_radio_err_t result=LS_RADIO_ERR_BUSY;
    ls_sweep_rails_t rails;
    for(int retry=0;retry<10 && result==LS_RADIO_ERR_BUSY && !cancel(NULL);retry++) {
        result=ls_sweep_run_rails(&op,job_gain,8,false,measured,occupancy_progress,cancel,&op,LS_RADIO_ENDPOINT_RTL_USB,&rails);
        if(result==LS_RADIO_ERR_BUSY)pause_search(300);
    }
    if(cancel(NULL))return LS_RADIO_ERR_STOPPED;
    if(result!=LS_RADIO_OK)return result;
    if(ls_sweep_gaps(&op,measured))return LS_RADIO_ERR_IO;
    /* Clipping makes images that look like carriers; the search still tries
     * them, since only a cell that synchronises is reported, but says so. */
    clipped(band,&rails);
    occupancy_read(band,measured,op.n_bins,CELL_BIN,pl,np,cand,nc);
    return LS_RADIO_OK;
}
/* One continuous capture at the tuner's centre, rejecting any that dropped
 * samples or arrived slowly. */
static bool lte_capture(ls_radio_session_t *session,uint8_t *iq,size_t bytes,ls_radio_err_t *error)
{
    ls_radio_err_t e=ls_radio_iq_start(session);
    size_t discard=0,n=0,total=0;int64_t start=esp_timer_get_time();uint64_t before=0;
    if(e==LS_RADIO_OK) {
        while(discard<65536 && !cancel(NULL)) {
            e=ls_radio_iq_read_cancel(session,iq,4096,100,&n,cancel,NULL);
            if(e!=LS_RADIO_OK)break;
            discard+=n;
        }
        start=esp_timer_get_time();before=rtlsdr_stream_dropped();
        while(e==LS_RADIO_OK && total<bytes && !cancel(NULL)) {
            size_t need=bytes-total;if(need>16384)need=16384;
            n=0;
            e=ls_radio_iq_read_cancel(session,iq+total,need,100,&n,cancel,NULL);total+=n;
            if(esp_timer_get_time()-start>1000000){e=LS_RADIO_ERR_TIMEOUT;break;}
        }
    }
    if(cancel(NULL))e=LS_RADIO_ERR_STOPPED;
    bool usable=e==LS_RADIO_OK && total==bytes && rtlsdr_stream_dropped()==before &&
        esp_timer_get_time()-start<(int64_t)bytes*25/48;   /* twice the sample time */
    ls_radio_iq_stop(session);
    *error=e;
    return usable;
}
/* Narrow the oscillator search to what the cells already heard say. A fresh
 * correction is still unproven: the search then reaches as far as it would put
 * the carriers had it gone the wrong way. Without any cell yet, a channel no
 * carrier stands out on (`quiet_channel`) is looked at for the first few ppm
 * only: the strong ones settle the clock. */
static void ppm_window(uint32_t hz,bool quiet_channel,int *centre,int *span)
{
    cell_ppm_est_t e;
    const bool known=cell_ppm_estimate(job_lr?&lr_ppm:&ppm_acc,&e),unproven=!job_lr && ppm_verify;
    cell_cfo_window(!known?0:unproven || e.agree*2<=e.n?1:e.agree,known?e.ppm:0.f,job_lr?0.f:(float)applied_ppm,hz,centre,span);
    if(known && unproven) {
        int reach=(int)(2*fabsf(e.ppm)*(float)hz/1e6f)+CELL_CFO_STEP;
        *span=reach<40000?reach:40000;
    } else if(!known && quiet_channel)*span=CELL_CFO_STEP;
}
/* Two cells that agree on the dongle's error make it worth correcting. The
 * first capture after a correction must then land where the estimate says,
 * or the correction is taken back: its sign is not assumed, it is checked.
 * `newest` is the absolute error that capture's cell implies. */
static void ppm_update(ls_radio_session_t *session,bool after_correction,float newest)
{
    cell_ppm_est_t e;
    if(after_correction && ppm_verify) {
        if(fabsf(newest-ppm_before)>3.f) {
            ls_radio_iq_set_ppm(session,0);
            applied_ppm=0;cell_ppm_reset(&ppm_acc);
            message(LS_TEXT(t_cell_monitor_clock_correction_did_not, "Clock correction did not hold: taken back"));
        }
        ppm_verify=false;
    }
    if(cell_ppm_estimate(&ppm_acc,&e) && e.agree>=2 && fabsf(e.ppm-(float)applied_ppm)>=1.f) {
        int want=(int)lroundf(e.ppm);
        if(ls_radio_iq_set_ppm(session,want)==LS_RADIO_OK){applied_ppm=want;ppm_before=e.ppm;ppm_verify=true;}
    }
    portENTER_CRITICAL(&lock);ppm_publish_locked();portEXIT_CRITICAL(&lock);
}
/* again: a further look at a channel being followed, for the list only.
 * gain_db: what the LR2021 added, for levels in dBm; 0 on the RTL-SDR. */
static void lte_found(unsigned band,uint32_t hz,const cell_look_t *look,ls_radio_session_t *session,float gain_db,bool again)
{
    /* The capture was taken under the correction in force now, whatever the
     * observations below lead to. */
    const float applied=job_lr?0.f:(float)applied_ppm;
    const bool after_correction=ppm_verify;
    float newest=0;bool seen=false;
    for(int i=0;i<look->count;i++) {
        const cell_seen_t *r=&look->cell[i];
        if(cell_ppm_add(job_lr?&lr_ppm:&ppm_acc,hz,r->pci,r->cfo_hz,applied)){newest=applied-(float)r->cfo_hz*1e6f/(float)hz;seen=true;}
    }
    if(seen && job_lr){portENTER_CRITICAL(&lock);ppm_publish_locked();portEXIT_CRITICAL(&lock);}
    else if(seen)ppm_update(session,after_correction,newest);
    for(int i=0;i<look->count;i++) {
        const cell_seen_t *r=&look->cell[i];
        cell_lte_t row={.hz=hz,.pci=(uint16_t)r->pci,.cfo=(int16_t)r->cfo_hz,.sinr10=(int16_t)lroundf(r->sinr_db*10),
            .rsrp10=r->level_dbfs>-190?(int16_t)lroundf((r->level_dbfs-gain_db)*10):CELL_NO_POWER,.mib=r->mib_sure?CELL_MIB_OK:CELL_MIB_FAILED};
        unsigned earfcn;
        if(cell_hz_to_earfcn(band,hz,&earfcn))row.earfcn=earfcn;
        if(r->mib_sure){row.n_rb=(uint8_t)r->mib.n_rb;row.ports=(uint8_t)r->mib.antenna_ports;row.sfn=(int16_t)r->mib.sfn;}
        portENTER_CRITICAL(&lock);state.mib_tried++;if(r->mib_sure)state.mib_done++;portEXIT_CRITICAL(&lock);
        store_cell(&row);
        mark_hz(band,hz,4);
        if(again)continue;
        log_lte(band,r,&row);
        portENTER_CRITICAL(&lock);float ppm=state.ppm;portEXIT_CRITICAL(&lock);
        LS_PRINTF(fmt_cell_monitor_cell_lte_hz_earfcn, "CELL_LTE hz=%lu earfcn=%lu pci=%d cfo=%d ppm=%.2f rsrp=%.1f sinr=%.1f mib=%d n_rb=%d ports=%d sfn=%d\n",
            (unsigned long)hz,(unsigned long)row.earfcn,r->pci,r->cfo_hz,(double)ppm,
            row.rsrp10==CELL_NO_POWER?-999.:row.rsrp10/10.,(double)r->sinr_db,r->mib_sure?2:r->mib_read?1:0,row.n_rb,row.ports,row.sfn);
        cell_monitor_get(&snapshot);cell_report_observe(&snapshot);
    }
}
static void look_step(int step)
{
    portENTER_CRITICAL(&lock);
    state.phase=step==CELL_STEP_MIB?CELL_PH_MIB:CELL_PH_SYNC;
    state.scan_ms=(uint32_t)((esp_timer_get_time()-scan_t0)/1000);state.elapsed_ms=state.scan_ms;
    portEXIT_CRITICAL(&lock);
    if(step==CELL_STEP_MIB)message(LS_TEXT(t_cell_monitor_lte_reading_the_broadcast, "LTE: reading the broadcast channel (MIB)"));
}
static uint32_t look_ms(void){return (uint32_t)(esp_timer_get_time()/1000);}
static void ppm_zero(void)
{
    ls_radio_requirements_t req={.required_caps=LS_RADIO_RX_IQ_U8,
        .min_hz=cell_bands[0].low,.max_hz=cell_bands[0].high,
        .sample_rate_hz=1920000,.iq_format=LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id=LS_RADIO_ENDPOINT_RTL_USB};
    ls_radio_session_t *session=NULL;
    ls_radio_err_t error=LS_RADIO_ERR_BUSY;
    for(int retry=0;retry<10 && error==LS_RADIO_ERR_BUSY && !cancel(NULL);retry++) {
        error=ls_radio_acquire("cell-ppm",&req,&session);
        if(error==LS_RADIO_ERR_BUSY)pause_search(300);
    }
    if(error==LS_RADIO_OK) {
        error=applied_ppm?ls_radio_iq_set_ppm(session,0):LS_RADIO_OK;
        ls_radio_release(session);
    }
    if(error==LS_RADIO_OK) {
        cell_ppm_reset(&ppm_acc);applied_ppm=0;ppm_verify=false;
        portENTER_CRITICAL(&lock);ppm_publish_locked();portEXIT_CRITICAL(&lock);
        message(LS_TEXT(t_cell_monitor_dongle_clock_correction_cleared, "Dongle clock correction cleared"));
    } else {
        char text[80];LS_SNPRINTF(t_cell_monitor_clock_correction_not_cleared, text,sizeof(text),"Clock correction not cleared: %s",ls_radio_err_name(error));message(text);
    }
}
static bool looked_at(uint32_t hz)
{
    for(unsigned i=0;i<looked_n;i++)if(looked[i]==hz)return true;
    return false;
}
/* only: that channel over and over; 0 what the band holds, once. */
#include "cell_rtl_names.inc"

static bool lte_scan(unsigned band,uint32_t only)
{
    static EXT_RAM_BSS_ATTR cell_look_t look;
    static EXT_RAM_BSS_ATTR uint32_t cand[LTE_CANDIDATES+LTE_PLAN_POINTS];
    const size_t iq_bytes=307200;       /* 80 ms: every cell and its MIB from one capture */
    uint8_t *iq=ls_mem_plain(heap_caps_malloc(iq_bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    void *ws=heap_caps_malloc(cell_look_workspace_size(1920000),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    ls_radio_session_t *session=NULL;
    ls_radio_err_t error=LS_RADIO_ERR_NO_MEMORY;
    unsigned tunes=0,on_air=0,attempted=0,usable_count=0,discarded_count=0,plateau_n=0,carriers=0;
    cell_plateau_t plateau[CELL_PLATEAU_MAX];
    const uint32_t low=cell_bands[band].low,high=cell_bands[band].high;
    const uint32_t first=low+700000,last=high-700000;
    bool gated;
    uint32_t occupancy_ms=0,sync_ms=0;
    int64_t phase_start;
    portENTER_CRITICAL(&lock);
    gated=!full_scan;
    memset(state.mark,0,sizeof(state.mark));
    state.phase=CELL_PH_IDLE;state.lte_attempted=state.lte_usable=state.lte_discarded=0;
    portEXIT_CRITICAL(&lock);
    if(!iq || !ws){message(LS_TEXT(t_cell_monitor_lte_allocation_failed, "LTE allocation failed"));goto done;}
    if(ppm_stale && !job_lr){cell_ppm_reset(&ppm_acc);applied_ppm=0;ppm_verify=false;ppm_stale=false;}
    if(job_lr){error=cell_lr_open(cancel,NULL);if(error!=LS_RADIO_OK)goto done;}
    portENTER_CRITICAL(&lock);ppm_publish_locked();state.gated=gated;portEXIT_CRITICAL(&lock);
    if(only){cand[0]=only;tunes=1;gated=true;portENTER_CRITICAL(&lock);state.candidates=1;portEXIT_CRITICAL(&lock);}
    else if(gated) {
        phase_start=esp_timer_get_time();
        error=lte_occupancy(band,plateau,&plateau_n,cand,&carriers);
        occupancy_ms=(uint32_t)((esp_timer_get_time()-phase_start)/1000);
        if(error!=LS_RADIO_OK)goto done;
        /* A cell reads below the level that lifts a carrier out of that pass,
         * so the channels networks commonly use are looked at either way. */
        unsigned all=cell_plan_points(band,cand,carriers,LTE_CANDIDATES+LTE_PLAN_POINTS);
        for(unsigned i=0;i<all;i++)if(!looked_at(cand[i])){cand[tunes++]=cand[i];if(i<carriers)on_air=tunes;}
        portENTER_CRITICAL(&lock);state.candidates=tunes;portEXIT_CRITICAL(&lock);
        if(!tunes){if(!all)message(LS_TEXT(t_cell_monitor_lte_no_carrier_above, "LTE: no carrier above floor; try LTE SCAN: FULL"));goto done;}
    } else tunes=(last-first)/CELL_RASTER_HZ+1;
    if(job_lr)error=LS_RADIO_OK;
    else {
        ls_radio_requirements_t req={.required_caps=LS_RADIO_RX_IQ_U8,
            .min_hz=low,.max_hz=high,
            .sample_rate_hz=1920000,.iq_format=LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
            .preferred_endpoint_id=LS_RADIO_ENDPOINT_RTL_USB};
        for(int retry=0;retry<10 && !cancel(NULL);retry++) {
            error=ls_radio_acquire("cell-lte",&req,&session);
            if(error!=LS_RADIO_ERR_BUSY)break;
            pause_search(300);
        }
    }
    if(error!=LS_RADIO_OK)goto done;
    phase_start=esp_timer_get_time();
    for(unsigned i=0;(only || i<tunes) && !cancel(NULL);i++) {
        const bool again=only && i;
        uint32_t hz=only?only:gated?cand[i]:first+CELL_RASTER_HZ*i;
        portENTER_CRITICAL(&lock);state.lte_attempted=++attempted;portEXIT_CRITICAL(&lock);
        scan_progress(CELL_PH_SYNC,only?1:i+1,tunes,hz);
        if(!again){cell_monitor_get(&snapshot);cell_report_activity(&snapshot,'P');}
        message(LS_TEXT(t_cell_monitor_lte_acquiring_30_ms, "LTE: receiving 80 ms"));
        float gain_db=job_gain/10.f;
        if(job_lr) {
        } else if(i==0) {
            ls_radio_iq_config_t cfg={.center_hz=hz,.sample_rate_hz=1920000,.bandwidth_hz=1920000,
                .gain_mode=LS_RADIO_GAIN_MANUAL,.gain_tenths_db=job_gain},actual;
            error=ls_radio_iq_configure(session,&cfg,&actual);
            if(error!=LS_RADIO_OK)break;
            if(actual.sample_rate_hz!=1920000){error=LS_RADIO_ERR_UNSUPPORTED;break;}
        } else if(!only) {
            uint64_t tuned;
            error=ls_radio_iq_retune(session,hz,false,&tuned);
            if(error!=LS_RADIO_OK)break;
        }
        bool usable;
        if(job_lr)error=cell_lr_capture(hz,iq,iq_bytes/2,&gain_db,&usable);
        else usable=lte_capture(session,iq,iq_bytes,&error);
        if(cancel(NULL))break;
        mark_hz(band,hz,2);
        if(error!=LS_RADIO_OK)usable=false;
        if(!usable) {
            portENTER_CRITICAL(&lock);state.lte_discarded=++discarded_count;portEXIT_CRITICAL(&lock);
            if(error!=LS_RADIO_OK)break;
            message(LS_TEXT(t_cell_monitor_lte_iq_gap_slow, "LTE IQ gap / slow capture: discarded"));continue;
        }
        portENTER_CRITICAL(&lock);state.lte_usable=++usable_count;portEXIT_CRITICAL(&lock);
        message(LS_TEXT(t_cell_monitor_lte_matching_repeated_pss, "LTE: matching sync and reference signals"));
        int centre,span;ppm_window(hz,gated && !only && i>=on_air,&centre,&span);
        int64_t yielded=esp_timer_get_time();
        const cell_look_io_t io={.yield=lte_yield,.arg=&yielded,.step=look_step,.ms=look_ms};
        bool decoded=cell_look(iq,iq_bytes/2,1920000,hz,cell_duplex(hz),centre,span,ws,NULL,&io,&look);
        if(!again)LS_PRINTF(fmt_cell_monitor_cell_look, "CELL_LOOK hz=%lu cells=%d find_ms=%lu mib_ms=%lu span=%d\n",
            (unsigned long)hz,look.count,(unsigned long)look.find_ms,(unsigned long)look.mib_ms,span);
        if(cancel(NULL))break;
        if(!decoded){error=LS_RADIO_ERR_IO;break;}
        if(!again && looked_n<256)looked[looked_n++]=hz;
        if(look.count) {
            if(isnan(gain_db)){gain_db=0;for(int c=0;c<look.count;c++)look.cell[c].level_dbfs=-200;}
            cell_store_look(hz,job_lr?CELL_BY_LR:CELL_BY_RTL,gain_db,&look);
#if CONFIG_IDF_TARGET_ESP32P4
            if(rtl_collect && !again)rtl_names_offer(hz,&look);
#endif
            lte_found(band,hz,&look,session,job_lr?gain_db:0.f,again);
        }
        if(only)cell_store_save(false);
    }
    sync_ms=(uint32_t)((esp_timer_get_time()-phase_start)/1000);
    portENTER_CRITICAL(&lock);state.phase=CELL_PH_IDLE;state.tune=tunes;state.tunes=tunes;portEXIT_CRITICAL(&lock);
    if(cancel(NULL))message(LS_TEXT(t_cell_monitor_lte_search_stopped_cells, "LTE search stopped; cells found so far are kept"));
    else if(error==LS_RADIO_OK)message(cell_coverage_complete(tunes,attempted,usable_count,discarded_count)?
        "LTE search done":
        usable_count?"LTE partial coverage; windows discarded":"LTE failed; no usable windows");
done:
    if(session){ls_radio_iq_stop(session);ls_radio_release(session);}
    if(job_lr)cell_lr_close();
    free(iq);free(ws);
    portENTER_CRITICAL(&lock);state.phase=CELL_PH_IDLE;portEXIT_CRITICAL(&lock);
    if(cancel(NULL))message(LS_TEXT(t_cell_monitor_lte_search_stopped_cells, "LTE search stopped; cells found so far are kept"));
    else if(error!=LS_RADIO_OK){char text[80];snprintf(text,sizeof(text),"LTE receiver: %s",ls_radio_err_name(error));message(text);
        portENTER_CRITICAL(&lock);state.failed=true;portEXIT_CRITICAL(&lock);}
    bool complete=!cancel(NULL) && error==LS_RADIO_OK &&
        (!tunes || cell_coverage_complete(tunes,attempted,usable_count,discarded_count));
    {
        cell_monitor_get(&snapshot);
        LS_PRINTF(fmt_cell_monitor_cell_scan_band_mode, "CELL_SCAN band=%u mode=%s occupancy_ms=%lu plateaus=%u candidates=%u/%u look_ms=%lu mib=%u/%u cells=%u ppm=%.2f applied=%d total_ms=%lu complete=%d\n",
            cell_bands[band].band,gated?"gated":"full",(unsigned long)occupancy_ms,plateau_n,carriers,tunes,
            (unsigned long)sync_ms,snapshot.mib_done,snapshot.mib_tried,snapshot.lte_count,
            snapshot.ppm_known?(double)snapshot.ppm:0.,snapshot.ppm_value,(unsigned long)((esp_timer_get_time()-scan_t0)/1000),complete);
    }
    if(ls_sdcard_mounted()) {
        char text[240];
        LS_SNPRINTF(fmt_cell_monitor_kind_lte_coverage_band, text,sizeof(text),"{\"kind\":\"LTE_COVERAGE\",\"band\":%u,\"planned\":%u,\"attempted\":%u,\"usable\":%u,\"discarded\":%u,\"gated\":%s,\"plateaus\":%u,\"occupancy_ms\":%lu,\"look_ms\":%lu,\"complete\":%s}\n",
            band,tunes,attempted,usable_count,discarded_count,gated?"true":"false",plateau_n,
            (unsigned long)occupancy_ms,(unsigned long)sync_ms,complete?"true":"false");
        journal_line(text);
    }
    return complete;
}
static void band_result(unsigned row,bool ok)
{
    portENTER_CRITICAL(&lock);
    if(ok){state.band_done|=1u<<row;state.band_missed&=~(1u<<row);}
    else {state.band_missed|=1u<<row;state.band_done&=~(1u<<row);}
    portEXIT_CRITICAL(&lock);
}
static void search_end(uint32_t refused,unsigned good)
{
    if(cancel(NULL))return;
    portENTER_CRITICAL(&lock);
    state.searched=good>0;state.failed=refused && !good;
    portEXIT_CRITICAL(&lock);
}
#if CONFIG_LS_C6_SDR
static void c6_trial_found(uint32_t hz,const cell_look_t *look)
{
    (void)hz;
    for(int i=0;i<look->count;i++){
        const cell_seen_t *cell=&look->cell[i];
        printf("CELL_C6_DECODE pci=%d cfo_hz=%d mib=%d sib1=%d\n",
               cell->pci,cell->cfo_hz,cell->mib_sure,cell->sib1_read);
        if(!cell->sib1_read)continue;
        for(int k=0;k<cell->sib1.info.plmns;k++){
            const lte_plmn_t *p=&cell->sib1.info.plmn[k];
            printf("CELL_C6_PLMN mcc=%03u mnc=%0*u operator=%s\n",
                   (unsigned)p->mcc,(int)p->mnc_digits,(unsigned)p->mnc,cell_operator(p));
        }
    }
}
static void c6_found(uint32_t hz,const cell_look_t *look)
{
    // Only confirmed sync reaches this callback. Keep uncalibrated levels
    // out of the LR2021 power history and the dongle's PPM estimator.
    if(look->count==1 && look->cell[0].sib1_read){
        cell_store_name(hz,CELL_BY_C6,look);
        cell_store_save(false);
    } else cell_store_look(hz,CELL_BY_C6 | (look->cell[0].nr_scs?CELL_BY_NR:0),0,look);
    for(int i=0;i<look->count;i++){
        const cell_seen_t *p=&look->cell[i];
        if(p->sib1_read){portENTER_CRITICAL(&lock);state.lte_named++;portEXIT_CRITICAL(&lock);}
        cell_lte_t row={.hz=hz,.pci=p->pci,.rsrp10=CELL_NO_POWER,
            .mib=p->mib_sure?CELL_MIB_OK:CELL_MIB_FAILED,
            .n_rb=p->mib_sure?p->mib.n_rb:0,.ports=p->mib_sure?p->mib.antenna_ports:0};
        store_cell(&row);
    }
}
#endif

static void task(void *arg)
{
    (void)arg;
    cell_store_load();                  /* what the card remembers is there before the first search */
    cell_store_region_refresh();
    cell_report_init();
    for(;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        cell_status_t initial;cell_monitor_get(&initial);
        if(!initial.busy){cell_store_load();cell_store_region_refresh();continue;}
        unsigned band=initial.band; int job=command;bool complete_lte=false;
        job_gain=initial.gain;job_lr=initial.lr;
        if(initial.stopped)goto idle;
        if(initial.needs_relearn) {memset(&baseline,0,sizeof(baseline));baseline_saved=false;}
        located=position(&tile_lat,&tile_lon);external=ls_board_hw_antenna_is_external();
        portENTER_CRITICAL(&lock);
        state.located=located;state.external=external;state.sd=ls_sdcard_mounted();
        portEXIT_CRITICAL(&lock);
        if(lte_job(job)) {
            /* The decoder lives in the CELL app's module (cell_look.h). This first
             * call brings it in, here, while no receiver is held yet. Everything
             * after it only uses what is there. */
            if(!cell_look_workspace_size(1920000)) {
                if(c6_trial)puts("CELL_C6_TRIAL_END decoder unavailable");
                message(LS_TEXT(t_cell_monitor_no_decoder, "The LTE decoder is missing: open CELL WATCH to load it"));
                portENTER_CRITICAL(&lock);state.failed=state.no_decoder=true;portEXIT_CRITICAL(&lock);
                goto finished;
            }
            cell_store_load();
            cell_store_region_refresh();
            complete_lte=true;scan_t0=esp_timer_get_time();looked_n=0;
#if CONFIG_IDF_TARGET_ESP32P4
            rtl_collect=!job_lr && (job==CELL_LTE || job==CELL_LTE_ALL || job==CELL_LTE_COMMON);
            rtl_target_count=0;
#endif
#if CONFIG_LS_C6_SDR
            if((job==CELL_C6 || job==CELL_C6_NR)){
                int64_t yielded=esp_timer_get_time();
                cell_c6_io_t io={.pause_allowed=pause_allowed,.stop=lte_yield,.arg=&yielded,
                    .progress=scan_progress,.found=c6_trial?c6_trial_found:c6_found};
                const char *result=cell_c6_scan(job==CELL_C6_NR?UINT32_MAX:channel,&io);
                if(c6_trial)printf("CELL_C6_TRIAL_END %s\n",result);
                message(result);
                complete_lte=!strcmp(result,"C6 search done");
                portENTER_CRITICAL(&lock);
                state.failed=!complete_lte && !stopped;state.searched=complete_lte;state.phase=CELL_PH_IDLE;
                portEXIT_CRITICAL(&lock);
                if(!c6_trial)cell_store_save(true);
                goto finished;
            }
#endif
            /* The band asked for first, then the others in turn. One the
             * receiver refused gets a second go at the end, when others did
             * work, and is named when that fails too. */
            uint8_t list[32]={(uint8_t)band};
            unsigned rows=1,from=0;
            if(walk_job(job)) {
                rows=cell_region_walk(cell_region(),job==CELL_LTE_COMMON?CELL_REACH_RTL:job_lr?CELL_REACH_LR:CELL_REACH_RTL,list);
                /* The band shown, or the wider one that covers it, comes first. */
                for(unsigned i=rows;i--;)
                    if(cell_bands[list[i]].low<=cell_bands[band].low && cell_bands[list[i]].high>=cell_bands[band].high)from=i;
                portENTER_CRITICAL(&lock);state.band_plan=cell_rows_mask(list,rows);portEXIT_CRITICAL(&lock);
            }
            uint32_t refused=0;unsigned good=0;
            for(unsigned go=0;go<2 && !cancel(NULL);go++) {
                if(go && (!refused || !good))break;
                for(unsigned i=0;i<rows && !cancel(NULL);i++) {
                    const unsigned row=list[(from+i)%rows];
                    if(go && !(refused>>row&1))continue;
                    portENTER_CRITICAL(&lock);state.band=row;state.spectrum_count=0;portEXIT_CRITICAL(&lock);
                    const bool whole=lte_scan(row,job==CELL_LTE_CHANNEL?channel:0);
                    if(cancel(NULL)){complete_lte=false;break;}
                    if(job!=CELL_LTE_CHANNEL){
                        band_result(row,whole);
                        if(whole)cell_store_searched(row,job_lr?CELL_BY_LR:CELL_BY_RTL);
                    }
                    if(!whole)refused|=1u<<row;
                    else {refused&=~(1u<<row);good++;}
#if CONFIG_IDF_TARGET_ESP32P4
                    rtl_names_read();
                    rtl_target_count=0;
#endif
                    cell_store_save(false);
                }
            }
            if(refused)complete_lte=false;
            search_end(refused,good);
            if(cancel(NULL))message(LS_TEXT(t_cell_monitor_lte_search_stopped_cells, "LTE search stopped; cells found so far are kept"));
            cell_store_save(job!=CELL_LTE_DRIVE || cancel(NULL));
            goto finished;
        }
        if(job==CELL_PPM_ZERO){ppm_zero();goto finished;}
        if(!manual && !located) {invalidate();message(LS_TEXT(t_cell_monitor_gps_no_fix_wait, "GPS NO FIX: wait or select SITE: LOCAL"));goto finished;}
        memset(streak,0,sizeof(streak));
        if(!cell_baseline_valid(&baseline,band,job_gain,tile_lat,tile_lon,located,external)) {memset(&baseline,0,sizeof(baseline));baseline_saved=false;}
        if(job==CELL_LOAD && initial.needs_relearn) {
            message(LS_TEXT(t_cell_monitor_receiver_changed_learn_a, "Receiver changed: LEARN a fresh antenna baseline"));goto finished;
        }
        if(job==CELL_LOAD || (located && job==CELL_WATCH && !initial.needs_relearn && baseline.passes!=3)) {
            bool loaded=read_baseline(band);
            if(job==CELL_LOAD) {
                message(loaded?(located?"GPS baseline loaded from SD":"Local baseline loaded: verify same site"):
                        "No valid SD baseline for this site / band");
                goto finished;
            }
        }
        if(job==CELL_LEARN) {
            memset(&baseline,0,sizeof(baseline));
            baseline_saved=false;
            baseline.magic=0x43454c4c;baseline.version=CELL_BASELINE_VERSION;baseline.band=band;
            baseline.receiver=CELL_RECEIVER_RTL;baseline.calibration=CELL_CALIBRATION;
            baseline.rate=CELL_RATE;baseline.gain=(uint32_t)job_gain;
            baseline.lat_tile=tile_lat;baseline.lon_tile=tile_lon;baseline.located=located;
            baseline.antenna=external;baseline.created=(uint32_t)time(NULL);
            memset(baseline.power,CELL_MISSING,sizeof(baseline.power));
        }
        if(!ls_sweep_plan(cell_bands[band].low,cell_bands[band].high,CELL_BIN,CELL_RATE,&plan) || plan.n_bins>CELL_MAX_BINS) {
            message("Invalid sweep plan");goto finished;
        }
        unsigned passes=0;
        /* Give a touch on LEARN time to settle before measuring movement. */
        message(LS_TEXT(t_cell_monitor_settling_for_3_seconds, "Settling for 3 seconds; keep device still"));
        last_imu_sample=0;
        /* The settling time also learns what the gyro reads at rest. */
        cell_motion_reset(&motion);
        for(int i=0;i<12 && !cancel(NULL);i++) {
            ls_imu_sample_t sample;
            if(ls_imu_read(&sample)) {
                last_imu_sample=esp_timer_get_time();
                cell_motion_step(&motion,sample.ax,sample.ay,sample.az,sample.gx,sample.gy,sample.gz);
            }
            pause_search(250);
        }
        while(!cancel(NULL)) {
            context_ok=true;context_reason="Site changed";quiet=true;last_motion=0;check_context();
            int64_t started=esp_timer_get_time();
            message(job==CELL_LEARN?"Learning: keep antenna and device still":"Sweeping cellular downlink spectrum");
            portENTER_CRITICAL(&lock);state.tune=0;state.tunes=plan.n_tunes;portEXIT_CRITICAL(&lock);
            ls_sweep_rails_t rails;
            ls_radio_err_t result=ls_sweep_run_rails(&plan,job_gain,8,false,measured,progress,cancel,NULL,LS_RADIO_ENDPOINT_RTL_USB,&rails);
            if(result==LS_RADIO_ERR_BUSY && passes==0 && esp_timer_get_time()-started<1000000) {
                message(LS_TEXT(t_cell_monitor_waiting_for_receiver_to, "Waiting for receiver to park"));pause_search(300);
                /* Bounded retry; a different owner may legitimately hold it. */
                for(int retry=0;retry<10 && result==LS_RADIO_ERR_BUSY && !cancel(NULL);retry++) {
                    result=ls_sweep_run_rails(&plan,job_gain,8,false,measured,progress,cancel,NULL,LS_RADIO_ENDPOINT_RTL_USB,&rails);
                    if(result==LS_RADIO_ERR_BUSY) pause_search(300);
                }
            }
            check_context();
            if(cancel(NULL) || result==LS_RADIO_ERR_STOPPED) {
                invalidate();cell_status_t current;cell_monitor_get(&current);
                message(current.receiver_missing?"Receiver removed; reconnect then LEARN":
                        current.needs_relearn?"Receiver changed; LEARN after antenna swap":
                        "Stopped; incomplete sweep discarded");break;
            }
            if(result!=LS_RADIO_OK || ls_sweep_gaps(&plan,measured)) {
                invalidate();
                char text[80];LS_SNPRINTF(t_cell_monitor_sweep_failed_s_no, text,sizeof(text),"Sweep failed: %s; no comparison",result==LS_RADIO_OK?"missing IQ":ls_radio_err_name(result));
                message(text);break;
            }
            passes++;
            bool overload=clipped(band,&rails);
            bool valid_base=cell_baseline_valid(&baseline,band,job_gain,tile_lat,tile_lon,located,external);
            bool comparable=valid_base && context_ok && quiet && !overload;
            unsigned changed=cell_compare(baseline.power,measured,streak,plan.n_bins,comparable);
            if(job==CELL_LEARN) {
                if(!context_ok || !quiet) {invalidate();message(!context_ok?context_reason:"Motion / stale IMU: rest device and retry");break;}
                /* Another pass at the same gain clips the same way: stop, and
                 * show this one so the operator sees where. */
                if(overload) {
                    invalidate();
                    portENTER_CRITICAL(&lock);state.passes=passes;portEXIT_CRITICAL(&lock);
                    publish_rows(false,0,(uint32_t)((esp_timer_get_time()-started)/1000));
                    overload_message();break;
                }
                for(unsigned i=0;i<plan.n_bins;i++) if(measured[i]>baseline.power[i]) baseline.power[i]=measured[i];
                baseline.passes++;baseline.count=plan.n_bins;
            }
            portENTER_CRITICAL(&lock);state.passes=passes;portEXIT_CRITICAL(&lock);
            publish_rows(comparable,changed,(uint32_t)((esp_timer_get_time()-started)/1000));
            if(job!=CELL_LEARN) {cell_status_t report;cell_monitor_get(&report);cell_report_observe(&report);}
            if(job==CELL_LEARN && baseline.passes==3) {
                check_context();
                if(!context_ok) {baseline.passes=0;invalidate();message(context_reason);break;}
                baseline.checksum=cell_checksum(&baseline);
                portENTER_CRITICAL(&lock);
                if(receiver_epoch==job_epoch)state.needs_relearn=false;
                portEXIT_CRITICAL(&lock);
                baseline_saved=save_baseline(band);
                message(baseline_saved?"Baseline saved to SD; START to compare":"Baseline ready in RAM; SD save failed");break;
            }
            if(!context_ok) {message(context_reason);break;}
            if(overload)overload_message();
            else message(!quiet?"Motion detected: comparison suppressed":!valid_base?"No baseline: LEARN captures three passes":changed?"Persistent RF change; identity unknown":"No persistent rise above threshold");
            pause_search(2000);
        }
finished:
        if(cancel(NULL))invalidate();
        portENTER_CRITICAL(&lock);
        state.baseline=(manual || located) && !state.needs_relearn && cell_baseline_valid(&baseline,band,job_gain,tile_lat,tile_lon,located,external);
        state.baseline_saved=state.baseline && baseline_saved;
        state.learning=false;
        portEXIT_CRITICAL(&lock);
        cell_status_t report;cell_monitor_get(&report);
        if(report.receiver_missing && !report.lr && !report.c6)cell_report_observe(&report);
        else if(!c6_trial && cancel(NULL))cell_report_activity(&report,'S');
        else if(!c6_trial && lte_job(job))cell_report_activity(&report,complete_lte?'C':'F');
idle:
        portENTER_CRITICAL(&lock);state.busy=false;state.learning=false;portEXIT_CRITICAL(&lock);
    }
}
void cell_monitor_init(void)
{
    if(worker) {xTaskNotifyGive(worker);return;}
    if(atomic_flag_test_and_set(&starting))return;
    if(worker) {xTaskNotifyGive(worker);goto done;}
    if(!endpoint_subscribed) {
        endpoint_subscribed=ls_radio_endpoint_subscribe(receiver_event,NULL)>=0;
        if(!endpoint_subscribed) {message(LS_TEXT(t_cell_monitor_receiver_subscription_failed, "Receiver subscription failed"));goto done;}
    }
    message(LS_TEXT(t_cell_monitor_select_band_then_learn, "Select band, then LEARN or START"));
    /* Permanent worker: PSRAM stack avoids exhausting the UI's internal heap.
       ESP-IDF task stack sizes are bytes, including the static creation API. */
    StackType_t *stack=heap_caps_malloc(8192,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!stack) {message(LS_TEXT(t_cell_monitor_worker_allocation_failed, "Worker allocation failed"));goto done;}
    worker=xTaskCreateStaticPinnedToCore(task,"cell_watch",8192,NULL,2,
                                          stack,&worker_tcb,tskNO_AFFINITY);
    if(!worker) {
        heap_caps_free(stack);
        message(LS_TEXT(t_cell_monitor_worker_allocation_failed, "Worker allocation failed"));
    }
done:
    atomic_flag_clear(&starting);
}
/* The registry may be busy, with the dongle waking or another app reading:
 * what it said last holds then, and only the first answer is waited for. */
static bool rtl_here(void)
{
    static volatile bool asked,here;
    ls_radio_endpoint_info_t info;
    const ls_radio_err_t rc=ls_radio_endpoint_get_within(LS_RADIO_ENDPOINT_RTL_USB,&info,asked?0:20);
    if(rc==LS_RADIO_ERR_BUSY)return !asked || here;
    here=rc==LS_RADIO_OK && info.present;
    asked=true;
    return here;
}
int cell_monitor_receiver(void)
{
    const bool lr=cell_lr_fitted();
    if(lr && ls_rsel_saved(LS_RSEL_CELL)==LS_RSEL_LORA)return CELL_RX_LR;
    return rtl_here()?CELL_RX_RTL:lr?CELL_RX_LR:CELL_RX_NONE;
}
unsigned cell_monitor_reach(void){return cell_monitor_receiver()==CELL_RX_LR?CELL_REACH_LR:CELL_REACH_RTL;}
static bool request_from(int job,unsigned band,bool manual_site,uint32_t hz,bool consent,bool app,bool trial)
{
#if !CONFIG_LS_C6_SDR
    if((job==CELL_C6 || job==CELL_C6_NR))return false;
#endif
    const bool lr=(job==CELL_LTE || walk_job(job) || job==CELL_LTE_CHANNEL) && cell_monitor_receiver()==CELL_RX_LR;
    const bool c6=job==CELL_C6 || job==CELL_C6_NR;
    if(!worker || band>=cell_band_total || (!c6 && !(cell_row_reach(band)&(lr?CELL_REACH_LR:CELL_REACH_RTL))) || job<CELL_WATCH || job>CELL_LTE_COMMON) return false;
    portENTER_CRITICAL(&lock);
    if(state.busy) {portEXIT_CRITICAL(&lock);return false;}
    bool missing=state.receiver_missing,relearn=state.needs_relearn;
    if(job==CELL_PPM_ZERO)state.busy=true;   /* a short chore: the screen keeps what it shows */
    else {
        const uint32_t done=state.band_done,missed=state.band_missed,plan_=state.band_plan,at=state.search_at;
        memset(&state,0,sizeof(state));state.busy=true;state.learning=job==CELL_LEARN;state.band=band;
        if(!walk_job(job)){state.band_done=done;state.band_missed=missed;state.band_plan=plan_;}
        state.search_at=lte_job(job)?(uint32_t)(esp_timer_get_time()/1000000):at;
        state.floor=CELL_MISSING;
        state.lr=lr;state.c6=(job==CELL_C6 || job==CELL_C6_NR);state.lte=lte_job(job);state.walk=walk_job(job);ppm_publish_locked();
        if(state.lte)cell_n=0;
        state.receiver_missing=missing;state.needs_relearn=relearn;
        state.manual_site=manual_site;
    }
    job_epoch=receiver_epoch;
    pause_allowed=consent;app_job=app;c6_trial=trial;stopped=false;command=job;manual=manual_site;channel=hz;
    portEXIT_CRITICAL(&lock);
    xTaskNotifyGive(worker);return true;
}
static bool request(int job,unsigned band,bool manual_site,uint32_t hz)
{
    return request_from(job,band,manual_site,hz,false,false,false);
}
bool cell_monitor_request(int job,unsigned band,bool manual_site){return job!=CELL_LTE_CHANNEL && request(job,band,manual_site,0);}
bool cell_monitor_c6_foreground(bool nr,uint32_t hz)
{
    if(hz && (nr || !cell_c6_lte_hz(hz)))return false;
    return request_from(nr?CELL_C6_NR:CELL_C6,0,false,hz,true,false,false);
}
bool cell_monitor_c6_trial(uint32_t hz,bool consent)
{
    if(!cell_c6_lte_hz(hz))return false;
    return request_from(CELL_C6,0,false,hz,consent,false,true);
}
bool cell_monitor_c6_trial_busy(void)
{
    portENTER_CRITICAL(&lock);
    bool busy=c6_trial && state.busy;
    portEXIT_CRITICAL(&lock);
    return busy;
}
void cell_monitor_c6_trial_stop(void)
{
    portENTER_CRITICAL(&lock);
    const bool wake=c6_trial && state.busy && !stopped;
    if(wake)stopped=true;
    portEXIT_CRITICAL(&lock);
    if(wake && worker)xTaskNotifyGive(worker);
}
static bool request_channel(uint32_t hz,bool app)
{
    int band=cell_band_for_hz(hz);
#if CONFIG_LS_C6_SDR
    if(cell_c6_lte_hz(hz))return request_from(CELL_C6,band<0?0:(unsigned)band,false,hz,false,app,false);
#endif
    return band>=0 && cell_hz_to_earfcn((unsigned)band,hz,NULL) && request_from(CELL_LTE_CHANNEL,(unsigned)band,false,hz,false,app,false);
}
bool cell_monitor_request_channel(uint32_t hz){return request_channel(hz,false);}
bool cell_monitor_request_app(int job,unsigned band,uint32_t hz)
{
    return hz ? request_channel(hz,true) : request_from(job,band,false,0,false,true,false);
}
static void stop_job(bool app)
{
    portENTER_CRITICAL(&lock);
    const bool stop=!app || app_job;
    const bool wake=stop && state.busy && !stopped;
    if(stop)stopped=true;
    portEXIT_CRITICAL(&lock);
    if(wake && worker)xTaskNotifyGive(worker);
}
void cell_monitor_stop(void){stop_job(false);}
void cell_monitor_stop_app(void){stop_job(true);}
bool cell_monitor_receiver_closing(void)
{
    portENTER_CRITICAL(&lock);const bool closing=state.busy && stopped;portEXIT_CRITICAL(&lock);
    return closing || atomic_load(&iq_closing);
}
const void *cell_monitor_gain_owner(void)
{
    /* The shared RF tray keeps the identity after the screen closes. */
    static const char owner;
    return &owner;
}
bool cell_monitor_busy(void)
{
    portENTER_CRITICAL(&lock);const bool busy=state.busy;portEXIT_CRITICAL(&lock);
    return busy;
}
void cell_monitor_iq_closing(bool closing) {atomic_store(&iq_closing,closing);}
void cell_monitor_wait_stopped(void)
{
    cell_monitor_stop();
    cell_status_t s;
    do {cell_monitor_get(&s);if(s.busy)vTaskDelay(pdMS_TO_TICKS(10));} while(s.busy);
}
bool cell_monitor_clear_ppm(void)
{
    cell_status_t s;cell_monitor_get(&s);
    return cell_monitor_request(CELL_PPM_ZERO,s.band,s.manual_site);
}
