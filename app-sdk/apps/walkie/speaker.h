/* SPDX-License-Identifier: GPL-3.0-only
 * Everything heard goes through here: the onboard radio, the USB receiver,
 * packet voice and the replay of the last call. The onboard radio wins. */
enum { FROM_MAIN, FROM_USB, FROM_TAPE };
enum { TAPE=16*LAP_AUDIO_RATE, SPEAKER=8192 };
static unsigned audio_level=100,mic_level=100;
static bool audible=true;
static int play_local(const int16_t *x,int n) {
    static int16_t scaled[2048];
    if(n>2048) n=2048;
    if(audio_level==100) return lap_voice_play(x,n);
    for(int i=0;i<n;i++) scaled[i]=(int)x[i]*(int)audio_level/100;
    return lap_voice_play(scaled,n);
}
static int16_t speaker[SPEAKER];
static unsigned pending_audio,skipped,prime=LAP_AUDIO_RATE/25;
static bool primed;
static int mix_error,talking=-1;
static uint32_t talked_at;
static int16_t *tape;
static unsigned tape_at,tape_from,replay_at;
static bool replaying;
static uint32_t tape_when;
static char tape_name[20];
static unsigned tape_length(void) {
    const unsigned n=tape_at-tape_from;
    return n>TAPE?TAPE:n;
}
static void speaker_flush(void) {
    if(!pending_audio) return;
    if(!primed && pending_audio<prime && lap_millis()-talked_at<200) return;
    const int n=play_local(speaker,pending_audio);
    if(n<0) {mix_error=n;return;}
    if(!n) return;
    primed=true;mix_error=0;
    pending_audio-=n;
    if(pending_audio) memmove(speaker,speaker+n,pending_audio*sizeof *speaker);
}
static void silence(void) { primed=false;pending_audio=0; }
static void speak(int from,const char *name,const int16_t *x,int n) {
    const uint32_t now=lap_millis();
    if(n<=0) return;
    if(from!=talking && talking>=0 && now-talked_at<400) {
        if(from>talking) return;
        silence();
    }
    if(from!=FROM_TAPE) {
        replaying=false;
        if(!tape) tape=malloc(TAPE*sizeof *tape);
        /* A pause of two seconds starts another call. */
        if(now-tape_when>2000 || strcmp(name,tape_name)) {
            tape_from=tape_at;
            snprintf(tape_name,sizeof tape_name,"%s",name);
        }
        tape_when=now;
        if(tape) for(int i=0;i<n;i++) tape[tape_at++%TAPE]=x[i];
    }
    talking=from;talked_at=now;
    measure_voice(x,n,false);
    lap_wave_put(&voice,x,n);put_pcm(x,n);
    if(!audible && from!=FROM_TAPE) return;
    if(pending_audio+n>SPEAKER) speaker_flush();
    if(pending_audio+n>SPEAKER) {
        const unsigned drop=pending_audio+n-SPEAKER;
        pending_audio-=drop;skipped+=drop;
        memmove(speaker,speaker+drop,pending_audio*sizeof *speaker);
    }
    memcpy(speaker+pending_audio,x,n*sizeof *x);
    pending_audio+=n;
}
static void replay_tick(void) {
    static int16_t part[512];
    while(replaying && pending_audio<1600) {
        unsigned n=tape_at-replay_at;
        if(!n) {replaying=false;break;}
        if(n>512) n=512;
        for(unsigned i=0;i<n;i++) part[i]=tape[(replay_at+i)%TAPE];
        replay_at+=n;
        speak(FROM_TAPE,"",part,n);
    }
}
static bool replay(void) {
    if(replaying) {replaying=false;silence();return true;}
    const unsigned n=tape_length();
    if(!tape || !n) return false;
    replay_at=tape_at-n;replaying=true;
    return true;
}
