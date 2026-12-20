/* Sweep only for the LSTV sync and a valid service table. The existing
 * receive task keeps exclusive ownership of the radio during a scan. */
#define TV_SCAN_TOTAL (45+160)
/* PSRAM: internal RAM is the DMA pool on the P4. */
EXT_RAM_BSS_ATTR static struct {
    volatile bool active;
    int next,n;
    uint32_t home;
    int64_t until,deadline;
    bool candidate;
    tv_lab_found_t found[16];
} tv_scan;
static uint32_t scan_freq(int n)
{
    return n<45?904000000u+500000u*n:2402000000u+500000u*(n-45);
}
esp_err_t tv_lab_scan_start(void)
{
    if(tv_scan.active||!tv_running)return ESP_ERR_INVALID_STATE;
    tv_scan.home=tv_cfg.freq_hz;tv_scan.next=tv_scan.n=0;
    tv_scan.until=0;tv_scan.deadline=esp_timer_get_time()+18800000;
    tv_scan.active=true;
    return ESP_OK;
}
bool tv_lab_scan_busy(uint32_t *freq,int *done,int *total)
{
    if(freq)*freq=tv_cfg.freq_hz;
    if(done)*done=tv_scan.active?(tv_scan.next?tv_scan.next-1:0):tv_scan.next;
    if(total)*total=TV_SCAN_TOTAL;
    return tv_scan.active;
}
int tv_lab_scan_found(tv_lab_found_t *out,int max)
{
    if(!out||max<=0)return 0;
    int n=__atomic_load_n(&tv_scan.n,__ATOMIC_ACQUIRE);
    if(n>max)n=max;
    memcpy(out,tv_scan.found,n*sizeof(*out));return n;
}
static void scan_packet(const uint8_t *p,int len,float db,int64_t now)
{
    if(!tv_scan.next||len!=192)return;
    if(!tv_scan.candidate){tv_scan.candidate=true;tv_scan.until=now+1050000;}
    if((p[10]&15)!=6||memcmp(p+20,"STV1",4))return;
    int n=tv_scan.n;
    if(n<16){
        tv_lab_found_t *f=&tv_scan.found[n];
        f->freq_hz=tv_cfg.freq_hz;f->rssi_dbm=db;f->channels=p[24];
        memcpy(f->station,p+33,15);f->station[15]=0;
        __atomic_store_n(&tv_scan.n,n+1,__ATOMIC_RELEASE);
    }
    tv_scan.until=now;
}
static void scan_step(int64_t now)
{
    if(tv_scan.next>=TV_SCAN_TOTAL||now>=tv_scan.deadline){
        tv_cfg.freq_hz=tv_scan.home;tv_scan.active=false;
    }else{
        tv_cfg.freq_hz=scan_freq(tv_scan.next++);
        tv_scan.candidate=false;
        tv_scan.until=now+38000;
    }
}
