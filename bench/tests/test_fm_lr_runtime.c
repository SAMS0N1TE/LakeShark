/* Production FM callback, with a host speaker sink and no hardware. */
#include "ls_test.h"
#include "../../components/lakeshark/apps/fm/app_fm.c"
static ls_radio_endpoint_info_t endpoint;
static bool endpoint_available,calls_busy,scanner_active;
static unsigned actual_retunes;
static bool inject_tune_start,inject_gain_start,injected_start_result;
const app_t *app_current(void){return NULL;}
static int saved_mode=-1;static uint32_t saved_hz;
void settings_set_freq_mode(const app_t *a,int mode,uint32_t hz){(void)a;saved_mode=mode;saved_hz=hz;}
void settings_set_gain(const app_t *a,int gain){(void)a;(void)gain;}
void settings_set_fm_mode(uint32_t mode){(void)mode;}
void scan_engine_stop(void){}
uint32_t aprs_frequency(void){return 144390000u;}
int scan_engine_get_zone(void)
{if(inject_tune_start){inject_tune_start=false;injected_start_result=fm_rx_plan_start();}return 0;}
int scan_channels_count(void){return 0;}
const scan_channel_t *scan_channel_get(int i){(void)i;return NULL;}
int ls_rsel_gain_max(ls_rsel_job_t job)
{(void)job;if(inject_gain_start){inject_gain_start=false;injected_start_result=fm_rx_plan_start();}return 500;}
static bool archive_ready,archive_init_failure;
static int archive_options[CALL_OPTIONS]={1,1,500,30,0,0};
void call_archive_init(void){if(!archive_init_failure)archive_ready=true;}
bool call_archive_ready(void){return archive_ready;}
int call_archive_option(call_option_t option){return archive_options[option];}
void call_archive_set_option(call_option_t option,int value){archive_options[option]=value;}
bool scan_engine_active(void){return scanner_active;}
static bool sweeping, air_scan;
bool scan_engine_sweeping(void) { return sweeping; }
bool fm_air_running(void) { return air_scan; }
bool call_archive_busy(void){return calls_busy;}
ls_radio_err_t ls_radio_endpoint_try_get(const char *id,ls_radio_endpoint_info_t *out)
{if(!endpoint_available||strcmp(id,LS_RADIO_ENDPOINT_RTL_USB))return LS_RADIO_ERR_UNAVAILABLE;*out=endpoint;return LS_RADIO_OK;}
__attribute__((externally_visible)) ls_radio_err_t ls_radio_iq_retune(ls_radio_session_t *session,uint64_t hz,bool fast,uint64_t *actual)
{
    (void)fast;if(session!=s_session)return LS_RADIO_ERR_BUSY;
    actual_retunes++;endpoint.actual_iq.center_hz=hz;endpoint.diagnostic_context_epoch++;
    *actual=hz;return LS_RADIO_OK;
}
__attribute__((externally_visible)) ls_radio_err_t ls_radio_iq_configure(ls_radio_session_t *s,const ls_radio_iq_config_t *in,ls_radio_iq_config_t *out)
{(void)s;(void)in;(void)out;return LS_RADIO_ERR_UNSUPPORTED;}
__attribute__((externally_visible)) ls_radio_err_t ls_radio_iq_set_gain(ls_radio_session_t *s,ls_radio_gain_mode_t mode,int gain,int *actual)
{if(s!=s_session)return LS_RADIO_ERR_BUSY;endpoint.actual_iq.gain_mode=mode;endpoint.actual_iq.gain_tenths_db=gain;
endpoint.diagnostic_context_epoch++;*actual=gain;return LS_RADIO_OK;}
static uint32_t drops;
static int cuts;
void audio_out_squelch_close(void) { cuts++; }
static int writes, peak;
static bool drop_audio;
uint32_t audio_drops_get(void) { return drops; }
void audio_write_mono(const int16_t *p, int n)
{
    writes++;
    if (drop_audio) { drops++; return; }
    for (int i=0;i<n;i++) { int a=abs(p[i]); if(a>peak)peak=a; }
}
bool scan_engine_audio_open(void) { return true; }
LS_CASE(fm_observation_counts_only_supported_dsp_delivery_segments)
{
    s_observation=(ls_iq_observation_t){0};
    s_observation_rate=256000; s_observation_center=155000000;
    s_observation_config_valid=true; FM.mode=FM_MODE_LISTEN;
    fm_observation_delivered(100);
    ls_iq_observation_t snapshot;
    fm_get_iq_observation(&snapshot);
    LS_CHECK(snapshot.known && snapshot.delivered_bytes==FM_IQ_BLOCK_BYTES);
    LS_CHECK(snapshot.first_delivery_us==100 && snapshot.generation==1);
    fm_observation_boundary(LS_IQ_OBS_TUNE);
    s_observation_config_valid=false; /* pending/failed tune cannot earn credit */
    fm_observation_delivered(200);
    fm_get_iq_observation(&snapshot);
    LS_CHECK(!snapshot.accepting && snapshot.delivered_bytes==FM_IQ_BLOCK_BYTES);
    LS_CHECK(snapshot.state==LS_IQ_OBS_TUNE);
    s_observation_config_valid=true; FM.mode=FM_MODE_SCAN;
    fm_observation_delivered(300); /* sweep/settling path is excluded */
    fm_get_iq_observation(&snapshot);
    LS_CHECK(!snapshot.accepting && snapshot.generation==1);
    FM.mode=FM_MODE_LISTEN;
    fm_observation_delivered(400);
    fm_get_iq_observation(&snapshot);
    LS_CHECK(snapshot.accepting && snapshot.generation==2);
    LS_CHECK(snapshot.delivered_bytes==FM_IQ_BLOCK_BYTES && snapshot.first_delivery_us==400);
    fm_observation_boundary(LS_IQ_OBS_READ_ERROR);
    fm_get_iq_observation(&snapshot);
    LS_CHECK(!snapshot.accepting && snapshot.state==LS_IQ_OBS_READ_ERROR);
    fm_observation_boundary(LS_IQ_OBS_STOPPED);
    fm_get_iq_observation(&snapshot);
    LS_CHECK(!snapshot.accepting && snapshot.state==LS_IQ_OBS_STOPPED);
    s_observation_config_valid=false;
}
LS_CASE(fm_mission_allocates_only_psram_on_operator_start_and_records_owner_hooks)
{
    if (s_mission) { heap_caps_free(s_mission); s_mission = NULL; }
    ls_shim_heap_reset(); ls_shim_heap_fail_from(1);
    LS_CHECK(!fm_mission_start("allocation failure") && !s_mission);
    LS_CHECK(ls_shim_heap_call_caps(1) == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    LS_CHECK(ls_shim_heap_call_size(1) <= 4096);
    ls_shim_heap_reset();
    s_observation = (ls_iq_observation_t){0};
    s_observation_rate=256000; s_observation_center=155000000;
    s_observation_config_valid=true; FM.mode=FM_MODE_LISTEN;
    fm_observation_delivered(100); /* Before the operator session. */
    ls_shim_time_set(200); LS_CHECK(fm_mission_start("field"));
    LS_CHECK(ls_shim_heap_call_count() == 1);
    fm_observation_delivered(300);
    ls_shim_time_set(400); fm_observation_boundary(LS_IQ_OBS_TUNE);
    FM.mode=FM_MODE_SCAN; fm_observation_delivered(450); /* Excluded path. */
    FM.mode=FM_MODE_LISTEN; s_observation_center=162550000;
    fm_observation_delivered(500);
    ls_shim_time_set(600); LS_CHECK(fm_mission_stop());
    fm_observation_delivered(700); /* After the operator session. */
    ls_iq_mission_status_t status;
    ls_iq_mission_entry_t entries[5]; size_t n;
    LS_CHECK(fm_mission_snapshot(&status, entries, 5, &n));
    LS_CHECK(!status.active && n == 5 && status.delivered_blocks == 2);
    LS_CHECK(entries[1].at_us == 300 && entries[2].at_us == 400);
    LS_CHECK(entries[2].kind == LS_IQ_MISSION_BOUNDARY && entries[2].state == LS_IQ_OBS_TUNE);
    LS_CHECK(entries[3].configured_center_hz == 162550000);
    LS_CHECK(ls_shim_heap_call_count() == 1); /* No hot-path allocation. */
    ls_shim_heap_fail_from(2); LS_CHECK(fm_mission_start("reuse"));
    LS_CHECK(ls_shim_heap_call_count() == 1 && fm_mission_status(&status));
    LS_CHECK(status.mission_id == 2 && status.active);
    LS_CHECK(fm_mission_stop()); heap_caps_free(s_mission); s_mission = NULL;
    s_observation_config_valid=false; ls_shim_heap_reset();
}
static void scheduler_cleanup(void)
{
    if(s_rx_plan)heap_caps_free(s_rx_plan);
    s_rx_plan=NULL;
    if(s_coverage)heap_caps_free(s_coverage);
    s_coverage=NULL;
    s_plan_request_pending=s_plan_coverage_owned=s_plan_calls_suppressed=s_plan_control_inflight=false;
    s_plan_manual_epoch=s_plan_owner_epoch=0;s_plan_context_epoch=0;
    s_plan_manual_publishers=0;inject_tune_start=inject_gain_start=false;injected_start_result=false;
    s_session=s_plan_session=NULL;s_session_endpoint=NULL;s_lr_session=false;
    endpoint_available=false;calls_busy=scanner_active=false;s_frequency_locked=false;
    fm_lifecycle_test_reset();
}
static void scheduler_ready(void)
{
    scheduler_cleanup();fm_lifecycle_test_reset();LS_CHECK(fm_lifecycle_start());
    ls_shim_time_set(1000);s_session=(ls_radio_session_t *)(uintptr_t)0x1234;s_session_endpoint=LS_RADIO_ENDPOINT_RTL_USB;
    memset(&endpoint,0,sizeof(endpoint));strcpy(endpoint.endpoint_id,LS_RADIO_ENDPOINT_RTL_USB);strcpy(endpoint.owner,"fm");
    endpoint.present=endpoint.leased=endpoint.streaming=endpoint.configured=endpoint.diagnostic_context_known=true;
    endpoint.tuner_model_known=true;endpoint.actual_iq.center_hz=155000000;endpoint.actual_iq.sample_rate_hz=FM_RTL_RATE;
    endpoint.diagnostic_context_epoch=10;endpoint.frequency_range_count=1;
    endpoint.frequency_ranges[0]=(ls_radio_range_t){150000000,170000000};endpoint_available=true;
    FM.mode=FM_MODE_LISTEN;FM.freq_hz=155000000;s_mode_handoff.pending_mode=-1;
    ls_iq_control_reset(&s_radio_control);ls_iq_control_set_initial(&s_radio_control,FM.freq_hz,200,0);
    ls_iq_control_note_tune_result(&s_radio_control,FM.freq_hz,LS_RADIO_OK,FM.freq_hz);
    ls_iq_control_set_streaming(&s_radio_control,true,LS_RADIO_OK);actual_retunes=0;
}
static void scheduler_apply(void)
{
    ls_iq_control_request_t request;LS_CHECK(ls_iq_control_take(&s_radio_control,&request));
    LS_CHECK(fm_rx_plan_control_allowed(&request));fm_observation_boundary(LS_IQ_OBS_TUNE);
    ls_radio_err_t e=ls_iq_control_apply_tune(&s_radio_control,s_session,&request);
    fm_rx_plan_tune_result(&request,e);LS_CHECK(e==LS_RADIO_OK);
}
static uint64_t scheduler_settle(uint64_t base)
{
    ls_radio_iq_read_receipt_t r={.known=true,.context_epoch=endpoint.diagnostic_context_epoch,
        .configured_center_hz=endpoint.actual_iq.center_hz,.nominal_rate_hz=FM_RTL_RATE,
        .transport={.known=true,.fifo_reset_known=true,.epoch=endpoint.diagnostic_context_epoch}};
    r.read_started_us=base+1000;r.read_finished_us=base+2000;
    LS_CHECK(!ls_iq_coverage_accept(s_coverage,&r,FM_IQ_BLOCK_BYTES));
    r.read_started_us=base+50000;r.read_finished_us=base+51000;
    LS_CHECK(!ls_iq_coverage_accept(s_coverage,&r,FM_IQ_BLOCK_BYTES));
    LS_CHECK(s_rx_plan->status.state==LS_RX_PLAN_SETTLING);
    r.read_started_us=base+103000;r.read_finished_us=base+104000;
    LS_CHECK(ls_iq_coverage_accept(s_coverage,&r,FM_IQ_BLOCK_BYTES));
    fm_coverage_block_done(base+104100,true);
    LS_CHECK(s_rx_plan->status.state==LS_RX_PLAN_DWELLING);return base+104100;
}
LS_CASE(fm_scheduler_executes_real_control_queue_post_guard_dwell_and_restore)
{
    scheduler_ready();ls_rx_plan_step_t steps[]={{162550000,1000},{162400000,1000}};
    LS_CHECK(fm_rx_plan_load("actual wrapper",steps,2,1));calls_busy=true;
    LS_CHECK(!fm_rx_plan_start());calls_busy=false;LS_CHECK(fm_rx_plan_start());
    LS_CHECK(s_plan_calls_suppressed);fm_rx_plan_poll();scheduler_apply();
    LS_CHECK(actual_retunes==1 && endpoint.actual_iq.center_hz==162550000);
    uint64_t first=scheduler_settle(1000);
    for(unsigned i=1;i<=100;++i) {
        uint64_t at=first+i*1000;
        ls_radio_iq_read_receipt_t r={.known=true,.context_epoch=endpoint.diagnostic_context_epoch,
            .configured_center_hz=endpoint.actual_iq.center_hz,.nominal_rate_hz=FM_RTL_RATE,
            .read_started_us=at,.read_finished_us=at+100,
            .transport={.known=true,.fifo_reset_known=true,.epoch=endpoint.diagnostic_context_epoch}};
        LS_CHECK(ls_iq_coverage_accept(s_coverage,&r,FM_IQ_BLOCK_BYTES));fm_coverage_block_done(at+200,true);
    }
    LS_CHECK(s_coverage->status.overwritten_intervals>0 && s_rx_plan->status.detail_truncated);
    ls_shim_time_set((int64_t)(first+1000000));
    fm_rx_plan_poll();scheduler_apply();LS_CHECK(actual_retunes==2 && endpoint.actual_iq.center_hz==162400000);
    uint64_t second=scheduler_settle(first+1000000);ls_shim_time_set((int64_t)(second+1000000));
    fm_rx_plan_poll();scheduler_apply();
    LS_CHECK(actual_retunes==3 && endpoint.actual_iq.center_hz==155000000 && FM.freq_hz==155000000);
    LS_CHECK(s_rx_plan->status.state==LS_RX_PLAN_COMPLETED && s_rx_plan->status.restored);
    LS_CHECK(!s_plan_calls_suppressed && !s_coverage->status.active && s_coverage->status.delivered_blocks==102);
    LS_CHECK(s_rx_plan->status.steps[0].delivered_blocks==101 && s_rx_plan->status.steps[1].delivered_blocks==1);
    LS_CHECK(s_rx_plan->status.steps[0].delivered_bytes==101*FM_IQ_BLOCK_BYTES && s_rx_plan->status.steps[0].software_window_us==21100);
    uint64_t nominal=0;LS_CHECK(ls_rx_plan_nominal_us(&s_rx_plan->status.steps[0],&nominal)&&nominal==3232000);
    LS_CHECK(!s_coverage->status.calls_suppressed);
    scheduler_cleanup();
}
LS_CASE(fm_scheduler_manual_override_cancels_admitted_plan_control_without_restore)
{
    scheduler_ready();ls_rx_plan_step_t step={162550000,1000};
    LS_CHECK(fm_rx_plan_load("cancel",&step,1,1)&&fm_rx_plan_start());fm_rx_plan_poll();
    ls_iq_control_request_t request;LS_CHECK(ls_iq_control_take(&s_radio_control,&request));
    lakeshark_fm_frequency_lock(true);
    LS_CHECK(!fm_rx_plan_control_allowed(&request) && actual_retunes==0);
    LS_CHECK(FM.freq_hz==155000000 && s_radio_control.tune_state==LS_IQ_RESULT_EFFECTIVE);
    LS_CHECK(s_rx_plan->status.state==LS_RX_PLAN_CANCELLED && !s_rx_plan->status.restored && !s_plan_calls_suppressed);
    scheduler_cleanup();
}
LS_CASE(fm_scheduler_cancel_before_take_removes_only_its_pending_generation)
{
    scheduler_ready();ls_rx_plan_step_t step={162550000,1000};
    LS_CHECK(fm_rx_plan_load("queue cancel",&step,1,1)&&fm_rx_plan_start());fm_rx_plan_poll();
    fm_rx_plan_intervene();ls_iq_control_request_t request;
    LS_CHECK(!ls_iq_control_take(&s_radio_control,&request));LS_CHECK(actual_retunes==0 && FM.freq_hz==155000000);
    fm_rx_plan_poll();LS_CHECK(!s_plan_request_pending);
    ls_iq_control_request_tune(&s_radio_control,162400000,false);
    LS_CHECK(!ls_iq_control_cancel_tune(&s_radio_control,s_plan_request_generation,NULL));
    LS_CHECK(ls_iq_control_take(&s_radio_control,&request)&&request.center_hz==162400000);
    scheduler_cleanup();
}
LS_CASE(fm_scheduler_rejects_start_inside_real_manual_tune_and_gain_publication)
{
    scheduler_ready();ls_rx_plan_step_t step={162550000,1000};LS_CHECK(fm_rx_plan_load("publication",&step,1,1));
    inject_tune_start=true;injected_start_result=true;
    LS_CHECK(lakeshark_fm_set_freq(162400000));
    LS_CHECK(!injected_start_result && !s_plan_manual_publishers && !s_rx_plan->status.active);
    LS_CHECK(!fm_rx_plan_start()); /* Publication ended; manual tune still pending. */
    ls_iq_control_request_t request;LS_CHECK(ls_iq_control_take(&s_radio_control,&request));
    LS_CHECK(request.center_hz==162400000 && actual_retunes==0);
    LS_CHECK(ls_iq_control_apply_tune(&s_radio_control,s_session,&request)==LS_RADIO_OK);
    inject_gain_start=true;injected_start_result=true;lakeshark_fm_set_gain(300);
    LS_CHECK(!injected_start_result && !s_plan_manual_publishers && !fm_rx_plan_start());
    LS_CHECK(ls_iq_control_take(&s_radio_control,&request) && request.flags==LS_IQ_CONTROL_GAIN);
    LS_CHECK(ls_iq_control_apply_gain(&s_radio_control,s_session,&request)==LS_RADIO_OK);
    LS_CHECK(actual_retunes==1 && FM.freq_hz==162400000 && FM.gain_tenths==300);
    LS_CHECK(fm_rx_plan_start()); /* A later explicit start may use settled manual settings. */
    scheduler_cleanup();
}
LS_CASE(fm_scheduler_inflight_tune_or_restore_keeps_newer_manual_request_and_policy)
{
    for(int restoring=0;restoring<2;++restoring) {
        scheduler_ready();ls_rx_plan_step_t step={162550000,1000};LS_CHECK(fm_rx_plan_load("inflight",&step,1,1)&&fm_rx_plan_start());
        fm_rx_plan_poll();
        if(restoring) {
            scheduler_apply();ls_rx_plan_qualified(s_rx_plan,1001);
            LS_CHECK(fm_rx_plan_stop());ls_shim_time_set(1002);fm_rx_plan_poll();
            LS_CHECK(s_rx_plan->status.state==LS_RX_PLAN_RESTORING);
        }
        ls_iq_control_request_t old;LS_CHECK(ls_iq_control_take(&s_radio_control,&old)&&fm_rx_plan_control_allowed(&old));
        LS_CHECK(s_plan_control_inflight);LS_CHECK(lakeshark_fm_set_freq(162400000));
        LS_CHECK(!s_rx_plan->status.active && !s_plan_calls_suppressed);
        LS_CHECK(ls_iq_control_apply_tune(&s_radio_control,s_session,&old)==LS_RADIO_OK);
        fm_rx_plan_tune_result(&old,LS_RADIO_OK);
        LS_CHECK(s_radio_control.center_hz==162400000 && s_radio_control.tune_state==LS_IQ_RESULT_PENDING);
        ls_iq_control_request_t manual;LS_CHECK(ls_iq_control_take(&s_radio_control,&manual)&&manual.center_hz==162400000);
        LS_CHECK(fm_rx_plan_control_allowed(&manual)&&ls_iq_control_apply_tune(&s_radio_control,s_session,&manual)==LS_RADIO_OK);
        fm_rx_plan_poll();LS_CHECK(endpoint.actual_iq.center_hz==162400000 && FM.freq_hz==162400000);
        LS_CHECK(s_rx_plan->status.state==LS_RX_PLAN_CANCELLED && !s_rx_plan->status.restored);
        LS_CHECK(!s_plan_request_pending && !s_plan_control_inflight && archive_options[CALL_OPT_FM]==1);
        scheduler_cleanup();
    }
}
LS_CASE(fm_manual_publication_releases_on_refusal_and_nested_calls)
{
    scheduler_ready();s_frequency_locked=true;LS_CHECK(!lakeshark_fm_tune(1000)&&!s_plan_manual_publishers);
    LS_CHECK(!lakeshark_fm_set_freq(162400000)&&!s_plan_manual_publishers);s_frequency_locked=false;
    FM.mode=FM_MODE_AIS;LS_CHECK(!lakeshark_fm_tune(1000)&&!s_plan_manual_publishers);
    LS_CHECK(!lakeshark_fm_set_freq(162400000)&&!s_plan_manual_publishers);FM.mode=FM_MODE_LISTEN;
    LS_CHECK(!lakeshark_fm_set_freq(1)&&!s_plan_manual_publishers);
    lakeshark_fm_tune_transient(1);LS_CHECK(!s_plan_manual_publishers);
    fm_rx_plan_publish_begin();LS_CHECK(lakeshark_fm_set_freq(162400000)&&s_plan_manual_publishers==1);
    fm_rx_plan_publish_end();LS_CHECK(!s_plan_manual_publishers);scheduler_cleanup();
}
LS_CASE(fm_scheduler_refuses_existing_operator_sessions_and_preserves_record_options)
{
    scheduler_ready();ls_rx_plan_step_t step={162550000,1000};
    LS_CHECK(fm_rx_plan_load("busy mission",&step,1,1));LS_CHECK(fm_mission_start("operator"));
    LS_CHECK(!fm_rx_plan_start());LS_CHECK(fm_mission_stop());
    LS_CHECK(fm_coverage_start());LS_CHECK(!fm_rx_plan_start());LS_CHECK(fm_coverage_stop());
    LS_CHECK(!fm_rx_plan_record_fm(false)); /* FM active; no policy write. */
    scheduler_cleanup();archive_ready=false;archive_init_failure=false;calls_busy=true;
    LS_CHECK(!fm_rx_plan_record_fm(false)&&archive_options[CALL_OPT_FM]==1);calls_busy=false;
    LS_CHECK(fm_rx_plan_record_fm(false)&&archive_options[CALL_OPT_FM]==0);
    LS_CHECK(archive_options[CALL_OPT_P25]==1&&archive_options[CALL_OPT_MIN_MS]==500&&archive_options[CALL_OPT_DAYS]==30);
    LS_CHECK(fm_rx_plan_record_fm(true)&&archive_options[CALL_OPT_FM]==1);
    archive_ready=false;archive_init_failure=true;LS_CHECK(!fm_rx_plan_record_fm(false));
    archive_init_failure=false;scheduler_cleanup();
    if(s_mission){heap_caps_free(s_mission);s_mission=NULL;}
}
LS_CASE(fm_scheduler_rejects_actual_tuner_bounds_unknown_model_and_changed_lease)
{
    scheduler_ready();ls_rx_plan_step_t step={99000000,1000};LS_CHECK(fm_rx_plan_load("range",&step,1,1));
    LS_CHECK(!fm_rx_plan_start());step.center_hz=162550000;LS_CHECK(fm_rx_plan_load("model",&step,1,1));
    endpoint.tuner_model_known=false;LS_CHECK(!fm_rx_plan_start());endpoint.tuner_model_known=true;
    LS_CHECK(fm_rx_plan_start());endpoint.diagnostic_context_epoch++;
    fm_rx_plan_poll();LS_CHECK(!s_rx_plan->status.active && actual_retunes==0 && !s_rx_plan->status.restored);
    scheduler_cleanup();
}
/* fm_lr_consume also feeds the decoders on the LR path. This test is about
   the listening chain, so those answer and do nothing. */
void call_archive_audio(call_input_t k, uint32_t hz, uint32_t a, uint32_t b, bool c, const int16_t *p, unsigned n)
{ (void)k; (void)hz; (void)a; (void)b; (void)c; (void)p; (void)n; }
void call_archive_gate(call_input_t k, uint32_t hz, bool open) { (void)k; (void)hz; (void)open; }
bool fm_lifecycle_acars_enter(void) { return false; }
void fm_lifecycle_acars_leave(void) {}
int acars_rs_5to3(acars_rs_t *r, const float *in, int n_in, float *out, int cap)
{ (void)r; (void)in; (void)n_in; (void)out; (void)cap; return 0; }
void pocsag_process(pocsag_ctx_t *c, const float *d, int n) { (void)c; (void)d; (void)n; }
bool pocsag_synced(const pocsag_ctx_t *c) { (void)c; return false; }
uint32_t pocsag_n_frames(const pocsag_ctx_t *c) { (void)c; return 0; }
uint32_t pocsag_n_pages(const pocsag_ctx_t *c) { (void)c; return 0; }
uint32_t pocsag_n_cwerr(const pocsag_ctx_t *c) { (void)c; return 0; }
uint32_t pocsag_n_addr(const pocsag_ctx_t *c) { (void)c; return 0; }
uint32_t pocsag_n_msg(const pocsag_ctx_t *c) { (void)c; return 0; }
void flex_process(flex_ctx_t *c, const float *d, int n) { (void)c; (void)d; (void)n; }
bool flex_synced(const flex_ctx_t *c) { (void)c; return false; }
uint32_t flex_n_frames(const flex_ctx_t *c) { (void)c; return 0; }
uint32_t flex_n_pages(const flex_ctx_t *c) { (void)c; return 0; }
uint32_t flex_n_cwerr(const flex_ctx_t *c) { (void)c; return 0; }
int flex_near_min(const flex_ctx_t *c) { (void)c; return 0; }
LS_CASE(lr_callback_gap_backpressure_and_audio_cap)
{
    memset(&FM,0,sizeof(FM)); s_lr_channel=25000; s_lr_hz=162550000;
    fm_lr_init(&s_lr_dsp,s_lr_channel); fm_lr_reset_chain();
    uint8_t iq[1280]; double phase=0; writes=peak=0; drops=0;
    for (int block=0;block<100;block++) {
        for (int i=0;i<320;i++) {
            phase += 1.0; /* extreme deviation exercises peak limit */
            int16_t re=(int16_t)(30000*cos(phase)), im=(int16_t)(30000*sin(phase));
            iq[4*i]=re; iq[4*i+1]=(uint16_t)re>>8;
            iq[4*i+2]=im; iq[4*i+3]=(uint16_t)im>>8;
        }
        fm_lr_consume(NULL,iq,sizeof(iq),true);
    }
    LS_EQ_INT(100,writes); LS_CHECK(peak<=6000); LS_CHECK(peak>0);
    int before=writes;
    fm_lr_consume(NULL,iq,sizeof(iq),false);
    LS_EQ_INT(before,writes); LS_EQ_UINT(1,FM.lr_audio_drops);
    LS_CHECK(!s_lr_dsp.have); LS_CHECK(!FM.squelch_open);
    drop_audio=true; fm_lr_consume(NULL,iq,sizeof(iq),true); drop_audio=false;
    LS_EQ_UINT(2,FM.lr_audio_drops);
    fm_lr_consume(NULL,NULL,0,false);
    LS_CHECK(!s_lr_dsp.have); LS_EQ_INT(0,s_lr_dsp.phase);
    LS_CHECK(!s_dsp.f_deemph && !s_dsp.noise_hp);
    LS_CHECK(!FM.squelch_open);
}

/* Signs carry no level, so the meter is the quieting; and a block cannot be
   moved to another dial the way 125 kHz of LR2021 I/Q can. */
LS_CASE(sx_sign_iq_feeds_the_same_callback)
{
    memset(&FM,0,sizeof(FM)); s_lr_channel=25000; s_lr_hz=FM.freq_hz=162550000; FM.lr_sx=true;
    fm_sx_init(&s_lr_dsp,s_lr_channel); fm_lr_reset_chain(); s_lr_dc_pending=true;
    uint8_t iq[320]; double phase=0; writes=peak=0;
    for (int block=0;block<200;block++) {
        for (int i=0;i<80;i++) {
            phase += 0.4*sin(2*3.14159265*(block*80+i)/31.25);
            const int16_t re=(int16_t)(20000*cos(phase)), im=(int16_t)(20000*sin(phase));
            iq[4*i]=re; iq[4*i+1]=(uint16_t)re>>8; iq[4*i+2]=im; iq[4*i+3]=(uint16_t)im>>8;
        }
        fm_lr_consume(NULL,iq,sizeof(iq),true);
    }
    LS_CHECK(writes>100 && peak>0); LS_CHECK(FM.squelch_open);
    LS_CHECK(FM.iq_level>0.7f && FM.iq_level<=1.0f); LS_CHECK(!s_lr_dsp.dc_block);
    const int before=writes; FM.freq_hz+=5000;
    fm_lr_consume(NULL,iq,sizeof(iq),true);
    LS_EQ_INT(before,writes); LS_CHECK(!FM.squelch_open);
    LS_CHECK(!fm_pan_request(FM.freq_hz,2000,false));
    memset(&FM,0,sizeof(FM)); fm_lr_reset_chain();
}

LS_CASE(manual_marker_lock_survives_an_asynchronous_sweep_exit)
{
    FM.mode=FM_MODE_SCAN; FM.scan_start_hz=150000000; FM.scan_stop_hz=162000000;
    FM.freq_hz=155000000; s_scan_tune_hz=155000000;
    lakeshark_fm_frequency_lock(true);
    LS_EQ_UINT(lakeshark_fm_frequency_lock_hz(),155000000);
    s_scan_tune_hz=0; FM.freq_hz=150012500;
    lakeshark_fm_frequency_lock(true);
    LS_EQ_UINT(lakeshark_fm_frequency_lock_hz(),156000000);
    lakeshark_fm_frequency_lock(false); FM.mode=FM_MODE_LISTEN;
}

#include "sstv.h"
extern void (*fm_sstv_host_tap)(const int16_t *pcm, int n);
static sstv_t s_sstv_rx;
static uint8_t s_sstv_img[320 * 240 * 3];
static int s_sstv_rows, s_sstv_begun, s_sstv_ended;
static bool s_sstv_complete;
static void sstv_on_begin(void *u, const sstv_mode_t *m) { (void)u; (void)m; s_sstv_begun++; s_sstv_rows = 0; }
static void sstv_on_row(void *u, int y, const uint8_t *rgb, int w)
{
    (void)u;
    if (y >= 0 && y < 240 && w == 320) memcpy(s_sstv_img + (size_t)y * 320 * 3, rgb, 320 * 3);
    s_sstv_rows++;
}
static void sstv_on_end(void *u, bool complete, int rows) { (void)u; (void)rows; s_sstv_ended++; s_sstv_complete = complete; }
static void sstv_tap(const int16_t *pcm, int n)
{
    static const int16_t quiet[64];
    if (pcm) { sstv_push(&s_sstv_rx, pcm, n); return; }
    while (n > 0) { const int k = n > 64 ? 64 : n; sstv_push(&s_sstv_rx, quiet, k); n -= k; }
}
static const uint8_t SSTV_BARS[8][3] = { {255,255,255}, {255,255,0}, {0,255,255}, {0,255,0},
                                         {255,0,255}, {255,0,0}, {0,0,255}, {0,0,0} };
static void sstv_card(int x, int y, uint8_t rgb[3])
{
    const int bar = x * 8 / 320;
    const float k = 1.0f - 0.5f * (float)y / 240.0f;
    for (int c = 0; c < 3; ++c) rgb[c] = (uint8_t)(SSTV_BARS[bar][c] * k + 0.5f);
}
static int sstv_clampi(float v) { return v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5f); }
typedef struct {
    double aph, rph, t_ms;
    long emitted, blocks;
    int npairs, drop_every, drop_burst;
    uint8_t blk[1024];
} lr_sstv_tx_t;
static void lr_sstv_tone(lr_sstv_tx_t *t, double hz, double ms)
{
    const double two_pi = 6.283185307179586;
    t->t_ms += ms;
    const long until = llround(t->t_ms * 125.0);
    for (; t->emitted < until; ++t->emitted) {
        t->aph += two_pi * hz / 125000.0;
        if (t->aph > two_pi) t->aph -= two_pi;
        t->rph += two_pi * 3000.0 * (hz > 0 ? sin(t->aph) : 0.0) / 125000.0;
        if (t->rph > two_pi) t->rph -= two_pi;
        if (t->rph < -two_pi) t->rph += two_pi;
        const int16_t re = (int16_t)lrint(12000.0 * cos(t->rph)), im = (int16_t)lrint(12000.0 * sin(t->rph));
        uint8_t *p = t->blk + 4 * t->npairs;
        p[0] = (uint8_t)re; p[1] = (uint8_t)((uint16_t)re >> 8);
        p[2] = (uint8_t)im; p[3] = (uint8_t)((uint16_t)im >> 8);
        if (++t->npairs == 256) {
            const bool spare = !t->drop_every || (t->blocks % t->drop_every) >= t->drop_burst;
            fm_lr_consume(NULL, t->blk, sizeof(t->blk), spare);
            t->blocks++;
            t->npairs = 0;
        }
    }
}
static void lr_sstv_scan(lr_sstv_tx_t *t, double ms, int y, int what)
{
    const double px = ms / 320.0;
    for (int x = 0; x < 320; ++x) {
        uint8_t rgb[3];
        sstv_card(x, y, rgb);
        const float Y = 0.299f * rgb[0] + 0.587f * rgb[1] + 0.114f * rgb[2];
        const float U = 128.0f + (rgb[2] - Y) / 1.772f, V = 128.0f + (rgb[0] - Y) / 1.402f;
        const int v = what == SSTV_SEG_Y ? sstv_clampi(Y) : what == SSTV_SEG_RY ? sstv_clampi(V) : sstv_clampi(U);
        lr_sstv_tone(t, 1500.0 + v * 800.0 / 255.0, px);
    }
}
static double lr_sstv_send(int drop_every, int drop_burst)
{
    const sstv_mode_t *m = sstv_mode_by_vis(8);
    const sstv_sink_t sink = { sstv_on_begin, sstv_on_row, sstv_on_end, NULL };
    sstv_init(&s_sstv_rx, &sink);
    memset(s_sstv_img, 0, sizeof(s_sstv_img));
    s_sstv_rows = s_sstv_begun = s_sstv_ended = 0; s_sstv_complete = false;
    memset(&FM, 0, sizeof(FM));
    FM.mode = FM_MODE_LISTEN; FM.freq_hz = 433500000;
    s_lr_channel = 25000; s_lr_hz = FM.freq_hz;
    fm_lr_init(&s_lr_dsp, s_lr_channel);
    fm_head_sync(true);
    fm_lr_reset_chain();
    fm_sstv_host_tap = sstv_tap;
    static lr_sstv_tx_t t;
    memset(&t, 0, sizeof(t));
    t.drop_every = drop_every; t.drop_burst = drop_burst;
    lr_sstv_tone(&t, 0, 1000);
    lr_sstv_tone(&t, 1500, 700);
    lr_sstv_tone(&t, 1900, 300); lr_sstv_tone(&t, 1200, 10); lr_sstv_tone(&t, 1900, 300);
    lr_sstv_tone(&t, 1200, 30);
    int ones = 0;
    for (int i = 0; i < 7; ++i) { const int b = (m->vis >> i) & 1; ones += b; lr_sstv_tone(&t, b ? 1100 : 1300, 30); }
    lr_sstv_tone(&t, (ones & 1) ? 1100 : 1300, 30);
    lr_sstv_tone(&t, 1200, 30);
    for (int line = 0; line < m->lines; ++line) {
        const bool odd = line & 1;
        lr_sstv_tone(&t, 1200, 9.0);
        lr_sstv_tone(&t, 1500, 3.0);
        lr_sstv_scan(&t, 88.0, line, SSTV_SEG_Y);
        lr_sstv_tone(&t, odd ? 2300 : 1500, 4.5);
        lr_sstv_tone(&t, 1500, 1.5);
        lr_sstv_scan(&t, 44.0, line, odd ? SSTV_SEG_BY : SSTV_SEG_RY);
    }
    lr_sstv_tone(&t, 1500, 300);
    lr_sstv_tone(&t, 0, 1000);
    fm_sstv_host_tap = NULL;
    double err = 0;
    long n = 0;
    for (int y = 2; y < 238; ++y)
        for (int x = 0; x < 320; ++x) {
            const int edge = (x * 8) % 320;
            if (edge < 8 || 320 - edge < 8) continue;
            uint8_t want[3];
            sstv_card(x, y, want);
            const uint8_t *got = s_sstv_img + (size_t)y * 320 * 3 + x * 3;
            for (int c = 0; c < 3; ++c) { err += abs((int)got[c] - (int)want[c]); n++; }
        }
    return n ? err / n : 999;
}

