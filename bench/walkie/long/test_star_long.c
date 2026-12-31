/* A whole long range call: speech in, slots out, a noisy fading hopping
 * channel, and the receiver that has to find it blind. Also the clock that
 * keeps count across the receiver's moves. */
#include "star_long_link.h"
#include "star_long_clock.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TAU 6.283185307179586
static uint32_t rs=99;
static float uni(void) { rs^=rs<<13;rs^=rs>>17;rs^=rs<<5;return (rs+1.f)/4294967808.f; }
static float gauss(void) { return sqrtf(-2*logf(uni()))*cosf((float)TAU*uni()); }
static slk_t a,b;
static slk_hop_t *sent; static unsigned count,room;
static void collect(void) {
    for(unsigned r=atomic_load(&a.hop_r);r!=atomic_load(&a.hop_w);atomic_store(&a.hop_r,++r)) {
        if(count==room) sent=realloc(sent,(room=room?2*room:256)*sizeof *sent);
        sent[count++]=a.hop[r%SLK_HOPS];
    }
}
static int key_a,key_b;                 /* 0 clear, else which key */
static void setup(slk_t *s,int trim) {
    memset(s,0,sizeof *s);
    s->c=(lap_long_config_t){.base=903000000,.spacing=500000,.id=0x123456,.home=34,.group=7};
    const int k=s==&a?key_a:key_b;
    s->c.sealed=k!=0;if(k) memset(s->c.key,k,sizeof s->c.key);
    for(unsigned i=0;i<sizeof s->draw;i++) s->draw[i]=(uint8_t)(uni()*256);
    s->place=(lap_long_place_t){1,-33912345,151234567};
    s->band=(sl_band_t){s->c.base,s->c.spacing,s->c.home};
    for(int k=0;k<SL_CHANNELS;k++) s->trim[k]=trim?(uni()-.5f)*122:0;
}
/* Eight seconds of something voiced, so the codec has harmonics to carry. */
static int speech(int16_t *x,int n) {
    double p=0;
    for(int i=0;i<n;i++) {
        const double t=i/16000.,f=110+25*sin(TAU*.7*t);p+=f/16000;
        double v=0;for(int h=1;h<20;h++) v+=cos(TAU*h*p)/h*(1+cos(TAU*(h*f-700-400*sin(TAU*1.1*t))/2200));
        x[i]=(int16_t)(2500*v*(.6+.4*sin(TAU*2.3*t)));
    }
    return n;
}
/* What the picture shows must be what was on the air: the channel of every
   hop in its order, the sync slots among them. */
