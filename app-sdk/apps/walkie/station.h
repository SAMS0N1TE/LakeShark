/* SPDX-License-Identifier: GPL-3.0-only
 * What the operator set, kept on the card. One radio ID, one talkgroup and
 * one power serve every mode. FM, P25 and DMR share two lines, A and B. The
 * wide packet modes have two of their own, on a band with room for them. */
enum { FM, P25, DMR, HD, LORA, LONG, MODES };     /* LONG is LS-SL, StarLight */
enum { DIAL_FACES=MODES+1 };             /* GFSK has a face of its own */
enum { EAR_OFF, EAR_DUAL, EAR_CATCH };
enum { PMR, FRS, ISM433, ISM915, PLANS };
typedef struct {
    uint32_t vfo[2];
    uint8_t sel,ch[2],tone[2],plan[2],step[2];
} lines_t;
typedef struct {
    uint32_t schema,id,talkgroup;
    uint16_t nac;int16_t delay;
    int8_t dbm;
    uint8_t mode,sql,cc,individual,group,slot,mine,wave,second,usb,hear,split,nr,place;
    lines_t lines[2];
} station_t;
static station_t st;
static int station_job=-1;
static bool station_dirty;
static uint32_t station_at;
#define L (st.lines[st.mode>=HD])
#define bank L.sel
#define digital (st.mode==P25 || st.mode==DMR)
#define dmr (st.mode==DMR)
#define linked (st.mode>=HD)
#define level st.sql
/* Only this exact value sends the location: settings saved before it was
   there hold anything. */
enum { PLACE_ON=0x5a };

static const struct { const char *name,*label; int count; uint32_t base,step; } plans[PLANS]={
    {"PMR446","PMR",16,446006250,12500},
    {"US FRS","FRS",22,0,0},
    {"ISM 433","433",16,433100000,100000},
    {"ISM 915","915",16,920000000,500000},
};
static uint32_t plan_hz(int plan,int ch) {
    return plan==FRS?lap_frs_hz(ch):plans[plan].base+(uint32_t)(ch-1)*plans[plan].step;
}
static const struct { unsigned hz; const char *label; } steps[]={
    {25000,"25"},{12500,"12.5"},{10000,"10"},{6250,"6.25"},{5000,"5"},{2500,"2.5"},
    {20000,"20"},{50000,"50"},{100000,"100"},{500000,"500"}
};
enum { STEPS=sizeof steps/sizeof *steps };
static uint32_t line_hz(int i) { return L.vfo[i]?L.vfo[i]:plan_hz(L.plan[i],L.ch[i]); }
static uint32_t rx_hz(void) { return line_hz(bank); }
static int tx_line(void) { return st.split?1-bank:bank; }
static uint32_t tx_hz(void) { return line_hz(tx_line()); }
static int tx_code(void) { return st.mode==FM?L.tone[tx_line()]:0; }
static void station_changed(void) { station_dirty=true;station_at=lap_millis(); }
static bool station_valid(const station_t *s) {
    if(s->schema!=3 || s->mode>=MODES || s->sql>9 || s->cc>15 || s->second>EAR_CATCH || s->dbm<-9 || s->dbm>22 ||
       !s->id || s->id>0xffffff || !s->talkgroup || s->talkgroup>0xffffff || s->nac>0xfff || s->slot>2 ||
       s->wave>1 || s->delay>800) return false;
    for(int k=0;k<2;k++) for(int i=0;i<2;i++) {
        const lines_t *l=&s->lines[k];
        if(l->sel>1 || l->plan[i]>=PLANS || !l->ch[i] || l->ch[i]>plans[l->plan[i]].count ||
           l->tone[i]>STAR_CTCSS_TONES || l->step[i]>=STEPS) return false;
    }
    return true;
}
static void station_load(void) {
    if(lap_settings_get("station",&st,sizeof st)!=(int)sizeof st || !station_valid(&st)) {
        st=(station_t){.schema=3,.id=1000+lap_millis()%9000,.talkgroup=1,.nac=0x293,.dbm=10,.sql=3,.cc=1,.group=1,.nr=0,.delay=-1,
            .lines={{.ch={7,1},.plan={PMR,FRS}},{.ch={1,2},.plan={ISM915,ISM915},.step={8,8}}}};
        station_changed();
    }
    station_job=-1;
}
static void station_flush(uint32_t now,bool busy) {
    if(station_job>=0) {
        if(lap_sd_poll(station_job)==LAP_SD_PENDING) return;
        station_job=-1;
    }
    if(!station_dirty || busy || now-station_at<1500) return;
    station_job=lap_settings_set("station",&st,sizeof st);
    if(station_job!=LAP_SD_EBUSY) station_dirty=false;
}
