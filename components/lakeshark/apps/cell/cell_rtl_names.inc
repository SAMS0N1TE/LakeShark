/* SPDX-License-Identifier: GPL-3.0-or-later */
#if CONFIG_IDF_TARGET_ESP32P4
/* Retain the strongest confirmed cells across the band's discovery sweep. */
#define RTL_NAME_MAX 5
#define RTL_NAME_CELL_US 3500000
#define RTL_NAME_MIN_SINR (-2.f)
static struct {
    uint32_t hz;
    int pci,cfo;
    bool tdd;
    float level,sinr;
} rtl_targets[RTL_NAME_MAX];
static unsigned rtl_target_count;
static bool rtl_collect;

static void rtl_names_offer(uint32_t hz,const cell_look_t *look)
{
    for(int i=0;i<look->count;i++) {
        const cell_seen_t *c=&look->cell[i];
        if(!c->mib_sure)continue;
        if(!c->tdd && c->mib.n_rb>6 && isfinite(c->sinr_db) && c->sinr_db<RTL_NAME_MIN_SINR){
            scan_progress(CELL_PH_NAME_WEAK,(unsigned)lroundf((RTL_NAME_MIN_SINR-c->sinr_db)*10),0,0);
            continue;
        }
        unsigned same=0;
        while(same<rtl_target_count && (rtl_targets[same].hz!=hz || rtl_targets[same].pci!=c->pci || rtl_targets[same].tdd!=c->tdd))same++;
        if(same<rtl_target_count){
            if(rtl_targets[same].level>=c->level_dbfs)continue;
            rtl_target_count--;
            memmove(&rtl_targets[same],&rtl_targets[same+1],(rtl_target_count-same)*sizeof(rtl_targets[0]));
        }
        unsigned pos=0;
        while(pos<rtl_target_count && rtl_targets[pos].level>=c->level_dbfs)pos++;
        if(pos>=RTL_NAME_MAX)continue;
        if(rtl_target_count<RTL_NAME_MAX)rtl_target_count++;
        for(unsigned j=rtl_target_count-1;j>pos;j--)rtl_targets[j]=rtl_targets[j-1];
        rtl_targets[pos].hz=hz;
        rtl_targets[pos].pci=c->pci;
        /* Store CFO before the dongle correction, which may change on later cells. */
        rtl_targets[pos].cfo=c->cfo_hz-(int)lround((double)applied_ppm*hz/1e6);
        rtl_targets[pos].tdd=c->tdd;
        rtl_targets[pos].level=c->level_dbfs;
        rtl_targets[pos].sinr=c->tdd?NAN:c->sinr_db;
    }
}

typedef struct {
    ls_radio_session_t *session;
    uint8_t *iq;
    int64_t deadline,yielded;
    unsigned windows,gaps;
    int64_t gap_min,gap_max;
    bool configured;
} rtl_name_rx_t;

static bool rtl_name_stop(void *arg)
{
    rtl_name_rx_t *rx=arg;
    return esp_timer_get_time()>=rx->deadline || lte_yield(&rx->yielded);
}

static const uint8_t *rtl_name_read(void *arg,uint32_t hz,int64_t *stamp)
{
    rtl_name_rx_t *rx=arg;
    if(rtl_name_stop(rx))return NULL;
    const uint32_t rate=CELL_RTL_NAME_RATE;
    const size_t bytes=2*(rate/1000)*CELL_RTL_NAME_MS;
    int64_t start=esp_timer_get_time();
    ls_radio_err_t error;
    const bool hopping=rx->configured;
    if(!hopping) {
        ls_radio_iq_config_t cfg={.center_hz=hz,.sample_rate_hz=rate,.bandwidth_hz=rate,
            .gain_mode=LS_RADIO_GAIN_MANUAL,.gain_tenths_db=job_gain},actual;
        error=ls_radio_iq_configure(rx->session,&cfg,&actual);
        if(error==LS_RADIO_OK && actual.sample_rate_hz!=rate)error=LS_RADIO_ERR_UNSUPPORTED;
        rx->configured=error==LS_RADIO_OK;
    } else {
        uint64_t tuned;
        error=ls_radio_iq_retune(rx->session,hz,false,&tuned);
    }
    if(error==LS_RADIO_OK)error=ls_radio_iq_start(rx->session);
    size_t discard=0,total=0;
    int64_t first=0,epoch=INT64_MAX;
    /* Drain settling samples. Fit a sample origin to the earliest USB arrival
     * while reading small blocks. Late handler wakeups can only move it later. */
    while(error==LS_RADIO_OK && discard<65536 && !rtl_name_stop(rx)) {
        size_t n=0;
        error=ls_radio_iq_read(rx->session,rx->iq,4096,50,&n);
        discard+=n;
    }
    while(error==LS_RADIO_OK && total<bytes && !rtl_name_stop(rx)) {
        size_t n=0,need=bytes-total;
        if(need>4096)need=4096;
        error=ls_radio_iq_read(rx->session,rx->iq+total,need,50,&n);
        if(!n)break;
        total+=n;
        int64_t now=esp_timer_get_time();
        if(!first)first=now;
        int64_t estimate=now-(int64_t)total*500000/rate;
        if(estimate<epoch)epoch=estimate;
    }
    bool usable=error==LS_RADIO_OK && total==bytes && !rtlsdr_stream_dropped() &&
        esp_timer_get_time()-first<(CELL_RTL_NAME_MS+20)*1000;
    if(ls_radio_iq_stop(rx->session)!=LS_RADIO_OK)usable=false;
    /* Measure tuning, transport startup and settling together. */
    if(first && hopping) {
        const int64_t gap=first-start;
        if(!rx->gap_min || gap<rx->gap_min)rx->gap_min=gap;
        if(gap>rx->gap_max)rx->gap_max=gap;
    }
    if(!usable){rx->gaps++;return NULL;}
    rx->windows++;
    *stamp=epoch;
    return rx->iq;
}

