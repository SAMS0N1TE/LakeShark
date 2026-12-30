/* SPDX-License-Identifier: GPL-3.0-only
 * Use the firmware waterfall for spectra, the SDK image plane for the
 * oscilloscope. Only one owns the plane in a given frame. */
#include "lap_fft.h"

enum { BARS=128, LEVEL_GAP=INT16_MIN };
static int16_t level_hist[BARS];
static unsigned levels, bucket_samples;
static int bucket_peak;
static void sample_level(int db,int samples,unsigned rate) {
    if(!bucket_samples || db>bucket_peak) bucket_peak=db;
    bucket_samples+=samples;
    if(bucket_samples>=rate/25) {
        level_hist[levels++%BARS]=bucket_peak;
        bucket_samples-=rate/25;
        bucket_peak=db;
    }
}
enum { FALL, SCOPE, CALL, BAND, VIEW_COUNT };
enum { KEYS, MIX, MESSAGES, ROUTINE, LOOK, PAGE_COUNT };
enum { FFT_N=512, PCM_N=1024, PIX_W=480, PIX_H=128 };
static const char *const shades[]={"OFF","AMBER","CYAN","GREEN","WHITE","VIOLET","RED"};
static const uint8_t inks[]={0,LAP_YELLOW,LAP_CYAN,LAP_GREEN,LAP_WHITE,LAP_MAGENTA,LAP_RED};
enum { SHADES=sizeof inks/sizeof inks[0] };
typedef struct { uint8_t schema,light,view,zoom,audio,span,tint,compact; } display_settings_t;
static display_settings_t prefs;
static int page,save_job;
static bool dirty;
static int16_t pcm[PCM_N];
/* Keep brief transients visible even between UI frames. These are peaks
   in signed 16-bit PCM after demodulation and the tone gate. */
static unsigned af_max,af_now,af_count,af_bucket;
static void measure_voice(const int16_t *p,int n,bool opening) {
    if(opening) af_max=af_now=af_count=af_bucket=0;
    for(int i=0;i<n;i++) {
        unsigned a=p[i]<0?-(int)p[i]:p[i];
        if(a>af_max) af_max=a;
        if(a>af_bucket) af_bucket=a;
        if(++af_count==800) {
            af_now=af_bucket;
            af_count=af_bucket=0;
        }
    }
}
static uint32_t written, revision, plotted, waterfall_at;
static bool new_band,have_plot;
/* The newest channel I/Q, for the spectrum. */
static int16_t iq_ring[2*FFT_N];
static unsigned iq_at,iq_rate,iq_shown;
static void put_iq(const int16_t *x,int n,unsigned rate) {
    if(rate!=iq_rate) {iq_rate=rate;iq_at=iq_shown=0;}
    for(int i=0;i<n;i++) {
        const unsigned k=iq_at++%FFT_N;
        iq_ring[2*k]=x[2*i];iq_ring[2*k+1]=x[2*i+1];
    }
}
static bool ears_line(const int8_t **db,uint32_t *center,unsigned *seq);
static lap_fft_t transform;
static float bins[256],rf_floor;
static uint16_t pixels[PIX_H][PIX_W];
static unsigned scope_samples(void) { return 128u<<prefs.span; }
enum { SHOW_RF, SHOW_AUDIO, SHOW_RTL };
static int shown_band(void) {
    const int8_t *db;uint32_t hz;unsigned seq;
    const bool usb=ears_line(&db,&hz,&seq);
    if(usb && (prefs.audio==SHOW_RTL || linked)) return SHOW_RTL;
    return prefs.audio==SHOW_AUDIO || linked?SHOW_AUDIO:SHOW_RF;
}
static void invalidate_plot(void) {
    new_band=true;
    have_plot=false;
    waterfall_at=written;
}
static void reset_plot(void) {
    levels=bucket_samples=written=0;
    af_max=af_now=af_count=af_bucket=0;
    memset(pcm,0,sizeof pcm);
    revision++;
    invalidate_plot();
}
static void init_display(void) {
    if(lap_settings_get("display",&prefs,sizeof prefs)!=(int)sizeof prefs ||
       prefs.schema!=3 || !prefs.tint || prefs.tint>=SHADES || prefs.compact>1 || prefs.light>=SHADES || prefs.view>=VIEW_COUNT ||
       prefs.zoom>2 || prefs.audio>2 || prefs.span>3)
        prefs=(display_settings_t){.schema=3,.span=1,.tint=1,.light=3,.zoom=1};
    lap_fft_init(&transform,FFT_N);
    save_job=-1;dirty=false;page=KEYS;iq_at=iq_shown=0;
}
static void display_flush(void) {
    if(save_job>=0) {
        int r=lap_sd_poll(save_job);
        if(r==LAP_SD_PENDING) return;
        if(r<0) {notice="Save failed";notice_at=lap_millis();}
        save_job=-1;
    }
    if(!dirty) return;
    save_job=lap_settings_set("display",&prefs,sizeof prefs);
    if(save_job==LAP_SD_EBUSY) return;
    dirty=false;
    if(save_job<0) {notice="Not saved";notice_at=lap_millis();}
}
static void put_pcm(const int16_t *p,int n) {
    if(n<=0) return;
    for(int i=0;i<n;i++) pcm[written++&(PCM_N-1)]=p[i];
    revision++;
}
static void waterfall(void) {
    static unsigned rtl_shown;
    static int last=-1;
    if(prefs.view!=FALL) return;
    const int band=shown_band();
    if(band!=last) {last=band;invalidate_plot();}
    lap_wf_line_t l={.gap=new_band};
    int n=256;
    const float *src=bins;
    if(band==SHOW_AUDIO) {
        if(written-waterfall_at<FFT_N) return;
        waterfall_at=written;
        for(int i=0;i<FFT_N;i++) {
            transform.re[i]=pcm[(written-FFT_N+i)&(PCM_N-1)]*transform.window[i];
            transform.im[i]=0;
        }
        lap_fft_run(&transform,transform.re,transform.im);
        n>>=prefs.zoom;
        for(int i=0;i<n;i++) {
            const float a=transform.re[i],b=transform.im[i];
            bins[i]=lap_fft_db((a*a+b*b)*(i?4.f:1.f));
        }
        l.span_hz=(LAP_AUDIO_RATE/2)>>prefs.zoom;
        l.center_hz=l.span_hz/2;
        l.floor_db=-82;l.top_db=-9;
    } else {
        float full[FFT_N];
        int bins_n=FFT_N;
        if(band==SHOW_RTL) {
            const int8_t *db;uint32_t center;unsigned seq;
            if(!ears_line(&db,&center,&seq) || seq==rtl_shown) return;
            rtl_shown=seq;
            for(int i=0;i<FFT_N;i++) full[i]=db[i];
            l.center_hz=center;l.span_hz=LAP_WATCH_SPAN;
        } else {
            if(iq_at<FFT_N || iq_at-iq_shown<iq_rate/40) return;
            iq_shown=iq_at;
            for(int i=0;i<FFT_N;i++) {
                const unsigned k=(iq_at+i)%FFT_N;
                transform.re[i]=iq_ring[2*k]*transform.window[i];
                transform.im[i]=iq_ring[2*k+1]*transform.window[i];
            }
            lap_fft_run(&transform,transform.re,transform.im);
            for(int i=0;i<FFT_N;i++) {
                const int k=(i+FFT_N/2)%FFT_N;
                full[i]=lap_fft_db(transform.re[k]*transform.re[k]+transform.im[k]*transform.im[k]);
            }
            /* The onboard LR2021 hands over four times the channel. */
            const int zoom=prefs.zoom>(iq_rate==STAR_IQ_RATE?2:1)?1:prefs.zoom;
            bins_n>>=zoom;
            l.center_hz=rx_hz();l.span_hz=iq_rate>>zoom;
        }
        n=bins_n>256?256:bins_n;
        const int from=(FFT_N-bins_n)/2,per=bins_n/n;
        for(int i=0;i<n;i++) {
            float top=-200;
            for(int k=0;k<per;k++) if(full[from+i*per+k]>top) top=full[from+i*per+k];
            bins[i]=top;
        }
        /* Follow the quiet part of the band. Leave head room for carriers. */
        uint16_t hist[40]={0};
        for(int i=0;i<n;i++) {
            const int bin=(int)(src[i]+140)/4;
            hist[bin<0?0:bin>39?39:bin]++;
        }
        int at=0,count=0;
        while(at<39 && (count+=hist[at])<n/4) at++;
        const float target=at*4-140-3;
        rf_floor=new_band?target:rf_floor+.09f*(target-rf_floor);
        l.floor_db=rf_floor;l.top_db=rf_floor+50;
    }
    if(lap_wf_push(src,n,&l)) {have_plot=true;new_band=false;}
}
static unsigned now_written(void) { return written; }
/* Per-column min/max preserves narrow peaks even at 64 ms. The grid and
   luminous trace are regenerated only for fresh PCM or a new time scale. */