LS_CASE(lr_sstv_robot36_whole_picture_through_the_lr_path)
{
    const double err = lr_sstv_send(0, 0);
    ls_note("ROBOT 36 over LR, no late blocks: rows %d begun %d ended %d complete %d err %.1f drops %lu",
            s_sstv_rows, s_sstv_begun, s_sstv_ended, s_sstv_complete, err, (unsigned long)FM.lr_audio_drops);
    LS_EQ_INT(1, s_sstv_begun);
    LS_CHECK(s_sstv_ended == 1 && s_sstv_complete);
    LS_EQ_INT(240, s_sstv_rows);
    LS_CHECK_MSG(err < 16.0, "mean error %.1f", err);
}

LS_CASE(lr_sstv_robot36_survives_late_blocks)
{
    const double err = lr_sstv_send(1000, 8);
    ls_note("ROBOT 36 over LR, 8 late blocks every 1000: rows %d begun %d ended %d complete %d err %.1f drops %lu",
            s_sstv_rows, s_sstv_begun, s_sstv_ended, s_sstv_complete, err, (unsigned long)FM.lr_audio_drops);
    LS_EQ_INT(1, s_sstv_begun);
    LS_CHECK(s_sstv_ended == 1 && s_sstv_complete);
    LS_EQ_INT(240, s_sstv_rows);
    LS_CHECK_MSG(err < 16.0, "mean error %.1f", err);
    LS_EQ_UINT(0, FM.lr_audio_drops);
}

