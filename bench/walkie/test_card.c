/* Synthetic LR2021 stream + SDK stubs. No access to physical audio or RF. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include "../../app-sdk/apps/walkie/main.c"
int lap_rx_gain(int h,int gain){return 0;}
#ifdef STAR_IMBE
extern int star_p25_io(unsigned,int,void *,int);
static lap_p25_sx_filter_t last_filter;
static int support_iq;
static bool decoder_ready;
static bool legacy_worker;
static unsigned pushed;
static int bench_answer,bench_polls;
static lap_dmr_bench_t asked;
static int dmr_ptt_op(int op,void *buf,int count);
int lap_p25(int op,void *buf,int count){
    if(op==LAP_DMR_PTT_BEGIN || op==LAP_DMR_PTT_HOLD || op==LAP_DMR_PTT_FINISH)
        return dmr_ptt_op(op,buf,count);
    if(op==LAP_DMR_TTS_TAP || op==LAP_DMR_BENCH_SEND) {
        assert(count==sizeof asked && lap_dmr_bench_valid(buf));
        if(op==LAP_DMR_TTS_TAP) {
            asked=*(lap_dmr_bench_t *)buf;
            assert(!asked.dialog && radio.on);
            asked.dialog=-1;return 1;
        }
        assert(!memcmp(&asked,buf,count) && !radio.on);
        ++bench_polls;
        return bench_answer;
    }
    if(op==LAP_P25_STOP || op==LAP_P25_RX)decoder_ready=false;
    if(op==LAP_P25_SX_FILTER){
        assert(count==sizeof last_filter);
        memcpy(&last_filter,buf,sizeof last_filter);
        if(last_filter.bw<0)assert(decoder_ready);
        return last_filter.bw<0 && !support_iq ? LAP_RX_ERANGE:1;
    }
    if(op==LAP_P25_PUSH)++pushed;
    int rc=star_p25_io(1,op,buf,count);
    if(legacy_worker && op==LAP_P25_STATS && rc>0)
        ((lap_p25_stats_t *)buf)->alg=0;
    if(op==LAP_P25_STATS && rc==sizeof(lap_p25_stats_t))
        decoder_ready=(((lap_p25_stats_t *)buf)->alg & LAP_DMR_STATS_MARKER)!=0;
    return rc;
}
#else
int lap_p25(int op,void *buf,int count){return -1;}
#endif
static int W=48,H=48, writes,clears,remain,kind=LAP_RADIO_KIND_LR2021,opened,busy;
static uint32_t clock_ms=10, freq, src_ch, gap, stale;
static double angle;
static unsigned long long sample;
static unsigned noise=1;
static int noisy_return;
static int tone_id=1, nfm;
#ifdef STAR_IMBE
static bool capture_labels;
static char drawn_labels[4096],menu_details[3][16];
static void record_label(const char *label) {
    if(!capture_labels || !label)return;
    size_t used=strlen(drawn_labels);
    assert(used+strlen(label)+1<sizeof drawn_labels);
    snprintf(drawn_labels+used,sizeof drawn_labels-used,"%s\n",label);
}
#else
static void record_label(const char *label) {(void)label;}
#endif
static int16_t rnd(void) { noise=noise*1664525u+1013904223u;return (int)(noise>>24)-128; }
int lap_rows(void){return H;}
int lap_cols(void){return W;}
uint32_t lap_millis(void){return clock_ms;}
void lap_clear(uint8_t attr){}
static int expected_labels;
static bool check_actions;
static int mic_glyphs;

void lap_put_str(int x,int y,const char *s,uint8_t a){
    assert(x>=0 && x+(int)strlen(s)<=W && y>=0 && y<H);record_label(s);
    if(check_actions) assert(strcmp(s,"MIC") && strcmp(s,"SEND TTS"));
    if(expected_labels) {
        assert(x==5+(19-(int)strlen(s))/2);
        assert(y==8+(expected_labels==1));
        expected_labels--;
    }
}
void lap_fill(int x,int y,int w,int h,int16_t ch,uint8_t a){assert(x>=0 && x+w<=W && y>=0 && y+h<=H);}
void lap_put_cell(int x,int y,int16_t ch,uint8_t a){
    if(check_actions && inside(mic_face(),x,y)) mic_glyphs++;
    lap_fill(x,y,1,1,ch,a);
}
void lap_hline(int x,int y,int n,int16_t ch,uint8_t a){lap_fill(x,y,n,1,ch,a);}
void lap_vline(int x,int y,int n,int16_t ch,uint8_t a){lap_fill(x,y,1,n,ch,a);}
void lap_ui_bargraph(int x,int y,int w,int h,float value,float peak){lap_fill(x,y,w,h,' ',0);}
void lap_cell_px(int *x,int *y){ *x=10;*y=17; }
static int exits;
void lap_exit(void){exits++;}
bool lap_big_char(int x,int y,char c,uint8_t a){lap_fill(x,y,3,5,' ',a);return true;}
void lap_ui_bezel(int x,int y,int w,int h,const char *title){lap_fill(x,y,w,h,' ',0);record_label(title);}
void lap_ui_face(int x,int y,int w,int h,int n,int i,const char *label,const char *value,uint8_t hue,bool active){
    assert(i>=0 && i<n && h>=3);lap_fill(x,y,w,h,' ',0);record_label(value);
}
static void (*picked)(int);
static int options,picker_opens;
static const char *picker_title;
bool lap_picker_open(const char *title,void (*done)(int)){
    picked=done;options=0;picker_opens++;picker_title=title;return true;
}
bool lap_picker_add(const char *label,const char *detail){
    if(picked==tx_pick) assert(strlen(label)<=11 && detail && strlen(detail)<=11);
#ifdef STAR_IMBE
    if(capture_labels && options>=3 && options<=5)
        snprintf(menu_details[options-3],sizeof menu_details[0],"%s",detail?detail:"");
#endif
    ++options;return true;
}
void lap_picker_select(int i){assert(i>=0 && i<options);}
void lap_ui_freq_pad(int x,int y,int w,int h,const char *digits,bool bad){lap_fill(x,y,w,h,' ',0);}
char lap_ui_freq_hit(int x,int y){return 'x';}
int lap_radio_info2(int idx,lap_radio_info2_t *out,size_t size){return -1;}
static int usb_present,usb_open,mic_ready;
static bool delay_discovery;
int lap_rx_status(int h,lap_rx_status_t *st){assert(opened && h==42);st->state=usb_open&&!usb_present?LAP_RX_EIO:LAP_RX_RUNNING;return 0;}
int lap_radio_list(lap_radio_info_t *r,int n){
    if(delay_discovery)return 0;
    *r=(lap_radio_info_t){.kind=kind,.present=true,.busy=busy,.features=nfm?LAP_RXF_NFM16:LAP_RXF_IQ,
        .min_hz=100000000,.max_hz=900000000,.min_rate=125000,.max_rate=125000};
    strcpy(r->name,kind==LAP_RADIO_KIND_LR2021?"LR2021":"SX1262");
    if(usb_present && n>=2) {
        r[1]=(lap_radio_info_t){.kind=LAP_RADIO_KIND_RTL,.present=true,.features=LAP_RXF_IQ,
            .min_hz=24000000,.max_hz=1700000000,.min_rate=225001,.max_rate=2400000};
        strcpy(r[1].name,"RTL-SDR");
        return 2;
    }
    return 1;
}
int lap_rx_open(int radio,const lap_rx_config_t *c){
    if(radio==1) {
        assert(!opened && usb_present && c->rate_hz==250000 && !c->flags);
        usb_open=opened=1;freq=c->center_hz;return 42;
    }
    assert(!busy && !opened && !radio && c->rate_hz==(nfm?LAP_NFM_RATE:125000));
    assert(c->flags==(nfm?LAP_RX_NFM16:0)); opened=1; freq=c->center_hz; return 42;
}
int lap_rx_state(int h){assert(opened && h==42);return LAP_RX_RUNNING;}
int lap_rx_tune(int h,uint64_t hz){assert(h==42);freq=hz;return 0;}
void lap_rx_close(int h){assert(h==42 && opened);opened=usb_open=0;}
int lap_mixer_config(int c,int g,int d){return 0;}
void lap_mixer_clear(int c){clears++;}
static int mix_busy;
static int preview_count;
int lap_voice_play(const int16_t *p,int n){
    if(previewing) {assert(!ptt.tx && !ptt.mic);preview_count+=n;return n;}
    return lap_mixer_write(LAP_MIX_VOICE,p,n);
}
static int clip_ready,clip_reads,clip_busy;
static char prepared_text[81];
int lap_voice_prepare(const char *text){
    assert(text && *text && strlen(text)<sizeof prepared_text);
    strcpy(prepared_text,text);
    if(clip_busy) {--clip_busy;return LAP_IO_EBUSY;}
    return 93;
}
int lap_voice_read(int h,int off,int16_t *dst,int count){
    assert(h==93 && off>=0);
    if(!dst)return clip_ready;
    assert(clip_ready>0 && off<clip_ready);
    if(count>clip_ready-off) count=clip_ready-off;
    for(int i=0;i<count;i++) dst[i]=(int16_t)(2600*sin((off+i)*2*3.14159265*910/16000));
    clip_reads+=count;
    return count;
}
static int accept=1,answered=1,sd_error,offers;
static const char *typed="one two",*request;
static char started[81];
static book_t media;
int lap_text_input(const char *prompt,const char *initial,int max,unsigned flags){
    assert(max==80 || max==10 || max==8 || max==3);strcpy(started,initial);return 57;
}
int lap_confirm(const char *question){return 57;}
int lap_dialog_poll(int h,char *text,size_t n,int *choice){
    assert(h==57 && n>strlen(typed));strcpy(text,typed);*choice=answered;return accept;
}
int lap_save(const char *name,const void *data,size_t n) {
    assert(!strcmp(name,"messages") && n==sizeof media);
    if(!sd_error)memcpy(&media,data,n);
    return 999;
}
int lap_load(const char *name,void *data,size_t n) {
    assert(!strcmp(name,"messages") && n==sizeof media);
    if(!media.schema)return LAP_SD_ENOENT;
    memcpy(data,&media,n);return n;
}
int lap_ipc_publish(const char *topic,uint32_t type,const void *data,uint32_t len){
    assert(!strcmp(topic,"routine.said") && type==3 && len<96);++offers;return 1;
}
int lap_ipc_subscribe(const char *topic){assert(!strcmp(topic,"routine.do"));return 0;}
int lap_ipc_next(lap_ipc_message_t *m) {
    if(!request)return 0;
    strcpy(m->topic,"routine.do");strcpy(m->sender,"routines");
    m->data_len=strlen(request);memcpy(m->data,request,m->data_len);request=NULL;return 1;
}
void lap_dialog_cancel(int h){assert(h==57);}
int lap_mixer_write(int c,const int16_t *p,int n){assert(audible && passing && n>0 && n<=2048);if(mix_busy){--mix_busy;return LAP_IO_EBUSY;}writes+=n;return n;}
int lap_rx_read(int h,int16_t *p,int n,lap_iq_meta_t *m){
    assert(h==42 && n>=(nfm?156:1250));
    if(!remain) return 0;
    --remain;
    *m=(lap_iq_meta_t){.center_hz=stale?stale:freq,.rate_hz=125000,.flags=gap};
    gap=0;
    if(nfm && !usb_open) {
        m->rate_hz=LAP_NFM_RATE;
        bool active=star_channel_hz(src_ch)==freq;
        for(int j=0;j<156;j++,sample++) {
            double t=6.283185307179586*sample/LAP_NFM_RATE;
            p[2*j]=active?lrint(65536./31250*(300*sin(t*star_ctcss_dhz(tone_id)*.1)+1000*sin(t*1000))):0;
            p[2*j+1]=active?-820:1220;
        }
        return 156;
    }
    if(usb_open) {
        m->rate_hz=250000;
        for(int j=0;j<2001;j++,sample++) {
            double t=6.283185307179586*sample/250000.;
            angle+=6.283185307179586*(-62500+300*sin(t*67)+1000*sin(t*1000))/250000.;
            p[2*j]=lrint(7000*cos(angle))+120;
            p[2*j+1]=lrint(7000*sin(angle))-100;
        }
        return 2001;
    }
    for(int i=0;i<1250;++i,++sample) {
        double t=6.283185307179586*sample/125000.;
        angle+=6.283185307179586*(300*sin(t*star_ctcss_dhz(tone_id)*.1)+1000*sin(t*1000.))/125000.;
        int amp=star_channel_hz(src_ch)==freq ? 7000:0;
        p[2*i]=(int16_t)(amp*cos(angle)+rnd()); p[2*i+1]=(int16_t)(amp*sin(angle)+rnd());
        if(noisy_return>1) {
            p[2*i]=29+p[2*i]/noisy_return;
            p[2*i+1]/=noisy_return;
        } else if(noisy_return) {
            p[2*i]=(p[2*i]+32)*2/3;
            p[2*i+1]=p[2*i+1]*2/3;
        }
    }
    return 1250;
}
static int sw,flushes,images,lines,rf_reads;
int lap_ui_keys_rows(int n){return 4;}
static lap_touch_t finger;
static unsigned mic_loss;
static int active_mic,deny_mic,failed_tx,sent,cancelled,reads,paused,delayed,overlay;
static int consent,allowed,auto_frames;
int lap_nfm_arm(int r,uint32_t hz,int ct,int dialog){
    if(r<0){allowed=0;return 0;}
    assert(r==(voice_0dbm?LAP_NFM_LR_0DBM:0) && hz==tx_hz() && ct==tx_code());
    if(dialog==LAP_NFM_TAP) {
        if(consent!=1) return LAP_RX_EACCES;
        allowed=1;return LAP_NFM_TAPPED;
    }
    if(dialog<=0)return 71;
    assert(dialog==71);
    return (allowed=consent);
}
int lap_nfm_auto(int r,int h,uint32_t hz,int ct,int clip){
    assert(tx_enabled && !active_mic && !finger.down && clip==93 && allowed==1);
    assert(ptt.automatic && hz==tx_hz() && ct==tx_code() && r==(voice_0dbm?LAP_NFM_LR_0DBM:0));
    if(auto_frames>=20)return LAP_NFM_COMPLETE;
    auto_frames++;sent+=200;return 90;
}
int lap_mic_open(void){assert(!active_mic);return deny_mic?LAP_IO_EACCES:(active_mic=49);}
int lap_mic_open_voice(void){return lap_mic_open();}
void lap_mic_close(int h){assert(active_mic==h);active_mic=0;}
int lap_mic_read(int h,int16_t *dst,int count,lap_operation_t *op){
    assert(!dmr);
    assert(h==active_mic && count>0 && count<=256 && (!opened || usb_open));
    *op=(lap_operation_t){.size=sizeof(*op),.dropped=mic_loss};
    if(paused || !mic_ready)return LAP_IO_EAGAIN;
    mic_ready=0;
    if(count>160)count=160;
    for(int i=0;i<count;i++)dst[i]=(int16_t)(2600*sin((reads++)*2*3.14159265*730/16000));
    return count;
}
int lap_nfm_write(int r,int h,uint32_t hz,const uint8_t *bits,int bytes){
    assert((ptt.clip?!active_mic:active_mic) && (!opened || usb_open) && finger.down && r==(!digital && voice_0dbm?LAP_NFM_LR_0DBM:0) && hz==(usb_open?tx_hz():freq) && bytes==200);
    assert(!h || h==90);
    if(delayed){--delayed;return LAP_RX_EBUSY;}
    if(failed_tx)return LAP_RX_EACCES;
    int changes=0;
    for(int j=1;j<bytes;j++)changes+=bits[j]!=bits[j-1];
    if(!ptt.clip && !digital) {
        /* Three complete 16 ms blocks precede the analog mic fade.
           The selected tone must already be running, even with no voice. */
        if(ptt.blocks<3) {
            star_tx_t ref;
            uint8_t expected[200];
            star_tx_init(&ref,ptt.tone);
            for(unsigned i=0;i<=ptt.blocks;i++) {
                assert(star_tx_push(&ref,NULL,256)==256);
                assert(star_tx_pull(&ref,expected,200)==200);
            }
            assert(!memcmp(bits,expected,sizeof expected));
        } else assert(changes>20);
    }
    sent+=bytes;
    return 90;
}
#ifdef STAR_IMBE
enum { DMR_LIVE_HANDLE=91 };
static struct {
    lap_dmr_ptt_t session;
    int begins,holds,finishes,busy_attempts,drain_polls;
    bool active,keyed,finishing;
} dmr_tx;

