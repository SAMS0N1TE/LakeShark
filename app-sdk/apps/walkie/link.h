/* SPDX-License-Identifier: GPL-3.0-only
 * Voice in packets. FLRC and GFSK carry 16 kHz ADPCM, 20 or 30 ms to a frame,
 * and every frame starts from its own predictor so a lost one costs no more.
 * FLRC runs at 260 kbit/s, coded 3/4, the rate an SX1262 can match.
 * LoRa carries clear IMBE at 4400 bit/s, six 20 ms frames to a packet.
 * LS-SL is not packets: the firmware runs a session of its own for it. */
enum { LINK_HEAD=10, LINK_MOST=480, LORA_FRAMES=6,
       LORA_FRAME=LINK_HEAD+LORA_FRAMES*11+2, LINK_MAGIC=0xA7 };
static struct {
    int h;
    bool active,ending,lasting;             /* lasting: h is an LS-SL session */
    uint32_t tried,heard_at,foreign_at,unit;
    uint8_t seq,rx_seq;
    int rssi,snr,error;
    unsigned got,lost,bad;
    int predictor,index;
    int16_t pcm[LINK_MOST];
    int fill,frames;
    uint8_t voice[LORA_FRAMES*11];
    char marks[32];
    lap_link_status_t status;
    lap_long_status_t far;
} wire;
static const int16_t adpcm_step[89]={
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,
    209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,
    2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,
    15289,16818,18500,20350,22385,24623,27086,29794,32767};
static const int8_t adpcm_move[8]={-1,-1,-1,-1,2,4,6,8};
static bool flrc(void) { return st.mode==HD && !st.wave; }
#define LINK_VOICE (flrc()?320:480)
#define LINK_FRAME (LINK_HEAD+LINK_VOICE/2+2)
static int adpcm_decode(int *p,int *index,unsigned code) {
    const int step=adpcm_step[*index];
    int d=step>>3;
    if(code&4) d+=step;
    if(code&2) d+=step>>1;
    if(code&1) d+=step>>2;
    *p+=(code&8)?-d:d;
    *p=*p>32767?32767:*p<-32768?-32768:*p;
    *index+=adpcm_move[code&7];
    *index=*index<0?0:*index>88?88:*index;
    return *p;
}
static unsigned adpcm_encode(int *p,int *index,int x) {
    const int step=adpcm_step[*index];
    int d=x-*p;
    unsigned code=0;
    if(d<0) {code=8;d=-d;}
    if(d>=step) {code|=4;d-=step;}
    if(d>=step>>1) {code|=2;d-=step>>1;}
    if(d>=step>>2) code|=1;
    adpcm_decode(p,index,code);
    return code;
}
static uint16_t frame_crc(const uint8_t *p,int n) {
    uint16_t c=0xffff;
    while(n--) {
        c^=(uint16_t)*p++<<8;
        for(int k=0;k<8;k++) c=(uint16_t)(c&0x8000?(c<<1)^0x1021:c<<1);
    }
    return c;
}
/* The GFSK and FLRC modems send bits as they are. Long runs would upset the
   receiver's clock, so every frame is mixed with the same noise. */
static void whiten(uint8_t *p,int n) {
    uint32_t x=0x6b8f1d35;
    while(n--) {x^=x<<13;x^=x>>17;x^=x<<5;*p++^=(uint8_t)x;}
}
/* Kind and count stay readable and the check covers them. ID, group, predictor
   and voice are hidden. LoRa has no predictor, noise stands there. */
