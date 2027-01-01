#include "../../core/ls_mem_plain.h"
#include "esp_log.h"
#include "rec_watch.h"
#include "hackrf_radio.h"
#include "rec_state.h"
#include "ls_mixrf.h"
#include "ls_mixrf_control.h"
#include "ls_lora.h"
#include "ls_fsk_capture.h"
#include "rec_lr_ook.h"
#include "rec_scan_live.h"
#include "rec_scan_w16.h"
#include "ls_floor.h"
#include "rec_scope.h"
#include "lr_wf_session.h"
#include "ls_haptic.h"
#include "settings.h"
#include "ls_sub_fsk.h"
#include "subghz_file.h"
#include "ls_det_signal.h"
#pragma weak ls_seen_signal
#include "rec_ism.h"
#include "fsk_packet.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "ls_decoded.h"
#include "ls_tmach_ring.h"
#include "ls_textpack.h"
#include "ls_nvs_safe.h"

/* The worker's stack is in PSRAM (s_worker_stack). Without a card, saved
   captures live on SPIFFS, on internal flash, and reading internal flash
   from a PSRAM stack asserts in IDF (cache_utils.c): 3.5.3 panicked that
   way opening SUB-GHZ. Card paths are read here; anything else goes
   through the DRAM-stack worker (ls_nvs_run). */
static bool rec_path_on_card(const char *path) { return path && !strncmp(path,"/sdcard/",8); }

typedef struct {
    rec_source_t source;
    uint32_t hz; int edges, peak, reason; uint64_t ms;
    /* Carried with the capture rather than read from global settings when it
       is filed: the settings can be changed between hearing something and
       writing it down, and a record that describes the wrong ones cannot be
       replayed and cannot be told apart from one that can. */
    rec_fsk_mod_t mod; bool has_mod;
    int32_t pulse[REC_WATCH_EDGES];
} capture_t;
static rec_watch_catalog_t *s_catalog, *s_checkpoint;
static SemaphoreHandle_t s_pulse_lock;
/* Given with every request and every capture: the worker answers at once.
   It used to look between 100 ms waits on the capture queue, so each wait
   the screen makes on it (WATCH, RECORD, a retune) began with up to 100 ms
   of nothing. A semaphore of its own, not a task notification: the radio
   drivers the worker calls wait on those. */
static SemaphoreHandle_t s_wake;
static StaticSemaphore_t s_wake_storage;
static void worker_wake(void){ if(s_wake)xSemaphoreGive(s_wake); }
static StaticSemaphore_t s_pulse_lock_storage;
static QueueHandle_t s_free, s_pending;
static char s_export_name[41];
static char s_export_dir[112];          /* empty: where REC keeps its files */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR rec_watch_status_t s_status;
static uint32_t s_pin_id;
static uint32_t s_export_id;
/* Queued the same way a pin or an export is: the catalog belongs to the
   storage worker, so the UI asks and the worker acts. */
static bool s_replay_busy;
static bool s_iq_busy,s_iq_pending;
static char s_replay_result[112];
static uint32_t s_replay_id; static int s_replay_dbm;
static void replay(uint32_t id,int dbm,char *result,size_t len);
/* A file to send instead of a catalog entry, for the FILES app. */
static char s_replay_path[REC_REPLAY_PATH];
static rec_expand_fn s_expand;
static void replay_file(const char *path,int dbm,char *result,size_t len);
static int clean_fsk_packets(fsk_pkt_t *pkt,int found);
static void send_fsk_packets(const char *what,uint32_t freq_hz,uint32_t deviation_hz,
                             const fsk_pkt_t *pkt,int n,int dbm,char *result,size_t len);
/* Since 11-24 SEND rebuilt a decoded 2-FSK packet and sent it once instead
   of the recording. Remotes send a frame several times and receivers wait
   for repeats, so recordings that replayed before stopped working (owner
   11-27). The recording as heard is the default again; the clean packet is
   a SETTINGS choice. */
static volatile bool s_replay_clean;
void rec_watch_set_replay_clean(bool clean){s_replay_clean=clean;}
bool rec_watch_replay_clean(void){return s_replay_clean;}
static uint32_t s_scan_min,s_scan_max,s_scan_secs;
static int s_scan_bins=REC_SCAN_BINS;
static TaskHandle_t s_worker_task;
static bool s_watch_pending, s_watch_waiting, s_watch_on, s_watch_result;
/* Set while the worker is acting on a request: it then finishes, and the
   caller waits for it rather than withdrawing a request already underway. */
static bool s_watch_taken;
/* An OFF the caller did not wait for: the worker ends the waiting itself. */
static bool s_watch_detached;
static uint32_t s_retune_hz; /* detached OFF followed by a restart */
/* Where a WATCH start or stop spent its time, for the worker's slow-request
   line: the screen waits on a start, and RECORD and SEND on a stop. */
static int64_t s_took_stream_us, s_took_lease_us;
static bool rec_watch_enable_owned(bool on);
static volatile bool s_scan_busy;
static rec_source_t s_scan_source;
static EXT_RAM_BSS_ATTR rec_scan_bin_t s_scan[REC_SCAN_BINS];
static int s_scan_n; static float s_scan_floor;
static volatile int s_scan_pct;
static EXT_RAM_BSS_ATTR rec_scan_bin_t s_scan_live[REC_SCAN_BINS];
static int s_scan_live_n; static float s_scan_live_floor=-120.0f, s_scan_live_spread;
static volatile bool s_scan_stop_req;
static int s_scan_hits;
/* Every time a bin rises through the threshold - a burst, not a frequency.
   A remote pressed five times on one frequency is five of these and one
   entry in s_scan. */
static volatile int s_scan_events;
static EXT_RAM_BSS_ATTR bool s_scan_above[REC_SCAN_BINS];
static int s_on_hit_loaded=-1;
static uint32_t s_last_hit;
static float s_gate_db=-1.0f;
float rec_watch_scan_threshold(void)
{
    /* Loaded on first use rather than at init: settings comes up after this
       translation unit's statics and a value read too early is the default
       forever. */
    if(s_gate_db<0)s_gate_db=(float)settings_get_subghz_gate_db();
    return s_gate_db;
}
void rec_watch_scan_preview_threshold(float db)
{
    if(db<REC_SCAN_DETECT_MIN)db=REC_SCAN_DETECT_MIN;
    if(db>REC_SCAN_DETECT_MAX)db=REC_SCAN_DETECT_MAX;
    s_gate_db=db;
}
void rec_watch_scan_set_threshold(float db)
{
    rec_watch_scan_preview_threshold(db);
    settings_set_subghz_gate_db((int)(s_gate_db+0.5f));
}
static volatile bool s_catch_armed;
void rec_watch_scan_on_hit(rec_scan_on_hit_t m)
{
    if(m>REC_SCAN_ON_HIT_CATCH)return;
    s_on_hit_loaded=(int)m;
    settings_set_subghz_on_hit((int)m);
}
rec_scan_on_hit_t rec_watch_scan_on_hit_get(void)
{
    if(s_on_hit_loaded<0)s_on_hit_loaded=settings_get_subghz_on_hit();
    return (rec_scan_on_hit_t)s_on_hit_loaded;
}
uint32_t rec_watch_scan_last_hit(void){ return s_last_hit; }
int rec_watch_scan_live(rec_scan_bin_t *out,int max)
{
    if(!out || max<=0)return s_scan_n;
    int n=s_scan_live_n<max?s_scan_live_n:max;
    for(int i=0;i<n;i++)out[i]=s_scan_live[i];
    return n;
}
float rec_watch_scan_live_floor(void){ return s_scan_live_floor; }
float rec_watch_scan_live_spread(void){ return s_scan_live_spread; }
int  rec_watch_scan_hits(void){ return s_scan_hits; }
int  rec_watch_scan_events(void){ return s_scan_events; }
bool rec_watch_scan_catch(uint32_t hz)
{
    if(!hz || !s_scan_busy)return false;
    if(!rec_set_freq(hz))return false;
    portENTER_CRITICAL(&s_lock);
    bool ok=s_scan_busy && !s_scan_stop_req;
    if(ok){s_last_hit=hz;s_catch_armed=true;s_scan_stop_req=true;}
    portEXIT_CRITICAL(&s_lock);
    return ok;
}
void rec_watch_scan_stop(void)
{
    portENTER_CRITICAL(&s_lock);
    s_scan_stop_req=true;s_catch_armed=false;
    portEXIT_CRITICAL(&s_lock);
}
static EXT_RAM_BSS_ATTR char s_scan_stage[40];
int rec_watch_scan_progress(void){ return s_scan_pct; }
const char *rec_watch_scan_stage(void){ return s_scan_stage; }
static void stage(const char *what,int pct)
{
    snprintf(s_scan_stage,sizeof(s_scan_stage),"%s",what?what:"");
    s_scan_pct=pct<0?0:pct>100?100:pct;
}
static void scan_band(uint32_t min_hz,uint32_t max_hz,uint32_t secs,int nb,char *result,size_t len);
static uint32_t s_learn_secs,s_learn_hz;
static volatile bool s_learn_busy;
static bool s_learn_rewatch;   /* WATCH back on when the running LEARN ends */
static EXT_RAM_BSS_ATTR rec_learn_t s_learn;
static void learn_run(uint32_t hz,uint32_t secs,char *result,size_t len);
static void learn_job(uint32_t hz,uint32_t secs);
static bool s_pin_value, s_starting;
static uint32_t s_boot;
static rec_source_t s_source;
/* One per source, sized off the enum. These were [2] and indexed by a
   source id, so a third receiver filing anything at all wrote past them. */
static uint32_t source_received[REC_SOURCE_COUNT],source_dropped[REC_SOURCE_COUNT];
static const char *DIR="/sdcard/subghz";
#define REC_WATCH_STACK_WORDS (6144 / sizeof(StackType_t))
#define WORKER_PRIORITY 1
#define ARCHIVE_IO_PRIORITY 3
static EXT_RAM_BSS_ATTR StackType_t s_worker_stack[REC_WATCH_STACK_WORDS];
static StaticTask_t s_worker_tcb;

/* The mesh owns the SX1262 between sessions, so a watch on it has to ask.

   Declared rather than included: ls_mesh.h belongs to the meshcore component,
   which depends on this one, and requiring it back is a dependency cycle.
   Weak, so a build without a mesh links and reports the radio as free - which
   on such a build it is. */
__attribute__((weak)) bool ls_mesh_radio_hold(bool hold){(void)hold;return true;}
__attribute__((weak)) bool ls_mesh_radio_held(void){return true;}
__attribute__((weak)) bool ls_mesh_radio_hold_bg(bool hold){(void)hold;return true;}
__attribute__((weak)) bool ls_mesh_radio_wanted(void){return false;}
__attribute__((weak)) bool ls_mesh_radio_blocked(void){return false;}
__attribute__((weak)) bool ls_mesh_running(void){return false;}

__attribute__((weak)) bool rec_watch_notify(const char *peer, const char *text)
{ (void)peer; (void)text; return false; }

/* rtl_433's decoders over every filed capture (rec_ism), whichever radio
   heard it. The label is kept per catalog slot by event id, so a slot reused
   for another pattern loses it. */
static EXT_RAM_BSS_ATTR rec_ism_work_t s_ism_work;
static EXT_RAM_BSS_ATTR lr433_msg_t s_ism_msgs[4];
static EXT_RAM_BSS_ATTR struct { uint32_t id; char text[40]; } s_ism_label[REC_WATCH_SLOTS];

static void ism_decode(const capture_t *cap, int slot)
{
    /* A demodulating source says how it heard the capture. One that times
       edges does not: REC's slicer may have been on the amplitude or the
       frequency, so both families get a look. */
    int k;
    if (cap->has_mod) {
        k = rec_ism_decode_edges(cap->pulse, cap->edges, cap->mod.deviation_hz != 0, &s_ism_work, s_ism_msgs, 4);
    } else {
        k = rec_ism_decode_edges(cap->pulse, cap->edges, false, &s_ism_work, s_ism_msgs, 4);
        k += rec_ism_decode_edges(cap->pulse, cap->edges, true, &s_ism_work, s_ism_msgs + k, 4 - k);
    }
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < k; i++) {
        const rec_ism_msg_t m = { .m = s_ism_msgs[i], .hz = cap->hz, .rssi = NAN, .source = (uint8_t)cap->source };
        rec_ism_publish(&m, now);
    }
    if (k > 0 && slot >= 0 && slot < REC_WATCH_SLOTS) {
        s_ism_label[slot].id = s_catalog->record[slot].event.id;
        rec_ism_describe(&s_ism_msgs[0], s_ism_label[slot].text, sizeof(s_ism_label[slot].text));
    }
}

static void publish(void)
{
    rec_ook24_t decoded[REC_WATCH_SLOTS] = {0};
    static EXT_RAM_BSS_ATTR subghz_pwm_t pwm[REC_WATCH_SLOTS];
    static EXT_RAM_BSS_ATTR subghz_nrz_t nrz[REC_WATCH_SLOTS];
    memset(pwm, 0, sizeof(pwm));
    memset(nrz, 0, sizeof(nrz));
    for(int i=0;i<REC_WATCH_SLOTS;i++) if(s_catalog->record[i].event.id) {
        rec_decode_ook24(s_catalog->record[i].pulse, s_catalog->record[i].event.edges, &decoded[i]);
        subghz_pwm_decode(s_catalog->record[i].pulse, s_catalog->record[i].event.edges, &pwm[i]);
        if (!pwm[i].repeats)
            subghz_nrz_decode(s_catalog->record[i].pulse, s_catalog->record[i].event.edges, &nrz[i]);
    }
    portENTER_CRITICAL(&s_lock);
    s_status.count=0;
    s_status.boot_id=s_boot;
    for(int i=0;i<REC_WATCH_SLOTS;i++) if(s_catalog->record[i].event.id) {
        int n=s_status.count++;
        s_status.event[n]=s_catalog->record[i].event;
        memcpy(s_status.preview[n],s_catalog->record[i].pulse,sizeof(s_status.preview[n]));
        s_status.decoded[n] = decoded[i];
        s_status.pwm[n] = pwm[i];
        s_status.nrz[n] = nrz[i];
        if (s_ism_label[i].id && s_ism_label[i].id == s_catalog->record[i].event.id)
            memcpy(s_status.ism[n], s_ism_label[i].text, sizeof(s_status.ism[n]));
        else s_status.ism[n][0] = 0;
    }
    s_status.ready=true;
    portEXIT_CRITICAL(&s_lock);
}
typedef struct { uint64_t last_alert; bool attempted_alert; } capture_flow_t;
static void air_heard(const capture_t *cap);
static void consume_capture(capture_t *cap, capture_flow_t *flow)
{
    air_heard(cap);
    bool novel=false;
    xSemaphoreTake(s_pulse_lock,portMAX_DELAY);
    int slot=rec_watch_observe_mod(s_catalog,cap->source,cap->hz,cap->pulse,cap->edges,
        s_boot,cap->ms,cap->peak,cap->reason,cap->has_mod?&cap->mod:NULL,&novel);
    xSemaphoreGive(s_pulse_lock);
    uint64_t now=(uint64_t)esp_timer_get_time()/1000;
    char peer[17];
    portENTER_CRITICAL(&s_lock);
    bool enabled=s_status.enabled;
    memcpy(peer,s_status.peer,sizeof(peer));
    if(slot<0){s_status.dropped++;source_dropped[cap->source]++;} else {s_status.received++;source_received[cap->source]++;s_status.pending_save=true;}
    portEXIT_CRITICAL(&s_lock);
    if(slot>=0 && novel) {
        /* Something new on the air: onto the decoded timeline. The
           capture's own clock (ms) is when it was heard. */
        ls_decoded_t ev={.kind=LS_DECODED_REC,.at_us=(int64_t)cap->ms*1000,.freq_hz=cap->hz,
            .radio=cap->source==REC_SOURCE_SX1262 && ls_lora_chip()==LS_LORA_CHIP_LR20XX?LS_TM_RADIO_LR2021:
                   cap->source==REC_SOURCE_RTL?LS_TM_RADIO_RTL:LS_TM_RADIO_NONE};
        snprintf(ev.from,sizeof(ev.from),"%s",rec_source_name(cap->source));
        rec_ook24_t code;
        if(rec_decode_ook24(cap->pulse,cap->edges,&code))
            LS_SNPRINTF(t_rec_watch_runtime_ook24_06lx_u_frames, ev.text,sizeof(ev.text),"OOK24 %06lX, %u frames",(unsigned long)code.value,code.repeats);
        else snprintf(ev.text,sizeof(ev.text),"%s, %d edges",cap->has_mod?"FSK burst":"burst",cap->edges);
        ls_decoded_publish(&ev);
    }
    if(slot>=0 && ls_seen_signal) {  /* a detector app: frequency, pattern, new or repeat */
        rec_ook24_t ook;
        ls_det_signal_t sig={.source=DET_REC,.a=cap->hz,.b=s_catalog->record[slot].event.id,.flag=novel};
        if(rec_decode_ook24(cap->pulse,cap->edges,&ook))snprintf(sig.text,sizeof(sig.text),"OOK24");
        else snprintf(sig.text,sizeof(sig.text),"%s",rec_source_name(cap->source));
        ls_seen_signal(&sig);
    }
    ism_decode(cap,slot);
    rec_ook24_t qualified;
    bool confirmed=slot>=0 && ((novel && rec_decode_ook24(cap->pulse,cap->edges,&qualified)) || s_catalog->record[slot].event.count==2);
    if(confirmed && enabled && peer[0]) {
        if((!flow->attempted_alert || now-flow->last_alert>=60000) && now-cap->ms<5000) {
            char text[80];
            rec_ook24_t decoded;
            const char *source=rec_source_name(cap->source);
            if(rec_decode_ook24(cap->pulse,cap->edges,&decoded))
                LS_SNPRINTF(t_rec_watch_runtime_s_ook24_06lx_4fmhz, text,sizeof(text),"%s OOK24 %06lX %.4fMHz (%u matching frames)",
                    source,(unsigned long)decoded.value,cap->hz/1e6,decoded.repeats);
            else LS_SNPRINTF(t_rec_watch_runtime_s_raw_lu_4fmhz, text,sizeof(text),"%s RAW #%lu %.4fMHz %d edges",source,
                (unsigned long)s_catalog->record[slot].event.id,cap->hz/1e6,cap->edges);
            flow->last_alert=now;flow->attempted_alert=true;
            bool ok=rec_watch_notify(peer,text);
            portENTER_CRITICAL(&s_lock);
            if(ok)s_status.alert_sent++;else s_status.alert_failed++;
            portEXIT_CRITICAL(&s_lock);
        } else {
            portENTER_CRITICAL(&s_lock);s_status.alert_suppressed++;portEXIT_CRITICAL(&s_lock);
        }
    }
    xQueueSend(s_free,&cap,0);
    publish();
}
/* Called between sector operations; bounded by the existing two-buffer pool.
   The checkpoint image is frozen in PSRAM, so live observations stay writable. */
static void serve_watch_request(void);
static const char *volatile s_worker_doing = "starting";   /* for the busy log */
static void pump_capture(void *context)
{
    if(s_worker_doing && !strcmp(s_worker_doing,"checkpoint"))serve_watch_request();
    capture_t *cap=NULL;
    if(xQueueReceive(s_pending,&cap,0)==pdTRUE)
        consume_capture(cap,(capture_flow_t *)context);
}
static void sync_cc_watch(void);
static void watch_lend(void);
/* ---------------------------------------------------- what is on the air */
static EXT_RAM_BSS_ATTR rec_air_t s_air[2];        /* [0] rx, [1] tx          */
static EXT_RAM_BSS_ATTR rec_air_t s_air_build;     /* the worker's scratch    */
static uint32_t s_air_seq;
bool rec_watch_air(bool tx, rec_air_t *out)
{
    portENTER_CRITICAL(&s_lock);
    const bool have=s_air[tx?1:0].kind!=REC_AIR_NONE;
    if(have && out)memcpy(out,&s_air[tx?1:0],sizeof(*out));
    portEXIT_CRITICAL(&s_lock);
    return have;
}
static void air_publish(const rec_air_t *v)
{
    portENTER_CRITICAL(&s_lock);
    memcpy(&s_air[v->tx?1:0],v,sizeof(*v));
    s_air[v->tx?1:0].seq=++s_air_seq;
    portEXIT_CRITICAL(&s_lock);
}
static uint32_t air_width(int32_t edge)
{
    return (uint32_t)(edge < 0 ? -(int64_t)edge : edge);
}

