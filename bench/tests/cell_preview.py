import os, pathlib, re, shutil, subprocess, time
root=pathlib.Path(__file__).resolve().parents[2]
out=root/os.environ.get('LS_CELL_OUT','bench/out/cell')
out.mkdir(parents=True,exist_ok=True)
build=root/os.environ.get('LS_CELL_BUILD','bench/build')
ninja=(build/'build.ninja').read_text()
# Windows builds name objects .obj and the program lssim.exe; Linux .o and lssim.
obj_ext='.obj' if 'build CMakeFiles/lssim.dir/tools/lssim.c.obj:' in ninja else '.o'
# The link line; a release build names an import library beside the program there.
link_line=re.compile(r'^build lssim(\.exe)?(?: [^:\n]*)?: (?!phony)',re.M).search(ninja)
if not link_line:
    raise RuntimeError('no link line for lssim in '+str(build/'build.ninja'))
exe_ext=link_line.group(1) or ''
block=ninja.split('build CMakeFiles/lssim.dir/tools/lssim.c'+obj_ext+':',1)[1].split('\nbuild ',1)[0]
args=[]
for name in ['DEFINES','INCLUDES','FLAGS']:
    line=re.search(r'^  '+name+r' = (.*)$',block,re.M).group(1)
    args+=line.replace('\\"','"').split()
args+=['-I'+str(root/'components/lakeshark/apps/cell'),'-I'+str(root/'components/apps/tui')]
source=(root/'bench/tools/lssim.c').read_text()
source=source.replace('static const ls_app_t APPS[] = {','extern const ls_tui_screen_t ls_scr_cell;\nstatic const ls_app_t APPS[] = {')
# The router reserves screen zero for Home, including when testing edge Back.
source=source.replace('LS_APP_MAIN, &ls_scr_home, NULL, &ls_doc_home },',
                      'LS_APP_MAIN, &ls_scr_home, NULL, &ls_doc_home },\n'
                      ' {"cell","CELL WATCH","cell survey",LS_ICON_TOWER,TUI_CYAN,LS_APP_MAIN,&ls_scr_cell,NULL,&ls_doc_cell},',1)