enum { FRAME_CLEAR=3 };
static void frame_tweak(const uint8_t *p,uint8_t t[LAP_SEAL_TWEAK]) { memset(t,0,LAP_SEAL_TWEAK);memcpy(t,p,FRAME_CLEAR); }
static uint16_t frame_check(const uint8_t *p,int n) {
    uint8_t m[16];
    if(!keyed) return frame_crc(p,n);
    lap_seal_mac(&secret.seal,p,n,m);
    return (uint16_t)(m[0]<<8|m[1]);
}
static void frame_seal(uint8_t *p,int n) {
    if(keyed) {
        uint8_t t[LAP_SEAL_TWEAK];
        if(p[1]&1) {const uint32_t r=lap_random();memcpy(p+6,&r,3);}
        frame_tweak(p,t);
        lap_seal_hide(&secret.seal,t,p+FRAME_CLEAR,n-FRAME_CLEAR-2);
    }
    const uint16_t c=frame_check(p,n-2);
    p[n-2]=c>>8;p[n-1]=(uint8_t)c;
    whiten(p,n);
}
static bool frame_open(uint8_t *p,int n) {
    whiten(p,n);
    if(p[0]!=LINK_MAGIC || frame_check(p,n-2)!=(uint16_t)(p[n-2]<<8|p[n-1])) return false;
    if(keyed) {uint8_t t[LAP_SEAL_TWEAK];frame_tweak(p,t);lap_seal_show(&secret.seal,t,p+FRAME_CLEAR,n-FRAME_CLEAR-2);}
    return true;
}
static void frame_head(uint8_t *p,int type,bool last,int predictor,int index) {
    p[0]=LINK_MAGIC;p[1]=(uint8_t)(type|(last?0x80:0));p[2]=wire.seq++;
    p[3]=st.id>>16;p[4]=st.id>>8;p[5]=st.id;
    p[6]=(uint8_t)(predictor>>8);p[7]=(uint8_t)predictor;
    p[8]=(uint8_t)index;p[9]=st.group;
}
static const char *mode_name(int m) {
    static const char *const names[]={"FM","P25","DMR","FLRC","LORA","LS-SL"};
    return m==HD && st.wave?"GFSK":names[m];
}
static void link_close(void) {
    if(wire.h>0 && wire.lasting) lap_p25(LAP_LONG_CLOSE,NULL,0);
    else if(wire.h>0) {lap_link_status_t s={.h=wire.h};lap_p25(LAP_LINK_CLOSE,&s,sizeof s);}
    memset(&wire,0,sizeof wire);
}
/* StarLight, LS-SL for short, hops over 49 channels: 24 MHz of the 915 band, all of the 433 band, or
   1.2 MHz around any other frequency. Calls start on the one nearest the dial. */
