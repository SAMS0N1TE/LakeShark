/* Runs on the existing wireless worker. Never takes another app's radio. */
#include "tui/ls_sweep_app.h"
#include "tui/ls_seen.h"
#include "tui/ls_tail.h"
#include "ls_wifi.h"
#include "board/lr2021_survey.h"
#include "board/ls_lora.h"
#include "ls_mesh.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_gps.h"
#include <math.h>
#pragma weak ls_gps_get
#include "ble_link.h"
#include "audio_out.h"
#include "tone.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <stdio.h>
#include <inttypes.h>
#ifndef LS_SWEEP_DIR
#define LS_SWEEP_DIR "/sdcard/sweep"
#endif
extern void ls_wireless_wake(void);
static bool started,sd_loaded,cache_busy,ble_failed;
static int64_t last_scan, motion_us, consumed_scan, retry_us;
static EXT_RAM_BSS_ATTR ls_wifi_scan_ap_t aps[64];
static EXT_RAM_BSS_ATTR ls_sweep_device_t event;
void ls_sweep_wake(void) {ls_wireless_wake();}
static bool reader_foreground;
static uint32_t reader_session; /* RF worker only */
void ls_sweep_reader_foreground(bool on) { __atomic_store_n(&reader_foreground,on,__ATOMIC_RELEASE); }
static bool reader_keep(void) {
    return !ls_mesh_radio_wanted() && (__atomic_load_n(&reader_foreground,__ATOMIC_ACQUIRE) || !ls_mesh_running())
           && reader_session==ls_sweep_reader_session();
}
void ls_sweep_reader_step(void) {
    static int64_t next;
    static EXT_RAM_BSS_ATTR lr_reader_detect_t reader;
    uint32_t session=ls_sweep_reader_session();
    if(session!=reader_session) {next=0;reader_session=session;}
    if(!session || !(ls_lora_caps() & LS_LORA_CAP_CHIP_PROGRAMS)) return;
    int64_t now=esp_timer_get_time();
    if(now<next) return;
    next=now+1000000;
    ls_sweep_reader_status(session,SW_READER_WAIT,NULL);
    if(!reader_keep() || ls_mesh_radio_bg()) return;
    ls_sweep_reader_status(session,SW_READER_LISTEN,NULL);
    bool held=ls_mesh_radio_hold_bg(true);
    /* Give an idle mesh task a chance to park before withdrawing the request. */
    for(unsigned i=0; !held && i<10 && reader_keep(); i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        held=ls_mesh_radio_hold_bg(true);
    }
    if(!held || !reader_keep()) {
        ls_mesh_radio_hold_bg(false);
        ls_sweep_reader_status(session,SW_READER_WAIT,NULL);
        return;
    }
    esp_err_t err=lr20xx_reader_window(esp_timer_get_time()+2000000,reader_keep,&reader);
    ls_mesh_radio_hold_bg(false);
    next=esp_timer_get_time()+3000000;
    ls_sweep_reader_t seen={0};
    if(err==ESP_OK) {
        lr_reader_result_t r=lr_reader_result(&reader);
        if(r.kind==LR_READER_HOPPING) {
            seen.hopping=true;
            seen.channels=(unsigned)__builtin_popcountll(reader.dwell_bins);
            seen.hz=LR_READER_FIRST_HZ+reader.dwell_channel*LR_READER_STEP_HZ;
            seen.seen_us=reader.dwell_seen_us;
        } else if(r.kind==LR_READER_FIXED &&
                  LR_READER_FIRST_HZ+r.channel*LR_READER_STEP_HZ==915750000) {
            seen.channels=1;
            seen.hz=915750000;
            seen.seen_us=reader.fixed_seen_us;
        }
        seen.confidence=r.confidence;
    }
    ls_sweep_reader_status(session,err==ESP_OK?SW_READER_IDLE:SW_READER_ERROR,seen.seen_us?&seen:NULL);
}
/* While SWEEP runs with its sound on, the audio stays up: its clicks and
   alerts came every few seconds, each one woke the parked amp and it parked
   again seconds later, and the LR snapped at those edges (owner 11-28: gone
   with SWEEP's sound muted, back with it on; "leave the amp on for this app").
   The park code is untouched; this is its hold, taken and given back once. */
static bool amp_held;
static void hold_amp(bool on) {if(on!=amp_held) {audio_out_park_hold(on);amp_held=on;}}

