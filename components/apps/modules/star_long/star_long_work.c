/* SPDX-License-Identifier: GPL-3.0-only
 * The voice worker of a long range session: samples to speech and back. */
#include "star_long_link.h"
#include <math.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif
enum { HALF=12, LOUD_N=25 };
static EXT_RAM_BSS_ATTR struct {
    sl_rx_t rx; uint32_t base;                           /* pair number of the modem's first sample */
    slv_rx_t in; slv_tx_t send; slv_mic_t mic; bool ready;
    uint8_t tags[SL_BLOCKS]; unsigned have; slv_who_t who; bool named;
    lap_seal_t seal; sl_gate_t gate;
    /* The number of this call, 36 bits, and how far its passes are ahead of ours. */
    uint64_t call; int ahead; bool open; uint32_t seen[SL_BLOCKS];
    int8_t code[2][SL_N];
    int16_t half[HALF],fir[2*HALF],pcm[SLV_PCM]; float loud[LOUD_N],gain; int loud_at;
    int8_t sym[SL_HOPS][SL_HOP];
} w;

int slk_channel(slk_t *s,uint64_t pair) {
    for(;;) {
        const unsigned seq=atomic_load(&s->plan_seq);
        const bool on=s->plan[seq&1].on;const double at=s->plan[seq&1].at;
        if(seq!=atomic_load(&s->plan_seq)) continue;
        if(!on) return s->band.home;
        const double slot=((double)pair-at-8)/SL_SPAN;
        return slot<=0?s->band.home:sl_channel(&s->band,(uint32_t)slot);
    }
}
static void plan(slk_t *s) {
    const unsigned next=atomic_load(&s->plan_seq)+1;
    s->plan[next&1].on=w.rx.locked;s->plan[next&1].at=w.base+w.rx.start;
    atomic_store(&s->plan_seq,next);
}
/* Private calls. The check of every block takes the key, so nobody else's
   passes and nothing here can be altered on the way. What is in a block goes
   through FF1 under the number of the call, the pass and the place in it. The
   call's number is random. It travels in the empty half of the first block,
   itself hidden, and again and again in the tags, for those who come late:
   nine tags of number and three of the pass, instead of name and place. */
enum { CALL_TAGS=9 };
static void tweak(uint8_t t[LAP_SEAL_TWEAK],uint64_t call,unsigned pass,int place,int kind) {
    for(int i=0;i<5;i++) t[i]=(uint8_t)(call>>(32-8*i));
    t[5]=(uint8_t)(pass>>8);t[6]=(uint8_t)pass;t[7]=(uint8_t)(kind<<4|place);
}
static void hide(uint8_t *data,uint64_t call,unsigned pass,int place,int kind) {
    uint8_t t[LAP_SEAL_TWEAK];
    if(kind==SL_FIRST) call=pass=0;
    tweak(t,call,pass,place,kind);lap_seal_hide(&w.seal,t,data,SL_BYTES);
}
static uint8_t call_tag(uint64_t call,unsigned pass,int place) {
    return place<CALL_TAGS?call>>4*(CALL_TAGS-1-place)&15:pass>>4*(SL_BLOCKS-1-place)&15;
}
/* A block that passed its check: what it says, or false while the call's
   number is not known yet. */