static lap_long_config_t long_band(void) {
    const uint32_t hz=rx_hz();
    lap_long_config_t c={.id=st.id,.radio=onboard(),.dbm=st.dbm,.group=st.group,.sealed=keyed};
    if(keyed) memcpy(c.key,secret.s.key,sizeof c.key);
    if(hz>=902000000 && hz<=928000000) {c.base=903500000;c.spacing=500000;}
    else if(hz>=433050000 && hz<=434790000) {c.base=433080000;c.spacing=35000;}
    else {c.base=hz-24*25000;c.spacing=25000;}
    const int at=((int)(hz-c.base)+(int)c.spacing/2)/(int)c.spacing;
    c.home=hz<c.base || at<0?0:at>48?48:at;
    return c;
}
/* LoRa speech goes through the voice module, which is left listening. */
static void link_codec(void) {
    if(st.mode!=LORA) return;
    lap_p25_config_t g={0,0,LAP_CODEC_IMBE};
    if(lap_p25(LAP_P25_RX,&g,sizeof g)>0) return;
    link_close();
    status="Voice module missing";wire.tried=lap_millis()+2000;
}
static void link_open(uint32_t now) {
    if(wire.h>0 || now-wire.tried<150) return;
    wire.tried=now;
    lap_link_config_t c={.hz=rx_hz(),.radio=onboard(),.dbm=st.dbm};
    if(c.radio<0) {status="Needs an SX or LR board";return;}
    lap_long_config_t far=long_band();
    if(st.mode==LONG);
    else if(st.mode==LORA) {c.kind=LAP_LINK_LORA;c.sf=7;c.cr=5;c.bandwidth=250000;}
    else if(flrc()) {c.kind=LAP_LINK_FLRC;c.flrc=8;c.flrc_cr=1;c.bytes=LINK_FRAME;}
    else {c.kind=LAP_LINK_GFSK;c.bitrate=100000;c.deviation=25000;c.bandwidth=156200;c.bytes=LINK_FRAME;}
    const int h=st.mode==LONG?lap_p25(LAP_LONG_OPEN,&far,sizeof far):lap_p25(LAP_LINK_OPEN,&c,sizeof c);
    if(h>0) {
        wire.h=h;wire.lasting=st.mode==LONG;wire.error=0;status="Opening";
        link_codec();
        return;
    }
    wire.error=h;
    status=h==LAP_RX_EBUSY?"Radio busy":h==LAP_RX_ERANGE?"Out of band":h==LAP_IO_EINVAL || h==LAP_RX_EUNSUPPORTED || h==LAP_IO_ENOTSUP?
           "Firmware update needed":h==LAP_RX_EACCES?"Allow radio and mic":"Radio error";
}
static void link_play(uint32_t now) {
    static int16_t part[256];
    char who[20];
    if(st.mode==LONG) strcpy(who,"LS-SL");
    else snprintf(who,sizeof who,"%s ID %u",mode_name(st.mode),(unsigned)wire.unit);
    for(int k=0,n;k<16 && (n=lap_p25(st.mode==LONG?LAP_LONG_PULL:LAP_P25_PULL,part,256))>0;k++) {
        speak(FROM_MAIN,who,part,n);
        if(!wire.ending) wire.heard_at=now;
    }
}
static void link_voice(const uint8_t *p,int missing) {
    if(st.mode==LORA) {
        int16_t code[6];
        for(int k=0;k<missing*LORA_FRAMES;k++) {
            for(int j=0;j<6;j++) code[j]=LAP_CODEC_LOST;
            lap_p25(LAP_P25_PUSH,code,6);
        }
        for(int k=0;k<LORA_FRAMES;k++) {
            memset(code,0,sizeof code);
            memcpy(code,p+LINK_HEAD+11*k,11);
            lap_p25(LAP_P25_PUSH,code,6);
        }
        return;
    }
    static int16_t last[LINK_MOST];
    char who[20];
    snprintf(who,sizeof who,"%s ID %u",mode_name(st.mode),(unsigned)wire.unit);
    for(int k=0;k<missing;k++) {
        for(int i=0;i<LINK_VOICE;i++) last[i]=last[i]*(LINK_VOICE-i)/(2*LINK_VOICE);
        speak(FROM_MAIN,who,last,LINK_VOICE);
    }
    int predictor=(int16_t)(p[6]<<8|p[7]),index=p[8]>88?88:p[8];
    for(int i=0;i<LINK_VOICE;i++) {
        const unsigned b=p[LINK_HEAD+i/2];
        last[i]=(int16_t)adpcm_decode(&predictor,&index,i&1?b>>4:b&15);
    }
    speak(FROM_MAIN,who,last,LINK_VOICE);
}
static int far_status(void) {
    const int rc=lap_p25(LAP_LONG_STATUS,&wire.far,sizeof wire.far);
    if(rc>0) {wire.status.state=wire.far.state;wire.status.sending=wire.far.sending;}
    return rc;
}
static const char *idle_word(void) { return keyed?"Listening, private":"Listening"; }
static const char *call_word(void) { return keyed?"Private call":"Receiving"; }
/* The modem gives signal over noise in 1 Hz. Below 31 dB of that speech breaks
   up, so the rest is margin. A symbol is 5308 to the second, 37 dB. */
