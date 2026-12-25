/* Each sound block has the same station timestamp as a picture or
 * three-picture unit. Either the decoder or the audio can finish first.
 * Both paths run under tv_gate. The muted receiver runs the same timer. */
#include "tv_wave.inc"
#define SND_BLOCKS 14
/* Sound runs back to back in stamp order on its own clock: the first block
 * plays SND_LATENCY_US after it arrived, and every later block follows the
 * one before it without a sample missing or added. Pictures take their
 * time from this clock (sync_heard_at), not the other way round. Each block's last SND_FADE samples wait for the next block, so a
 * block that never comes ends the sound in a 4 ms fade instead of a step.
 * A block lost on the air is filled from the one before it (sync_conceal):
 * a 100 ms hole in music was a blip every ten seconds or so.
 * 3.6.0 timed every block to its picture instead. Picture times move by
 * hundreds of ms whenever a packet is lost (the decoder restarts its pace
 * from the moment it gets going again), so blocks were cut, padded with
 * silence and dropped as late several times a second: at volume 70 that
 * was the crackle (owner 12-20). */
#define SND_FADE        64
#define SND_LATENCY_US  220000
#define SND_LEAD_US     160000
#define SND_LOW_US      90000
#define SND_AHEAD_US    700000
#define SND_GAP_US      400000
#define SND_JUMP_MS     1000
/* A lost block's slot plays the block before it on at its own repeat
 * period (SND_LAG_MIN..MAX samples, 20 to 50 ms), full for SND_HOLD samples,
 * then down to nothing at SND_CONCEAL (200 ms): one lost block comes back at
 * half level, a longer loss fades out. */
#define SND_LAG_MIN     320
#define SND_LAG_MAX     800
#define SND_HOLD        320
#define SND_CONCEAL     3200
/* TV's own make-up, +8 dB, in place of the radio voice equalizer's +10.6 dB
 * into a limiter that clipped on the attack. Each block is known whole
 * before it plays, so its gain is set from its own peak: nothing goes over
 * SND_PEAK, and the gain comes back up slowly (about 0.5 dB a block). */
#ifndef SND_GAIN_Q8
#define SND_GAIN_Q8     640
#endif
#define SND_PEAK        27000
typedef struct {
    uint16_t stamp,n;
    int64_t due,queued,clock,arrive;
    int16_t pcm[2000];
    bool used;
} timed_audio;
typedef struct {int32_t queued,clock;} sync_pair;
static struct tv_sync {
    timed_audio b[SND_BLOCKS];
    sync_pair offset[PANEL_TIMES];
    int64_t next;      /* muted: when the sound written so far would end */
    int64_t ref_due;   /* the newest picture's time, for blocks whose own never came */
    int64_t last_feed;
    uint16_t ref_stamp,want;
    bool run,silent,fade_in;
    bool tail_over;    /* the held tail is fill that overlaps the next block's start */
    int gain;          /* Q8, the last block's */
    int16_t tail[SND_FADE];
    unsigned tail_n;
    int16_t src[2000]; /* the last block as played, for a lost one after it */
    unsigned src_n,lag,cpos;
    unsigned cursor,total,played,stale,missing,trimmed,score_blocks,concealed;
    uint32_t score_crc,score_n,last_crc,last_n;
    uint16_t last_id;
    unsigned prev_part,loop_count;
    uint32_t crc_history[8],length_history[8];
} *sync_state;
static void sync_clear(void)
{
    if(sync_state)memset(sync_state,0,sizeof(*sync_state));
}
static timed_audio *sync_entry(uint16_t stamp,bool create)
{
    if(!sync_state&&create)sync_state=ls_mem_plain(heap_caps_calloc(1,sizeof(*sync_state),MALLOC_CAP_SPIRAM));
    struct tv_sync *s=sync_state;
    if(!s)return NULL;
    for(int i=0;i<SND_BLOCKS;i++)if(s->b[i].used&&s->b[i].stamp==stamp)return s->b+i;
    if(!create)return NULL;
    timed_audio *p=s->b+s->cursor++%SND_BLOCKS;
    if(p->n&&!p->queued)s->stale++;
    p->used=true;p->stamp=stamp;p->n=0;p->queued=p->clock=p->due=0;
    p->arrive=esp_timer_get_time();
    return p;
}
static void sync_target(uint16_t stamp,int64_t due)
{
    timed_audio *p=sync_entry(stamp,true);
    if(p)p->due=due;
    if(sync_state){sync_state->ref_due=due;sync_state->ref_stamp=stamp;}
}
/* Sound queued ahead of the speaker, in us. Muted, the same clock runs on
 * nothing, so unmuting starts afresh with the next block. */