static int s_sstv_tap_samples;
static void sstv_count_tap(const int16_t *pcm, int n) { (void)pcm; s_sstv_tap_samples += n; }

static void lr_late_setup(fm_mode_t mode)
{
    memset(&FM, 0, sizeof(FM));
    FM.mode = mode; FM.freq_hz = 433500000;
    s_lr_channel = 25000; s_lr_hz = FM.freq_hz;
    fm_lr_init(&s_lr_dsp, s_lr_channel);
    fm_head_sync(true);
    fm_lr_reset_chain();
    s_lr_late_run = 0;
    s_sstv_tap_samples = 0;
}

LS_CASE(lr_late_blocks_drop_past_the_cap_and_without_sstv)
{
    uint8_t iq[1024];
    for (int i = 0; i < 256; i++) {
        const int16_t re = (int16_t)(8000 * cos(i * 0.3)), im = (int16_t)(8000 * sin(i * 0.3));
        iq[4*i] = (uint8_t)re; iq[4*i+1] = (uint8_t)((uint16_t)re >> 8);
        iq[4*i+2] = (uint8_t)im; iq[4*i+3] = (uint8_t)((uint16_t)im >> 8);
    }
    lr_late_setup(FM_MODE_LISTEN);
    fm_sstv_host_tap = sstv_count_tap;
    for (int b = 0; b < 100; b++) fm_lr_consume(NULL, iq, sizeof(iq), false);
    LS_EQ_UINT(100 - FM_LR_LATE_KEEP, FM.lr_audio_drops);
    LS_CHECK(s_sstv_tap_samples > FM_LR_LATE_KEEP * 30);
    fm_lr_consume(NULL, iq, sizeof(iq), true);
    fm_lr_consume(NULL, iq, sizeof(iq), false);
    LS_EQ_UINT(100 - FM_LR_LATE_KEEP, FM.lr_audio_drops);
    fm_sstv_host_tap = NULL;
    lr_late_setup(FM_MODE_LISTEN);
    fm_lr_consume(NULL, iq, sizeof(iq), false);
    LS_EQ_UINT(1, FM.lr_audio_drops);
    lr_late_setup(FM_MODE_AM);
    fm_sstv_host_tap = sstv_count_tap;
    fm_lr_consume(NULL, iq, sizeof(iq), true);
    const int before = s_sstv_tap_samples;
    fm_lr_consume(NULL, iq, sizeof(iq), false);
    LS_EQ_UINT(0, FM.lr_audio_drops);
    LS_CHECK(s_sstv_tap_samples > before);
    fm_sstv_host_tap = NULL;
    lr_late_setup(FM_MODE_AM);
    fm_lr_consume(NULL, iq, sizeof(iq), false);
    LS_EQ_UINT(1, FM.lr_audio_drops);
    FM.mode = FM_MODE_LISTEN;
}