static void rtl_names_read(void)
{
    if(!rtl_collect || cancel(NULL) || !rtl_target_count)return;
    unsigned names=0,attempted=0;
    rtl_name_rx_t rx={0};
    char text[80];
    if(rtl_target_count) {
        const ls_radio_requirements_t req={.required_caps=LS_RADIO_RX_IQ_U8,
            .sample_rate_hz=CELL_RTL_NAME_RATE,.iq_format=LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
            .preferred_endpoint_id=LS_RADIO_ENDPOINT_RTL_USB};
        rx.iq=ls_mem_plain(heap_caps_malloc(2*(CELL_RTL_NAME_RATE/1000)*CELL_RTL_NAME_MS,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        void *ws=heap_caps_malloc(cell_look_workspace_size(CELL_RTL_NAME_RATE),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        static EXT_RAM_BSS_ATTR cell_look_t look;
        cell_rtl_name_diag_t diag;
        const cell_rtl_name_io_t io={.read=rtl_name_read,.stop=rtl_name_stop,.arg=&rx,.diag=&diag};
        if(!rx.iq || !ws || ls_radio_acquire("cell-names",&req,&rx.session)!=LS_RADIO_OK) {
            message("RTL names unavailable: receiver or memory");
            free(ws);free(rx.iq);
            return;
        }
        for(unsigned i=0;i<rtl_target_count && !cancel(NULL);i++) {
            int64_t now=esp_timer_get_time();
            rx.yielded=now;rx.deadline=now+RTL_NAME_CELL_US;
            rx.configured=false;
            scan_progress(CELL_PH_NAMES,i+1,rtl_target_count,rtl_targets[i].hz);
            snprintf(text,sizeof(text),"READING NAME %u of %u",i+1,rtl_target_count);
            message(text);
            attempted++;
            const unsigned before=rx.windows;
            diag=(cell_rtl_name_diag_t){0};
            look.cell[0].mib_sure=false;
            const int cfo=rtl_targets[i].cfo+(int)lround((double)applied_ppm*rtl_targets[i].hz/1e6);
            const bool read=cell_look_rtl_name(&io,rtl_targets[i].hz,rtl_targets[i].pci,cfo,
                rtl_targets[i].tdd,ws,&look);
            if(read) {
                cell_store_name(rtl_targets[i].hz,CELL_BY_RTL,&look);
                names++;
                portENTER_CRITICAL(&lock);state.lte_named++;portEXIT_CRITICAL(&lock);
            }
            printf("CELL_NAME attempt=%u sinr=%.1f read=%d mib=%d windows=%u grids=%u grants=%u ms=%lu\n",
                attempted,(double)rtl_targets[i].sinr,read,look.cell[0].mib_sure,rx.windows-before,diag.complete_grids,diag.valid_grants,
                (unsigned long)((esp_timer_get_time()-now)/1000));
        }
        ls_radio_release(rx.session);
        free(ws);free(rx.iq);
    }
    printf("CELL_NAMES read=%u tried=%u windows=%u gaps=%u hop_ready_us=%lld..%lld\n",
        names,attempted,rx.windows,rx.gaps,(long long)rx.gap_min,(long long)rx.gap_max);
    portENTER_CRITICAL(&lock);state.phase=CELL_PH_IDLE;portEXIT_CRITICAL(&lock);
    if(cancel(NULL))return;
    snprintf(text,sizeof(text),"RTL names read: %u of %u",names,attempted);
    message(text);
}
#endif
