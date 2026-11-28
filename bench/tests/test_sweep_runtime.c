#include "ls_test.h"
#include "ls_sweep_app.h"
#include "board/lr2021_survey.h"
#include "board/ls_lora.h"
#include "ls_wifi.h"
#include "ls_gps.h"
#include "ble_link.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
static bool external_wifi,external_ble,owned_wifi,owned_ble,ble_fail,wifi_fail,muted,busy;
static int scans,cached,starts,stops,sounds,volume=23;
static bool leased;
static int64_t cache_us;
static ls_gps_state_t gps;
void ls_gps_get(ls_gps_state_t *out) {*out=gps;}
void ls_wireless_wake(void) {}
bool ls_wifi_sta_running(void) {return external_wifi;}
bool ls_wifi_running(void) {return false;}
ble_link_state_t ble_link_state(void) {return external_ble || owned_ble?BLE_LINK_SCANNING:BLE_LINK_OFF;}
esp_err_t ble_link_sweep_observer(bool on) {
    if(!on) {if(owned_ble && !external_ble) {stops++;owned_ble=false;}leased=false;return ESP_OK;}
    if(!external_ble && !owned_ble) {starts++;if(ble_fail) return ESP_FAIL;owned_ble=true;}
    leased=true;return ESP_OK;
}
void ls_sweep_transport_stats(ls_sweep_transport_stats_t *out) {memset(out,0,sizeof(*out));out->scanning=external_ble || owned_ble;}
int ls_wifi_scan_cached(ls_wifi_scan_ap_t *out,int cap,int64_t *us) {
    LS_CHECK(cap>=1);cached++;if(wifi_fail) return -1;*us=cache_us?cache_us:esp_timer_get_time();
    *out=(ls_wifi_scan_ap_t){.bssid={0,0x40,0x8c,1,2,3},.rssi=-50};return 1;
}
bool audio_is_muted(void) {return muted;}
/* SWEEP holds the audio up while it sounds: counted, so a test can see it given back. */
static int amp_holds;
void audio_out_park_hold(bool hold) {amp_holds+=hold?1:-1;}
int audio_volume_get(void) {return volume;}
bool snd_test_busy(void) {return busy;}
bool snd_sweep_click(void) {LS_CHECK(!muted && volume==23);sounds++;return true;}
bool snd_sweep_start(int category) {LS_CHECK(!muted && volume==23 && category<SW_CATS);sounds++;return true;}
static bool lr_board, mesh_owner, rf_lease, hopping;
static unsigned reader_windows;
static int fixed_bin;
uint32_t ls_lora_caps(void) {return lr_board?LS_LORA_CAP_CHIP_PROGRAMS:0;}
bool ls_mesh_radio_wanted(void) {return mesh_owner;}
bool ls_mesh_running(void) {return false;}
bool ls_mesh_radio_bg(void) {return false;}
bool ls_mesh_radio_hold_bg(bool on) {rf_lease=on;return true;}
esp_err_t lr20xx_reader_window(int64_t end,lr_survey_keep_t keep,lr_reader_detect_t *out) {
    LS_CHECK(rf_lease && keep());
    reader_windows++;
    lr_reader_init(out);
    for(int i=0;i<60;i++) {
        float row[LR_READER_BINS];
        for(unsigned n=0;n<LR_READER_BINS;n++) row[n]=-110;
        row[hopping?3+2*(i/5):fixed_bin]=-55;
        lr_reader_frame(out,end-1500000+i*25000,row);
    }
    return ESP_OK;
}
LS_CASE(reader_source_runs_only_for_sweep_and_releases_its_lease) {
    ls_sweep_start(true);
    ls_shim_time_set(10000000);ls_sweep_reader_step();
    LS_EQ_UINT(reader_windows,0);
    lr_board=true;mesh_owner=true;ls_sweep_reader_step();
    LS_EQ_UINT(reader_windows,0);
    mesh_owner=false;fixed_bin=54;
    ls_shim_time_set(11000000);ls_sweep_reader_step();
    ls_sweep_status_t s;ls_sweep_status(&s,13000000);
    LS_CHECK(reader_windows==1 && !rf_lease && !s.reader.seen_us);
    fixed_bin=55;ls_shim_time_set(15000000);ls_sweep_reader_step();ls_sweep_status(&s,17000000);
    LS_CHECK(!s.reader.hopping && s.reader.confidence==35 && s.reader.hz==915750000 && s.reader.seen_us==16975000);
    hopping=true;ls_shim_time_set(19000000);ls_sweep_reader_step();ls_sweep_status(&s,21000000);
    LS_CHECK(s.reader.hopping && s.reader.channels==11 && s.reader.hz==907750000 && s.reader.seen_us==20850000);
    uint32_t previous=ls_sweep_reader_session();
    ls_sweep_start(false);ls_sweep_start(true);
    ls_sweep_reader_status(previous,SW_READER_IDLE,&s.reader);
    ls_sweep_status(&s,22000000);
    LS_CHECK(!s.reader.seen_us);
    ls_sweep_start(false);ls_sweep_reader_step();ls_sweep_status(&s,25000000);
    LS_CHECK(reader_windows==3 && !rf_lease && !s.reader.seen_us && s.reader_state==SW_READER_OFF);
    lr_board=false;
}
LS_CASE(runtime_cached_only_ownership_rollback_and_global_mute) {
    scans=cached=starts=stops=sounds=0;volume=23;
    external_wifi=external_ble=owned_wifi=owned_ble=ble_fail=wifi_fail=muted=busy=false;
    ls_sweep_init();ls_sweep_clear();
    ls_sweep_settings_t settings={.version=1,.enabled=15,.receive_only=true};ls_sweep_settings_set(&settings);
    ls_shim_time_set(1000000);
    external_wifi=true;external_ble=true;muted=true;
    ls_sweep_start(true);ls_sweep_tick();LS_CHECK(!owned_wifi && !owned_ble && starts==0 && cached==1 && scans==0);
    ls_sweep_start(false);ls_sweep_tick();LS_CHECK(stops==0 && external_ble && external_wifi);
    external_wifi=false;ls_sweep_start(true);ls_sweep_tick();LS_CHECK(!owned_wifi && !owned_ble && starts==0 && cached==2 && scans==0);
    ls_sweep_start(false);ls_sweep_tick();LS_CHECK(stops==0);
    external_ble=false;ble_fail=true;ls_sweep_start(true);ls_sweep_tick();LS_CHECK(!owned_wifi && !owned_ble && starts==1 && cached==2);
    ls_sweep_start(false);ls_sweep_tick();ble_fail=false;ls_sweep_clear();
    ls_sweep_start(true);ls_sweep_tick();LS_CHECK(!owned_wifi && owned_ble && cached==3 && sounds==0);
    ls_shim_time_set(2000000);muted=false;ls_sweep_tick();LS_CHECK(cached==3 && sounds==0);
    ls_shim_time_set(6000000);ls_sweep_tick();LS_CHECK(cached==4 && sounds==0);
    ls_shim_time_set(32000000);ls_sweep_tick();LS_CHECK(cached==5 && sounds==1 && volume==23 && scans==0);
    ls_sweep_start(false);ls_sweep_tick();LS_CHECK(!owned_wifi && !owned_ble && stops==1 && !ls_sweep_pending());
}
LS_CASE(cache_failure_backs_off_and_idle_sweep_never_scans_for_45_minutes) {
    ls_sweep_clear();ls_sweep_defaults();external_wifi=false;external_ble=true;
    wifi_fail=true;muted=true;scans=cached=0;
    ls_shim_time_set(1000000);ls_sweep_start(true);ls_sweep_tick();LS_CHECK(cached==1);
    for(int i=1;i<60;i++) {ls_shim_time_set(1000000+i*1000000LL);ls_sweep_tick();}
    LS_CHECK(cached==1 && scans==0 && !owned_wifi);
    wifi_fail=false;ls_shim_time_set(61000000);ls_sweep_tick();LS_CHECK(cached==2);
    for(int i=1;i<=540;i++) {ls_shim_time_set(61000000+i*5000000LL);ls_sweep_tick();}
    LS_CHECK(cached==542 && scans==0 && !owned_wifi && volume==23);
    ls_sweep_start(false);ls_sweep_tick();
    for(int i=1;i<=480;i++) {ls_shim_time_set(2761000000LL+i*5000000LL);ls_sweep_tick();}
    LS_CHECK(cached==542 && scans==0 && !owned_wifi); /* 40 minutes OFF */
}
LS_CASE(logging_is_opt_in_and_rules_reload_retains_previous_on_error) {
    ls_sweep_defaults();ls_sweep_clear();ls_sweep_start(true);
    ls_sweep_settings_t s;ls_sweep_settings_get(&s);s.logging=false;ls_sweep_settings_set(&s);
    uint8_t mac[6]={0,0x40,0x8c,1,2,3};ls_sweep_wifi(mac,"no location",-50,1000000);
    ls_sweep_device_t e;LS_CHECK(!ls_sweep_log_event(&e));
    s.logging=true;s.muted=1<<SW_CAMERA;ls_sweep_settings_set(&s);ls_sweep_wifi(mac,"no location",-50,32000000);
    LS_CHECK(ls_sweep_log_event(&e) && e.match.category==SW_CAMERA && e.seen_us==32000000);LS_CHECK(!ls_sweep_log_event(&e));
    ls_test_mkdir(LS_SWEEP_DIR);FILE *f=fopen(LS_SWEEP_DIR "/rules.json","wb");LS_CHECK(f);if(f) {fputs("invalid",f);fclose(f);}
    LS_CHECK(!ls_sweep_rules_reload());ls_sweep_match_t m;LS_CHECK(ls_sweep_parse_wifi(mac,"",&m));
    ls_sweep_start(false);
}