extern unsigned rx_host_blocks, rx_host_gaps;

static unsigned lr_data_run(fm_mode_t mode, int late_every, int late_burst, int blocks)
{
    static uint8_t iq[1024];
    for (int i = 0; i < 256; i++) {
        const int16_t re = (int16_t)(8000 * cos(i * 0.3)), im = (int16_t)(8000 * sin(i * 0.3));
        iq[4*i] = (uint8_t)re; iq[4*i+1] = (uint8_t)((uint16_t)re >> 8);
        iq[4*i+2] = (uint8_t)im; iq[4*i+3] = (uint8_t)((uint16_t)im >> 8);
    }
    lr_late_setup(mode);
    rx_host_blocks = rx_host_gaps = 0;
    for (int b = 0; b < blocks; b++)
        fm_lr_consume(NULL, iq, sizeof(iq), !late_every || b % late_every >= late_burst);
    return rx_host_blocks;
}

LS_CASE(lr_late_blocks_reach_every_data_decoder)
{
    static const fm_mode_t modes[] = { FM_MODE_POCSAG, FM_MODE_FLEX, FM_MODE_ACARS,
                                       FM_MODE_APRS, FM_MODE_SAME, FM_MODE_AIS };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        const unsigned clean = lr_data_run(modes[i], 0, 0, 400);
        const unsigned late = lr_data_run(modes[i], 50, 12, 400);
        ls_note("mode %d: fed %u clean, %u with 12 late blocks every 50, drops %lu, gap resets %u",
                (int)modes[i], clean, late, (unsigned long)FM.lr_audio_drops, rx_host_gaps);
        LS_EQ_UINT(clean, late);
        LS_EQ_UINT(0, FM.lr_audio_drops);
        LS_EQ_UINT(0, rx_host_gaps);
        if (modes[i] != FM_MODE_AIS) LS_CHECK(clean >= 400);
    }
    FM.mode = FM_MODE_LISTEN;
}