static bool show_block(uint8_t *data,slv_who_t *who,bool *named) {
    const int at=w.rx.place,kind=w.rx.info.kind;const uint32_t pass=w.rx.block/SL_SLOTS;
    uint8_t t[LAP_SEAL_TWEAK],note[SLV_NOTE];
    *named=false;
    if(!w.gate.seal) {
        if(kind==SL_FIRST) {slv_note(data,note,false);slv_note_read(note,who);*named=who->id!=0;}
        return true;
    }
    if(kind==SL_FIRST) {
        tweak(t,0,0,at,kind);lap_seal_show(&w.seal,t,data,SL_BYTES);
        slv_note(data,note,false);
        if(note[7]&15 || note[8] || note[9] || note[10]) return false;
        w.call=0;for(int i=0;i<5;i++) w.call=w.call<<8|note[i];
        w.call>>=4;w.ahead=-(int)pass;w.open=true;
        *who=(slv_who_t){.id=(note[4]&15u)<<20|(uint32_t)note[5]<<12|(uint32_t)note[6]<<4|note[7]>>4};
        *named=who->id!=0;
        return true;
    }
    w.tags[at]=w.rx.info.tag;w.seen[at]=pass+1;
    if(!w.open) {
        bool all=true;
        for(int k=0;k<SL_BLOCKS;k++) all=all && w.seen[k] && (k<CALL_TAGS || w.seen[k]==w.seen[SL_BLOCKS-1]);
        if(!all) return false;
        unsigned theirs=0;w.call=0;
        for(int k=0;k<CALL_TAGS;k++) w.call=w.call<<4|w.tags[k];
        for(int k=CALL_TAGS;k<SL_BLOCKS;k++) theirs=theirs<<4|w.tags[k];
        w.ahead=(int)theirs-(int)(w.seen[SL_BLOCKS-1]-1);w.open=true;
    }
    tweak(t,w.call,(unsigned)((int)pass+w.ahead)&4095,at,kind);
    return lap_seal_show(&w.seal,t,data,SL_BYTES);
}
bool slk_worker_open(slk_t *s) {
    sl_init();
    w.gate=(sl_gate_t){s->c.group,NULL};
    if(s->c.sealed) {lap_seal_open(&w.seal,s->c.key);w.gate.seal=&w.seal;}
    if(!w.ready) w.ready=slv_rx_open(&w.in) && slv_tx_open(&w.send) && slv_mic_open(&w.mic);
    slk_receive_reset(s);
    return w.ready;
}
void slk_worker_close(void) { slv_rx_close(&w.in);slv_tx_close(&w.send);slv_mic_close(&w.mic);w.ready=false;memset(&w.seal,0,sizeof w.seal); }
void slk_receive_reset(slk_t *s) {
    const unsigned at=atomic_load(&s->iq_w);
    atomic_store(&s->iq_r,at);
    sl_rx_init(&w.rx,&s->band,&w.gate);w.base=at;
    plan(s);
    slv_rx_start(&w.in);w.gain=8;memset(w.loud,0,sizeof w.loud);
}
/* The loudest peak of the last half second goes to 70% of full scale. */
static void louder(int16_t *x) {
    float peak=0;
    for(int i=0;i<160;i++) {const float a=fabsf((float)x[i]);if(a>peak)peak=a;}
    w.loud[w.loud_at]=peak;w.loud_at=(w.loud_at+1)%LOUD_N;
    for(int i=0;i<LOUD_N;i++) if(w.loud[i]>peak)peak=w.loud[i];
    float want=peak>0?22937.f/peak:20.f;
    want=want>20?20:want<.5f?.5f:want;
    w.gain=want>w.gain?w.gain+(want-w.gain)*.1f:want;
    for(int i=0;i<160;i++) x[i]=(int16_t)(x[i]*w.gain);
}
static const int16_t band[HALF/2]={-172,503,-1249,2784,-6433,20839};
static void say(slk_t *s,int n) {
    for(int at=0;at<n;at+=160) {
        int16_t x[HALF+160];
        louder(w.pcm+at);
        memcpy(x,w.half,sizeof w.half);memcpy(x+HALF,w.pcm+at,320);memcpy(w.half,x+160,sizeof w.half);
        const unsigned o=atomic_load(&s->out_w);
        if(o-atomic_load(&s->out_r)+320>SLK_OUT) return;
        for(int i=0;i<160;i++) {
            int64_t a=0;
            for(int k=0;k<HALF/2;k++) a+=(int64_t)band[k]*(x[i+1+k]+x[i+HALF-k]);
            const int v=(int)((a+16384)>>15);
            s->out[(o+2*i)%SLK_OUT]=x[i+HALF/2];s->out[(o+2*i+1)%SLK_OUT]=v>32767?32767:v<-32768?-32768:v;
        }
        atomic_store(&s->out_w,o+320);
    }
}
static int16_t half_rate(int16_t a,int16_t b) {
    int16_t *x=w.fir;
    memmove(x,x+2,(2*HALF-2)*sizeof *x);x[2*HALF-2]=a;x[2*HALF-1]=b;
    int64_t y=(int64_t)x[HALF-1]*32768;
    for(int k=0;k<HALF/2;k++) y+=(int64_t)band[k]*(x[2*k]+x[2*HALF-2-2*k]);
    const int v=(int)((y+32768)>>16);
    return v>32767?32767:v<-32768?-32768:v;
}
static void show(slk_t *s,const lap_long_status_t *n) {
    atomic_fetch_add(&s->stat_seq,1);s->stat=*n;atomic_fetch_add(&s->stat_seq,1);
}
/* The first hops of the block just decoded, after the sync slot if one came before. */
static int sync_clean(void) { return w.rx.score>150?3:w.rx.score>80?2:w.rx.score>26; }
static void block_trail(slk_t *s,bool heard) {
    const uint32_t first=w.rx.block;
    if(first>1 && first%SL_SLOTS==1) slk_trail(s,s->band.home,sync_clean());
    for(int q=0;q<SL_HOPS;q++) {
        const float share=w.rx.info.share[q];
        slk_trail(s,sl_channel(&s->band,first+q),!heard?0:share>.5f?3:share>.3f?2:1);
    }
}
bool slk_receive(slk_t *s) {
    const unsigned r=atomic_load(&s->iq_r);
    unsigned n=atomic_load(&s->iq_w)-r;
    if(n>SLK_IQ-1024) {slk_receive_reset(s);return true;}     /* fell behind: start afresh */
    if(n<64) return false;
    n=n>256?256:n;
    if(n>SLK_IQ-r%SLK_IQ) n=SLK_IQ-r%SLK_IQ;
    sl_rx_push(&w.rx,s->iq+2*(r%SLK_IQ),(int)n);
    atomic_store(&s->iq_r,r+n);
    int e;
    while((e=sl_rx_step(&w.rx))) {
        lap_long_status_t t=s->stat;
        plan(s);
        if(e==SL_LOCK) {
            slv_rx_start(&w.in);w.have=0;w.named=false;w.who=(slv_who_t){0};
            w.open=false;memset(w.seen,0,sizeof w.seen);
            t=(lap_long_status_t){.receiving=1};
            slk_trail_start(s,false);slk_trail(s,s->band.home,sync_clean());
        } else {
            const int at=w.rx.place;
            slv_who_t who={0};int pcm=0;char mark='=';bool named=false;
            block_trail(s,e==SL_VOICE || e==SL_END);
            if(e==SL_VOICE || e==SL_END) {
                t.blocks++;t.snr=(int16_t)lrintf(w.rx.info.snr_db);t.offset=(int16_t)lrintf(w.rx.info.hz);
                const bool clear=show_block(w.rx.data,&who,&named);
                t.seal=!w.gate.seal?LAP_LONG_CLEAR:clear?LAP_LONG_SEALED:LAP_LONG_JOINING;
                if(named) {w.who=who;w.named=true;}
                if(!clear) mark='-';
                else if(e==SL_END) {
                    pcm=slv_rx_block(&w.in,w.rx.data,true,w.pcm,&who);
                    w.who=who;w.named=true;
                } else pcm=slv_rx_block(&w.in,w.rx.data,false,w.pcm,NULL);
                if(e==SL_VOICE && !w.gate.seal) {
                    if(!at) w.have=0;
                    w.tags[at]=w.rx.info.tag;w.have|=1u<<at;
                    if(at==SL_BLOCKS-1 && w.have==(1u<<SL_BLOCKS)-1 && slv_ping_read(w.tags,&who) && (who.id || who.located)) {
                        if(who.id) w.who.id=who.id;
                        if(who.located) {w.who.located=true;w.who.lat_e6=who.lat_e6;w.who.lon_e6=who.lon_e6;}
                        w.named=w.named || who.id;
                    }
                }
            } else {
                mark='.';t.lost++;
                float clean=0;
                for(int q=0;q<SL_HOPS;q++) clean+=w.rx.info.share[q]/SL_HOPS;
                if(!t.blocks && t.lost>1 && clean>.3f) t.seal=LAP_LONG_FOREIGN;
                pcm=slv_rx_block(&w.in,NULL,false,w.pcm,NULL);
            }
            t.marks[(t.blocks+t.lost-1)%sizeof t.marks]=mark;
            t.filled=w.in.filled;
            if(w.named) t.id=w.who.id;
            if(w.who.located) {t.located=1;t.lat_e6=w.who.lat_e6;t.lon_e6=w.who.lon_e6;}
            if(t.blocks) say(s,pcm);          /* nothing to hear in somebody else's call */
            if(e==SL_END || e==SL_LOST) t.receiving=0;
        }
        show(s,&t);
    }
    return true;
}