source=source.replace('ls_tui_set_font_index(ls_tui_font_for_view(font, APPS[idx].screen->name, false));','ls_tui_set_font_index(getenv("CELL_HIGH")?font:ls_tui_font_for_view(font, APPS[idx].screen->name, false));')
source=source.replace('int rc = ls_app_register(&APPS[i]);','if(getenv("CELL_HIGH") && strcmp(APPS[i].id,"cell"))continue; int rc = ls_app_register(&APPS[i]);')
source=source.replace('void lssim_set_empty(bool on);','ls_scr_cell.enter();\n    void lssim_set_empty(bool on);')
(out/'lssim_cell.c').write_text(source)
stub=r'''
#include "cell_monitor.h"
#include "cell_iq.h"
#include "cell_report.h"
#include "cell_store.h"
#include "ls_gps.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
static cell_status_t survey;
static cell_iq_status_t iq;
static cell_lte_t cells[CELL_MAX_CELLS];
static unsigned cell_count;
/* CELL_LTE_SCAN=run|done|many seeds a gated B5 search: its occupancy trace, the
 * carriers, the cells with power and MIB, and the dongle clock. */
static void preview_state(void);
static void seed_book(const char *how);
static void seed_scan(const char *how){
    survey.lte=true;survey.band=0;survey.gated=true;
    survey.spectrum_count=96;
    for(int i=0;i<96;i++){
        int v=-86+(i*7%5)-2;
        if(i>=31&&i<65)v=-55+(i*3%5)-2;
        if(i>=69&&i<85)v=-62+(i*5%5)-2;
        survey.spectrum[i]=(int8_t)v;
        survey.reference[i]=CELL_MISSING;
        survey.mark[i]=(i>=31&&i<65)||(i>=69&&i<85)?1:0;
    }
    survey.plateaus=2;survey.candidates=2;survey.tunes=2;
    survey.floor=cell_floor(survey.spectrum,96);
    survey.ppm_known=true;survey.ppm=9.6f;survey.ppm_spread=.4f;survey.ppm_cells=3;
    if(!strcmp(how,"run")){
        survey.busy=true;survey.phase=CELL_PH_SYNC;survey.tune=1;survey.frequency=881500000;survey.scan_ms=14300;
        survey.lte_attempted=1;survey.lte_usable=1;survey.mark[48]|=2;survey.ppm_known=false;survey.ppm_cells=0;
        snprintf(survey.message,sizeof(survey.message),"LTE: matching repeated PSS and SSS");
        return;
    }
    survey.tune=2;survey.scan_ms=38200;survey.frequency=889000000;survey.lte_attempted=2;survey.lte_usable=2;
    survey.ppm_applied=true;survey.ppm_value=10;survey.mib_tried=3;survey.mib_done=2;
    survey.mark[48]|=6;survey.mark[77]|=6;
    snprintf(survey.message,sizeof(survey.message),"LTE pass (occupied carriers) done; no verdict");
    struct {uint32_t hz;uint16_t earfcn,pci;int16_t rsrp,sfn;uint8_t rb,ports,mib;} rows[]={
        {881500000,2525,301,-452,446,50,2,CELL_MIB_OK},{881500000,2525,302,-598,0,0,0,CELL_MIB_FAILED},
        {889000000,2600,17,-661,212,25,2,CELL_MIB_OK},{879000000,2500,88,-703,0,0,0,CELL_MIB_NONE},
        {886000000,2570,412,-501,18,75,4,CELL_MIB_OK},{874500000,2445,5,-540,0,0,0,CELL_MIB_FAILED},
        {892000000,2630,263,-648,901,6,1,CELL_MIB_OK},{870500000,2405,140,-725,0,0,0,CELL_MIB_NONE},
        {883500000,2545,77,-480,331,100,2,CELL_MIB_OK},{877000000,2480,190,-690,0,0,0,CELL_MIB_FAILED},
        {890500000,2615,350,-585,640,15,2,CELL_MIB_OK},{872000000,2430,33,-760,0,0,0,CELL_MIB_NONE},
        {886500000,2560,451,-512,77,50,2,CELL_MIB_OK},{878500000,2495,222,-670,0,0,0,CELL_MIB_FAILED},
    };
    unsigned n=!strcmp(how,"many")?14:3;
    for(unsigned i=0;i<n;i++){
        cells[i]=(cell_lte_t){.hz=rows[i].hz,.earfcn=rows[i].earfcn,.pci=rows[i].pci,.rsrp10=rows[i].rsrp,
            .sfn=rows[i].sfn,.n_rb=rows[i].rb,.ports=rows[i].ports,.mib=rows[i].mib,.sinr10=40};
        if(getenv("CELL_LR"))cells[i].rsrp10-=550;
    }
    cell_count=n;survey.last.hz=889000000;survey.last.pci=17;
}
/* CELL_SURVEY=<band index> seeds a complete survey pass: receiver noise as
 * the RTL reads it (25 kHz bins peak-held over the tune, about -63 dBFS and a
 * few dB of scatter) under the carriers of an Argentine 700/800 MHz site,
 * turned into columns, floor and carriers by the worker's own cell_columns.
 * CELL_COMPARED adds a baseline; CELL_OVERLOAD a pass that clipped at 785.5. */
static uint32_t lcg=12345;
static int scatter(int span){lcg=lcg*1103515245u+12345u;return (int)((lcg>>16)%(unsigned)span);}
static int synth(uint32_t hz){
    static const struct {uint32_t lo,hi;int level;} carrier[]={
        {758500000,767500000,-47},   /* Movistar B28 10 MHz */
        {768500000,777500000,-52},   /* Personal B28 10 MHz */
        {778750000,792250000,-41},   /* Claro B28 15 MHz */
        {869700000,878300000,-50},{881000000,889000000,-56},
    };
    int v=-63+scatter(5);
    if(!scatter(40))v+=2;
    for(unsigned k=0;k<sizeof(carrier)/sizeof(carrier[0]);k++)
        if(hz>=carrier[k].lo && hz<carrier[k].hi){int c=carrier[k].level-1+scatter(3);if(c>v)v=c;}
    return v;
}
static int8_t survey_bins[CELL_MAX_BINS];
static void seed_survey(unsigned b){
    survey.lte=false;survey.band=b;survey.manual_site=false;
    unsigned n=(cell_bands[b].high-cell_bands[b].low)/CELL_BIN;
    for(unsigned i=0;i<n;i++)survey_bins[i]=(int8_t)synth(cell_bands[b].low+i*CELL_BIN+CELL_BIN/2);
    survey.spectrum_count=96;
    cell_plateau_t pl[CELL_PLATEAU_MAX];
    survey.plateaus=cell_columns(survey_bins,n,cell_bands[b].low,CELL_BIN,survey.spectrum,survey.mark,96,pl,CELL_PLATEAU_MAX,&survey.floor);
    memset(survey.reference,CELL_MISSING,sizeof(survey.reference));
    bool compared=getenv("CELL_COMPARED")!=NULL && !getenv("CELL_OVERLOAD");
    for(unsigned c=0;c<96;c++)survey.reference[c]=compared?(int8_t)(survey.spectrum[c]-1-scatter(3)):CELL_MISSING;
    survey.compared=compared;survey.baseline=compared;survey.baseline_saved=compared;survey.quiet=true;
    survey.passes=4;survey.tunes=survey.tune=n/4;survey.elapsed_ms=91300;
    survey.frequency=cell_bands[b].low+(cell_bands[b].high-cell_bands[b].low)*2/3/CELL_RASTER_HZ*CELL_RASTER_HZ;
    survey.rows=0;
    for(unsigned i=0;i<n;i++){
        unsigned j=0;while(j<survey.rows && survey.row[j].power>=survey_bins[i])j++;
        if(j>=8)continue;
        if(survey.rows<8)survey.rows++;
        for(unsigned k=survey.rows-1;k>j;k--)survey.row[k]=survey.row[k-1];
        survey.row[j].hz=cell_bands[b].low+i*CELL_BIN;survey.row[j].power=survey_bins[i];
        survey.row[j].delta=compared?1:0;survey.row[j].flagged=false;
    }
    snprintf(survey.message,sizeof(survey.message),compared?"No persistent rise above threshold":"No baseline: LEARN captures three passes");
    if(getenv("CELL_OVERLOAD")){
        survey.overload=true;survey.overload_hz=785500000;survey.rails=61;survey.rail_samples=8192;
        snprintf(survey.message,sizeof(survey.message),"RTL overloaded at 786 MHz - lower gain");
    }
}
esp_err_t ls_imu_start(void){return 0;}
bool cell_performance_active(void){return getenv("CELL_HIGH")!=NULL;}
void cell_performance_reboot(bool x){printf("REBOOT %d\n",x);}
void cell_monitor_init(void){
    snprintf(survey.message,sizeof(survey.message),"Select band, then LEARN or START");
    survey.gated=true;survey.gain=CELL_GAIN;survey.floor=CELL_MISSING;
    if(getenv("CELL_GAIN_TENTHS"))survey.gain=atoi(getenv("CELL_GAIN_TENTHS"));
    if(getenv("CELL_LTE_HISTORY")){survey.lte=true;survey.band=0;cell_count=1;cells[0]=(cell_lte_t){.hz=881500000,.earfcn=2525,.pci=42,.sinr10=40,.rsrp10=CELL_NO_POWER};}
    if(getenv("CELL_BOOK") && !cell_store_counts(0).total)seed_book(getenv("CELL_BOOK"));
    static bool told;
    if(!getenv("CELL_BOOK") && !told){told=true;preview_state();if(survey.band_done)survey.search_at=cell_store_uptime();}      /* a search that found nothing */
    if(getenv("CELL_LTE_SCAN"))seed_scan(getenv("CELL_LTE_SCAN"));
    if(getenv("CELL_SURVEY"))seed_survey((unsigned)atoi(getenv("CELL_SURVEY")));
    /* CELL_MESSAGE: the worker's last word, e.g. "Sweep failed: busy; no comparison". */
    if(getenv("CELL_MESSAGE"))snprintf(survey.message,sizeof(survey.message),"%s",getenv("CELL_MESSAGE"));
}
unsigned cell_monitor_cells(cell_lte_t *out,unsigned max){unsigned n=cell_count<max?cell_count:max;memcpy(out,cells,n*sizeof(cells[0]));return n;}
void cell_monitor_set_full_scan(bool full){survey.gated=!full;}
bool cell_monitor_set_gain(int t){if(!cell_gain_valid(t))return false;survey.gain=t;return true;}
bool cell_monitor_clear_ppm(void){survey.ppm_known=false;return true;}
bool cell_monitor_request(int j,unsigned b,bool m){survey.band=b;survey.manual_site=m;survey.busy=j!=CELL_LOAD;survey.lte=j==CELL_LTE || j==CELL_LTE_ALL;survey.learning=j==CELL_LEARN;return true;}
void cell_monitor_stop(void){survey.busy=false;}
bool cell_monitor_receiver_closing(void){return false;}
const void *cell_monitor_gain_owner(void){static const char owner;return &owner;}
/* CELL_LR: the search is on the LR2021, its levels in dBm. */
int cell_monitor_receiver(void){return getenv("CELL_LR")?CELL_RX_LR:CELL_RX_RTL;}
unsigned cell_monitor_reach(void){return getenv("CELL_LR")?CELL_REACH_LR:CELL_REACH_RTL;}
void cell_lr_front(bool on){(void)on;}
void cell_monitor_wait_stopped(void){cell_monitor_stop();}
void cell_monitor_get(cell_status_t *s){*s=survey;s->lte_count=cell_count;if(survey.lte && getenv("CELL_LR")){s->lr=true;s->ppm_applied=false;s->ppm_value=0;}}
void cell_report_init(void){}
int cell_report_command(int n,char **args){(void)n;(void)args;return 0;}
bool cell_report_target(const char *s){return false;}
void cell_report_status(char *s,size_t n){snprintf(s,n,"LoRa: off");}
bool cell_iq_auto_begin(cell_plan_t plan,unsigned b,uint32_t h){iq.busy=true;iq.automatic=true;iq.active_hz=plan==CELL_PLAN_CHANNEL?h:763000000;iq.plan=plan;iq.band=b;
    iq.phase=CELL_IQ_DECODING_SIB1;iq.attempts=12;iq.complete=true;iq.stops=43;iq.at=11;iq.gain_db=68;iq.cells=3;iq.named=2;return true;}
bool cell_iq_hackrf_begin(uint32_t h,uint32_t r,uint32_t ms){iq.hz=h;iq.rate=r;iq.requested_ms=ms;iq.attempts=1;iq.decoded=1;iq.complete=true;iq.lte_found=true;iq.mib_found=true;iq.lte.pci=42;iq.mib.frames=2;iq.mib.n_rb=50;iq.sib1_checked=true;
    if(getenv("CELL_SIB1"))iq=(iq.sib1_found=true,iq.sib1.info=(lte_sib1_t){.plmns=2,.plmn={{310,410,3,false},{313,100,3,false}},.tac=4120,.cell_id=17946383,.barred=!strcmp(getenv("CELL_SIB1"),"barred")},iq);
    return true;}
/* What this bench hears: made-up cells of a made-up place, some of them a
 * few looks ago, one with its area changed and one stronger than the rest. */
static void hear(uint32_t hz,int pci,float level,int rb,int ports,uint32_t eci,unsigned tac,unsigned n,const lte_plmn_t *net,uint8_t by){
    cell_look_t l={.count=1};cell_seen_t *c=&l.cell[0];
    c->pci=pci;c->level_dbfs=level;c->sinr_db=3;
    if(rb){c->mib_read=c->mib_sure=true;c->mib.n_rb=rb;c->mib.antenna_ports=ports;}
    if(eci){c->sib1_read=true;c->sib1.info=(lte_sib1_t){.plmns=(uint8_t)n,.tac=(uint16_t)tac,.cell_id=eci};memcpy(c->sib1.info.plmn,net,n*sizeof(*net));}
    cell_store_look(hz,by,0,&l);if(!rb)cell_store_look(hz,by,0,&l);
}
static void preview_state(void)
{
    /* CELL_REGION=N: a profile other than the one the cells speak for. */
    if(getenv("CELL_REGION"))cell_store_set_region((unsigned)atoi(getenv("CELL_REGION")));
    cell_store_region_refresh();
    uint8_t row[32];const unsigned rows=cell_region_walk(cell_region(),cell_monitor_reach(),row);
    const char *is=getenv("CELL_STATE");const uint32_t whole=cell_rows_mask(row,rows);
    survey.band_plan=whole;
    if(is){survey.lte=true;survey.searched=true;survey.band_done=whole;survey.tunes=survey.tune=37;}
    if(is && !strcmp(is,"failed")){survey.band_missed=1u<<8|1u<<7;survey.band_done=whole&~survey.band_missed;}
    if(is && !strcmp(is,"half")){survey.searched=false;survey.stopped=true;survey.band_done=cell_rows_mask(row,4);}
    if(is && !strcmp(is,"run")){survey.searched=false;survey.busy=true;survey.phase=CELL_PH_SYNC;survey.tune=11;survey.band=5;survey.frequency=763000000;survey.band_done=cell_rows_mask(row,5);}
}
/* CELL_PAST=N: N earlier visits to this place, days apart, the levels as they
 * might have been; CELL_BEARINGS=N: that many bearings taken of one mast. */
void preview_bearing(double lat,double lon,uint32_t hz,int pci,float deg,float sigma);
static const int past_days[]={9,6,3,2,1,1};
static void past_clock(void){
    extern int64_t preview_past_s;const int n=getenv("CELL_PAST")?atoi(getenv("CELL_PAST")):0;
    for(int v=0;v<n && v<6;v++)preview_past_s+=past_days[v]*86400;
}
static void searched(uint8_t by){uint8_t row[32];cell_store_region_refresh();const unsigned n=cell_region_walk(cell_region(),by==CELL_BY_HACKRF?CELL_REACH_HACKRF:cell_monitor_reach(),row);for(unsigned b=0;b<n;b++)cell_store_searched(row[b],by);}
static void seed_past(uint8_t by,bool named){
    static const lte_plmn_t VZW[]={{311,480,3,false}},ATT[]={{310,410,3,false},{313,100,3,false}};
    extern int64_t preview_clock_us;
    const int n=getenv("CELL_PAST")?atoi(getenv("CELL_PAST")):0;
    for(int v=0;v<n && v<6;v++) {
        for(int k=0;k<3;k++,preview_clock_us+=60*1000000LL) {
            hear(751000000,140,-99-v%3*4,50,4,named?12929282:0,24680,1,VZW,by);
            hear(740000000,235,-97+v%2*3,50,2,named?17945872:0,4120,2,ATT,by);
            hear(740000000,95,-90-v%2,50,2,named?17945873:0,4120,2,ATT,by);
            hear(751000000,139,-104,50,4,0,0,0,NULL,by);
            hear(740000000,236,-109,50,2,0,0,0,NULL,by);
            hear(732500000,207,-114,25,4,0,0,0,NULL,by);
            hear(740000000,52,-121,0,0,0,0,0,NULL,by);
            hear(763000000,266,-100,50,2,named?17946029:0,4118,2,ATT,by);
            hear(763000000,166,-84-v%3*2,50,2,0,0,0,NULL,by);
            if(v%2)hear(886500000,140,-94,50,4,named?12929307:0,24680,1,VZW,by);
        }
        searched(by);
        preview_clock_us+=(past_days[v]*86400LL-180)*1000000LL;
    }
    if(n)survey.search_at=cell_store_uptime();
    if(getenv("CELL_BEARINGS")) {
        static const int from[][2]={{0,0},{900,-300},{-700,500}};
        ls_gps_state_t g;ls_gps_get(&g);
        const double east=1800,north=2400,shrink=cos(g.lat_deg*M_PI/180);
        for(int i=0;i<atoi(getenv("CELL_BEARINGS")) && i<3;i++) {
            const double x=from[i][0],y=from[i][1];double deg=atan2(east-x,north-y)*180/M_PI+(i&1?2:-1.5);
            preview_bearing(g.lat_deg+y/111195,g.lon_deg+x/111195/shrink,751000000,140,(float)(deg<0?deg+360:deg),4+i);
        }
    }
}
static void seed_book(const char *how){
    static const lte_plmn_t ATT[]={{310,410,3,false},{313,100,3,false}},VZW[]={{311,480,3,false}},
        USC[]={{311,580,3,false},{310,260,3,false},{311,588,3,false},{311,589,3,false}},TMO[]={{310,260,3,false}},ODD[]={{310,99,3,false}};
    bool rtl=!strcmp(how,"rtl");uint8_t by=rtl?getenv("CELL_LR")?CELL_BY_LR:CELL_BY_RTL:CELL_BY_HACKRF;
#define NET(x) rtl?0:x
    if(!strcmp(how,"followup")){
        extern int64_t preview_clock_us;
        const lte_plmn_t test[]={{901,98,2,false}};
        const char *stage=getenv("CELL_NAMES");
        survey.c6=stage && !strcmp(stage,"c6");
        by=survey.c6?CELL_BY_C6:CELL_BY_RTL;
        hear(2135800000u,73,-102,25,2,711,203,1,test,by);
        preview_clock_us+=1200*1000000LL;
        survey.search_at=cell_store_uptime();
        hear(2123700000u,47,-69,25,2,417,203,1,test,by);
        hear(2123700000u,47,-69,25,2,0,0,0,NULL,by);
        survey.lte=true;
        survey.lte_sure=2;
        survey.busy=stage && strcmp(stage,"weak");
        survey.searched=!survey.busy;
        if(survey.busy){
            survey.phase=CELL_PH_NAMES;survey.name_at=2;survey.name_total=5;
            survey.frequency=2123700000u;
        }else{
            survey.name_weak=1;survey.name_margin10=-16;
        }
        return;
    }
    if(!strcmp(how,"c6")){
        survey.c6=survey.lte=survey.searched=true;
        survey.search_at=cell_store_uptime();
        strcpy(survey.message,"C6 looks / simulated");
        hear(763000000,266,-98,50,2,0,0,0,NULL,CELL_BY_LR);
        hear(2150000000u,88,-200,50,2,51200771,9011,1,TMO,CELL_BY_C6);
        hear(1981200000u,112,-200,50,2,0,0,0,NULL,CELL_BY_C6);
        cell_look_t nr={.count=1};
        nr.cell[0]=(cell_seen_t){.pci=901,.nr_mib=322,.nr_sfn=726,.nr_scs=30,.level_dbfs=-200,.mib_sure=true};
        cell_store_look(2593350000u,CELL_BY_C6|CELL_BY_NR,0,&nr);
        return;
    }
    past_clock();
    if(strcmp(how,"sites"))seed_past(by,!rtl);
    hear(763000000,266,-98,50,2,NET(17946029),4118,2,ATT,by);
    hear(763000000,312,-107,50,2,NET(17946283),4120,2,ATT,by);
    hear(763000000,415,-117,50,2,0,0,0,NULL,by);
    hear(740000000,95,-101,50,2,NET(17945873),4120,2,ATT,by);
    hear(740000000,235,-96,50,2,NET(17945872),4120,2,ATT,by);
    hear(740000000,52,-121,0,0,0,0,0,NULL,by);
    hear(751000000,140,-91,50,4,NET(12929282),24680,1,VZW,by);
    hear(751000000,139,-110,50,4,0,0,0,NULL,by);
    hear(886500000,140,-93,50,2,NET(12929307),24680,1,VZW,by);
    hear(732500000,207,-104,25,4,NET(76876801),13570,4,USC,by);
    hear(732500000,380,-114,25,4,0,0,0,NULL,by);
    hear(732500000,33,-116,25,4,0,0,0,NULL,by);
    if(!rtl){hear(1972500000,88,-88,75,4,51200771,9011,1,TMO,by);hear(622000000,301,-79,50,2,51200001,9011,1,ODD,by);}
    /* A quarter of an hour of captures, a drive past the mast. */
    if(getenv("CELL_HISTORY"))for(int k=0;k<atoi(getenv("CELL_HISTORY"));k++) {
        static const signed char walk[]={0,2,1,-3,-1,4,6,3,8,5,1,-2,-6,-4,-9,-7,-3,-12,-8,-5,0,3,2,7};
        extern int64_t preview_clock_us;preview_clock_us+=(k%7==3?70:18)*1000000LL;
        hear(740000000,235,(float)(-101+walk[k%24]),50,2,NET(17945872),4120,2,ATT,by);
        if(k%3==0)hear(740000000,95,(float)(-104+walk[(k+9)%24]),50,2,NET(17945873),4120,2,ATT,by);
    }
    /* CELL_BOOK=sites: masts heard on several bands, some of them hours ago.
     * CELL_STATE=done|failed|half|run: what the search says of the bands. */
    if(!strcmp(how,"sites")) {
        extern int64_t preview_clock_us;static const struct{uint32_t hz;int pci,level,rb,ports;bool old;}W[]={
            {763000000,322,-67,50,2,true},{875500000,139,-123,50,4,true},{886500000,139,-117,50,4,true},
            {751000000,139,-99,50,4,false},{751000000,140,-88,50,4,false},{886500000,140,-96,50,4,false},{875500000,140,-104,50,4,false},
            {740000000,235,-101,50,2,false},{740000000,236,-112,50,2,false},{763000000,235,-108,50,2,false},{763000000,266,-105,50,2,false},
            {732500000,207,-113,25,4,false},{740000000,95,-109,50,2,false},{632000000,301,-118,50,2,false}};
        if(getenv("CELL_PAST")){preview_clock_us+=3600*1000000LL;seed_past(CELL_BY_LR,false);}
        for(int old=1;old>=0;old--){for(unsigned i=0;i<sizeof(W)/sizeof(W[0]);i++)if(W[i].old==old)hear(W[i].hz,W[i].pci,W[i].level,W[i].rb,W[i].ports,0,0,0,NULL,CELL_BY_LR);
            if(old)preview_clock_us+=4*3600*1000000LL;}
        /* CELL_MORE=N: so many of the other bands have a cell as well; 6 is all of them. */
        static const struct{uint32_t hz;int pci,level,rb;}M[]={{2145000000u,41,-104,100},{722500000,12,-111,25},{1972500000,89,-97,75},{2007500000,57,-109,50},{2355000000u,204,-113,50},{2600000000u,118,-101,100}};
        for(int i=0;getenv("CELL_MORE") && i<atoi(getenv("CELL_MORE")) && i<6;i++)for(int k=0;k<2;k++)hear(M[i].hz,M[i].pci+k,M[i].level-7*k,M[i].rb,4,0,0,0,NULL,CELL_BY_LR);
        survey.lte=true;survey.search_at=cell_store_uptime();survey.searched=true;by=CELL_BY_LR;
    }
    preview_state();
    if(getenv("CELL_PAST"))searched(by);
    if(!strcmp(how,"why"))hear(763000000,266,-97,50,2,17946029,4129,2,ATT,by);
}
void cell_iq_stop(void){iq.busy=false;}
void cell_iq_get_status(cell_iq_status_t *s){*s=iq;}
'''
(out/'cell_stub.c').write_text(stub)
(out/'cell_store_host.c').write_text('''#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir(path,mode) _mkdir(path)
#define fsync(fd) _commit(fd)
#endif
/* The store's clock runs ahead as cell_stub.c files a past. */
#include "esp_timer.h"
int64_t preview_clock_us,preview_past_s;
static int64_t preview_time(void){return esp_timer_get_time()+preview_clock_us;}
#define esp_timer_get_time preview_time
#include <time.h>
static time_t preview_unix(time_t *t){(void)t;return time(NULL)-preview_past_s+preview_clock_us/1000000;}
#define time(x) preview_unix(x)
#include "ls_gps.h"
static void preview_gps(ls_gps_state_t *g){ls_gps_get(g);g->last_fix_us+=preview_clock_us;}
#define ls_gps_get preview_gps
#include "%s"
void preview_bearing(double lat,double lon,uint32_t hz,int pci,float deg,float sigma){
    visits_revision++;
    if(bearings<CELL_BEARINGS)bearing[bearings++]=(cell_bearing_t){.lat=lat,.lon=lon,.hz=hz,.at=clock_s()-86400,.deg=deg,.sigma=sigma,.pci=(uint16_t)pci};}
''' % (root/'components/lakeshark/apps/cell/cell_store.c').as_posix())
cache = build/'CMakeCache.txt'
if cache.exists():
    compiler = re.search(r'^CMAKE_C_COMPILER:[^=]+=(.+)$', cache.read_text(), re.M)
    if not compiler:
        raise RuntimeError(f'{cache} has no configured CMAKE_C_COMPILER')
    gcc = compiler.group(1).strip()
    if not pathlib.Path(gcc).is_file():
        raise RuntimeError(f'Configured host C compiler is unavailable: {gcc}')
