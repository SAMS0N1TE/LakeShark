/* Record selected-slot packets, including its table, before FEC. Each
 * row carries receive time relative to the first selected packet. */
typedef struct {
    uint32_t ms;
    int32_t db;
    uint8_t p[192];
} rec_row;
typedef struct {
    char magic[4];
    uint8_t slot,channel,kind,reserved;
    uint32_t frequency,size;
} rec_header;
static struct {
    FILE *writer,*reader;
    unsigned rows,played,errors;
    uint8_t slot;
    bool primed;
    int64_t t0;
    uint32_t seq,crc,played_crc;
    char path[96];
    rec_row next;
    char *cache;
    rec_row *pending;
    unsigned put,get,high,failed,max_us;
    bool active,closing;
} ts;
#define REC_DEPTH 1024
/* Avoid stalling the TUI and receiver behind card erase and allocation.
 * One producer in the existing TV gate, one background SD writer. */
static void rec_writer(void *arg)
{
    while(true){
        unsigned t=__atomic_load_n(&ts.get,__ATOMIC_RELAXED);
        unsigned h=__atomic_load_n(&ts.put,__ATOMIC_ACQUIRE);
        unsigned avail=h-t;
        bool stop=__atomic_load_n(&ts.closing,__ATOMIC_ACQUIRE);
        if(!avail&&stop){
            if(t==__atomic_load_n(&ts.put,__ATOMIC_ACQUIRE))break;
            continue;
        }
        if(!avail||(!stop&&avail<32)){vTaskDelay(pdMS_TO_TICKS(12));continue;}
        unsigned n=REC_DEPTH-t%REC_DEPTH;
        if(n>avail)n=avail;
        if(n>128)n=128;
        int64_t start=esp_timer_get_time();
        if(fwrite(ts.pending+t%REC_DEPTH,sizeof(rec_row),n,ts.writer)!=n){
            __atomic_store_n(&ts.failed,1,__ATOMIC_RELEASE);break;
        }
        unsigned elapsed=esp_timer_get_time()-start;
        if(elapsed>ts.max_us)ts.max_us=elapsed;
        __atomic_store_n(&ts.get,t+n,__ATOMIC_RELEASE);
    }
    __atomic_store_n(&ts.active,false,__ATOMIC_RELEASE);
    vTaskDelete(NULL);
}
static void rec_close(void)
{
    if(ts.writer){
        __atomic_store_n(&ts.closing,true,__ATOMIC_RELEASE);
        while(__atomic_load_n(&ts.active,__ATOMIC_ACQUIRE))vTaskDelay(1);
        if(ts.failed||ts.get!=ts.put)ts.errors++;
        if(fclose(ts.writer))ts.errors++;
    }
    if(ts.reader)fclose(ts.reader);
    ts.writer=ts.reader=NULL;
    ts.primed=false;
}
static void rec_feed(const struct tv_pkt *pkt)
{
    if(!ts.writer)return;
    const uint8_t *p=pkt->b;
    if((p[10]>>4)!=((ts.slot+1)&15))return;
    if(!ts.rows)ts.t0=pkt->received;
    unsigned h=__atomic_load_n(&ts.put,__ATOMIC_RELAXED);
    unsigned used=h-__atomic_load_n(&ts.get,__ATOMIC_ACQUIRE);
    if(used>=REC_DEPTH||__atomic_load_n(&ts.failed,__ATOMIC_ACQUIRE)){
        ts.errors++;rec_close();return;
    }
    rec_row *row=ts.pending+h%REC_DEPTH;
    row->ms=(pkt->received-ts.t0)/1000;row->db=pkt->db;
    memcpy(row->p,p,sizeof(row->p));
    /* Do not include the appended CRC in the rolling check. For any
       valid packet the CRC over payload plus CRC has a fixed residue. */
    ts.crc=esp_rom_crc32_le(ts.crc,(const uint8_t *)row,sizeof(*row)-4);ts.rows++;
    if(used+1>ts.high)ts.high=used+1;
    __atomic_store_n(&ts.put,h+1,__ATOMIC_RELEASE);
}
static void tv_accept(struct tv_pkt *pkt);
static void rec_pump(void)
{
    if(!ts.reader)return;
    int64_t now=esp_timer_get_time();
    for(int i=0;i<96;i++){
        if(!ts.primed){
            size_t n=fread(&ts.next,1,sizeof(ts.next),ts.reader);
            if(n!=sizeof(ts.next)){
                if(n||ferror(ts.reader))ts.errors++;
                rec_close();return;
            }
            if(ts.next.ms>86400000u){ts.errors++;rec_close();return;}
            ts.primed=true;
        }
        if(now-ts.t0<1000LL*ts.next.ms)break;
        ts.primed=false;
        struct tv_pkt pkt={.db=ts.next.db,.received=now};
        memcpy(pkt.b,ts.next.p,192);
        uint32_t crc;memcpy(&crc,pkt.b+188,4);
        if(memcmp(pkt.b,"LSTV",4)||esp_rom_crc32_le(0,pkt.b,188)!=crc||
           (pkt.b[10]>>4)!=((ts.slot+1)&15)){ts.errors++;continue;}
        ts.played_crc=esp_rom_crc32_le(ts.played_crc,(const uint8_t *)&ts.next,sizeof(ts.next)-4);
        ts.played++;
        /* Preserve the received payload. Other slots were omitted by
           design, so don't charge them to the replay loss meter. */
        uint32_t seq=++ts.seq;memcpy(pkt.b+4,&seq,4);
        tv_accept(&pkt);
    }
}
bool tv_lab_recording(void){return ts.writer!=NULL;}
bool tv_lab_playing(void){return ts.reader!=NULL;}
