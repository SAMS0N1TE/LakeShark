/* SPDX-License-Identifier: GPL-3.0-only
 * The USB receiver as a second pair of ears. It hears 1 MHz at once, so all
 * channels of a plan light up together, and it plays one of them beside the
 * onboard radio: line B (DUAL) or whichever opens (CATCH). It can also stand
 * in for the onboard receiver on line A. */
static struct {
    int h,error;
    bool present,ready;
    uint32_t tried,looked,center,tap,since,idle_from,flipped;
    unsigned seq;
    int count,open,live;                 /* open: the channel being played */
    bool upper;
    float level_db[32],peak[32],floor;
    uint8_t hits[32];
    uint32_t seen_at[32];
    lap_watch_line_t line;
    lap_watch_iq_t iq;
} ears;
static int watch_gain=LAP_GAIN_AUTO;
static ear_t second;
/* The ears hear FM, so they stay on the FM lines while the onboard radio is
   on a packet mode: then line A as well as B is theirs. */
#define E (st.lines[0])
static uint32_t ear_line_hz(int i) { return E.vfo[i]?E.vfo[i]:plan_hz(E.plan[i],E.ch[i]); }
static int dual_line(void) { return linked?E.sel:1-E.sel; }
/* The channels shown: the plan of line A, or sixteen steps around its VFO. */
static int band_count(void) { return E.vfo[E.sel]?16:plans[E.plan[E.sel]].count; }
static uint32_t band_hz(int i) {
    if(E.vfo[E.sel]) return E.vfo[E.sel]+(i-7)*(int)steps[E.step[E.sel]].hz;
    return plan_hz(E.plan[E.sel],i+1);
}
/* Without an onboard radio the USB receiver is the only one. */
static bool main_usb(void) { return (st.usb || listen_only) && !linked && ears.present; }
static bool watch_wanted(void) { return radio.on && ears.present && (st.second!=EAR_OFF || main_usb()); }
static void watch_close(void) {
    if(ears.h>0) {lap_watch_config_t c={.h=ears.h};lap_p25(LAP_WATCH_CLOSE,&c,sizeof c);}
    ears.h=0;ears.ready=false;ears.seq=0;ears.tap=0;ears.open=-1;ears.live=0;
    memset(ears.level_db,0,sizeof ears.level_db);memset(ears.hits,0,sizeof ears.hits);
    ear_reset(&second);
}
static uint32_t watch_focus(void) {
    if(main_usb()) return checking_tx?tx_hz():rx_hz();
    if(st.second==EAR_DUAL) return ear_line_hz(dual_line());
    /* FRS sits in two groups 5 MHz apart. Take turns while both are quiet. */
    if(!E.vfo[E.sel] && E.plan[E.sel]==FRS) return lap_frs_hz(ears.upper?8:1);
    return ear_line_hz(E.sel);
}
static uint32_t watch_center(uint32_t focus) {
    uint32_t lo=focus,hi=focus;
    if(!main_usb() || st.second) for(int i=0;i<band_count();i++) {
        const uint32_t hz=band_hz(i);
        const int32_t d=(int32_t)(hz-focus);
        if(d>-400000 && d<400000) {if(hz<lo)lo=hz;if(hz>hi)hi=hz;}
    }
    if(hi-lo>800000) {lo=focus-400000;hi=focus+400000;}
    /* The tuner has a spur in the middle of its span. Take the nearest middle
       that misses every channel: well clear if there is one, else just clear. */
    const uint32_t mid=(lo+hi)/2;
    for(int clear=15000;clear>=6200;clear-=8800) for(int k=0;k<180;k++) {
        const uint32_t at=mid+(k&1?-1:1)*(k+1)/2*3100;
        if(at+440000<hi || at>lo+440000) continue;
        int32_t d=(int32_t)(focus-at);
        bool free_here=d>=clear || d<=-clear;
        for(int i=0;i<band_count() && free_here;i++) {d=(int32_t)(band_hz(i)-at);free_here=d>=clear || d<=-clear;}
        if(free_here) return at;
    }
    return mid+3100;
}
static bool covered(uint32_t hz) {
    const int32_t d=(int32_t)(hz-ears.line.center);
    return ears.ready && d>-460000 && d<460000 && (d>6000 || d<-6000);
}
static void watch_line(uint32_t now) {
    unsigned hist[64]={0};
    for(int i=8;i<LAP_WATCH_BINS-8;i++) hist[(ears.line.db[i]+127)/2]++;
    unsigned seen_bins=0;int at=0;
    while(at<63 && (seen_bins+=hist[at])<(LAP_WATCH_BINS-16)*2/5) at++;
    const float floor=at*2-126.f;
    ears.floor=ears.ready?ears.floor+.1f*(floor-ears.floor):floor;
    ears.ready=true;ears.count=band_count();
    ears.live=0;
    float fresh[32]={0};
    for(int i=0;i<ears.count;i++) if(covered(band_hz(i))) {
        const int mid=LAP_WATCH_BINS/2+(int)((int32_t)(band_hz(i)-ears.line.center)*(int64_t)LAP_WATCH_BINS/(int)LAP_WATCH_SPAN);
        float sum=0;
        for(int k=-2;k<=2;k++) if(mid+k>=0 && mid+k<LAP_WATCH_BINS) sum+=powf(10,ears.line.db[mid+k]*.1f);
        fresh[i]=10*log10f(sum/5+1e-13f)-ears.floor;
    }
    for(int i=0;i<ears.count;i++) {
        /* A strong station also raises the channels beside it. */
        const float left=i?fresh[i-1]:0,right=i+1<ears.count?fresh[i+1]:0;
        const bool on=fresh[i]>9 && fresh[i]+2>=left && fresh[i]+2>=right && !(ptt.mic && ptt.live);
        ears.level_db[i]+=(fresh[i]>ears.level_db[i]?.8f:.35f)*(fresh[i]-ears.level_db[i]);
        ears.peak[i]=fresh[i]>ears.peak[i]?fresh[i]:ears.peak[i]*.97f;
        ears.hits[i]=on?ears.hits[i]<9?ears.hits[i]+1:9:ears.hits[i]?ears.hits[i]-1:0;
        if(ears.hits[i]>=2 && on) {ears.seen_at[i]=now;ears.live++;}
    }
}
static uint32_t watch_tap(uint32_t now) {
    if(main_usb()) return checking_tx?tx_hz():rx_hz();
    if(st.second==EAR_DUAL) return ear_line_hz(dual_line());
    if(st.second!=EAR_CATCH || !ears.ready) return 0;
    if(ears.open>=0 && ears.open<ears.count && now-ears.seen_at[ears.open]<1200) return band_hz(ears.open);
    ears.open=-1;
    float best=0;
    for(int i=0;i<ears.count;i++)
        if(ears.hits[i]>=2 && (linked || band_hz(i)!=rx_hz()) && ears.level_db[i]>best) {best=ears.level_db[i];ears.open=i;}
    if(ears.open>=0) {ear_reset(&second);return band_hz(ears.open);}
    if(!E.vfo[E.sel] && E.plan[E.sel]==FRS && now-ears.flipped>700 && !ears.live) {ears.upper=!ears.upper;ears.flipped=now;}
    return 0;
}
static bool ears_line(const int8_t **db,uint32_t *center,unsigned *seq) {
    *db=ears.line.db;*center=ears.line.center;*seq=ears.line.seq;
    return ears.h>0 && ears.ready;
}
static void feed(const int16_t *iq,int n,unsigned rate,uint32_t now);
static void watch_step(uint32_t now) {
    if(now-ears.looked>=1000 || !ears.looked) {
        ears.looked=now;
        const bool was=main_usb();
        onboard();
        ears.present=find_usb()>=0 || ears.h>0;
        if(was!=main_usb()) {watch_close();route_main();}
    }
    if(!watch_wanted()) {if(ears.h>0) watch_close();return;}
    if(ears.h<=0) {
        if(now-ears.tried<700 && ears.tried) return;
        ears.tried=now;
        const uint32_t center=watch_center(watch_focus());
        lap_watch_config_t c={.gain=watch_gain,.center=center,.tap_hz=0};
        const int h=lap_p25(LAP_WATCH_OPEN,&c,sizeof c);
        if(h<=0) {ears.error=h;return;}
        ears.h=h;ears.error=0;ears.center=center;ears.tap=0;ears.since=now;ears.open=-1;
        return;
    }
    ears.line.h=ears.h;
    const int rc=lap_p25(LAP_WATCH_LINE,&ears.line,sizeof ears.line);
    if(rc<0) {ears.error=rc;watch_close();ears.tried=now;ears.present=find_usb()>=0;return;}
    if(rc>0) watch_line(now);
    const uint32_t center=watch_center(watch_focus()),tap=watch_tap(now);
    static int gain_sent;
    if(center!=ears.center || tap!=ears.tap || gain_sent!=watch_gain) {
        lap_watch_config_t c={.h=ears.h,.gain=watch_gain,.center=center,.tap_hz=tap};
        if(lap_p25(LAP_WATCH_SET,&c,sizeof c)>0) {
            if(center!=ears.center) {
                memset(ears.hits,0,sizeof ears.hits);memset(ears.level_db,0,sizeof ears.level_db);
            }
            if(tap!=ears.tap && tap) ear_reset(&second);
            ears.center=center;ears.tap=tap;gain_sent=watch_gain;
        }
    }
    static int16_t sound[AUDIO];
    for(int k=0;k<24;k++) {
        ears.iq.h=ears.h;
        const int n=lap_p25(LAP_WATCH_READ,&ears.iq,sizeof ears.iq);
        if(n<=0) break;
        if(ears.iq.tap_hz!=ears.tap || !ears.tap) continue;
        /* Our own signal comes back 164 ms later. Hear it only when asked. */
        const bool ours=ptt.mic || (ptt.release && now-ptt.release<LAP_WATCH_DELAY_MS+160u);
        if(main_usb()) {
            if(!ours || (st.hear && st.mode==FM)) feed(ears.iq.iq,n,STAR_CHANNEL_RATE,now);
            continue;
        }
        const int tone=st.second==EAR_DUAL && (st.mode==FM || linked)?E.tone[dual_line()]:0;
        const int got=ear_fm(&second,ears.iq.iq,n,STAR_CHANNEL_RATE,level?level:1,tone,sound);
        if(second.passing && st.second==EAR_CATCH && ears.open>=0) ears.seen_at[ears.open]=now;
        if(ours && !st.hear) continue;
        char name[20];
        const uint32_t hz=ears.tap;
        if(st.second==EAR_DUAL) snprintf(name,sizeof name,"%c %u.%04u",dual_line()+65,(unsigned)(hz/1000000),(unsigned)(hz%1000000/100));
        else snprintf(name,sizeof name,"CH %02d",ears.open+1);
        if(got) speak(FROM_USB,name,sound,got);
    }
}