static int dmr_ptt_op(int op,void *buf,int count) {
    assert(count==sizeof(lap_dmr_ptt_t) && lap_dmr_ptt_valid(buf));
    const lap_dmr_ptt_t *live=buf;
    const lap_dmr_bench_t *config=&live->config;
    assert(dmr && !opened && !radio.on && !config->dialog && !config->clip);
    assert(config->source==bench.source && config->source);
    assert(config->destination==bench.destination && config->destination);
    assert(config->radio==0 && config->hz==tx_hz());
    assert(config->cc==bench.cc && config->dbm==bench.dbm);
    assert(config->individual==bench.individual && config->delay_us==bench.delay_us);
    if(op==LAP_DMR_PTT_BEGIN) {
        assert(finger.down && active_mic && live->mic==active_mic && !live->tx);
        assert(live->gain==(int)mic_level && !dmr_tx.active);
        ++dmr_tx.begins;
        if(dmr_tx.busy_attempts) {
            --dmr_tx.busy_attempts;
            return LAP_RX_EBUSY;
        }
        dmr_tx.session=*live;
        dmr_tx.session.tx=DMR_LIVE_HANDLE;
        dmr_tx.active=true;
        dmr_tx.keyed=dmr_tx.finishing=false;
        dmr_tx.drain_polls=0;
        return DMR_LIVE_HANDLE;
    }
    assert(dmr_tx.active && !dmr_tx.finishing && !memcmp(live,&dmr_tx.session,sizeof(*live)));
    if(op==LAP_DMR_PTT_HOLD) {
        assert(finger.down && active_mic==live->mic);
        ++dmr_tx.holds;
        dmr_tx.keyed=true;
    } else {
        assert(!finger.down && dmr_tx.keyed);
        ++dmr_tx.finishes;
        dmr_tx.finishing=true;
    }
    return 1;
}
#endif