else:
    gcc = shutil.which('gcc')
    if not gcc:
        raise RuntimeError('Host gcc required when no CMake cache is available')
objects=[]
for src in [out/'lssim_cell.c',root/'components/apps/tui/screens/ext/scr_cell.c',root/'components/apps/tui/screens/ext/scr_cell_list.c',root/'components/apps/tui/screens/ext/cell_who.c',root/'components/apps/tui/screens/ext/cell_here.c',root/'components/apps/tui/screens/ext/cell_paper.c',root/'components/apps/tui/screens/ext/cell_paper_save.c',root/'components/lakeshark/apps/cell/cell_core.c',
            root/'components/lakeshark/apps/cell/cell_book.c',out/'cell_store_host.c',root/'app-sdk/lib/lap_visits.c',root/'app-sdk/lib/lap_cross.c',
            root/'components/lakeshark/apps/cell/lte_sib1.c',root/'components/lakeshark/apps/cell/lte_fft.c',root/'components/lakeshark/apps/cell/lte_code.c',out/'cell_stub.c']:
    obj=out/(src.stem+'.obj')
    subprocess.run([gcc,*args,'-c',str(src),'-o',str(obj)],check=True)
    objects.append(str(obj))
line=ninja[link_line.start():].split('\n',1)[0]
rule, inputs = line.split(': ', 1)[1].split(' ', 1)
old=inputs.split(' |',1)[0].split()
# lssim has the book and the band table for lap_cell_*; the preview's own are used
objects+=[str(build/o) for o in old if o!='CMakeFiles/lssim.dir/tools/lssim.c'+obj_ext
          and not re.search(r'(apps/cell/cell_(book|core)|app-sdk/lib/lap_(visits|cross)|ext/cell_\w+)\.c',o)]
