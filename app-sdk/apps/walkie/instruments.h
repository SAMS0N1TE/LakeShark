/* SPDX-License-Identifier: GPL-3.0-only
 * Use the firmware waterfall for spectra, the SDK image plane for the
 * oscilloscope. Only one owns the plane in a given frame. */
#include "lap_fft.h"
#include "lap_plot.h"

enum { BARS=128, LEVEL_GAP=INT16_MIN };
static lap_plot_t power_plot;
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
enum { FALL, SCOPE, DATA, VIEW_COUNT };
enum { DIGITS, RADIO, DISPLAY, MIX, MESSAGES, VOICE, PAGE_COUNT };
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
static uint32_t written, revision, plotted, waterfall_at, rf_seq;
static bool new_band,have_plot,skip_rf;
static lap_fft_t transform;
static float bins[256],rf_floor;
static uint16_t pixels[PIX_H][PIX_W];
static unsigned scope_samples(void) { return 128u<<prefs.span; }
static bool sx_source(void) { return radio.cfg.flags==LAP_RX_NFM16; }
static bool audio_band(void) { return sx_source() || prefs.audio; }
static void invalidate_plot(void) {
    new_band=skip_rf=true;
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
/* A brief interruption resets the partial bucket but keeps completed levels. */
static void mark_level_gap(unsigned previous_levels) {
    levels=previous_levels;
    if(levels && level_hist[(levels-1)%BARS]!=LEVEL_GAP)
        level_hist[levels++%BARS]=LEVEL_GAP;
}
static void init_display(void) {
    if(lap_settings_get("display",&prefs,sizeof prefs)!=(int)sizeof prefs ||
       prefs.schema!=2 || !prefs.tint || prefs.tint>=SHADES || prefs.compact>1 || prefs.light>=SHADES || prefs.view>=VIEW_COUNT ||
       prefs.zoom>2 || prefs.audio>1 || prefs.span>3)
        prefs=(display_settings_t){.schema=2,.span=1,.tint=1};
    lap_fft_init(&transform,FFT_N);
    save_job=-1;dirty=false;page=DIGITS;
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
    if(!seen || !radio.h || prefs.view!=FALL || written==waterfall_at) return;
    lap_wf_line_t l={.gap=new_band};
    int n=256;
    const float *src=bins;
    if(audio_band()) {
        if(written-waterfall_at<FFT_N) return;
        for(int i=0;i<FFT_N;i++) {
            transform.re[i]=pcm[(written-FFT_N+i)&(PCM_N-1)]*transform.window[i];
            transform.im[i]=0;
        }
        lap_fft_run(&transform,transform.re,transform.im);
        n>>=prefs.zoom;
        for(int i=0;i<n;i++) {
            float a=transform.re[i],b=transform.im[i];
            bins[i]=lap_fft_db((a*a+b*b)*(i?4.f:1.f));
        }
        l.span_hz=(LAP_AUDIO_RATE/2)>>prefs.zoom;
        l.center_hz=l.span_hz/2;
        l.floor_db=-82; l.top_db=-9;
    } else {
        uint32_t seq=0;
        if(lap_rx_spectrum(radio.h,bins,256,&seq)!=256) return;
        /* The first snapshot after a tune may predate the first new block. */
        if(skip_rf) {rf_seq=seq;skip_rf=false;return;}
        if(seq==rf_seq) return;
        rf_seq=seq;
        n>>=prefs.zoom;
        if(rtl) n/=2;
        src=bins+(rtl?64:128)-n/2;
        l.center_hz=station(channel);
        l.span_hz=STAR_IQ_RATE>>prefs.zoom;
        /* Estimate the lower quartile of the actual spectrum. Leave
           headroom for narrow carriers and smooth changes between lines. */
        uint16_t hist[32]={0};
        for(int i=0;i<n;i++) {
            int bin=(int)(src[i]+124)/4;
            hist[bin<0?0:bin>31?31:bin]++;
        }
        int at=0,count=0;
        while(at<31 && (count+=hist[at])<n/4) at++;
        float target=at*4-127;
        if(target>-55)target=-55;
        if(target<-115)target=-115;
        rf_floor=new_band?target:rf_floor+.09f*(target-rf_floor);
        l.floor_db=rf_floor; l.top_db=rf_floor+54;
    }
    waterfall_at=written;
    if(lap_wf_push(src,n,&l)) {have_plot=true;new_band=false;}
}
/* Per-column min/max preserves narrow peaks even at 64 ms. The grid and
   luminous trace are regenerated only for fresh PCM or a new time scale. */
static void scope(int x,int y,int w,int h) {
    static unsigned last_n;
    unsigned n=scope_samples();
    if(plotted!=revision || last_n!=n) {
        int peak=1;
        for(unsigned i=0;i<n;i++){
            int v=pcm[(written-n+i)&(PCM_N-1)];
            if(v<0) v=-v;
            if(v>peak) peak=v;
        }
        int range=peak>4096?peak:4096;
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
static void diagnostics(int w,int y,int h,uint32_t now) {
    static const lap_held_line_t rows[]={
#define CH(n) {#n,LAP_UI_LIVE}
        CH(01),CH(02),CH(03),CH(04),CH(05),CH(06),CH(07),CH(08),CH(09),CH(10),CH(11),
        CH(12),CH(13),CH(14),CH(15),CH(16),CH(17),CH(18),CH(19),CH(20),CH(21),CH(22)
#undef CH
    };
    lap_printf(2,y,ATTR(LAP_CYAN),"%s  %u S/s",sx_source()?"FM16":"I/Q",seen?(unsigned)radio.cfg.rate_hz:0);
    lap_printf(2,y+1,LAP_UI_DIM,"GAPS %u   PCM LOST %u",gaps,skipped);
    if(passing && reduction && w>=46)
        lap_printf(2,y+2,ATTR(LAP_GREEN),"NR %u>%u   LOW %u>%u",nr.before,nr.after,nr.low_in,nr.low_out);
    if(w>=46 && af_max) lap_printf(w-22,y+1,LAP_UI_TEXT,"AF %u  PK %u",passing?af_now:0,af_max);
    if(h>=12 && w>=36) {
        int low=0,high=-200;
        unsigned count=levels<BARS?levels:BARS;
        for(unsigned i=0;i<count;i++){
            int db=level_hist[i];
            if(db==LEVEL_GAP)continue;
            if(db<low)low=db;
            if(db>high)high=db;
        }
        lap_put_str(2,y+3,"SIGNAL  5.12s",ATTR(LAP_CYAN));
        if(count) lap_printf(w-20,y+3,ATTR(LAP_YELLOW),"%d..%d %s",low,high,sx_source()?"dBm":"dBFS");
        if(count) {
            lap_plot_begin(&power_plot,2,y+4,w-4,4,0,BARS-1,low-4,high+4);
            lap_plot_grid(&power_plot,32,10,LAP_UI_FAINT);
            int previous=LEVEL_GAP;
            for(unsigned i=0;i<count;i++) {
                int db=level_hist[(levels-count+i)%BARS];
                int x=BARS-count+i;
                if(db!=LEVEL_GAP) {
                    if(previous==LEVEL_GAP)lap_plot_dot(&power_plot,x,db,ATTR(LAP_GREEN));
                    else lap_plot_line(&power_plot,x-1,previous,x,db,1,ATTR(LAP_GREEN));
                }
                previous=db;
            }
            lap_plot_flush(&power_plot);
        }
        y+=6; h-=6;
    }
    if(h<5) return;
    if(vfo[bank]) {
        static const lap_held_line_t line={"VFO",LAP_GREEN|LAP_BRIGHT};
        lap_put_str(2,y+3,"VFO   LAST 30s",ATTR(LAP_YELLOW));
        if(h>=6 && (!lap_held_at(&air,0,now-30000,now+1) ||
                     !lap_held_draw(&air,2,y+4,w-4,h-4,&line,1,30000,now)))
            lap_put_str(2,y+4,"No calls yet",LAP_UI_DIM);
        return;
    }
    lap_put_str(2,y+3,"CHANNELS   LAST 30s",ATTR(LAP_YELLOW));
    for(int i=0;i<channels();i++)
        if(!lap_held_at(&air,i,now-30000,now+1)) air.used &= ~(1u<<i);
    if(h>=6 && !lap_held_draw(&air,2,y+4,w-4,h-4,rows,channels(),30000,now))
        lap_put_str(2,y+4,"No calls yet",LAP_UI_DIM);
}
static void instrument(int w,int y,int h,uint32_t now) {
    if(h<6 || w<28) return;
    const char *title=prefs.view==DATA?" RX DATA ":prefs.view==SCOPE?" VOICE / AUTO ":
                      audio_band()?" AUDIO WATERFALL ":" RF WATERFALL ";
    lap_ui_bezel(0,y,w,h,title);
    if(prefs.view==DATA) {diagnostics(w,y+1,h-2,now);return;}
    if(prefs.view==SCOPE) {
        lap_printf(w-10,y,ATTR(LAP_YELLOW)," %u ms ",scope_samples()/16);
        scope(1,y+1,w-2,h-2);
        return;
    }
    if(w>=36) {
        unsigned hz=(audio_band()?LAP_AUDIO_RATE/2:STAR_IQ_RATE)>>prefs.zoom;
        lap_printf(w-15,y,ATTR(LAP_YELLOW)," %u Hz ",hz);
    }
    if(have_plot) {
        int scale=h>=10 && w>=36;
        lap_wf_draw(1,y+1,w-2,h-2-scale,LAP_WF_MINI);
        if(scale) {
            int row=y+h-2;
            if(audio_band()) {
                lap_put_str(2,row,"0 Hz",LAP_UI_DIM);
                lap_printf(w/2-2,row,ATTR(LAP_CYAN),"%uk",4u>>prefs.zoom);
                lap_printf(w-8,row,LAP_UI_DIM,"%u kHz",8u>>prefs.zoom);
            } else {
                unsigned half=(STAR_IQ_RATE/2)>>prefs.zoom;
                lap_printf(2,row,LAP_UI_DIM,"-%u Hz",half);
                lap_printf(w/2-5,row,ATTR(LAP_CYAN),"%u.%05u",station(channel)/1000000,(station(channel)%1000000)/10);
                lap_printf(w-11,row,LAP_UI_DIM,"+%u Hz",half);
            }
        }
    }
    else lap_put_str(2,y+h/2,radio.on?"Waiting for samples":"Receiver paused",LAP_UI_DIM);
}