static int drain_checks;
int lap_tx_status(int h,lap_io_status_t *st){
#ifdef STAR_IMBE
    if(h==DMR_LIVE_HANDLE) {
        assert(dmr_tx.active && dmr && !opened);
        if(dmr_tx.finishing && ++dmr_tx.drain_polls==3) {
            dmr_tx.active=false;
            st->state=LAP_IO_DONE;
        } else st->state=dmr_tx.keyed?LAP_IO_RUNNING:LAP_IO_QUEUED;
        return 0;
    }
#endif
    assert(h==90);
#ifdef STAR_IMBE
    if(dmr) {st->state=bench_answer==90?LAP_IO_RUNNING:LAP_IO_DONE;return 0;}
#endif
    if(digital && ptt.clip && prepared && ready && played_rf==ready)
        st->queued=++drain_checks<4?2000:800;
    st->state=sent>=800?LAP_IO_RUNNING:LAP_IO_QUEUED;
    return 0;
}
void lap_tx_cancel(int h){
#ifdef STAR_IMBE
    if(h==DMR_LIVE_HANDLE) {
        assert(dmr && dmr_tx.active);
        dmr_tx.active=false;
    } else
#endif
    assert(h==90);
    cancelled++;
}
static display_settings_t saved;
static char filter_saved[81];
static lap_wf_line_t actual_line;
static int strongest;
static unsigned seq;
int lap_swipe(void){int s=sw;sw=0;return s;}
bool lap_touch(lap_touch_t *t){*t=finger;return true;}
bool lap_ui_overlay(void){return overlay;}
int lap_settings_get(const char *k,void *p,size_t n){
    if(!strcmp(k,"censor")) {assert(n==81);memcpy(p,filter_saved,n);return n;}
    assert(!strcmp(k,"display") && n==sizeof saved);
    if(!saved.schema)return LAP_SD_ENOENT;
    memcpy(p,&saved,n);return n;
}
int lap_settings_set(const char *k,const void *p,size_t n){
    if(!strcmp(k,"censor")) {assert(n==81);memcpy(filter_saved,p,n);return ++flushes;}
    assert(!strcmp(k,"display") && n==sizeof saved);memcpy(&saved,p,n);return ++flushes;
}
int lap_sd_poll(int j){if(j==999)return sd_error;assert(j==flushes);return 0;}
void lap_image(int x,int y,int w,int h,const uint16_t *p,int pw,int ph,uint32_t serial) {
    assert(p && pw==480 && ph==128);
    lap_fill(x,y,w,h,' ',0);images++;
}
int lap_rx_spectrum(int handle,float *db,int n,uint32_t *s){
    assert(handle==42 && !sx_source() && n==256);
    for(int i=0;i<n;i++) db[i]=i==128?-20:-90;
    *s=seq;rf_reads++;return n;
}
bool lap_wf_push(const float *db,int n,const lap_wf_line_t *line){
    assert(n>0 && n<=256);actual_line=*line;lines++;strongest=0;
    for(int i=0;i<n;i++){
        assert(isfinite(db[i]));
        if(db[i]>db[strongest]) strongest=i;
    }
    return true;
}
void lap_wf_draw(int x,int y,int w,int h,int style){
    assert(style==LAP_WF_MINI && lines>0);lap_fill(x,y,w,h,' ',0);
}
static void feed(int blocks){while(blocks--){mic_ready=remain=1;clock_ms+=10;draw();}}
static void tap(int id) {
    face_t f=panel_face(id);
    assert(f.w>0 && f.h>0);
    assert(touch(f.x+f.w/2,f.y+f.h/2));
}
static void tap_face(face_t f) {
    assert(f.w>0 && f.h>0);
    assert(touch(f.x+f.w/2,f.y+f.h/2));
}
static void digits(int ch) {
    tap(ch<10?ZERO:ONE+ch/10-1);
    tap(ch%10?ONE+ch%10-1:ZERO);
}
static void hold_ptt(int n){
    face_t f=faces[TX];
    int x=(f.x+3)*10,y=(f.y+1)*17;
    if(!finger.down)finger=(lap_touch_t){.down=true,.x0=x,.y0=y,.x=x,.y=y};
    while(n--){finger.held_ms+=10;feed(1);}
}
static void release_ptt(void){finger=(lap_touch_t){0};feed(25);}
static void up_from(int row) {
    finger=(lap_touch_t){.x0=30,.y0=row*17,.x=30,.y=(row-4)*17};
    sw=LAP_SWIPE_UP;
}
static void enable_tx(int option) {
    assert(!tx_enabled && !active_mic && !ptt.mic);
    tap_face(tx_face());
    assert(picked==tx_pick);
    picked(option);feed(20);
    assert(tx_enabled && !ptt.mic && !active_mic);
}
static void check_options_swipe(void) {
    W=52;H=69;enter();feed(40);
    assert(tx_enabled);
    for(int i=0;i<PAGE_COUNT;i++) {
        select_page(i);draw();
        int before=picker_opens;
        up_from(H-1);draw();
        assert(picker_opens==before+1);
        if(i==MESSAGES) assert(picked==tts_options_pick && options==8);
        else assert(picked==options_pick && options==15);
        assert(!strcmp(picker_title,i==MESSAGES?"TTS OPTIONS":"StarLight") && page==i && opened && !ptt.mic);
        picked(-1);draw();
        assert(picker_opens==before+1 && page==i);
    }
    assert(key(LAP_KEY_CHAR,'o') && picked==options_pick && !say.dialog);
    picked(1);
    assert(picked==choose_channel && options==channels());
    picked(8);feed(2);
    assert(channel==9 && page==VOICE && opened);
    select_page(DIGITS);draw();

    int before=picker_opens,tx_before=sent,exit_before=exits;
    up_from(H-4);draw();assert(picker_opens==before);
    edit();up_from(H-1);
    assert(touch(3,H-5) && editing && picker_opens==before);
    assert(key(LAP_KEY_CHAR,'o') && editing && picker_opens==before);
    pad_key('x');draw();

    up_from(H-1);finger.down=true;sw=LAP_SWIPE_NONE;overlay=1;draw();
    overlay=0;up_from(H-1);draw();
    assert(picker_opens==before);

    first=1;digit_at=clock_ms-1900;
    up_from(H-1);
    assert(touch(faces[EXIT].x+1,faces[EXIT].y+1));
    draw();
    assert(picker_opens==before+1 && first<0 && channel==9);
    assert(exits==exit_before && sent==tx_before && !active_mic);
    picked(-1);
    hold_ptt(35);assert(ptt.live && active_mic);
    assert(key(LAP_KEY_CHAR,'o') && ptt.live && picker_opens==before+1);
    up_from(H-1);draw();
    assert(!active_mic && !ptt.live && picker_opens==before+1);
    release_ptt();leave();
    puts("PASS: bottom swipe and key options, picker cancel and select, overlay drag, tune editor and PTT guards");
}
static void keypad_mhz(const char *digits) {
    edit();
    while(*digits) pad_key(*digits++);
    pad_key('t');
}
static void check_vfo(void) {
    W=52;H=70;
    delay_discovery=true;enter();delay_discovery=false;
    assert(!lr_voice);
    feed(40);
    assert(opened && !bank && !vfo[0] && !vfo[1]);
    assert(tx_enabled);
    keypad_mhz("446.075");feed(3);
    assert(!editing && freq==446075000 && tx_hz()==freq && vfo[0]==freq);
    tap(UP);assert(freq==446100000 && tx_hz()==freq);
    tap(DOWN);assert(freq==446075000);
    menu();assert(options==16);picked(14);assert(picked==choose_step && options==8);
    picked(3);tap(UP);assert(freq==446081250 && vfo[0]==freq);
    tap(DOWN);assert(freq==446075000);
    tap(HASH);assert(bank==1 && !vfo[1] && freq==462562500);
    keypad_mhz("44610000");feed(3);
    assert(!editing && freq==446100000 && tx_hz()==freq && vfo[1]==freq);
    tap(UP);assert(freq==446125000);tap(DOWN);
    tap(HASH);assert(!bank && freq==446075000 && step_index[0]==3);
    link_mode=DUPLEX;assert(tx_hz()==446100000 && rx_center()==446075000);
    link_mode=NATIVE;
    keypad_mhz("901.000");assert(editing && invalid && freq==446075000);
    pad_key('x');assert(!editing && tx_hz()==freq);
    assert(!voice_0dbm && lr_voice==(kind==LAP_RADIO_KIND_LR2021));
    radio_tools();assert(options==(lr_voice?4:3));
    tools_pick(3);assert(voice_0dbm==lr_voice);
    hold_ptt(40);assert(ptt.live && ptt.hz==446075000 && sent>0);
    assert(ptt.radio==(lr_voice?LAP_NFM_LR_0DBM:0));
    release_ptt();feed(20);assert(opened && !active_mic && freq==446075000);
    keypad_mhz("44608125");assert(!vfo[0] && channel==7 && freq==446081250);
    tap(HASH);assert(vfo[1]==446100000 && freq==vfo[1]);
    action(SCAN);assert(!vfo[1] && scanning && freq==lap_frs_hz(channel));
    leave();sent=cancelled=0;
    puts("PASS: VFO, independent A/B steps, range rejection, duplex, synthetic PTT and preset return");
}
static void check_ptt(void){
    W=52;H=69;enter();feed(40);
    assert(opened && audible);
    assert(action(SOUND) && !audible);
    assert(tx_enabled);menu();picked(options-1);assert(picked==tx_pick);picked(0);
    hold_ptt(40);release_ptt();assert(!sent && !active_mic && !tx_enabled);
    enable_tx(1);
    hold_ptt(5);release_ptt();assert(!sent && !active_mic);
    deny_mic=1;hold_ptt(25);assert(opened && !active_mic && !sent);
    deny_mic=0;hold_ptt(12);assert(!active_mic);release_ptt();
    failed_tx=1;hold_ptt(28);assert(!ptt.tx && !sent && !active_mic);
    failed_tx=0;release_ptt();
    set_tone(1);delayed=2;hold_ptt(12);assert(!ptt.live);
    hold_ptt(50);assert(ptt.live && sent>=800 && sent%200==0 && ptt.mod.used==0 && ptt.mod.ctcss_tenths==670);
    finger.x=(faces[TX].x+faces[TX].w)*10;feed(1);assert(!ptt.live && cancelled==1 && !active_mic);
    finger.x=finger.x0;hold_ptt(20);assert(!ptt.live);release_ptt();assert(opened);
    hold_ptt(35);assert(ptt.live);release_ptt();assert(opened && cancelled==2 && !active_mic);
    hold_ptt(35);overlay=1;feed(1);assert(!ptt.live && cancelled==3);overlay=0;release_ptt();
    hold_ptt(35);paused=1;hold_ptt(32);assert(cancelled==4 && !active_mic);paused=0;release_ptt();
    hold_ptt(35);clock_ms=ptt.start+30000;hold_ptt(2);assert(cancelled==5 && !active_mic);
    hold_ptt(20);assert(!active_mic);release_ptt();
    mic_loss=2048;hold_ptt(45);assert(ptt.live && !ptt.active_loss);
    mic_loss+=256;hold_ptt(45);assert(ptt.live && ptt.active_loss==256);
    mic_loss+=1280;hold_ptt(2);assert(!ptt.live && !active_mic && cancelled==6);
    assert(!strcmp(ptt.result,"Mic overrun"));release_ptt();mic_loss=0;
    clip_ready=0;clip_busy=3;key(LAP_KEY_CHAR,'v');assert(page==MESSAGES);draw();say_pick(1);feed(2);
    assert(say.selected && !strcmp(say.text,"one two") && !say.length);
    sent=0;hold_ptt(25);clip_ready=4005;hold_ptt(25);
    assert(!sent && !active_mic && !ptt.live);release_ptt();
    clip_reads=0;
    hold_ptt(40);tap_face(tx_face());assert(!ptt.mic && !sent);release_ptt();
    up_from(H-1);tap_face(tx_face());assert(!ptt.mic && !sent);picked(-1);feed(2);
    menu();picked(options-1);assert(picked==tx_pick);picked(2);feed(20);
    tap_face(tx_face());assert(!ptt.mic && !active_mic);
    hold_ptt(34);assert(!ptt.mic && !sent);
    hold_ptt(100);
    assert(!active_mic && !ptt.live && cancelled==7 && clip_reads==clip_ready);
    assert(ptt.result && !strcmp(ptt.result,"TTS complete") && ptt.peak>2400);
    int prior=sent;hold_ptt(60);assert(sent==prior);release_ptt();
    clip_ready=-1;say_pick(2);feed(1);tap_face(tx_face());feed(40);assert(!active_mic && sent==prior);release_ptt();
    clip_ready=96000;say_pick(2);feed(2);hold_ptt(46);assert(ptt.live && !active_mic);
    release_ptt();assert(cancelled==8 && opened && !ptt.mic);
    tap_face(mic_face());assert(page==VOICE && !say.selected && !ptt.mic);
    draw();hold_ptt(35);assert(active_mic && ptt.live && !ptt.clip);
    release_ptt();assert(opened && !ptt.mic && !ptt.live && cancelled==9);
    feed(50);assert(!active_mic && !ptt.mic && opened && cancelled==9);
    if(!nfm) {
        /* A -61 dBFS floor with a small DC offset can look centered just
           after the LR has returned to IQ input. Do not play the noise. */
        assert(action(SOUND) && audible);
        set_tone(0);src_ch=0;hold_ptt(35);assert(ptt.live);
        int played=writes;
        noisy_return=true;release_ptt();feed(300);
        assert(opened && !ptt.live && !active_mic && !passing && writes==played);
        assert(power>=-64 && power<=-58);
        for(int divisor=3;divisor<=10;divisor+=7) {
            noisy_return=divisor;
            reset_signal();feed(100);
            assert(!passing && writes==played);
        }
        noisy_return=false;src_ch=channel;feed(60);
        assert(passing && writes>played);
        src_ch=0;feed(20);assert(!passing);
    }
    hold_ptt(35);leave();assert(cancelled==(nfm?10:11) && !active_mic && !opened);
    sent=cancelled=0;finger=(lap_touch_t){0};
    puts("PASS: TTS hold and swipe guards, one shot, no mic, failure, release to stop, voice return");
    puts("PASS: PTT hold, busy, denial, actual PCM, tone, release, drag out, overlay, stall, timeout, exit");
}
/* A broadband rise every 120 ms must not open the whole window like
   voice. Compare it with a weaker voiced input, at the same sample rate. */
