#include "lap_p25_sx.h"
static lap_p25_sx_t edge;
#include "dmr_sx.h"
static star_dmr_edge_t dmr_edge;
#include "dmr_iq.h"
static star_dmr_iq_t sign_iq;
static bool sx_sign;
/* Clear conventional Phase 1 and DMR. Keep the discriminator DC offset for
 * the sync estimator. No analog squelch, tone, or de-emphasis here. */
static void p25_rx_block(bool sx,int n,unsigned rate) {
    if(p25_fault)return;
    if(!p25_started) {
        lap_p25_config_t cfg=dmr?dmr_group:group;
        if(dmr) cfg.unit|=LAP_DMR_RX;
        if(sx) {
            sx_sign=false;
            lap_p25_sx_filter_t f={radio.h,LAP_P25_SX_BW,LAP_P25_SX_EDGE};
            if(!dmr && lap_p25(LAP_P25_SX_FILTER,&f,sizeof f)<=0) {
                status="SX filter unavailable";p25_fault=true;return;
            }
            cfg.unit|=LAP_P25_RX_FIXED_CLOCK;
            sign_iq=(star_dmr_iq_t){0};
            edge=(lap_p25_sx_t){0};
            dmr_edge=(star_dmr_edge_t){0};
        }
        if(lap_p25(LAP_P25_RX,&cfg,sizeof cfg)<=0) {
            status=dmr?"DMR module unavailable":"P25 module unavailable";p25_fault=true;return;
        }
        p25_started=true;status=dmr?"Searching":"P25 / search";
    }
    /* A P25 clear header can later set the same alg bit. Check the
       initial worker state before admitting any input from the radio. */
    if(dmr && !dmr_ready) {
        lap_p25_stats_t initial;
        int rc=lap_p25(LAP_P25_STATS,&initial,sizeof initial);
        if(rc==0)return;
        if(rc!=(int)sizeof initial || !(initial.alg & LAP_DMR_STATS_MARKER)) {
            status="Update voice module";p25_fault=true;
            lap_p25(LAP_P25_STOP,NULL,0);return;
        }
        /* A cold start loads and relocates p25voice. Keep the high-rate
         * SX capture interrupt off until the decoder reports ready. */
        if(sx) {
            lap_p25_sx_filter_t request={radio.h,-29300,-5500};
            sx_sign=lap_p25(LAP_P25_SX_FILTER,&request,sizeof request)>0;
            lap_p25_sx_filter_t f={radio.h,LAP_P25_SX_BW,LAP_P25_SX_EDGE};
            if(!sx_sign && lap_p25(LAP_P25_SX_FILTER,&f,sizeof f)<=0) {
                status="SX filter unavailable";p25_fault=true;
                lap_p25(LAP_P25_STOP,NULL,0);return;
            }
        }
        dmr_ready=true;
    }
    int samples;
    if(sx && dmr && sx_sign) {
        for(int j=0;j<n;j++) {
            if(iq[2*j+1]!=-2)return;
            out[j]=star_dmr_iq_sample(&sign_iq,(unsigned)iq[2*j]);
        }
        samples=n;
    } else if(sx) {
        /* Ignore any analog samples already in the queue at the change. */
        int sum=0;
        for(int j=0;j<n;j++) {
            if(iq[2*j+1]%5!=-1)return;
            out[j]=dmr?star_dmr_edge_sample(&dmr_edge,iq[2*j]):lap_p25_sx_sample(&edge,iq[2*j]);
            int v=iq[2*j+1];sum+=v<0?-v:v;
        }
        samples=n;power=-sum/(10*n);
    } else {
        samples=star_rx_disc(&rx,iq,n,out,AUDIO);
        for(int j=0;j<samples;j++) out[j]=(int32_t)out[j]*31250/65536;
        power=(int)star_rx_power_db(&rx);
    }
    if(!(sx && dmr && sx_sign))sample_level(power,n,rate);
    if(samples && lap_p25(LAP_P25_PUSH,out,samples)!=samples)skipped+=samples;
}
static void p25_audio(uint32_t now) {
    if(p25_fault || (dmr && !dmr_ready))return;
    lap_p25_stats_t s;
    int rc=lap_p25(LAP_P25_STATS,&s,sizeof s);
    if(rc<0){silence();status=dmr?"DMR worker error":"P25 worker error";return;}
    if(dmr && !rc)return;
    if(rc>0) {
        /* Older modules accept the same config size and interpret it as P25.
           Never drain their PCM as DMR. */
        if(dmr) {
            if(!(s.alg & LAP_DMR_STATS_MARKER)) {
                silence();status="Update voice module";p25_fault=true;
                lap_p25(LAP_P25_STOP,NULL,0);return;
            }
            s.alg&=~LAP_DMR_STATS_MARKER;
        }
        if(!passing && !buffering && audible && s.clear>digi.clear) {
            buffer_at=now;buffering=true;
        }
        /* One mark per 60 ms DMR burst or 180 ms P25 unit. If polling missed several units,
         * never guess the order of mixed successes and failures. */
        if(s.ldu>digi.ldu) {
            unsigned n=s.ldu-digi.ldu;
            char mark=s.muted-digi.muted==n?'X':s.frames-digi.frames==(dmr?3u:9u)*n?'=':
                      n==1?'-':'?';
            for(unsigned k=n>32?s.ldu-32:digi.ldu;k<s.ldu;k++)block_log[k%32]=mark;
        }
        digi=s;
    }
    /* One 180 ms voice block of headroom absorbs uneven decode times.
     * Hold in the module queue. A short call must still play out. */
    if(buffering && audible && now-buffer_at<180) {
        status=dmr?"Buffering":"P25 / buffering";return;
    }
    buffering=false;
    for(int k=0;k<8;k++) {
        if(audible && pending_audio>1808){speaker_flush();if(pending_audio>1808)break;}
        int n=lap_p25(LAP_P25_PULL,out,240);
        if(n<=0)break;
        measure_voice(out,n,!passing);
        passing=true;p25_at=now;
        lap_wave_put(&voice,out,n);put_pcm(out,n);play_voice(n);
    }
    if(passing && now-p25_at>350)silence();
    lap_held_put(&air,passing?1u<<signal_row():0,now);
    if(dmr) {
        status=passing?"Clear voice":digi.alg?"Protected voice":"Searching";
        return;
    }
    status=passing?"P25 / clear voice":radio.cfg.flags==LAP_RX_NFM16?"SX / P25 search":"P25 / search";
}