static void scope(int x,int y,int w,int h) {
    static unsigned last_n;
    unsigned n=scope_samples();
    static uint32_t at;
    static int range=4096;
    const uint32_t clock=lap_millis();
    if((plotted!=revision && clock-at>=66) || last_n!=n) {
        at=clock;
        /* Start where the sound rises through zero, so a tone stands still. */
        unsigned written=now_written();
        for(unsigned back=0;back<400 && back+n+1<PCM_N;back++) {
            const unsigned k=written-n-back;
            if(pcm[(k-1)&(PCM_N-1)]<0 && pcm[k&(PCM_N-1)]>=0) {written-=back;break;}
        }
        int peak=1;
        for(unsigned i=0;i<n;i++){
            int v=pcm[(written-n+i)&(PCM_N-1)];
            if(v<0) v=-v;
            if(v>peak) peak=v;
        }
        range=peak>range?peak:range-(range-(peak>4096?peak:4096))/12;
        int prev=PIX_H/2;
        for(int col=0;col<PIX_W;col++) {
            int lo=PIX_H-1,hi=0;
            unsigned start=col*n/PIX_W, end=(col+1)*n/PIX_W;
            if(end<=start) end=start+1;
            for(unsigned j=start;j<end;j++) {
                int v=pcm[(written-n+j)&(PCM_N-1)];
                if(n<PIX_W && j+1<n) {
                    int next=pcm[(written-n+j+1)&(PCM_N-1)];
                    v+=(next-v)*(int)(col*n%PIX_W)/PIX_W;
                }
                int t=PIX_H/2-v*(PIX_H/2-5)/range;
                if(j==start && col) lo=hi=prev;
                if(t<lo)lo=t;
                if(t>hi)hi=t;
                prev=t;
            }
            for(int row=0;row<PIX_H;row++) {
                int dist=row<lo?lo-row:row>hi?row-hi:0;
                bool grid=(!(col%48) && !(row%3)) || (!(row%16) && !(col%3));
                bool fill=(row>PIX_H/2 && row<lo)||(row<PIX_H/2 && row>hi);
                pixels[row][col]=dist==0 && peak>1?0x9ffb:
                    dist==1 && peak>1?0x0570:row==PIX_H/2?0x23ee:
                    grid?0x11e8:fill?0x0165:0x0021;
            }
        }
        last_n=n;plotted=revision;
    }
    lap_image(x,y,w,h,&pixels[0][0],PIX_W,PIX_H,plotted);
}