# C++ audio dependencies make CMake select a C++ linker even though the
# replacement CELL sources above are C. Follow that choice for the same runtime.
linker = gcc
if rule.startswith('CXX_EXECUTABLE_LINKER_'):
    cxx = re.search(r'^CMAKE_CXX_COMPILER:[^=]+=(.+)$', cache.read_text(), re.M) if cache.exists() else None
    linker = cxx.group(1).strip() if cxx else shutil.which('g++')
    if not linker or not pathlib.Path(linker).is_file():
        raise RuntimeError('Configured host C++ linker is unavailable')
# the libraries lssim links, as the build file names them (lap3d joined in 2.18.0)
link_block=ninja[ninja.index(line):].split('\n\n',1)[0]
link=re.search(r'^\s*LINK_LIBRARIES = (.*)$',link_block,re.M)
libs=[str(build/w) if w.endswith('.a') else w
      for w in (link.group(1).split() if link else [])
      if w.endswith('.a') or w.startswith('-l')]
# and its link flags: the SDK contract wrappers need lssim's --wrap list
flags=re.search(r'^\s*LINK_FLAGS = (.*)$',link_block,re.M)
flags=flags.group(1).split() if flags else []
flags=['-Wl,-Map='+str(out/'lssim-cell.map') if f.startswith('-Wl,-Map=') else f for f in flags]
(out/'link.rsp').write_text('\n'.join('"'+x.replace('\\','/')+'"' for x in objects+libs)+'\n-lm\n')
# from the build directory: its link flags name files relative to it (link.d)
# Link to a fresh name and swap it in: on Windows the exe a render just ran can
# still be held for a moment, and ld cannot replace it in place.
fresh=out/('lssim-cell.%d.exe'%os.getpid())
subprocess.run([linker,*flags,'@'+str(out/'link.rsp'),'-o',str(fresh)],check=True,cwd=str(build))
for attempt in range(20):
    try:
        os.replace(fresh,out/'lssim-cell.exe');break
    except PermissionError:
        if attempt==19:raise
        time.sleep(.25)