static void check_lr_tapping(void){
    unsigned seed=8911;
    double raw=0,filtered=0,voice_in=0,voice_out=0;
    level=3;nr_start(false,1);
    for(int j=0;j<200;j++) {
        int16_t frame[128];
        for(int i=0;i<128;i++) {
            seed=seed*1664525u+1013904223u;
            int v=((int)(seed>>20)-2048)*(j%15<3?70:15)/100;
            if(j>=150) v=960*sin((j*128+i)*2*3.14159265*965/16000);
            frame[i]=v;
            if(j>=30 && j<135) raw+=(double)v*v;
            if(j>=174) voice_in+=(double)v*v;
        }
        nr_process(frame,128,-13,true);
        for(int i=0;i<128;i++) {
            double p=(double)frame[i]*frame[i];
            if(j>=30 && j<135) filtered+=p;
            if(j>=174) voice_out+=p;
        }
    }
    printf("LR repeated bursts %.1f dB, 965 Hz %.1f dB\n",10*log10(filtered/raw),10*log10(voice_out/voice_in));
    assert(filtered<raw/25 && voice_out>voice_in*.60);
}
static void check_reduction(void){
    unsigned seed=45;
    for(int sx=0;sx<2;sx++){
        level=3;nr_start(sx,1);
        double raw=0,after=0;
        int peak=0;
        for(int j=0;j<180;j++){
            int16_t q[128];
            for(int i=0;i<128;i++){
                seed=seed*1664525u+1013904223u;
                int v=((int)(seed>>20)-2048)/(sx?2:3);
                if(j==134 && i<32) v+=(int)(6600*sin(i*2*3.14159265*1800/16000));
                q[i]=v;
                if(j>=30 && j<130)raw+=(double)v*v;
            }
            nr_process(q,128,sx?-86:-15,true);
            for(int i=0;i<128;i++){
                if(j>=30 && j<130)after+=(double)q[i]*q[i];
                if(j>=134 && j<=139 && abs(q[i])>peak)peak=abs(q[i]);
            }
        }
        printf("NR %s: synthetic noise %.1f dB, burst peak %d\n",sx?"SX":"LR",10*log10(after/raw),peak);
        assert(after<raw/10 && peak>3000);
        if(sx) {
            /* An already qualified SX carrier can fade without closing. */
            nr_start(true,0);
            for(int j=0;j<14;j++) {
                int16_t voice_block[128];
                for(int i=0;i<128;i++) voice_block[i]=(int16_t)(5000*sin((j*128+i)*2*3.14159265*1000/16000));
                nr_process(voice_block,128,j<12?-70:-94,true);
                if(j>=12) {
                    int peak=0;
                    for(int i=0;i<128;i++) if(abs(voice_block[i])>peak) peak=abs(voice_block[i]);
                    assert(peak>3000);
                }
            }
            int16_t closed[128]={10000};
            nr_process(closed,128,-91,false);
            for(int i=0;i<128;i++) assert(!closed[i]);
        }
        int16_t tail[240];memset(tail,0x7f,sizeof tail);
        nr_process(tail,240,sx?-125:-60,true);
        for(int i=0;i<240;i++)assert(!tail[i]);
    }
}
static void check_usb(void) {
    usb_present=1;enter();feed(510);assert(tx_enabled);
    assert(link_mode==NATIVE && opened && !rtl && !usb_open && freq==446081250);
    key(LAP_KEY_CHAR,'l');assert(options==5);picked(LINK_AUTO);feed(100);
    assert(link_mode==LINK_AUTO);
    assert(rtl && opened && usb_open && passing && heard==1 && freq==446143750);
    assert(audible);
    key(LAP_KEY_CHAR,'l');assert(options==5);picked(HYBRID);
    hold_ptt(40);int before=writes;
    assert(ptt.live && suppress && together && ptt.hz==446081250);
    hold_ptt(40);assert(writes==before);release_ptt();feed(40);
    assert(writes>before && !suppress);
    set_link(MONITOR);hold_ptt(40);before=writes;
    hold_ptt(30);assert(ptt.live && prefs.view==DATA && seen && writes==before);
    release_ptt();set_link(DUPLEX);
    standby_code=3;hold_ptt(40);before=writes;hold_ptt(40);
    assert(ptt.live && together && writes>before && ptt.hz==462562500 && ptt.tone==3 && freq==446143750);
    usb_present=0;hold_ptt(35);
    assert(!ptt.mic && !together && !rtl && opened && !usb_open && ptt.blocked);
    release_ptt();hold_ptt(30);assert(!ptt.mic);release_ptt();
    usb_present=1;feed(510);assert(usb_open);
    frs[1]=false;standby=channel;hold_ptt(30);assert(!ptt.mic);release_ptt();
    set_link(NATIVE);feed(12);assert(opened && !usb_open);leave();usb_present=0;
    sent=cancelled=0;
    puts("PASS: native startup with USB attached, opt-in Auto, USB offset FM, hybrid, monitor, split TX and disconnect interlocks");
}
static void check_messages(void) {
    W=52;H=69;offers=0;enter();feed(40);assert(offers==7);
    assert(touch(48,strip.y+1) && page==MESSAGES);
    assert(panel_face(ONE+3).w>=24 && panel_face(ONE+4).w>=24);
    strcpy(book.slots[1].name,"WATERFRONT");
    for(int compact=0;compact<2;compact++) {
        prefs.compact=compact;
        check_actions=true;mic_glyphs=0;draw();check_actions=false;
        face_t mic=mic_face(),send=tx_face();
        assert(mic.w==20 && mic.h==9 && send.w==31 && send.x+send.w<mic.x);
        assert(mic_glyphs>=12);
        tap(MENU);assert(picked==tts_options_pick);picked(5);draw();assert(auto_page);
        tap(EXIT);draw();assert(!auto_page);
    }
    prefs.compact=0;
    hold_ptt(40);assert(!active_mic && !sent);release_ptt();
    clip_ready=36000;
    char spoken[81];
    say_phrasing(spoken,"433.450 MHz.  Ready... Over. ");
    assert(!strcmp(spoken,"433.450 MHz,  Ready... Over. "));
    say_phrasing(spoken,"Ready? Go! Wait. Copy. Over.");
    assert(!strcmp(spoken,"Ready? Go! Wait, Copy, Over."));
    say_phrasing(spoken,"");
    assert(!*spoken);
    recall(0);
    feed(2);
    assert(!strcmp(prepared_text,"Copy that, Over."));
    assert(!strcmp(say.text,"Copy that. Over.") && !strcmp(book.slots[0].text,say.text));
    typed="Report from base.";
    key(LAP_KEY_CHAR,'R');assert(!strcmp(started,"R"));feed(14);
    assert(say.selected && say.length && !strcmp(say.text,typed) && clip_wave.n==140);
    tap(ONE+1);assert(!strcmp(started,typed));accept=2;typed="discard";feed(2);accept=1;
    assert(!strcmp(say.text,"Report from base."));
    tap(MENU);picked(3);assert(options==6);picked(3);typed="BASE";feed(3);
    assert(slot==3 && !strcmp(book.slots[3].name,"BASE"));
    leave();enter();feed(5);select_page(MESSAGES);tap(ONE+6);feed(20);
    assert(slot==3 && !strcmp(say.text,"Report from base."));
    tap(ONE+2);request="p1";hold_ptt(30);release_ptt();
    assert(inbox==1 && preview_count==clip_ready && !sent && !active_mic && slot==3);
    tap(MENU);picked(2);feed(1);assert(slot==0 && inbox<0 && say.selected);
    request="report";feed(2);assert(inbox==0 && slot==0);tap(MENU);picked(2);feed(1);
    assert(strstr(say.text,"channel 7.") && !sent);
    request="p4";feed(1);inbox_at=clock_ms-60000;feed(1);assert(inbox<0);
    tap(ONE+6);feed(2);answered=0;tap(MENU);picked(4);feed(2);assert(book.slots[3].name[0]);
    sd_error=-1;answered=1;tap(MENU);picked(4);feed(3);assert(book.slots[3].name[0]);
    sd_error=0;tap(MENU);picked(4);feed(3);assert(!book.slots[3].name[0] && slot<0);
    tap(ONE);typed="   ";feed(2);assert(!strcmp(say.text,"Report from base."));
    tap_face(mic_face());assert(!say.selected && page==VOICE && !ptt.mic);
    draw();tap_face(tab_span(strip,3,2));draw();
    assert(page==MESSAGES && say.selected && say.length && !ptt.mic);
    leave();enter();feed(5);select_page(MESSAGES);draw();tap(ONE+7);typed="A new preset";feed(1);
    assert(dialog_kind==NAME_SLOT && say.dialog>0);typed="NOTE";feed(4);
    assert(slot==4 && !strcmp(book.slots[4].text,"A new preset"));
    tap(ONE+8);typed="SECOND";feed(4);
    assert(slot==5 && !strcmp(book.slots[5].name,"SECOND"));
    W=47;H=26;draw();
    assert(!strip.h && mic_face().w>=18 && mic_face().h>=4);
    assert(tx_enabled && tts_send_ready());menu();picked(options-1);assert(picked==tx_pick);picked(1);feed(20);
    assert(tts_send_ready() && !strcmp(message_state(true),"READY"));
    assert(!strcmp(message_state(false),"CLIP READY"));
    previewing=true;assert(!tts_send_ready());previewing=false;
    assert(!sent && !active_mic);
    for(int i=0;i<6;i++) {
        W=(int[]){28,36,44,48,52,106}[i];H=(int[]){22,40,50,38,69,30}[i];
        feed(2);
    }
    link_mode=DUPLEX;standby_code=3;code=0;assert(say_lead()==12800);
    leave();
    puts("PASS: TTS keyboard, edit cancel, waveform, SD reload + failure, preview interlock, routine staging, expiry, split lead");
}
static void check_sx_send(void) {
    W=52;H=69;nfm=1;kind=LAP_RADIO_KIND_SX1262;
    src_ch=sent=auto_frames=0;
    clock_ms+=LAP_NFM_PAUSE_MS; /* Previous LR session used the shared cooldown. */
    enter();feed(150);select_page(MESSAGES);draw();
    assert(sx_source() && seen && !occupied && tx_enabled);
    clip_ready=8000;say_prepare("Signal check SX");feed(4);
    consent=1;assert(tx_enabled);
    assert(!automatic.dialog && !sent);
    tap_face(tx_face());
    assert(!automatic.dialog && automatic.armed && automatic.action==-1 && !sent);
    feed(250);assert(automatic.stage==GUARD_AUTO && !sent);
    feed(100);assert(sent==4000 && !active_mic && !ptt.mic && !automatic.armed && !allowed);
    leave();sent=auto_frames=0;
    puts("PASS: SX TX enabled at startup without sending, single tap, quiet check, one send, return to RX");
}
static void check_auto(void) {
    W=52;H=69;src_ch=0;enter();feed(150);select_page(MESSAGES);
    assert(seen && !occupied && !sent);
    char safe[81];
    assert(speech_clean(safe,"Class. Sh1t! F.u.c.k. Good.") && !strcmp(safe,"Class. beep! beep. Good."));
    assert(!report_allowed("May day!") && !report_allowed("s.o.s.") && !report_allowed("MAYDAY"));
    assert(report_allowed("Station five, radio check."));
    choose_auto(8);typed="Private,example";feed(4);
    assert(speech_clean(safe,"Private library. Example.") && !strcmp(safe,"beep library. beep."));
    assert(!strcmp(filter_saved,"private example"));
    choose_auto(8);typed="";feed(4);assert(!custom_words[0]);
    assert(tx_enabled);
    clip_ready=8000;say_prepare("Mayday");feed(3);choose_auto(0);assert(!automatic.dialog);
    say_prepare("Signal check");feed(2);
    consent=-1;tap_face(tx_face());assert(!automatic.dialog && !automatic.armed);
    feed(25);assert(!automatic.armed && !sent);
    consent=1;tap_face(tx_face());feed(100);assert(automatic.stage==GUARD_AUTO && !sent);
    touch(5,5);feed(4);assert(!automatic.armed && !sent);
    choose_auto(0);feed(20);src_ch=7;feed(60);assert(!automatic.armed && !sent);
    src_ch=0;feed(140);
    tools_pick(3);assert(voice_0dbm);
    tap_face(tx_face());assert(automatic.radio==LAP_NFM_LR_0DBM);
    feed(350);
    assert(sent==4000 && !ptt.mic && !active_mic && !automatic.armed && !allowed);
    choose_auto(0);assert(!automatic.dialog && too_soon(clock_ms));
    last_attempt-=61000;choose_auto(0);assert(!automatic.dialog && duplicate(clock_ms));
    choose_auto(2);feed(5);assert(automatic.armed);
    tools_pick(3);assert(!voice_0dbm && !automatic.armed && !allowed);
    choose_auto(2);feed(5);assert(automatic.armed);
    request="p2";feed(2);assert(inbox==2 && !automatic.stage);
    request="p1";auto_frames=0;feed(100);assert(automatic.stage==GUARD_AUTO);
    request="p1";feed(250);assert(sent==8000 && automatic.armed && !automatic.stage && !active_mic);
    request="p1";feed(50);assert(!automatic.stage && sent==8000);
    tune(8,true);feed(2);assert(!automatic.armed && allowed==0);
    choose_auto(1);feed(5);assert(automatic.armed && allowed==1);
    /* Advance the host clock, keeping RX fresh just as continuous reception does. */
    const uint32_t start=clock_ms;
    const uint32_t elapsed[]={1799990,1800000,1800010,3600000,86400000};
    for(unsigned i=0;i<sizeof elapsed/sizeof elapsed[0];i++) {
        clock_ms=start+elapsed[i]-10;last_data=clock_ms;feed(1);
        assert(automatic.armed && allowed==1 && !automatic.stage && sent==8000);
        assert(!strcmp(auto_status(clock_ms),"AUTO report / ARMED"));
    }
    request="report";auto_frames=0;feed(360);
    assert(sent==12000 && automatic.armed && !automatic.stage && !active_mic);
    auto_menu();assert(!automatic.armed && !allowed);
    request="report";feed(5);assert(inbox==0 && !automatic.stage && sent==12000);
    choose_auto(1);feed(5);assert(automatic.armed);
    menu();picked(options-1);assert(picked==tx_pick);picked(0);
    assert(!tx_enabled && !allowed && !automatic.armed);
    enable_tx(1);choose_auto(1);feed(5);assert(automatic.armed);
    leave();
    assert(!allowed && !automatic.armed);
    puts("PASS: recurring arm past 30 minutes and 24 hours, report, OFF, exit, cancellation, busy TX, cooldown, duplicate, text checks");
}
#ifdef STAR_IMBE
static void capture_p25_draw(void) {
    drawn_labels[0]=0;
    capture_labels=true;
    draw();
    capture_labels=false;
}
static int occurrences(const char *s) {
    int count=0;
    for(const char *p=drawn_labels;(p=strstr(p,s));p+=strlen(s))count++;
    return count;
}
static void check_p25_labels(void) {
    const lap_p25_stats_t previous=digi,previous_last=last_burst;
    bool was_on=radio.on,was_passing=passing;
    radio.on=false;
    digi=(lap_p25_stats_t){0};
    last_burst=(lap_p25_stats_t){0};
    char local_id[12];snprintf(local_id,sizeof local_id,"ID %u",group.unit);

    capture_p25_draw();
    assert(occurrences("LOCAL NAC 293")==1 && occurrences("NAC 293")==1);
    assert(occurrences("TG 1")==1 && occurrences(local_id)==1);
    assert(occurrences("No received call")==1 && !occurrences(" ID 0"));
    capture_labels=true;menu();capture_labels=false;
    assert(!*menu_details[0] && !*menu_details[1] && !*menu_details[2]);

    digi=(lap_p25_stats_t){.nid=1,.nac=0x321,.tg=42,.unit=9876};
    passing=true;capture_p25_draw();
    assert(strstr(drawn_labels,"RX    NAC 321  TG 42  ID 9876"));
    passing=false;capture_p25_draw();
    assert(strstr(drawn_labels,"LAST  NAC 321  TG 42  ID 9876"));
    select_view(SCOPE);capture_p25_draw();
    assert(occurrences("NAC 293 TG 1")==1 && occurrences(local_id)==1);
    assert(occurrences("LAST ID 9876")==1);

    select_page(RADIO);select_view(DATA);capture_p25_draw();
    assert(occurrences("293")==1 && occurrences(local_id)==1);
    digi=(lap_p25_stats_t){.nid=1,.nac=0x321};capture_p25_draw();
    assert(strstr(drawn_labels,"LAST  NAC 321  TG --  ID --") && !occurrences(" ID 0"));

    select_page(DIGITS);
    int wide=W,tall=H;W=32;H=26;capture_p25_draw();
    capture_labels=true;menu();capture_labels=false;
    assert(!strcmp(menu_details[0],"293") && !strcmp(menu_details[1],"1"));
    assert(!strcmp(menu_details[2],local_id+3));
    W=wide;H=tall;layout(W,H);
    radio.on=was_on;passing=was_passing;digi=previous;last_burst=previous_last;
}
void star_sx_frontend(int16_t *x,int count,int init) {
    if(init){edge=(lap_p25_sx_t){0};}
    for(int k=0;k<count;k++)x[k]=lap_p25_sx_sample(&edge,x[k]);
}
#ifdef STAR_DMR_RX
#include "star_dmr.h"
#include "star_dmr_ambe.h"