LS_CASE(lr_late_data_blocks_drop_past_the_cap)
{
    const unsigned fed = lr_data_run(FM_MODE_POCSAG, 1000, 100, 100);
    LS_EQ_UINT(100 - FM_LR_LATE_KEEP, FM.lr_audio_drops);
    LS_CHECK(rx_host_gaps >= 1);
    const unsigned gaps = rx_host_gaps;
    static uint8_t iq[1024];
    fm_lr_consume(NULL, iq, sizeof(iq), true);
    fm_lr_consume(NULL, iq, sizeof(iq), false);
    LS_EQ_UINT(100 - FM_LR_LATE_KEEP, FM.lr_audio_drops);
    LS_EQ_UINT(gaps, rx_host_gaps);
    LS_CHECK(rx_host_blocks > fed);
    lr_data_run(FM_MODE_LISTEN, 1000, 1, 1);
    LS_EQ_UINT(1, FM.lr_audio_drops);
    FM.mode = FM_MODE_LISTEN;
}

static void explicit_tune_reset(void)
{
    s_mode_handoff=(fm_mode_handoff_t)FM_MODE_HANDOFF_INITIALIZER;
    s_frequency_locked=false; s_scan_tune_hz=0; saved_mode=-1; saved_hz=0;
    FM.mode=FM_MODE_LISTEN; FM.freq_hz=162550000;
    s_mode_freq[FM_MODE_LISTEN]=162550000; s_mode_freq[FM_MODE_ACARS]=131550000;
}