void ls_sweep_tick(void) {
    ls_tail_load(); /* the shared "with you" setting, once (NVS on this worker) */
    ls_sweep_status_t s;int64_t now=esp_timer_get_time();ls_sweep_status(&s,now);
    /* A detector app watching Remote ID or SWEEP's categories keeps the scan up. */
    const uint32_t seen=ls_seen_wanted();
    bool need_ble=s.requested || (seen&(LS_SEEN_RID|LS_SEEN_BLE));
    s.requested |= (seen&(LS_SEEN_RID|LS_SEEN_BLE|LS_SEEN_WIFI))!=0;
    if(ls_sweep_reload_pending()) {
        bool ok=ls_sweep_rules_reload();ls_sweep_runtime_status(started,ok?"SD rules reloaded":"Rules rejected / previous rules retained");
    }
    if(s.requested && !started) {
        if(now<retry_us) return;
        if(ble_link_sweep_observer(need_ble)!=ESP_OK) {
            retry_us=now+5000000;
            ls_sweep_runtime_status(false,"BLE start failed / retrying");return;
        }
        /* BLE remains in discovery for the whole SWEEP session. Do not cycle
         * the shared C6 Wi-Fi mode/start/stop every five seconds alongside it.
         * Consume only records supplied by explicit Wi-Fi operations. */
        if(retry_us) {retry_us=0;ls_sweep_runtime_status(false,"BLE recovered");}
        started=true;consumed_scan=0;cache_busy=false;last_scan=now-5000000;
        ls_sweep_runtime_status(false,NULL);
        if(!sd_loaded) {ls_sweep_rules_seed();
            bool ok=ls_sweep_rules_reload();sd_loaded=true;
            ls_sweep_runtime_status(false,ok?"SD rules loaded":"SD rules unavailable/rejected / defaults retained");}
    }
    if(!s.requested && started) {
        hold_amp(false);
        ble_link_sweep_observer(false);retry_us=0;
        started=false;ls_sweep_runtime_status(false,NULL);return;
    }
    if(!started) {hold_amp(false);motion_us=0;retry_us=0;return;}
    {ls_sweep_settings_t set;ls_sweep_settings_get(&set);
     hold_amp(!set.alerts_muted && !audio_is_muted() && audio_volume_get()>0);}
    ls_sweep_transport_stats_t rx;
    bool available=false;
    if(now>=retry_us) {
        available=ble_link_sweep_observer(need_ble)==ESP_OK;
        retry_us=available?0:now+5000000;
    }
    ls_sweep_transport_stats(&rx);
    if(!need_ble) rx.scanning=false;
    if(!available) {ble_failed=true;rx.scanning=false;ls_sweep_runtime_status(false,"BLE unavailable / retrying");}
    else {
        ls_sweep_runtime_status(rx.scanning,ble_failed && rx.scanning?"BLE reception restored":NULL);
        if(rx.scanning) ble_failed=false;
    }
    if(ls_gps_get) {
        ls_gps_state_t g;ls_gps_get(&g);
        bool fix=g.fix && now-g.last_fix_us<5000000;
        float dt=motion_us && now>motion_us?(now-motion_us)/1e6f:0;
        /* Ignore gaps and stationary jitter; speed is receiver-derived. */
        float moved=fix && dt<=2 && isfinite(g.speed_kts) && g.speed_kts>=1?g.speed_kts*.514444f*dt:0;
        ls_sweep_motion(fix,moved,0,now);motion_us=now;
    }
    if(now-last_scan>=5000000) {
        last_scan=now;int64_t seen_us=now;
        int n=ls_wifi_scan_cached(aps,64,&seen_us);
        if(n<0) {
            /* A busy operation gate must not cause continual retries. */
            last_scan=now+55000000;
            cache_busy=true;ls_sweep_runtime_status(rx.scanning,"Wi-Fi cache busy / retry in 60s");
        }
        else {
            if(seen_us>consumed_scan) {
                for(int i=0;i<n;i++) ls_sweep_wifi(aps[i].bssid,aps[i].ssid,aps[i].rssi,seen_us);
                consumed_scan=seen_us;
            }
            if(cache_busy) {cache_busy=false;ls_sweep_runtime_status(rx.scanning,"Wi-Fi cache available / no scan");}
        }
    }
    now=esp_timer_get_time();
    /* Consume alerts even while muted: unmuting never plays a stale backlog. */
    /* A saved hunt target only narrows the sound while SWEEP shows the hunt:
       elsewhere a tracker following you still sounds. */
    if(!snd_test_busy()) {bool click=false;int c=ls_sweep_alert_scoped(now,&click);if(c>=0 && !audio_is_muted() && audio_volume_get()>0) {if(click) snd_sweep_click();else snd_sweep_start(c);}}
    while(ls_sweep_log_event(&event)) {
        FILE *f=fopen(LS_SWEEP_DIR "/alerts.csv","a");
        if(!f) {ls_sweep_runtime_status(rx.scanning,"Alert log unavailable");break;}
        char address[18];ls_sweep_mac_text(address,&event);
        /* No payload, name, GPS fix or Remote ID/operator coordinates. */
        int written=fprintf(f,"%" PRId64 ",%s,%u,%s,%d\n",event.seen_us,ls_sweep_category(event.match.category),event.radio,address,event.rssi);
        int closed=fclose(f);
        ls_sweep_runtime_status(rx.scanning,written<0 || closed?"Alert log write failed":"Alert logged to SD");
    }
}