static int clean[4];
static void trail(void) {
    static unsigned seen,run;static int off;
    const unsigned n=atomic_load(&b.hops);
    if(atomic_load(&b.run)!=run) {run=atomic_load(&b.run);seen=0;off=-1;memset(clean,0,sizeof clean);}
    for(assert(n-seen<=32);seen<n;seen++) {
        const int hop=atomic_load(&b.trail[seen%32]);
        clean[hop>>6]++;
        if(!seen) assert((hop&63)==b.band.home);
        if(seen==1) for(unsigned k=SL_OPEN;k<SL_OPEN+SL_SLOTS;k++) if(sent[k].channel==(hop&63)) {off=(int)k-1;break;}
        if(seen) assert(off>=0 && (unsigned)off%SL_SLOTS==SL_OPEN-1);
        if(seen) assert((hop&63)==sent[(off+seen)%SL_SLOTS+SL_SLOTS*((off+seen)%SL_SLOTS<SL_OPEN-1)].channel);
    }
}
static lap_long_status_t call(float cn0,double late,double join,int seconds) {
    static int16_t say[16000*20];const int n=speech(say,16000*seconds);
    count=0;setup(&a,1);assert(slk_worker_open(&a));
    atomic_store(&a.talk,1);
    for(int at=0;at<n;at+=16000) (void)at;
    /* The microphone ring holds a second: fill it as it empties. */
    extern int16_t *feed_from;extern int feed_left;extern void feed(void);
    feed_from=say;feed_left=n;feed();
    slk_send(&a,1,feed);collect();
    assert(atomic_load(&a.hop_end) && count==sent[count-1].slot+1);
    setup(&b,0);assert(slk_worker_open(&b));
    const float A=3000,sigma=A*sqrtf(SL_FS/2.f/powf(10,cn0/10));
    const double lead=.21,total=lead+count*SL_SLOT_US*1e-6+.6,off=1.7e-6;
    int channel=b.band.home,next=channel;double tune=-1,phase=0,start=0;int cur=-1;
    unsigned heard=0;
    for(long i=0;i<(long)(total*SL_FS);i++) {
        const double t=i/(double)SL_FS;
        const int want=slk_channel(&b,(unsigned)i);
        if(want!=next) {next=want;tune=t+late;}
        if(tune>=0 && t>=tune) {channel=next;tune=-1;}
        const double in=(t-lead)/(SL_SLOT_US*1e-6);
        float re=sigma*gauss(),im=sigma*gauss();
        if(in>=0 && in<count && t>=join) {
            const int k=(int)in;
            if(k!=cur) {cur=k;phase=0;start=uni();}
            for(int o=0;o<4;o++) {
                const double bit=(in-k)*SL_HOP*SL_SUB-SL_GUARD*SL_SUB+(o-1.5)*SL_BITRATE/(4.*SL_FS);
                if(bit<0 || bit>=SL_HOP_BYTES*8) continue;
                const int up=sent[k].bits[(int)bit/8]>>(7-(int)bit%8)&1;
                phase+=((up?1:-1)*SL_DEV_HZ-a.trim[sent[k].channel]+off*sl_band_hz(&b.band,sent[k].channel))/(4.*SL_FS);
                if(sent[k].channel==channel) {re+=A/4*cosf((float)(TAU*fmod(phase+start,1)));im+=A/4*sinf((float)(TAU*fmod(phase+start,1)));}
            }
        }
        const unsigned w=atomic_load(&b.iq_w);
        b.iq[2*(w%SLK_IQ)]=(int16_t)fmaxf(-32000,fminf(32000,re));b.iq[2*(w%SLK_IQ)+1]=(int16_t)fmaxf(-32000,fminf(32000,im));
        atomic_store(&b.iq_w,w+1);
        if(w%64==63) {
            while(slk_receive(&b)) {}
            trail();
            heard+=atomic_load(&b.out_w)-atomic_load(&b.out_r);atomic_store(&b.out_r,atomic_load(&b.out_w));
        }
    }
    printf("%.0f dB-Hz, %.0f ms late, from %.1f s: %u blocks, %u lost, %u ms of speech, id %x at %d %d\n",cn0,late*1e3,join,
           (unsigned)b.stat.blocks,(unsigned)b.stat.lost,heard/16,(unsigned)b.stat.id,(int)b.stat.lat_e6,(int)b.stat.lon_e6);
    slk_worker_close();
    return b.stat;
}
int16_t *feed_from;int feed_left;
void feed(void) {
    while(feed_left && atomic_load(&a.mic_w)-atomic_load(&a.mic_r)<SLK_MIC) {
        a.mic[atomic_load(&a.mic_w)%SLK_MIC]=*feed_from++;feed_left--;atomic_fetch_add(&a.mic_w,1);
    }
    if(!feed_left) atomic_store(&a.finish,true);
    collect();
}
/* A receiver that loses 180 to 260 us at every move, read in blocks of 64 by a
   loop that is up to 900 us behind, on a crystal 8 ppm off ours. */
static void clock_test(void) {
    hop_clock_t c;hop_clock_start(&c,125000,1000);
    const double rate=125000*(1+8e-6),lag=140;
    double truth=1000,worst=0;uint64_t made=0;                    /* truth: when sample 0 of this run was taken */
    int64_t now=0;double at0=0;int moves=0;
    for(int k=0;k<60*125000/64;k++) {
        made+=64;
        const double ready=truth+made*1e6/rate+lag;
        if(ready>now) now=(int64_t)(ready+(uni()<.2f?uni()*900:uni()*30));
        else now+=20;
        hop_clock_samples(&c,now,64);
        const bool in_call=k>4000 && k<100000;
        if(in_call && k%115==0) {
            const int64_t moved=now+110;
            const double first=moved+70+130*uni()*.5;             /* the first new sample */
            hop_clock_moved(&c,moved);
            if(!at0) at0=0;
            truth=first;made=0;moves++;
            /* where the count says the first new sample sits, against when it was taken */
            const double said=1000+(double)c.n*1e6/125000,err=said-first;
            static double from;if(moves>10 && moves<=20) from+=err/10;
            if(moves>20 && fabs(err-from)>worst) worst=fabs(err-from);
        }
        if(k==100000) hop_clock_rest(&c,now);
    }
    printf("clock: %d moves over 49 s, the count strayed %.0f us\n",moves,worst);
    assert(moves>800 && worst<94);                                /* half a symbol */
}
/* A reader that interrupts a half-written plan still gets the last whole one
   and does not wait: on the board nobody would finish the writing. */