/* An old rules.json on the card: its rows join the shared table (compat reader). */
LS_CASE(old_rules_json_on_the_card_folds_into_the_shared_table) {
    ls_sweep_defaults();ls_test_mkdir(LS_SWEEP_DIR);
    FILE *f=fopen(LS_SWEEP_DIR "/rules.json","wb");LS_CHECK(f);
    if(f) {fputs("[{\"category\":\"CAMERA\",\"label\":\"Card cam\",\"vendor\":\"Shop\",\"ssid\":\"camnet\"}]",f);fclose(f);}
    const uint8_t ap[6]={0x10,0x20,0x30,1,2,3};ls_sweep_match_t m;
    LS_CHECK(!ls_sweep_parse_wifi(ap,"my CAMNET 5",&m));
    LS_CHECK(ls_sweep_rules_reload());
    LS_CHECK(ls_sweep_parse_wifi(ap,"my CAMNET 5",&m) && m.category==SW_CAMERA && !strcmp(m.label,"Card cam") && !strcmp(m.vendor,"Shop"));
    remove(LS_SWEEP_DIR "/rules.json");ls_sweep_defaults();LS_CHECK(!ls_sweep_parse_wifi(ap,"my CAMNET 5",&m));
}

LS_CASE(sweep_mute_preserves_system_volume_and_receive_runtime) {
    ls_sweep_clear();ls_sweep_defaults();external_wifi=external_ble=true;muted=false;busy=false;volume=23;
    ls_sweep_settings_t s={.version=2,.enabled=15,.muted=2,.receive_only=true};LS_CHECK(ls_sweep_settings_set(&s));
    char *on[]={"sweep","mute","on"},*off[]={"sweep","mute","off"};
    ls_shim_time_set(60000000);ls_sweep_start(true);LS_EQ_INT(ls_sweep_command(3,on),0);
    int before=sounds;ls_sweep_tick();LS_CHECK(sounds==before && volume==23 && !muted);
    ls_sweep_status_t status;ls_sweep_status(&status,esp_timer_get_time());LS_CHECK(status.requested && status.running);
    ls_sweep_device_t device;LS_EQ_UINT(ls_sweep_snapshot(&device,1,esp_timer_get_time()),1);
    LS_CHECK(ls_sweep_hunt(device.mac,device.radio,device.address_type));ls_sweep_tick();LS_CHECK(sounds==before);
    LS_EQ_INT(ls_sweep_command(3,off),0);ls_shim_time_set(61000000);ls_sweep_tick();
    LS_CHECK(sounds==before && volume==23 && !muted);
    /* The hunt clicks while SWEEP shows its HUNT view (elsewhere a saved
       target no longer narrows the speaker). */
    ls_shim_time_set(65000000);ls_sweep_hunt_view_seen(65000000);ls_sweep_tick();LS_CHECK(sounds==before+1 && volume==23);ls_sweep_settings_get(&s);LS_CHECK(s.muted==2 && s.enabled==15);
    ls_sweep_start(false);ls_sweep_tick();
}