LS_CASE(explicit_tune_after_a_mode_request_wins_on_a_live_receiver)
{
    explicit_tune_reset();
    s_session=(ls_radio_session_t *)&endpoint;
    lakeshark_fm_set_mode(FM_MODE_ACARS);
    LS_CHECK(lakeshark_fm_set_freq(136975000));
    LS_EQ_INT(FM_MODE_LISTEN,FM.mode);
    LS_EQ_UINT(162550000,s_mode_freq[FM_MODE_LISTEN]);
    LS_EQ_UINT(136975000,s_mode_freq[FM_MODE_ACARS]);
    LS_EQ_INT(FM_MODE_ACARS,saved_mode); LS_EQ_UINT(136975000,saved_hz);
    fm_mode_t requested=FM_MODE_LISTEN;
    LS_CHECK(fm_mode_handoff_take(&s_mode_handoff,&requested));
    LS_EQ_INT(FM_MODE_ACARS,requested);
    const uint32_t ex=fm_mode_handoff_take_tune(&s_mode_handoff);
    LS_EQ_UINT(136975000,ex);
    FM.mode=FM_MODE_ACARS;
    LS_EQ_UINT(136975000,fm_mode_landing_freq(ex,0));
    LS_EQ_UINT(0,fm_mode_handoff_take_tune(&s_mode_handoff));
    s_session=NULL; FM.mode=FM_MODE_LISTEN;
}

LS_CASE(explicit_tune_after_a_mode_request_wins_before_the_receiver_opens)
{
    explicit_tune_reset();
    s_session=NULL; s_lr_session=NULL;
    lakeshark_fm_set_mode(FM_MODE_ACARS);
    LS_EQ_INT(FM_MODE_ACARS,FM.mode);
    LS_EQ_UINT(131550000,FM.freq_hz);
    LS_CHECK(lakeshark_fm_set_freq(136725000));
    LS_EQ_UINT(136725000,FM.freq_hz);
    LS_EQ_UINT(162550000,s_mode_freq[FM_MODE_LISTEN]);
    LS_EQ_UINT(136725000,s_mode_freq[FM_MODE_ACARS]);
    fm_mode_t entry=fm_mode_handoff_resolve_entry(&s_mode_handoff,FM_MODE_LISTEN,FM_MODE_LISTEN);
    LS_EQ_INT(FM_MODE_ACARS,entry);
    LS_EQ_UINT(136725000,fm_mode_handoff_take_tune(&s_mode_handoff));
    FM.mode=FM_MODE_LISTEN;
}

LS_CASE(a_plain_tune_still_belongs_to_the_current_mode)
{
    explicit_tune_reset();
    s_session=NULL; s_lr_session=NULL;
    LS_CHECK(lakeshark_fm_set_freq(162400000));
    LS_EQ_UINT(162400000,s_mode_freq[FM_MODE_LISTEN]);
    LS_EQ_UINT(131550000,s_mode_freq[FM_MODE_ACARS]);
    LS_EQ_INT(FM_MODE_LISTEN,saved_mode);
    LS_EQ_UINT(0,fm_mode_handoff_take_tune(&s_mode_handoff));
}