/* Long bursts keep evenly spaced samples of the whole recording. The pulse
   count and extrema still use every edge, including those between samples. */
static void air_edges(bool tx,uint8_t kind,uint32_t hz,int dbm,uint32_t dev_hz,
                      const int32_t *edge,int n,int64_t start)
{
    if(n<=0)return;
    rec_air_t *v=&s_air_build;
    memset(v,0,offsetof(rec_air_t,edge));
    v->kind=kind;v->tx=tx;v->dbm=(int8_t)dbm;v->freq_hz=hz;v->dev_hz=dev_hz;
    v->repeat=v->repeats=1;
    v->pulses=(uint32_t)n;
    v->shortest_us=UINT32_MAX;
    uint64_t span=0;
    for(int i=0;i<n;i++) {
        const uint32_t width=air_width(edge[i]);
        span+=width;
        if(width<v->shortest_us)v->shortest_us=width;
        if(width>v->longest_us)v->longest_us=width;
    }
    v->dur_us=span>UINT32_MAX?UINT32_MAX:(uint32_t)span;
    v->sampled=n>REC_AIR_EDGES;
    v->nedges=v->sampled?REC_AIR_EDGES:(uint16_t)n;
    if(!v->sampled)memcpy(v->edge,edge,(size_t)n*sizeof(*edge));
    else {
        int i=0;
        uint64_t end=air_width(edge[0]);
        for(unsigned k=0;k<REC_AIR_EDGES;k++) {
            const uint64_t t=(uint64_t)k*v->dur_us/REC_AIR_EDGES;
            while(t>=end && i+1<n)end+=air_width(edge[++i]);
            v->edge[k]=edge[i]>0?1:-1;
        }
    }
    v->start_us=start;
    v->active_us=start>0?v->dur_us:0;
    if(start<0){v->start_us=0;v->played_us=v->dur_us;}
    if(tx && kind==REC_AIR_OOK)rec_air_ook24_repeats(v,edge,n);
    air_publish(v);
}
/* Packetized RAW only advances during a chunk accepted by the radio. */
static void air_segment(uint32_t played,uint32_t active)
{
    const int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_air[1].played_us=played;
    s_air[1].active_us=active;
    s_air[1].start_us=now;
    portEXIT_CRITICAL(&s_lock);
}
/* A proven packet, as its bytes go on the air. `body` is what is sent after
   the sync word. */
static void air_packet(bool tx,uint32_t hz,int dbm,uint32_t baud,uint32_t dev_hz,
                       unsigned pre_bits,uint32_t sync,uint8_t sync_bits,
                       const uint8_t *body,size_t nb,bool crc,bool length_byte,unsigned repeat,unsigned repeats)
{
    rec_air_t *v=&s_air_build;
    memset(v,0,offsetof(rec_air_t,edge));
    v->kind=REC_AIR_PACKET;v->tx=tx;v->dbm=(int8_t)dbm;v->freq_hz=hz;v->baud=baud;v->dev_hz=dev_hz;
    v->pre_bits=(uint16_t)pre_bits;v->sync=sync;v->sync_bits=sync_bits;
    v->nbytes=(uint8_t)(nb>REC_AIR_BYTES?REC_AIR_BYTES:nb);
    memcpy(v->bytes,body,v->nbytes);
    v->crc=crc;v->length_byte=length_byte;
    v->repeat=(uint16_t)repeat;v->repeats=(uint16_t)repeats;
    v->dur_us=baud?(uint32_t)(((uint64_t)pre_bits+sync_bits+8u*v->nbytes)*1000000u/baud):0;
    v->active_us=v->dur_us;
    v->start_us=esp_timer_get_time();
    air_publish(v);
}
/* The on-air bytes and sync of a decoded packet: payload, CRC as sent,
   PN9 and inversion put back. Returns the body length. */
static size_t air_pkt_body(const fsk_pkt_t *p,uint8_t *body,uint32_t *sync,uint8_t *sync_bits)
{
    size_t nb=p->len>FSK_PKT_MAX_BYTES?FSK_PKT_MAX_BYTES:p->len;
    memcpy(body,p->data,nb);
    if(p->crc_kind!=FSK_CRC_NONE){body[nb++]=(uint8_t)(p->crc>>8);body[nb++]=(uint8_t)p->crc;}
    if(p->whitened)fsk_pkt_pn9(body,nb);
    uint32_t w=p->sync&0xFFFFu;
    uint8_t bits=16;
    if(p->sync_repeats>=2){w=(w<<16)|w;bits=32;}
    else w<<=16;
    if(p->inverted) {
        for(size_t k=0;k<nb;k++)body[k]^=0xFF;
        w^=bits==32?0xFFFFFFFFu:0xFFFF0000u;
    }
    *sync=w;*sync_bits=bits;
    return nb;
}
/* Progress of a replay, in the words the screen shows while it waits. */
static void replay_stage(const char *text)
{
    portENTER_CRITICAL(&s_lock);
    snprintf(s_replay_result,sizeof(s_replay_result),"%s",text);
    portEXIT_CRITICAL(&s_lock);
}
/* READ heard a burst: a packet if the decoder proves one, else its edges. */
static void air_heard(const capture_t *cap)
{
    if(!cap || cap->edges<6)return;
    if(cap->has_mod) {
        static EXT_RAM_BSS_ATTR fsk_pkt_t pk[2];
        const int found=fsk_pkt_from_edges(cap->pulse,(size_t)cap->edges,pk,2);
        for(int i=0;i<found;i++) {
            if(pk[i].crc_kind==FSK_CRC_NONE || !pk[i].len)continue;
            uint8_t body[FSK_PKT_MAX_BYTES+2];uint32_t sync;uint8_t sb;
            const size_t nb=air_pkt_body(&pk[i],body,&sync,&sb);
            const uint32_t baud=pk[i].baud_std?pk[i].baud_std:pk[i].baud;
            unsigned pre=pk[i].preamble_bits>0?(unsigned)pk[i].preamble_bits:32u;
            air_packet(false,cap->hz,0,baud,cap->mod.deviation_hz,pre,sync,sb,body,nb,true,
                       pk[i].length_byte,1,1);
            return;
        }
        air_edges(false,REC_AIR_FSK,cap->hz,0,cap->mod.deviation_hz,cap->pulse,cap->edges,esp_timer_get_time());
        return;
    }
    air_edges(false,REC_AIR_OOK,cap->hz,0,0,cap->pulse,cap->edges,esp_timer_get_time());
}

#include "rec_lr_iq_runtime.inc"

/* Keep the preview, its callback and both ends of its foreground lease
   here. The screen can be unloaded while the LR2021 is still restoring
   the radio (about 107 ms). Only the worker touches the session. */
static uint32_t s_raw_want, s_raw_live;
static bool s_raw_lease;
static int64_t s_raw_retry;

bool rec_watch_raw_monitor(uint32_t hz)
{
    portENTER_CRITICAL(&s_lock);
    const bool changed=s_raw_want!=hz;
    s_raw_want=hz;
    const bool live=hz && s_raw_live==hz;
    portEXIT_CRITICAL(&s_lock);
    if(changed)worker_wake();
    return live;
}
static void raw_level(void *ctx,const uint8_t *data,size_t bytes,bool spare)
{
    (void)ctx;(void)spare;
    if(!data){rec_scope_reset();return;}
    rec_scope_set_dbm(false);
    rec_scope_iq16(data,bytes,8);
}
static void raw_drop(void)
{
    if(!s_raw_lease)return;
    portENTER_CRITICAL(&s_lock);
    const bool live=s_raw_live!=0;
    s_raw_live=0;
    portEXIT_CRITICAL(&s_lock);
    if(live)lr_wf_stop_if(raw_level,NULL);
    ls_mesh_radio_hold(false);
    s_raw_lease=false;
}
static void raw_service(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool busy=s_status.enabled || s_watch_waiting || s_iq_busy || s_scan_busy ||
        s_learn_busy || s_replay_busy || s_replay_id || s_replay_path[0];
    const uint32_t hz=busy?0:s_raw_want;
    portEXIT_CRITICAL(&s_lock);
    if(!hz){raw_drop();s_raw_retry=0;return;}
    if(s_raw_live && s_raw_live!=hz)raw_drop();
    if(s_raw_live) {
        lr_wf_stats status;
        lr_wf_get_stats(&status);
        if(!status.done)return;
        raw_drop();
        s_raw_retry=esp_timer_get_time()+1000000;
        return;
    }
    if(esp_timer_get_time()<s_raw_retry || !ls_lora_rx_range_ok(ls_lora_caps(),hz,hz))return;
    s_raw_lease=true;
    if(!ls_mesh_radio_hold(true))return;
    rec_scope_reset();
    if(lr_wf_start_consumer(hz,raw_level,NULL)==ESP_OK) {
        portENTER_CRITICAL(&s_lock);s_raw_live=hz;portEXIT_CRITICAL(&s_lock);
    } else {
        raw_drop();
        s_raw_retry=esp_timer_get_time()+1000000;
    }
}

/* A WATCH start or stop the screen is waiting on. Answered from the loop and
   from inside an archive checkpoint (pump_capture): a checkpoint on a busy
   card outlasted the screen's 1.5 s wait, which froze READ for the whole
   wait and then said "Radio busy". Starting or stopping a receive session
   touches no file, so it can run between the checkpoint's writes. */