static int64_t sync_left(const struct tv_sync *s,int64_t now)
{
    if(s->silent)return s->next>now?s->next-now:0;
    return (int64_t)audio_out_ring_avail()*1000/32+(int64_t)(s->tail_over?0:s->tail_n)*1000/16;
}
static void sync_out(struct tv_sync *s,const int16_t *pcm,unsigned n,int64_t now)
{
    if(!n)return;
    if(s->silent){if(s->next<now)s->next=now;s->next+=(int64_t)n*1000/16;return;}
    audio_write_mono(pcm,n);
}
static void sync_zeros(struct tv_sync *s,unsigned n,int64_t now)
{
    static const int16_t zero[160];
    while(n){unsigned k=n<160?n:160;sync_out(s,zero,k,now);n-=k;}
}
/* The held end of the last block, faded to nothing. */
static void sync_fade_out(struct tv_sync *s,int64_t now)
{
    const int n=(int)s->tail_n;
    for(int i=0;i<n;i++)s->tail[i]=(int32_t)s->tail[i]*(n-i)/(n+1);
    sync_out(s,s->tail,s->tail_n,now);
    s->tail_n=0;s->fade_in=true;s->tail_over=false;
}
/* The period the last block repeats at: the lag where its last 256 samples
 * best match the 256 one lag earlier. 0 when nothing matches (silence). */
static unsigned sync_lag(const int16_t *x,unsigned m)
{
    if(m<2*SND_LAG_MAX)return 0;
    const int16_t *end=x+m-256;
    float best=0;
    unsigned lag=0;
    for(int pass=0;pass<2;pass++){
        const unsigned centre=lag;
        if(pass&&!centre)break;
        const unsigned lo=pass?centre-1:SND_LAG_MIN,hi=pass?centre+1:SND_LAG_MAX,step=pass?1:2;
        for(unsigned d=lo;d<=hi&&d<=SND_LAG_MAX;d+=step){
            const int16_t *y=end-d;
            int64_t c=0,e=0;
            for(int i=0;i<256;i++){c+=(int32_t)end[i]*y[i];e+=(int32_t)y[i]*y[i];}
            if(c<=0||!e)continue;
            const float score=(float)c*(float)c/(float)e;
            if(score>best){best=score;lag=d;}
        }
    }
    return lag;
}
/* Fill sample `pos` of a lost stretch (0 = where the lost block began; -64
 * to -1 are the held end of the block before, crossfaded into the fill).
 * Each wrap of the period crossfades over SND_FADE into the same point one
 * period earlier, so the repeat never steps. */
static int16_t sync_fill_at(const struct tv_sync *s,int pos)
{
    const int m=(int)s->src_n,d=(int)s->lag;
    int32_t v;
    if(pos<0)v=s->src[m-d+pos];
    else{
        const int r=pos%d;
        v=s->src[m-d+r];
        if(r>=d-SND_FADE){const int k=r-(d-SND_FADE);v=(v*(SND_FADE-k)+(int32_t)s->src[m-2*d+r]*k)/SND_FADE;}
    }
    if(pos>=SND_CONCEAL)return 0;
    if(pos>SND_HOLD)v=v*(SND_CONCEAL-pos)/(SND_CONCEAL-SND_HOLD);
    return (int16_t)v;
}
static bool sync_can_conceal(struct tv_sync *s)
{
    if(s->tail_n!=SND_FADE||s->src_n<2*SND_LAG_MAX)return false;
    if(s->tail_over)return s->cpos<SND_CONCEAL;
    if(!s->lag)s->lag=sync_lag(s->src,s->src_n);
    return s->lag!=0;
}
/* One lost block's slot, filled. The sound stays on its clock: `want` moves
 * on by the block, and the fill's last SND_FADE samples are held to
 * crossfade into whichever block plays next (sync_feed). */