LS_CASE(a_new_mode_request_drops_a_stale_explicit_tune)
{
    explicit_tune_reset();
    s_session=(ls_radio_session_t *)&endpoint;
    lakeshark_fm_set_mode(FM_MODE_ACARS);
    LS_CHECK(lakeshark_fm_set_freq(136975000));
    lakeshark_fm_set_mode(FM_MODE_POCSAG);
    LS_EQ_UINT(0,fm_mode_handoff_take_tune(&s_mode_handoff));
    s_session=NULL; FM.mode=FM_MODE_LISTEN;
}

LS_CASE(a_locked_carrier_and_the_fixed_channel_modes_still_decide_the_landing)
{
    explicit_tune_reset();
    FM.mode=FM_MODE_ACARS; s_frequency_locked=true; s_frequency_lock_hz=136975000;
    LS_EQ_UINT(136975000,fm_mode_landing_freq(136975000,0));
    s_frequency_locked=false;
    FM.mode=FM_MODE_AIS;
    LS_EQ_UINT(AIS_CENTER_HZ,fm_mode_landing_freq(136975000,0));
    FM.mode=FM_MODE_ACARS; s_mode_freq[FM_MODE_ACARS]=0;
    LS_EQ_UINT(FM_FREQ_ACARS,fm_mode_landing_freq(0,0));
    FM.mode=FM_MODE_LISTEN;
}

/* FREQS tunes "136.975 acars" from AIS as mode, then carrier, then lock,
   all before the receive task leaves AIS. The carrier was refused as "not
   AIS's centre", the lock took 162.000 and ACARS landed there. */
LS_CASE(a_tune_from_ais_into_another_mode_lands_on_the_new_carrier)
{
    explicit_tune_reset();
    FM.mode=FM_MODE_AIS; FM.freq_hz=AIS_CENTER_HZ;
    s_session=(ls_radio_session_t *)&endpoint;
    lakeshark_fm_frequency_lock(false);
    lakeshark_fm_set_mode(FM_MODE_ACARS);
    LS_CHECK(lakeshark_fm_set_freq(136975000));
    lakeshark_fm_frequency_lock(true);
    LS_EQ_UINT(136975000,lakeshark_fm_frequency_lock_hz());
    fm_mode_t requested=FM_MODE_LISTEN;
    LS_CHECK(fm_mode_handoff_take(&s_mode_handoff,&requested));
    LS_EQ_INT(FM_MODE_ACARS,requested);
    const uint32_t ex=fm_mode_handoff_take_tune(&s_mode_handoff);
    FM.mode=FM_MODE_ACARS;
    LS_EQ_UINT(136975000,fm_mode_landing_freq(ex,0));
    /* In AIS with nothing pending, AIS still keeps its one centre. */
    explicit_tune_reset();
    FM.mode=FM_MODE_AIS; FM.freq_hz=AIS_CENTER_HZ;
    LS_CHECK(!lakeshark_fm_set_freq(136975000));
    LS_EQ_UINT(AIS_CENTER_HZ,FM.freq_hz);
    /* A request into AIS refuses another carrier before it lands. */
    explicit_tune_reset();
    lakeshark_fm_set_mode(FM_MODE_AIS);
    LS_CHECK(!lakeshark_fm_set_freq(136975000));
    s_session=NULL; s_frequency_locked=false; FM.mode=FM_MODE_LISTEN;
}

/* `rx` prints the HF level only while the HF chain runs: a data mode after
   an SSB session must not keep the last SSB reading. */
LS_CASE(the_hf_level_goes_off_when_another_chain_takes_the_blocks)
{
    lr_data_run(FM_MODE_POCSAG, 0, 0, 1);
    FM.hf_active=true; FM.hf_level_db=-49.6f;
    static uint8_t iq[1024];
    for (int b = 0; b < 4; b++) fm_lr_consume(NULL, iq, sizeof(iq), true);
    LS_CHECK(!FM.hf_active);
    FM.mode=FM_MODE_LISTEN;
}

LS_CASE(lr_broadcast_pan_preserves_the_pilot_and_dial)
{
    const bool was_lr = FM.lr_iq_active;
    FM.lr_iq_active = true;
    FM.mode = FM_MODE_WFM;
    FM.freq_hz = 98500000;
    s_lr_dc_pending = false;
    fm_dsp_init(&s_dsp);
    fm_wfm_reset();
    writes = peak = 0;
    double ph = 0;
    uint8_t iq[1024];
    /* A 19 kHz pilot on a carrier 25 kHz below the capture centre. */
    for (int b = 0; b < 220; ++b) {
        LS_CHECK(fm_pan_request(FM.freq_hz, 25000, false));
        s_lr_feed_hz = pan_target();
        LS_EQ_UINT(98525000, s_lr_feed_hz);
        for (int i = 0; i < 512; ++i) {
            double t = (512*b+i) * 6.283185307179586 / 250000;
            ph += 6.283185307179586 * (.3 * (.09*sin(19000*t) + .35*sin(1000*t)) - .1);
            iq[2*i] = (uint8_t)(int8_t)lrint(60*cos(ph));
            iq[2*i+1] = (uint8_t)(int8_t)lrint(60*sin(ph));
        }
        fm_lr_consume(NULL, iq, sizeof(iq), true);
    }
    fm_wfm_status_t st;
    fm_wfm_status(&st);
    LS_CHECK(st.running && st.pilot && !st.stereo);
    LS_EQ_UINT(98500000, st.hz);
    LS_CHECK(peak > 500 && writes == 220);
    sweeping=true;
    LS_CHECK(!fm_pan_request(FM.freq_hz, 25000, false));
    LS_EQ_UINT(0,pan_target());
    sweeping=false;
    air_scan=true;
    LS_CHECK(!fm_pan_request(FM.freq_hz, 25000, false));
    air_scan=false;
    LS_CHECK(fm_pan_request(FM.freq_hz, 12000000, false));
    LS_EQ_UINT(108000000, pan_target());
    LS_CHECK(fm_pan_request(FM.freq_hz, -12000000, false));
    LS_EQ_UINT(87500000, pan_target());
    LS_CHECK(fm_pan_request(FM.freq_hz, 0, false));
    fm_lr_consume(NULL, iq, sizeof(iq), true);
    LS_EQ_INT(writes, 220);
    fm_lr_consume(NULL, NULL, 0, false);
    FM.lr_iq_active = was_lr;
    FM.mode = FM_MODE_LISTEN;
    writes = peak = 0;
}

LS_CASE(lr_wfm_checked_feed_drops_stale_blocks_and_resets_pilot)
{
    FM.mode = FM_MODE_WFM;
    FM.freq_hz = s_lr_feed_hz = 98500000;
    s_lr_dc_pending = false;
    fm_dsp_init(&s_dsp);
    fm_wfm_reset();
    writes = peak = 0;
    double ph = 0;
    uint8_t data[1024];
    for (int b = 0; b < 220; ++b) {
        for (int i = 0; i < 512; ++i) {
            double t = (512*b+i) * 6.283185307179586 / 250000;
            ph += 6.283185307179586 * .3 * (.09*sin(19000*t) + .35*sin(1000*t));
            data[2*i] = (uint8_t)(int8_t)lrint(60*cos(ph));
            data[2*i+1] = (uint8_t)(int8_t)lrint(60*sin(ph));
        }
        fm_lr_consume(NULL, data, sizeof(data), true);
    }
    fm_wfm_status_t st;
    fm_wfm_status(&st);
    LS_CHECK(st.running && st.pilot && !st.stereo);
    LS_EQ_UINT(st.hz, FM.freq_hz);
    LS_CHECK(peak > 500 && writes == 220);
    s_sql[SQL_WFM] = 100;
    fm_lr_consume(NULL, data, sizeof(data), true);
    LS_CHECK(!FM.squelch_open && writes == 220);
    fm_wfm_status(&st);
    LS_CHECK(st.running && st.pilot);
    s_sql[SQL_WFM] = 0;
    FM.freq_hz += 100000;
    fm_lr_consume(NULL, data, sizeof(data), true);
    LS_EQ_INT(writes, 220);
    fm_lr_consume(NULL, NULL, 0, false);
    fm_wfm_status(&st);
    LS_CHECK(!st.running && !st.pilot && !st.rds.synced);
    FM.mode = FM_MODE_LISTEN;
    writes = peak = 0;
}

