#include "../core/ls_mem_plain.h"
/* In-band service information. The low four bits of byte 10 are a
 * component type. The upper four name an entry in the station table. */
/* Cold tables in PSRAM: internal RAM is the DMA pool on the P4. */
EXT_RAM_BSS_ATTR static tv_lab_channel_t services[TV_LAB_MAX_CHANNELS];
static uint8_t svc_slots,selected,want_channel;
EXT_RAM_BSS_ATTR static tv_lab_text_t *txt[100];
EXT_RAM_BSS_ATTR static uint32_t txt_rows[100];
static uint32_t txt_serial;
static uint8_t meter[128];
static unsigned meter_at,meter_count,meter_energy;
static bool mux_gps;
static char mux_date[12];
static int16_t *last_sound;
static unsigned last_sound_size;
static uint32_t audio_due;
static void sound_output(int16_t *p,int count,bool begin)
{
    if(!last_sound)last_sound=ls_mem_plain(heap_caps_malloc(8000,MALLOC_CAP_SPIRAM));
    if(begin)last_sound_size=0;
    if(last_sound&&last_sound_size+count<=4000){
        memcpy(last_sound+last_sound_size,p,count*2);last_sound_size+=count;
    }
    audio_due=tv_audio_ms+last_sound_size/16+45;
    if(tv_silent||audio_is_muted())return;
    for(int i=0;i<count;i++)p[i]=(int32_t)p[i]*tv_knobs.volume/100;
    audio_write_mono(p,count);
}
static void sound_fill(void)
{
    uint32_t now=esp_timer_get_time()/1000;
    if(!last_sound_size||!last_sound||tv_silent||audio_is_muted()||
       !tv_audio_ms||now-tv_audio_ms>tv_knobs.lock_timeout_ms||(int32_t)(now-audio_due)<0)return;
    int16_t p[160];
    for(unsigned j=0;j<last_sound_size;j+=160){
        unsigned n=last_sound_size-j<160?last_sound_size-j:160;
        for(unsigned i=0;i<n;i++)p[i]=tv_knobs.mute_on_loss?0:(int32_t)last_sound[j+i]*tv_knobs.volume/100;
        audio_write_mono(p,n);
    }
    audio_due=now+last_sound_size/16;
}
static void tv_reset_choice(void)
{
    av_reset();pixel_sync=false;sync_clear();last_sound_size=0;
    tv_id=sound_id=-1;tv_mask=tv_n=staging_mask=0;
    tv_has_key=false;tv_audio_ms=tv_first_ms=sound_rms=0;
    tv_full=tv_half=tv_fixed=tv_lost=tv_incomplete=tv_decerr=0;
    meter_clear(esp_timer_get_time()/1000);
    sound_blocks=sound_n=sound_crc=sound_loops=sound_last_crc=sound_last_n=0;
    meter_at=meter_count=meter_energy=0;memset(meter,0,sizeof(meter));
    portENTER_CRITICAL(&frame_lock);frame_ready=false;panel_cursor=panel_valid=0;portEXIT_CRITICAL(&frame_lock);
    pace_clear();tape_reset();panel_reset();
}
static void tv_services_reset(void)
{
    station_logo=false;
    svc_slots=selected=want_channel=0;mux_gps=false;mux_date[0]=0;tv_period=0;
    memset(services,0,sizeof(services));
    for(int i=0;i<100;i++){free(txt[i]);txt[i]=NULL;}
    memset(txt_rows,0,sizeof(txt_rows));
    tv_reset_choice();
}
static void read_table(const uint8_t *d)
{
    if(memcmp(d,"STV1",4)||!d[4]||d[4]>TV_LAB_MAX_CHANNELS||d[5]>=d[4]||!d[6]||d[7]>2)return;
    station_logo=d[166]==1;
    svc_slots=d[4];
    tv_lab_channel_t *s=&services[d[5]];
    s->number=d[6];s->kind=d[7];s->share_pct=d[8];
    if(want_channel&&s->number==want_channel){want_channel=0;if(selected!=d[5]){selected=d[5];tv_reset_choice();}}
    mux_gps=d[9];tv_h=d[10];tv_m=d[11];tv_s=d[12];
    memcpy(s->name,d+29,15);memcpy(s->now,d+45,47);memcpy(s->next,d+93,47);
    uint32_t t[3];memcpy(t,d+141,12);
    s->now_elapsed_s=t[0];s->now_length_s=t[1];s->next_in_s=t[2];
    memcpy(mux_date,d+153,10);mux_date[10]=0;
    /* A station with a GPS clock sets a board that has no time of its own. */
    struct tm tm={0};
    if(mux_gps&&!ls_time_is_synced()&&tv_h<24&&tv_m<60&&tv_s<60&&
       sscanf(mux_date,"%d-%d-%d",&tm.tm_year,&tm.tm_mon,&tm.tm_mday)==3&&
       tm.tm_year>2024&&tm.tm_mon>0&&tm.tm_mon<13&&tm.tm_mday>0&&tm.tm_mday<32){
        static const uint16_t before[12]={0,31,59,90,120,151,181,212,243,273,304,334};
        const int y=tm.tm_year,leaps=(y-1)/4-(y-1)/100+(y-1)/400-477;
        const long days=(y-1970)*365L+leaps+before[tm.tm_mon-1]+tm.tm_mday-1+
                        (tm.tm_mon>2&&(y%4==0&&(y%100||y%400==0)));
        ls_time_offer_gps((time_t)days*86400+tv_h*3600+tv_m*60+tv_s,0);
    }
}
static void read_text(const uint8_t *d)
{
    if(memcmp(d,"TXT1",4)||d[4]<100||d[4]>199||d[5]>20||(d[5]&1))return;
    int i=d[4]-100;
    if(!txt[i]){
        txt[i]=ls_mem_plain(heap_caps_calloc(1,sizeof(tv_lab_text_t),MALLOC_CAP_SPIRAM));
        if(!txt[i])return;
        memset(txt[i]->ch,' ',sizeof(txt[i]->ch));txt[i]->page=d[4];
    }
    for(int j=0;j<2;j++){
        const uint8_t *p=d+6+j*72;
        int row=d[5]+j;
        for(int k=0;k<48;k++){
            txt[i]->ch[row][k]=(p[k]>=32&&p[k]<127)?p[k]:' ';
            txt[i]->hue[row][k]=(p[48+k/2]>>(4*(k&1)))&15;
        }
    }
    txt_rows[i]|=1u<<(d[5]/2);
    txt[i]->serial=++txt_serial;
}
static void level_sample(int16_t v,unsigned rate)
{
    int x=v/128;
    meter_energy+=x*x;
    if(++meter_count>=rate/20){
        unsigned z=sqrtf((float)meter_energy/meter_count)*4;
        meter[meter_at++%128]=z>255?255:z;
        meter_count=meter_energy=0;
    }
}
static void audio_begin(void)
{
    if(tv_id<sound_id){
        sound_last_crc=sound_crc;sound_last_n=sound_n;sound_loops++;
        sound_crc=0;sound_n=0;
    }
    sound_id=tv_id;tv_audio_ms=esp_timer_get_time()/1000;
    sound_blocks++;
}
/* A studio channel's music block reached the scheduler (tv_music.inc). */
static void music_heard(void)
{
    tv_audio_ms=esp_timer_get_time()/1000;
    sound_blocks++;
}
static void tv_ima(void)
{
    static const int16_t step[89]={7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
    static const int8_t move[8]={-1,-1,-1,-1,2,4,6,8};
    if(tv_size<6)return;
    int pred=(int16_t)(tv_bits[0]|tv_bits[1]<<8),idx=tv_bits[2],n=tv_bits[3]+256*tv_bits[4];
    if(n<1||n>3200||idx>88||5+n/2!=tv_size)return;
    audio_begin();
    uint64_t power=0;
    timed_audio *timed=(tv_period==100&&n==1600&&services[selected].kind==TV_KIND_VIDEO)?
        sync_entry(tv_stamp,true):NULL;
    int16_t buf[160];
    for(int i=0;i<n;i++){
        if(i){
            int j=i-1,code=(tv_bits[5+j/2]>>((j&1)*4))&15;
            int s=step[idx],a=(s>>3)+((code&4)?s:0)+((code&2)?s>>1:0)+((code&1)?s>>2:0);
            pred+=code&8?-a:a;
            if(pred>32767)pred=32767;
            if(pred< -32768)pred=-32768;
            idx+=move[code&7];if(idx<0)idx=0;if(idx>88)idx=88;
        }
        buf[i%160]=pred;level_sample(pred,16000);power+=pred*pred;
        if(i%160==159||i==n-1){
            int m=i%160+1;
            sound_crc=esp_rom_crc32_le(sound_crc,(uint8_t *)buf,m*2);
            if(timed)memcpy(timed->pcm+i+1-m,buf,m*2);
            else sound_output(buf,m,i<m);
        }
    }
    sound_rms=sqrtf((float)power/n);sound_n+=n;
    if(timed)timed->n=n;
    else if(!tv_silent&&!audio_is_muted())audio_out_play_now();
}