LS_CASE(gps_movement_uses_fresh_measured_speed_and_no_stale_intervals) {
    ls_sweep_clear();ls_sweep_defaults();external_wifi=external_ble=true;busy=true;
    ls_sweep_settings_t s={.version=2,.enabled=15,.alerts_muted=true,.receive_only=true};ls_sweep_settings_set(&s);
    uint8_t tracker[6]={99,2,3,4,5,6};ls_sweep_match_t m={.category=SW_TRACKER,.state=SW_STATE_SEPARATED};
    ls_shim_time_set(1000000);ls_sweep_start(true);ls_sweep_tick();
    for(int i=0;i<=600;i++) {
        int64_t now=1000000+i*1000000LL;ls_shim_time_set(now);
        gps.fix=true;gps.last_fix_us=now;gps.speed_kts=2;
        ls_sweep_observe(tracker,0,1,-55,&m,now);ls_sweep_tick();
    }
    static ls_sweep_device_t d[LS_SWEEP_CAP];size_t n=ls_sweep_snapshot(d,LS_SWEEP_CAP,601000000);
    bool found=false;float moved=0;
    for(size_t i=0;i<n;i++) if(!memcmp(d[i].mac,tracker,6)) {found=true;LS_CHECK(d[i].with_you);moved=d[i].moved_m;LS_CHECK(moved>=500 && moved<620);}
    LS_CHECK(found);
    gps.last_fix_us=601000000;ls_shim_time_set(620000000);ls_sweep_tick();
    n=ls_sweep_snapshot(d,LS_SWEEP_CAP,620000000);for(size_t i=0;i<n;i++) if(!memcmp(d[i].mac,tracker,6)) LS_CHECK(d[i].moved_m==moved);
    ls_sweep_start(false);ls_sweep_tick();memset(&gps,0,sizeof(gps));busy=false;
}