enum { FAR_LEAST=31, FAR_SYMBOLS=37 };
static int far_margin(void) { return wire.far.snr>FAR_LEAST?wire.far.snr-FAR_LEAST:0; }
static void far_pump(uint32_t now) {
    const lap_long_status_t *f=&wire.far;
    if(f->receiving && !wire.active) {silence();wire.unit=0;}
    wire.got=f->blocks;wire.lost=f->lost;wire.snr=f->snr-FAR_SYMBOLS;wire.unit=f->id;
    memcpy(wire.marks,f->marks,sizeof wire.marks);
    if(f->receiving) {wire.heard_at=now;if(f->seal==LAP_LONG_FOREIGN) wire.foreign_at=now;}
    wire.active=f->receiving;
    /* Speech comes a quarter of a second at a time. */
    prime=LAP_AUDIO_RATE*3/10;
    if(!ptt.mic) link_play(now);
    passing=wire.active || now-talked_at<200;
    status=passing?call_word():idle_word();
}
static void link_mark(char c) { wire.marks[(wire.got+wire.lost+wire.bad)%32]=c; }
static void link_pump(uint32_t now) {
    if(!radio.on) return;
    link_open(now);
    if(wire.h<=0) return;
    wire.status.h=wire.h;
    const int rc=st.mode==LONG?far_status():lap_p25(LAP_LINK_STATUS,&wire.status,sizeof wire.status);
    if(rc<0 || wire.status.state<0) {
        const int why=rc<0?rc:wire.status.state;
        link_close();wire.tried=now;wire.error=why;
        status=why==LAP_RX_EBUSY?"Radio busy":"Radio stopped";
        return;
    }
    if(wire.status.state!=LAP_IO_RUNNING) {status="Opening";return;}
    seen=true;last_data=now;
    if(st.mode==LONG) {far_pump(now);return;}
    static lap_link_frame_t f;
    const int want=st.mode==LORA?LORA_FRAME:LINK_FRAME;
    for(int k=0;k<8;k++) {
        f.h=wire.h;
        const int n=lap_p25(LAP_LINK_READ,&f,sizeof f);
        if(n<=0) break;
        power=f.rssi;
        if(n!=want) {link_mark('-');wire.bad++;continue;}
        if(!frame_open(f.data,n) || (f.data[1]&15)!=(st.mode==LORA)) {link_mark('-');wire.bad++;continue;}
        if(st.mine && f.data[9]!=st.group) {wire.unit=0;status="Other group";continue;}
        const uint32_t unit=(uint32_t)f.data[3]<<16|f.data[4]<<8|f.data[5];
        int missing=0;
        if(wire.active && unit==wire.unit) {
            missing=(uint8_t)(f.data[2]-wire.rx_seq-1);
            if(missing>200) continue;                 /* an old one again */
            if(missing>4) missing=4;
        } else {silence();wire.got=wire.lost=0;}
        prime=st.mode==LORA?LAP_AUDIO_RATE*18/100:LAP_AUDIO_RATE*9/100;
        for(int j=0;j<missing;j++) {link_mark('.');wire.lost++;}
        link_mark('=');wire.got++;
        wire.rx_seq=f.data[2];wire.unit=unit;wire.rssi=f.rssi;wire.snr=f.snr;
        wire.active=true;wire.heard_at=now;wire.ending=(f.data[1]&0x80)!=0;
        link_voice(f.data,missing);
    }
    if(st.mode==LORA && !ptt.mic) link_play(now);
    if(wire.active && now-wire.heard_at>(wire.ending?60u:500u)) wire.active=false;
    passing=wire.active;
    status=passing?call_word():idle_word();
}
/* One queued frame from what the microphone or the clip has filled. Returns
   1 sent, 0 try again, negative when the session is gone. */
static bool link_waiting;
static int link_send(bool last) {
    static lap_link_frame_t f;
    if(!link_waiting) {
        f=(lap_link_frame_t){.last=last};
        if(st.mode==LORA) {
            frame_head(f.data,1,last,0,0);
            memcpy(f.data+LINK_HEAD,wire.voice,sizeof wire.voice);
            f.bytes=LORA_FRAME;
        } else {
            frame_head(f.data,0,last,wire.predictor,wire.index);
            for(int i=0;i<LINK_VOICE;i++)
                f.data[LINK_HEAD+i/2]|=(uint8_t)(adpcm_encode(&wire.predictor,&wire.index,wire.pcm[i])<<(i&1?4:0));
            f.bytes=LINK_FRAME;
        }
        frame_seal(f.data,f.bytes);
        link_waiting=true;
    }
    f.h=wire.h;
    const int rc=lap_p25(LAP_LINK_SEND,&f,sizeof f);
    if(rc==LAP_RX_EAGAIN) return 0;
    link_waiting=false;
    return rc;
}