LS_CASE(lr_search_requires_a_complete_dwell_and_suppresses_audio)
{
    FM.mode = FM_MODE_WFM;
    fm_band_request(true);
    const uint32_t origin = 98500000;
    FM.freq_hz = s_lr_feed_hz = fm_band_poll(origin, 0, true);
    s_lr_dc_pending = false;
    fm_dsp_init(&s_dsp);
    fm_wfm_reset();
    writes = 0;
    uint8_t data[1024];
    for (int i = 0; i < 512; ++i) {
        double ph = 10*sin(i * 6.283185307179586 / 128);
        data[2*i] = (uint8_t)(int8_t)lrint(60*cos(ph));
        data[2*i+1] = (uint8_t)(int8_t)lrint(60*sin(ph));
    }
    for (int n = 0; n < 2; ++n) {
        for (int k = 0; k < 47; ++k) fm_lr_consume(NULL, data, sizeof(data), true);
        LS_EQ_UINT(fm_band_poll(FM.freq_hz, 100*(n+1), true), 0);
        if (!n) {
            fm_lr_consume(NULL, NULL, 0, false);
            s_lr_dc_pending = false;
        }
    }
    fm_lr_consume(NULL, data, sizeof(data), true);
    LS_EQ_UINT(writes, 0);
    FM.freq_hz = fm_band_poll(FM.freq_hz, 205, true);
    LS_EQ_UINT(FM.freq_hz, FM_BAND_HZ(1));
    fm_band_t band;
    fm_band_snapshot(&band);
    LS_CHECK(band.quality[0] > 90);
    fm_band_request(false);
    LS_EQ_UINT(fm_band_poll(FM.freq_hz, 210, true), origin);
    FM.mode = FM_MODE_LISTEN;
}

LS_CASE(broadcast_search_checks_every_centre_with_lr_and_usb_iq)
{
    const uint32_t origin = 98500000;
    FM.mode = FM_MODE_WFM;
    for (int lr = 0; lr <= 1; ++lr) {
        const int rate = lr ? 250000 : 256000;
        const int pairs = lr ? 512 : 8192;
        ls_rng_t rng;
        ls_rng_seed(&rng, 17);
        fm_band_request(true);
        uint32_t hz = fm_band_poll(origin, 0, true);
        for (int ch = 0; ch < FM_BAND_COUNT; ++ch) {
            LS_EQ_UINT(hz, FM_BAND_HZ(ch));
            FM.freq_hz = hz;
            fm_dsp_init(&s_dsp);
            fm_wfm_reset();
            /* Three modulated carriers including both band edges, one
               off-centre copy and a steady LO. All other channels hiss. */
            bool station = ch == 0 || ch == 95 || ch == 205;
            double amp = station || ch == 96 || ch == 50 ? 48 : 0;
            double phase = 0;
            for (int off = 0; off < 24576; off += pairs) {
                uint8_t iq[16384];
                int16_t pcm[600];
                for (int i = 0; i < pairs; ++i) {
                    double t = 6.283185307179586 * (off + i) / rate;
                    if (amp && ch != 50)
                        phase += 6.283185307179586 / rate *
                            (24000*sin(1540*t) + 6750*sin(19000*t) - (ch == 96 ? 100000 : 0));
                    for (int j = 0; j < 2; ++j) {
                        int noise = (int)(ls_rng_u32(&rng) % 19) - 9;
                        int sample = (int)lrint(amp * (j ? sin(phase) : cos(phase))) + noise;
                        iq[2*i+j] = (uint8_t)(sample + (lr ? 0 : 128));
                    }
                }
                LS_EQ_INT(fm_wfm_block(&s_dsp, lr, hz, iq, 2*pairs, pcm, 600), 0);
            }
            /* Logical clock only. No estimate of tuner time. */
            hz = fm_band_poll(hz, (ch + 1) * 110, true);
        }
        LS_EQ_UINT(hz, origin);
        fm_band_t band;
        fm_band_snapshot(&band);
        LS_CHECK(!band.failed && !band.running && band.checked == FM_BAND_COUNT);
        for (int ch = 0; ch < FM_BAND_COUNT; ++ch)
            LS_EQ_INT(band.quality[ch] > 0, ch == 0 || ch == 95 || ch == 205);
    }
    FM.freq_hz = origin;
    FM.mode = FM_MODE_LISTEN;
}

LS_CASE(lr_recordings_do_not_report_broadcast_metadata)
{
    /* All three fixtures are 125k IQ16LE. Interpolate by two for
       negative controls only. No wideband content can be recovered. */
    const char *files[] = { "data/fsk_rec.iq16le", "../fixtures/sigid_lr_pulses_910525.iq16",
                            "../fixtures/sigid_meshcore_advert_910525_sf7_bw62k5.iq16" };
    for (int k = 0; k < 3; ++k) {
        char path[512] = __FILE__;
        char *slash = strrchr(path, '/');
        if (!slash) slash = strrchr(path, 92);
        if (!slash) { LS_CHECK(slash); return; }
        strcpy(slash + 1, files[k]);
        FILE *fp = fopen(path, "rb");
        LS_CHECK(fp != NULL);
        if (!fp) continue;
        uint8_t raw[1024], iq[1024];
        int prev[2] = {0};
        fm_dsp_init(&s_dsp);
        fm_wfm_reset();
        size_t n;
        int total = 0;
        while ((n = fread(raw, 4, 256, fp))) {
            for (unsigned i = 0; i < n*2; ++i) {
                int x = (int16_t)(raw[2*i] | raw[2*i+1] << 8);
                int pos = (i/2)*4 + i%2;
                iq[pos] = (uint8_t)((x + prev[i%2]) / 512);
                iq[pos+2] = (uint8_t)(x / 256);
                prev[i%2] = x;
            }
            int16_t pcm[44];
            total += fm_wfm_block(&s_dsp, true, 98500000, iq, (int)n*4, pcm, 44);
            fm_wfm_status_t st;
            fm_wfm_status(&st);
            LS_CHECK(!st.rds.ps[0] && !st.rds.rt[0] && !st.stereo);
        }
        LS_CHECK(total > 2000);
        fclose(fp);
        fm_wfm_idle();
    }
}

LS_CASE(receiver_squelch_tracks_the_requested_family_during_handoff)
{
    explicit_tune_reset();
    s_session = (ls_radio_session_t *)&endpoint;
    lakeshark_fm_set_mode(FM_MODE_LISTEN);
    lakeshark_fm_set_squelch(23);
    lakeshark_fm_set_mode(FM_MODE_WFM);
    LS_EQ_INT(0, lakeshark_fm_squelch_get());
    lakeshark_fm_set_squelch(51);
    fm_apply_squelch();
    LS_EQ_INT(23, FM.squelch_tenths);
    lakeshark_fm_set_mode(FM_MODE_AM);
    LS_EQ_INT(0, lakeshark_fm_squelch_get());
    lakeshark_fm_set_squelch(80);
    lakeshark_fm_set_mode(FM_MODE_WFM);
    LS_EQ_INT(51, lakeshark_fm_squelch_get());
    lakeshark_fm_squelch_delta(1);
    LS_CHECK(fm_mode_handoff_take(&s_mode_handoff, &FM.mode));
    fm_apply_squelch();
    LS_EQ_INT(52, FM.squelch_tenths);
    lakeshark_fm_set_mode(FM_MODE_SAME);
    LS_EQ_INT(23, lakeshark_fm_squelch_get());
    lakeshark_fm_set_mode(FM_MODE_POCSAG);
    LS_EQ_INT(23, lakeshark_fm_squelch_get());
    lakeshark_fm_set_mode(FM_MODE_AM);
    LS_EQ_INT(80, lakeshark_fm_squelch_get());
    fm_gate(true);
    cuts = 0;
    fm_gate(false);
    fm_gate(false);
    LS_EQ_INT(1, cuts);
    s_session = NULL;
    explicit_tune_reset();
    s_sql_target = SQL_NFM;
    s_sql[SQL_NFM] = 30;
    s_sql[SQL_WFM] = s_sql[SQL_AM] = 0;
}