static void sync_conceal(struct tv_sync *s,int64_t now)
{
    const int n=(int)s->src_n;
    int from,to;
    if(!s->tail_over){
        for(int i=0;i<SND_FADE;i++)
            s->tail[i]=(int16_t)(((int32_t)s->tail[i]*(SND_FADE-i)+(int32_t)sync_fill_at(s,i-SND_FADE)*i)/SND_FADE);
        from=0;to=n;
    }else{
        from=(int)s->cpos+SND_FADE;to=(int)s->cpos+n;
    }
    sync_out(s,s->tail,SND_FADE,now);
    int16_t buf[160];
    for(int at=from;at<to;){
        int k=0;
        while(k<160&&at<to)buf[k++]=sync_fill_at(s,at++);
        sync_out(s,buf,(unsigned)k,now);
    }
    for(int i=0;i<SND_FADE;i++)s->tail[i]=sync_fill_at(s,to+i);
    s->tail_n=SND_FADE;s->tail_over=true;s->cpos=(unsigned)to;
    s->want+=(uint16_t)(n/16);
}
static void sync_feed(struct tv_sync *s,timed_audio *p,int64_t now)
{
    const unsigned n=p->n,keep=n>=SND_FADE?SND_FADE:0;
    p->queued=now;
    p->clock=now+sync_left(s,now);
    int peak=1;
    for(unsigned i=0;i<n;i++){
        const int v=(int32_t)p->pcm[i]*tv_knobs.volume/100;
        p->pcm[i]=v;
        if(abs(v)>peak)peak=abs(v);
    }
    int to=SND_GAIN_Q8;
    if(peak*to>SND_PEAK*256)to=SND_PEAK*256/peak;
    const int from=s->gain?s->gain:to;
    if(to>from+from/16)to=from+from/16;
    for(unsigned i=0;i<n;i++){
        /* Down within 2 ms, up across the block; never past SND_PEAK. */
        int g=to<from?(i<32?from+(to-from)*(int)i/32:to):from+(to-from)*(int)i/(int)n;
        const int a=abs(p->pcm[i]);
        if(a&&a*g>SND_PEAK*256)g=SND_PEAK*256/a;
        p->pcm[i]=(int32_t)p->pcm[i]*g/256;
    }
    s->gain=to;
    if(s->fade_in){
        for(unsigned i=0;i<SND_FADE&&i<n;i++)p->pcm[i]=(int32_t)p->pcm[i]*(int)i/SND_FADE;
        s->fade_in=false;
    }
    if(s->tail_over){
        /* After a filled gap the fill's continuation fades out under the
           block's start. */
        for(unsigned i=0;i<SND_FADE&&i<n;i++)
            p->pcm[i]=(int16_t)(((int32_t)s->tail[i]*(SND_FADE-(int)i)+(int32_t)p->pcm[i]*(int)i)/SND_FADE);
        s->tail_n=0;s->tail_over=false;
        /* Each filled slot a block followed was a lost one; the fill after
           the station's last block is just its end. */
        if(s->src_n)s->concealed+=s->cpos/s->src_n;
    }
    sync_out(s,s->tail,s->tail_n,now);
    sync_out(s,p->pcm,n-keep,now);
    memcpy(s->tail,p->pcm+n-keep,keep*sizeof(int16_t));
    s->tail_n=keep;
    if(n<=sizeof(s->src)/sizeof(s->src[0])){memcpy(s->src,p->pcm,n*sizeof(int16_t));s->src_n=n;}
    s->lag=0;s->cpos=0;
    s->want=p->stamp+(uint16_t)(n/16);
    s->played++;
    s->last_feed=now;
    if(!s->silent)audio_out_play_now();
}
static void sync_service(void)
{
    struct tv_sync *s=sync_state;
    if(!s)return;
    const int64_t now=esp_timer_get_time();
    const bool silent=tv_silent||audio_is_muted();
    if(s->run&&silent!=s->silent){s->tail_n=0;s->tail_over=false;s->run=false;}
    s->silent=silent;
    for(int guard=0;guard<SND_BLOCKS+2;guard++){
        timed_audio *first=NULL,*want=NULL,*next=NULL;
        int ahead=0;
        for(int i=0;i<SND_BLOCKS;i++){
            timed_audio *item=s->b+i;
            if(!item->used||!item->n||item->queued)continue;
            if(s->run){
                const int d=(int16_t)(item->stamp-s->want);
                /* Behind the sound already played: it came too late. */
                if(d<0&&d>-SND_JUMP_MS){s->stale++;item->used=false;item->n=0;continue;}
                if(!d)want=item;
                else if(d>0&&d<=SND_JUMP_MS&&(!next||d<ahead)){next=item;ahead=d;}
            }
            if(!first||item->arrive<first->arrive)first=item;
        }
        if(!s->run){
            if(!first)return;
            const int64_t dur=(int64_t)first->n*1000/16;
            const int64_t at=first->arrive+SND_LATENCY_US;
            if(now<at-SND_LEAD_US)return;
            if(now>=at+dur){s->stale++;first->used=false;first->n=0;continue;}
            s->tail_n=0;s->fade_in=true;s->tail_over=false;s->src_n=0;s->next=now;s->gain=0;
            const int64_t left=sync_left(s,now);
            if(at>now+left)sync_zeros(s,(unsigned)((at-now-left)*16/1000),now);
            s->run=true;
            sync_feed(s,first,now);
            continue;
        }
        const int64_t left=sync_left(s,now);
        if(want){
            if(left>SND_AHEAD_US)return;
            sync_feed(s,want,now);
            continue;
        }
        if(left>SND_LOW_US)return;           /* still time for it to come */
        if(sync_can_conceal(s)){
            /* Lost (or later than its turn): its slot plays the fill. */
            sync_conceal(s,now);
            continue;
        }
        if(next){
            /* The wanted block never came: a faded gap as long as what is
               missing, so the next block keeps its time. */
            sync_fade_out(s,now);
            if(left>0)sync_zeros(s,(unsigned)ahead*16,now);
            s->concealed++;
            s->want=next->stamp;
            continue;
        }
        /* Nothing newer either: the sound ends softly, and after a pause
           the next block starts afresh. */
        if(s->tail_n)sync_fade_out(s,now);
        if(left<=0&&now-s->last_feed>SND_GAP_US)s->run=false;
        return;
    }
}
/* When the sound for `stamp` comes out, for its pictures; 0 while no sound
 * runs. Stamps count milliseconds. With the sound following the pictures
 * instead (3.6.0), a picture shown 190 ms before its sound was the median on
 * the air once the sound stopped chasing them. */
