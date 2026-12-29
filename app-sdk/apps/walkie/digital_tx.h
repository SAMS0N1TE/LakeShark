/* Feed P25 baseband deviation directly to the packed TX encoder. */
static bool finishing;
static unsigned submitted;
static int16_t *encoded;
static unsigned ready,played_rf,capacity;
static bool prepared;
static void discard_call(void) {
    if(encoded)free(encoded);
    encoded=NULL;ready=played_rf=capacity=0;prepared=false;
}
static void p25_feed(uint32_t now) {
    if(ptt.clip && !encoded) {
        if(say.length>440000){ptt_end("Shorten P25 message",true);return;}
        capacity=say.length+24576;
        encoded=malloc(capacity*sizeof(*encoded));
        if(!encoded){ptt_end("No P25 buffer",true);return;}
    }
    for(int i=0;i<5 && !finishing;i++) {
        if(ptt.fill<256) {
            lap_operation_t op={0};
            int n=ptt.clip?say_samples(ptt.samples+ptt.fill,256-ptt.fill):
                lap_mic_read(ptt.mic,ptt.samples+ptt.fill,256-ptt.fill,&op);
            if(op.error || (op.size && ptt.tx && op.dropped!=ptt.lost)) {
                ptt_end("Mic overrun",true);return;
            }
            if(op.size)ptt.lost=op.dropped;
            if(n==LAP_IO_EAGAIN || n==LAP_IO_EBUSY)break;
            if(n<0){ptt_end("Audio stopped",true);return;}
            if(!n) {
                if(!ptt.clip)break;
                if(!ptt.fill && submitted%5760==0) {
                    int rc=lap_p25(LAP_P25_FINISH,NULL,0);
                    if(rc<0){ptt_end("Codec stopped",true);return;}
                    finishing=rc>0;break;
                }
                memset(ptt.samples+ptt.fill,0,(256-ptt.fill)*2);
                ptt.fill=256;
            } else ptt.fill+=n;
            if(ptt.fill<256)continue;
        }
        static int16_t adjusted[256];
        int16_t *pcm=ptt.samples;
        if(!ptt.clip && mic_level!=100) {
            for(int k=0;k<256;k++) {
                int v=ptt.samples[k]*(int)mic_level/100;
                adjusted[k]=v>32767?32767:v< -32768?-32768:v;
            }
            pcm=adjusted;
        }
        int count=256;
        if(ptt.clip && say.pos>=say.length+say_lead()+5120 && submitted%5760>5504)count=5760-submitted%5760;
        int rc=lap_p25(LAP_P25_PUSH,pcm,count);
        if(rc<0){ptt_end("P25 codec error",true);return;}
        if(!rc)break;
        submitted+=count;
        if(!ptt.tx)ptt.last=now;
        lap_wave_put(&voice,ptt.samples,256);
        put_pcm(ptt.samples,256);
        ptt.fill=0;
    }
    lap_p25_stats_t s;
    if(lap_p25(LAP_P25_STATS,&s,sizeof s)>0)digi=s;
    if(ptt.clip && !prepared) {
        for(int k=0;k<24;k++) {
            if(ready+256>capacity){ptt_end("P25 buffer full",true);return;}
            int n=lap_p25(LAP_P25_PULL,encoded+ready,256);
            if(!n)return;
            if(n==LAP_P25_DRAINED){prepared=true;break;}
            if(n<0){ptt_end("P25 codec error",true);return;}
            ready+=n;ptt.last=now;
        }
        if(!prepared)return;
    }
    if(!ptt.clip && digi.ldu<2)return;
    for(int i=0;i<12;i++) {
        if(!ptt.queued) {
            int n;
            if(ptt.clip) {
                if(played_rf>=ready) {
                    /* FINISH includes 192 ms of neutral carrier. Wait for the
                     * terminator to pass through the queued TX stream. */
                    lap_io_status_t st={0};
                    int rc=lap_tx_status(ptt.tx,&st);
                    if(rc<0){ptt_end(ptt_reason(rc),true);return;}
                    if(st.queued>1200 && now-ptt.last<100)return;
                    ptt_end("TTS complete",true);return;
                }
                n=ready-played_rf>256?256:(int)(ready-played_rf);
                memcpy(out,encoded+played_rf,n*2);played_rf+=n;
                say.pos=(int)((uint64_t)played_rf*(say.length+say_lead()+5120)/ready);
            } else n=lap_p25(LAP_P25_PULL,out,256);
            if(!n)return;
            if(n==LAP_P25_DRAINED){ptt_end("TTS complete",true);return;}
            if(n<0){ptt_end("P25 output error",true);return;}
            /* A quiet lead lets the receiver settle before frame sync. */
            for(int k=0;k<256;k++) {
                float sample=k<n?out[k]*(.84f/32768.f):0.f;
                if(!star_tx_baseband(&ptt.mod,ptt.blocks<5?0.f:sample)) {
                    ptt_end("P25 output error",true);return;
                }
            }
            if(star_tx_pull(&ptt.mod,ptt.bits,200)!=200) {
                ptt_end("P25 output error",true);return;
            }
            ptt.queued=200;
        }
        int h=lap_nfm_write(ptt.radio,ptt.tx,ptt.hz,ptt.bits,200);
        if(h==LAP_RX_EAGAIN || (h==LAP_RX_EBUSY && !ptt.tx))return;
        if(h<=0){ptt_end(ptt_reason(h),true);return;}
        if(!ptt.tx)ptt.started_at=now-ptt.start;
        ptt.tx=h;ptt.last=now;ptt.blocks++;ptt.queued=0;
    }
}
