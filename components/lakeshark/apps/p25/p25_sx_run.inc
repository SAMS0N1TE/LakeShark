/* Dedicated P25 RX. Run on the P25 radio owner under the same mesh hold
 * as LR I/Q.
 * The existing DSD task owns sync, voice policy, call history and audio. */
#include "ls_sx_slope.h"
#include "p25_sx_frontend.h"
/* The channel as the pages draw it: the same pairs the decoder gets. */
static void p25_sx_look(const int16_t *pairs,int n,uint32_t hz)
{
    static EXT_RAM_BSS_ATTR uint8_t look[P25_SPECTRUM_BINS*2];
    static int have;
    if(!pairs || !p25_spectrum_enabled()) {have=0;return;}
    for(int k=0;k<n;k++) {
        look[2*have]=(uint8_t)((pairs[2*k]>>8)+128);
        look[2*have+1]=(uint8_t)((pairs[2*k+1]>>8)+128);
        if(++have<P25_SPECTRUM_BINS)continue;
        have=0;
        (void)p25_spectrum_feed_iq(P25_SPECTRUM_OWNER_RX,look,sizeof(look),hz,LS_SX_VOICE_RATE,
                                   12500,P25.grant_on_traffic,(uint32_t)(esp_timer_get_time()/1000));
    }
}
static void p25_sx_run(void)
{
    _Static_assert(P25_IQ_BLOCK_BYTES>=4*512,"SX scratch space");
    int16_t *pairs=(int16_t *)s_iq_buf;
    P25.lr_iq_active=false;
    P25.iq_level=p25_rx_power=0;
    P25.lora_rx=true;
    P25.lora_wait=false;
    if(rx_lr_bind)rx_lr_bind(RX_P25,true);
    p25_p2_enable(false);
    s_dsd_opts.play_unproven=0;
    s_dsd_opts.erasure_marks=s_dsd_opts.soft_symbols=0;
    while(p25_lr_iq_wanted()) {
        p25_lr_tune_request();
        uint32_t hz=s_tune_freq_hz;
        if(hz<150000000u || hz>959990000u) {
            ls_iq_control_note_tune_result(&s_radio_control,hz,LS_RADIO_ERR_UNSUPPORTED,0);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if(ls_sx_voice_open(hz)!=ESP_OK) {
            P25.lora_wait=true;
            ls_iq_control_receiver_lost(&s_radio_control,LS_RADIO_ERR_BUSY);
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }
        P25.lora_wait=false;
        static EXT_RAM_BSS_ATTR p25_sx_frontend_t fe;
        p25_sx_init(&fe);
        p25_lr_generation_begin();
        bool started=false;
        unsigned bytes=0,audio=0;
        int64_t stamp=esp_timer_get_time();
        while(p25_lr_iq_wanted()) {
            if(p25_lr_tune_request())break;
            SCAN.request_scan=false;
            bool gap=false;
            int n=ls_sx_voice_read(pairs,512,&gap);
            if(n<0)break;
            if(gap){p25_sx_look(NULL,0,0);lr_wf_capture_narrow(hz,NULL,0);}
            if(gap && started) {
                p25_sx_init(&fe);
                p25_decoder_retuned(hz);
            }
            if(!n){vTaskDelay(1);continue;}
            if(!started) {
                s_radio_freq_hz=hz;
                ls_iq_control_note_tune_result(&s_radio_control,hz,LS_RADIO_OK,hz);
                ls_iq_control_set_streaming(&s_radio_control,true,LS_RADIO_OK);
                started=true;
            }
            p25_sx_look(pairs,n,hz);
            lr_wf_capture_narrow(hz,pairs,n);
            unsigned drops=0;
            for(int k=0;k<n;k++) {
                int16_t samples[4];
                int count=p25_sx_demod(&fe,pairs[2*k],pairs[2*k+1],samples);
                for(int j=0;j<count;j++) {
                    if(dsd_ring_push(&s_ring,samples[j]))audio++;
                    else drops++;
                }
            }
            if(drops) {
                portENTER_CRITICAL(&s_acquisition_lock);
                s_acquisition_status.ring_drops+=drops;
                portEXIT_CRITICAL(&s_acquisition_lock);
                p25_decoder_retuned(hz);
            }
            P25.ring_fill=dsd_ring_available(&s_ring);
            P25.iq_level=p25_rx_power=p25_sx_level(&fe);
            bytes+=4*n;
            int64_t now=esp_timer_get_time();
            if(now-stamp>=1000000) {
                P25.iq_bytes_sec=(uint64_t)bytes*1000000/(now-stamp);
                P25.audio_samples_sec=(uint64_t)audio*1000000/(now-stamp);
                bytes=audio=0;stamp=now;
            }
            if(n<511)vTaskDelay(1);
        }
        ls_sx_voice_close();
        lr_wf_capture_narrow(hz,NULL,0);
        p25_spectrum_invalidate();
        P25.iq_level=p25_rx_power=0;
        P25.lora_rssi_dbm=0;
        ls_iq_control_set_streaming(&s_radio_control,false,LS_RADIO_ERR_STOPPED);
        p25_decoder_retuned(s_tune_freq_hz);
        P25.iq_bytes_sec=P25.audio_samples_sec=0;
    }
    P25.lora_rssi_dbm=0;
    P25.lora_wait=false;
}