/* Send a generated direct-mode call through the actual card, including the
 * LR discriminator or the SX slope equalizer, the worker and speaker. */
static void dmr_card_call(bool sx, bool wrong_destination) {
    const star_dmr_channel_t chan={STAR_DMR_DIRECT,2,7};
    const star_dmr_call_t call={.source=1234567,.destination=100123};
    static const int coeff[9]={22,15,20,159,48,3,4,7,5};
    star_dmr_codeword_t words[3];
    star_dmr_tx_t tx;
    for(int i=0;i<3;i++)assert(star_dmr_ambe_pack(coeff,&words[i]));
    enum { BURSTS=16, PRE=288, N=PRE+288*BURSTS };
    static uint8_t symbols[N];
    for(int i=0;i<N;i++)symbols[i]=(i&1)?1:3;
    for(int j=0;j<BURSTS;j++) {
        uint8_t b[STAR_DMR_BURST_BYTES];
        if(j<2)assert(star_dmr_tx_begin(&tx,&chan,&call,b));
        else if(j==BURSTS-1)assert(star_dmr_tx_end(&tx,b));
        else assert(star_dmr_tx_voice(&tx,words,b));
        star_dmr_burst_to_dibits(b,symbols+PRE+288*j);
    }
    typed=wrong_destination?"100124":"100123";
    menu();picked(5);poll_id();
    assert(dmr_group.unit==call.destination+wrong_destination);
    assert(!passing && !pending_audio && !digi.frames && !last_burst.ldu);
    const int before=writes;
    const int rate=sx?LAP_NFM_RATE:STAR_IQ_RATE;
    double phase=0.0;
    for(int i=0;i<N*rate/4800;) {
        const int chunk=sx?156:1250;
        int n=0;
        for(;n<chunk && i<N*rate/4800;++i,++n) {
            int symbol=symbols[i*4800/rate];
            double hz=(symbol&2?-1:1)*(symbol&1?1944.:648.);
            if(sx && support_iq) {
                unsigned bits=0;
                for(int j=0;j<4;j++) {
                    int d=symbols[(4*i+j)*4800/(4*rate)];
                    double deviation=(d&2?-1:1)*(d&1?1944.:648.);
                    phase+=6.283185307179586*(5500+deviation)/(4*rate);
                    bits|=((cos(phase)>0) | ((sin(phase)>0)<<1))<<(2*j);
                }
                iq[2*n]=bits;
                iq[2*n+1]=-2;
            } else if(sx) {
                double z=hz/1800.;
                /* A single RSSI spike must not set the level of every later burst. */
                iq[2*n]=i==850 ? 50*210 : 50*lrint(356-24*z+5*z*z);
                iq[2*n+1]=-831;
            } else {
                phase+=6.283185307179586*hz/rate;
                iq[2*n]=(int16_t)lrint(13000*cos(phase));
                iq[2*n+1]=(int16_t)lrint(13000*sin(phase));
            }
        }
        clock_ms+=10;
        last_data=clock_ms; /* mirror the live receive loop for each injected block */
        p25_rx_block(sx,n,rate);
        p25_audio(clock_ms);
        speaker_flush();
    }
    printf("DMR card sx=%d mismatch=%d sync=%u clear=%u frames=%u audio=%d\n",
        sx,wrong_destination,digi.sync,digi.clear,digi.frames,writes-before);
    fflush(stdout);
    assert(p25_started && !p25_fault && digi.sync);
    if(wrong_destination)assert(writes==before && !digi.frames);
    else {
        assert(digi.clear>=6 && digi.frames>=18 && writes>before);
        assert(digi.unit==call.source && digi.hdu==call.destination);
        assert(digi.nac==chan.colour_code && digi.duid==chan.slot);
    }
}

