/* SPDX-License-Identifier: GPL-3.0-or-later
 * Bounded IQ acquisition for validating cellular broadcast reception.
 * Captures are ADC samples, never decoded subscriber traffic. */
#include "cell_iq.h"
#include "../../core/ls_mem_plain.h"
#include "cell_core.h"
#include "cell_monitor.h"
#include "cell_performance.h"
#include "cell_look.h"
#include "cell_store.h"
#include "cell_walk.h"
#include "ls_sweep.h"
#include "lte_sync.h"
#include "../../../../app-sdk/lib/lap_lte.h"
#include "radio_endpoint.h"
#include "ls_gps.h"
#include "ls_sdcard.h"
#include "rtl-sdr.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include "ls_textpack.h"

static uint8_t *capture;
static size_t captured;
static uint32_t frequency, rate, duration_us, crc;
static uint64_t dropped;
static bool complete,replay;
static bool timing_rejected, device_loss;
static const char *capture_source="NONE";
static size_t replay_expected;
static bool ui_busy, ui_auto, ui_stop;
static cell_session_t session;
static char session_path[112];
static portMUX_TYPE status_lock=portMUX_INITIALIZER_UNLOCKED;
static int ui_phase;
EXT_RAM_BSS_ATTR static cell_iq_status_t ui_status;
static uint32_t ui_hz,ui_rate,ui_ms;
static ls_radio_iq_health_t radio_health;
static ls_radio_err_t radio_health_result, stop_result, acquire_result;
static ls_radio_iq_config_t capture_config;
static bool capture_config_valid;
/* Working memory for the analysis, held for as long as a session runs, and
 * what the last look found. */