static int64_t sync_heard_at(uint16_t stamp)
{
    tv_gate();
    struct tv_sync *s=sync_state;
    int64_t at=0;
    if(s&&s->run){
        const int64_t now=esp_timer_get_time();
        const int d=(int16_t)(stamp-s->want);
        if(d>-SND_JUMP_MS&&d<SND_JUMP_MS)at=now+sync_left(s,now)+(int64_t)d*1000;
    }
    tv_ungate();
    return at;
}
/* Time of actual panel submission minus timestamp of sound submission,
 * and minus position on the nominal 16 kHz sample clock. The latter is
 * a queue estimate, not microphone or analogue output feedback. */
static void sync_present(uint16_t stamp,unsigned phase,int64_t now)
{
    tv_gate();
    struct tv_sync *s=sync_state;
    timed_audio *p=sync_entry(stamp,false);
    if(p&&p->queued){
        sync_pair *row=s->offset+(s->total++)%PANEL_TIMES;
        row->queued=now-p->queued-phase;
        row->clock=now-p->clock-phase;
    }else if(s)s->missing++;
    tv_ungate();
}
static void sync_report(void)
{
    struct tv_sync *s=sync_state;
    if(!s){printf("TVLAB sync 0\n");return;}
    unsigned n=s->total>PANEL_TIMES?PANEL_TIMES:s->total,start=s->total-n;
    printf("TVLAB sync %u %u %u %u %u %u %u %u %08x %u\n",s->total,n,s->played,s->missing,s->stale,
        s->trimmed,s->score_blocks,(unsigned)s->last_n,(unsigned)s->last_crc,s->concealed);
    unsigned loops=s->loop_count;
    for(unsigned k=loops>8?loops-8:0;k<loops;k++)
        printf("TVLAB track %u %u %08x\n",k,(unsigned)s->length_history[k%8],(unsigned)s->crc_history[k%8]);
    for(unsigned k=0;k<n;k+=10){
        printf("TVLAB skew");
        for(int j=0;j<10&&k+j<n;j++){
            sync_pair r=s->offset[(start+k+j)%PANEL_TIMES];
            printf(" %d %d",(int)r.queued,(int)r.clock);
        }
        printf("\n");
    }
}
static void level_sample(int16_t v,unsigned rate);
static void audio_begin(void);
static int score_s16(const uint8_t *p){return (int16_t)(p[0]+256*p[1]);}
static bool score_render(const uint8_t *src,unsigned bytes)
{
    if(bytes<2||src[0]!=0x53||src[1]>10||bytes!=2+8*src[1]||tv_period>125||!tv_period)return false;
    timed_audio *b=sync_entry(tv_stamp,true);
    if(!b)return false;
    struct tv_sync *s=sync_state;
    int n=tv_period*16;
    memset(b->pcm,0,n*2);
    for(int k=0;k<src[1];k++){
        const uint8_t *p=src+2+k*8;
        uint16_t step=score_s16(p),phase=score_s16(p+2);
        int a=score_s16(p+4),z=score_s16(p+6),env=a*n;
        if(a<0||z<0||a>12000||z>12000)return false;
        for(int i=0;i<n;i++){
            int x=b->pcm[i]+((score_lut[phase>>6]*(env/n))>>15);
            b->pcm[i]=x>32767?32767:x<-32768?-32768:x;
            phase+=step;env+=z-a;
        }
    }
    b->n=n;
    if(s->prev_part!=tv_part||s->last_id>=tv_id){
        if(s->score_n){
            s->last_crc=s->score_crc;s->last_n=s->score_n;
            unsigned k=s->loop_count++%8;
            s->crc_history[k]=s->last_crc;s->length_history[k]=s->last_n;
        }
        s->score_n=s->score_crc=0;
    }
    s->last_id=tv_id;s->prev_part=tv_part;
    s->score_blocks++;s->score_n+=n;
    s->score_crc=esp_rom_crc32_le(s->score_crc,(uint8_t*)b->pcm,n*2);
    audio_begin();
    sound_crc=esp_rom_crc32_le(sound_crc,(uint8_t*)b->pcm,n*2);
    sound_n+=n;
    uint64_t power=0;
    for(int i=0;i<n;i++){
        int v=b->pcm[i];power+=v*v;level_sample(v,16000);
    }
    sound_rms=sqrtf((float)power/n);
    return true;
}
static bool score_av(void)
{
    if(tv_size<8)return false;
    if(!(tv_bits[1]&128))return true;
    unsigned pos=8;
    for(int i=0;i<3;i++)pos+=tv_bits[2+i*2]+256*tv_bits[3+i*2];
    return pos<tv_size&&score_render(tv_bits+pos,tv_size-pos);
}