LS_CASE(shared_feed_owner_departure_recovers_and_release_preserves_replacement) {
    ls_sweep_clear();ls_sweep_defaults();external_ble=true;owned_ble=false;ble_fail=false;muted=true;
    ls_shim_time_set(10000000);ls_sweep_start(true);ls_sweep_tick();LS_CHECK(leased && !owned_ble);
    external_ble=false;int before=starts;ls_sweep_tick();LS_CHECK(owned_ble && starts==before+1);
    owned_ble=false;ble_fail=true;before=starts;ls_sweep_tick();LS_CHECK(starts==before+1);
    ls_shim_time_set(14000000);ls_sweep_tick();LS_CHECK(starts==before+1);
    ble_fail=false;ls_shim_time_set(15000000);ls_sweep_tick();LS_CHECK(owned_ble && starts==before+2);
    external_ble=true;before=stops;ls_sweep_start(false);ls_sweep_tick();LS_CHECK(external_ble && stops==before && !leased);
    owned_ble=false;external_ble=false;ble_fail=true;
    ls_shim_time_set(10000000);ls_sweep_start(true);ls_sweep_tick();ls_sweep_status_t st;ls_sweep_status(&st,10000000);
    LS_CHECK(st.requested && !st.running && strstr(st.status,"failed"));
    ble_fail=false;ls_shim_time_set(15000000);ls_sweep_tick();ls_sweep_status(&st,15000000);LS_CHECK(st.running);
    ls_sweep_start(false);ls_sweep_tick();
}
LS_CASE(identical_cache_timestamp_is_consumed_once_and_busy_does_not_consume) {
    ls_sweep_clear();ls_sweep_defaults();external_ble=true;owned_ble=false;muted=true;wifi_fail=false;cache_us=10000000;
    ls_shim_time_set(10000000);ls_sweep_start(true);ls_sweep_tick();
    ls_sweep_device_t d;LS_EQ_UINT(ls_sweep_snapshot(&d,1,10000000),1);LS_EQ_UINT(d.adverts,1);
    LS_CHECK(ls_sweep_hunt(d.mac,d.radio,d.address_type));
    ls_shim_time_set(15000000);ls_sweep_tick();ls_shim_time_set(20000000);ls_sweep_tick();
    LS_EQ_UINT(ls_sweep_snapshot(&d,1,20000000),1);LS_EQ_UINT(d.adverts,1);LS_EQ_INT(ls_sweep_alert(20000000),-1);
    ls_sweep_runtime_status(true,"Settings active / NVS save failed");ls_shim_time_set(25000000);ls_sweep_tick();
    ls_sweep_status_t st;ls_sweep_status(&st,25000000);LS_CHECK(strstr(st.status,"NVS save failed"));
    wifi_fail=true;cache_us=30000000;ls_shim_time_set(30000000);ls_sweep_tick();
    wifi_fail=false;cache_us=90000000;ls_shim_time_set(90000000);ls_sweep_tick();
    LS_EQ_UINT(ls_sweep_snapshot(&d,1,90000000),1);LS_EQ_UINT(d.adverts,1);LS_CHECK(d.seen_us==90000000);
    ls_sweep_start(false);ls_sweep_tick();ls_sweep_start(true);ls_sweep_tick();
    LS_EQ_UINT(ls_sweep_snapshot(&d,1,90000000),1);LS_EQ_UINT(d.adverts,1);
    ls_sweep_start(false);ls_sweep_tick();cache_us=0;
}