static void *look_room;static size_t look_size;
static cell_look_memory_t *look_memory;
static EXT_RAM_BSS_ATTR cell_look_t look;
static EXT_RAM_BSS_ATTR cell_walk_t walk;
static EXT_RAM_BSS_ATTR cell_ppm_t clock_seen;     /* the HackRF's own clock error */
static cell_plan_t ui_plan;static unsigned ui_band;
static int gain_db=CELL_GAIN_START;
static bool stopping(void *unused){(void)unused;return __atomic_load_n(&ui_stop,__ATOMIC_ACQUIRE);}
#if LS_MODULE_BUILD
#include "../../../apps/tui/ls_mod.h"
#endif
static bool claim(void)
{
    portENTER_CRITICAL(&status_lock);
    const bool idle=!__atomic_load_n(&ui_busy,__ATOMIC_RELAXED);
    if(idle) {
        __atomic_store_n(&ui_stop,false,__ATOMIC_RELEASE);
        __atomic_store_n(&ui_busy,true,__ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(&status_lock);
    return idle;
}
static void finished(void)
{
    portENTER_CRITICAL(&status_lock);
    cell_monitor_iq_closing(false);
    __atomic_store_n(&ui_busy,false,__ATOMIC_RELEASE);
    portEXIT_CRITICAL(&status_lock);
}
static bool sync_yield(void *arg)
{
    int64_t *last=arg,now=esp_timer_get_time();
    if(now-*last>20000){vTaskDelay(1);*last=now;}
    return stopping(NULL);
}

static bool number(const char *s, uint32_t *out)
{
    char *end; unsigned long v=strtoul(s,&end,10);
    if(!s[0] || *end || s[0]=='-' || v>UINT32_MAX) return false;
    *out=(uint32_t)v;return true;
}
static void status(void)
{
    LS_PRINTF(fmt_cell_iq_celliq_hz_rate_bytes, "CELLIQ hz=%lu rate=%lu bytes=%u elapsed_us=%lu bps=%llu dropped=%llu complete=%d crc=%08lx source=%s\n",
        (unsigned long)frequency,(unsigned long)rate,(unsigned)captured,
        (unsigned long)duration_us,
        (unsigned long long)(duration_us?(uint64_t)captured*1000000/duration_us:0),
        (unsigned long long)dropped,complete,(unsigned long)crc,replay?"REPLAY":capture_source);
}
static void acquire(uint32_t hz,uint32_t requested_rate,uint32_t ms,bool hackrf)
{
    memset(&radio_health,0,sizeof(radio_health));
    memset(&capture_config,0,sizeof(capture_config));capture_config_valid=false;
    radio_health_result=LS_RADIO_ERR_UNSUPPORTED;
    stop_result=LS_RADIO_ERR_INVALID;
    captured=0;complete=false;crc=0;duration_us=0;dropped=0;timing_rejected=false;device_loss=false;
    frequency=hz;rate=requested_rate;replay=false;replay_expected=0;
    capture_source=hackrf?"HACKRF":"RTL";
    const char *endpoint=hackrf?LS_RADIO_ENDPOINT_HACKRF_USB:LS_RADIO_ENDPOINT_RTL_USB;
    ls_radio_requirements_t req={.required_caps=LS_RADIO_RX_IQ_U8,
        .min_hz=hz,.max_hz=hz,.sample_rate_hz=requested_rate,
        .iq_format=LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id=endpoint};
    ls_radio_session_t *session=NULL;
    bool stream_started=false;
    ls_radio_err_t err=stopping(NULL)?LS_RADIO_ERR_STOPPED:ls_radio_acquire("cell-iq",&req,&session);
    if(err!=LS_RADIO_OK) {acquire_result=err;LS_PRINTF(t_cell_iq_celliq_requested_source_s, "CELLIQ requested_source=%s result=%s\n",endpoint,ls_radio_err_name(err));return;}
    free(capture);capture=NULL;captured=0;complete=false;crc=0;duration_us=0;dropped=0;
    timing_rejected=false;
    frequency=hz;rate=requested_rate;replay=false;replay_expected=0;
    capture_source=hackrf?"HACKRF":"RTL";
    size_t wanted=(size_t)((uint64_t)rate*2*ms/1000);
    /* P4's configured cache line is 128 bytes. Preserve DMA alignment all
     * the way to FatFs, avoiding SDMMC's per-sector bounce-buffer fallback. */
    capture=ls_mem_plain(heap_caps_aligned_alloc(128,wanted,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!capture) {err=LS_RADIO_ERR_NO_MEMORY;goto done;}
    ls_radio_iq_config_t cfg={.center_hz=hz,.sample_rate_hz=rate,
        .bandwidth_hz=rate,.gain_mode=LS_RADIO_GAIN_MANUAL,.gain_tenths_db=hackrf?cell_gain_setting(gain_db):297},actual;
    err=stopping(NULL)?LS_RADIO_ERR_STOPPED:ls_radio_iq_configure(session,&cfg,&actual);
    if(err!=LS_RADIO_OK) goto done;
    capture_config=actual;capture_config_valid=true;
    if(actual.sample_rate_hz!=requested_rate){err=LS_RADIO_ERR_UNSUPPORTED;goto done;}
    rate=actual.sample_rate_hz;
    err=stopping(NULL)?LS_RADIO_ERR_STOPPED:ls_radio_iq_start(session);
    if(err!=LS_RADIO_OK) goto done;
    stream_started=true;
    /* Drain the initial tuner/USB window, then measure a fresh capture. */
    size_t discard=0;
    int64_t deadline=esp_timer_get_time()+3000000;
    while(discard<65536 && esp_timer_get_time()<deadline) {
        size_t n=0;err=ls_radio_iq_read_cancel(session,capture,4096,100,&n,stopping,NULL);
        if(err!=LS_RADIO_OK) break;
        discard+=n;
    }
    if(err==LS_RADIO_OK && discard<65536)err=LS_RADIO_ERR_TIMEOUT;
    if(err!=LS_RADIO_OK) goto done;
    /* This legacy-named diagnostic reads the common USB IQ ring counter;
     * it covers both adapters. HackRF also rejects gaps in its read method. */
    int64_t started=esp_timer_get_time();deadline=started+10000000;
    while(captured<wanted && esp_timer_get_time()<deadline) {
        size_t n=0,need=wanted-captured;if(need>16384)need=16384;
        err=ls_radio_iq_read_cancel(session,capture+captured,need,100,&n,stopping,NULL);
        if(err!=LS_RADIO_OK) break;
        captured+=n;
    }
    duration_us=(uint32_t)(esp_timer_get_time()-started);
    dropped=rtlsdr_stream_dropped();
    if(err==LS_RADIO_OK && captured!=wanted)err=LS_RADIO_ERR_TIMEOUT;
    /* A slow host can backpressure HackRF and lose samples inside the radio
     * without overflowing our ring. Reject implausible acquisition timing. */
    timing_rejected=duration_us>ms*1250+5000;
    complete=err==LS_RADIO_OK && captured==wanted && dropped==0 && !timing_rejected;
    if(timing_rejected && err==LS_RADIO_OK)err=LS_RADIO_ERR_TIMEOUT;
done:
    /* Include startup/discard losses when acquisition fails before the window. */
    if(stream_started)dropped=rtlsdr_stream_dropped();
    if(dropped){complete=false;if(err==LS_RADIO_OK)err=LS_RADIO_ERR_IO;}
    stop_result=ls_radio_iq_stop(session);
    /* Query only after RX stops: no extra control transfers in the RF window.
     * HackRF preserves counts on IDLE; they cover startup through stop, not
     * exactly our retained window. Keep them as evidence until the attached
     * firmware's reset/rollback behavior has been validated. */
    if(hackrf && stream_started && stop_result==LS_RADIO_OK && !stopping(NULL))
        radio_health_result=ls_radio_iq_get_health(session,&radio_health);
    if(radio_health_result==LS_RADIO_OK &&
       (radio_health.num_shortfalls || radio_health.error || radio_health.active_mode ||
        radio_health.request_flag || radio_health.m0_count<captured || radio_health.m4_count<captured)) {
        device_loss=true;complete=false;err=LS_RADIO_ERR_IO;
    }
    ls_radio_release(session);
    if(stop_result!=LS_RADIO_OK){complete=false;err=stop_result;}
    if(hackrf)LS_PRINTF(fmt_cell_iq_hrfhealth_result_api_phase, "HRFHEALTH result=%s api=%04x phase=post_stop m0=%lu m4=%lu shortfalls=%lu longest=%lu mode=%lu error=%lu stop=%s\n",
        ls_radio_err_name(radio_health_result),radio_health.usb_api,
        (unsigned long)radio_health.m0_count,(unsigned long)radio_health.m4_count,
        (unsigned long)radio_health.num_shortfalls,(unsigned long)radio_health.longest_shortfall,
        (unsigned long)radio_health.active_mode,(unsigned long)radio_health.error,ls_radio_err_name(stop_result));
    if(captured) crc=esp_rom_crc32_le(0,capture,captured);
    acquire_result=err;
    printf("CELLIQ result=%s\n",ls_radio_err_name(err));status();
}
static void dump(void)
{
    static const char b64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    status();
    for(size_t off=0;off<captured;off+=48) {
        size_t n=captured-off;if(n>48)n=48;
        char line[65];size_t j=0;
        for(size_t i=0;i<n;i+=3) {
            uint32_t x=(uint32_t)capture[off+i]<<16;
            if(i+1<n)x|=(uint32_t)capture[off+i+1]<<8;
            if(i+2<n)x|=capture[off+i+2];
            line[j++]=b64[x>>18];line[j++]=b64[(x>>12)&63];
            line[j++]=i+1<n?b64[(x>>6)&63]:'=';
            line[j++]=i+2<n?b64[x&63]:'=';
        }
        line[j]=0;printf("CIQ %u %s\n",(unsigned)off,line);
        if(off%3072==0)vTaskDelay(1);
    }
    LS_PRINTF(t_cell_iq_celliq_end_bytes_u, "CELLIQ END bytes=%u crc=%08lx\n",(unsigned)captured,(unsigned long)crc);
}
static uint32_t clock_ms(void){return (uint32_t)(esp_timer_get_time()/1000);}
static void look_step(int step)
{
    static const uint8_t phase[]={CELL_IQ_FILTERING,CELL_IQ_SYNCHRONIZING,CELL_IQ_DECODING_MIB,CELL_IQ_DECODING_SIB1};
    __atomic_store_n(&ui_phase,phase[step],__ATOMIC_RELEASE);
}
static void look_free(void)
{
    free(look_room);look_room=NULL;look_size=0;free(look_memory);look_memory=NULL;
}
/* The oscillator search narrows once a cell has shown how far off this HackRF
 * is: three frequencies instead of seventeen on every empty channel. */
static void clock_window(uint32_t hz,int *centre,int *span)
{
    cell_ppm_est_t e;
    bool known=cell_ppm_estimate(&clock_seen,&e) && e.agree>=2 && e.agree*2>e.n;
    cell_cfo_window(known?e.agree:0,known?e.ppm:0.f,0.f,hz,centre,span);
}
static void analyze(cell_iq_status_t *result)
{
    result->lte.pci=-1;
    memset(&look,0,sizeof(look));
    if(!complete || !capture)return;
    int64_t start=esp_timer_get_time(),last=start;
    size_t need=cell_look_workspace_size(rate);
    if(look_size<need) {
        free(look_room);
        look_room=heap_caps_malloc(need,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        look_size=look_room?need:0;
    }
    if(!look_memory)look_memory=heap_caps_calloc(1,sizeof(*look_memory),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!look_room)return;
    int centre,span;clock_window(frequency,&centre,&span);
    const cell_look_io_t io={.yield=sync_yield,.arg=&last,.step=look_step,.ms=clock_ms};
    result->lte_checked=cell_look(capture,captured/2,rate,frequency,
        frequency?cell_duplex(frequency):LTE_SYNC_FDD|LTE_SYNC_TDD,centre,span,look_room,look_memory,&io,&look);
    result->analysis_ms=(uint32_t)((esp_timer_get_time()-start)/1000);
    result->resample_ms=look.resample_ms;result->sync_ms=look.find_ms;
    result->mib_ms=look.mib_ms;result->sib1_ms=look.sib1_ms;
    result->cells=(unsigned)look.count;result->unread=look.unread;
    /* The one cell the single-cell fields describe: a named one if there is. */
    const cell_seen_t *best=NULL;
    const char *source=replay?"REPLAY":capture_source;
    for(int i=0;i<look.count;i++) {
        const cell_seen_t *c=&look.cell[i];
        char operators[56]="";
        result->named+=c->sib1_read;
        if(!best || (c->sib1_read && !best->sib1_read) || (c->mib_read && !best->mib_read))best=c;
        if(frequency)cell_ppm_add(&clock_seen,frequency,c->pci,c->cfo_hz,0);
        if(c->sib1_read)lte_sib1_operators(&c->sib1.info,operators,sizeof(operators));
        LS_PRINTF(fmt_cell_iq_ltecell_source, "LTECELL source=%s hz=%lu pci=%d duplex=%s sinr=%.1f level=%.1f cfo=%d mib=%d n_rb=%d ports=%d sfn=%d sib1=%d plmn=\"%s\" tac=%u eci=%lu band=%d barred=%d combined=%d\n",
            source,(unsigned long)frequency,c->pci,c->tdd?"TDD":"FDD",(double)c->sinr_db,(double)c->level_dbfs,c->cfo_hz,
            c->mib_read?c->mib_sure?2:1:0,c->mib.n_rb,c->mib.antenna_ports,c->mib.sfn,c->sib1_read,operators,
            c->sib1.info.tac,(unsigned long)c->sib1.info.cell_id,c->sib1.info.band,c->sib1.info.barred,c->sib1.combined);
    }
    if(best) {
        result->lte_found=true;
        result->lte.pci=best->pci;result->lte.cfo_hz=best->cfo_hz;result->lte.tdd=best->tdd;
        result->mib_checked=true;result->mib_found=best->mib_read;result->mib=best->mib;
        result->sib1_checked=best->sib1_tried;result->sib1_found=best->sib1_read;result->sib1=best->sib1;
    }
    LS_PRINTF(fmt_cell_iq_cellprofile_look, "CELLPROFILE source=%s hz=%lu cells=%u named=%u unread=%u resample_ms=%lu find_ms=%lu mib_ms=%lu sib1_ms=%lu analysis_ms=%lu span=%d input_rate=%lu workspace=%u stack_free=%u\n",
        source,(unsigned long)frequency,result->cells,result->named,result->unread,
        (unsigned long)result->resample_ms,(unsigned long)result->sync_ms,(unsigned long)result->mib_ms,
        (unsigned long)result->sib1_ms,(unsigned long)result->analysis_ms,span,(unsigned long)rate,(unsigned)need,
        (unsigned)uxTaskGetStackHighWaterMark(NULL));
}
/* The session log's second line for a look: every cell in it. */
static bool write_cells(FILE *f,const cell_iq_status_t *result)
{
    LS_FPRINTF(fmt_cell_iq_cells_of, f,"{\"kind\":\"CELLS\",\"sequence\":%lu,\"frequency_hz\":%lu,\"gain_db\":%d,\"cells\":[",
        (unsigned long)result->sequence,(unsigned long)result->hz,result->gain_db);
    for(int i=0;i<look.count;i++) {
        const cell_seen_t *c=&look.cell[i];
        char operators[56]="";
        if(c->sib1_read)lte_sib1_operators(&c->sib1.info,operators,sizeof(operators));
        LS_FPRINTF(fmt_cell_iq_cells_row, f,"%s{\"pci\":%d,\"tdd\":%s,\"sinr_db\":%.1f,\"level_dbfs\":%.1f,\"cfo_hz\":%d,\"mib\":%d,\"n_rb\":%d,\"ports\":%d,\"plmns\":\"%s\",\"tac\":%u,\"eci\":%lu,\"combined\":%d}",
            i?",":"",c->pci,c->tdd?"true":"false",(double)c->sinr_db,(double)c->level_dbfs,c->cfo_hz,c->mib_read?c->mib_sure?2:1:0,
            c->mib.n_rb,c->mib.antenna_ports,operators,c->sib1.info.tac,(unsigned long)c->sib1.info.cell_id,c->sib1.combined);
    }
    fputs("]}\n",f);
    return !ferror(f);
}
static bool write_metadata(FILE *f,const cell_iq_status_t *result)
{
    const ls_radio_iq_health_t *h=&result->radio_health;
    char lat[32]="null",lon[32]="null",end_lat[32]="null",end_lon[32]="null";
    if(result->gps_valid) {snprintf(lat,sizeof(lat),"%.7f",result->latitude);snprintf(lon,sizeof(lon),"%.7f",result->longitude);}
    if(result->end_gps_valid) {snprintf(end_lat,sizeof(end_lat),"%.7f",result->end_latitude);snprintf(end_lon,sizeof(end_lon),"%.7f",result->end_longitude);}
    if(LS_FPRINTF(fmt_cell_iq_profile_acquire_ms_resample, f,"{\"profile\":{\"acquire_ms\":%lu,\"resample_ms\":%lu,\"sync_ms\":%lu,\"raw_save_ms\":%lu},"
        "\"receiver_config\":{\"valid\":%s,\"bandwidth_hz\":%lu,\"gain_tenths_db\":%d},"
        "\"raw_stats\":{\"valid\":%s,\"dc_i_codes\":%.4f,\"dc_q_codes\":%.4f,\"ac_power_codes2\":%.4f,\"rail_fraction\":%.8f},"
        "\"mib_mode\":\"confirm_or_sum\",\"raw_write_method\":\"aligned_posix\",",
        (unsigned long)result->acquire_ms,(unsigned long)result->resample_ms,
        (unsigned long)result->sync_ms,(unsigned long)result->raw_save_ms,
        result->config_valid?"true":"false",(unsigned long)result->config.bandwidth_hz,result->config.gain_tenths_db,
        result->raw_stats_valid?"true":"false",result->dc_i_codes,result->dc_q_codes,
        result->ac_power_codes2,result->rail_fraction)<0)return false;
    if(LS_FPRINTF(fmt_cell_iq_acquire_result_timing_rejected, f,"\"acquire_result\":\"%s\",\"timing_rejected\":%s,\"device_loss\":%s,\"requested_ms\":%lu,",
        ls_radio_err_name(result->acquire_result),result->timing_rejected?"true":"false",
        result->device_loss?"true":"false",(unsigned long)result->requested_ms)<0)return false;
    if(LS_FPRINTF(fmt_cell_iq_radio_health_result_usb, f,"\"radio_health\":{\"result\":\"%s\",\"usb_api\":%u,\"phase\":\"post_stop\",\"window\":\"whole_rx_session\",\"stop_result\":\"%s\",\"requested_mode\":%u,\"request_flag\":%u,\"active_mode\":%lu,\"m0_bytes\":%lu,\"m4_bytes\":%lu,\"shortfalls\":%lu,\"longest_shortfall_bytes\":%lu,\"shortfall_limit\":%lu,\"threshold\":%lu,\"next_mode\":%lu,\"error\":%lu},",
        ls_radio_err_name(result->radio_health_result),h->usb_api,ls_radio_err_name(result->stop_result),
        h->requested_mode,h->request_flag,(unsigned long)h->active_mode,
        (unsigned long)h->m0_count,(unsigned long)h->m4_count,(unsigned long)h->num_shortfalls,
        (unsigned long)h->longest_shortfall,(unsigned long)h->shortfall_limit,
        (unsigned long)h->threshold,(unsigned long)h->next_mode,(unsigned long)h->error)<0)return false;
                bool ok=LS_FPRINTF(fmt_cell_iq_schema_2_decoder_version, f,"\"schema\":2,\"decoder_version\":\"p4-cells-1\",\"raw_file\":\"%s\",\"unix_time\":%lld,\"started_us\":%llu,\"sequence\":%lu,\"automatic\":%s,\"raw_saved\":%s,\"complete\":%s,\"speed_kts\":%.3f,\"hdop\":%.2f,\"satellites\":%u,\"end_imu_valid\":%s,\"end_accel_g\":[%.5f,%.5f,%.5f],\"end_gyro_dps\":[%.5f,%.5f,%.5f],\"end_gps_valid\":%s,\"end_latitude\":%s,\"end_longitude\":%s,\"source\":\"HackRF-P4\",\"format\":\"cu8\",\"frequency_hz\":%lu,\"rate\":%lu,\"bytes\":%u,\"crc32\":\"%08lx\",\"dropped\":%llu,\"imu_valid\":%s,\"accel_g\":[%.5f,%.5f,%.5f],\"gyro_dps\":[%.5f,%.5f,%.5f],\"mag_valid\":%s,\"mag_uT\":[%.5f,%.5f,%.5f],\"heading_deg\":%.3f,\"gps_valid\":%s,\"latitude\":%s,\"longitude\":%s,\"capture_elapsed_us\":%lu,\"lte\":{\"execution\":\"P4\",\"checked\":%s,\"found\":%s,\"pci\":%d,\"hits\":%d,\"pairs\":%d,\"cfo_hz\":%d,\"pss\":%.5f,\"sss\":%.5f,\"analysis_ms\":%lu,\"duplex\":\"%s\",\"identity_decoded\":%s,\"mib\":{\"checked\":%s,\"found\":%s,\"n_rb\":%d,\"antenna_ports\":%d,\"sfn\":%d,\"crc_frames\":%d,\"first_frame\":%d,\"phich_duration\":%d,\"phich_resource\":%d,\"payload\":%lu,\"elapsed_ms\":%lu},",
                    result->raw_file,(long long)result->unix_time,(unsigned long long)result->started_us,(unsigned long)result->sequence,
                    result->automatic?"true":"false",result->raw_saved?"true":"false",result->complete?"true":"false",
                    result->speed_kts,result->hdop,result->satellites,result->end_imu_valid?"true":"false",
                    result->end_imu.ax,result->end_imu.ay,result->end_imu.az,
                    result->end_imu.gx,result->end_imu.gy,result->end_imu.gz,
                    result->end_gps_valid?"true":"false",end_lat,end_lon,
                    (unsigned long)result->hz,(unsigned long)result->rate,(unsigned)result->bytes,(unsigned long)crc,(unsigned long long)dropped,
                    result->imu_valid?"true":"false",result->imu.ax,result->imu.ay,result->imu.az,result->imu.gx,result->imu.gy,result->imu.gz,
                    result->imu.mag_valid?"true":"false",result->imu.mx,result->imu.my,result->imu.mz,result->heading,
                    result->gps_valid?"true":"false",lat,lon,(unsigned long)result->elapsed_us,
                    result->lte_checked?"true":"false",result->lte_found?"true":"false",result->lte.pci,result->lte.hits,result->lte.pairs,result->lte.cfo_hz,
                    (double)result->lte.pss_score,(double)result->lte.sss_score,(unsigned long)result->analysis_ms,
                    result->lte.tdd?"TDD":"FDD",result->sib1_found?"true":"false",
                    result->mib_checked?"true":"false",result->mib_found?"true":"false",result->mib.n_rb,result->mib.antenna_ports,
                    result->mib.sfn,result->mib.frames,result->mib.first_frame,result->mib.phich_duration,result->mib.phich_resource,
                    (unsigned long)result->mib.payload,(unsigned long)result->mib_ms)>0;
    if(!ok)return false;
    /* What the transmitter says of itself; anyone can send the same. */
    const lte_sib1_result_t *s=&result->sib1;
    fprintf(f,"\"sib1\":{\"checked\":%s,\"found\":%s,\"elapsed_ms\":%lu,\"plmns\":[",
        result->sib1_checked?"true":"false",result->sib1_found?"true":"false",(unsigned long)result->sib1_ms);
    for(int n=0;n<s->info.plmns;n++) {
        const lte_plmn_t *p=&s->info.plmn[n];
        fprintf(f,"%s\"%03u-%0*u\"",n?",":"",p->mcc,p->mnc_digits==3?3:2,p->mnc);
    }
    if(!result->sib1_found)fputs("],\"tac\":null,\"eci\":null",f);
    else LS_FPRINTF(fmt_cell_iq_sib1_fields, f,"],\"tac\":%u,\"eci\":%lu,\"barred\":%s,\"csg\":%s,\"band\":%d,\"q_rxlevmin_dbm\":%d,\"tdd_config\":%d,\"tdd_special\":%d,\"si_messages\":%d,\"sib_mask\":%lu,\"si_window_ms\":%d,\"value_tag\":%d,\"sfn\":%d,\"occasions\":%d,\"combined\":%d,\"cfi\":%d,\"aggregation\":%d,\"rb_start\":%d,\"n_prb\":%d,\"distributed\":%s,\"tbs\":%d,\"rv\":%d,\"message\":\"",
        s->info.tac,(unsigned long)s->info.cell_id,s->info.barred?"true":"false",s->info.csg?"true":"false",
        s->info.band,s->info.q_rxlevmin_dbm,s->info.tdd_config,s->info.tdd_special,s->info.schedules,
        (unsigned long)s->info.sib_mask,s->info.si_window_ms,s->info.value_tag,s->sfn,s->occasions,s->combined,s->cfi,
        s->aggregation,s->rb_start,s->n_prb,s->distributed?"true":"false",s->tbs,s->rv);
    for(int n=0;n<s->message_bytes;n++)fprintf(f,"%02x",s->message[n]);
    fputs(result->sib1_found?"\"":"",f);
    fputs("}}}\n",f);
    return !ferror(f);
}
static void publish_result(const cell_iq_status_t *result)
{
    portENTER_CRITICAL(&status_lock);ui_status=*result;portEXIT_CRITICAL(&status_lock);
}
static void capture_once(void)
{
    static EXT_RAM_BSS_ATTR cell_iq_status_t result; /* one worker at a time */
    memset(&result,0,sizeof(result));
    result.automatic=ui_auto;result.multi=session.multi;
    result.attempts=session.attempts;result.decoded=session.decoded;
    result.raw_bytes=ui_auto?session.raw_bytes:0;
    result.sequence=ui_auto?session.attempts+1:1;
    result.started_us=esp_timer_get_time();result.unix_time=time(NULL);
    result.lte.pci=-1;
    result.hz=ui_hz;result.rate=ui_rate;result.requested_ms=ui_ms;
    result.plan=ui_plan;result.band=ui_band;result.gain_db=gain_db;
    result.stops=walk.n;result.at=walk.at;result.round=walk.round;result.extra=walk.extra;
    const bool keep_raw=!ui_auto || ui_plan>=CELL_PLAN_PRESETS;
    result.imu_valid=ls_imu_read(&result.imu);
    result.heading=result.imu_valid && result.imu.mag_valid?ls_imu_heading():0;
    ls_gps_state_t gps;ls_gps_get(&gps);
    result.gps_valid=cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop);
    result.latitude=gps.lat_deg;result.longitude=gps.lon_deg;
    result.speed_kts=isfinite(gps.speed_kts)?gps.speed_kts:0;result.hdop=isfinite(gps.hdop)?gps.hdop:0;result.satellites=gps.sats_used;
    if(!ui_auto || !session.attempts)publish_result(&result);
    /* An unavailable endpoint must not leave an older capture marked current. */
    complete=false;captured=0;dropped=0;duration_us=0;timing_rejected=false;crc=0;
    frequency=ui_hz;rate=ui_rate;capture_source="HACKRF";
    int64_t acquire_start=esp_timer_get_time();
    acquire(ui_hz,ui_rate,ui_ms,true);
    result.acquire_ms=(uint32_t)((esp_timer_get_time()-acquire_start)/1000);
    result.config=capture_config;result.config_valid=capture_config_valid;
    result.radio_health=radio_health;result.radio_health_result=radio_health_result;result.stop_result=stop_result;
    result.end_imu_valid=ls_imu_read(&result.end_imu);
    ls_gps_get(&gps);
    result.end_gps_valid=cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop);
    result.end_latitude=gps.lat_deg;result.end_longitude=gps.lon_deg;
    result.acquire_result=acquire_result;result.timing_rejected=timing_rejected;result.device_loss=device_loss;
    result.complete=complete;result.bytes=captured;result.elapsed_us=duration_us;result.dropped=dropped;
    snprintf(result.message,sizeof(result.message),complete?"Capture complete / held in RAM":"Capture failed or incomplete / not saved");
    if(timing_rejected)LS_SNPUTS(t_cell_iq_usb_capture_too_slow, result.message, sizeof(result.message), "USB capture too slow / select a lower rate");
    int64_t dc_sum[2]={0,0};uint64_t squares=0,rails=0;
    for(unsigned bin=0;bin<64 && complete && !stopping(NULL);bin++) {
        size_t begin=bin*captured/64,end=(bin+1)*captured/64;
        unsigned peak=0;
        for(size_t i=begin;i<end;i++){
            int v=(int)capture[i]-128;unsigned a=abs(v);if(a>peak)peak=a;
            dc_sum[i&1]+=v;squares+=(unsigned)(v*v);
            rails+=capture[i]==0 || capture[i]==255;
        }
        result.envelope[bin]=(uint8_t)peak;
    }
    if(complete && captured>=2 && !stopping(NULL)) {
        double n=captured/2,mi=dc_sum[0]/n,mq=dc_sum[1]/n;
        double power=squares/n-mi*mi-mq*mq;
        result.raw_stats_valid=true;result.dc_i_codes=(float)mi;result.dc_q_codes=(float)mq;
        result.ac_power_codes2=(float)(power>0?power:0);
        result.rail_fraction=(float)((double)rails/captured);
    }
    vTaskPrioritySet(NULL,2); /* Analysis and file writes yield to interaction. */
    if(!stopping(NULL))analyze(&result);
    else look.count=0;
    if(look.count) {
        float gain=result.config_valid?result.config.gain_tenths_db/10.f:(float)gain_db;
        result.added=cell_store_look(ui_hz,CELL_BY_HACKRF,gain,&look);
    }
    cell_walk_done(&walk,complete && result.lte_checked,result.cells,result.unread,result.ac_power_codes2,result.rail_fraction);
    __atomic_store_n(&ui_phase,CELL_IQ_SAVING,__ATOMIC_RELEASE);
    bool storage_ok=ls_sdcard_mounted(),sd_present=storage_ok,log_quota=false;
    char path[112]={0};
    if(storage_ok) {
        mkdir("/sdcard/cell",0775);
        LS_SNPRINTF(t_cell_iq_sdcard_cell_hrf_08lx, path,sizeof(path),"/sdcard/cell/hrf_%08lx_%012llx.cu8",
                 (unsigned long)result.unix_time,(unsigned long long)result.started_us);
        snprintf(result.raw_file,sizeof(result.raw_file),"%s",path+13);
        /* Retain bounded failed captures for replay, with complete=false.
         * The decoder never consumes these as a continuous RF observation. */
        if(captured && keep_raw && (complete || !stopping(NULL)) && (!ui_auto || cell_session_keep_raw(&session,captured))) {
            int64_t save_start=esp_timer_get_time();
            /* Bypass stdio's small, potentially unaligned intermediate
             * buffer. The VFS passes this aligned block directly to FatFs.
             * close still flushes file metadata; short writes remain errors. */
            int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0666);
            if(fd>=0){result.raw_saved=write(fd,capture,captured)==(ssize_t)captured;if(close(fd)!=0)result.raw_saved=false;}
            result.raw_save_ms=(uint32_t)((esp_timer_get_time()-save_start)/1000);
            if(!result.raw_saved)storage_ok=false;
        }
        if(result.raw_saved || !ui_auto) {
            char meta_path[120];snprintf(meta_path,sizeof(meta_path),"%s.json",path);
            FILE *f=fopen(meta_path,"w");
            if(f){result.metadata_saved=write_metadata(f,&result);if(fclose(f)!=0)result.metadata_saved=false;}
            if(!result.metadata_saved)storage_ok=false;
        }
        if(ui_auto && (keep_raw || look.count || !complete)) {
            /* Never delete old evidence. Raw IQ has a per-session budget;
             * small observation records continue after that budget is used. */
            struct stat st;
            if(stat(session_path,&st)==0 && st.st_size>=32*1024*1024){storage_ok=false;log_quota=true;}
            FILE *f=storage_ok?fopen(session_path,"a"):NULL;
            bool logged=false;
            if(f){logged=write_metadata(f,&result) && write_cells(f,&result);if(fclose(f)!=0)logged=false;}
            result.metadata_saved=logged;
            if(!logged)storage_ok=false;
        }
    }
    cell_session_finish(&session,complete,result.mib_found,result.raw_saved?captured:0);
    result.attempts=session.attempts;result.decoded=session.decoded;
    result.raw_bytes=session.raw_bytes;result.wait_ms=session.wait_ms;
    result.storage_result=log_quota?CELL_IQ_STORAGE_QUOTA:storage_ok?CELL_IQ_STORAGE_OK:
        sd_present?CELL_IQ_STORAGE_WRITE:CELL_IQ_STORAGE_MISSING;
    /* A walk's result is the book of cells, which needs no card. */
    if(ui_auto && ((!storage_ok && keep_raw) || !session.running))__atomic_store_n(&ui_stop,true,__ATOMIC_RELEASE);
    if(!complete)snprintf(result.message,sizeof(result.message),"%s%s%s",
        timing_rejected?"USB too slow: lower rate":device_loss || dropped?"Radio sample loss":ls_radio_err_name(acquire_result),
        ui_auto && !session.running?" / stopped after 3 failures":"",
        log_quota?" / log quota reached":!storage_ok?(sd_present?" / SD write failed":" / SD missing"):"");
    else if(!keep_raw)result.message[0]=0;
    else snprintf(result.message,sizeof(result.message),log_quota?"Session log quota reached / stopped":
        !storage_ok?(sd_present?"SD write failed / evidence held in RAM":"SD missing / evidence held in RAM"):result.raw_saved?"IQ + evidence saved on SD":"IQ budget used / evidence saved");
    publish_result(&result);
}
/* The channels of one band row: those heard before, those networks commonly
 * use, and whatever stands out of an occupancy pass over it. False when the
 * pass did not run or not all of them fit: the band is then looked at, and
 * not searched whole. */
static bool add_band(unsigned band)
{
    uint32_t point[96];unsigned n=cell_plan_points(band,point,0,96);
    const uint32_t low=cell_bands[band].low,high=cell_bands[band].high;
    bool whole=false;
    ls_sweep_plan_t plan;
    /* As many bins as the band is wide: 60 to 194 MHz above the RTL-SDR. */
    int8_t *level=ls_sweep_plan(low,high,CELL_BIN,8000000,&plan)?heap_caps_malloc(plan.n_bins,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT):NULL;
    if(level) {
        ls_sweep_rails_t rails;cell_plateau_t seen[CELL_PLATEAU_MAX];uint32_t strong[48];
        __atomic_store_n(&ui_phase,CELL_IQ_SURVEYING,__ATOMIC_RELEASE);
        __atomic_store_n(&ui_hz,low+(high-low)/2,__ATOMIC_RELEASE);
        /* 64 transforms: what the radio still held of the last tune is thrown
         * away in reads of the same size. */
        if(ls_sweep_run_rails(&plan,cell_gain_setting(walk.gain),64,false,level,NULL,stopping,NULL,LS_RADIO_ENDPOINT_HACKRF_USB,&rails)==LS_RADIO_OK) {
            unsigned found=cell_plateaus(level,plan.n_bins,low,CELL_BIN,seen,CELL_PLATEAU_MAX,NULL);
            unsigned more=cell_candidates(seen,found,low+700000,high-700000,strong,48);
            whole=!ls_sweep_gaps(&plan,level) && !cell_overloaded(rails.worst_rails,rails.worst_samples) &&
                  found<CELL_PLATEAU_MAX && more<48;
            for(unsigned i=0;i<more;i++)whole&=cell_walk_add(&walk,strong[i]);
            LS_PRINTF(fmt_cell_iq_cellwalk_band, "CELLWALK band=%s carriers=%u points=%u rails=%lu/%lu\n",cell_bands[band].name,found,more,
                (unsigned long)rails.worst_rails,(unsigned long)rails.worst_samples);
        }
        free(level);
    }
    for(unsigned i=0;i<n;i++)whole&=cell_walk_add(&walk,point[i]);
    return whole;
}
static uint32_t walk_whole;             /* the rows whose every channel is in the walk */
static void plan_walk(void)
{
    cell_walk_begin(&walk);walk_whole=0;
    if(ui_plan==CELL_PLAN_CHANNEL){cell_walk_add(&walk,ui_hz);return;}
    if(ui_plan==CELL_PLAN_PRESETS){for(unsigned i=0;i<CELL_HRF_CHANNELS;i++)cell_walk_add(&walk,cell_hrf_centers[i]);return;}
    /* Known channels first, so a second visit fills its list at once. */
    cell_entry_t *known=heap_caps_malloc(CELL_BOOK_MAX*sizeof(*known),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    unsigned n=known?cell_store_list(CELL_ORDER_LEVEL,CELL_SHOW_ALL,known,CELL_BOOK_MAX):0;
    const uint32_t allowed=ui_plan==CELL_PLAN_ALL?cell_region_rows(cell_region()):1u<<ui_band;
    for(unsigned i=0;i<n && walk.n<48;i++)
        if(cell_rows_at(known[i].hz)&allowed)cell_walk_add(&walk,known[i].hz);
    free(known);
    uint8_t row[32]={(uint8_t)ui_band};
    const unsigned rows=ui_plan==CELL_PLAN_BAND?1:cell_region_walk(cell_region(),CELL_REACH_HACKRF,row);
    for(unsigned i=0;i<rows && !stopping(NULL);i++)if(add_band(row[i]))walk_whole|=1u<<row[i];
}
static void capture_worker(void *unused)
{
    (void)unused;
    if(ui_auto) {
        cell_store_load();
        cell_store_region_refresh();
        plan_walk();
    } else {cell_walk_begin(&walk);cell_walk_add(&walk,ui_hz);walk.gain=gain_db;}
    unsigned round=walk.round;
    if(!stopping(NULL))do {
        uint32_t hz;
        if(!cell_walk_next(&walk,&hz,&gain_db))break;
        if(walk.round!=round) {
            round=walk.round;
            const uint32_t covered=cell_walk_covered(&walk,walk_whole);
            for(unsigned b=0;ui_auto && b<cell_band_total;b++)      /* once round: these were searched whole */
                if(covered>>b&1)cell_store_searched(b,CELL_BY_HACKRF);
        }
        __atomic_store_n(&ui_hz,hz,__ATOMIC_RELEASE);
        __atomic_store_n(&ui_phase,CELL_IQ_RECEIVING,__ATOMIC_RELEASE);
        vTaskPrioritySet(NULL,8);
        capture_once();
        /* ONCE takes a clipped or silent capture a second time by itself. */
        if(!ui_auto && walk.regained && walk.again)continue;
        cell_store_save(false);
        if(!ui_auto || __atomic_load_n(&ui_stop,__ATOMIC_ACQUIRE))break;
        if(ui_plan<CELL_PLAN_PRESETS && complete)continue;
        __atomic_store_n(&ui_phase,CELL_IQ_WAITING,__ATOMIC_RELEASE);
        const int64_t retry_at=esp_timer_get_time()+1000LL*session.wait_ms;
        while(esp_timer_get_time()<retry_at && !stopping(NULL))vTaskDelay(pdMS_TO_TICKS(20));
    } while(!__atomic_load_n(&ui_stop,__ATOMIC_ACQUIRE));
    if(!ui_auto)gain_db=walk.gain;
    cell_store_save(true);
    look_free();
    finished();
#if LS_MODULE_BUILD
    ls_mod_task_exit("cell",false);
#else
    vTaskDelete(NULL);
#endif
}
static bool begin(uint32_t hz,uint32_t sps,uint32_t ms,bool automatic,cell_plan_t plan,unsigned band)
{
    if(hz<600000000 || hz>3800000000u || sps<2000000 || sps>20000000 || ms<20 || ms>1000 || (uint64_t)sps*2*ms/1000>4000000)return false;
    if(cell_monitor_receiver_closing() || !claim())return false;
#if LS_MODULE_BUILD
    if(!ls_mod_hold("cell")){finished();return false;}
#endif
    ui_hz=hz;ui_rate=sps;ui_ms=ms;ui_auto=automatic;ui_plan=plan;ui_band=band;
    cell_session_begin(&session,plan!=CELL_PLAN_CHANNEL);
    LS_SNPRINTF(t_cell_iq_sdcard_cell_session_08lx, session_path,sizeof(session_path),"/sdcard/cell/session_%08lx_%012llx.jsonl",
             (unsigned long)time(NULL),(unsigned long long)esp_timer_get_time());
    __atomic_store_n(&ui_phase,CELL_IQ_RECEIVING,__ATOMIC_RELEASE);
    if(xTaskCreatePinnedToCore(capture_worker,"cell_hrf",6144,NULL,8,NULL,0)!=pdPASS) {
        finished();
#if LS_MODULE_BUILD
        ls_mod_drop("cell");
#endif
        return false;
    }
    return true;
}
bool cell_iq_hackrf_begin(uint32_t hz,uint32_t sps,uint32_t ms)
{return begin(hz,sps,ms,false,CELL_PLAN_CHANNEL,0);}
bool cell_iq_auto_begin(cell_plan_t plan,unsigned band,uint32_t hz)
{
    if(!cell_performance_active() || plan>=CELL_PLANS || band>=cell_band_total)return false;
    if(plan>=CELL_PLAN_PRESETS && !ls_sdcard_mounted())return false;
    if(plan!=CELL_PLAN_CHANNEL)hz=cell_hrf_centers[0];
    return begin(hz,8000000,80,true,plan,band);
}
void cell_iq_stop(void)
{
    portENTER_CRITICAL(&status_lock);
    if(__atomic_load_n(&ui_busy,__ATOMIC_RELAXED)) {
        cell_monitor_iq_closing(true);
        __atomic_store_n(&ui_stop,true,__ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(&status_lock);
}
#if LS_MODULE_BUILD
bool cell_iq_release(void)
{
    if(cell_monitor_busy() || __atomic_load_n(&ui_busy,__ATOMIC_ACQUIRE))return false;
    free(capture);capture=NULL;captured=0;complete=false;replay_expected=0;
    look_free();
    return true;
}
#endif
void cell_iq_get_status(cell_iq_status_t *out)
{
    if(!out)return;
    portENTER_CRITICAL(&status_lock);*out=ui_status;portEXIT_CRITICAL(&status_lock);
    out->busy=__atomic_load_n(&ui_busy,__ATOMIC_ACQUIRE);
    out->stopping=out->busy && __atomic_load_n(&ui_stop,__ATOMIC_ACQUIRE);
    out->phase=out->busy?__atomic_load_n(&ui_phase,__ATOMIC_ACQUIRE):CELL_IQ_IDLE;
    out->active_hz=__atomic_load_n(&ui_hz,__ATOMIC_ACQUIRE);
}
static void read_sd(const char *name,bool emit_data)
{
    size_t n=strlen(name);
    if(!n || n>80 || strstr(name,"..") || strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=n) {
        LS_PUTS(t_cell_iq_cfile_error_invalid_basename, "CFILE ERROR invalid basename");return;
    }
    char path[112];snprintf(path,sizeof(path),"/sdcard/cell/%s",name);
    struct stat st;
    if(stat(path,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size>32*1024*1024){LS_PUTS(t_cell_iq_cfile_error_unavailable, "CFILE ERROR unavailable");return;}
    FILE *f=fopen(path,"rb");if(!f){puts("CFILE ERROR open");return;}
    printf("CFILE BEGIN %lu\n",(unsigned long)st.st_size);
    uint8_t buf[48];size_t got,off=0;uint32_t sum=0;
    while((got=fread(buf,1,sizeof(buf),f))>0) {
        sum=esp_rom_crc32_le(sum,buf,got);
        if(emit_data) {
            static const char hex[]="0123456789abcdef";
            char line[97];
            for(size_t i=0;i<got;i++){line[2*i]=hex[buf[i]>>4];line[2*i+1]=hex[buf[i]&15];}
            line[2*got]=0;
            printf("CF %u %s\n",(unsigned)off,line);
        }
        off+=got;
        if(off%3072==0)vTaskDelay(1);
    }
    bool ok=!ferror(f);if(fclose(f)!=0)ok=false;
    if(ok)printf("CFILE END %u %08lx\n",(unsigned)off,(unsigned long)sum);
    else puts("CFILE ERROR read");
}
/* Replayed samples never enter the book, clock calibration or visit log. */
static void replay_looks(void)
{
    if(!complete || !capture || !replay || captured!=replay_expected) {
        puts("CELLIQ looks needs a verified replay");
        return;
    }
    size_t size=lap_lte_workspace_size();
    void *work=heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    lte_looks_t *result=heap_caps_malloc(sizeof(*result),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    int64_t last=esp_timer_get_time();
    if(!work || !result)puts("CELLIQ no memory for short looks");
    else if(!lap_lte_recording(result,capture,captured/2,rate,work,size,sync_yield,&last))
        puts("CELLIQ short looks need two complete windows");
    else {
        unsigned n=0;
        const lte_looks_cell_t *c;
        while((c=lte_looks_cell(result,n))) {
            printf("LTELOOK pci=%d duplex=%s seen=%u cfo_hz=%d sss_dbfs=%.1f mibs=%u rb=%d ports=%d\n",
                   c->pci,c->tdd?"TDD":"FDD",c->seen,c->cfo_hz,(double)c->sss_dbfs,c->mibs,
                   c->mibs>=2?c->mib.n_rb:0,c->mibs>=2?c->mib.antenna_ports:0);
            n++;
        }
        printf("CELLIQ REPLAY looks=%u confirmed=%u\n",result->looks,n);
    }
    free(result);
    free(work);
}
static int cell_iq_run(int argc,char **argv)
{
    uint32_t hz,sps,ms;
    if(argc==2 && !strcmp(argv[1],"looks")){replay_looks();return 0;}
    if(argc==3 && !strcmp(argv[1],"read")){read_sd(argv[2],true);return 0;}
    if(argc==3 && !strcmp(argv[1],"check")){read_sd(argv[2],false);return 0;}
    uint32_t replay_rate=1920000;
    if((argc==3 || (argc==4 && number(argv[3],&replay_rate) && replay_rate>=2000000 && replay_rate<=20000000)) &&
       !strcmp(argv[1],"replay-begin") && number(argv[2],&ms) && ms>=57600 && ms<=(argc==3?307200u:4000000u) && !(ms&1)) {
        free(capture);capture=ls_mem_plain(heap_caps_malloc(ms,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        captured=0;complete=false;replay=true;replay_expected=capture?ms:0;
        rate=replay_rate;frequency=0;duration_us=0;dropped=0;crc=0;
        puts(capture?"CELLIQ REPLAY READY":"CELLIQ REPLAY NO MEMORY");
    } else if(argc==4 && !strcmp(argv[1],"replay-data") && number(argv[2],&ms)) {
        size_t len=strlen(argv[3]);bool ok=replay && !complete && capture && ms==captured &&
            len>0 && !(len&1) && len<=512 && captured+len/2<=replay_expected;
        for(size_t i=0;ok && i<len;i++)if(!strchr("0123456789abcdefABCDEF",argv[3][i]))ok=false;
        if(ok)for(size_t i=0;i<len;i+=2){char pair[3]={argv[3][i],argv[3][i+1],0};capture[captured++]=(uint8_t)strtoul(pair,NULL,16);}
        LS_PRINTF(t_cell_iq_celliq_replay_s_u, "CELLIQ REPLAY %s %u\n",ok?"DATA":"REJECTED",(unsigned)captured);
    } else if(argc==3 && !strcmp(argv[1],"replay-end") && number(argv[2],&ms)) {
        crc=capture?esp_rom_crc32_le(0,capture,captured):0;
        complete=replay && replay_expected && captured==replay_expected && crc==ms;
        puts(complete?"CELLIQ REPLAY VERIFIED; diagnostic only":"CELLIQ REPLAY INVALID");status();
    } else if(argc==2 && !strcmp(argv[1],"status"))status();
    else if(argc==2 && !strcmp(argv[1],"sync")) {
        cell_iq_status_t *result=heap_caps_calloc(1,sizeof(*result),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(result)analyze(result);
        look_free();
        if(!result || !result->lte_checked)LS_PUTS(msg_cell_iq_ltesync_requires_complete_continuous, "LTESYNC requires complete continuous IQ (1.92 or 2-20 MS/s), >=15 ms and free analysis memory");
        free(result);
    }
    else if(argc==2 && !strcmp(argv[1],"dump"))dump();
    else if(argc==2 && !strcmp(argv[1],"free")) {
        free(capture);capture=NULL;captured=0;complete=false;crc=0;replay_expected=0;status();
    } else if(argc==3 && !strcmp(argv[1],"quarantine")) {
        const char *name=argv[2];size_t n=strlen(name);
        if(n<9 || n>60 || strncmp(name,"hrf_",4) || strcmp(name+n-4,".cu8") || strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.")!=n || strstr(name,"..")) {
            LS_PUTS(msg_cell_iq_celliq_quarantine_requires_a, "CELLIQ quarantine requires a capture basename hrf_*.cu8");return 0;
        }
        char old[128],renamed[140];snprintf(old,sizeof(old),"/sdcard/cell/%s",name);snprintf(renamed,sizeof(renamed),"%s.rejected",old);
        if(rename(old,renamed)!=0){LS_PUTS(t_cell_iq_celliq_quarantine_failed, "CELLIQ quarantine failed");return 0;}
        strncat(old,".json",sizeof(old)-strlen(old)-1);strncat(renamed,".json",sizeof(renamed)-strlen(renamed)-1);
        puts(rename(old,renamed)==0?"CELLIQ capture and metadata quarantined":"CELLIQ capture quarantined; metadata rename failed");
    } else if(argc==5 && !strcmp(argv[1],"capture") &&
        number(argv[2],&hz) && number(argv[3],&sps) && number(argv[4],&ms) &&
        hz>=700000000 && hz<=960000000 && sps>=225001 && sps<=2400000 && ms>=20 && ms<=1000)
        acquire(hz,sps,ms,false);
    else if(argc==5 && !strcmp(argv[1],"hackrf") &&
        number(argv[2],&hz) && number(argv[3],&sps) && number(argv[4],&ms) &&
        hz>=600000000 && hz<=3700000000u && sps>=2000000 && sps<=20000000 &&
        ms>=20 && ms<=1000 && (uint64_t)sps*2*ms/1000<=4000000)
        acquire(hz,sps,ms,true);
    else LS_PUTS(msg_cell_iq_usage_celliq_capture_hz, "usage: celliq capture <Hz 700M-960M> <rate 225001-2400000> <ms 20-1000> | hackrf <Hz 600M-3700M> <rate 2M-20M> <ms 20-1000, max 4MB> | status | dump | sync | looks | free | replay-begin <bytes> [rate 2M-20M]; receiver must be parked");
    return 0;
}
int cell_iq_command(int argc,char **argv)
{
    if(argc>=2 && !strcmp(argv[1],"once")) {
        uint32_t hz,sps,ms;
        if(argc!=5 || !number(argv[2],&hz) || !number(argv[3],&sps) || !number(argv[4],&ms))
            LS_PUTS(t_cell_iq_usage_celliq_once_hz, "usage: celliq once <Hz> <rate> <ms>");
        else puts(cell_iq_hackrf_begin(hz,sps,ms)?"CELLIQ ONCE started":"CELLIQ ONCE unavailable / invalid parameters or busy");
        return 0;
    }
    if(argc==2 && !strcmp(argv[1],"stop")){cell_iq_stop();LS_PUTS(t_cell_iq_celliq_stopping_after_current, "CELLIQ stopping after current save");return 0;}
    if(argc>=2 && !strcmp(argv[1],"auto")) {
        uint32_t hz=739000000,band=0;cell_plan_t plan=CELL_PLANS;
        if(argc==3)plan=!strcmp(argv[2],"all")?CELL_PLAN_ALL:!strcmp(argv[2],"list")?CELL_PLAN_PRESETS:number(argv[2],&hz)?CELL_PLAN_CHANNEL:CELL_PLANS;
        else if(argc==4 && !strcmp(argv[2],"band") && number(argv[3],&band))plan=CELL_PLAN_BAND;
        if(plan==CELL_PLANS)LS_PUTS(t_cell_iq_usage_celliq_auto_hz, "usage: celliq auto <Hz|list|all|band <row>>");
        else puts(cell_iq_auto_begin(plan,band,hz)?"CELLIQ AUTO started":"CELLIQ AUTO unavailable: need performance mode and an idle receiver, and SD for <Hz> or list");
        return 0;
    }
    if(argc==2 && !strcmp(argv[1],"status")) {
        cell_iq_status_t out;cell_iq_get_status(&out);
        LS_PRINTF(fmt_cell_iq_celliq_busy_auto_phase, "CELLIQ busy=%d auto=%d phase=%d attempts=%lu decoded=%lu raw_bytes=%llu message=%s\n",
               out.busy,out.automatic,out.phase,(unsigned long)out.attempts,(unsigned long)out.decoded,(unsigned long long)out.raw_bytes,out.message);
        if(!out.busy) {
            status();
            LS_PRINTF(fmt_cell_iq_celliq_saved_health_api, "CELLIQ saved=%s health=%s api=%04x m0=%lu m4=%lu shortfalls=%lu longest=%lu device_error=%lu\n",
                out.raw_file[0]?out.raw_file:"none",ls_radio_err_name(out.radio_health_result),out.radio_health.usb_api,
                (unsigned long)out.radio_health.m0_count,(unsigned long)out.radio_health.m4_count,
                (unsigned long)out.radio_health.num_shortfalls,(unsigned long)out.radio_health.longest_shortfall,
                (unsigned long)out.radio_health.error);
        }
        return 0;
    }
    if(!claim()){puts("CELLIQ capture busy");return 0;}
    int result=cell_iq_run(argc,argv);
    finished();
    return result;
}
