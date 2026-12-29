/* Fake receivers exercise the production worker and evidence engine. */
#include "ls_test.h"
#include "../../components/apps/tui/ls_drone_watch.c"

static uint32_t pref=SETTINGS_DRONE_WATCH_DEFAULT|1u; /* tests run the watch on */
static bool mesh,foreground,background,lease,present=true,rx,unsupported,scan_ok=true;
static uint32_t caps=LS_LORA_CAP_LORA|LS_LORA_CAP_RSSI_INST|LS_LORA_CAP_RX_WIDE|LS_LORA_CAP_BAND_1G5_2G5;
static unsigned releases,notices,approaches,configs,reads,radio_releases;
static bool accept=true,attached=true,dc_only;
static int activity;
static ls_lora_cfg_t radio_cfg={.freq_hz=910525000,.sf=7,.bw_hz=62500};
uint32_t settings_get_drone_watch(void) {return pref;}
bool settings_set_drone_watch(uint32_t p) {if(!settings_drone_watch_valid(p))return false;pref=p;return true;}
bool ls_mesh_running(void) {return mesh;}
bool ls_mesh_radio_wanted(void) {return foreground;}
bool ls_mesh_radio_bg(void) {return background;}
static unsigned refusals; /* MeshCore says no this often before it lets go */
bool ls_mesh_radio_hold_bg(bool on) {if(!on) {lease=false;releases++;return true;}lease=!foreground && !background && !refusals;if(refusals)refusals--;return lease;}
bool ls_lora_present(void) {return present;}
uint32_t ls_lora_caps(void) {return caps;}
const ls_lora_cfg_t *ls_lora_cfg(void) {return &radio_cfg;}
void ls_lora_cfg_default(ls_lora_cfg_t *c) {*c=(ls_lora_cfg_t){.freq_hz=910525000,.sf=7,.bw_hz=62500};}
bool ls_lora_is_receiving(void) {return rx;}
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c) {
    LS_CHECK(lease);configs++;radio_cfg=*c;rx=false;
    return unsupported && c->freq_hz>=2400000000u?ESP_ERR_NOT_SUPPORTED:ESP_OK;
}
esp_err_t ls_lora_receive(void) {LS_CHECK(lease);rx=true;return ESP_OK;}
int ls_lora_activity(float *r) {LS_CHECK(lease);*r=-65;return activity;}
esp_err_t ls_lora_scan_begin(uint32_t lo,uint32_t hi) {(void)lo;(void)hi;LS_CHECK(lease);return ESP_OK;}
int ls_lora_scan_pass(float *out,int n,bool *done) {LS_CHECK(lease);for(int i=0;i<n;i++)out[i]=-110;*done=true;return scan_ok?n:0;}
esp_err_t ls_lora_scan_end(void) {LS_CHECK(lease);return ESP_OK;}
void ls_seen_drone(unsigned b,unsigned c,unsigned r,int dbm,unsigned h,int64_t us) {(void)b;(void)c;(void)r;(void)dbm;(void)h;(void)us;}
void ls_seen_observe(const uint8_t *a,uint8_t t,uint8_t s,uint8_t c,int r,bool v,bool f,uint8_t sec,int64_t us) {(void)a;(void)t;(void)s;(void)c;(void)r;(void)v;(void)f;(void)sec;(void)us;}
bool ls_seen_drone_watch(uint64_t id,int rssi,bool calibrated,unsigned band,bool approaching,int64_t us) {
    LS_CHECK(id && rssi<=0 && band && us>=0);if(!accept)return false;notices++;approaches+=approaching;return true;
}
ls_radio_err_t ls_radio_acquire(const char *owner,const ls_radio_requirements_t *req,ls_radio_session_t **out) {
    LS_CHECK(!strcmp(owner,"drone-watch") && req->min_hz>UINT32_MAX && req->required_caps==LS_RADIO_RX_IQ_U8);
    if(!attached)return LS_RADIO_ERR_UNAVAILABLE;*out=(ls_radio_session_t *)(uintptr_t)1;return LS_RADIO_OK;
}
ls_radio_err_t ls_radio_iq_configure(ls_radio_session_t *s,const ls_radio_iq_config_t *req,ls_radio_iq_config_t *actual) {(void)s;*actual=*req;return LS_RADIO_OK;}
ls_radio_err_t ls_radio_iq_set_gain(ls_radio_session_t *s, ls_radio_gain_mode_t mode, int db, int *actual)
{
    (void)s; (void)mode; if (actual) *actual = db; return LS_RADIO_OK;
}
ls_radio_err_t ls_radio_iq_start(ls_radio_session_t *s) {(void)s;return LS_RADIO_OK;}
ls_radio_err_t ls_radio_iq_stop(ls_radio_session_t *s) {(void)s;return LS_RADIO_OK;}
void ls_radio_release(ls_radio_session_t *s) {(void)s;radio_releases++;}
const char *ls_radio_err_name(ls_radio_err_t err) {(void)err;return "unavailable/busy";}
ls_radio_err_t ls_radio_iq_retune(ls_radio_session_t *s,uint64_t hz,bool fast,uint64_t *actual) {(void)s;(void)fast;*actual=hz;return LS_RADIO_OK;}
ls_radio_err_t ls_radio_iq_read(ls_radio_session_t *s,void *dst,size_t bytes,uint32_t timeout,size_t *got) {
    (void)s;LS_CHECK(timeout<=5);reads++;
    if(!attached) {*got=0;return LS_RADIO_ERR_DISCONNECTED;}
    uint8_t *d=dst;for(size_t i=0;i<bytes/2;i++) {double a=50+25*cos(6.283185307179586*15625*i/2000000), phase=dc_only?0:6.283185307179586*200000*i/2000000;d[2*i]=(uint8_t)(127.5+a*cos(phase));d[2*i+1]=(uint8_t)(127.5+a*sin(phase));}
    *got=bytes;return LS_RADIO_OK;
}
static unsigned link_calls, reader_turns;
static int64_t sampling_end;
static esp_err_t survey_error;
static lr_link_window_t sample;
ls_lora_chip_t ls_lora_chip(void) {return caps&LS_LORA_CAP_CHIP_PROGRAMS?LS_LORA_CHIP_LR20XX:LS_LORA_CHIP_SX126X;}
void ls_sweep_reader_step(void) {LS_CHECK(!lease);reader_turns++;}
esp_err_t lr20xx_link_window(lr_link_detect_t *link,lr_link_cursor_t *c,int64_t end,
                             lr_survey_keep_t keep,lr_link_window_t *out) {
    LS_CHECK(lease && keep() && end<turn_at+(int64_t)cfg.slice_ms*1000);
    LS_CHECK(view.running[LS_DW_ELRS900] && strstr(view.reason[LS_DW_ELRS900],"LoRa CAD")); /* what the page shows meanwhile */
    link_calls++;
    sampling_end=end;
    *out=sample;
    return survey_error;
}
static unsigned hop_ch;
static void reset(void) {
    ls_shim_time_set(0);survey_error=ESP_OK;link_calls=reader_turns=0;link_retry_us=0;link_cursor=(lr_link_cursor_t){0};
    release();refusals=0;ls_dronelink_tick(false,0);ls_rid_clear();
    memset(&wide,0,sizeof(wide));memset(tracks,0,sizeof(tracks));memset(evidence,0,sizeof(evidence));memset(&view,0,sizeof(view));
    mesh=foreground=background=lease=unsupported=rx=false;scan_ok=present=accept=attached=true;
    memset(&hops,0,sizeof(hops));hop_ch=0;elrs_level=0;
    memset(&elrs,0,sizeof(elrs));memset(&burst24,0,sizeof(burst24));
    dc_only=false;activity=0;notices=approaches=releases=configs=reads=radio_releases=0;
    pref=SETTINGS_DRONE_WATCH_DEFAULT|1u;turn=LS_DW_SOURCES;turn_at=cycle_at=rid_at=elrs_hop_at=legacy_poll_at=0;
    elrs_channel=elrs_sf=fpv_channel=0;fallback=false;legacy=false;notice_fn=NULL;
    caps=LS_LORA_CAP_LORA|LS_LORA_CAP_RSSI_INST|LS_LORA_CAP_RX_WIDE|LS_LORA_CAP_BAND_1G5_2G5;
    radio_cfg=(ls_lora_cfg_t){.freq_hz=910525000,.sf=7,.bw_hz=62500};
    char text[4096];FILE *f=fopen(DRONE_DEFAULTS,"rb");LS_CHECK(f);size_t n=fread(text,1,sizeof(text),f);fclose(f);
    LS_CHECK(ls_drone_watch_configure(text,n));
}
static ls_drone_watch_entry_t entries[LS_DW_ENTRIES];
static size_t snapshot(void) {return ls_drone_watch_snapshot(entries,LS_DW_ENTRIES);}
static void quiet(float *row,size_t n) {for(size_t i=0;i<n;i++)row[i]=-110;}
static void hopper(unsigned events,bool fixed,int64_t cadence) {
    float r[71];quiet(r,71);ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,1000000);
    for(unsigned i=0;i<events;i++) {
        int64_t t=1100000+i*cadence;
        quiet(r,71);ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,t-1000);
        r[fixed?30:(i*7)%60]=-55;ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,t);
    }
}
/* One ELRS 2.4 hop: the next channel of the 80, as a real link moves. */
static void hop24(float dbm,int64_t us) {
    ls_drone_watch_elrs24(2400400000u+hop_ch%80*1000000u,0,0,us-1);     /* the look between, at another factor */
    ls_drone_watch_elrs24(2401400000u+hop_ch%80*1000000u,1,dbm,us);hop_ch+=2;
}
/* 250 ms looks where the rule itself wants them. */
static void looks24(unsigned n,int64_t *us,bool (*heard)(unsigned channel,unsigned sf),float dbm) {
    while(n--)ls_drone_watch_elrs24(2400400000u+elrs_channel*1000000u,elrs_sf,heard(elrs_channel,elrs_sf)?dbm:0,*us+=250000);
}
static unsigned dice;
static bool luck(unsigned percent) {dice=dice*1103515245u+12345u;return (dice>>16)%100<percent;}
static bool one_node(unsigned channel,unsigned sf) {return channel==12 && sf==2;}
static bool wifi(unsigned channel,unsigned sf) {(void)channel;(void)sf;return luck(30);}
static bool link24(unsigned channel,unsigned sf) {(void)channel;return sf==1 && luck(21);}     /* 250 Hz: heard in 21 % of the looks at its factor */
LS_CASE(hopper_requires_bursts_cadence_and_many_channels) {
    reset();hopper(12,true,20000);LS_EQ_INT(snapshot(),0);
    reset();hopper(12,false,20000);LS_EQ_INT(snapshot(),1);
    LS_EQ_INT(entries[0].source,LS_DW_HOPPER900);LS_EQ_INT(entries[0].confidence,LS_DW_POSSIBLE);
    reset();float r[71];quiet(r,71);ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,1000000);
    r[20]=-50;for(unsigned i=0;i<30;i++)ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,1100000+i*20000);
    LS_EQ_INT(snapshot(),0); /* steady single LoRa node */
    reset();int64_t t=1100000;quiet(r,71);ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,1000000);
    for(unsigned i=0;i<20;i++) {quiet(r,71);ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,t-1000);r[i*3%65]=-50;ls_drone_watch_spectrum(LS_DW_HOPPER900,r,71,860000000,930000000,t);t+=i%2?10000:90000;}
    LS_EQ_INT(snapshot(),0);
}
/* So many sweeps from `t` on, each second one with a signal in `width` bins. */
static int64_t sweep24(unsigned start,unsigned width,unsigned sweeps,int64_t t) {
    float r[84];
    for(unsigned k=0;k<sweeps;k++,t+=42000) {
        quiet(r,84);if(k&1)for(unsigned i=start;i<start+width;i++)r[i]=-60;
        ls_drone_watch_spectrum(LS_DW_WIDE24,r,84,2400000000u,2483500000u,t);
    }
    return t;
}
/* The wide source makes no entry and no alert: it keeps its sweeps for the page, a round of them at a time. */
LS_CASE(wide_sweeps_are_kept_for_the_page) {
    lap_wide_t w;int64_t last;
    reset();const unsigned first=ls_drone_watch_wide(&w,&last);
    int64_t t=sweep24(48,18,30,1000000);
    LS_EQ_UINT(ls_drone_watch_wide(&w,&last),first);LS_EQ_UINT(w.rows,30);LS_EQ_UINT(w.bins,84);LS_EQ_INT(last,t-42000);
    LS_CHECK(lap_wide_held(&w,47,50)<-90 && lap_wide_held(&w,66,50)<-90);
    LS_EQ_INT(lap_wide_held(&w,48,50),-60);LS_EQ_INT(lap_wide_held(&w,65,50),-60);LS_CHECK(lap_wide_held(&w,48,60)<-90);
    /* The radio's next turn begins a new round, a short pause does not. */
    t=sweep24(48,18,4,t+500000);LS_EQ_UINT(ls_drone_watch_wide(&w,&last),first);LS_EQ_UINT(w.rows,34);
    t=sweep24(48,18,1,t+8000000);LS_EQ_UINT(ls_drone_watch_wide(&w,&last),first+1);LS_EQ_UINT(w.rows,1);
    /* A turn that was cut short goes on with the next one. */
    t=sweep24(48,18,5,t+8000000);LS_EQ_UINT(ls_drone_watch_wide(&w,&last),first+1);LS_EQ_UINT(w.rows,6);
    /* With this source alone there is no pause: full is full. */
    sweep24(48,18,LS_DW_WIDE_FULL-6,t);LS_EQ_UINT(ls_drone_watch_wide(&w,&last),first+1);LS_EQ_UINT(w.rows,LS_DW_WIDE_FULL);
    sweep24(48,18,1,t+42000*LS_DW_WIDE_FULL);LS_EQ_UINT(ls_drone_watch_wide(&w,&last),first+2);LS_EQ_UINT(w.rows,1);
    LS_EQ_INT(snapshot(),0);LS_EQ_INT(notices,0);
    char *list[]={"drones","list"};LS_EQ_INT(ls_drone_watch_command(2,list),0);
}
LS_CASE(elrs24_one_node_or_wifi_never_makes_a_link) {
    int64_t us=1000000;
    reset();looks24(4000,&us,one_node,-60);LS_EQ_INT(snapshot(),0);
    /* Hopping but in the noise (the board saw -93..-97 dBm from Wi-Fi). */
    reset();for(unsigned i=0;i<40;i++)hop24(-95,1000000+i*10000);LS_EQ_INT(snapshot(),0);
    /* Answers on many channels and at every spreading factor: shown, and never a drone, an alert or a count. */
    us=1000000;reset();dice=7;
    for(unsigned i=0;i<100;i++) {looks24(40,&us,wifi,-60);size_t n=snapshot();if(n)LS_EQ_INT(entries[0].confidence,LS_DW_SEEN);}
    LS_EQ_INT(snapshot(),1);LS_EQ_INT(notices,0);
}
LS_CASE(elrs24_answers_at_one_factor_are_a_link) {
    int64_t us=1000000;
    reset();dice=7;looks24(400,&us,link24,-70);
    LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].confidence,LS_DW_LIKELY);LS_EQ_INT(notices,1);
    /* An hour later one answer is one answer. */
    us+=3600000000LL;dice=7;looks24(12,&us,link24,-70);ls_drone_watch_step(us);
    LS_EQ_INT(ls_drone_watch_count(),0);LS_EQ_INT(notices,1);
    /* A few answers are shown as a signal at once. */
    reset();for(unsigned i=0;i<4;i++)hop24(-70,1000000+i*10000);
    LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].confidence,LS_DW_SEEN);LS_EQ_INT(notices,0);
}
LS_CASE(elrs24_preamble_activity_and_disabled_source) {
    reset();for(unsigned i=0;i<4;i++)hop24(-66,1000000+i*1000);LS_EQ_INT(snapshot(),1);
    uint64_t id=entries[0].id;hop24(-60,2000000);
    LS_EQ_INT(snapshot(),1);LS_CHECK(entries[0].id==id && entries[0].peak_dbm==-60);
    LS_CHECK(entries[0].confidence!=LS_DW_CONFIRMED);
    ls_drone_watch_source_enable(LS_DW_ELRS24,false);hop24(-60,3000000);LS_EQ_INT(snapshot(),1);
    ls_drone_watch_elrs24(2300000000u,1,-60,3000000);LS_EQ_INT(snapshot(),1);
}
LS_CASE(analog_line_rate_signature_rejects_cw_and_noise) {
    reset();float p[1024];
    for(unsigned i=0;i<1024;i++)p[i]=100+50*cosf(6.283185307f*15625*i/200000);
    LS_CHECK(ls_drone_watch_video(p,1024,200000));
    ls_drone_watch_analog(35,p,1024,200000,-44,false,1000000);LS_EQ_INT(snapshot(),1);
    LS_CHECK(!strcmp(entries[0].channel,"R4 5769"));LS_CHECK(entries[0].centre_hz==5769000000ULL && !entries[0].calibrated);
    for(unsigned i=0;i<1024;i++)p[i]=100;LS_CHECK(!ls_drone_watch_video(p,1024,200000));
    for(unsigned i=0;i<1024;i++)p[i]=100+50*cosf(6.283185307f*22000*i/200000);LS_CHECK(!ls_drone_watch_video(p,1024,200000));
    for(unsigned i=0;i<1024;i++)p[i]=100+50*cosf(6.283185307f*15734*i/200000);LS_CHECK(ls_drone_watch_video(p,1024,200000));
    p[1]=NAN;LS_CHECK(!ls_drone_watch_video(p,1024,200000));
}
LS_CASE(trend_history_rate_and_alert_cooldown) {
    reset();for(int i=0;i<45;i++)hop24(i<12?-80:-92+i,1000000+(int64_t)i*1000000);
    LS_EQ_INT(snapshot(),1);LS_CHECK(entries[0].db_per_10s>9 && entries[0].db_per_10s<11);
    LS_EQ_INT(entries[0].trend,LS_DW_APPROACHING);LS_EQ_INT(entries[0].history_count,LS_DW_HISTORY);
    LS_EQ_INT(notices,2);LS_EQ_INT(approaches,1);LS_CHECK(entries[0].hits_per_second>=1 && entries[0].hits_per_second<=2);
    for(int i=0;i<20;i++)hop24(-60-i,50000000+(int64_t)i*1000000);
    LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].trend,LS_DW_RECEDING);
    LS_EQ_INT(notices,2);
}
static unsigned hooks;
static void hook(uint64_t id,bool approaching,void *ctx) {LS_CHECK(id && ctx==&hooks);(void)approaching;hooks++;}
LS_CASE(alert_off_and_backpressure_retry) {
    reset();hooks=0;ls_drone_watch_notice_hook(hook,&hooks);accept=false;
    for(unsigned i=0;i<12;i++)hop24(-60,1000000+i*1000);LS_EQ_INT(notices,0);LS_EQ_INT(hooks,0);
    accept=true;hop24(-60,2000000);LS_EQ_INT(notices,1);LS_EQ_INT(hooks,1);
    ls_drone_watch_alerts(false);hop24(-60,3000000);LS_EQ_INT(notices,1);
}
LS_CASE(worker_round_robin_restores_lease_and_yields_to_mesh) {
    reset();ls_drone_watch_step(10000000);LS_CHECK(lease && radio_cfg.freq_hz==903500000u);
    /* ELRS 900 also needs hits on three channels: three 250 ms hops. */
    activity=3;ls_drone_watch_step(10125000);ls_drone_watch_step(10375000);ls_drone_watch_step(10625000);ls_drone_watch_step(10875000);
    LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].source,LS_DW_ELRS900);
    ls_drone_watch_step(12000000);LS_CHECK(lease && radio_cfg.freq_hz==2400400000u && radio_cfg.sf==5 && radio_cfg.bw_hz==812500);
    /* Four answers at one factor, every other look at another: six 250 ms looks of the worker. Answered at every
     * factor, as here, they are a signal and no more. */
    for(unsigned i=0;i<7;i++)ls_drone_watch_step(12005000+i*250000);
    size_t n=snapshot();LS_CHECK(n>=2);
    for(size_t i=0;i<n;i++)if(entries[i].source==LS_DW_ELRS24)LS_EQ_INT(entries[i].confidence,LS_DW_SEEN);
    foreground=true;ls_drone_watch_step(13800000);LS_CHECK(!lease && radio_cfg.freq_hz==910525000u);
    unsigned before=configs;ls_drone_watch_step(13900000);LS_EQ_INT(configs,before);
    foreground=false;ls_drone_watch_step(14000000);LS_CHECK(lease && scan);
    mesh=true;ls_drone_watch_step(14005000);LS_CHECK(!lease && !scan);mesh=false;
    ls_drone_watch_enable(false);ls_drone_watch_step(14010000);LS_CHECK(!lease && !sdr);
}
LS_CASE(chip_survey_uses_one_slice_and_only_hopping_verdicts) {
    reset();
    caps|=LS_LORA_CAP_CHIP_PROGRAMS;
    sample=(lr_link_window_t){.sf=7,.band_mhz=915,.hz=913100000,.seen_us=10000000,
        .result={.kind=LR_LINK_FIXED,.confidence=80}};
    ls_drone_watch_step(10000000);
    LS_CHECK(lease && !configs && link_calls==1 && snapshot()==0);
    sample.result=(lr_link_result_t){.kind=LR_LINK_HOPPING,.type=LR_LINK_ELRS_CAD,.rate_hz=100,.confidence=86,.channels=5,.hits=18};
    sample.channel_hits=4;
    ls_drone_watch_step(10500000);
    LS_CHECK(lease && snapshot()==1 && entries[0].confidence==LS_DW_LIKELY);
    LS_CHECK(entries[0].link_rate_hz==100 && entries[0].link_score==86 && entries[0].channel_hits==4);
    sample.sf=0;sample.result.type=LR_LINK_CROSSFIRE_BURST;sample.result.confidence=72;sample.result.rate_hz=150;sample.seen_us+=500000;
    ls_drone_watch_step(11000000);
    LS_CHECK(snapshot()==1 && entries[0].confidence==LS_DW_POSSIBLE && !strcmp(entries[0].channel,"Crossfire-like"));
    ls_drone_watch_step(11990000);
    LS_CHECK(!lease && link_calls==3 && reader_turns==1);
    ls_drone_watch_step(12000000);
    LS_CHECK(turn==LS_DW_ELRS24 && link_calls==3 && reader_turns==2);
}
LS_CASE(a_radio_on_its_way_is_no_busy_radio) {
    reset();caps|=LS_LORA_CAP_CHIP_PROGRAMS;refusals=3;
    sample=(lr_link_window_t){0};
    ls_drone_watch_status_t st;
    for(unsigned i=0;i<3;i++) {
        ls_drone_watch_step(10000000+i*5000);
        LS_CHECK(ls_drone_watch_status(&st) && !link_calls && !strstr(st.reason[LS_DW_ELRS900],"busy"));
    }
    ls_drone_watch_step(10015000);
    LS_CHECK(ls_drone_watch_status(&st) && link_calls==1 && st.running[LS_DW_ELRS900] && lease);
    reset();caps|=LS_LORA_CAP_CHIP_PROGRAMS;refusals=100;
    ls_drone_watch_step(10000000);ls_drone_watch_step(10250000);        /* not let go for a quarter of a second */
    LS_CHECK(ls_drone_watch_status(&st) && !link_calls && !st.running[LS_DW_ELRS900] && !strcmp(st.reason[LS_DW_ELRS900],"radio lease busy"));
    reset();caps|=LS_LORA_CAP_CHIP_PROGRAMS;background=true;
    ls_drone_watch_step(10000000);
    LS_CHECK(ls_drone_watch_status(&st) && !link_calls && !strcmp(st.reason[LS_DW_ELRS900],"another app holds the radio"));
}
LS_CASE(without_a_hackrf_its_slice_goes_to_the_others) {
    reset();caps|=LS_LORA_CAP_CHIP_PROGRAMS;attached=false;sample=(lr_link_window_t){0};
    pref=0x10003u|(4u<<LS_DW_ANALOG58)|(4u<<LS_DW_WIDE24);
    ls_drone_watch_status_t st;
    ls_drone_watch_step(10000000);LS_CHECK(turn==LS_DW_WIDE24);
    ls_drone_watch_step(12000000);LS_CHECK(turn==LS_DW_ANALOG58);
    ls_drone_watch_step(12005000);LS_CHECK(turn==LS_DW_WIDE24 && lease);
    LS_CHECK(ls_drone_watch_status(&st) && st.running[LS_DW_WIDE24] && !st.running[LS_DW_ANALOG58] && !strcmp(st.reason[LS_DW_ANALOG58],"unavailable/busy"));
    reset();attached=false;pref=0x10003u|(4u<<LS_DW_ANALOG58);          /* alone it keeps asking */
    ls_drone_watch_step(10000000);ls_drone_watch_step(10005000);
    LS_CHECK(turn==LS_DW_ANALOG58 && turn_at==10000000);
}
LS_CASE(shortest_chip_slice_reserves_handback_even_after_a_late_claim) {
    reset();cfg.slice_ms=500;caps|=LS_LORA_CAP_CHIP_PROGRAMS;
    background=true;
    ls_drone_watch_step(10000000);
    LS_CHECK(!link_calls && !lease);
    background=false;survey_error=ESP_FAIL;
    ls_drone_watch_step(10150000);
    LS_CHECK(link_calls==1 && sampling_end==10350000 && !lease);
    ls_drone_watch_status_t status;
    LS_CHECK(ls_drone_watch_status(&status) && !status.running[LS_DW_ELRS900]);
    ls_drone_watch_step(10400000);
    LS_CHECK(link_calls==1 && !lease);
    ls_drone_watch_step(10500000);
    LS_CHECK(turn==LS_DW_ELRS24 && link_calls==1);
}
LS_CASE(worker_unsupported_parameters_fallback_and_missing_hardware_status) {
    reset();pref&=~(4u<<LS_DW_ELRS900);unsupported=true;
    ls_drone_watch_step(10000000);LS_CHECK(scan && !packet && lease);
    ls_drone_watch_status_t st;LS_CHECK(ls_drone_watch_status(&st));LS_CHECK(strstr(st.reason[LS_DW_ELRS24],"fallback"));
    ls_drone_watch_enable(false);ls_drone_watch_step(10010000);LS_CHECK(!lease);
    reset();pref&=~(4u<<LS_DW_ELRS900);caps=LS_LORA_CAP_LORA;ls_drone_watch_step(10000000);
    LS_CHECK(ls_drone_watch_status(&st));LS_CHECK(!st.running[LS_DW_ELRS24] && strstr(st.reason[LS_DW_ELRS24],"unavailable"));
}
LS_CASE(drones_borrows_the_mesh_radio_on_any_lora_chip) {
    const uint32_t sx=LS_LORA_CAP_LORA|LS_LORA_CAP_FSK|LS_LORA_CAP_RSSI_INST;
    LS_CHECK(ls_drone_watch_borrows("DRONES",sx));
    LS_CHECK(ls_drone_watch_borrows("DRONES",sx|LS_LORA_CAP_BAND_1G5_2G5|LS_LORA_CAP_CHIP_PROGRAMS));
    LS_CHECK(!ls_drone_watch_borrows("MESH",sx));
    LS_CHECK(!ls_drone_watch_borrows(NULL,sx));
    LS_CHECK(!ls_drone_watch_borrows("DRONES",0));
}
LS_CASE(sx1262_on_screen_scans_900_and_skips_the_2g4_slices) {
    reset();caps=LS_LORA_CAP_LORA|LS_LORA_CAP_FSK|LS_LORA_CAP_RSSI_INST;mesh=true;
    ls_drone_watch_foreground(true);
    const int64_t t0=600000000;
    ls_drone_watch_status_t st;ls_dw_cursor_t cur[LS_DW_SOURCES];
    ls_drone_watch_step(t0);
    LS_CHECK(ls_drone_watch_status(&st) && turn==LS_DW_ELRS900 && st.running[LS_DW_ELRS900] && lease);
    ls_drone_watch_cursor(cur);
    LS_CHECK(cur[LS_DW_ELRS900].us==t0 && cur[LS_DW_ELRS900].lo_mhz==903 && cur[LS_DW_ELRS900].hi_mhz==903);
    ls_drone_watch_step(t0+2000000);
    LS_CHECK(ls_drone_watch_status(&st) && turn==LS_DW_HOPPER900 && st.running[LS_DW_HOPPER900] && scan);
    LS_CHECK(!st.running[LS_DW_ELRS24] && strstr(st.reason[LS_DW_ELRS24],"unavailable"));
    ls_drone_watch_step(t0+4000000);
    LS_CHECK(ls_drone_watch_status(&st) && turn==LS_DW_ANALOG58 && strstr(st.reason[LS_DW_WIDE24],"unavailable"));
    ls_drone_watch_step(t0+6000000);
    LS_CHECK(turn==LS_DW_ELRS900);
    ls_drone_watch_step(t0+8000000);LS_CHECK(turn==LS_DW_HOPPER900);
    foreground=true;ls_drone_watch_step(t0+8005000);
    LS_CHECK(ls_drone_watch_status(&st) && !lease && !st.running[LS_DW_HOPPER900] &&
             !strcmp(st.reason[LS_DW_HOPPER900],"another app holds the radio") &&
             strstr(st.reason[LS_DW_ELRS24],"unavailable"));
    ls_drone_watch_foreground(false);
}
LS_CASE(hackrf_fake_capture_and_disconnect_release) {
    reset();pref=0x10003u|(4u<<LS_DW_ANALOG58);
    for(unsigned i=0;i<4;i++)ls_drone_watch_step(10000000+i*10000);
    LS_CHECK(reads>=3);LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].source,LS_DW_ANALOG58);
    attached=false;ls_drone_watch_step(10050000);LS_CHECK(!sdr && radio_releases==1);
    ls_drone_watch_status_t st;LS_CHECK(ls_drone_watch_status(&st));LS_CHECK(!st.running[LS_DW_ANALOG58]);
}
LS_CASE(remote_id_without_a_name_waits_for_basic_id) {
    reset();
    uint8_t ad[31]={30,0x16,0xfa,0xff,0x0d,1,0x12,0x20};
    uint8_t mac[6]={1,2,3,4,5,6};
    const uint32_t names=ls_rid_generation();
    LS_CHECK(ls_rid_advert(mac,LS_RID_WIFI,-52,ad,sizeof(ad),1000000));
    rid_pass(1000000);
    LS_EQ_INT(snapshot(),1);
    LS_EQ_INT(entries[0].confidence,LS_DW_SEEN);
    LS_EQ_INT(notices,0);
    LS_EQ_INT(ls_rid_generation(),names);
    uint64_t id=entries[0].id;
    ad[5]++; ad[6]=2; ad[7]=0x12;
    LS_CHECK(ls_rid_advert(mac,LS_RID_WIFI,-50,ad,sizeof(ad),1500000));
    rid_pass(1500000);
    LS_EQ_INT(ls_rid_generation(),names);
    LS_EQ_INT(notices,0);
    memcpy(ad+8,"AIRCRAFT-123",12);
    LS_CHECK(ls_rid_advert(mac,LS_RID_WIFI,-50,ad,sizeof(ad),2000000));
    rid_pass(2000000);
    LS_EQ_INT(snapshot(),1);
    LS_EQ_INT(ls_rid_generation(),names+1);
    LS_CHECK(entries[0].id==id && !strcmp(entries[0].identity,"AIRCRAFT-123"));
    LS_EQ_INT(entries[0].confidence,LS_DW_CONFIRMED);
    LS_EQ_INT(notices,1);
}
LS_CASE(remote_id_identity_only_and_no_operator_data) {
    reset();uint8_t ad[31]={30,0x16,0xfa,0xff,0x0d,1,0,0x12};
    memcpy(ad+8,"AIRCRAFT-123",12);uint8_t mac[6]={1,2,3,4,5,6};
    LS_CHECK(ls_rid_advert(mac,0,-52,ad,sizeof(ad),1000000));
    rid_pass(1000000);LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].source,LS_DW_RID);LS_EQ_INT(entries[0].confidence,LS_DW_CONFIRMED);
    LS_CHECK(!strcmp(entries[0].identity,"AIRCRAFT-123"));LS_EQ_INT(entries[0].centre_hz,0);
    uint64_t id=entries[0].id;rid_pass(1000000);LS_EQ_INT(notices,1);LS_CHECK(snapshot()==1 && entries[0].id==id);
}
LS_CASE(configuration_and_settings_are_closed_versioned_schemas) {
    reset();LS_CHECK(settings_drone_watch_valid(SETTINGS_DRONE_WATCH_DEFAULT));
    LS_CHECK(!settings_drone_watch_valid(255));LS_CHECK(!settings_drone_watch_valid(0x200ff));LS_CHECK(!settings_drone_watch_valid(0x101ff));
    LS_CHECK(!ls_drone_watch_configure("{}",2));LS_CHECK(!ls_drone_watch_configure("{\"version\":2}",13));
    char text[4096];FILE *f=fopen(DRONE_DEFAULTS,"rb");LS_CHECK(f);size_t n=fread(text,1,sizeof(text)-2,f);fclose(f);text[n]=0;
    char *p=strstr(text,"\"version\": 1");LS_CHECK(p);p[11]='2';LS_CHECK(!ls_drone_watch_configure(text,n));p[11]='1';
    LS_CHECK(ls_drone_watch_configure(text,n));
    /* A settings file of 3.7.0 or older on the card still counts: it has three keys nobody reads any more. */
    static char old[5000];p=strstr(text,"\"video_percent\"");LS_CHECK(p);
    size_t m=(size_t)snprintf(old,sizeof(old),"%.*s\"wide_mhz\": 10, \"wide_hits\": 6, \"wifi_tolerance_us\": 5000, %.*s",(int)(p-text),text,(int)(n-(size_t)(p-text)),p);
    LS_CHECK(ls_drone_watch_configure(old,m));LS_EQ_INT(cfg.video_percent,25);
    text[n++]='x';LS_CHECK(!ls_drone_watch_configure(text,n));
    LS_EQ_INT(cfg.version,1);LS_EQ_INT(cfg.video_percent,25);LS_EQ_INT(cfg.fpv_mhz[39],5917);
    char *argv[]={"drones","src","wide24","off"};LS_EQ_INT(ls_drone_watch_command(4,argv),0);LS_CHECK(!enabled(LS_DW_WIDE24));
    argv[2]="invalid";LS_EQ_INT(ls_drone_watch_command(4,argv),1);
}
LS_CASE(table_bound_and_expiry) {
    reset();for(unsigned i=0;i<100;i++)hop24(-60,1000000+i*1000);
    LS_CHECK(snapshot()<=LS_DW_ENTRIES);ls_drone_watch_enable(false);ls_drone_watch_step(70000000);LS_EQ_INT(snapshot(),0);
}
LS_CASE(rssi_fallback_requires_repeated_narrow_hops_and_stays_possible) {
    reset();float r[84];quiet(r,84);
    ls_drone_watch_spectrum(LS_DW_ELRS24,r,84,2400000000u,2483500000u,1000000);
    for(unsigned i=0;i<12;i++) {
        int64_t t=1100000+i*20000;
        quiet(r,84);ls_drone_watch_spectrum(LS_DW_ELRS24,r,84,2400000000u,2483500000u,t-1000);
        r[i*6]=-55;ls_drone_watch_spectrum(LS_DW_ELRS24,r,84,2400000000u,2483500000u,t);
    }
    LS_EQ_INT(snapshot(),1);LS_EQ_INT(entries[0].confidence,LS_DW_SEEN);LS_EQ_STR(entries[0].channel,"RSSI fallback");LS_EQ_INT(notices,0);
}
LS_CASE(dc_artifact_even_with_line_modulation_is_not_analog_rf) {
    reset();dc_only=true;pref=0x10003u|(4u<<LS_DW_ANALOG58);
    for(unsigned i=0;i<5;i++)ls_drone_watch_step(10000000+i*10000);
    LS_EQ_INT(snapshot(),0);LS_CHECK(reads>=3);
}
LS_CASE(scan_fault_releases_mesh_lease_and_reports_failure) {
    reset();pref=0x10003u|(4u<<LS_DW_HOPPER900);scan_ok=false;
    ls_drone_watch_step(10000000);LS_CHECK(!lease && !scan);
    ls_drone_watch_status_t st;LS_CHECK(ls_drone_watch_status(&st));LS_CHECK(strstr(st.reason[LS_DW_HOPPER900],"failed"));
    background=true;unsigned before=configs;ls_drone_watch_step(10010000);LS_CHECK(!lease && before==configs);
}
