/* Native-rate decoder, using the board abstraction rather than the
   Waveshare-specific BSP player (which is not the T-Display-P4 codec). */
#include "ls_music_backend.h"
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_trace.h"
#include "esp_timer.h"
#include <string.h>
#include "ls_music_marks.h"
#include "media_playlist.h"
#include "audio_player.h"
#include "audio/audio_out.h"
#include "audio/call_store.h"
#include "ls_audio_hw.h"
#include "ls_mic_level.h"
#include "lakeshark_backend.h"
#include <stdio.h>
#include <stdatomic.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "esp_attr.h"
#include "ls_textpack.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"
#endif

static void music_heap_checkpoint(const char *name, int result)
{
    /* Heap walks and serial output on entry used to run on every switch.
       Opt in when investigating decoder allocation, rather than taxing UI. */
#if defined(ESP_PLATFORM) && defined(LS_MUSIC_HEAP_TRACE)
    if (result >= 0) printf("music heap %s result=%d internal=%u/%u dma=%u/%u\n",
        name, result,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    else printf("music heap %s internal=%u/%u dma=%u/%u\n", name,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
#else
    (void)name; (void)result;
#endif
}

static const char *const roots[] = {"/sdcard/music", "/spiffs/music"};
static file_iterator_instance_t *s_list;
static atomic_bool s_up;
static int s_source;
static _Atomic(const char *) s_error = "";
static atomic_bool s_bad_format;
static atomic_uint s_peak[2];
static bool s_mono_output;
static atomic_bool s_warm;
/* A conservative bass/treble tilt: DC gain 1, treble gain 2/3.
   A convex mix cannot boost peaks beyond full scale. Decoder thread owns
   filter history; UI only changes the atomic target. */
static int32_t s_low[2];
static unsigned s_alpha=160, s_tone_mix;
bool ls_music_warm(void){return atomic_load(&s_warm);}
void ls_music_set_warm(bool enabled){atomic_store(&s_warm,enabled);}

/* Spectrum buffers live in PSRAM for the life of the player. The decoder
   thread only appends the output mix to a ring; the FFT runs on the thread
   that asks for it, so the audio path never waits on the analysis. */
#define FFT_N LS_MUSIC_FFT_SIZE
/* Eight windows of history, so the spectrogram can fall a few frames behind
   the decoder and still read every sample. */
#define RING_N (8*FFT_N)
typedef struct {
    int16_t ring[RING_N];
    float re[FFT_N], im[FFT_N], window[FFT_N], cos_t[FFT_N/2], sin_t[FFT_N/2];
    float window_power;
} spectrum_t;
static spectrum_t *s_spectrum;
static ls_audio_analysis *s_analysis;
static ls_audio_overview *s_overview;
static ls_audio_tools *s_tools;
static ls_audio_generator *s_generator;
static atomic_bool s_generate;
ls_audio_tools *ls_music_tools(void){return s_overview?s_tools:NULL;}
static void tools_service(void *user){(void)user;ls_audio_tools_pull(s_tools,s_analysis,4096);}
ls_audio_analysis *ls_music_analysis(void){return s_analysis;}
ls_audio_overview *ls_music_overview(void){return ls_music_mic_state()==LS_MIC_OFF?s_overview:NULL;}
static atomic_uint s_ring_end, s_ring_fill;
static atomic_uint s_rate, s_bits, s_channels, s_slots, s_epoch;
static bool s_new_source;
static atomic_uint s_source_rate;
EXT_RAM_BSS_ATTR static uint32_t s_expected_source_ms;
EXT_RAM_BSS_ATTR static uint64_t s_expected_source_frames;
static ls_music_marks *s_marks;
static void transport_service(void) {
    if(s_marks && !ls_music_marks_service(s_marks))s_error="Marker save failed";
}
static void analysis_reset(void)
{
    ls_audio_analysis_reset(s_analysis);
    atomic_store(&s_ring_fill,0);atomic_store(&s_ring_end,0);
    atomic_store(&s_peak[0],0);atomic_store(&s_peak[1],0);
    atomic_fetch_add(&s_epoch,1);
}
static bool analysing(void);
static void *spectrum_alloc(void)
{
#ifdef ESP_PLATFORM
    return heap_caps_calloc(1,sizeof(spectrum_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    return calloc(1,sizeof(spectrum_t));
#endif
}
static void spectrum_free(void *p)
{
#ifdef ESP_PLATFORM
    heap_caps_free(p);
#else
    free(p);
#endif
}
static void spectrum_open(void)
{
    atomic_store(&s_ring_end,0);atomic_store(&s_ring_fill,0);atomic_store(&s_rate,0);
    if(s_spectrum)return;
    spectrum_t *sp=spectrum_alloc();
    if(!sp)return;
    const float tau=6.28318530718f;
    sp->window_power=0;
    for(int n=0;n<FFT_N;n++) {
        sp->window[n]=0.5f-0.5f*cosf(tau*n/FFT_N);
        sp->window_power+=sp->window[n]*sp->window[n];
    }
    for(int k=0;k<FFT_N/2;k++){sp->cos_t[k]=cosf(tau*k/FFT_N);sp->sin_t[k]=-sinf(tau*k/FFT_N);}
    s_spectrum=sp;
}
/* Only once the decoder thread is gone. */
static void spectrum_close(void)
{
    spectrum_free(s_spectrum);s_spectrum=NULL;
}
/* An n-point complex FFT in place, n a power of two up to FFT_N, on the
   FFT_N twiddle tables. */
static void fft(spectrum_t *sp,unsigned n)
{
    float *re=sp->re,*im=sp->im;
    for(unsigned i=1,j=0;i<n;i++) {
        unsigned bit=n>>1;
        for(;j&bit;bit>>=1)j^=bit;
        j^=bit;
        if(i<j){float t=re[i];re[i]=re[j];re[j]=t;t=im[i];im[i]=im[j];im[j]=t;}
    }
    for(unsigned len=2;len<=n;len<<=1) {
        unsigned half=len/2,step=FFT_N/len;
        for(unsigned i=0;i<n;i+=len)
            for(unsigned k=0;k<half;k++) {
                float wr=sp->cos_t[k*step],wi=sp->sin_t[k*step];
                unsigned a=i+k,b=a+half;
                float xr=re[b]*wr-im[b]*wi,xi=re[b]*wi+im[b]*wr;
                re[b]=re[a]-xr;im[b]=im[a]-xi;re[a]+=xr;im[a]+=xi;
            }
    }
}
/* Window and transform FFT_N samples starting at ring position `start`,
   leaving bins 0..FFT_N/2 in re/im. The input is real, so it goes in as an
   FFT_N/2-point complex transform (even samples real, odd imaginary) and is
   pulled apart after: half the work of the full transform, the same bins. */
static void analyse(spectrum_t *sp,unsigned start)
{
    const unsigned M=FFT_N/2;
    float *re=sp->re,*im=sp->im;
    for(unsigned n=0;n<M;n++) {
        re[n]=sp->ring[(start+2*n)&(RING_N-1)]*sp->window[2*n];
        im[n]=sp->ring[(start+2*n+1)&(RING_N-1)]*sp->window[2*n+1];
    }
    fft(sp,M);
    /* X[k] = E[k] + W^k O[k], E and O the even and odd halves' spectra,
       found from Z[k] and Z[M-k] together; X[M-k] is conj(E - W^k O). */
    const float z0r=re[0],z0i=im[0];
    re[0]=z0r+z0i;im[0]=0;
    re[M]=z0r-z0i;im[M]=0;
    for(unsigned k=1;k<=M/2;k++) {
        const unsigned m=M-k;
        const float ar=re[k],ai=im[k],br=re[m],bi=-im[m];
        const float er=(ar+br)*0.5f,ei=(ai+bi)*0.5f;
        /* O = -i (A - B) / 2 */
        const float or_=(ai-bi)*0.5f,oi=-(ar-br)*0.5f;
        const float wr=sp->cos_t[k],wi=sp->sin_t[k];
        const float tr=wr*or_-wi*oi,ti=wr*oi+wi*or_;
        re[k]=er+tr;im[k]=ei+ti;
        if(m!=k){re[m]=er-tr;im[m]=-(ei-ti);}
    }
}
static float bin_power(const spectrum_t *sp,int k)
{
    return sp->re[k]*sp->re[k]+sp->im[k]*sp->im[k];
}
/* Parseval over the one-sided spectrum gives each band's mean square;
   a full-scale sine has a mean square of 32768^2/2. */
static float power_scale(const spectrum_t *sp)
{
    return 2.0f/(FFT_N*sp->window_power)/(32768.0f*32768.0f/2.0f);
}
static float to_db(double value)
{
    return value>1e-12?10.0f*log10f((float)value):-120.0f;
}
int ls_music_spectrum(float lo_hz,float hi_hz,int bands,float *db)
{
    for(int b=0;db && b<bands;b++)db[b]=-INFINITY;
    spectrum_t *sp=s_spectrum;
    unsigned rate=atomic_load(&s_rate);
    if(!db || bands<2 || !(lo_hz>0) || !(hi_hz>lo_hz) || !sp || !rate ||
       !analysing() || atomic_load(&s_ring_fill)<FFT_N)return 0;
    analyse(sp,atomic_load(&s_ring_end)-FFT_N);
    const float scale=power_scale(sp);
    const float step=powf(hi_hz/lo_hz,1.0f/(bands-1)),edge=sqrtf(step);
    const float per_bin=(float)FFT_N/rate;
    int measured=0;
    for(int b=0;b<bands;b++) {
        float centre=lo_hz*powf(step,(float)b);
        if(centre*edge*2>=rate)break;
        int first=(int)ceilf(centre/edge*per_bin),last=(int)floorf(centre*edge*per_bin);
        if(first<1)first=1;
        double power=0;
        if(last<first) {
            /* Narrower than a bin: read between the two nearest bins, so
               neighbouring bands differ instead of repeating one bin. */
            float at=centre*per_bin;
            int k=(int)at;
            if(k<1){k=1;at=1;}
            float frac=at-k;
            power=bin_power(sp,k)*(1-frac)+bin_power(sp,k+1)*frac;
        } else
            for(int k=first;k<=last;k++)power+=bin_power(sp,k);
        db[b]=to_db(power*scale);
        measured++;
    }
    return measured;
}
/* Runs on the UI task, below the decoder's priority, and never blocks it:
   the ring is read without a lock, and a reader that falls behind skips
   ahead instead of holding anything up. Half the history is the limit, so
   the decoder's next blocks can never land inside the window being read. */
bool ls_music_spectrogram_line(ls_music_cursor_t *cursor,unsigned hop,float *power)
{
    spectrum_t *sp=s_spectrum;
    unsigned rate=atomic_load(&s_rate);
    if(!cursor || !power || hop<LS_MUSIC_HOP_MIN || hop>FFT_N || !sp || !rate)return false;
    unsigned end=atomic_load(&s_ring_end),fill=atomic_load(&s_ring_fill);
    unsigned lag=end-cursor->next;
    if(!cursor->started || cursor->rate!=rate || cursor->epoch!=atomic_load(&s_epoch) ||
       lag>fill || lag>RING_N/2) {
        cursor->started=true;cursor->rate=rate;cursor->epoch=atomic_load(&s_epoch);
        if(fill<FFT_N){cursor->next=end;return false;}
        cursor->next=end-FFT_N;lag=FFT_N;
    }
    if(lag<FFT_N)return false;
    analyse(sp,cursor->next);
    const float scale=power_scale(sp);
    for(int k=0;k<FFT_N/2;k++)power[k]=bin_power(sp,k)*scale;
    cursor->next+=hop;
    return true;
}
bool ls_music_format(ls_music_format_t *out)
{
    if(!out)return false;
    out->rate_hz=atomic_load(&s_rate);out->bits=atomic_load(&s_bits);
    out->epoch=atomic_load(&s_epoch);out->channels=atomic_load(&s_channels);out->mono_out=s_mono_output;
    return s_up && out->rate_hz;
}
/* The board's codec curve is -50..0 dB in 0.5 dB volume steps. */
float ls_music_volume_db(void){return (audio_volume_get()-100)*0.5f;}

static void ring_push(const int16_t *mono,size_t frames)
{
    spectrum_t *sp=s_spectrum;
    if(!sp || !frames)return;
    unsigned end=atomic_load(&s_ring_end);
    for(size_t i=0;i<frames;i++)sp->ring[(end+i)&(RING_N-1)]=mono[i];
    atomic_store(&s_ring_end,end+(unsigned)frames);
    unsigned fill=atomic_load(&s_ring_fill);
    if(fill<RING_N)atomic_store(&s_ring_fill,fill+frames<RING_N?fill+(unsigned)frames:RING_N);
}
/* EQ and pre-amp: five float biquads per channel (low shelf, three peaks,
   high shelf) and a soft limiter, run by the decoder thread on the PCM it is
   about to queue. The UI only writes the atomic targets and bumps s_dsp_rev;
   the decoder recomputes coefficients when the revision or the rate changes.
   Flat with 0 dB pre-amp bypasses all of it. Never touches the codec volume. */
static const float EQ_HZ[LS_MUSIC_EQ_BANDS]={90.f,300.f,1000.f,3500.f,10000.f};
static const char *const EQ_NAME[LS_MUSIC_EQ_BANDS]={"90 HZ","300 HZ","1 KHZ","3.5 KHZ","10 KHZ"};
static const signed char EQ_PRESET[4][LS_MUSIC_EQ_BANDS]={
    {0,0,0,0,0},{6,4,0,0,0},{-3,-1,3,3,-1},{-1,0,0,4,6}};
static atomic_int s_eq_db[LS_MUSIC_EQ_BANDS];
static atomic_int s_pre_db;
static atomic_uint s_dsp_rev=1;
static bool s_eq_loaded;
static float s_bq[LS_MUSIC_EQ_BANDS][5]; /* b0 b1 b2 a1 a2, a0 divided out */
static float s_bz[2][LS_MUSIC_EQ_BANDS][2];
static float s_pre_gain=1.f;
static unsigned s_dsp_seen,s_dsp_rate;
static bool s_dsp_on;
const char *ls_music_eq_name(int band){return band>=0&&band<LS_MUSIC_EQ_BANDS?EQ_NAME[band]:"";}
static int eq_clamp(int v,int lo,int hi){return v<lo?lo:v>hi?hi:v;}
static void eq_save(void)
{
#ifdef ESP_PLATFORM
    uint64_t v=1ull<<40;
    for(int i=0;i<LS_MUSIC_EQ_BANDS;i++)v|=(uint64_t)(atomic_load(&s_eq_db[i])+12)<<(5*i);
    v|=(uint64_t)(atomic_load(&s_pre_db)+12)<<25;
    (void)settings_set_music_eq(v);
#endif
}
static void eq_load(void)
{
    if(s_eq_loaded)return;
    s_eq_loaded=true;
#ifdef ESP_PLATFORM
    uint64_t v;
    if(!settings_get_music_eq(&v)||!(v>>40&1))return;
    for(int i=0;i<LS_MUSIC_EQ_BANDS;i++)atomic_store(&s_eq_db[i],eq_clamp((int)(v>>(5*i)&31)-12,-12,12));
    atomic_store(&s_pre_db,eq_clamp((int)(v>>25&31)-12,-12,8));
    atomic_fetch_add(&s_dsp_rev,1);
#endif
}
int ls_music_eq_get(int band){eq_load();return band>=0&&band<LS_MUSIC_EQ_BANDS?atomic_load(&s_eq_db[band]):0;}
int ls_music_preamp_get(void){eq_load();return atomic_load(&s_pre_db);}
void ls_music_eq_set(int band,int db)
{
    eq_load();
    if(band<0||band>=LS_MUSIC_EQ_BANDS)return;
    atomic_store(&s_eq_db[band],eq_clamp(db,-12,12));
    atomic_fetch_add(&s_dsp_rev,1);eq_save();
}
void ls_music_preamp_set(int db)
{
    eq_load();
    atomic_store(&s_pre_db,eq_clamp(db,-12,8));
    atomic_fetch_add(&s_dsp_rev,1);eq_save();
}
int ls_music_eq_preset(void)
{
    eq_load();
    for(int p=0;p<4;p++){
        bool same=true;
        for(int i=0;i<LS_MUSIC_EQ_BANDS;i++)if(atomic_load(&s_eq_db[i])!=EQ_PRESET[p][i])same=false;
        if(same)return p;
    }
    return 4;
}
void ls_music_eq_preset_set(int p)
{
    eq_load();
    if(p<0||p>3)return; /* CUSTOM is whatever the bands are now */
    for(int i=0;i<LS_MUSIC_EQ_BANDS;i++)atomic_store(&s_eq_db[i],EQ_PRESET[p][i]);
    atomic_fetch_add(&s_dsp_rev,1);eq_save();
}
static void dsp_prepare(unsigned rate)
{
    if(!rate)rate=44100;
    const unsigned rev=atomic_load(&s_dsp_rev);
    s_dsp_seen=rev;s_dsp_rate=rate;
    const float fs=(float)rate;
    bool any=false;
    for(int b=0;b<LS_MUSIC_EQ_BANDS;b++){
        const float db=(float)atomic_load(&s_eq_db[b]);
        float *c=s_bq[b];
        if(db==0.f||EQ_HZ[b]>=fs*0.45f){c[0]=1.f;c[1]=c[2]=c[3]=c[4]=0.f;continue;}
        any=true;
        const float A=powf(10.f,db/40.f),w=6.2831853f*EQ_HZ[b]/fs,cs=cosf(w),sn=sinf(w);
        float b0,b1,b2,a0,a1,a2;
        if(b==0||b==LS_MUSIC_EQ_BANDS-1){
            const float al2=2.f*sqrtf(A)*(sn*0.70710678f);
            if(b==0){
                b0=A*((A+1)-(A-1)*cs+al2);b1=2*A*((A-1)-(A+1)*cs);b2=A*((A+1)-(A-1)*cs-al2);
                a0=(A+1)+(A-1)*cs+al2;a1=-2*((A-1)+(A+1)*cs);a2=(A+1)+(A-1)*cs-al2;
            }else{
                b0=A*((A+1)+(A-1)*cs+al2);b1=-2*A*((A-1)+(A+1)*cs);b2=A*((A+1)+(A-1)*cs-al2);
                a0=(A+1)-(A-1)*cs+al2;a1=2*((A-1)-(A+1)*cs);a2=(A+1)-(A-1)*cs-al2;
            }
        }else{
            const float al=sn/(2.f*0.9f);
            b0=1+al*A;b1=-2*cs;b2=1-al*A;a0=1+al/A;a1=-2*cs;a2=1-al/A;
        }
        const float r=1.f/a0;
        c[0]=b0*r;c[1]=b1*r;c[2]=b2*r;c[3]=a1*r;c[4]=a2*r;
    }
    const int pre=atomic_load(&s_pre_db);
    s_pre_gain=powf(10.f,pre/20.f);
    const bool on=any||pre!=0;
    if(on&&!s_dsp_on)memset(s_bz,0,sizeof(s_bz));
    s_dsp_on=on;
}
/* Soft knee at 3/4 of full scale: the slope is 1 up to it, then the excess is
   squeezed (t/(1+t)) so the peak approaches but never reaches full scale. */
static inline float dsp_run(int ch,float x)
{
    for(int b=0;b<LS_MUSIC_EQ_BANDS;b++){
        const float *c=s_bq[b];float *z=s_bz[ch][b];
        const float y=c[0]*x+z[0];
        z[0]=c[1]*x-c[3]*y+z[1];
        z[1]=c[2]*x-c[4]*y;
        x=y;
    }
    x*=s_pre_gain*(1.f/32768.f);
    const float a=x<0?-x:x,k=0.75f;
    if(a>k){const float t=(a-k)/(1.f-k),y=k+(1.f-k)*t/(1.f+t);x=x<0?-y:y;}
    return x*32700.f;
}

static void peaks_publish(const unsigned peaks[2])
{
    for(int ch=0;ch<2;ch++) {
        unsigned old=atomic_load(&s_peak[ch]);
        while(old<peaks[ch] && !atomic_compare_exchange_weak(&s_peak[ch],&old,peaks[ch])) {}
    }
}
static int16_t tone(int ch,int32_t x)
{
    s_low[ch]+=(x-s_low[ch])*(int32_t)s_alpha/4096;
    int32_t tilted=(2*x+s_low[ch])/3;
    return (int16_t)(x+(tilted-x)*(int32_t)s_tone_mix/1024);
}

/* Peaks are the decoded source channels, before downmix and tone, so the
   meters stay stereo on a mono board. The spectrum ring takes what the codec
   is sent. Exchange-on-read collects transients between UI frames without a
   lock. A mono file arrives one sample per frame. */

#ifdef ESP_PLATFORM
#include "freertos/stream_buffer.h"
#include "freertos/semphr.h"
/* A cushion between the decoder and the I2S DMA, which holds ~35 ms at
   44.1 kHz. The decoder came back 80-100 ms late every few seconds (the card
   and the PSRAM bus are shared with the desk's screen feed and the track
   overview), and each time the speaker ran dry: the music hitched by itself
   and on clicks. 250 ms in PSRAM, emptied by a writer above the decoder.
   Pause, seek, stop, a new track or format drop what is queued, so they still
   act at once; the shown position is moved back by what is still queued. */
#define PCM_RING_MS 500u
#define PCM_RING_BYTES (48000u * 4u * PCM_RING_MS / 1000u)
#define PCM_CHUNK 2048u
static StreamBufferHandle_t s_pcm_ring;
static SemaphoreHandle_t s_pcm_lock;         /* held while a chunk goes to I2S */
static atomic_size_t s_pcm_drop;             /* queued bytes to throw away */
static atomic_uint s_pcm_bytes_per_ms;       /* of the format being played */

static void pcm_writer(void *arg)
{
    (void)arg;
    uint8_t *chunk = heap_caps_malloc(PCM_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int64_t last_write_us = 0;
    for (;;) {
        const int64_t wait_us = esp_timer_get_time();
        size_t n = xStreamBufferReceive(s_pcm_ring, chunk, PCM_CHUNK, portMAX_DELAY);
        if (!n) continue;
        const int64_t got_us = esp_timer_get_time();
        /* Ran dry while playing: data came after the I2S buffer had emptied. */
        if (last_write_us && got_us - last_write_us < 200000 && got_us - wait_us > 40000)
            LS_TRACE("ring dry", (int32_t)((got_us - wait_us) / 1000), 0);
        /* Lowest queue depth in each second: a decoder that falls behind shows
           here long before the speaker runs dry ('carto trace': ring low). */
        {
            static int64_t win_us;
            static size_t win_min = (size_t)-1;
            const size_t q = xStreamBufferBytesAvailable(s_pcm_ring);
            if (q < win_min) win_min = q;
            if (got_us - win_us >= 1000000) {
                const unsigned per_ms = atomic_load(&s_pcm_bytes_per_ms);
                if (win_us && per_ms && win_min / per_ms < PCM_RING_MS / 3)
                    LS_TRACE("ring low", (int32_t)(win_min / per_ms), (int32_t)PCM_RING_MS);
                win_us = got_us;
                win_min = (size_t)-1;
            }
        }
        size_t drop = atomic_load(&s_pcm_drop);
        if (drop) {
            const size_t d = drop < n ? drop : n;
            atomic_fetch_sub(&s_pcm_drop, d);
            if (d == n) continue;
            memmove(chunk, chunk + d, n - d);
            n -= d;
        }
        xSemaphoreTake(s_pcm_lock, portMAX_DELAY);
        size_t w = 0;
        (void)ls_audio_hw_write(chunk, n, &w, 500);
        xSemaphoreGive(s_pcm_lock);
        last_write_us = esp_timer_get_time();
    }
}

static bool pcm_ring_start(void)
{
    if (s_pcm_ring) return true;
    uint8_t *store = ls_mem_plain(heap_caps_malloc(PCM_RING_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    StaticStreamBuffer_t *ctl = heap_caps_calloc(1, sizeof(*ctl), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_pcm_lock = xSemaphoreCreateMutex();
    if (!store || !ctl || !s_pcm_lock) { heap_caps_free(store); heap_caps_free(ctl); return false; }
    s_pcm_ring = xStreamBufferCreateStatic(PCM_RING_BYTES, 1, store, ctl);
    /* PSRAM stack: it only drives I2S, never flash. */
    if (xTaskCreatePinnedToCoreWithCaps(pcm_writer, "music_out", 4096, NULL, 12, NULL, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_pcm_ring = NULL;
        return false;
    }
    return true;
}

/* Throw away what is queued (whole frames), so the next sound is the new one. */
static void pcm_flush(void)
{
    if (s_pcm_ring) atomic_store(&s_pcm_drop, xStreamBufferBytesAvailable(s_pcm_ring) & ~(size_t)3);
}

static esp_err_t pcm_push(void *data, size_t len, size_t *written, uint32_t timeout)
{
    if (!s_pcm_ring) return ls_audio_hw_write(data, len, written, timeout);
    const size_t sent = xStreamBufferSend(s_pcm_ring, data, len, pdMS_TO_TICKS(timeout));
    if (written) *written = sent;
    return sent == len ? ESP_OK : ESP_ERR_TIMEOUT;
}

/* What is queued and not heard yet, in ms of the playing format. */
static uint32_t pcm_queued_ms(void)
{
    const unsigned per_ms = atomic_load(&s_pcm_bytes_per_ms);
    if (!s_pcm_ring || !per_ms) return 0;
    size_t q = xStreamBufferBytesAvailable(s_pcm_ring), drop = atomic_load(&s_pcm_drop);
    q = q > drop ? q - drop : 0;
    return (uint32_t)(q / per_ms);
}
#else
static void pcm_flush(void) {}
static uint32_t pcm_queued_ms(void) { return 0; }
#endif
static esp_err_t write_pcm(void *data,size_t len,size_t *written,uint32_t timeout)
{
    /* 'carto trace': a decoder that came back late for the I2S buffer (~35 ms at 44.1 kHz). */
    static int64_t last_us;
    const int64_t now_us=esp_timer_get_time();
    if(last_us && now_us-last_us>40000)LS_TRACE("pcm gap",(int32_t)((now_us-last_us)/1000),(int32_t)(len/4));
    last_us=now_us;
    int16_t *pcm=data;
    const bool mono=atomic_load(&s_slots)==1;
    const size_t step=mono?1:2,count=len/sizeof(*pcm);
    unsigned source_rate=atomic_load(&s_source_rate);
    if(!source_rate)source_rate=atomic_load(&s_rate);
    ls_audio_analysis_append(s_analysis,pcm,count/step,(unsigned)step,source_rate);
    if(source_rate){s_expected_source_frames+=count/step;s_expected_source_ms=(uint32_t)(s_expected_source_frames*1000/source_rate);}
    unsigned peaks[2]={0,0};
    bool warm=atomic_load(&s_warm);
    {
        eq_load();
        unsigned dr=atomic_load(&s_rate);
        if(!dr)dr=source_rate;
        if(s_dsp_seen!=atomic_load(&s_dsp_rev)||s_dsp_rate!=dr)dsp_prepare(dr);
    }
    int16_t mix[128];
    size_t mixed=0;
    for(size_t i=0;i+step<=count;i+=step) {
        int32_t l=pcm[i],r=mono?l:pcm[i+1];
        unsigned ml=l<0?-l:l,mr=r<0?-r:r;
        if(ml>peaks[0])peaks[0]=ml;
        if(mr>peaks[1])peaks[1]=mr;
        /* This board has a mono DAC: preserve both source channels rather
           than letting the codec select only the left slot. No gain boost. */
        if(s_mono_output)l=r=(l+r)/2;
        if(s_dsp_on){
            float fl=dsp_run(0,(float)l);
            l=(int32_t)fl;
            if(s_mono_output||mono)r=l;
            else r=(int32_t)dsp_run(1,(float)r);
        }
        if(warm && s_tone_mix<1024)s_tone_mix++;
        if(!warm && s_tone_mix)s_tone_mix--;
        pcm[i]=tone(0,l);
        if(!mono)pcm[i+1]=tone(1,r);
        mix[mixed++]=mono?pcm[i]:(int16_t)((pcm[i]+pcm[i+1])/2);
        if(mixed==sizeof(mix)/sizeof(*mix)){ring_push(mix,mixed);mixed=0;}
    }
    ring_push(mix,mixed);
#ifdef ESP_PLATFORM
    esp_err_t err=pcm_push(data,len,written,timeout);
#else
    esp_err_t err=ls_audio_hw_write(data,len,written,timeout);
#endif
    last_us=esp_timer_get_time();
    if(err==ESP_OK)peaks_publish(peaks);
    return err;
}

/* THE MICROPHONE, as a second source for the same meters and plots.

   A permanent worker reads the codec's input in blocks and feeds the ring,
   and can write what it hears to a mono WAV on the card, where it joins the
   track list to be played back and looked at again. Its stack is in PSRAM:
   it only touches the SD card, never flash, and internal RAM is what the
   rest of the app is short of. */
#define MIC_RATE 44100u
#define MIC_FRAMES 1024
/* The ES8311's analog PGA is already at its 30 dB top (register 0x14); this is
   the ADC gain scale after it (register 0x16, 0..42 dB in 6 dB steps). 36 dB
   is one step more than before and keeps room for a shout before the codec
   itself clips; ls_mic_level.h adds the rest after the read. */
#define MIC_GAIN_DB 36.0f
EXT_RAM_BSS_ATTR static ls_mic_level_t s_mic_level;
static atomic_bool s_mic_run, s_mic_busy;
static _Atomic(FILE *) s_mic_file;
static atomic_bool s_save_failed;
static void mic_close_file(void);

#ifdef ESP_PLATFORM
static void mic_finish(void)
{
    atomic_store(&s_mic_run,false);
    mic_close_file();
    atomic_store(&s_mic_busy,false);
}
#endif
static atomic_uint s_mic_bytes;
EXT_RAM_BSS_ATTR static char s_mic_path[48];
static int16_t *s_mic_buf;
#ifdef ESP_PLATFORM
static TaskHandle_t s_mic_task;
static StackType_t *s_mic_stack;
static StaticTask_t *s_mic_tcb;
static void mic_worker(void *arg)
{
    (void)arg;
    for(;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        while(atomic_load(&s_mic_run))
            if(!ls_music_mic_step()) {
                atomic_store(&s_mic_run,false);
            }
        mic_finish();
    }
}
#endif
static bool analysing(void)
{
    return ls_music_state()==LS_MUSIC_PLAYING || atomic_load(&s_mic_busy);
}
static bool wav_header(FILE *f,uint32_t data_bytes)
{
    uint8_t h[44]={'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
                   0,0,0,0,0,0,0,0,2,0,16,0,'d','a','t','a'};
    uint32_t riff=36+data_bytes,rate=MIC_RATE,byte_rate=MIC_RATE*2;
    for(int i=0;i<4;i++) {
        h[4+i]=(uint8_t)(riff>>(8*i));h[24+i]=(uint8_t)(rate>>(8*i));
        h[28+i]=(uint8_t)(byte_rate>>(8*i));h[40+i]=(uint8_t)(data_bytes>>(8*i));
    }
    return fwrite(h,1,sizeof(h),f)==sizeof(h);
}
static bool mic_open_file(void)
{
    if(s_mic_file || atomic_load(&s_save_failed))return false;
    /* A fresh card has no music folder; REC makes it rather than refusing. */
#ifdef ESP_PLATFORM
    mkdir(roots[0],0777);
#endif
    for(int n=1;n<1000;n++) {
        snprintf(s_mic_path,sizeof(s_mic_path),"%s/REC-%03d.wav",roots[0],n);
        struct stat st;
        if(stat(s_mic_path,&st)==0)continue;
        s_mic_file=fopen(s_mic_path,"wb");
        if(!s_mic_file)break;
        s_mic_bytes=0;
        if(!wav_header(s_mic_file,0)){atomic_store(&s_save_failed,true);mic_close_file();return false;}
        return true;
    }
    s_mic_path[0]=0;
    return false;
}
static void mic_close_file(void)
{
    if(!s_mic_file)return;
    bool ok=fflush(s_mic_file)==0;
    if(fseek(s_mic_file,0,SEEK_SET)!=0 || !wav_header(s_mic_file,s_mic_bytes))ok=false;
    if(fflush(s_mic_file)!=0)ok=false;
    if(fclose(s_mic_file)!=0)ok=false;
    s_mic_file=NULL;
    if(!ok)atomic_store(&s_save_failed,true);
}
bool ls_music_mic_step(void)
{
    int16_t *buf=s_mic_buf;
    if(!buf)return false;
    if(atomic_load(&s_generate)) {
        ls_audio_generator_render(s_generator,buf,MIC_FRAMES,2,MIC_RATE);
        size_t written=0,bytes=MIC_FRAMES*2*sizeof(*buf);
        bool ok=write_pcm(buf,bytes,&written,250)==ESP_OK && written==bytes;
        if(!ok){s_error="Tone output failed";atomic_store(&s_mic_run,false);}
        return ok;
    }
    size_t got=0;
    if(ls_audio_hw_read(buf,MIC_FRAMES*2*sizeof(*buf),&got)!=ESP_OK || !got) {
        s_error="Microphone read failed";atomic_store(&s_mic_run,false);mic_close_file();
#ifndef ESP_PLATFORM
        atomic_store(&s_mic_busy,false);
#endif
        return false;
    }
    size_t frames=got/(2*sizeof(*buf));
    /* Meters, plots and the file all get the levelled signal: what the
       screen shows is what was saved. */
    ls_mic_level_run(&s_mic_level,buf,frames,2);
    ls_audio_analysis_append(s_analysis,buf,frames,2,MIC_RATE);
    unsigned peaks[2]={0,0};
    for(size_t i=0;i<frames;i++) {
        int32_t l=buf[2*i],r=buf[2*i+1];
        unsigned ml=l<0?-l:l,mr=r<0?-r:r;
        if(ml>peaks[0])peaks[0]=ml;
        if(mr>peaks[1])peaks[1]=mr;
        buf[i]=(int16_t)((l+r)/2);
    }
    ring_push(buf,frames);
    peaks_publish(peaks);
    if(s_mic_file) {
        size_t wrote=fwrite(buf,sizeof(*buf),frames,s_mic_file);
        s_mic_bytes+=(uint32_t)(wrote*sizeof(*buf));
        if(wrote!=frames){s_error="Card write failed; recording stopped";atomic_store(&s_save_failed,true);mic_close_file();}
    }
    return true;
}
void ls_music_mic_stop(void)
{
    atomic_store(&s_mic_run,false);
#ifdef ESP_PLATFORM
    for(int i=0;i<100 && atomic_load(&s_mic_busy);i++)vTaskDelay(pdMS_TO_TICKS(5));
#else
    atomic_store(&s_mic_busy,false);
#endif
    if(atomic_load(&s_mic_busy)){s_error="Microphone busy: audio retained";return;}
    mic_close_file();
    atomic_store(&s_generate,false);
}
static bool capture_start(bool record,bool synth)
{
    if(!s_up || !s_spectrum)return false;
    if(atomic_load(&s_mic_busy)) {
        if(!atomic_load(&s_mic_run)){s_error="Microphone busy: audio retained";return false;}
        if(atomic_load(&s_generate)==synth && (!record || s_mic_file))return true;
        ls_music_mic_stop();
        if(atomic_load(&s_mic_busy))return false;
    }
    if(audio_player_stop_wait(500)!=ESP_OK){s_error="Decoder busy: audio retained";return false;}
    if(!s_mic_buf) {
#ifdef ESP_PLATFORM
        s_mic_buf=ls_mem_plain(heap_caps_malloc(MIC_FRAMES*2*sizeof(int16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
#else
        s_mic_buf=malloc(MIC_FRAMES*2*sizeof(int16_t));
#endif
        if(!s_mic_buf){s_error="Microphone memory unavailable";return false;}
    }
    if(!synth && !ls_audio_hw_has_mic()){s_error="No microphone on this board";return false;}
    if(ls_audio_hw_set_fs(MIC_RATE,16,I2S_SLOT_MODE_STEREO)!=ESP_OK){s_error="Microphone clock failed";return false;}
    if(!synth){ls_audio_hw_in_gain(MIC_GAIN_DB);ls_mic_level_reset(&s_mic_level,MIC_RATE);}
    else ls_audio_hw_mute(audio_is_muted());
    analysis_reset();
    atomic_store(&s_source_rate,MIC_RATE);
    atomic_store(&s_rate,MIC_RATE);atomic_store(&s_bits,16);atomic_store(&s_channels,1);atomic_store(&s_slots,2);
    if(record && !mic_open_file()){s_error="Cannot create a file on the card";return false;}
#ifdef ESP_PLATFORM
    if(!s_mic_task) {
        /* Allocated on first use rather than held from boot: the control
           block has to be internal, and boot has none to spare. */
        s_mic_stack=heap_caps_malloc(4096,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        s_mic_tcb=heap_caps_malloc(sizeof(StaticTask_t),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        if(s_mic_stack && s_mic_tcb)
            s_mic_task=xTaskCreateStaticPinnedToCore(mic_worker,"music_mic",4096,NULL,4,
                                                     s_mic_stack,s_mic_tcb,tskNO_AFFINITY);
        if(!s_mic_task) {
            heap_caps_free(s_mic_stack);heap_caps_free(s_mic_tcb);
            s_mic_stack=NULL;s_mic_tcb=NULL;mic_close_file();
            s_error="Microphone task unavailable";return false;
        }
    }
#endif
    s_error="";
    atomic_store(&s_generate,synth);
    atomic_store(&s_mic_busy,true);
    atomic_store(&s_mic_run,true);
#ifdef ESP_PLATFORM
    xTaskNotifyGive(s_mic_task);
#endif
    return true;
}
bool ls_music_mic_start(bool record){return capture_start(record,false);}
bool ls_music_tone_start(ls_gen_kind kind,unsigned start,unsigned end,unsigned duration,int dbfs) {
    if(!s_generator || !ls_audio_generator_set(s_generator,kind,start,end,duration,dbfs))return false;
    return capture_start(false,true);
}
bool ls_music_tone_active(void){return atomic_load(&s_mic_busy) && atomic_load(&s_generate);}
/* With the app closing: stop the worker, and once it is parked waiting for
   the next start, delete it and give its memory back. */
static void mic_release(void)
{
    ls_music_mic_stop();
#ifdef ESP_PLATFORM
    /* Not busy is not enough: the worker clears s_mic_busy and then still runs
       back to its notify wait, maybe on the other core. Only Blocked (parked
       in that wait; eTaskGetState says Running while any core runs it) is safe
       to delete and free; otherwise it stays for the next close. */
    if(s_mic_task && !atomic_load(&s_mic_busy) && eTaskGetState(s_mic_task)==eBlocked) {
        vTaskDelete(s_mic_task);
        s_mic_task=NULL;
        heap_caps_free(s_mic_stack);heap_caps_free(s_mic_tcb);
        s_mic_stack=NULL;s_mic_tcb=NULL;
    }
    if(!s_mic_task){heap_caps_free(s_mic_buf);s_mic_buf=NULL;}
#else
    free(s_mic_buf);s_mic_buf=NULL;
#endif
}
ls_music_mic_t ls_music_mic_state(void)
{
    return !atomic_load(&s_mic_busy)?LS_MIC_OFF:atomic_load(&s_generate)?LS_MIC_TONE:s_mic_file?LS_MIC_RECORDING:LS_MIC_LIVE;
}
const char *ls_music_mic_file(void){return s_mic_path;}
uint32_t ls_music_mic_ms(void){return (uint32_t)((uint64_t)s_mic_bytes*1000/(MIC_RATE*2));}

unsigned ls_music_peak(int channel)
{
    if(channel<0 || channel>1)return 0;
    unsigned peak=atomic_exchange(&s_peak[channel],0);
    return analysing()?peak:0;
}

static esp_err_t mute(AUDIO_PLAYER_MUTE_SETTING setting)
{
    return ls_audio_hw_mute(setting == AUDIO_PLAYER_MUTE || audio_is_muted());
}
static esp_err_t clock_set(uint32_t rate, uint32_t bits, i2s_slot_mode_t channels)
{
    s_alpha=4096u*1885u/(rate+1885u); /* approximately 300 Hz */
    s_low[0]=s_low[1]=0;
    if(rate!=atomic_load(&s_rate)){
        /* Output varispeed changes the legacy audible plots, not source PCM. */
        atomic_store(&s_ring_fill,0);atomic_store(&s_ring_end,0);
        atomic_store(&s_peak[0],0);atomic_store(&s_peak[1],0);atomic_fetch_add(&s_epoch,1);
    }
    atomic_store(&s_rate,rate);atomic_store(&s_bits,bits);
    atomic_store(&s_slots,channels==I2S_SLOT_MODE_MONO?1u:2u);
#ifdef ESP_PLATFORM
    /* The old format's queue is dropped, and I2S changes between two chunks. */
    pcm_flush();
    atomic_store(&s_pcm_bytes_per_ms,rate*(bits/8u)*(channels==I2S_SLOT_MODE_MONO?1u:2u)/1000u);
    if(s_pcm_lock)xSemaphoreTake(s_pcm_lock,portMAX_DELAY);
    esp_err_t err = ls_audio_hw_set_fs(rate, bits, channels);
    if(s_pcm_lock)xSemaphoreGive(s_pcm_lock);
#else
    esp_err_t err = ls_audio_hw_set_fs(rate, bits, channels);
#endif
    if (err == ESP_OK) { int actual; err = ls_audio_hw_volume(audio_volume_get(), &actual); }
    return err;
}
static void source_format(uint32_t rate,uint32_t bits,unsigned channels)
{
    uint32_t now=audio_player_position_ms();
    int64_t gap=(int64_t)now-s_expected_source_ms;
    if(s_new_source || rate!=atomic_load(&s_source_rate) || gap>2 || gap< -2){
        analysis_reset();ls_audio_analysis_reset_at(s_analysis,now);
        s_expected_source_frames=(uint64_t)now*rate/1000;
    }
    s_expected_source_ms=now;
    s_new_source=false;
    atomic_store(&s_source_rate,rate);atomic_store(&s_bits,bits);atomic_store(&s_channels,channels);
}
static void event(audio_player_cb_ctx_t *ctx)
{
    if (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_UNKNOWN_FILE_TYPE)
        atomic_store(&s_bad_format, true);
}
/* A close that could not finish (microphone, analysis or decoder still
   busy) keeps the speaker, because the decoder may still be writing to it.
   Nothing else plays while MUSIC holds it, so the close is retried from the
   receiver task (ls_music_service) until it completes, instead of leaving the board
   silent until a reboot once the screen that asked for it has gone. */
static atomic_bool s_close_pending, s_close_requested;
static atomic_flag s_lifecycle = ATOMIC_FLAG_INIT;
static int64_t s_close_next_us;
static bool music_open(void)
{
    if (s_up) { s_close_pending = false; return true; }   /* taken over: nothing left to close */
    s_low[0]=s_low[1]=0;s_tone_mix=0;s_new_source=true;eq_load();
    s_mono_output=ls_audio_hw_output_is_mono();
    spectrum_open();
    lakeshark_radio_park();
    music_heap_checkpoint("before media acquire", -1);
    esp_err_t err = audio_out_media_acquire();
    music_heap_checkpoint("after media acquire", err);
    if (err != ESP_OK) { spectrum_close(); s_error = "Audio busy / unavailable"; return false; }
#ifdef ESP_PLATFORM
    (void)pcm_ring_start();          /* without it the decoder writes I2S itself, as before */
#endif
    audio_player_config_t config = {.mute_fn=mute, .clk_set_fn=clock_set,
        .write_fn=write_pcm, .source_format_fn=source_format, .priority=10, .coreID=1,
        .file_close_fn=call_store_playback_close, .service_fn=transport_service};
    err = audio_player_new(config);
    music_heap_checkpoint("after player new", err);
    if (err != ESP_OK) {
        audio_out_media_release();
        music_heap_checkpoint("after media release", -1);
        spectrum_close();
        s_error = "Decoder memory unavailable"; return false;
    }
    s_marks=ls_music_marks_new(LS_TEXT(t_ls_music_backend_sdcard_music_analysis, "/sdcard/music/.analysis"));
    s_analysis=ls_audio_analysis_new();
    s_tools=ls_audio_tools_new();
    s_generator=ls_audio_generator_new();
    s_overview=ls_audio_overview_new(LS_TEXT(t_ls_music_backend_sdcard_music_analysis, "/sdcard/music/.analysis"));
    ls_audio_overview_set_service(s_overview,tools_service,NULL);
    s_up = true;
    atomic_store(&s_peak[0],0);atomic_store(&s_peak[1],0);
    audio_player_callback_register(event, NULL);
    s_error = ""; atomic_store(&s_bad_format, false);
    return true;
}
bool ls_music_open(void)
{
    if (atomic_flag_test_and_set(&s_lifecycle)) return false;
    const bool ok = !s_close_requested && music_open();
    atomic_flag_clear(&s_lifecycle);
    return ok;
}
static void music_close(void)
{
    if (!s_close_pending && s_up) s_close_pending = true;
    mic_release();
    if(atomic_load(&s_mic_busy)){s_error="Microphone busy: audio retained";return;}
    if(!ls_audio_overview_free(s_overview)){s_error="Analysis busy: audio retained";return;}
    s_overview=NULL;
    if (s_up) {
        music_heap_checkpoint("before player delete", -1);
        esp_err_t err = audio_player_delete();
        music_heap_checkpoint("after player delete", err);
        if (err != ESP_OK) {
            s_error = "Decoder busy: audio retained"; return;
        }
    }
    if (s_up) {
        pcm_flush(); s_up = false; audio_out_media_release(); spectrum_close();
        music_heap_checkpoint("after media release", -1);
    }
    music_heap_checkpoint("before playlist close", -1);
    ls_media_playlist_close(s_list); s_list = NULL;
    music_heap_checkpoint("after playlist close", -1);
    ls_music_marks_free(s_marks);s_marks=NULL;
    ls_audio_analysis_free(s_analysis);s_analysis=NULL;
    ls_audio_tools_free(s_tools);s_tools=NULL;
    ls_audio_generator_free(s_generator);s_generator=NULL;
    s_close_pending = false;
    s_close_requested = false;
}
void ls_music_close(void)
{
    if (atomic_flag_test_and_set(&s_lifecycle)) return;
    music_close();
    atomic_flag_clear(&s_lifecycle);
}
void ls_music_close_request(void) { s_close_requested = true; s_close_pending = true; }
bool ls_music_close_pending(void) { return s_close_pending; }
void ls_music_service(int64_t now_us)
{
    if (!s_close_pending || now_us < s_close_next_us) return;
    s_close_next_us = now_us + 200000;
    ls_music_close();
    if (!s_close_pending) printf("music: speaker released after a deferred close\n");
}
bool ls_music_scan(int source)
{
    if (source < 0 || source > 1) return false;
#ifdef CONFIG_AUDIO_PLAYER_ENABLE_STREAMING
    /* The streaming player's 32 KB stack is PSRAM, and a SPIFFS read from a
       PSRAM stack asserts (flash with the cache off). Music plays from the card. */
    if (source == 1) { s_error = "Internal flash music is off in this build: use the SD card"; return false; }
#endif
    if (!s_up && !ls_music_open()) return false;
    ls_music_stop();
    if(atomic_load(&s_mic_busy) || (s_up && audio_player_stop_wait(500)!=ESP_OK)) {
        s_error="Audio busy: rescan deferred";return false;
    }
    music_heap_checkpoint("before playlist close", -1);
    ls_media_playlist_close(s_list);
    music_heap_checkpoint("after playlist close", -1);
    music_heap_checkpoint("before playlist open", -1);
    s_source = source; s_list = ls_media_playlist_open(roots[source]);
    music_heap_checkpoint("after playlist open", -1);
    s_error = s_list ? "" : "Music folder missing / unreadable";
    atomic_store(&s_bad_format, false);
    return s_list != NULL;
}
int ls_music_count(void) { return s_list ? file_iterator_get_count(s_list) : 0; }
const char *ls_music_name(int index)
{
    return index >= 0 && index < ls_music_count() ? file_iterator_get_name_from_index(s_list,index) : "";
}
const char *ls_music_error(void) {
    static char save_error[112];
    if(atomic_load(&s_save_failed)){LS_SNPRINTF(t_ls_music_backend_save_failed_s_options, save_error,sizeof(save_error),"Save failed: %s; OPTIONS > REPAIR WAV",s_mic_path);return save_error;}
    return atomic_load(&s_bad_format) ? "Unsupported or damaged audio file" : s_error; }
bool ls_music_play(int index)
{
    if (!s_up || index < 0 || index >= ls_music_count()) return false;
    ls_music_mic_stop();
    char path[512];
    int len = snprintf(path,sizeof(path),"%s/%s",roots[s_source],ls_music_name(index));
    if (len < 0 || (size_t)len >= sizeof(path)) { s_error="Track path too long"; return false; }
    return ls_music_play_path(path);
}
bool ls_music_is_open(void) { return s_up; }
bool ls_music_play_path(const char *path)
{
    if (!s_up || !path) return false;
    ls_music_mic_stop();
    if(atomic_load(&s_mic_busy))return false;
    if(audio_player_stop_wait(500)!=ESP_OK){s_error="Decoder busy: audio retained";return false;}
    s_new_source=true;
    audio_player_loop(0,0,false);
    if(s_marks)ls_music_marks_prepare(s_marks,path);
    FILE *fp = call_store_playback_open(path);
    if (!fp) { s_error="Track unavailable; rescan card"; return false; }
    pcm_flush();
    if (audio_player_play(fp) != ESP_OK) { call_store_playback_close(fp); s_error="Player queue busy"; return false; }
    if(s_overview)ls_audio_overview_request(s_overview,path,false);
    s_error=""; atomic_store(&s_bad_format,false); return true;
}
bool ls_music_seek_ms(uint32_t ms) { if(!s_up || audio_player_seek_ms(ms)!=ESP_OK) return false; pcm_flush(); return true; }
bool ls_music_speed_set(unsigned value){return s_up && audio_player_speed(value)==ESP_OK;}
unsigned ls_music_speed_get(void){return audio_player_speed_get();}
bool ls_music_loop_set(uint32_t a,uint32_t b,bool enabled){return s_up && audio_player_loop(a,b,enabled)==ESP_OK;}
bool ls_music_loop_get(uint32_t *a,uint32_t *b){return s_up && audio_player_loop_get(a,b);}
bool ls_music_marker_add(void){
    if(!s_up || !ls_music_marks_add(s_marks,ls_music_position_ms()))return false;
    return audio_player_service()==ESP_OK;
}
void ls_music_markers_clear(void){if(s_marks){ls_music_marks_clear(s_marks);audio_player_service();}}
unsigned ls_music_marker_count(void){return ls_music_marks_count(s_marks);}
bool ls_music_marker_get(unsigned index,uint32_t *at){return ls_music_marks_get(s_marks,index,at);}
bool ls_music_toggle(void)
{
    if (!s_up) return false;
    if (audio_player_get_state() == AUDIO_PLAYER_STATE_PAUSE) return audio_player_resume() == ESP_OK;
    if (audio_player_pause() != ESP_OK) return false;
    pcm_flush();                     /* stop now, not a quarter second later */
    return true;
}
void ls_music_stop(void) { ls_music_mic_stop(); if (s_up) { audio_player_stop(); pcm_flush(); } }
ls_music_state_t ls_music_state(void)
{
    if (!s_up) return LS_MUSIC_STOPPED;
    audio_player_state_t s = audio_player_get_state();
    return s == AUDIO_PLAYER_STATE_PLAYING ? LS_MUSIC_PLAYING : s == AUDIO_PLAYER_STATE_PAUSE ? LS_MUSIC_PAUSED : LS_MUSIC_STOPPED;
}
int ls_music_volume(void) { return audio_volume_get(); }
uint32_t ls_music_position_ms(void)
{
    if (!s_up) return 0;
    const uint32_t at = audio_player_position_ms(), queued = pcm_queued_ms();   /* what you hear, not what is decoded */
    return at > queued ? at - queued : 0;
}
uint32_t ls_music_duration_ms(void) { return s_up ? audio_player_duration_ms() : 0; }
void ls_music_volume_step(int delta) { audio_volume_delta(delta); }
const char *ls_music_output(void) { return audio_is_muted() ? "MUTED" : "BOARD AUDIO"; }
bool ls_music_live(void) { return analysing(); }

bool ls_music_muted(void){return audio_is_muted();}
void ls_music_mute_toggle(void){audio_toggle_mute();}
bool ls_music_mic_repair(void)
{
    if(atomic_load(&s_mic_busy) || !atomic_load(&s_save_failed) || !*s_mic_path)return false;
    FILE *f=fopen(s_mic_path,"r+b");
    if(!f)return false;
    bool ok=fseek(f,0,SEEK_END)==0;
    long size=ok?ftell(f):-1;
    if(size<44 || (uint64_t)size>UINT32_MAX)ok=false;
    if(ok)ok=fseek(f,0,SEEK_SET)==0 && wav_header(f,((uint32_t)size-44)&~1u);
    if(fflush(f)!=0)ok=false;
    if(fclose(f)!=0)ok=false;
    if(ok){atomic_store(&s_save_failed,false);s_error="WAV repaired";}
    return ok;
}