static void serve_watch_request(void)
{
    portENTER_CRITICAL(&s_lock);
    bool watch_pending=s_watch_pending,watch_on=s_watch_on;
    if(watch_pending)s_watch_taken=true;
    portEXIT_CRITICAL(&s_lock);
    if(watch_pending) {
        raw_drop();
        s_took_stream_us=s_took_lease_us=0;
        const int64_t w0=esp_timer_get_time();
        bool ok=rec_watch_enable_owned(watch_on);
        const int64_t w_ms=(esp_timer_get_time()-w0)/1000;
        if(w_ms>=100)
            ESP_LOGW("subghz_io","WATCH %s took %lld ms (stream %lld, lease %lld)",watch_on?"start":"stop",
                     (long long)w_ms,(long long)(s_took_stream_us/1000),(long long)(s_took_lease_us/1000));
        /* No checkpoint between the OFF and ON. On a busy card that
           gap was longer than the caller's entire 1.5 s deadline. */
        portENTER_CRITICAL(&s_lock);
        const uint32_t tune=s_retune_hz;
        if(tune && ok) {
            portEXIT_CRITICAL(&s_lock);
            ok=rec_set_freq(tune) && rec_watch_enable_owned(true);
            portENTER_CRITICAL(&s_lock);
            if(!s_retune_hz && ok) {
                /* STOP or a page exit raced the restart. Keep admission
                   closed until this worker has released the lease. */
                portEXIT_CRITICAL(&s_lock);
                ok=rec_watch_enable_owned(false);
                portENTER_CRITICAL(&s_lock);
            }
        }
        s_retune_hz=0;
        s_watch_result=ok;s_watch_pending=false;s_watch_taken=false;
        if(s_watch_detached){s_watch_detached=false;s_watch_waiting=false;}
        portEXIT_CRITICAL(&s_lock);
    }
}
static void worker(void *arg)
{
    (void)arg;
    s_worker_task=xTaskGetCurrentTaskHandle();
    /* The archive is read at ARCHIVE_IO_PRIORITY, not the worker's 1. Just
       after boot other tasks are reading the card, and FAT hands its lock
       to the highest waiter: at priority 1 the restore took 64-72 s on the
       T-Display-P4, a second a read, and WATCH could not start until it
       was done. Stay above carto-idle (1) but below ls_tui (4). At 5 a
       card read bypassed sd_txn, inherited 23 from SDIO and passed it
       to carto-idle through FAT, preempting a whole screen paint.
       It blocks on the card nearly all
       of that time; its own work (copy and CRC) is about 60 ms, and it
       gives the core up for a tick between reads (rec_watch_store.c). Only
       the restore: checkpoints stay at the worker's priority. */
    const int64_t t0=esp_timer_get_time();
    vTaskPrioritySet(NULL,ARCHIVE_IO_PRIORITY);
    bool restored=rec_watch_restore(DIR,s_catalog);
    vTaskPrioritySet(NULL,WORKER_PRIORITY);
    const int64_t t1=esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    snprintf(s_status.storage,sizeof(s_status.storage),"%s",restored?"SD archive restored":"RAM; awaiting SD checkpoint");
    portEXIT_CRITICAL(&s_lock);
    s_status.saved=restored;
    publish();
    ESP_LOGI("subghz_io","archive %s in %lld ms",restored?"restored":"not restored",(long long)(t1-t0)/1000);
    uint64_t saved=s_catalog->sequence, checkpoint=0;
    capture_flow_t flow={0};
    bool was_enabled=false;
    for(;;) {
        serve_watch_request();
        sync_cc_watch();
        watch_lend();
        raw_service();
        capture_t *cap=NULL;
        bool got;
        if(s_wake) {
            got=xQueueReceive(s_pending,&cap,0)==pdTRUE;
            if(!got) {
                (void)xSemaphoreTake(s_wake,pdMS_TO_TICKS(100));
                got=xQueueReceive(s_pending,&cap,0)==pdTRUE;
            }
        } else {
            /* Not started (the host tests drive the worker by hand): the
               capture queue's own wait, which is where they take turns. */
            got=xQueueReceive(s_pending,&cap,pdMS_TO_TICKS(100))==pdTRUE;
        }
        if(got)consume_capture(cap,&flow);
        portENTER_CRITICAL(&s_lock);
        bool iq_pending=s_iq_pending && !s_watch_pending;
        if(iq_pending)s_iq_pending=false;
        uint32_t iq_hz=s_iq_hz;
        uint32_t pin=s_pin_id;bool value=s_pin_value;s_pin_id=0;
        uint32_t export_id=s_export_id;s_export_id=0;
        char export_name[sizeof(s_export_name)];
        char export_dir[sizeof(s_export_dir)];
        if (export_id) {memcpy(export_name,s_export_name,sizeof(export_name));memcpy(export_dir,s_export_dir,sizeof(export_dir));}
        uint32_t replay_id=s_replay_id;int replay_dbm=s_replay_dbm;s_replay_id=0;
        char replay_path[sizeof(s_replay_path)];
        memcpy(replay_path,s_replay_path,sizeof(replay_path));s_replay_path[0]=0;
        s_replay_busy=replay_id || replay_path[0];
        uint32_t scan_min=s_scan_min,scan_max=s_scan_max,scan_secs=s_scan_secs;s_scan_min=0;
        int scan_bins=s_scan_bins;
        uint32_t learn_secs=s_learn_secs,learn_hz=s_learn_hz;s_learn_secs=0;
        bool enabled=s_status.enabled;
        portEXIT_CRITICAL(&s_lock);
        if(iq_pending || learn_secs || scan_min || replay_id || replay_path[0])raw_drop();
        if(iq_pending) {
            char result[sizeof(s_iq_result)];
            if(s_iq_mode)iq_diagnostic(result,sizeof(result));
            else iq_record(iq_hz,result,sizeof(result));
            portENTER_CRITICAL(&s_lock);
            snprintf(s_iq_result,sizeof(s_iq_result),"%s",result);s_iq_busy=false;
            portEXIT_CRITICAL(&s_lock);
        }
        if(pin) { rec_watch_pin(s_catalog,pin,value);portENTER_CRITICAL(&s_lock);s_status.pending_save=true;portEXIT_CRITICAL(&s_lock);publish(); }
        if(learn_secs){learn_job(learn_hz,learn_secs);publish();}
        if(scan_min) {
            char result[112];
            scan_band(scan_min,scan_max,scan_secs,scan_bins,result,sizeof(result));
            /* The sweep has released its lease before WATCH takes it. Keep
               admission closed until the handoff and its cancellation finish. */
            bool caught=false;
            if(s_catch_armed && rec_watch_source()==s_scan_source) {
                caught=rec_watch_enable_owned(true);
                snprintf(result,sizeof(result),caught?
                    "Caught %.4f MHz - receiver started":
                    "Found %.4f MHz - receiver would not start",s_last_hit/1e6);
            }
            portENTER_CRITICAL(&s_lock);
            bool cancelled=s_scan_stop_req && !s_catch_armed;
            if(caught && cancelled) {
                portEXIT_CRITICAL(&s_lock);
                rec_watch_enable_owned(false);
                portENTER_CRITICAL(&s_lock);
            }
            if(cancelled)LS_SNPRINTF(t_rec_watch_runtime_scan_stopped_d_found, result,sizeof(result),"Scan stopped: %d found",s_scan_n);
            snprintf(s_status.export_status,sizeof(s_status.export_status),"%s",result);
            snprintf(s_status.scan_result,sizeof(s_status.scan_result),"%s",result);
            s_catch_armed=false;s_scan_busy=false;s_status.scan_generation++;
            portEXIT_CRITICAL(&s_lock);
            publish();
        }
        if(replay_path[0]) {
            char result[112];
            replay_file(replay_path,replay_dbm,result,sizeof(result));
            portENTER_CRITICAL(&s_lock);
            snprintf(s_status.export_status,sizeof(s_status.export_status),"%s",result);
            snprintf(s_replay_result,sizeof(s_replay_result),"%s",result);
            portEXIT_CRITICAL(&s_lock);
        }
        if(replay_id) {
            char result[112];
            replay(replay_id,replay_dbm,result,sizeof(result));
            portENTER_CRITICAL(&s_lock);
            snprintf(s_status.export_status,sizeof(s_status.export_status),"%s",result);
            snprintf(s_replay_result,sizeof(s_replay_result),"%s",result);
            portEXIT_CRITICAL(&s_lock);
            publish();
        }
        portENTER_CRITICAL(&s_lock);s_replay_busy=false;portEXIT_CRITICAL(&s_lock);
        if(export_id) {
            uint64_t total=0,free_bytes=UINT64_MAX;
            char result[112];
            if(esp_vfs_fat_info("/sdcard",&total,&free_bytes)==ESP_OK) mkdir(DIR,0775);
            rec_watch_export_named(export_dir[0]?export_dir:DIR,s_catalog,export_id,export_name,free_bytes,result,sizeof(result));
            portENTER_CRITICAL(&s_lock);
            snprintf(s_status.export_status,sizeof(s_status.export_status),"%s",result);
            s_status.exporting=false;
            portEXIT_CRITICAL(&s_lock);
        }
        uint64_t now=(uint64_t)esp_timer_get_time()/1000;
        /* Starting after a long idle must not spend the first received burst
           writing the previous archive while the two capture buffers fill. */
        if(enabled!=was_enabled)checkpoint=now;
        was_enabled=enabled;
        if(s_catalog->sequence!=saved && now-checkpoint >= (enabled?30000:3000)) {
            checkpoint=now;
            uint64_t total=0,free_bytes=UINT64_MAX;
            bool ok=esp_vfs_fat_info("/sdcard",&total,&free_bytes)==ESP_OK;
            if(ok) {
                memcpy(s_checkpoint,s_catalog,sizeof(*s_checkpoint));
                mkdir(DIR,0775);
                /* At the worker's own priority: a checkpoint is background
                   work every 30 s, and at ARCHIVE_IO_PRIORITY it kept core 0
                   busy enough that its idle task missed the 5 s watchdog
                   (68 times in an hour of WATCH on the LR2021). */
                s_worker_doing="checkpoint";
                ok=rec_watch_store_pumped(DIR,s_checkpoint,free_bytes,pump_capture,&flow);
                s_worker_doing="jobs";
            }
            if(ok)saved=s_checkpoint->sequence;
            portENTER_CRITICAL(&s_lock);
            s_status.saved=ok;s_status.pending_save=!ok || saved!=s_catalog->sequence;s_status.save_failed=!ok;
            snprintf(s_status.storage,sizeof(s_status.storage),"%s",ok?"SD saved; 2 files, < 520 KiB total":"RAM ONLY: SD missing/full/write failed");
            portEXIT_CRITICAL(&s_lock);
        }
    }
}
bool rec_watch_start(void)
{
    portENTER_CRITICAL(&s_lock);
    bool ready=s_status.ready;
    if(s_starting || ready) { portEXIT_CRITICAL(&s_lock);return ready; }
    s_starting=true;
    portEXIT_CRITICAL(&s_lock);
    /* Read every setting the worker uses here, on the caller's stack. The
       worker's stack is in PSRAM, and an NVS read is a flash read, which
       disables the cache - a task whose stack lives behind that cache
       asserts in spi_flash_disable_interrupts_caches_and_other_cpu. */
    (void)rec_watch_scan_threshold();
    (void)rec_watch_scan_on_hit_get();
    rec_watch_fsk_get(NULL);
    /* The receiver chosen last, kept across a reboot (radio_choice.h). */
    const rec_source_t saved=rec_source_of_radio(ls_rsel_saved(LS_RSEL_SUBGHZ_READ));
    if(saved<REC_SOURCE_COUNT) {
        portENTER_CRITICAL(&s_lock);
        if(!s_status.enabled) s_source=saved;
        portEXIT_CRITICAL(&s_lock);
        if(saved==REC_SOURCE_CC1101) ls_mixrf_start();
    }
    s_catalog=ls_mem_plain(heap_caps_calloc(1,sizeof(*s_catalog),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    s_pulse_lock=xSemaphoreCreateMutexStatic(&s_pulse_lock_storage);
    if(!s_wake)s_wake=xSemaphoreCreateBinaryStatic(&s_wake_storage);
    s_checkpoint=ls_mem_plain(heap_caps_malloc(sizeof(*s_checkpoint),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    capture_t *pool=ls_mem_plain(heap_caps_calloc(2,sizeof(*pool),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    s_free=xQueueCreate(2,sizeof(capture_t*));s_pending=xQueueCreate(2,sizeof(capture_t*));
    bool ok=s_catalog && s_checkpoint && pool && s_free && s_pending;
    if(ok) {
        for(int i=0;i<2;i++) {capture_t *p=&pool[i];xQueueSend(s_free,&p,0);}
        s_boot=esp_random();
        ok=xTaskCreateStaticPinnedToCore(worker,"subghz_io",
            REC_WATCH_STACK_WORDS,NULL,WORKER_PRIORITY,s_worker_stack,&s_worker_tcb,0)!=NULL;
    }
    if(!ok) {
        if(s_free)vQueueDelete(s_free);
        if(s_pending)vQueueDelete(s_pending);
        s_free=s_pending=NULL;heap_caps_free(pool);heap_caps_free(s_catalog);s_catalog=NULL;
        heap_caps_free(s_checkpoint);s_checkpoint=NULL;
        portENTER_CRITICAL(&s_lock);
        s_starting=false;
        LS_SNPUTS(t_rec_watch_runtime_monitor_allocation_failed, s_status.storage, sizeof(s_status.storage), "Monitor allocation failed");
        portEXIT_CRITICAL(&s_lock);
    }
    return ok;
}
/* What the SX1262 listens with. Deliberately generic - this is a receiver
   for whatever the operator points it at, and a default that matched one
   particular product would be a guess dressed as a setting. Changed through
   rec_watch_fsk_set. */
static rec_fsk_mod_t s_fsk;
static bool s_fsk_loaded;

void rec_watch_fsk_get(rec_fsk_mod_t *out)
{
    if(!s_fsk_loaded) {
        int pre=32,bw=59;
        settings_get_subghz_fsk(&s_fsk.bitrate,&s_fsk.deviation_hz,
                                &s_fsk.sync_word,&pre,&bw);
        s_fsk.preamble_bits=(uint16_t)pre;
        s_fsk.bandwidth_khz=(uint16_t)bw;
        s_fsk_loaded=true;
    }
    if(out)*out=s_fsk;
}

/* Why the last attempt to start did not. The screen used to print one
   sentence about the RTL and the CC1101 whatever had actually gone wrong,
   which on a third receiver was both untrue and too long for the line. */
static char s_fsk_error[72];
const char *rec_watch_error(void){ return s_fsk_error; }

bool rec_watch_fsk_set(const rec_fsk_mod_t *in)
{
    if(!in || rec_watch_enabled() || s_watch_waiting || s_scan_busy || s_learn_busy)return false;
    if(in->bitrate<600 || in->bitrate>300000)return false;
    if(in->deviation_hz<600 || in->deviation_hz>200000)return false;
    if(in->preamble_bits<8 || in->preamble_bits>1024)return false;
    s_fsk=*in;
    /* The modem cannot hear what will not fit its filter. Rather than refuse
       - which strands whoever is halfway through typing a rate and a
       deviation - widen to the narrowest rung that holds the signal, and let
       the screen show what it settled on. */
    const uint32_t need=(uint32_t)in->bitrate+2u*in->deviation_hz;
    uint32_t bw=ls_lora_fsk_bw_snap((uint32_t)in->bandwidth_khz*1000u);
    if(bw<need) bw=ls_lora_fsk_bw_snap(need);
    s_fsk.bandwidth_khz=(uint16_t)((bw+500u)/1000u);
    s_fsk_loaded=true;
    /* Worked out with a LEARN run or typed in by hand; either way it is the
       last thing anybody wants to do twice. */
    settings_set_subghz_fsk(s_fsk.bitrate,s_fsk.deviation_hz,s_fsk.sync_word,
                            s_fsk.preamble_bits,s_fsk.bandwidth_khz);
    return true;
}

#define REC_FSK_STACK_WORDS (4096 / sizeof(StackType_t))
static EXT_RAM_BSS_ATTR StackType_t s_fsk_stack[REC_FSK_STACK_WORDS];
static StaticTask_t s_fsk_tcb;
static volatile bool s_fsk_run,s_fsk_exited;
static TaskHandle_t s_fsk_task;

/* The SX1262's packet engine always takes in LS_FSK_CAPTURE_BYTES, so a short
   packet comes with the noise after it: no two copies were alike, a remote
   pressed twenty times was twenty captures, and SEND sent the noise as well.
   LEARN measures where the packet ends; a capture under the setup it learned
   ends there too. Not kept across a restart. */
static uint8_t s_fsk_bytes;
static uint32_t s_fsk_bytes_sync, s_fsk_bytes_rate;
static void fsk_length_learned(const rec_learn_t *l)
{
    s_fsk_bytes=l->packet_bytes;s_fsk_bytes_sync=l->sync_word;s_fsk_bytes_rate=l->bitrate;
}
/* The owner of the FSK session consumes these edges before its next poll. */
int rec_watch_fsk_edges(const rec_fsk_mod_t *mod,const int32_t **edges,float *rssi)
{
    static EXT_RAM_BSS_ATTR uint8_t bits[LS_FSK_CAPTURE_BYTES*8+1024+32];
    static EXT_RAM_BSS_ATTR int32_t raw[LS_FSK_CAPTURE_BYTES*8+1024+32];
    ls_fsk_capture_t c={.bitrate=mod->bitrate,.sync_word=mod->sync_word,
                        .preamble_bits=mod->preamble_bits};
    int n=ls_lora_fsk_poll(c.data,sizeof(c.data),rssi);
    if(n<=0)return n;
    if(s_fsk_bytes && n>s_fsk_bytes && mod->sync_word==s_fsk_bytes_sync && mod->bitrate==s_fsk_bytes_rate)
        n=s_fsk_bytes;
    c.len=(uint8_t)n;
    size_t nb=ls_fsk_bitstream(&c,bits,sizeof(bits));
    *edges=raw;
    return (int)ls_fsk_raw_data(bits,nb,c.bitrate,raw,sizeof(raw)/sizeof(raw[0]));
}

/* Its own task, and not a turn in the storage worker's loop.

   The worker writes the archive to the card inline, which takes far longer
   than the 60 ms a frame spends on air, so polling the radio from there
   drops exactly the frames somebody is standing at the bench pressing a
   button to produce. This does nothing but read the receiver. */
static void fsk_poller(void *arg)
{
    (void)arg;
    int64_t scope_at=esp_timer_get_time();
    rec_scope_reset();rec_scope_set_dbm(true);
    while(s_fsk_run) {
        const int32_t *raw;
        float rssi=-200.0f;
        const int n=rec_watch_fsk_edges(&s_fsk,&raw,&rssi);
        /* The chip's RSSI between polls is READ's live trace: a packet
           receiver has no samples of its own to draw. */
        float level;
        const int64_t now=esp_timer_get_time();
        if(ls_lora_rssi_inst(&level)==ESP_OK)rec_scope_level(level,(uint32_t)(now-scope_at));
        scope_at=now;
        if(n>=6)
            rec_watch_submit_mod(REC_SOURCE_SX1262,rec_get_freq(),raw,n,
                                 (int)rssi,REC_END_GAP,&s_fsk);
        vTaskDelay(pdMS_TO_TICKS(n>0?1:5));
    }
    s_fsk_exited=true;
    vTaskSuspend(NULL);
}

/* WATCH on the LoRa chip is a background holder (ls_mesh.h), as P25, FM and
   ADS-B on it are: it keeps listening while radio apps come and go, gives
   the chip to whoever asks - a foreground holder (LORA LABS, FALLS,
   MESHTASTIC), the MESH screen or a send, a newer background receiver (P25,
   FM or ADS-B on the LR2021), HOME - and takes it back once they are done
   (watch_lend). It used to be a foreground hold, and a WATCH left on behind
   HOME kept the chip from every other app and from the mesh until somebody
   went back and stopped it. Asked once WATCH is started; not given within a
   second, the start fails as before. */
/* Started from the SUB-GHZ screen, WATCH is somebody standing there
   pressing START: it takes the chip as a foreground holder, as it did before
   lending existed, and MeshCore, a send window or DRONE WATCH in the
   background cannot refuse it. The screen stops it when left. Started from
   the console, or still running once the screen has gone, it is a background
   holder and lends the chip (watch_lend). */
static volatile bool s_watch_front, s_watch_fg;
void rec_watch_screen_front(bool on){ s_watch_front=on; }
static void watch_lease_drop(void)
{
    const int64_t t0=esp_timer_get_time();
    if(s_watch_fg){ls_mesh_radio_hold(false);s_watch_fg=false;}
    else ls_mesh_radio_hold_bg(false);
    s_took_lease_us+=esp_timer_get_time()-t0;
}
/* Why the chip could not be had, in words the screen can show. */
static void watch_lease_refused(void)
{
    if(ls_mesh_radio_blocked())
        snprintf(s_fsk_error,sizeof(s_fsk_error),"%s is blocked in RADIOS - tap ALLOW there",ls_lora_chip_name());
    else
        snprintf(s_fsk_error,sizeof(s_fsk_error),"%s busy: %s - try START again",ls_lora_chip_name(),
                 ls_mesh_running()?"MeshCore is sending":"another app has it");
}
static bool watch_lease_wait(void)
{
    const bool front=s_watch_front;
    /* MeshCore can be part way through a send; three seconds covers its
       longest frame at the slowest preset. */
    const int64_t deadline=esp_timer_get_time()+(front?3000000:1000000);
    bool held=false;
    if(front) {
        while((!s_scan_busy || s_catch_armed) && !(held=ls_mesh_radio_hold(true)) &&
              esp_timer_get_time()<deadline)
            vTaskDelay(pdMS_TO_TICKS(10));
        if(held && (!s_scan_busy || s_catch_armed)){s_watch_fg=true;return true;}
        ls_mesh_radio_hold(false);
    } else {
        while((!s_scan_busy || s_catch_armed) && !(held=ls_mesh_radio_hold_bg(true)) &&
              esp_timer_get_time()<deadline)
            vTaskDelay(pdMS_TO_TICKS(10));
        if(held && (!s_scan_busy || s_catch_armed))return true;
        ls_mesh_radio_hold_bg(false);
    }
    watch_lease_refused();
    return false;
}
static bool watch_lease_take(void)
{
    const int64_t t0=esp_timer_get_time();
    const bool held=watch_lease_wait();
    s_took_lease_us+=esp_timer_get_time()-t0;
    return held;
}

ls_fsk_cfg_t rec_watch_fsk_config(const rec_fsk_mod_t *mod,uint32_t hz,uint32_t bw_hz)
{
    ls_fsk_cfg_t cfg={0};
    cfg.freq_hz=hz;
    cfg.bitrate=mod->bitrate;
    cfg.deviation_hz=mod->deviation_hz;
    /* Snapped, not passed through: a bandwidth between two rungs of the
       filter ladder is refused, and the refusal reads as a session that
       will not start for no reason. */
    cfg.bandwidth_hz=ls_lora_fsk_bw_snap(bw_hz ? bw_hz : (uint32_t)mod->bandwidth_khz*1000u);
    if(cfg.bitrate+2u*cfg.deviation_hz>cfg.bandwidth_hz)
        cfg.bandwidth_hz=ls_lora_fsk_bw_snap(cfg.bitrate+2u*cfg.deviation_hz);
    cfg.sync_word=mod->sync_word;
    cfg.preamble_bits=mod->preamble_bits;
    cfg.payload_bytes=LS_FSK_CAPTURE_BYTES;
    /* The LR2021 with its preamble detector off misses the sync of a
       clean packet: an SX1262 frame its I/Q path decoded whole counted
       only as sync failures. 16 bits, as FIELD and RadioLib use. */
    if(ls_lora_caps() & LS_LORA_CAP_FSK_DETECT)
        cfg.preamble_detect_bits=cfg.preamble_bits>=16?16:8;
    return cfg;
}

/* Take the radio, configure it, and start listening. The mesh owns the
   SX1262 the rest of the time, so this pauses it - loudly, by failing rather
   than half-starting when the mesh will not let go. */
static bool fsk_session(bool on)
{
    if(on) {
        if(s_fsk_run)return true;
        s_fsk_error[0]=0;
        if(!watch_lease_take())return false;
        ls_fsk_cfg_t cfg=rec_watch_fsk_config(&s_fsk,rec_get_freq(),0);
        if(s_scan_busy && !s_catch_armed) {
            watch_lease_drop();return false;
        }
        const esp_err_t err=ls_lora_fsk_begin(&cfg);
        if(err!=ESP_OK){
            watch_lease_drop();
            snprintf(s_fsk_error,sizeof(s_fsk_error),"%s",
                err==ESP_ERR_INVALID_STATE?"LoRa session busy; stop its receiver first":
                err==ESP_ERR_NO_MEM?"No memory for FSK; retry later":
                "FSK settings refused; check rate and deviation");
            return false;
        }
        if(s_scan_busy && !s_catch_armed) {
            ls_lora_fsk_end();watch_lease_drop();return false;
        }
        s_fsk_exited=false;s_fsk_run=true;
        s_fsk_task=xTaskCreateStaticPinnedToCore(fsk_poller,"subghz_fsk",
                REC_FSK_STACK_WORDS,NULL,4,s_fsk_stack,&s_fsk_tcb,0);
        if(!s_fsk_task) {
            s_fsk_run=false;
            ls_lora_fsk_end();
            watch_lease_drop();
            LS_SNPUTS(t_rec_watch_runtime_no_memory_for_the, s_fsk_error, sizeof(s_fsk_error), "No memory for the receive task");
            return false;
        }
        return true;
    }
    if(!s_fsk_run)return true;
    s_fsk_run=false;
    const int64_t t0=esp_timer_get_time();
    /* Let the poller see the flag and leave before the radio moves under it. */
    while(!s_fsk_exited || eTaskGetState(s_fsk_task)!=eSuspended)vTaskDelay(pdMS_TO_TICKS(1));
    vTaskDelete(s_fsk_task);s_fsk_task=NULL;
    ls_lora_fsk_end();
    s_took_stream_us+=esp_timer_get_time()-t0;
    watch_lease_drop();
    return true;
}


/* READ on the LR2021: its raw I/Q stream through an OOK slicer, so it hears
   any on/off keyed remote the way the SDRs do. The FSK packet receiver
   above stays for a signal LEARN has measured (rec_watch_lr_fsk). */
static EXT_RAM_BSS_ATTR rec_lr_ook_t s_lr_ook;
static bool s_lr_run;
static bool s_lr_fsk, s_lr_fsk_loaded;
/* Kept across a restart, like the rest of the capture setup. */
bool rec_watch_lr_fsk(void)
{
    if(!s_lr_fsk_loaded){s_lr_fsk=settings_get_subghz_lr_fsk();s_lr_fsk_loaded=true;}
    return s_lr_fsk;
}
bool rec_watch_set_lr_fsk(bool fsk)
{
    if(rec_watch_enabled())return false;
    s_lr_fsk=fsk;s_lr_fsk_loaded=true;
    settings_set_subghz_lr_fsk(fsk);
    return true;
}
/* Within FSK, RAW keeps every burst the discriminator hears as edges, the
   way a Flipper's FM preset does; PACKET keeps only a packet whose sync word
   matches the capture setup. RAW needs no rate or sync to be known first. */
static bool s_lr_raw, s_lr_raw_loaded;
bool rec_watch_lr_raw(void)
{
    if(!s_lr_raw_loaded){s_lr_raw=settings_get_subghz_lr_raw();s_lr_raw_loaded=true;}
    return s_lr_raw;
}
bool rec_watch_set_lr_raw(bool raw)
{
    if(rec_watch_enabled())return false;
    s_lr_raw=raw;s_lr_raw_loaded=true;
    settings_set_subghz_lr_raw(raw);
    return true;
}
static void lr_ook_emit(void *ctx,const int32_t *edge,int edges,int peak)
{
    (void)ctx;
    if(edges>REC_WATCH_EDGES)edges=REC_WATCH_EDGES;
    /* The stream is 16-bit; the archive's peak is the RTL's 8-bit scale. */
    peak/=16;if(peak>255)peak=255;
    rec_watch_submit_mod(REC_SOURCE_SX1262,rec_get_freq(),edge,edges,peak,REC_END_GAP,NULL);
}
/* The first 10 ms are the receiver starting: on the SX1262 they are almost
   nothing, and both floors were learned from them. */
#define LR_OOK_START_BYTES (10000u/REC_LR_OOK_US_PER_SAMPLE*4u)
static size_t s_lr_starting;
static void lr_ook_consume(void *ctx,const uint8_t *data,size_t bytes,bool spare)
{
    (void)ctx;(void)spare;
    if(!data){rec_lr_ook_reset(&s_lr_ook);rec_scope_reset();return;}
    if(s_lr_starting) {
        const size_t skip=bytes<s_lr_starting?bytes:s_lr_starting;
        s_lr_starting-=skip;data+=skip;bytes-=skip;
        if(!bytes)return;
    }
    rec_lr_ook_feed(&s_lr_ook,data,bytes,lr_ook_emit,NULL);
    rec_scope_set_dbm(false);
    rec_scope_iq16(data,bytes,REC_LR_OOK_US_PER_SAMPLE);
}
static bool lr_ook_wanted(void)
{
    const uint32_t hz=rec_get_freq();
    return !rec_watch_lr_fsk() && lr_wf_available() && ls_lora_rx_range_ok(ls_lora_caps(),hz,hz);
}
static bool lr_ook_session(bool on)
{
    if(on) {
        if(s_lr_run)return true;
        s_fsk_error[0]=0;
        if(!watch_lease_take())return false;
        const rec_lr_ook_cfg_t cfg={.min_pulse_us=60,.gap_us=30000,.min_edges=6};
        rec_lr_ook_init(&s_lr_ook,&cfg);
        s_lr_starting=LR_OOK_START_BYTES;
        if(lr_wf_start_consumer(rec_get_freq(),lr_ook_consume,NULL)!=ESP_OK) {
            watch_lease_drop();
            LS_SNPUTS(t_rec_watch_runtime_lr2021_stream_busy_close, s_fsk_error, sizeof(s_fsk_error), "The LoRa radio is busy; close its waterfall first");
            return false;
        }
        s_lr_run=true;
        return true;
    }
    if(!s_lr_run)return true;
    const int64_t t0=esp_timer_get_time();
    lr_wf_stop();
    s_took_stream_us+=esp_timer_get_time()-t0;
    s_lr_run=false;
    watch_lease_drop();
    return true;
}
/* FSK on the LR2021, from its I/Q stream.

   The chip's GFSK packet engine counted every frame an SX1262 sent it as a
   preamble then a sync failure, with sync, rate, deviation and filter set as
   RadioLib sets them, while the same frame recorded as I/Q decoded whole
   (offset 0.5 kHz, deviation 24.7 kHz). So FSK WATCH listens the way OOK
   WATCH does: bursts are gated out of the 125 kS/s stream, decoded in
   software (fsk_packet.c, as REC's I/Q records are), and a packet whose sync
   matches the capture setup is submitted exactly as the packet engine's are,
   so SEND replays it under the same settings. The engine stays for what
   125 kS/s cannot hold. */
/* 1 s: a 64-byte frame with its preamble and sync at 600 bd. 320 ms held
   2400 bd and up, and a 1200 bd frame - learned in one burst at 4800 bd on
   the same pair of boards - was cut short and never decoded. */
#define LRF_PAIRS    125000u
#define LRF_PRE      256u             /* 2 ms before the gate opened                    */
#define LRF_QUIET    625u             /* 5 ms under the gate ends the burst             */
#define LRF_MIN      250u             /* a burst shorter than 2 ms is not a packet      */
#define LRF_EDGES    4096u
/* 1 MB, held while the stream runs and until the worker has had the last
   burst: the worker frees it. */
static int16_t (*s_lrf_buf)[LRF_PAIRS*2];
static bool s_lrf_drop;
static portMUX_TYPE s_lrf_mux=portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR int16_t s_lrf_pre[LRF_PRE*2];
static EXT_RAM_BSS_ATTR int32_t s_lrf_edges[LRF_EDGES];
static EXT_RAM_BSS_ATTR fsk_pkt_t s_lrf_pkts[4];
static EXT_RAM_BSS_ATTR uint8_t s_lrf_bits[LS_FSK_CAPTURE_BYTES*8+1024+32];
static EXT_RAM_BSS_ATTR int32_t s_lrf_raw[LS_FSK_CAPTURE_BYTES*8+1024+32];
static size_t s_lrf_len[2];
static int32_t s_lrf_peakv[2];
static int32_t s_lrf_airv[2];         /* the gate's floor before the burst              */
static bool s_lrf_tailed[2];          /* the burst ended in LRF_QUIET of quiet          */
static atomic_int s_lrf_full[2];
static struct {
    int32_t floor_acc, floor, peak;
    int32_t air;        /* the floor before the sample that opened the gate */
    uint32_t warm, quiet, pre_at, pre_n;
    size_t n;
    int buf;
    bool on;
} s_lrf;
static bool s_lrf_run;
static TaskHandle_t s_lrf_task;
static bool lr_fsk_room(void)
{
    portENTER_CRITICAL(&s_lrf_mux);
    s_lrf_drop=false;
    const bool have=s_lrf_buf!=NULL;
    portEXIT_CRITICAL(&s_lrf_mux);
    if(!have)s_lrf_buf=ls_mem_plain(heap_caps_malloc(2*sizeof(*s_lrf_buf),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    return s_lrf_buf!=NULL;
}
static void lr_fsk_room_drop(void)
{
    portENTER_CRITICAL(&s_lrf_mux);
    s_lrf_drop=true;
    portEXIT_CRITICAL(&s_lrf_mux);
    if(s_lrf_task)xTaskNotifyGive(s_lrf_task);
}
/* LEARN on the LR2021: a packet heard whole, instead of a capture. One that
   proves itself is taken from the one burst: a CRC that checks, or a radio
   chip's default sync word. Anything else is only a preamble-like run and
   the sixteen bits after it, which a keyed-up FM voice set or a tone gives
   as readily as a remote, so it waits for a second burst with the same word
   at the same rate and deviation. */
#define LRF_CAND 4
static volatile bool s_lrf_learning, s_lrf_learned;
static fsk_pkt_t s_lrf_learn_pkt;
static float s_lrf_learn_dev;
/* Each candidate keeps the capture it came from: one capture of a remote
   repeating its frame is still one burst. */
static EXT_RAM_BSS_ATTR struct { fsk_pkt_t pkt; float dev; uint32_t capture; } s_lrf_cand[LRF_CAND];
static uint32_t s_lrf_capture;
static volatile uint32_t s_lrf_cands, s_lrf_cand_baud;   /* unproven bursts, and the last one's rate */
static uint8_t s_lrf_learn_bursts;
#define LRF_STACK_WORDS (6144 / sizeof(StackType_t))
static EXT_RAM_BSS_ATTR StackType_t s_lrf_stack[LRF_STACK_WORDS];
static StaticTask_t s_lrf_tcb;

/* What 125 kS/s can carry: both tones and a bit inside +/-62.5 kHz. */
static bool lr_fsk_iq_fits(const rec_fsk_mod_t *m)
{
    return m->bitrate<=50000u && m->deviation_hz+m->bitrate/2u<=55000u;
}
/* A decoded sync, sent once or twice, against the top bits of the setup's. */
static bool lr_fsk_sync_ok(const fsk_pkt_t *p,uint32_t want)
{
    const unsigned bits=p->sync_bits;
    if(!bits || bits>32)return false;
    uint64_t got=p->sync;
    unsigned have=bits;
    for(unsigned r=1;r<p->sync_repeats && have+bits<=32;r++){got=(got<<bits)|p->sync;have+=bits;}
    if(have<16)return false;
    want=have==32?want:want>>(32-have);
    /* The setup's word may be the one a chip's data sheet gives or the one on
       the air: an inverted packet has both. */
    return (uint32_t)got==want || (p->inverted && (uint32_t)got==(~want&(have==32?UINT32_MAX:(1u<<have)-1)));
}
/* A packet as a capture that sends it again bit for bit: the 32 bits after
   the preamble in sync_word, what follows them in data. A word sent once is
   16 bits, so the packet's first two bytes are in sync_word. */
static bool lr_fsk_packet_capture(const fsk_pkt_t *p,ls_fsk_capture_t *c)
{
    uint8_t air[4+FSK_PKT_MAX_BYTES+2+4];
    size_t n=fsk_pkt_on_air(p,air,sizeof(air));
    if(n<5)return false;
    c->sync_word=((uint32_t)air[0]<<24)|((uint32_t)air[1]<<16)|((uint32_t)air[2]<<8)|air[3];
    n-=4;
    if(p->crc_kind==FSK_CRC_NONE && s_fsk_bytes && n>s_fsk_bytes &&
       c->sync_word==s_fsk_bytes_sync && c->bitrate==s_fsk_bytes_rate)n=s_fsk_bytes;
    c->len=(uint8_t)(n>LS_FSK_CAPTURE_BYTES?LS_FSK_CAPTURE_BYTES:n);
    memcpy(c->data,air+4,c->len);
    return true;
}
static bool lr_learn_proven(const fsk_pkt_t *p)
{
    return p->sync_known || p->sync_repeats>=2 || p->crc_kind!=FSK_CRC_NONE;
}
/* A word that can be a sync word: all of it and a byte after it were on the
   air, not the padding past the end of the burst, and it is neither one
   level held nor the preamble carrying on. */
static bool lr_learn_word_ok(const fsk_pkt_t *p)
{
    if(p->sync_bits!=16 || p->len<4)return false;
    const int turns=__builtin_popcount((p->sync^(p->sync>>1))&0x7FFFu);
    return turns>=2 && turns<=13;
}
static bool lr_learn_same(const fsk_pkt_t *a,float adev,const fsk_pkt_t *b,float bdev)
{
    if(a->sync!=b->sync || a->inverted!=b->inverted)return false;
    const uint32_t lo=a->baud<b->baud?a->baud:b->baud,hi=a->baud<b->baud?b->baud:a->baud;
    if((hi-lo)*100u>hi*3u)return false;
    if(adev<600.0f || bdev<600.0f)return true;
    const float big=adev>bdev?adev:bdev;
    return fabsf(adev-bdev)<=0.25f*big;
}
/* Where the packet ends. A CRC says so. Without one the bytes run on into
   the quiet that shut the gate, so another burst of the same packet is held
   against it: they agree up to the end and not in the noise. What is cut is
   never more than that quiet holds, or a counter near the front of a
   sensor's packet would take the rest of it along. Repeats inside one
   capture count: on the SX1262 the noise seldom shuts the gate, and a whole
   second of a remote comes as one. */
static uint8_t s_lrf_learn_len,s_lrf_len_bursts;
static uint8_t lr_learn_common(const fsk_pkt_t *a,const fsk_pkt_t *b)
{
    const unsigned most=a->len>b->len?a->len:b->len,least=a->len<b->len?a->len:b->len;
    unsigned n=0;
    while(n<least && a->data[n]==b->data[n])n++;
    const unsigned tail=(unsigned)((uint64_t)a->baud*LRF_QUIET/REC_LR_IQ_RATE/8u)+2u;
    return n>=4 && most-n<=tail?(uint8_t)n:0;
}
static void lr_learn_length(const fsk_pkt_t *p,float dev)
{
    if(s_lrf_learn_pkt.crc_kind!=FSK_CRC_NONE ||
       !lr_learn_same(&s_lrf_learn_pkt,s_lrf_learn_dev,p,dev))return;
    const uint8_t n=lr_learn_common(&s_lrf_learn_pkt,p);
    if(!n)return;
    if(!s_lrf_learn_len || n<s_lrf_learn_len)s_lrf_learn_len=n;
    s_lrf_len_bursts++;
}
/* The decoder fills up to three bytes of zeros past the end of a burst, for a
   packet that ends in them. A strong burst is followed by the same few bits
   and those zeros every time, so its copies agree on them. The time the
   carrier was up says how many bytes were sent. */
static uint8_t lr_learn_sent(const fsk_pkt_t *p,float burst_ms)
{
    if(p->crc_kind!=FSK_CRC_NONE || !p->baud || burst_ms<=0)return p->len;
    /* The rate read off a preamble is up to half a percent out, which is a
       byte at the end of a long packet. */
    const uint32_t d=p->baud>p->baud_std?p->baud-p->baud_std:p->baud_std-p->baud;
    const uint32_t baud=p->baud_std && d*100u<=p->baud_std?p->baud_std:p->baud;
    const int up=(int)lroundf(burst_ms*(float)baud/1000.0f);
    const int body=up-p->preamble_bits-p->sync_bits*(p->sync_repeats?p->sync_repeats:1);
    const int n=(body+4+up/256)/8;
    return n>=4 && n<p->len && p->len-n<=4?(uint8_t)n:p->len;
}
/* One decoded burst to LEARN. */
static void lr_learn_offer(const fsk_pkt_t *p,float dev)
{
    if(!p->len || p->baud<600 || p->baud>100000 || !p->sync_bits)return;
    if(s_lrf_learned){lr_learn_length(p,dev);return;}
    uint8_t bursts=1;
    s_lrf_learn_len=s_lrf_len_bursts=0;
    if(!lr_learn_proven(p)) {
        if(!lr_learn_word_ok(p))return;
        const uint32_t have=s_lrf_cands<LRF_CAND?s_lrf_cands:LRF_CAND;
        bool agreed=false;
        for(uint32_t i=0;i<have && !agreed;i++)
            agreed=s_lrf_cand[i].capture!=s_lrf_capture &&
                   lr_learn_same(&s_lrf_cand[i].pkt,s_lrf_cand[i].dev,p,dev) &&
                   ((s_lrf_learn_len=lr_learn_common(&s_lrf_cand[i].pkt,p)),true);
        if(!agreed) {
            s_lrf_cand[s_lrf_cands%LRF_CAND].pkt=*p;
            s_lrf_cand[s_lrf_cands%LRF_CAND].dev=dev;
            s_lrf_cand[s_lrf_cands%LRF_CAND].capture=s_lrf_capture;
            s_lrf_cand_baud=p->baud_std?p->baud_std:p->baud;
            s_lrf_cands++;
            return;
        }
        bursts=2;
    }
    s_lrf_learn_pkt=*p;
    s_lrf_learn_dev=dev;
    s_lrf_learn_bursts=bursts;
    s_lrf_learned=true;
}
/* The decoder takes its floor from the capture itself, and the gate leaves
   2 ms before a burst and 5 ms after: over 28 ms of burst that floor is the
   burst. So the gate's own measurements go with the capture. Its floor is
   the air before the burst (|I|+|Q|; three quarters of its square is the
   power). The quiet that shut it is the air after, lower when the chip
   turned its gain down for the burst. */
static void lr_fsk_decode(const int16_t *iq,size_t pairs,int peak,int32_t air,bool tailed)
{
    fsk_pkt_rf_t rf={0};
    const float before=0.75f*(float)air*(float)air;
    float after=0;
    if(tailed && pairs>LRF_QUIET) {
        double acc=0;
        for(size_t k=pairs-LRF_QUIET;k<pairs;k++)
            acc+=(double)iq[2*k]*iq[2*k]+(double)iq[2*k+1]*iq[2*k+1];
        after=(float)(acc/(double)LRF_QUIET);
    }
    const size_t ne=fsk_pkt_iq16_gated_edges(iq,pairs,REC_LR_IQ_RATE,before,after,s_lrf_edges,LRF_EDGES,&rf);
    const int found=ne?fsk_pkt_from_edges(s_lrf_edges,ne,s_lrf_pkts,4):0;
    if(s_lrf_learning) {
        s_lrf_capture++;
        for(int i=0;i<found;i++) {
            s_lrf_pkts[i].len=lr_learn_sent(&s_lrf_pkts[i],rf.burst_ms);
            lr_learn_offer(&s_lrf_pkts[i],rf.deviation_hz);
        }
        return;
    }
    const rec_fsk_mod_t m=s_fsk;
    if(rec_watch_lr_raw()) {
        /* RAW: the burst as the discriminator heard it, upper tone high.
           The rate is the packet's where one decoded, else one bit per
           shortest run; the deviation is the one measured. */
        if(ne<6)return;
        rec_fsk_mod_t got=m;
        uint32_t shortest=UINT32_MAX;
        for(size_t k=0;k<ne;k++) {
            const uint32_t d=(uint32_t)(s_lrf_edges[k]<0?-s_lrf_edges[k]:s_lrf_edges[k]);
            if(d && d<shortest)shortest=d;
        }
        uint32_t baud=found && s_lrf_pkts[0].baud?(s_lrf_pkts[0].baud_std?s_lrf_pkts[0].baud_std:s_lrf_pkts[0].baud):
                      shortest!=UINT32_MAX?1000000u/shortest:0;
        if(baud>=600 && baud<=100000)got.bitrate=baud;
        if(rf.deviation_hz>=600.0f && rf.deviation_hz<=200000.0f)got.deviation_hz=(uint32_t)(rf.deviation_hz+0.5f);
        const int n=ne>REC_WATCH_EDGES?REC_WATCH_EDGES:(int)ne;
        rec_watch_submit_mod(REC_SOURCE_SX1262,rec_get_freq(),s_lrf_edges,n,peak,REC_END_GAP,&got);
        return;
    }
    for(int i=0;i<found;i++) {
        const fsk_pkt_t *p=&s_lrf_pkts[i];
        if(!p->len || !lr_fsk_sync_ok(p,m.sync_word))continue;
        /* The rate and deviation this packet was MEASURED at, not the capture
           setup's: the I/Q path hears any rate whose sync matches, and a
           1200 bd frame stored as 4800 bd would be replayed four times too
           fast. The setup's values stand in only where a measurement is
           missing. */
        rec_fsk_mod_t got=m;
        const uint32_t baud=p->baud_std?p->baud_std:p->baud;
        if(baud>=600 && baud<=100000)got.bitrate=baud;
        if(rf.deviation_hz>=600.0f && rf.deviation_hz<=200000.0f)got.deviation_hz=(uint32_t)(rf.deviation_hz+0.5f);
        ls_fsk_capture_t c;
        memset(&c,0,sizeof(c));
        c.freq_hz=rec_get_freq();
        c.bitrate=got.bitrate; c.deviation_hz=got.deviation_hz;
        c.bandwidth_hz=(uint32_t)m.bandwidth_khz*1000u;
        c.preamble_bits=m.preamble_bits;
        if(!lr_fsk_packet_capture(p,&c))continue;
        const size_t nb=ls_fsk_bitstream(&c,s_lrf_bits,sizeof(s_lrf_bits));
        const size_t nr=nb?ls_fsk_raw_data(s_lrf_bits,nb,c.bitrate,s_lrf_raw,
                            sizeof(s_lrf_raw)/sizeof(s_lrf_raw[0])):0;
        if(nr>=6 && nr<=REC_WATCH_EDGES)
            rec_watch_submit_mod(REC_SOURCE_SX1262,c.freq_hz,s_lrf_raw,(int)nr,
                                 peak,REC_END_GAP,&got);
    }
}
static void lr_fsk_worker(void *arg)
{
    (void)arg;
    for(;;) {
        (void)ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        for(int b=0;b<2;b++)
            if(atomic_load(&s_lrf_full[b])) {
                lr_fsk_decode(s_lrf_buf[b],s_lrf_len[b],s_lrf_peakv[b],s_lrf_airv[b],s_lrf_tailed[b]);
                atomic_store(&s_lrf_full[b],0);
            }
        void *old=NULL;
        portENTER_CRITICAL(&s_lrf_mux);
        if(s_lrf_drop) {old=s_lrf_buf;s_lrf_buf=NULL;s_lrf_drop=false;}
        portEXIT_CRITICAL(&s_lrf_mux);
        heap_caps_free(old);
    }
}
static void lr_fsk_reset(void)
{
    s_lrf.on=false;s_lrf.n=0;s_lrf.quiet=0;s_lrf.pre_at=s_lrf.pre_n=0;s_lrf.peak=0;
}
static void lr_fsk_close(void)
{
    const int b=s_lrf.buf;
    const bool cut=s_lrf.n>=LRF_PAIRS;
    if(s_lrf.n>=LRF_MIN) {
        s_lrf_len[b]=s_lrf.n;
        s_lrf_peakv[b]=s_lrf.peak/16>255?255:s_lrf.peak/16;
        s_lrf_airv[b]=s_lrf.air;
        s_lrf_tailed[b]=!cut;
        atomic_store(&s_lrf_full[b],1);
        if(s_lrf_task)xTaskNotifyGive(s_lrf_task);
        s_lrf.buf=b^1;
    }
    lr_fsk_reset();
    /* Still on the air when the buffer ran out: a carrier. The floor only
       follows the air while the gate is shut, so the next sample would open
       it again and the decoder would get the same carrier a second at a
       time for as long as it lasted. The floor relearns on it instead, as
       OOK WATCH does with a station: the gate stays shut until the carrier
       drops or something stands over it. */
    if(cut)s_lrf.warm=0;
}
static void lr_fsk_consume(void *ctx,const uint8_t *data,size_t bytes,bool spare)
{
    (void)ctx;(void)spare;
    if(!data){lr_fsk_reset();rec_scope_reset();return;}
    rec_scope_set_dbm(false);
    rec_scope_iq16(data,bytes,REC_LR_OOK_US_PER_SAMPLE);
    for(size_t i=0;i+3<bytes;i+=4) {
        const int16_t si=(int16_t)(data[i]|(data[i+1]<<8));
        const int16_t sq=(int16_t)(data[i+2]|(data[i+3]<<8));
        const int32_t mag=(si<0?-(int32_t)si:si)+(sq<0?-(int32_t)sq:sq);
        if(!s_lrf.on) {
            const int32_t air=s_lrf.floor;
            s_lrf.floor_acc+=mag-(s_lrf.floor_acc>>6);
            s_lrf.floor=s_lrf.floor_acc>>6;
            if(s_lrf.floor<8)s_lrf.floor=8;
            s_lrf_pre[2*s_lrf.pre_at]=si;s_lrf_pre[2*s_lrf.pre_at+1]=sq;
            s_lrf.pre_at=(s_lrf.pre_at+1)%LRF_PRE;
            if(s_lrf.pre_n<LRF_PRE)s_lrf.pre_n++;
            if(s_lrf.warm<256){s_lrf.warm++;continue;}
            /* Both buffers waiting on the decoder: this burst is lost. */
            if(mag<=s_lrf.floor*4 || atomic_load(&s_lrf_full[s_lrf.buf]))continue;
            s_lrf.air=air;
            s_lrf.on=true;s_lrf.quiet=0;s_lrf.peak=mag;
            int16_t *out=s_lrf_buf[s_lrf.buf];
            for(uint32_t k=0;k<s_lrf.pre_n;k++) {
                const uint32_t at=(s_lrf.pre_at+LRF_PRE-s_lrf.pre_n+k)%LRF_PRE;
                out[2*k]=s_lrf_pre[2*at];out[2*k+1]=s_lrf_pre[2*at+1];
            }
            s_lrf.n=s_lrf.pre_n;
            continue;
        }
        int16_t *out=s_lrf_buf[s_lrf.buf];
        out[2*s_lrf.n]=si;out[2*s_lrf.n+1]=sq;s_lrf.n++;
        if(mag>s_lrf.peak)s_lrf.peak=mag;
        s_lrf.quiet=mag<s_lrf.floor*2?s_lrf.quiet+1:0;
        if(s_lrf.quiet>=LRF_QUIET || s_lrf.n>=LRF_PAIRS)lr_fsk_close();
    }
}
static bool lr_fsk_iq_wanted(void)
{
    const uint32_t hz=rec_get_freq();
    rec_fsk_mod_t m;rec_watch_fsk_get(&m);
    /* Packets stay on the SX1262's own modem: it hears weaker ones. */
    return rec_watch_lr_fsk() && (lr_wf_sx() ? rec_watch_lr_raw() : ls_lora_chip()==LS_LORA_CHIP_LR20XX) &&
           ls_lora_rx_range_ok(ls_lora_caps(),hz,hz) && (rec_watch_lr_raw() || lr_fsk_iq_fits(&m));
}
static bool lr_fsk_iq_session(bool on)
{
    if(on) {
        if(s_lrf_run)return true;
        s_fsk_error[0]=0;
        if(!s_lrf_task)
            s_lrf_task=xTaskCreateStaticPinnedToCore(lr_fsk_worker,"subghz_lrfsk",
                LRF_STACK_WORDS,NULL,3,s_lrf_stack,&s_lrf_tcb,1);
        if(!watch_lease_take())return false;
        if(!lr_fsk_room()) {
            watch_lease_drop();
            snprintf(s_fsk_error,sizeof(s_fsk_error),"Not enough memory; close another app first");
            return false;
        }
        memset(&s_lrf,0,sizeof(s_lrf));
        s_lrf.floor=8;s_lrf.floor_acc=8<<6;
        if(lr_wf_start_consumer(rec_get_freq(),lr_fsk_consume,NULL)!=ESP_OK) {
            lr_fsk_room_drop();
            watch_lease_drop();
            LS_SNPUTS(t_rec_watch_runtime_lr2021_stream_busy_close, s_fsk_error, sizeof(s_fsk_error), "The LoRa radio is busy; close its waterfall first");
            return false;
        }
        s_lrf_run=true;
        return true;
    }
    if(!s_lrf_run)return true;
    const int64_t t0=esp_timer_get_time();
    lr_wf_stop();
    s_took_stream_us+=esp_timer_get_time()-t0;
    s_lrf_run=false;
    lr_fsk_room_drop();
    watch_lease_drop();
    return true;
}
/* The LoRa chip's WATCH: the OOK stream on an LR2021, its FSK from the same
   stream when the capture setup fits it, FSK packets otherwise. */
static bool lora_session(bool on)
{
    if(on)return lr_ook_wanted()?lr_ook_session(true):
                 lr_fsk_iq_wanted()?lr_fsk_iq_session(true):fsk_session(true);
    const bool ook=lr_ook_session(false);
    const bool iq=lr_fsk_iq_session(false);
    return fsk_session(false) && ook && iq;
}

/* WATCH is on and its LoRa chip is lent to another holder; it comes back
   by itself. The screen says PAUSED rather than LISTENING meanwhile. */
static volatile bool s_watch_lent;
bool rec_watch_lent(void){ return s_watch_lent; }
/* The SUB-GHZ screen was left. What takes the LoRa chip as a foreground
   holder for somebody standing at the screen stops: a sweep and its CATCH,
   LEARN, an armed I/Q record. Left running, a sweep kept the chip from every
   other app for up to three minutes. WATCH carries on, lending the chip. */
void rec_watch_screen_left(void)
{
    rec_watch_raw_monitor(0);
    s_watch_front=false;
    portENTER_CRITICAL(&s_lock);
    const bool sweep=s_scan_busy || s_scan_min || s_learn_busy || s_learn_secs;
    const bool iq=s_iq_busy && s_iq_mode==0;
    portEXIT_CRITICAL(&s_lock);
    if(sweep)rec_watch_scan_stop();
    if(iq)rec_watch_iq_stop();
}
/* On the worker, every pass of its loop (100 ms at most between jobs). A
   holder that outranks WATCH is asking: let go, and say so. Lent and nobody
   asking any more: take it back. The ask while lent keeps WATCH's claim,
   so it is next in line behind whoever has the chip. */
static void watch_lend(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool on=s_status.enabled && s_source==REC_SOURCE_SX1262;
    const bool job=s_scan_busy || s_scan_min || s_learn_busy || s_learn_secs ||
                   s_iq_busy || s_replay_busy || s_replay_id || s_replay_path[0] || s_watch_pending;
    portEXIT_CRITICAL(&s_lock);
    if(!on) {
        if(s_watch_lent){ls_mesh_radio_hold_bg(false);s_watch_lent=false;}
        return;
    }
    if(s_fsk_run || s_lr_run || s_lrf_run) {
        /* Our own foreground hold reads as "wanted"; the screen is up and
           somebody pressed START, so it is not lent. */
        if(s_watch_fg) {
            if(s_watch_front)return;
            /* The screen has gone and WATCH carries on: it becomes a
               background holder, retaken on the next pass, so it lends. */
            lora_session(false);
            s_watch_lent=true;
            return;
        }
        if(!ls_mesh_radio_wanted())return;
        lora_session(false);
        s_watch_lent=true;
        snprintf(s_fsk_error,sizeof(s_fsk_error),"WATCH paused: %s lent to another app",ls_lora_chip_name());
        ESP_LOGI("subghz_io","WATCH lends the %s",ls_lora_chip_name());
        return;
    }
    if(!s_watch_lent || job)return;
    if(!ls_mesh_radio_hold_bg(true))return;
    if(lora_session(true)) {
        s_watch_lent=false;s_fsk_error[0]=0;
        ESP_LOGI("subghz_io","WATCH has the %s back",ls_lora_chip_name());
    }
}

static bool rec_watch_enable_owned(bool on)
{
    portENTER_CRITICAL(&s_lock);bool ready=s_status.ready;portEXIT_CRITICAL(&s_lock);
    if(on && !ready)return false;
    /* Started or stopped by hand, a lent WATCH's place in line goes with it. */
    if(s_watch_lent){ls_mesh_radio_hold_bg(false);s_watch_lent=false;s_fsk_error[0]=0;}
    if(on)s_fsk_error[0]=0;
    /* A sweep or a LEARN run owns the SX1262 until it ends; starting a
       receive session under it would be two tasks driving one radio. */
    if(on && ((s_scan_busy && !s_catch_armed) || s_learn_busy || s_scan_min || s_learn_secs || s_iq_busy || s_replay_busy || s_replay_id || s_replay_path[0])) {
        LS_SNPUTS(t_rec_watch_runtime_stop_scan_before_watch, s_fsk_error, sizeof(s_fsk_error), "Stop SCAN before WATCH");
        return false;
    }
    if (rec_watch_source() == REC_SOURCE_CC1101 && !ls_mixrf_capture(on, rec_get_freq())) {
        ls_mixrf_status_t mix;ls_mixrf_snapshot(&mix);
        snprintf(s_fsk_error,sizeof(s_fsk_error),"%s",ls_mixrf_cc_refusal(&mix));return false;
    }
    if (rec_watch_source() == REC_SOURCE_SX1262 && !lora_session(on))
        return false;
    portENTER_CRITICAL(&s_lock);
    bool ok=!on || s_status.ready;
    if(ok)s_status.enabled=on;
    portEXIT_CRITICAL(&s_lock);
    return ok;
}
/* The persistent worker owns every LoRa WATCH lease, including UI requests. */
bool rec_watch_enable(bool on)
{
    if(rec_watch_source()!=REC_SOURCE_SX1262 || xTaskGetCurrentTaskHandle()==s_worker_task)
        return rec_watch_enable_owned(on);
    portENTER_CRITICAL(&s_lock);
    const bool stopping=s_watch_waiting && s_watch_detached;
    if(stopping && !on)s_retune_hz=0;
    bool ok=s_status.ready && !s_watch_waiting &&
        (!on || (!s_scan_busy && !s_learn_busy && !s_iq_busy && !s_replay_busy && !s_replay_id && !s_replay_path[0]));
    if(ok){s_watch_on=on;s_watch_waiting=true;s_watch_pending=true;}
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    if(!ok) {
        if(stopping && !on) {
            /* A STOP from the READ key is already taking the radio down. An
               OFF is that same request: wait for it as an OFF waits for its
               own (RECORD and SEND start on the radio straight after), and
               like an OFF the worker has not taken in time, report it done. */
            const int64_t until=esp_timer_get_time()+1500000;
            for(;;) {
                portENTER_CRITICAL(&s_lock);
                const bool still=s_watch_waiting && s_watch_detached;
                portEXIT_CRITICAL(&s_lock);
                if(!still || esp_timer_get_time()>until) return true;
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
        if(stopping)snprintf(s_fsk_error,sizeof(s_fsk_error),"Still stopping - try again");
        return false;
    }
    /* The worker answers between jobs, and a sweep can hold it for minutes.
       Never wait that long on the caller's task (the UI): an OFF is left
       queued for the worker and reported done, an ON is withdrawn. Once the
       worker has taken it, the request runs to its own bounded end (the mesh
       release waits a second at most) and the caller waits for the answer. */
    const int64_t deadline=esp_timer_get_time()+1500000;
    for(;;) {
        portENTER_CRITICAL(&s_lock);
        bool pending=s_watch_pending,result=s_watch_result;
        if(pending && !s_watch_taken && esp_timer_get_time()>deadline) {
            if(on)s_watch_pending=false;
            else s_status.enabled=false;
            s_watch_waiting=false;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGW("subghz_io","WATCH %s not taken in 1.5 s: worker in %s",on?"start":"stop",
                     s_worker_doing?s_worker_doing:"?");
            if(on)LS_SNPUTS(t_rec_watch_runtime_radio_busy_try_again, s_fsk_error, sizeof(s_fsk_error), "Radio busy - try again");
            return !on;
        }
        portEXIT_CRITICAL(&s_lock);
        if(!pending) {
            portENTER_CRITICAL(&s_lock);s_watch_waiting=false;portEXIT_CRITICAL(&s_lock);
            return result;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
/* STOP from the READ key: never waits on the worker. WATCH reads as off
   at once - nothing more is kept, a capture being kept only while it is
   enabled - and the worker takes the radio down behind it and ends the wait
   itself. Waiting froze the screen for as long as the worker was busy
   storing what the receiver had just heard. Callers that start something
   on the radio straight after (RECORD, SEND) use rec_watch_enable(false),
   which returns once the radio is free. */
bool rec_watch_stop_nowait(void)
{
    if(rec_watch_source()!=REC_SOURCE_SX1262 || xTaskGetCurrentTaskHandle()==s_worker_task)
        return rec_watch_enable(false);
    portENTER_CRITICAL(&s_lock);
    if(s_watch_waiting && s_watch_detached && !s_watch_on) {   /* already stopping */
        s_retune_hz=0;
        s_status.enabled=false;
        portEXIT_CRITICAL(&s_lock);
        return true;
    }
    const bool ok=s_status.ready && !s_watch_waiting;
    if(ok) {
        s_watch_on=false;s_watch_waiting=true;s_watch_pending=true;
        s_watch_detached=true;s_status.enabled=false;
    }
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok ? true : rec_watch_enable(false);
}
bool rec_watch_retune_nowait(uint32_t hz)
{
    if(!rec_watch_frequency_ok(REC_SOURCE_SX1262,false,ls_lora_caps(),hz))return false;
    portENTER_CRITICAL(&s_lock);
    const bool ok=s_source==REC_SOURCE_SX1262 && s_status.enabled && !s_watch_waiting;
    if(ok) {
        s_watch_on=false;s_watch_waiting=true;s_watch_pending=true;
        s_watch_detached=true;s_status.enabled=false;s_retune_hz=hz;
    }
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}
bool rec_watch_stopping(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool stopping=s_watch_waiting && s_watch_detached;
    portEXIT_CRITICAL(&s_lock);
    return stopping;
}
/* Synchronize a stopped hardware request before reporting or using WATCH state. */
static void sync_cc_watch(void)
{
    ls_mixrf_status_t mix;
    portENTER_CRITICAL(&s_lock);
    ls_mixrf_snapshot(&mix);
    if(s_source==REC_SOURCE_CC1101 && !mix.capture_requested)s_status.enabled=false;
    portEXIT_CRITICAL(&s_lock);
}
bool rec_watch_enabled(void)
{
    sync_cc_watch();
    portENTER_CRITICAL(&s_lock);bool on=s_status.enabled;portEXIT_CRITICAL(&s_lock);return on;
}
/* Copy the slots that hold something, not all sixteen of them.
 *
 * `*out = s_status` moved 4712 bytes, and it moved them with interrupts off:
 * both the catalog and the screen's copy live in PSRAM, portENTER_CRITICAL
 * disables interrupts on the core that takes it, and scr_subghz calls this
 * once per drawn frame. Idle - nothing captured - is the case that paid the
 * most for the least, copying sixteen empty slots every frame.
 *
 * Nothing is lost by stopping at `count`, because nothing past it was ever
 * populated: publish() writes entries 0..count-1 and leaves the rest holding
 * whatever an older, longer catalog left there. So the old whole-struct copy
 * was already delivering stale bytes past `count`, every consumer already
 * bounds itself by it, and this only declines to carry them across.
 */
static void watch_snapshot(rec_watch_status_t *out,bool all)
{
    if(!out)return;
    sync_cc_watch();
    portENTER_CRITICAL(&s_lock);
    rec_watch_status_copy(out,&s_status,s_status.count);
    rec_source_t source=s_source;
    out->received=source_received[source];
    out->dropped=source_dropped[source];
    portEXIT_CRITICAL(&s_lock);
    if (!all) rec_watch_filter_status(out,source);
}
void rec_watch_snapshot(rec_watch_status_t *out) {watch_snapshot(out,false);}
void rec_watch_snapshot_all(rec_watch_status_t *out) {watch_snapshot(out,true);}
int rec_watch_pulses(uint32_t id,int32_t *out)
{
    /* The first publish follows archive restore. After that only observe
       replaces widths. A mutex lets that work run with interrupts enabled. */
    portENTER_CRITICAL(&s_lock);
    const bool ready=s_status.ready;
    portEXIT_CRITICAL(&s_lock);
    if(!ready || !id)return 0;
    int n=0;
    xSemaphoreTake(s_pulse_lock,portMAX_DELAY);
    for(int i=0;i<REC_WATCH_SLOTS;i++) {
        const rec_watch_record_t *r=&s_catalog->record[i];
        if(r->event.id!=id)continue;
        n=r->event.edges;
        memcpy(out,r->pulse,(size_t)n*sizeof(*out));
        break;
    }
    xSemaphoreGive(s_pulse_lock);
    return n;
}
void rec_watch_submit(uint32_t hz,const int32_t *pulse,int edges,int peak,int reason)
{
    rec_watch_submit_from(REC_SOURCE_RTL, hz, pulse, edges, peak, reason);
}
void rec_watch_submit_from(rec_source_t source,uint32_t hz,const int32_t *pulse,int edges,int peak,int reason)
{
    rec_watch_submit_mod(source,hz,pulse,edges,peak,reason,NULL);
}
static void submit_mod(rec_source_t source,uint32_t hz,const int32_t *pulse,int edges,int peak,int reason,const rec_fsk_mod_t *mod,bool one_shot)
{
    if(!pulse || edges<6 || edges>REC_WATCH_EDGES)return;
    uint64_t now=(uint64_t)esp_timer_get_time()/1000;
    capture_t *cap=NULL;
    portENTER_CRITICAL(&s_lock);
    if(source!=s_source || !s_status.ready || (!s_status.enabled && !one_shot)) {portEXIT_CRITICAL(&s_lock);return;}
    /* The fixed two-buffer queue bounds work; a time gate loses real bursts
       when raw noise arrives immediately before a transmitter. */
    portEXIT_CRITICAL(&s_lock);
    if(xQueueReceive(s_free,&cap,0)!=pdTRUE) {
        portENTER_CRITICAL(&s_lock);s_status.dropped++;source_dropped[source]++;portEXIT_CRITICAL(&s_lock);return;
    }
    cap->source=source;cap->hz=hz;cap->edges=edges;cap->peak=peak;cap->reason=reason;cap->ms=now;
    cap->has_mod=mod!=NULL;
    if(mod)cap->mod=*mod; else memset(&cap->mod,0,sizeof(cap->mod));
    memcpy(cap->pulse,pulse,(size_t)edges*sizeof(*pulse));
    xQueueSend(s_pending,&cap,0);
    worker_wake();
}
void rec_watch_submit_mod(rec_source_t source,uint32_t hz,const int32_t *pulse,int edges,
                          int peak,int reason,const rec_fsk_mod_t *mod)
{
    submit_mod(source,hz,pulse,edges,peak,reason,mod,false);
}
void rec_watch_submit_card(uint32_t hz,const int32_t *pulse,int edges,int peak,int reason,
                           const rec_fsk_mod_t *mod)
{
    submit_mod(REC_SOURCE_RTL,hz,pulse,edges,peak,reason,mod,true);
}
rec_source_t rec_watch_source(void)
{
    portENTER_CRITICAL(&s_lock);rec_source_t source=s_source;portEXIT_CRITICAL(&s_lock);
    return source;
}
bool rec_watch_select_source(rec_source_t source)
{
    if (source >= REC_SOURCE_COUNT) return false;
    portENTER_CRITICAL(&s_lock);
    bool ok = !s_status.enabled && !s_watch_waiting && !s_scan_busy && !s_learn_busy &&
        !s_iq_busy && !s_replay_busy && !s_replay_id && !s_replay_path[0];
    if (ok) s_source = source;
    portEXIT_CRITICAL(&s_lock);
    if (ok && source == REC_SOURCE_CC1101) ls_mixrf_start();
    return ok;
}
bool rec_watch_request_replay(uint32_t id,int dbm)
{
    if(!id || dbm<-10 || dbm>22)return false;
    portENTER_CRITICAL(&s_lock);
    bool ok=!s_watch_waiting && !s_iq_busy && !s_replay_busy && !s_replay_id && !s_replay_path[0] && !s_status.enabled && !s_scan_busy && !s_scan_min && !s_learn_busy && !s_learn_secs;
    if(ok){s_replay_id=id;s_replay_dbm=dbm;
        snprintf(s_replay_result,sizeof(s_replay_result),"Replay queued");
        snprintf(s_status.export_status,sizeof(s_status.export_status),"Replay queued");}
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}

/* Send one capture. Runs on the storage worker because that is where the
   catalog is owned; it is a deliberate keypress, not a stream, so the few
   hundred milliseconds it costs that worker are not competing with
   anything. */
static void send_fsk(const char *what,uint32_t freq_hz,uint32_t bitrate,
                     uint32_t deviation_hz,uint32_t sync_word,
                     uint16_t preamble_bits,const int32_t *pulse,int edges,
                     int dbm,char *result,size_t len);
static void send_ook(const char *what,uint32_t freq_hz,const int32_t *pulse,int edges,
                     int dbm,char *result,size_t len);
static void send_fsk_raw(const char *what,uint32_t freq_hz,uint32_t deviation_hz,
                         const int32_t *pulse,int edges,int dbm,char *result,size_t len);
static void replay_ook(const char *what,uint32_t hz,const int32_t *edges,int n,
                       int dbm,char *result,size_t len);
static void file_fsk(uint32_t hz,uint32_t baud,uint32_t dev,const int32_t *edges,
                     int n,int dbm,char *result,size_t len);
/* Every replay, CC1101 or LoRa chip, passes subghz_tx_refusal here before
   either radio is touched, so a refusal reads as a reason on screen. */
static bool replay_refused(uint32_t hz,int dbm,size_t edges,uint64_t span_us,
                           char *result,size_t len)
{
    const char *why=subghz_tx_refusal(hz,dbm,edges,span_us);
    if(why)LS_SNPRINTF(t_rec_watch_runtime_replay_refused_3f_mhz, result,len,"Replay refused: %.3f MHz, %s",hz/1e6,why);
    return why!=NULL;
}
static void replay(uint32_t id,int dbm,char *result,size_t len)
{
    const rec_watch_record_t *r=NULL;
    for(int i=0;i<REC_WATCH_SLOTS;i++)
        if(s_catalog->record[i].event.id==id) r=&s_catalog->record[i];
    if(!r){LS_SNPRINTF(t_rec_watch_runtime_replay_no_capture_lu, result,len,"Replay: no capture #%lu",(unsigned long)id);return;}
    const size_t edges=r->event.edges>0?(size_t)r->event.edges:0;
    if (replay_refused(r->event.frequency,dbm,edges,
                       subghz_span_us(r->pulse,edges),result,len)) return;
    char what[16];
    snprintf(what,sizeof(what),"#%lu",(unsigned long)id);
    if (!r->event.bitrate) {
        replay_ook(what,r->event.frequency,r->pulse,r->event.edges,dbm,result,len);
        return;
    }
    if (!rec_source_can_replay((rec_source_t)r->event.source)) {
        file_fsk(r->event.frequency,r->event.bitrate,r->event.deviation_hz,
                 r->pulse,r->event.edges,dbm,result,len);
        return;
    }
    send_fsk(what,r->event.frequency,r->event.bitrate,r->event.deviation_hz,
             r->event.sync_word,r->event.preamble_bits,r->pulse,r->event.edges,
             dbm,result,len);
}

/* Rebuild the frame from edge timings and send it once on the SX1262. */
static void send_fsk(const char *what,uint32_t freq_hz,uint32_t bitrate,
                     uint32_t deviation_hz,uint32_t sync_word,
                     uint16_t preamble_bits,const int32_t *pulse,int edges,
                     int dbm,char *result,size_t len)
{
    /* A packet the decoder can prove - its sync word found and its CRC
       checking - goes out as a clean copy of itself. A receiver that acts
       on it (a CC1101 relay board) wants every bit and the CRC right. */
    if(ls_lora_chip()==LS_LORA_CHIP_LR20XX && s_replay_clean) {
        replay_stage("Decoding the capture");
        static EXT_RAM_BSS_ATTR fsk_pkt_t pkts[4];
        const int found=clean_fsk_packets(pkts,fsk_pkt_from_edges(pulse,(size_t)edges,pkts,4));
        if(found>0) {
            send_fsk_packets(what,freq_hz,deviation_hz,pkts,found,dbm,result,len);
            return;
        }
    }
    static EXT_RAM_BSS_ATTR uint8_t payload[LS_FSK_CAPTURE_BYTES];
    const size_t n=ls_fsk_payload_from_raw(pulse,(size_t)edges,
        bitrate,preamble_bits,payload,sizeof(payload));
    if(!n) {
        /* No preamble and sync in it to cut a packet from: a raw 2-FSK burst
           (the LR2021's 2-FSK RAW, an SDR's FM slicer, a burst shorter than
           its own preamble). The LR2021 sends those as they were heard. */
        if(ls_lora_chip()==LS_LORA_CHIP_LR20XX) {
            send_fsk_raw(what,freq_hz,deviation_hz,pulse,edges,dbm,result,len);
            return;
        }
        file_fsk(freq_hz,bitrate,deviation_hz,pulse,edges,dbm,result,len);
        return;
    }

    const int64_t deadline=esp_timer_get_time()+1000000;
    while(!ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!ls_mesh_radio_held()) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_replay_mesh_would_not, result, len, "Replay: mesh would not release the radio");
        return;
    }
    ls_fsk_cfg_t cfg={0};
    cfg.freq_hz=freq_hz;
    cfg.bitrate=bitrate;
    cfg.deviation_hz=deviation_hz;
    cfg.bandwidth_hz=ls_lora_fsk_bw_snap(cfg.bitrate+2u*cfg.deviation_hz);
    cfg.sync_word=sync_word;
    cfg.preamble_bits=preamble_bits;
    cfg.payload_bytes=(uint8_t)n;
    cfg.power_dbm=(int8_t)dbm;
    replay_stage("Sending the packet");
    esp_err_t err=ls_lora_fsk_begin(&cfg);
    if(err==ESP_OK) {
        err=ls_lora_fsk_send(payload,n);
        if(err==ESP_OK) {
            air_packet(true,freq_hz,dbm,bitrate,deviation_hz,preamble_bits?preamble_bits:32u,
                       sync_word,32,payload,n,false,false,1,1);
            const int64_t end=esp_timer_get_time()+2000000;
            while(!ls_lora_send_done() && esp_timer_get_time()<end)
                vTaskDelay(pdMS_TO_TICKS(5));
            if(!ls_lora_send_done())err=ESP_ERR_TIMEOUT;
        }
        const esp_err_t ended=ls_lora_fsk_end();
        if(err==ESP_OK)err=ended;
    }
    ls_mesh_radio_hold(false);
    if(err==ESP_OK) LS_SNPRINTF(t_rec_watch_runtime_sent_s_u_bytes, result,len,"Sent %s, %u bytes at %d dBm",
        what,(unsigned)n,dbm);
    else snprintf(result,len,"%s",err==ESP_ERR_INVALID_STATE?
        "Replay: LoRa session busy; stop its receiver first":err==ESP_ERR_TIMEOUT?
        "Replay timed out; check radio connection":"Replay failed; check FSK settings and radio connection");
}


/* OOK on the LR2021. The chip sends an OOK packet of fixed-rate chips, so
   the edges become 20 us chips (50 kbps), one packet per burst: a quiet
   stretch of 4 ms or more ends a packet, and the gap is waited out between
   them, so frame repeats keep their spacing. A packet holds 2040 chips,
   about 41 ms at 20 us. Some remotes' frames are longer (58 ms measured on a
   light's) and went out in two packets with a hole in the code between them,
   which the light took for some buttons and not for others: the chips are
   made longer until the frame fits. */
#include "rec_ook_packet.h"
static esp_err_t lr_ook_edges(const int32_t *pulse,int edges)
{
    static EXT_RAM_BSS_ATTR uint8_t chips[255];
    rec_ook_packet_t packet={.chip_us=rec_ook_chip_us(pulse,(size_t)edges,sizeof(chips))};
    const uint32_t chip=packet.chip_us;
    uint32_t played=0;
    int64_t ends=0;
    /* Loading a packet takes the chip 6 to 9 ms before the carrier is up
       (measured), which came on top of every pause between two copies. */
    int64_t lead=0;
    while(packet.edge<(size_t)edges) {
        uint32_t gap_us=0;
        size_t bit=rec_ook_packet(&packet,pulse,(size_t)edges,chips,sizeof(chips),&gap_us);
        if(bit) {
            const int64_t asked=esp_timer_get_time();
            esp_err_t err=ls_lora_ook_send(chips,(bit+7)/8,1000000u/chip);
            if(err!=ESP_OK)return err;
            lead=esp_timer_get_time()-asked;
            if(lead>12000)lead=12000;
            ends=esp_timer_get_time()+(int64_t)bit*chip;
            air_segment(played,(uint32_t)bit*chip);
            played+=(uint32_t)bit*chip;
            const int64_t end=esp_timer_get_time()+1000000;
            while(!ls_lora_send_done() && esp_timer_get_time()<end) vTaskDelay(1);
            if(!ls_lora_send_done())return ESP_ERR_TIMEOUT;
        } else ends=esp_timer_get_time();
        if(gap_us) {
            played+=gap_us;
            const int64_t until=ends+gap_us-lead;      /* from the last chip, not from when it was noticed */
            while(esp_timer_get_time()+1000<until) vTaskDelay(1);
            while(esp_timer_get_time()<until) { }
        }
    }
    return ESP_OK;
}
static void send_ook(const char *what,uint32_t freq_hz,const int32_t *pulse,int edges,
                     int dbm,char *result,size_t len)
{
    const int64_t deadline=esp_timer_get_time()+1000000;
    while(!ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!ls_mesh_radio_held()) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_replay_mesh_would_not, result, len, "Replay: mesh would not release the radio");
        return;
    }
    /* The FSK session only places the frequency and the power; the burst
       itself goes out as OOK. */
    ls_fsk_cfg_t cfg={0};
    cfg.freq_hz=freq_hz;
    cfg.bitrate=50000;
    cfg.deviation_hz=25000;
    cfg.bandwidth_hz=ls_lora_fsk_bw_snap(100000);
    cfg.sync_word=0x2DD4;
    cfg.preamble_bits=16;
    cfg.payload_bytes=8;
    cfg.power_dbm=(int8_t)dbm;
    replay_stage("Sending OOK");
    esp_err_t err=ls_lora_fsk_begin(&cfg);
    if(err==ESP_OK) {
        air_edges(true,REC_AIR_OOK,freq_hz,dbm,0,pulse,edges,0);
        err=lr_ook_edges(pulse,edges);
        const esp_err_t ended=ls_lora_fsk_end();
        if(err==ESP_OK)err=ended;
    }
    ls_mesh_radio_hold(false);
    if(err==ESP_OK) LS_SNPRINTF(t_rec_watch_runtime_sent_s_once_on, result,len,"Sent %s once on LR2021 OOK at %d dBm",what,dbm);
    else snprintf(result,len,"%s",err==ESP_ERR_INVALID_STATE?
        "Replay: LoRa session busy; stop its receiver first":err==ESP_ERR_TIMEOUT?
        "Replay timed out; check radio connection":"Replay on LR2021 failed");
}

/* Keep only the packets the decoder proved: a CRC that checks. Returns how
   many are left, in order, at the front. */
static int clean_fsk_packets(fsk_pkt_t *pkt,int found)
{
    int n=0;
    for(int i=0;i<found;i++)
        if(pkt[i].crc_kind!=FSK_CRC_NONE && pkt[i].len && (pkt[i].baud_std || pkt[i].baud))
            pkt[n++]=pkt[i];
    return n;
}
/* 2-FSK packets sent as new on the LR2021, one session each: the rate the
   preamble measured, the capture's deviation, the sync word as sent (twice
   if it was, D391 D391 as a CC1101 does), then the bytes as they were on
   the air - length byte, payload and the CRC as sent, PN9-whitened again
   if they were - behind a preamble at least as long as the one heard and
   never under 32 bits. The part's own CRC and whitening are off, so
   nothing is added. Inverted tones are sent inverted. */
static void send_fsk_packets(const char *what,uint32_t freq_hz,uint32_t deviation_hz,
                             const fsk_pkt_t *pkt,int n,int dbm,char *result,size_t len)
{
    if(deviation_hz<600 || deviation_hz>100000)deviation_hz=20000;
    const int64_t deadline=esp_timer_get_time()+1000000;
    while(!ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!ls_mesh_radio_held()) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_replay_mesh_would_not, result, len, "Replay: mesh would not release the radio");
        return;
    }
    esp_err_t err=ESP_OK;
    int sent=0;
    uint32_t baud=0;
    for(int i=0;i<n && err==ESP_OK;i++) {
        const fsk_pkt_t *p=&pkt[i];
        uint8_t body[FSK_PKT_MAX_BYTES+2];
        uint32_t sync;uint8_t sync_bits;
        const size_t nb=air_pkt_body(p,body,&sync,&sync_bits);
        baud=p->baud_std?p->baud_std:p->baud;
        char stage[48];
        snprintf(stage,sizeof(stage),"Sending clean packet %d of %d",i+1,n);
        replay_stage(stage);
        unsigned pre=p->preamble_bits>32?((unsigned)p->preamble_bits+7u)/8u*8u:32u;
        if(pre>256)pre=256;
        ls_fsk_cfg_t cfg={0};
        cfg.freq_hz=freq_hz;
        cfg.bitrate=baud;
        cfg.deviation_hz=deviation_hz;
        cfg.bandwidth_hz=ls_lora_fsk_bw_snap(baud+2u*deviation_hz);
        cfg.sync_word=sync;
        cfg.sync_bits=sync_bits;
        cfg.preamble_bits=(uint16_t)pre;
        cfg.payload_bytes=(uint8_t)nb;
        cfg.power_dbm=(int8_t)dbm;
        err=ls_lora_fsk_begin(&cfg);
        if(err!=ESP_OK)break;
        err=ls_lora_fsk_send(body,nb);
        if(err==ESP_OK) {
            air_packet(true,freq_hz,dbm,baud,deviation_hz,pre,sync,sync_bits,body,nb,
                       p->crc_kind!=FSK_CRC_NONE,p->length_byte,(unsigned)i+1,(unsigned)n);
            /* The packet's own airtime, and a second to spare. */
            const uint64_t air_us=((uint64_t)pre+sync_bits+8u*nb)*1000000u/(baud?baud:1);
            const int64_t end=esp_timer_get_time()+(int64_t)air_us+1000000;
            while(!ls_lora_send_done() && esp_timer_get_time()<end) vTaskDelay(pdMS_TO_TICKS(2));
            if(!ls_lora_send_done())err=ESP_ERR_TIMEOUT;
            else sent++;
        }
        const esp_err_t ended=ls_lora_fsk_end();
        if(err==ESP_OK)err=ended;
        if(err==ESP_OK && i+1<n)vTaskDelay(pdMS_TO_TICKS(10));
    }
    ls_mesh_radio_hold(false);
    if(err==ESP_OK) {
        char d[48];
        fsk_pkt_describe_short(&pkt[0],d,sizeof(d));
        snprintf(result,len,"Sent %s: %d clean 2-FSK packet%s, %lu bd %.1f kHz dev, %s at %d dBm",
                 what,sent,sent==1?"":"s",(unsigned long)baud,deviation_hz/1000.0,d,dbm);
    } else snprintf(result,len,"%s",err==ESP_ERR_INVALID_STATE?
        "Replay: LoRa session busy; stop its receiver first":err==ESP_ERR_TIMEOUT?
        "Replay timed out; check radio connection":err==ESP_ERR_INVALID_ARG?
        "Replay: packet settings refused by the LR2021":"Replay of the packet on LR2021 failed");
}

/* 2-FSK as it was heard, on the LR2021: the edges become 20 us chips, as
   for OOK (rec_ook_packet), and each chip keys a tone rather than the
   carrier - high the upper tone, low the lower - at the deviation the
   capture measured. The packet engine needs a preamble and a sync word of
   at least 8 bits each; both are kept to that, 320 us of lead-in before
   each packet. A quiet stretch of 4 ms or more is waited out with the
   transmitter off, so frame repeats keep their spacing; a burst longer than
   one packet (2040 chips, about 41 ms) runs on into the next. */
#define FSK_RAW_CHIP_BPS 50000u
static void send_fsk_raw(const char *what,uint32_t freq_hz,uint32_t deviation_hz,
                         const int32_t *pulse,int edges,int dbm,char *result,size_t len)
{
    if(deviation_hz<600 || deviation_hz>100000)deviation_hz=25000;
    const int64_t deadline=esp_timer_get_time()+1000000;
    while(!ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!ls_mesh_radio_held()) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_replay_mesh_would_not, result, len, "Replay: mesh would not release the radio");
        return;
    }
    ls_fsk_cfg_t cfg={0};
    cfg.freq_hz=freq_hz;
    cfg.bitrate=FSK_RAW_CHIP_BPS;
    cfg.deviation_hz=deviation_hz;
    cfg.bandwidth_hz=ls_lora_fsk_bw_snap(FSK_RAW_CHIP_BPS+2u*deviation_hz);
    cfg.sync_word=0x00;
    cfg.sync_bits=8;
    cfg.preamble_bits=8;
    cfg.payload_bytes=255;
    cfg.power_dbm=(int8_t)dbm;
    replay_stage("Sending raw 2-FSK");
    esp_err_t err=ls_lora_fsk_begin(&cfg);
    unsigned packets=0;
    if(err==ESP_OK) {
        air_edges(true,REC_AIR_FSK,freq_hz,dbm,deviation_hz,pulse,edges,0);
        static EXT_RAM_BSS_ATTR uint8_t chips[255];
        rec_ook_packet_t packet={0};
        uint32_t played=0;
        while(err==ESP_OK && packet.edge<(size_t)edges) {
            uint32_t gap_us=0;
            const size_t bit=rec_ook_packet(&packet,pulse,(size_t)edges,chips,sizeof(chips),&gap_us);
            if(bit) {
                err=ls_lora_fsk_send(chips,(bit+7)/8);
                if(err!=ESP_OK)break;
                air_segment(played,(uint32_t)bit*20u);
                played+=(uint32_t)bit*20u;
                packets++;
                const int64_t end=esp_timer_get_time()+1000000;
                while(!ls_lora_send_done() && esp_timer_get_time()<end) vTaskDelay(1);
                if(!ls_lora_send_done()){err=ESP_ERR_TIMEOUT;break;}
            }
            if(gap_us) {
                played+=gap_us;
                const int64_t until=esp_timer_get_time()+gap_us;
                while(esp_timer_get_time()+1000<until) vTaskDelay(1);
                while(esp_timer_get_time()<until) { }
            }
        }
        const esp_err_t ended=ls_lora_fsk_end();
        if(err==ESP_OK)err=ended;
    }
    ls_mesh_radio_hold(false);
    if(err==ESP_OK)
        snprintf(result,len,"Sent %s once on LR2021 2-FSK raw, %.1f kHz dev, %u packet%s at %d dBm",
                 what,deviation_hz/1000.0,packets,packets==1?"":"s",dbm);
    else snprintf(result,len,"%s",err==ESP_ERR_INVALID_STATE?
        "Replay: LoRa session busy; stop its receiver first":err==ESP_ERR_TIMEOUT?
        "Replay timed out; check radio connection":err==ESP_ERR_INVALID_ARG?
        "Replay: 2-FSK raw settings refused by the LR2021":"Replay 2-FSK raw on LR2021 failed");
}

/* Use the file's original symbol clock. The LR2021 packet engine needs
   eight preamble and eight sync bits even when the payload is RAW. */
static void file_fsk(uint32_t hz,uint32_t baud,uint32_t dev,const int32_t *edges,
                     int n,int dbm,char *result,size_t len)
{
    if (baud < 600 || baud > 2000000 || dev < 600 || dev > 200000) {
        snprintf(result,len,"2-FSK rate or deviation outside modem range");
        return;
    }
    static EXT_RAM_BSS_ATTR uint8_t bits[255];
    const bool lr=ls_lora_chip()==LS_LORA_CHIP_LR20XX;
    ls_fsk_cfg_t cfg={.freq_hz=hz,.bitrate=baud,.deviation_hz=dev,
        .bandwidth_hz=ls_lora_fsk_bw_snap(baud+2u*dev),.payload_bytes=255,
        .power_dbm=dbm,.raw_fsk_tx=!lr,.preamble_bits=8,.sync_bits=8};
    const int64_t deadline=esp_timer_get_time()+1000000;
    while (!ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline) vTaskDelay(1);
    esp_err_t e=ls_mesh_radio_held()?ls_lora_fsk_begin(&cfg):ESP_ERR_INVALID_STATE;
    unsigned sent=0;
    if (e==ESP_OK) {
        int at=0;
        uint32_t run=0,played=0;
        replay_stage("Sending raw 2-FSK");
        air_edges(true,REC_AIR_FSK,hz,dbm,dev,edges,n,0);
        while (at<n && e==ESP_OK) {
            unsigned used=0;
            memset(bits,0,sizeof(bits));
            while (used<sizeof(bits)*8 && at<n) {
                int32_t us=edges[at];
                if (!run) {
                    run=(uint32_t)(((us<0?-(int64_t)us:us)*baud+500000)/1000000);
                    if (!run) run=1;
                }
                unsigned take=sizeof(bits)*8-used;
                if (take>run) take=run;
                if (us>0) for (unsigned j=0;j<take;j++)
                    bits[(used+j)/8]|=(uint8_t)(0x80u>>((used+j)%8));
                used+=take;
                run-=take;
                if (!run) at++;
            }
            e=ls_lora_fsk_send(bits,(used+7)/8);
            if (e!=ESP_OK) break;
            const uint32_t active=(uint32_t)((uint64_t)used*1000000/baud);
            air_segment(played,active);
            played+=active;
            const int64_t end=esp_timer_get_time()+500000+active;
            while (!ls_lora_send_done()) {
                if (esp_timer_get_time()>=end) {e=ESP_ERR_TIMEOUT;break;}
                vTaskDelay(1);
            }
            if (e==ESP_OK) sent++;
        }
        const esp_err_t ended=ls_lora_fsk_end();
        if (e==ESP_OK) e=ended;
    }
    ls_mesh_radio_hold(false);
    if (e==ESP_OK) snprintf(result,len,"Sent 2-FSK at %lu baud, %lu Hz deviation",
                           (unsigned long)baud,(unsigned long)dev);
    else snprintf(result,len,"2-FSK send ended after %u blocks (%s)",sent,esp_err_to_name(e));
}

static void replay_ook(const char *what,uint32_t hz,const int32_t *edges,int n,
                       int dbm,char *result,size_t len)
{
    ls_mixrf_status_t mix;
    ls_mixrf_snapshot(&mix);
    if (mix.cc) {
        bool ok=ls_mixrf_replay(hz,edges,n,dbm);
        if(ok)air_edges(true,REC_AIR_OOK,hz,dbm,0,edges,n,-1);
        snprintf(result,len,ok?"Sent %s on CC1101":"Replay: CC1101 busy or failed",what);
        return;
    }
#if CONFIG_LS_LAP_HACKRF_TX
    if (rec_source_radio(rec_watch_source())==LS_RSEL_SDR_HACKRF) {
        /* The existing HackRF USB TX guard accepts one bounded IQ transfer.
           At 2 MSPS that holds up to 16 ms. Keep the envelope off DC. */
        uint64_t us=subghz_span_us(edges,n);
        if (hz<1500000u || us>16383) {snprintf(result,len,"HackRF RAW limit is 16 ms");return;}
        static EXT_RAM_BSS_ATTR int8_t iq[65532];
        size_t k=0;
        for (int i=0;i<n;i++) {
            unsigned samples=2u*(edges[i]>0?edges[i]:-edges[i]);
            for (unsigned j=0;j<samples;j++,k++) {
                static const int8_t wave[4]={64,0,-64,0};
                iq[2*k]=edges[i]>0?wave[k&3u]:0;
                iq[2*k+1]=edges[i]>0?wave[(k+3)&3u]:0;
            }
        }
        /* BENCH uses the socket's -9 dBm step. HackRF's minimum is 0 dBm. */
        const int power=dbm<0?0:dbm;
        int status=ls_hackrf_tx_start_bits(hz-500000u,2000000,0,false,power,iq,k*2);
        if(!status) {
            air_edges(true,REC_AIR_OOK,hz,power,0,edges,n,esp_timer_get_time());
            do {vTaskDelay(1);status=ls_hackrf_tx_poll();} while (!status);
        }
        if (status==1) snprintf(result,len,"Sent %s on HackRF",what);
        else snprintf(result,len,"HackRF send failed (%d)",status);
        return;
    }
#endif
    if (ls_lora_chip()==LS_LORA_CHIP_LR20XX) {
        send_ook(what,hz,edges,n,dbm,result,len);
        return;
    }
    const int64_t deadline=esp_timer_get_time()+1000000;
    while (!ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline) vTaskDelay(1);
    esp_err_t e=ESP_ERR_INVALID_STATE;
    if (ls_mesh_radio_held()) {
        replay_stage("Sending OOK");
        air_edges(true,REC_AIR_OOK,hz,dbm,0,edges,n,esp_timer_get_time());
        e=ls_lora_ook_edges(hz,dbm,edges,n);
    }
    ls_mesh_radio_hold(false);
    if (e==ESP_OK) snprintf(result,len,"Sent %s on SX1262 OOK",what);
    else snprintf(result,len,"OOK send failed (%s)",esp_err_to_name(e));
}

typedef struct {
    const char *path; subghz_file_t *f; int32_t *edges; int cap; char *line; size_t line_len; bool ok;
} replay_load_t;

void rec_watch_set_expander(rec_expand_fn fn) { s_expand=fn; }

static esp_err_t replay_load_job(void *ctx)
{
    replay_load_t *j=ctx;
    j->ok=subghz_file_load(j->path,j->f,j->edges,j->cap,j->line,j->line_len);
    if(j->ok && s_expand && !j->f->edges_total && !j->f->iq_bytes)
        (void)s_expand(j->path,j->f,j->edges,j->cap,j->line,j->line_len);
    return ESP_OK;
}

static bool replay_load(const char *path,subghz_file_t *f,int32_t *edges,int cap,char *line,size_t line_len)
{
    replay_load_t j={path,f,edges,cap,line,line_len,false};
    if(rec_path_on_card(path))return replay_load_job(&j)==ESP_OK && j.ok;
    return ls_nvs_run(replay_load_job,&j,0)==ESP_OK && j.ok;
}

static void replay_file(const char *path,int dbm,char *result,size_t len)
{
    replay_stage("Reading the file");
    static EXT_RAM_BSS_ATTR int32_t edges[LS_TX_UNLOCKED_BUILD?65536:REC_WATCH_EDGES];
    static EXT_RAM_BSS_ATTR char line[SUBGHZ_FILE_LINE_BYTES];
    static EXT_RAM_BSS_ATTR subghz_file_t f;
    if (!replay_load(path,&f,edges,sizeof(edges)/sizeof(edges[0]),line,sizeof(line))) {
        LS_SNPUTS(t_rec_watch_runtime_replay_not_a_readable, result,len,"Replay: not a readable .sub file");
        return;
    }
    if (!strcmp(f.protocol,"LR2021_IQ")) {iq_replay(path,dbm,result,len);return;}
    if (replay_refused(f.freq_hz,dbm,f.edges_total,f.span_us,result,len)) return;
    ls_mixrf_status_t mix;
    ls_mixrf_snapshot(&mix);
    if (mix.cc && subghz_file_is_cc_fsk(&f)) {
        bool ok=ls_mixrf_replay_fsk(f.freq_hz,edges,f.edges,dbm,&f.cc_fsk);
        if(ok) {
            uint32_t baud,dev;
            subghz_file_fsk_params(&f,&baud,&dev);
            air_edges(true,REC_AIR_FSK,f.freq_hz,dbm,dev,edges,f.edges,-1);
        }
        snprintf(result,len,"%s",ok?"Sent FSK file once on CC1101":"Replay: CC1101 busy or failed");
    } else if (subghz_file_is_ook(&f)) {
        const char *name=strrchr(path,'/');
        replay_ook(name?name+1:path,f.freq_hz,edges,f.edges,dbm,result,len);
    } else if (subghz_file_is_fsk(&f)) {
        uint32_t baud,dev;
        subghz_file_fsk_params(&f,&baud,&dev);
        file_fsk(f.freq_hz,baud,dev,edges,f.edges,dbm,result,len);
    } else {
        LS_SNPUTS(t_rec_watch_runtime_replay_incomplete_or_unsupported, result,len,"Replay: incomplete or unsupported RAW/modulation");
    }
}

bool rec_watch_request_replay_file(const char *path,int dbm)
{
    if(!path || !path[0] || strlen(path)>=sizeof(s_replay_path) || dbm<-10 || dbm>22)
        return false;
    if(!rec_watch_start()) {
        portENTER_CRITICAL(&s_lock);
        snprintf(s_fsk_error,sizeof(s_fsk_error),"%s",s_starting?
            "Recorder loading; retry when ready":"Replay worker allocation failed; retry later");
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    bool ok=s_status.ready && !s_watch_waiting && !s_iq_busy && !s_replay_busy && !s_replay_path[0] && !s_replay_id && !s_status.enabled && !s_scan_busy && !s_scan_min && !s_learn_busy && !s_learn_secs;
    if(ok){memcpy(s_replay_path,path,strlen(path)+1);s_replay_dbm=dbm;
        snprintf(s_replay_result,sizeof(s_replay_result),"Replay queued");
        snprintf(s_status.export_status,sizeof(s_status.export_status),"Replay queued");}
    if(!ok)snprintf(s_fsk_error,sizeof(s_fsk_error),"%s",
        !s_status.ready?"Recorder loading; retry when ready":
        s_status.enabled?"Stop WATCH before replay":s_scan_busy?"Stop SCAN before replay":
        s_learn_busy?"Stop LEARN before replay":"Wait for the current radio operation");
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}
const char *rec_watch_last_result(void){ return s_status.export_status; }

bool rec_watch_request_scan(uint32_t min_hz,uint32_t max_hz,uint32_t seconds,
                            int bins)
{
    /* 150-960 MHz, or as far as the part says it sweeps: the LR2021's two
       inputs reach 1100 MHz and 1500-2500 MHz. */
    if(max_hz<=min_hz || (rec_scan_w16()?max_hz-min_hz<W16_SPEC_MIN_HZ || max_hz-min_hz>W16_SPEC_MAX_HZ:
                                       !ls_lora_rx_range_ok(ls_lora_caps(),min_hz,max_hz)))return false;
    /* 0 means run until stopped. */
    if(seconds>180)return false;
    if(bins<4 || bins>REC_SCAN_BINS)bins=REC_SCAN_BINS;
    portENTER_CRITICAL(&s_lock);
    bool ok=s_status.ready && !s_scan_busy && !s_learn_busy && !s_watch_waiting && !s_status.enabled && !s_iq_busy && !s_replay_busy && !s_replay_id && !s_replay_path[0];
    if(ok){s_scan_stop_req=false;s_catch_armed=false;s_scan_busy=true;
        s_scan_source=s_source;s_scan_min=min_hz;s_scan_max=max_hz;s_scan_secs=seconds;s_scan_bins=bins;}
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}
bool rec_watch_scan_busy(void){ return s_scan_busy; }
int rec_watch_scan_result(rec_scan_bin_t *out,int max)
{
    if(!out || max<=0)return s_scan_n;
    int n=s_scan_n<max?s_scan_n:max;
    for(int i=0;i<n;i++)out[i]=s_scan[i];
    return n;
}
float rec_watch_scan_floor(void){ return s_scan_floor; }

/* Sweep, and keep what each bin heard at its loudest.

   One pass takes about 200 ms and a button press lasts 60, so a single sweep
   answers "was it transmitting exactly then" - which is almost never the
   question. Repeating for the whole window and keeping per-bin peaks answers
   "did anything speak here while I was listening", which is. */
static void scan_band(uint32_t min_hz,uint32_t max_hz,uint32_t secs,int nb,char *result,size_t len)
{
    s_scan_n=0;
    stage("Taking the radio",0);
    const bool w16=rec_scan_w16();
    uint32_t w16_serial=0;
    const int64_t deadline=esp_timer_get_time()+1000000;
    while(!w16 && !s_scan_stop_req && !ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(s_scan_stop_req) {
        ls_mesh_radio_hold(false);
        snprintf(result,len,"%s stopped",s_scan_busy?"Scan":"Learn");
        return;
    }
    if(!w16 && !ls_mesh_radio_held()) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_scan_mesh_would_not, result, len, "Scan: mesh would not release the radio");
        return;
    }
    if(!w16 && ls_lora_scan_begin(min_hz,max_hz)!=ESP_OK) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_scan_the_receiver_refused, result, len, "Scan: the receiver refused that range");
        return;
    }
    static EXT_RAM_BSS_ATTR float peak[REC_SCAN_BINS];
    static EXT_RAM_BSS_ATTR float row[REC_SCAN_BINS];
    for(int i=0;i<nb;i++)peak[i]=-200.0f;
    const int64_t start=esp_timer_get_time();
    /* Zero means keep going until stopped. Capped anyway, because a sweep
       holds the radio the mesh needs and an instrument left running by
       accident should not take the node down for the rest of the day. */
    const int64_t end=start+(int64_t)(secs?secs:180)*1000000;
    int passes=0;
    s_scan_hits=0;
    s_scan_events=0;
    memset(s_scan_above,0,sizeof(s_scan_above));
    s_scan_n=0;
    /* The live spectrum is per sweep too. Left set, it means "a pass
       has already been drawn", so the first pass of the NEXT sweep
       blends its readings into the previous band's instead of snapping
       to them - and a peak hold that decays 0.8 dB a pass keeps a
       marker from a band nobody is looking at any more for a minute. */
    s_scan_live_n=0;
    /* Each frequency's own floor, learned from the first passes. */
    static EXT_RAM_BSS_ATTR ls_floor_t floor;
    ls_floor_init(&floor,&LS_FLOOR_SWEEP);
    /* ls_lora_scan_pass, not ls_lora_scan_sweep.

       Sweep takes every look for every bin before it returns, which on this
       task - pinned to core 0 - starves that core's idle task for seconds at
       a time and the task watchdog kills the firmware. Pass does a bounded
       batch with a 20 ms budget and comes back, so there is somewhere to
       yield from and somewhere to report progress from. Both of those were
       the same bug: it looked frozen because it was, right up until it was
       killed for it. */
    while(esp_timer_get_time()<end && !s_scan_stop_req) {
        bool row_done=false;
        const int got=w16?rec_scan_w16_pass(min_hz,max_hz,&w16_serial,row,nb,&row_done):ls_lora_scan_pass(row,nb,&row_done);
        if(got<=0)break;
        if(row_done) {
            for(int i=0;i<nb;i++) if(row[i]>peak[i]) peak[i]=row[i];
            passes++;

            /* Every bin against ITS OWN floor (ls_floor.h), not the pass's
               25th percentile. A floor shaped by the front end, its
               calibration steps or a steady emitter nearby is learned as the
               floor; a hit is a bin over its floor by the gate, ending only
               once it falls back under it with hysteresis. With one floor
               for the whole band, 919-928 MHz on the SX1262 board stood
               40-77 dB over it every pass and was "detected" 450 times in
               25 s with nothing transmitting (2026-11-12). */
            const int rising=ls_floor_update(&floor,row,nb,rec_watch_scan_threshold());
            const float lo=ls_floor_median_base(&floor);
            const float spread=ls_floor_median_spread(&floor);
            /* The floor gets ballistics too, or the whole display shifts
               under the columns every pass; so does the noise spread. */
            if(s_scan_live_n) {
                s_scan_live_floor += (lo-s_scan_live_floor)*0.25f;
                s_scan_live_spread += (spread-s_scan_live_spread)*0.25f;
            } else {
                s_scan_live_floor = lo;
                s_scan_live_spread = spread;
            }

            for(int i=0;i<nb;i++) {
                const float fl=ls_floor_base(&floor,i);
                const float attack=rec_scan_attack_level(fl,s_scan_live_spread);
                s_scan_live[i].hz=ls_lora_scan_bin_hz(min_hz,max_hz,nb,i);
                s_scan_live[i].floor=fl;
                if(!s_scan_live_n) { s_scan_live[i].dbm=row[i]; s_scan_live[i].hold=row[i]; continue; }
                /* Instant attack for a signal, an even follow for noise:
                   rec_scan_live.h says why. */
                s_scan_live[i].dbm = rec_scan_follow(s_scan_live[i].dbm,row[i],attack);
                /* And a peak that falls about a dB a pass, so a burst that
                   landed between looks at this bin still leaves a mark. */
                if(row[i] > s_scan_live[i].hold && row[i] >= attack) s_scan_live[i].hold = row[i];
                else s_scan_live[i].hold -= 0.8f;
                if(s_scan_live[i].hold < s_scan_live[i].dbm)
                    s_scan_live[i].hold = s_scan_live[i].dbm;
            }
            s_scan_live_n=nb;

            /* Against the RAW reading, not the smoothed one. Ballistics
               exist so a person can read the display; letting them decide
               what counts as a detection would mean the release curve, not
               the receiver, chose what got recorded. */
            int fresh_hits=0; uint32_t fresh_hz=0; float fresh_dbm=-200.0f;
            uint32_t rise_hz=0; float rise_dbm=-200.0f;
            for(int i=0;i<nb;i++) {
                const bool above=ls_floor_hit(&floor,i);
                if(above && !s_scan_above[i] && row[i]>rise_dbm){rise_dbm=row[i];rise_hz=s_scan_live[i].hz;}
                s_scan_above[i]=above;
                if(!above) continue;
                const uint32_t hz=s_scan_live[i].hz;
                int at=-1;
                for(int j=0;j<s_scan_n;j++) if(s_scan[j].hz==hz){at=j;break;}
                const int64_t now_us=esp_timer_get_time();
                if(at>=0) {
                    if(row[i]>s_scan[at].dbm) s_scan[at].dbm=row[i];
                    s_scan[at].floor=ls_floor_base(&floor,i);
                    if(s_scan[at].seen<UINT32_MAX) s_scan[at].seen++;
                    s_scan[at].last_us=now_us;
                }
                else if(s_scan_n<REC_SCAN_BINS) {
                    s_scan[s_scan_n].hz=hz; s_scan[s_scan_n].dbm=row[i];
                    s_scan[s_scan_n].floor=ls_floor_base(&floor,i);
                    s_scan[s_scan_n].seen=1;
                    s_scan[s_scan_n].first_us=s_scan[s_scan_n].last_us=now_us;
                    s_scan_n++; s_scan_hits++;
                    if(row[i]>fresh_dbm){fresh_dbm=row[i];fresh_hz=hz;}
                    fresh_hits++;
                }
            }
            /* Once per pass, for the strongest new thing in it. A buzz per
               bin would fire thirty-two times for one transmitter. */
            /* Once per pass, for the strongest burst that started in it -
               a new frequency or a known one speaking again. Buzzing only
               for new frequencies made the second press of the same remote
               silent. */
            if(rising && rise_hz) {
                s_scan_events+=rising;
                s_last_hit=rise_hz;
                const rec_scan_on_hit_t mode=rec_watch_scan_on_hit_get();
                /* A floor on the spacing, whatever the threshold is set to.
                   A threshold below the noise makes every pass a detection,
                   and a limit here keeps a bad setting from shaking the
                   device across the bench. 600 ms still separates two
                   presses of a remote. */
                static int64_t last_alert;
                const int64_t now_alert=esp_timer_get_time();
                const bool may_alert=now_alert-last_alert>600000;
                if(mode!=REC_SCAN_ON_HIT_NOTHING && may_alert) {
                    last_alert=now_alert;
                    ls_haptic_play(LS_HAPTIC_ALERT);
                    char peer[17];
                    portENTER_CRITICAL(&s_lock);
                    bool alerts=s_status.alerts;
                    memcpy(peer,s_status.peer,sizeof(peer));
                    portEXIT_CRITICAL(&s_lock);
                    /* A message only for a frequency not heard before this
                       sweep; a buzz for every burst is fine, a DM is not. */
                    if(alerts && peer[0] && fresh_hits) {
                        char text[80];
                        LS_SNPRINTF(t_rec_watch_runtime_subghz_4f_mhz_at, text,sizeof(text),"SubGHz: %.4f MHz at %.0f dBm",
                                 fresh_hz/1e6,(double)fresh_dbm);
                        rec_watch_notify(peer,text);
                    }
                }
                /* And the hand-off: stop looking around, point at it, and
                   let the receiver try to make a capture out of it. */
                if(mode==REC_SCAN_ON_HIT_CATCH) {
                    rec_watch_scan_catch(rise_hz);
                }
            }
        }
        const int64_t now=esp_timer_get_time();
        char what[40];
        if(!ls_floor_ready(&floor)) snprintf(what,sizeof(what),"Learning the floor, pass %d",passes);
        else snprintf(what,sizeof(what),"%d pass%s, %d found",passes,passes==1?"":"es",s_scan_hits);
        /* Elapsed rather than a fraction of a deadline: this runs until it is
           stopped, so there is no fraction to be a fraction of. */
        stage(what,(int)(((now-start)/1000000)%100));
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if(w16)rec_scan_w16_end(); else ls_lora_scan_end();
    stage("",0);
    if(!w16)ls_mesh_radio_hold(false);

    if(!passes) {
        snprintf(result,len,"%s",s_scan_stop_req?"Scan stopped":"Scan: no sweep completed");
        return;
    }
    /* The sweep's floor, for a readout that wants one number: the median of
       the bins' own. Each detection carries its bin's floor as well. */
    s_scan_floor=ls_floor_median_base(&floor);

    /* Strongest first, so the list opens on the thing worth looking at. */
    for(int i=1;i<s_scan_n;i++) {
        rec_scan_bin_t k=s_scan[i]; int j=i-1;
        while(j>=0 && s_scan[j].dbm<k.dbm){s_scan[j+1]=s_scan[j];j--;}
        s_scan[j+1]=k;
    }
    if(s_scan_stop_req && !s_catch_armed) {
        LS_SNPRINTF(t_rec_watch_runtime_scan_stopped_d_found, result,len,"Scan stopped: %d found",s_scan_n);return;
    }
    if(s_scan_n) LS_SNPRINTF(t_rec_watch_runtime_scan_d_pass_s, result,len,"Scan: %d pass%s, %d found, strongest %.0f dBm",
        passes,passes==1?"":"es",s_scan_n,(double)s_scan[0].dbm);
    else LS_SNPRINTF(fmt_rec_watch_runtime_scan_pass_nothing_crossed, result,len,"Scan: %d pass%s, nothing crossed %.0f dB over the floor",
        passes,passes==1?"":"es",(double)rec_watch_scan_threshold());
}

bool rec_watch_request_learn(uint32_t seconds)
{
    if(seconds<5 || seconds>90)return false;
    portENTER_CRITICAL(&s_lock);
    bool ok=s_status.ready && !s_scan_busy && !s_learn_busy && !s_watch_waiting && !s_status.enabled && !s_iq_busy && !s_replay_busy && !s_replay_id && !s_replay_path[0];
    if(ok){s_scan_stop_req=false;s_catch_armed=false;s_learn_busy=true;s_learn_rewatch=false;
        s_learn_secs=seconds;s_learn_hz=rec_get_freq();}
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}
bool rec_watch_learn_busy(void){ return s_learn_busy; }
bool rec_watch_learn_rewatch(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool ok=s_learn_busy;
    if(ok)s_learn_rewatch=true;
    portEXIT_CRITICAL(&s_lock);
    return ok;
}
bool rec_watch_learn_result(rec_learn_t *out)
{
    if(!out)return false;
    *out=s_learn;
    return s_learn.valid;
}
bool rec_watch_learn_apply(void)
{
    if(!s_learn.valid)return false;
    rec_fsk_mod_t m; rec_watch_fsk_get(&m);
    m.bitrate=s_learn.bitrate;
    m.deviation_hz=s_learn.deviation_hz;
    m.sync_word=s_learn.sync_word;
    if(s_learn.preamble_bits)m.preamble_bits=s_learn.preamble_bits;
    if(!rec_watch_fsk_set(&m))return false;
    fsk_length_learned(&s_learn);
    return true;
}

/* The two tones, and how far apart they are.

   This is the only one of the three answers that is a measurement. A 2-FSK
   carrier sits as two humps either side of centre, so a fine sweep finds
   them without demodulating anything - which matters, because the
   demodulator cannot be configured until the deviation is roughly right.
   Returns 0 when it cannot see two. */
static uint32_t measure_deviation(uint32_t centre,uint32_t secs)
{
    const uint32_t span=120000u;
    if(centre<span || ls_lora_scan_begin(centre-span/2,centre+span/2)!=ESP_OK)
        return 0;
    static EXT_RAM_BSS_ATTR float peak[REC_SCAN_BINS],row[REC_SCAN_BINS];
    for(int i=0;i<REC_SCAN_BINS;i++)peak[i]=-200.0f;
    const int64_t start=esp_timer_get_time();
    const int64_t end=start+(int64_t)secs*1000000;
    while(!s_scan_stop_req && esp_timer_get_time()<end) {
        bool row_done=false;
        const int got=ls_lora_scan_pass(row,REC_SCAN_BINS,&row_done);
        if(got<=0)break;
        if(row_done) for(int i=0;i<REC_SCAN_BINS;i++) if(row[i]>peak[i])peak[i]=row[i];
        stage("Measuring the tones",
              (int)((esp_timer_get_time()-start)*25/((int64_t)secs*1000000)));
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    ls_lora_scan_end();

    float lo=peak[0],hi=peak[0];
    for(int i=1;i<REC_SCAN_BINS;i++){if(peak[i]<lo)lo=peak[i];if(peak[i]>hi)hi=peak[i];}
    /* Nothing transmitted while we looked. */
    if(hi-lo<8.0f)return 0;
    const float gate=lo+(hi-lo)*0.5f;
    int first=-1,last=-1;
    for(int i=0;i<REC_SCAN_BINS;i++) if(peak[i]>=gate){ if(first<0)first=i; last=i; }
    if(first<0 || last<=first)return 0;
    /* Two tones means two humps with a dip between them. Without this
       test the outermost bins above the gate are measured whatever is
       under them, so one carrier two bins wide reports a deviation of
       half a bin - inside the sanity range, so it is returned as a
       measurement, and LEARN then opens a filter far too narrow to hear
       anything while telling the operator it measured the signal.
       Reporting nothing is the honest answer: the caller falls back to
       the configured deviation, which is at least one somebody chose. */
    bool valley=false;
    for(int i=first+1;i<last;i++) if(peak[i]<gate){valley=true;break;}
    if(!valley)return 0;
    const uint32_t a=ls_lora_scan_bin_hz(centre-span/2,centre+span/2,REC_SCAN_BINS,first);
    const uint32_t b=ls_lora_scan_bin_hz(centre-span/2,centre+span/2,REC_SCAN_BINS,last);
    /* Half the separation between the outer edges of the two tones. */
    const uint32_t dev=(b-a)/2;
    return (dev>=600 && dev<=200000)?dev:0;
}

#define LEARN_KEEP 6
#define LEARN_BYTES 24

/* Try a rate, and see whether the same frame comes out the same way twice.

   A wrong bit rate slices the same burst differently every time, so the
   captures disagree. The right one produces identical bytes. That is the
   whole test, and it is why this needs somebody pressing the button
   repeatedly rather than one transmission. False when the radio was never
   put on the rate, so nothing waited. */
static bool try_rate_window(uint32_t hz,uint32_t rate,uint32_t dev,int ms,
                            uint8_t (*seen)[LEARN_BYTES],int *n)
{
    ls_fsk_cfg_t cfg={0};
    cfg.freq_hz=hz;
    cfg.bitrate=rate;
    cfg.deviation_hz=dev;
    cfg.bandwidth_hz=ls_lora_fsk_bw_snap(rate+2u*dev);
    /* 0xAA repeated: eight bits of the preamble itself, which is the one
       pattern every frame is guaranteed to contain before its real sync. */
    cfg.sync_word=0xAAAAAAAAu;
    cfg.sync_bits=8;
    cfg.preamble_bits=16;
    cfg.payload_bytes=LEARN_BYTES;
    if(s_scan_stop_req || ls_lora_fsk_begin(&cfg)!=ESP_OK)return false;
    const int64_t end=esp_timer_get_time()+(int64_t)ms*1000;
    while(!s_scan_stop_req && esp_timer_get_time()<end && *n<LEARN_KEEP) {
        uint8_t buf[LEARN_BYTES]; float rssi;
        const int got=ls_lora_fsk_poll(buf,sizeof(buf),&rssi);
        if(got>0){memcpy(seen[*n],buf,LEARN_BYTES);(*n)++;}
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    ls_lora_fsk_end();
    return true;
}

/* The most frames that agree among those one rate heard. */
static int rate_agreement(uint8_t (*seen)[LEARN_BYTES],int n,uint8_t *best,int *best_len)
{
    int best_count=0,best_i=0;
    for(int i=0;i<n;i++) {
        int c=0;
        for(int j=0;j<n;j++) if(!memcmp(seen[i],seen[j],LEARN_BYTES))c++;
        if(c>best_count){best_count=c;best_i=i;}
    }
    if(best_count>=2 && best){memcpy(best,seen[best_i],LEARN_BYTES);*best_len=LEARN_BYTES;}
    return n<2?(n?1:0):best_count;
}

/* The sync word is whatever follows the preamble run - found to the bit.
   Whole bytes of 0xAA/0x55 skipped left the word up to seven bits early,
   preamble bits in front (an LR2021 learning 2DD42DD4 beside an SX1262
   reporting A96EA16E for the same remote). The run ends where two bits
   first agree; the word is taken from one bit before that, because the
   first sync bit may have continued the alternation. One preamble bit too
   many still receives - it is always sent before the sync - where one sync
   bit too few would put a payload bit in the word. */
static int frame_bit(const uint8_t *b,int at){return (b[at>>3]>>(7-(at&7)))&1;}
static uint32_t sync_from(const uint8_t *b,int len)
{
    const int bits=len*8;
    int i=1;
    while(i<bits && frame_bit(b,i)!=frame_bit(b,i-1))i++;
    if(i>=9 && i-1+32<=bits) {
        uint32_t w=0;
        for(int k=0;k<32;k++)w=(w<<1)|(uint32_t)frame_bit(b,i-1+k);
        return w;
    }
    /* No run to find: the bytes as they came. */
    int j=0;
    while(j<len && (b[j]==0xAA || b[j]==0x55))j++;
    if(j+4>len)return 0;
    return ((uint32_t)b[j]<<24)|((uint32_t)b[j+1]<<16)|
           ((uint32_t)b[j+2]<<8)|b[j+3];
}

/* LEARN on the LR2021: its I/Q decoder measures the rate from the preamble,
   the deviation from the two tones and reads the sync word, so one press is
   enough for a packet that proves itself and two for one that does not
   (lr_learn_offer). The SX1262 has no I/Q and keeps the search below, which
   needs the same frame twice at each rate it tries. */
static bool learn_run_iq(uint32_t hz,uint32_t secs,char *result,size_t len)
{
    (void)hz;
    s_lrf_learned=false;s_lrf_cands=0;s_lrf_learning=true;
    stage("Listening for one burst",5);
    if(!lr_fsk_iq_session(true)) {
        s_lrf_learning=false;
        snprintf(result,len,"Learn: %s",s_fsk_error[0]?s_fsk_error:"the LoRa radio is busy");
        return true;
    }
    const int64_t start=esp_timer_get_time(),end=start+(int64_t)secs*1000000;
    while(!s_scan_stop_req && !s_lrf_learned && esp_timer_get_time()<end) {
        stage(s_lrf_cands?"Heard one burst - press it again":"Listening for one burst",
              5+(int)((esp_timer_get_time()-start)*90/((int64_t)secs*1000000)));
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    /* A held button sends its packet again within the second. */
    const int64_t more=esp_timer_get_time()+1000000;
    while(s_lrf_learned && s_lrf_learn_pkt.crc_kind==FSK_CRC_NONE && s_lrf_len_bursts<3 &&
          !s_scan_stop_req && esp_timer_get_time()<more)
        vTaskDelay(pdMS_TO_TICKS(50));
    lr_fsk_iq_session(false);
    s_lrf_learning=false;
    stage("",0);
    if(s_scan_stop_req){memset(&s_learn,0,sizeof(s_learn));snprintf(result,len,"Learn stopped");return true;}
    if(!s_lrf_learned && s_lrf_cands) {
        snprintf(s_learn.note,sizeof(s_learn.note),"%s","one burst, nothing to confirm it");
        snprintf(result,len,"Learn: one burst at %lu baud, not confirmed - press it twice",
                 (unsigned long)s_lrf_cand_baud);
        return true;
    }
    if(!s_lrf_learned) {
        snprintf(s_learn.note,sizeof(s_learn.note),"%s","nothing heard");
        snprintf(result,len,"Learn: heard no FSK packet - press the remote");
        return true;
    }
    const fsk_pkt_t *p=&s_lrf_learn_pkt;
    const uint32_t w=p->sync&0xFFFFu;
    /* A word sent twice is the whole 32; otherwise the top half is the word
       and the bottom half what follows it, which WATCH on this chip does not
       compare (it matches the bits it decoded). */
    uint32_t sync=(w<<16)|w;
    if(p->sync_repeats<2) sync=(w<<16)|(p->len>=2?((uint32_t)p->data[0]<<8)|p->data[1]:w);
    /* As it is on the air, whitening and polarity included: the SX1262
       compares all 32 bits there. */
    ls_fsk_capture_t sent={0};
    if(lr_fsk_packet_capture(p,&sent))sync=sent.sync_word;
    /* Of the packet, what comes after the 32 bits compared. */
    unsigned bytes=p->crc_kind!=FSK_CRC_NONE?p->len+2u:s_lrf_learn_len?s_lrf_learn_len:p->len;
    if(p->sync_repeats<2 && bytes>2)bytes-=2;
    s_learn.packet_bytes=bytes>LS_FSK_CAPTURE_BYTES?0:(uint8_t)bytes;
    s_learn.bitrate=p->baud_std?p->baud_std:p->baud;
    s_learn.deviation_hz=(s_lrf_learn_dev>=600.0f && s_lrf_learn_dev<=200000.0f)?(uint32_t)(s_lrf_learn_dev+0.5f):0;
    if(!s_learn.deviation_hz){rec_fsk_mod_t m;rec_watch_fsk_get(&m);s_learn.deviation_hz=m.deviation_hz;}
    s_learn.sync_word=sync;
    s_learn.preamble_bits=(uint16_t)(p->preamble_bits>=8?p->preamble_bits:0);
    /* A packet that proved itself, or two bursts alike, as two frames alike
       are on the SX1262. */
    s_learn.tried=s_learn.agreed=s_lrf_learn_bursts;
    s_learn.confidence=(uint8_t)(lr_learn_proven(p)?95:80);
    s_learn.valid=true;
    snprintf(s_learn.note,sizeof(s_learn.note),"%s, %s deviation, %u-byte packet",
             s_lrf_learn_bursts>1?"two bursts agreed":"one burst",
             s_lrf_learn_dev>=600.0f?"measured":"assumed",(unsigned)p->len);
    LS_SNPRINTF(t_rec_watch_runtime_learn_lu_baud_sync, result,len,"Learn: %lu baud, sync %08lX, %u%% confident",
        (unsigned long)s_learn.bitrate,(unsigned long)s_learn.sync_word,s_learn.confidence);
    return true;
}

static void learn_run(uint32_t hz,uint32_t secs,char *result,size_t len)
{
    static const uint32_t RATE[]={600,1200,2400,4800,9600,19200,38400};
    const int n_rate=(int)(sizeof(RATE)/sizeof(RATE[0]));
    memset(&s_learn,0,sizeof(s_learn));
    if(lr_wf_available() && ls_lora_rx_range_ok(ls_lora_caps(),hz,hz) &&
       learn_run_iq(hz,secs,result,len))
        return;
    stage("Taking the radio",0);

    const int64_t deadline=esp_timer_get_time()+1000000;
    while(!s_scan_stop_req && !ls_mesh_radio_hold(true) && esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(s_scan_stop_req) {
        ls_mesh_radio_hold(false);
        snprintf(result,len,"%s stopped",s_scan_busy?"Scan":"Learn");
        return;
    }
    if(!ls_mesh_radio_held()) {
        ls_mesh_radio_hold(false);
        LS_SNPUTS(t_rec_watch_runtime_learn_mesh_would_not, result, len, "Learn: mesh would not release the radio");
        return;
    }

    /* A quarter of the window on the measurement, the rest on the search. */
    uint32_t dev=measure_deviation(hz,secs/4?secs/4:1);
    bool measured=dev!=0;
    if(!dev) { rec_fsk_mod_t m; rec_watch_fsk_get(&m); dev=m.deviation_hz; }

    /* Round after round of short looks at every rate, the frames each rate
       heard kept across rounds. One long look per rate needed the same
       frame twice inside that rate's three seconds: a remote pressed every
       couple of seconds was never learned. Now any two presses that land on
       the right rate, in any rounds, agree. */
    static EXT_RAM_BSS_ATTR uint8_t seen[7][LEARN_KEEP][LEARN_BYTES];
    int heard[7]={0};
    const int64_t search_end=esp_timer_get_time()+(int64_t)(secs-(secs/4))*1000000;
    const int window_ms=1200;
    int tried=0, round=0;
    while(!s_scan_stop_req && esp_timer_get_time()<search_end) {
        bool listened=false;
        for(int i=0;i<n_rate && !s_scan_stop_req && esp_timer_get_time()<search_end;i++) {
            char what[40];
            snprintf(what,sizeof(what),"Round %d, %lu baud",round+1,(unsigned long)RATE[i]);
            const int64_t left=search_end-esp_timer_get_time();
            stage(what,25+(int)(75-left*75/((int64_t)(secs-(secs/4))*1000000+1)));
            if(heard[i]<LEARN_KEEP && try_rate_window(hz,RATE[i],dev,window_ms,seen[i],&heard[i]))
                listened=true;
            if(!round)tried++;
        }
        round++;
        /* Every rate full: nothing more to hear. */
        bool full=true;
        for(int i=0;i<n_rate;i++) if(heard[i]<LEARN_KEEP) full=false;
        if(full)break;
        /* A round the radio refused every rate must still yield the core. */
        if(!listened)vTaskDelay(pdMS_TO_TICKS(10));
    }
    uint8_t best[LEARN_BYTES]; int best_len=0, best_agreed=0, best_heard=0; uint32_t best_rate=0;
    for(int i=0;i<n_rate;i++) {
        uint8_t got[LEARN_BYTES]; int got_len=0;
        const int agreed=rate_agreement(seen[i],heard[i],got,&got_len);
        if(agreed>best_agreed){best_agreed=agreed;best_rate=RATE[i];best_heard=heard[i];
            if(got_len){memcpy(best,got,LEARN_BYTES);best_len=got_len;}}
    }
    ls_mesh_radio_hold(false);
    stage("",0);

    if(s_scan_stop_req) {
        memset(&s_learn,0,sizeof(s_learn));
        snprintf(result,len,"Learn stopped");return;
    }
    s_learn.tried=(uint8_t)tried;
    s_learn.agreed=(uint8_t)best_agreed;
    s_learn.deviation_hz=dev;
    if(best_agreed>=2 && best_rate) {
        s_learn.bitrate=best_rate;
        s_learn.sync_word=sync_from(best,best_len);
        /* Two 24-byte frames alike at one rate do not happen by chance; what
           lowers it is the rest of what that rate heard disagreeing. */
        int conf=best_agreed>=4?95:best_agreed==3?90:80;
        if(best_agreed*2<best_heard)conf-=20;
        s_learn.confidence=(uint8_t)conf;
        s_learn.valid=s_learn.sync_word!=0;
        LS_SNPRINTF(t_rec_watch_runtime_s_deviation_d_of, s_learn.note,sizeof(s_learn.note),"%s deviation, %d of %d agreed",
                 measured?"measured":"assumed",best_agreed,LEARN_KEEP);
        LS_SNPRINTF(t_rec_watch_runtime_learn_lu_baud_sync, result,len,"Learn: %lu baud, sync %08lX, %u%% confident",
            (unsigned long)best_rate,(unsigned long)s_learn.sync_word,
            s_learn.confidence);
    } else {
        LS_SNPUTS(t_rec_watch_runtime_nothing_repeated_at_any, s_learn.note, sizeof(s_learn.note), "nothing repeated at any rate");
        LS_SNPUTS(t_rec_watch_runtime_learn_heard_nothing_consistent, result, len, "Learn: heard nothing consistent - press it repeatedly");
    }
}

/* One LEARN on the worker. WATCH handed back by the screen that paused it
   is restored here, after the radio is free, whether or not the screen is
   still open. */
static void learn_job(uint32_t hz,uint32_t secs)
{
    char result[112];
    learn_run(hz,secs,result,sizeof(result));
    portENTER_CRITICAL(&s_lock);
    snprintf(s_status.export_status,sizeof(s_status.export_status),"%s",result);
    snprintf(s_status.learn_result,sizeof(s_status.learn_result),"%s",result);
    s_status.learn_generation++;s_learn_busy=false;
    const bool rewatch=s_learn_rewatch && !s_status.enabled;s_learn_rewatch=false;
    portEXIT_CRITICAL(&s_lock);
    if(rewatch)rec_watch_enable_owned(true);
}

bool rec_watch_request_pin(uint32_t id,bool pin)
{
    portENTER_CRITICAL(&s_lock);
    bool ok=id && !s_pin_id && s_status.ready;
    if(ok){s_pin_id=id;s_pin_value=pin;}
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}
bool rec_watch_alert_target(const char *peer)
{
    if(!peer || (peer[0] && strlen(peer)!=16))return false;
    for(const char *p=peer;*p;p++)if(!((*p>='0'&&*p<='9')||(*p>='a'&&*p<='f')||(*p>='A'&&*p<='F')))return false;
    portENTER_CRITICAL(&s_lock);
    snprintf(s_status.peer,sizeof(s_status.peer),"%s",peer);
    s_status.alerts=peer[0]!=0;
    portEXIT_CRITICAL(&s_lock);return true;
}

bool rec_watch_request_export_to(uint32_t id,const char *name,const char *dir)
{
    if (dir && strlen(dir)>=sizeof(s_export_dir)) return false;
    if (name && (strlen(name)>=sizeof(s_export_name) ||
        name[strspn(name,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")]))
        return false;
    portENTER_CRITICAL(&s_lock);
    bool found=false;
    for(int i=0;i<s_status.count;i++) if(s_status.event[i].id==id) found=true;
    bool ok=id && found && s_status.ready && !s_status.exporting;
    if(ok) {
        s_export_id=id;s_status.exporting=true;
        snprintf(s_export_name,sizeof(s_export_name),"%s",name?name:"");
        snprintf(s_export_dir,sizeof(s_export_dir),"%s",dir?dir:"");
        LS_SNPUTS(t_rec_watch_runtime_export_queued_saving_selected, s_status.export_status, sizeof(s_status.export_status), "Export queued; saving selected pattern");
    }
    portEXIT_CRITICAL(&s_lock);
    if(ok)worker_wake();
    return ok;
}

bool rec_watch_request_named_export(uint32_t id,const char *name)
{
    return rec_watch_request_export_to(id,name,NULL);
}

bool rec_watch_request_export(uint32_t id)
{
    return rec_watch_request_named_export(id,NULL);
}

/* Snapshot is separate from export feedback: an export cannot finish a replay. */
bool rec_watch_replay_status(char *out,size_t len)
{
    portENTER_CRITICAL(&s_lock);
    bool busy=s_replay_busy || s_replay_id || s_replay_path[0];
    if(out && len)snprintf(out,len,"%s",s_replay_result);
    portEXIT_CRITICAL(&s_lock);
    return busy;
}