static void check_dmr_live(void) {
    const int before_reads=reads,before_cancelled=cancelled;
    const unsigned before_gain=mic_level;
    const int before_sent=sent;
    mic_level=175;
    select_page(DIGITS);
    feed(6);

    tap(TX);
    hold_ptt(5);
    release_ptt();
    assert(!dmr_tx.begins && !active_mic && opened);

    dmr_tx.busy_attempts=2;
    hold_ptt(40);
    assert(dmr_tx.begins==3 && !dmr_tx.busy_attempts && dmr_tx.holds>1);
    assert(active_mic && !opened && ptt.tx==DMR_LIVE_HANDLE && ptt.live);
    finger=(lap_touch_t){0};
    feed(1);
    assert(dmr_tx.finishes==1 && !active_mic && !opened);
    feed(25);
    assert(dmr_tx.finishes==1 && dmr_tx.drain_polls==3 && !dmr_tx.active);
    assert(!ptt.tx && opened && cancelled==before_cancelled);

    dmr_tx.busy_attempts=100;
    hold_ptt(20);
    assert(dmr_tx.begins>3 && dmr_tx.busy_attempts<100 && !dmr_tx.active);
    const int busy_begins=dmr_tx.begins;
    release_ptt();
    assert(dmr_tx.begins==busy_begins && dmr_tx.finishes==1);
    assert(!active_mic && !ptt.tx && opened && cancelled==before_cancelled);
    dmr_tx.busy_attempts=0;

    hold_ptt(40);
    assert(dmr_tx.active && active_mic && ptt.live);
    overlay=1;
    feed(1);
    overlay=0;
    assert(cancelled==before_cancelled+1 && !dmr_tx.active && !active_mic && !ptt.tx);
    release_ptt();
    assert(dmr_tx.finishes==1 && opened && reads==before_reads && sent==before_sent);
    mic_level=before_gain;
}

