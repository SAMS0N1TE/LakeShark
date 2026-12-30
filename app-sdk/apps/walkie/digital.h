/* SPDX-License-Identifier: GPL-3.0-only
 * Clear conventional P25 Phase 1 and DMR. The decoder takes the discriminator
 * with its offset, before any squelch, tone or de-emphasis. */
static void digital_block(const int16_t *iq,int n,unsigned rate) {
    static int16_t hz[256];
    if(p25_fault) return;
    if(!p25_started) {
        /* Receive hears every NAC, colour code, slot and group unless told
           to keep to our own. */
        lap_p25_config_t c={0,0,0};
        if(dmr) {
            c.nac=(st.mine?st.cc:LAP_DMR_ANY_CC)|(st.slot?st.slot==2?LAP_DMR_SLOT_2:0:LAP_DMR_ANY_SLOT);
            c.unit=(st.mine?st.talkgroup:0)|LAP_DMR_RX;
        } else if(st.mine) c.tg=(uint16_t)st.talkgroup;
        if(lap_p25(LAP_P25_RX,&c,sizeof c)<=0) {
            status="Voice module missing";p25_fault=true;return;
        }
        p25_started=true;status="Listening";
    }
    if(dmr && !dmr_ready) {
        lap_p25_stats_t initial;
        const int rc=lap_p25(LAP_P25_STATS,&initial,sizeof initial);
        if(!rc) return;
        if(rc!=(int)sizeof initial || !(initial.alg&LAP_DMR_STATS_MARKER)) {
            status="Update voice module";p25_fault=true;
            lap_p25(LAP_P25_STOP,NULL,0);return;
        }
        dmr_ready=true;
    }
    main_ear.rx.burst=dmr;
    while(n>0) {
        const int part=n>256?256:n;
        const int got=star_rx_disc(&main_ear.rx,iq,part,rate,hz,256);
        const float q=star_rx_quality_db(&main_ear.rx);
        /* A handheld on DMR is off half the time. Hold the top. */
        main_ear.quality=q>main_ear.quality?q:main_ear.quality+.01f*(q-main_ear.quality);
        if(got && lap_p25(LAP_P25_PUSH,hz,got)!=got) skipped+=got;
        iq+=2*part;n-=part;
    }
    power=(int)star_rx_power_db(&main_ear.rx);
}
/* Scanning needs a frame, not only a carrier. A carrier earns time for one. */
static void digital_scan(int n,unsigned rate) {
    static unsigned syncs;
    if(!scanning) return;
    dwell+=n;
    if(digi.sync!=syncs) {syncs=digi.sync;if(syncs) {locked=true;quiet=0;}} else quiet+=n;
    if(!locked && dwell>=(main_ear.quality>16?rate:rate/6)) {}
    else if(!(locked && quiet>=rate*2)) return;
    syncs=0;
    tune(L.ch[bank]%plans[L.plan[bank]].count+1,false);
}
static const lap_p25_stats_t *received(void) {
    if(digi.ldu || digi.nid || digi.unit) return &digi;
    return last_burst.ldu || last_burst.nid || last_burst.unit?&last_burst:NULL;
}
static void digital_audio(uint32_t now) {
    static int16_t part[240];
    if(!p25_started || p25_fault || (dmr && !dmr_ready)) return;
    lap_p25_stats_t s;
    const int rc=lap_p25(LAP_P25_STATS,&s,sizeof s);
    if(rc<0) {status="Voice module error";return;}
    if(rc>0) {
        s.alg&=dmr?(uint8_t)~LAP_DMR_STATS_MARKER:0xff;
        /* One mark per 60 ms DMR burst or 180 ms P25 unit. When polling
           missed several, never guess the order of good and bad ones. */
        if(s.ldu>digi.ldu) {
            const unsigned n=s.ldu-digi.ldu;
            const char mark=s.muted-digi.muted==n?'X':s.frames-digi.frames==(dmr?3u:9u)*n?'=':n==1?'-':'?';
            for(unsigned k=n>32?s.ldu-32:digi.ldu;k<s.ldu;k++) block_log[k%32]=mark;
            call_at=now;
        }
        digi=s;
    }
    prime=dmr?LAP_AUDIO_RATE*12/100:LAP_AUDIO_RATE*20/100;
    char who[20];
    if(digi.unit) snprintf(who,sizeof who,"ID %u",(unsigned)(digi.unit&0xffffff));
    else strcpy(who,mode_name(st.mode));
    for(int k=0;k<10;k++) {
        const int n=lap_p25(LAP_P25_PULL,part,240);
        if(n<=0) break;
        if(!passing) snprintf(call_name,sizeof call_name,"%s",who);
        passing=true;p25_at=now;
        speak(FROM_MAIN,call_name,part,n);
    }
    if(passing && now-p25_at>400) passing=false;
    const bool locked_out=dmr?digi.alg!=0:digi.alg!=0 && digi.alg!=0x80;
    status=passing?"Receiving":now-call_at<800 && locked_out?"Encrypted, silent":"Listening";
}