/* One slot of this transmission: symbols to bits, moved by what the
   transmitter's synthesizer cannot reach. */
static bool out(slk_t *s,const int8_t *sym,uint32_t slot,int channel,void (*idle)(void)) {
    const unsigned at=atomic_load(&s->hop_w);
    while(at-atomic_load(&s->hop_r)>=SLK_HOPS) {if(!atomic_load(&s->talk) || atomic_load(&s->quit)) return false;idle();}
    slk_hop_t *h=&s->hop[at%SLK_HOPS];
    sl_hop_bits(sym,s->trim[channel],h->bits);h->channel=(uint8_t)channel;h->slot=slot;
    atomic_store(&s->hop_w,at+1);
    return true;
}
void slk_send(slk_t *s,unsigned talk,void (*idle)(void)) {
    const slv_who_t me={s->c.id,s->place.on!=0,s->place.lat_e6,s->place.lon_e6};
    uint8_t ping[SL_BLOCKS],data[SL_BYTES];
    uint32_t slot=0;bool place=false,last=false,done=false;
    const int8_t *before=NULL;int turn=0;uint64_t call=0;
    if(w.gate.seal) {
        uint8_t r[16];
        lap_seal_mac(&w.seal,s->draw,sizeof s->draw,r);
        for(int i=0;i<5;i++) call=call<<8|r[i];
        call>>=4;
    }
    slk_trail_start(s,true);
    memset(w.fir,0,sizeof w.fir);memset(w.send.late,0,sizeof w.send.late);slv_mic_start(&w.mic);
#define GOING (atomic_load(&s->talk)==talk && !atomic_load(&s->quit))
    /* The opening goes out while the first words are being recorded. */
    while(GOING && !atomic_load(&s->finish) && atomic_load(&s->mic_w)-atomic_load(&s->mic_r)<SLK_LEAD) idle();
    for(int k=0;k<SL_OPEN-1;k++) {sl_sync(SL_OPEN-1-k,w.sym[0]);if(!out(s,w.sym[0],k,s->band.home,idle)) return;}
    while(GOING && !done) {
        const uint32_t in=slot%SL_SLOTS;
        if(!in) {
            sl_sync(0,w.sym[0]);
            if(!out(s,w.sym[0],slot+SL_OPEN-1,s->band.home,idle)) return;
            slv_ping(&me,place,ping);place=!place;
            if(w.gate.seal) for(int k=0;k<SL_BLOCKS;k++) ping[k]=call_tag(call,slot/SL_SLOTS,k);
            slot++;
            continue;
        }
        const int at=(int)(in-1)/SL_HOPS;
        const int8_t *now=NULL;
        if(last) done=true;                             /* the last block's other half */
        else {
            int n=0;
            while(n<SLV_PCM && GOING) {
                const unsigned r=atomic_load(&s->mic_r),have=atomic_load(&s->mic_w)-r;
                if(have>=2) {
                    w.pcm[n++]=half_rate(s->mic[r%SLK_MIC],s->mic[(r+1)%SLK_MIC]);atomic_store(&s->mic_r,r+2);
                } else if(atomic_load(&s->finish)) {
                    if(atomic_load(&s->mic_w)-r>=2) continue;
                    break;
                } else idle();
            }
            if(!GOING) return;
            if(!n) {slv_tx_last(&w.send,&me,data);last=true;}
            else {memset(w.pcm+n,0,(SLV_PCM-n)*sizeof *w.pcm);slv_mic_run(&w.mic,w.pcm,SLV_PCM);slv_tx_block(&w.send,w.pcm,data);}
            const int kind=last?SL_LAST:slot==1?SL_FIRST:SL_VOICES;
            if(kind==SL_FIRST) {
                uint8_t note[SLV_NOTE]={0};
                slv_note_who(&me,note);
                if(w.gate.seal) {
                    memset(note,0,sizeof note);
                    for(int i=0;i<5;i++) note[i]=(uint8_t)(call<<4>>(32-8*i));
                    note[4]|=me.id>>20&15;note[5]=(uint8_t)(me.id>>12);note[6]=(uint8_t)(me.id>>4);note[7]=(uint8_t)(me.id<<4);
                }
                slv_note(data,note,true);
            }
            if(w.gate.seal) hide(data,call,slot/SL_SLOTS,at,kind);
            sl_block(data,&w.gate,at,kind,w.code[turn]);
            now=w.code[turn];turn^=1;
        }
        sl_weave(before,now,ping[at],w.sym);
        before=now;
        for(int k=0;k<SL_HOPS;k++,slot++) if(!out(s,w.sym[k],slot+SL_OPEN-1,sl_channel(&s->band,slot),idle)) return;
    }
    if(last) atomic_store(&s->hop_end,true);
#undef GOING
}