static void plan_test(void) {
    setup(&b,0);
    b.plan[0].on=true;b.plan[0].at=1000;
    const int at=slk_channel(&b,1000+5*2000);
    b.plan[1].on=true;b.plan[1].at=5e8;                       /* written, not in use yet */
    assert(at!=b.band.home && slk_channel(&b,1000+5*2000)==at);
    atomic_store(&b.plan_seq,1);
    assert(slk_channel(&b,1000+5*2000)==b.band.home);
}
/* A voice in a room: what the coder gets has the voice at an even level and
   little of the room, and a clean voice only changes its level. */
static double power(const int16_t *x,int n) {double e=0;for(int i=0;i<n;i++) e+=(double)x[i]*x[i];return 10*log10(e/n+1);}
static void mic_test(void) {
    enum { REST=16000, N=REST+32000 };
    static int16_t wide[2*(N-REST)],x[N];static slv_mic_t m;
    speech(wide,2*(N-REST));
    assert(slv_mic_open(&m));
    const float loud[]={1,.05f,.2f},room[]={0,0,150};double voice[3];
    for(int c=0;c<3;c++) {
        double hum=0;
        for(int i=0;i<N;i++) {
            hum+=.05*(gauss()*room[c]*3-hum);
            x[i]=(int16_t)((i<REST?0:wide[2*(i-REST)]*loud[c])+hum*3+gauss()*room[c]*.3f+room[c]*2*sin(TAU*50*i/8000));
        }
        const double before=power(x+REST/2,REST/2-400),had=power(x+REST+8000,24000);
        slv_mic_start(&m);
        for(int i=0;i+SLV_PCM<=N;i+=SLV_PCM) slv_mic_run(&m,x+i,SLV_PCM);
        const double after=power(x+REST/2,REST/2-400);voice[c]=power(x+REST+8000,24000);
        printf("mic %d: room %.1f to %.1f dB, voice %.1f to %.1f dB\n",c,before,after,had,voice[c]);
        if(room[c]) assert((voice[c]-after)-(had-before)>10);
    }
    assert(fabs(voice[0]-voice[1])<4 && fabs(voice[0]-voice[2])<4 && voice[1]>65 && voice[0]<82);
    slv_mic_close(&m);
}
int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    mic_test();
    plan_test();
    clock_test();
    lap_long_status_t s=call(60,.001,0,9);
    printf("hops: %d lost, %d weak, %d fair, %d clean\n",clean[0],clean[1],clean[2],clean[3]);
    assert(!clean[0] && clean[3]>150);
    assert(s.blocks>=38 && s.lost==0 && s.id==0x123456 && s.located && abs(s.lat_e6+33912345)<400 && !s.receiving);
    s=call(34,.0025,0,12);
    printf("hops: %d lost, %d weak, %d fair, %d clean\n",clean[0],clean[1],clean[2],clean[3]);
    assert(clean[1]>100 && clean[1]>clean[3]);
    assert(s.lost<=2 && s.id==0x123456);
    s=call(40,.001,1.3,9);                                        /* turned on in the middle of the call */
    assert(s.blocks>=20 && s.lost<=1 && s.id==0x123456 && s.located);
    s=call(20,.001,0,4);
    assert(!s.blocks);
    /* Under a key: the same call, and nothing for anybody without it. */
    key_a=key_b=1;s=call(34,.0025,0,9);
    assert(s.blocks>=36 && s.lost<=2 && s.id==0x123456 && s.located && s.seal==LAP_LONG_SEALED);
    s=call(40,.001,1.3,12);
    assert(s.blocks>=20 && s.id==0x123456);
    key_b=2;s=call(60,.001,0,5);assert(!s.blocks && !s.id && !s.located && s.seal==LAP_LONG_FOREIGN);
    key_b=0;s=call(60,.001,0,5);assert(!s.blocks && !s.id && !s.located && s.seal==LAP_LONG_FOREIGN);
    key_a=0;key_b=1;s=call(60,.001,0,5);assert(!s.blocks && !s.id && s.seal==LAP_LONG_FOREIGN);
    puts("test_star_long: ok");
    return 0;
}
