/* Public control surface. Radio operations stay on the RX path. */
/* The speaker stays powered while TV runs. Sound comes in 100 ms blocks,
 * and parking the codec in a gap clicked the amplifier off and on. The radio
 * voice equalizer is off too: its make-up gain clipped the music. */
static bool tv_amp_held;
static void tv_amp(bool on)
{
    if(on!=tv_amp_held){audio_out_park_hold(on);audio_out_eq_hold(on);tv_amp_held=on;}
}
esp_err_t tv_lab_stop(void)
{
    tv_gate();
    av_reset();rec_close();tv_screen=false;
    tv_amp(false);
    tv_ungate();
    return tv_rx_end();
}
/* Leaving LAKE TV gives its picture memory back: ten 576x324 frames and
 * their turned copies, the JPEG output, the AVC queue and stages and the
 * tile canvas, about 9.5 MB of PSRAM. Held, it left MAP 0.8 MB after one
 * visit to TV. Only once stopped: the receive task is
 * gone and tv_screen is off, so nothing new is queued, and both AVC tasks
 * are given time to finish what they hold; a leased or half-written frame
 * keeps everything for the next leave. Each buffer comes back on the next
 * start (tv_alloc, av_submit, av_convert, the tile decoder). */
bool tv_lab_release(void)
{
    if(tv_running)return false;
    bool idle=false;
    for(int i=0;i<60&&!idle;i++){
        if(i)vTaskDelay(pdMS_TO_TICKS(5));
        idle=__atomic_load_n(&av_head,__ATOMIC_ACQUIRE)==__atomic_load_n(&av_tail,__ATOMIC_ACQUIRE)&&
             __atomic_load_n(&av_producer,__ATOMIC_ACQUIRE)==__atomic_load_n(&av_consumer,__ATOMIC_ACQUIRE);
        if(!idle)continue;
        portENTER_CRITICAL(&frame_lock);
        for(int f=0;f<10;f++)if(frames[f].leases||frames[f].writing)idle=false;
        portEXIT_CRITICAL(&frame_lock);
    }
    if(!idle)return false;
    tv_gate();
    if(tv_running||tv_screen){tv_ungate();return false;}
    /* Both AVC tasks end at their empty queues; a task that does not
       answer in half a second keeps running and keeps the buffers too. */
    if(__atomic_exchange_n(&music_gone,false,__ATOMIC_ACQ_REL))music_task=NULL;
    if(av_task||av_output||music_task){
        __atomic_store_n(&av_task_gone,false,__ATOMIC_RELEASE);
        __atomic_store_n(&av_output_gone,false,__ATOMIC_RELEASE);
        __atomic_store_n(&av_quit,true,__ATOMIC_RELEASE);
        if(av_task)xTaskNotifyGive(av_task);
        if(av_output)xTaskNotifyGive(av_output);
        if(music_task)xTaskNotifyGive(music_task);
        bool gone=false;
        for(int i=0;i<100&&!gone;i++){
            vTaskDelay(pdMS_TO_TICKS(5));
            gone=(!av_task||__atomic_load_n(&av_task_gone,__ATOMIC_ACQUIRE))&&
                 (!av_output||__atomic_load_n(&av_output_gone,__ATOMIC_ACQUIRE))&&
                 (!music_task||__atomic_load_n(&music_gone,__ATOMIC_ACQUIRE));
        }
        if(__atomic_load_n(&av_task_gone,__ATOMIC_ACQUIRE))av_task=NULL;
        if(__atomic_load_n(&av_output_gone,__ATOMIC_ACQUIRE))av_output=NULL;
        if(__atomic_exchange_n(&music_gone,false,__ATOMIC_ACQ_REL))music_task=NULL;
        __atomic_store_n(&av_quit,false,__ATOMIC_RELEASE);
        if(!gone){tv_ungate();return false;}
    }
    uint16_t *pixels[10],*turned[10];
    portENTER_CRITICAL(&frame_lock);
    frame_ready=false;
    for(int f=0;f<10;f++){
        pixels[f]=frames[f].pixels;turned[f]=frames[f].turned;
        frames[f].pixels=frames[f].turned=NULL;
        frames[f].pending=false;frames[f].turn=0;
    }
    portEXIT_CRITICAL(&frame_lock);
    for(int f=0;f<10;f++){heap_caps_free(pixels[f]);heap_caps_free(turned[f]);}
    staging_mask=0;staging_id=-1;
    heap_caps_free(tv_rgb);tv_rgb=NULL;
    heap_caps_free(tv_canvas);tv_canvas=NULL;
    heap_caps_free(av_images);av_images=NULL;
    heap_caps_free(av_q);av_q=NULL;
    heap_caps_free(music_q);music_q=NULL;music_head=music_tail=0;
    heap_caps_free(av_yuv);av_yuv=NULL;
    tv_ungate();
    return true;
}
esp_err_t tv_lab_start(tv_lab_band_t band,uint32_t freq_hz)
{
    if(tv_running)return ESP_ERR_INVALID_STATE;
    if(band!=TV_LAB_915&&band!=TV_LAB_2445)return ESP_ERR_INVALID_ARG;
    if(!freq_hz)freq_hz=(uint32_t)band*1000000u;
    /* Leave room on both sides for the 2.08 Mbps PHY. */
    if(band==TV_LAB_915?(freq_hz<904000000u||freq_hz>926000000u):
       (freq_hz<2402000000u||freq_hz>2481500000u))return ESP_ERR_INVALID_ARG;
    tv_gate();
    esp_err_t err=tv_begin(freq_hz,band==TV_LAB_2445);
    if(err||!tv_running)tv_screen=false;
    else tv_amp(true);
    tv_ungate();
    /* Refused for want of room: what it had got goes back to the other apps. */
    if(err==ESP_ERR_NO_MEM)(void)tv_lab_release();
    return err?err:tv_running?ESP_OK:ESP_FAIL;
}
esp_err_t tv_lab_retune(tv_lab_band_t band,uint32_t freq_hz)
{
    esp_err_t err=tv_lab_stop();
    return err==ESP_OK?tv_lab_start(band,freq_hz):err;
}
void tv_lab_stats(tv_lab_stats_t *out)
{
    if(!out)return;
    tv_gate();
    uint32_t now=(uint32_t)(esp_timer_get_time()/1000);
    tv_rx_counts_t rx;tv_rx_counts(&rx);
    bool live=tv_running&&tv_packets&&(uint32_t)(now-tv_lastms)<tv_knobs.lock_timeout_ms;
    *out=(tv_lab_stats_t){
        .running=tv_running,.locked=live,.muted=tv_silent||audio_is_muted(),
        .sound=live&&sound_blocks&&(uint32_t)(now-tv_audio_ms)<tv_knobs.lock_timeout_ms,
        .clock_valid=live&&tv_h<24&&tv_m<60&&tv_s<60,
        .hour=tv_h,.minute=tv_m,.second=tv_s,
        .freq_hz=rx.freq_hz,.rate_bps=rx.rate_bps,
        .last_packet_ms=tv_lastms,.packets=tv_packets,.missed=tv_missed,.fec_fixes=tv_fixed,
        .full_frames=tv_full,.half_frames=tv_half,.lost_frames=tv_incomplete,.lost_parts=tv_lost,
        .jpeg_errors=tv_decerr,.queue_drops=tv_drop,.audio_blocks=sound_blocks,
        .audio_rms=sound_rms,.audio_crc=sound_last_crc,.audio_samples=sound_last_n,.retunes=rx.retunes,
        .packets_per_s=live?tv_pps:0,.loss_pct=tv_loss_pct,.fps=live?tv_fps:0,.rssi_dbm=live?tv_db*.5f:-200.f
    };
    if(svc_slots){
        out->programme_id=services[selected].number;
        out->clock_valid=live&&mux_gps;
        strlcpy(out->title,services[selected].now,sizeof(out->title));
    }
    tv_ungate();
}

void tv_lab_tape(tv_lab_tape_t *out){if(out){tv_gate();*out=tv_history;tv_ungate();}}
uint32_t tv_lab_fixed_frames(void){return tv_repaired;}
bool tv_lab_air(tv_lab_air_t *out){
    tv_rx_counts_t rx;tv_rx_counts(&rx);
    *out=rx.air;return rx.air.serial!=0;
}
void tv_lab_sorts(uint32_t out[TV_SORTS]){memcpy(out,tv_sorts,sizeof(tv_sorts));}
uint32_t tv_lab_tune_ms(void){return tv_first_ms?tv_first_ms-tv_started:0;}
/* TV's own mute. The board's mute is read live at every write: taken in
 * here, unmuting the board while TV played left it silent. */
void tv_lab_mute(bool on){tv_gate();tv_silent=on;tv_ungate();}

#include "tv_services.inc"