static void check_dmr_card(bool sx) {
    assert(!strcmp(ptt_reason(LAP_RX_ENOMEM),"Not enough memory"));
    assert(!strcmp(ptt_reason(LAP_RX_EBUSY),"Radio busy"));
    int before=sent;
    memset(&dmr_tx,0,sizeof dmr_tx);
    legacy_worker=true;
    unsigned prior=pushed;
    key(LAP_KEY_CHAR,'d');feed(8);
    assert(digital && dmr && p25_fault && !dmr_ready && prior==pushed);
    key(LAP_KEY_CHAR,'d');feed(3);
    legacy_worker=false;
    menu();picked(0);assert(options==5);picked(4);feed(8);
    assert(digital && dmr && p25_started && !p25_fault && dmr_ready);
    hold_ptt(40);release_ptt();
    assert(!dmr_tx.begins && !active_mic && !ptt.tx && sent==before && opened);
    assert(dmr_group.nac==(LAP_DMR_ANY_CC|LAP_DMR_ANY_SLOT) && !dmr_group.unit);
    menu();picked(3);assert(options==17);picked(8);
    menu();picked(4);assert(options==3);picked(2);
    assert(dmr_group.nac==(7|LAP_DMR_SLOT_2));
    const char *prior_text=typed;
    typed="16777216";menu();picked(5);poll_id();
    assert(!dmr_group.unit);
    const lap_p25_config_t rx_before=dmr_group;
    select_page(MESSAGES);
    menu();picked(5);assert(options==8 && picked==bench_pick);
    assert(bench.dbm==-9 && !bench.source && !bench.destination);
    picked(4);assert(options==32);picked(31);assert(bench.dbm==22);
    bench_power(32);assert(bench.dbm==22);
    bench_pick(3);assert(options==16);picked(15);bench_pick(2);
    typed="16777215";bench_pick(0);poll_id();
    select_page(DIGITS);feed(3);
    hold_ptt(40);release_ptt();
    assert(!dmr_tx.begins && !active_mic && !ptt.tx && !bench.destination && opened);
    select_page(MESSAGES);
    typed="65537";bench_pick(1);poll_id();
    typed="801";bench_pick(5);poll_id();assert(bench.delay_us==(sx?0:500));
    typed="300";bench_pick(5);poll_id();
    assert(bench.source==16777215 && bench.destination==65537 && bench.cc==15 &&
           bench.individual==1 && bench.delay_us==300);
    assert(!memcmp(&rx_before,&dmr_group,sizeof rx_before));
    bench_menu();picked(7);assert(picked==tx_pick);picked(0);
    assert(!tx_enabled);bench_send();assert(!bench.dialog && !ptt.mic);
    enable_tx(1);
    check_dmr_live();
    select_page(MESSAGES);
    feed(3);
    say.selected=true;say.handle=93;say.length=160001;clip_ready=160000;drawn=0;
    bench_send();assert(!ptt.mic && !bench.dialog);
    say.length=160000;
    draw();tap_face(tx_face());assert(bench.dialog==-1 && !radio.on && !active_mic);
    lap_dmr_bench_t bad=asked;
    bad.dbm=23;assert(!lap_dmr_bench_valid(&bad));
    bad.dbm=-10;assert(!lap_dmr_bench_valid(&bad));
    bad.dbm=-9;bad.source=0;assert(!lap_dmr_bench_valid(&bad));
    int was=bench_polls;
    bench_answer=0;ptt_step(clock_ms);assert(bench_polls==was+1 && !ptt.tx);
    bench_answer=LAP_RX_EACCES;ptt_step(clock_ms);assert(radio.on && !ptt.mic);
    feed(20);draw();tap_face(tx_face());bench_answer=90;ptt_step(clock_ms);ptt_step(clock_ms);
    assert(ptt.live && ptt.tx==90 && !active_mic && asked.hz==station(channel));
    /* The same button stops an active clip. A trailing tap cannot restart it. */
    tap_face(tx_face());assert(radio.on && !ptt.mic && !bench.dialog);
    tap_face(tx_face());assert(radio.on && !ptt.mic && !bench.dialog);
    feed(20);tap_face(tx_face());ptt_step(clock_ms);ptt_step(clock_ms);
    assert(ptt.live && ptt.tx==90);
    bench_answer=0;ptt_step(clock_ms);assert(radio.on && !ptt.mic && !bench.dialog);
    memset(&say,0,sizeof say);
    clip_ready=0;select_page(DIGITS);feed(6);
    dmr_card_call(sx,false);
    dmr_card_call(sx,true);
    if(sx) {
        support_iq=1;
        dmr_card_call(true,false);
        assert(sx_sign && last_filter.bw==-29300 && last_filter.offset==-5500);
        dmr_card_call(true,true);
        support_iq=0;
    }
    typed=prior_text;
    mode_pick(3);
    assert(digital && !dmr && !passing && !pending_audio);
    mode_pick(0);
    assert(!digital && !dmr && !p25_started);
}
#endif
void star_card_test(void) {
    W=52;H=69;
    for(int sx=0;sx<=1;sx++) {
        nfm=sx;kind=sx?LAP_RADIO_KIND_SX1262:LAP_RADIO_KIND_LR2021;
        sent=cancelled=0;enter();feed(40);
        assert(opened && !digital);
        assert(tx_enabled);
#ifdef STAR_DMR_RX
        check_dmr_card(sx);
#endif
        key(LAP_KEY_CHAR,'g');feed(10);
        assert(digital && group.unit==1001u+(unsigned)sx && p25_started);
        check_p25_labels();
        if(sx) {
            assert(last_filter.rx==radio.h && last_filter.bw==29300 && last_filter.offset==15515);
            assert(edge.dc==0); /* queued analog samples didn't reach the discriminator */
            for(int k=0;k<32;k++){iq[2*k]=-16600;iq[2*k+1]=-831;}
            p25_rx_block(true,32,LAP_NFM_RATE);
            assert(power==-83 && edge.dc==-16600);
            digi.ldu=1;digi.clear=1;digi.frames=9;block_log[0]='=';
            input_break();
            assert(!p25_started && !digi.ldu && !passing && !pending_audio);
            assert(last_burst.frames==9 && last_blocks[0]=='=');
            input_break();assert(last_burst.ldu==1);
            reset_signal();assert(!last_burst.ldu);
            feed(10);assert(p25_started);
        }
        const int before_cancelled=cancelled;
        set_tone(1);hold_ptt(18);
        assert(active_mic && !sent && ptt.tone==0);
        hold_ptt(125);
        assert(active_mic && ptt.live && sent>=800 && digi.ldu>=2);
        release_ptt();
        assert(cancelled==before_cancelled+1 && !active_mic && !ptt.tx && opened && p25_started);
        clip_ready=16001;clip_reads=0;int previous=sent;
        select_page(MESSAGES);say_pick(2);feed(5);
        hold_ptt(11);assert(!active_mic && sent==previous && !ptt.tx);
        release_ptt();assert(!encoded && !active_mic && sent==previous);
        drain_checks=0;tap_face(tx_face());assert(!ptt.mic && sent==previous);
        hold_ptt(210);assert(drain_checks>=4);assert(!active_mic && !encoded && !ptt.tx && sent>previous);
        assert(ptt.result && !strcmp(ptt.result,"TTS complete"));
        previous=sent;hold_ptt(50);assert(!active_mic && sent==previous);
        release_ptt();
        mode_pick(0);assert(!digital && !p25_started);
        if(sx)assert(!last_filter.bw && !last_filter.offset);
        leave();
    }
}
#else
int main(void){
    prefs.compact=1;
    expected_labels=2;key_face((face_t){5,7,19,4},"MIC","100%",LAP_CYAN,true);
    assert(!expected_labels);
    expected_labels=1;key_face((face_t){5,7,19,5},"VOICE",NULL,LAP_CYAN,false);
    assert(!expected_labels);
    prefs.compact=0;
    check_lr_tapping();
    check_reduction();
    int16_t snap[800]={0};
    snap[168]=-19500;
    measure_voice(snap,800,true);
    assert(af_max==19500 && af_now==19500);
    memset(snap,0,sizeof snap);
    measure_voice(snap,800,false);
    assert(!af_now && af_max==19500);
    assert(lap_main()->flags==(LAP_CAP_RADIO_RX|LAP_CAP_MIC|LAP_CAP_RADIO_TX));
    assert(!strcmp(lap_main()->name,"StarLight") && !strcmp(lap_main()->id,"walkie"));
    enter();assert(audible && !writes);
    kind=LAP_RADIO_KIND_SX1262;feed(2);assert(!opened && audible);
    assert(action(SOUND) && !audible);
    kind=LAP_RADIO_KIND_LR2021;busy=1;feed(210);assert(!opened);
    busy=0;feed(210);assert(opened && !passing && !writes);
    assert(tx_enabled);int widths[]={48,64,32,116,52,52,113},heights[]={64,21,16,28,69,70,30};
    for(int shape=0;shape<7;++shape) {
        W=widths[shape];H=heights[shape];
        draw();
        for(int i=0;i<16;++i) {
            digits(i+1);
            assert(channel==i+1 && freq==446006250u+i*12500u);
        }
        tap(TX);assert(!audible && !writes && notice && !strcmp(notice,"Hold TX to talk"));
        tap(UP);assert(channel==1);tap(DOWN);assert(channel==16);
        tap(HASH);draw();assert(bank==1 && channels()==22);
        for(int i=0;i<22;i++) {
            digits(i+1);
            uint32_t base=i<7?462562500u:i<14?467562500u:462550000u;
            assert(channel==i+1 && freq==base+(i<14?i%7:i-14)*25000u);
        }
        tap(UP);assert(channel==1 && freq==462562500);
        tap(HASH);assert(bank==0 && channel==16);
    }
    W=52;H=69;draw();
    assert(plot.h==17 && faces[ONE].h==4 && strip.h==4);
    unsigned save_freq=freq;
    finger=(lap_touch_t){.x0=200,.y0=56*17};
    sw=LAP_SWIPE_LEFT;draw();assert(page==VOICE && freq==save_freq);
    tap(MENU);assert(options==15);picked(13);assert(options==4);picked(0);draw();
    assert(page==RADIO && freq==save_freq);
    tap(ONE);assert(options==5);picked(2);assert(level==0);
    tap(ONE);picked(0);assert(level==3);
    tap(ONE+1);assert(options==2);picked(1);assert(channels()==22 && freq==462562500);
    tap(ONE+1);picked(0);
    assert(channels()==16);tap(MENU);picked(13);picked(1);draw();assert(page==DISPLAY);
    tap(ONE+1);draw();assert(prefs.light==1 && saved.light==1);
    tap(ONE+2);draw();assert(prefs.light==2);
    tap(ONE+1);draw();assert(!prefs.light && saved.tint==2);
    tap(ONE+1);draw();assert(prefs.light==2);
    tap(ONE);draw();assert(prefs.light==1);
    tap(ONE+3);draw();assert(saved.compact);
    init_display();draw();assert(prefs.compact && prefs.light==1 && page==DIGITS);
    select_page(DISPLAY);tap(ONE+3);draw();assert(!saved.compact);
    tap(ONE+5);draw();assert(prefs.audio);
    tap(ONE+5);draw();assert(!prefs.audio);
    tap(HASH);draw();assert(prefs.span==2 && prefs.view==SCOPE);
    tap(STAR);draw();assert(prefs.span==1);
    select_view(FALL);
    sw=LAP_SWIPE_RIGHT;draw();assert(page==MESSAGES);
    assert(touch(7,strip.y+1) && page==DIGITS);
    digits(16);feed(2);int oldlines=lines;seq++;feed(2);
    assert(lines==oldlines+1 && actual_line.center_hz==freq && strongest==128);
    finger.y0=22*17;sw=LAP_SWIPE_LEFT;draw();
    assert(prefs.view==SCOPE && images>0);int serial=plotted;
    draw();assert(plotted==(unsigned)serial);
    sw=LAP_SWIPE_LEFT;draw();assert(prefs.view==DATA);feed(5);
    sw=LAP_SWIPE_LEFT;draw();assert(prefs.view==FALL);
    tap(MENU);picked(13);picked(1);draw();assert(page==DISPLAY);tap(ONE+1);draw();assert(!prefs.light);
    tap(ONE+8);draw();assert(prefs.zoom==1);
    tap(ONE+8);draw();tap(ONE+8);draw();assert(!prefs.zoom);
    assert(touch(7,strip.y+1) && page==DIGITS);
    select_page(MIX);draw();
    face_t box=mix_box();
    assert(touch(4,box.y+3) && audio_level==100);
    assert(touch(4,box.y+box.h-3) && audio_level==0);
    assert(touch(17,box.y+3) && mic_level==300);
    assert(touch(47,box.y+12) && mic_level==100 && audio_level==100);
    select_page(DIGITS);
    puts("PASS: panel swipes, direct tabs, modes, band, color recall, compact keys, scope, RF deduplication");
    tap(ONE);tap(EXIT);assert(first==-1 && channel==16 && !exits);
    tap(ONE);tap(MENU);assert(channel==1);
    tap(ZERO);tap(ZERO);assert(channel==1 && notice);
    tap(ONE);clock_ms+=1900;draw();assert(first<0 && channel==1);
    tap(STAR);assert(scanning);tap(EXIT);assert(!scanning && !exits);
    tap(MENU);assert(options==15);picked(9);assert(!reduction);menu_pick(8);assert(reduction);
    assert(!boost);menu_pick(9);assert(boost);menu_pick(9);
    tap(MENU);picked(1);assert(options==16);picked(15);assert(channel==16);
    tap(MENU);picked(3);assert(options==10);picked(3);assert(level==3);
    tap(EXIT);assert(exits==1);
    puts("PASS: StarLight keypad in seven layouts, all 38 channels, menus, wrap, cancel, scan and tap guard");
    draw();assert(touch(3,line_y+line_h) && bank==1 && channel==1);
    assert(touch(3,line_y+line_h) && editing);
    const char *p="44608124t";
    while(*p) pad_key(*p++);
    assert(invalid && editing && channel==1);
    pad_key('d');pad_key('5');pad_key('t');
    assert(!editing && channel==7);
    action(TONE);assert(options==STAR_CTCSS_TONES+1);picked(38);
    assert(touch(3,line_y) && bank==0 && channel==16 && code==0);
    key(LAP_KEY_TAB,0);assert(channel==7 && code==38);
    key(LAP_KEY_TAB,0);
    unsigned total=voice.total;draw();draw();assert(total==voice.total);
    puts("PASS: A/B, exact FM keypad, tone picker and signal-driven trace");
    tune(7,true);src_ch=10;key(LAP_KEY_CHAR,'s');feed(120);
    assert(scanning && locked && channel==10 && hint==1 && passing && !writes);
    assert(action(MATCH));
    assert(!scanning && code==1);
    action(SOUND);mix_busy=2;feed(2);assert(audible && pending_audio && !primed && !writes);
    feed(8);assert(writes>0 && audible && primed && !pending_audio);
    int before=writes;
    set_tone(2);feed(20);assert(!passing && writes==before && !pending_audio && !primed);
    gap=LAP_IQ_GAP;feed(1);assert(!hint && !heard && gaps==1);
    stale=freq; tune(11,true);feed(50);assert(!seen && writes==before && !hint);
    stale=0;feed(12);assert(!passing);
    action(PAUSE);assert(!opened&&audible&&!radio.on&&!pending_audio);
    action(PAUSE);feed(20);assert(opened&&audible);
    assert(action(SOUND) && !audible);
    action(PAUSE);action(PAUSE);feed(20);assert(opened&&!audible);
    src_ch=7;
    for(int k=1;k<=(int)STAR_CTCSS_TONES;++k) {
        tone_id=code=k;
        tune(7,true);
        feed(120);
        assert(heard==k && hint==k && passing && !audible);
    }
    puts("PASS: matched all generated CTCSS tones");
    code=0;src_ch=1;action(SCAN);feed(130);assert(channel==1 && locked);
    src_ch=0;feed(120);assert(channel!=1 && !locked);
    clock_ms+=3200;remain=0;draw();assert(!opened&&!radio.on&&!passing);
    close_rx();puts("PASS: radio ownership, scan/hold/resume, 67 Hz match, wrong code, gaps, stale blocks, mute, timeout");
    nfm=1;kind=LAP_RADIO_KIND_SX1262;src_ch=9;tone_id=1;before=writes;
    enter();feed(5);assert(opened && audible && !passing && power==-122 && writes==before);
    action(SCAN);feed(120);
    assert(scanning && locked && channel==9 && hint==1 && passing && power==-82 && writes>before);
    assert(action(SOUND) && !audible && !pending_audio);
    before=writes;
    action(MATCH);set_tone(2);feed(50);assert(!passing && writes==before);
    unsigned nlevels=levels;
    assert(nlevels>1);
    int16_t recent=level_hist[(nlevels-1)%BARS];
    gap=LAP_IQ_GAP;feed(1);assert(!hint && !heard && gaps==1);
    assert(levels==nlevels+1 && level_hist[(nlevels-1)%BARS]==recent);
    assert(level_hist[nlevels%BARS]==LEVEL_GAP);
    gap=LAP_IQ_GAP;feed(1);assert(levels==nlevels+1 && !passing);
    clock_ms+=300;gap=LAP_IQ_GAP;feed(1);assert(levels==0);
    for(int k=1;k<=(int)STAR_CTCSS_TONES;k++) {
        tone_id=code=k;
        tune(9,true);feed(120);
        assert(heard==k && passing && hint==k && !audible);
    }
    assert(audio_band() && have_plot && actual_line.center_hz==4000 && actual_line.span_hz==8000 && strongest==32);
    int rf_before=rf_reads;
    change_source();assert(audio_band() && rf_before==rf_reads);
    select_view(SCOPE);feed(5);assert(plotted==revision);
    tune(1,true);assert(!have_plot && !written && !levels);
    for(int i=0;i<PCM_N;i++)assert(pcm[i]==0);
    close_rx();puts("PASS: SX1262 opt-in, dBm, carrier gate, scan, mismatch, gap and all FM16 CTCSS tones");
    check_vfo();check_ptt();
    check_usb();nfm=0;kind=LAP_RADIO_KIND_LR2021;check_vfo();check_ptt();check_usb();check_messages();
    check_auto();
    check_options_swipe();
    check_sx_send();
}
#endif
