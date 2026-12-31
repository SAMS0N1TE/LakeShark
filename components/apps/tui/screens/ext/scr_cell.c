#include "../../ls_rf_panel.h"
#include "esp_attr.h"
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_desk_appbar.h"
#include "../../ls_app.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_freqs.h"
#include "../../ls_braille.h"
#include "../../ls_value.h"
#include "../../ls_action.h"
#include "cell_monitor.h"
#if CONFIG_LS_C6_SDR
#include "c6_sdr.h"
#endif
#include "cell_lr.h"
#include "cell_report.h"
#include "cell_performance.h"
#include "cell_iq.h"
#include "cell_store.h"
#include "cell_paper_save.h"
#include "scr_cell_list.h"
#include "ls_mesh.h"
#include "ls_gps.h"
#include "../../ls_theme.h"
#include "../../ls_tui.h"
#include "ls_sdcard.h"
#include <stdio.h>
#include <ctype.h>
#include <math.h>
#include <string.h>
#include "esp_timer.h"
#include "ls_textpack.h"

#include "../../ls_radio_panel.h"
#include "../../ls_motion.h"
#include "../../ls_map.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"
#include "../../ls_key_face.h"

static unsigned band;
static int focus=-1,slot;
EXT_RAM_BSS_ATTR static cell_status_t status;
static bool opened, paper_place;
static char mode_hint[128];
static bool manual_site;
static char report_peers[LS_MESH_MAX_PEERS][17];
static uint32_t hrf_frequency=739000000,hrf_rate=8000000,hrf_ms=80;
/* What a search covers: the RTL-SDR one band or all of them, HIGH RATE its
   walk (cell_plan_t). */
static bool search_all=true;
static cell_plan_t hrf_plan;
static bool survey_view;        /* the RTL-SDR's power survey instead of the list of cells */
static char control_message[80];
/* A pass that failed on a receiver another app has: who, and a key to
   RADIOS, where that app's STOP is (scr_radios.c). */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) __attribute__((weak));
void ls_radios_open(void) __attribute__((weak));
static tui_rect radios_key;
static const uint32_t hrf_rates[]={8000000,10000000,19200000,20000000};
static void hrf_choose_frequency(int i){if(i>=0 && i<CELL_HRF_CHANNELS)hrf_frequency=cell_hrf_centers[i];}
/* "B13 / EARFCN 5230" for a frequency on the band table, "B2/B25" when it is
 * between two raster points. HIGH RATE has no survey window to go by, so an
 * overlap shows both bands: 763.0 is B14 in the US and B28 in Argentina. */
static void band_label(uint32_t hz,char *out,size_t n)
{
    if(!cell_band_label(hz,-1,out,n))LS_SNPUTS(t_scr_cell_outside_the_lte_bands, out, n, "outside the LTE bands");
}
static void hrf_choose_rate(int i){if(i>=0 && i<4)hrf_rate=hrf_rates[i];}
static void hrf_choose_duration(int i){if(i>=0 && i<3)hrf_ms=i==0?30:i==1?80:100;}
static void performance_choose(int i){if(i==1)cell_performance_reboot(!cell_performance_active());}
static void performance_picker(void)
{
    ls_picker_open(cell_performance_active()?"RETURN TO NORMAL OS?":"HIGH RATE / RESTART REQUIRED",performance_choose);
    ls_picker_add("Stay here","Cancel");
    ls_picker_add(cell_performance_active()?"Restart normal OS":"Restart into HackRF",cell_performance_active()?"Return to survey":"GPS + IMU evidence");
    ls_picker_kind(0,LS_PICK_DO,false);ls_picker_kind(1,LS_PICK_DO,false);
}
static void report_choose(int i)
{
    if(i<0 || i>LS_MESH_MAX_PEERS)return;
    bool saved=cell_report_target(i?report_peers[i-1]:"");
    snprintf(control_message,sizeof(control_message),saved?"Report selection saved":"Report changed in RAM; SD save failed");
}
/* What a picker of bands lists: the region's rows the receiver reaches, in its
 * order, then for the power survey the others too, since a saved baseline may
 * belong to any of them. */
static uint8_t pick_row[32];
static int picker_columns;
static unsigned pick_rows(unsigned reach,bool every)
{
    unsigned n=0;
    const uint32_t mine=cell_region_rows(cell_region());
    uint8_t first[32];
    const unsigned walk=cell_region_walk(cell_region(),reach,first);
    const uint32_t wide=cell_rows_mask(first,walk);
    for(unsigned i=0;i<walk;i++)pick_row[n++]=first[i];
    for(int pass=0;pass<(every?2:1);pass++)for(unsigned b=0;b<cell_band_total;b++)
        if((cell_row_reach(b)&reach) && !(wide>>b&1) && (mine>>b&1)==!pass)pick_row[n++]=(uint8_t)b;
    return n;
}
static void pick_add(unsigned n)
{
    char text[48];unsigned first,last;
    for(unsigned i=0;i<n;i++) {
        const cell_band_t *b=&cell_bands[pick_row[i]];
        cell_band_earfcns(pick_row[i],&first,&last);
        LS_SNPRINTF(t_scr_cell_0f_0f_mhz_earfcn, text,sizeof(text),"%.0f-%.0f MHz EARFCN %u-%u",b->low/1e6,b->high/1e6,first,last);
        /* The two frames and the picker margins take eight columns.
           Keep both channel numbers when the 540-pixel grid has only 49. */
        if(!ls_tui_is_square() && (int)(strlen(text)+strlen(b->name))+8>picker_columns)snprintf(text,sizeof(text),"%.0f-%.0f MHz CH %u-%u",b->low/1e6,b->high/1e6,first,last);
        ls_picker_add(b->name,text);
        ls_picker_group(b->low < 1000000000u ? "< 1 GHz" :
                        b->low < 2200000000u ? "1-2.2 GHz" : "2.2+ GHz");
    }
}
static unsigned pick_n;
static void choose(int i) {if(i>=0 && (unsigned)i<pick_n) band=pick_row[i];}
/* What a search is on, or would be. */
static bool on_lr(void){return status.busy && status.lte?status.lr:cell_monitor_receiver()==CELL_RX_LR;}
static const char *radio_name(void){return status.c6?"C6":on_lr()?"LR2021":"RTL-SDR";}
static void hint(void)
{
    /* Live detail; the keys are in [?] (ls_doc_cell). */
    if(!survey_view || cell_performance_active()){cell_list_line(mode_hint,sizeof(mode_hint));return;}
    int n=snprintf(mode_hint,sizeof(mode_hint),"PASSES %u",status.passes);
    if(status.floor!=CELL_MISSING)n+=snprintf(mode_hint+n,sizeof(mode_hint)-(size_t)n,"  FLOOR %d dB%s",status.floor,status.lr?"m":"FS");
    if(status.rows)n+=snprintf(mode_hint+n,sizeof(mode_hint)-(size_t)n,"  PEAK %.3f MHz %d dBFS",status.row[0].hz/1e6,status.row[0].power);
    if(status.compared)snprintf(mode_hint+n,sizeof(mode_hint)-(size_t)n,"  CHANGES %u",status.changed);
}
static void enter(void) {paper_place=false;opened=true;cell_lr_front(true);cell_list_enter();hint();cell_monitor_init();ls_tui_radio_want(NULL);ls_gps_start();ls_imu_start();}
static void leave(void) {
#if LS_TUI_HAS_COMPACT
    ls_dab_close();
#endif
    opened=false;
    ls_opt_close();
    cell_iq_stop();
    cell_monitor_stop();
    cell_lr_front(false);
}
static bool request(int cmd)
{
    if(!opened || cell_monitor_receiver_closing()) return false;
    control_message[0]=0;
    /* Indoors, or before the first fix, START used to answer "GPS NO FIX:
       wait or select SITE: LOCAL" and do nothing - in the field a press that
       does nothing. A survey with no fix is a survey of this spot, so it
       becomes one, and says so; SITE in OPTIONS puts GPS back. */
    if((cmd==CELL_WATCH || cmd==CELL_LEARN) && !manual_site) {
        static EXT_RAM_BSS_ATTR ls_gps_state_t gps;
        ls_gps_get(&gps);
        if(!cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop)) {
            manual_site=true;
            snprintf(control_message,sizeof(control_message),"%s","No GPS fix: surveying this spot as LOCAL");
        }
    }
    if(cmd!=CELL_LOAD) ls_tui_radio_want(NULL);
    return cell_monitor_request(cmd,band,manual_site);
}
static void view_choose(int i)
{
    if(i==0)ls_tui_set_daylight(!ls_tui_daylight());
    if(i==1){ls_tui_set_font_index(ls_tui_font_index()==2?0:2);ls_tui_screen_request_regrid();}
    if(i==2)ls_tui_set_crisp_text(!ls_tui_crisp_text());
}
static void action(int i);
/* OPTIONS. The survey's: which band, where the site is, where reports go.
   HIGH RATE's: the capture plan, as rows that show what is set. Neither
   changes under a running capture. */
static const char *o_cell_busy(const ls_opt_t *o)
{
    (void)o;
    cell_monitor_get(&status);
    return status.busy ? "Stop the survey first" : NULL;
}
/* SAVE TO FREQS: the carrier the survey is on, as LTE, into mine.csv. */
static void o_freqs(const ls_opt_t *o)
{
    (void)o;
    cell_monitor_get(&status);
    ls_freqs_offer(status.frequency, "LTE", NULL, "cell", control_message, sizeof(control_message));
}
static void o_freqs_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    cell_monitor_get(&status);
    if (status.frequency) snprintf(out, n, "%.3f MHz", status.frequency / 1e6);
    else snprintf(out, n, "nothing tuned");
}
static const char *o_freqs_why(const ls_opt_t *o)
{
    (void)o;
    cell_monitor_get(&status);
    return status.frequency ? NULL : "Run a pass first";
}
static void o_band(const ls_opt_t *o) { (void)o; action(1); }
static void all_text(char *out,size_t n)
{
    if(cell_region()==CELL_REGION_ALL)snprintf(out,n,"all bands");
    else snprintf(out,n,"%s bands",cell_region_name(cell_region()));
}
static void o_band_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    if(search_all && !survey_view)all_text(out,n);
    else snprintf(out,n,"%s",cell_bands[band].name);
}
static const char *const SITE[]={"GPS","LOCAL"};
static int o_site(const ls_opt_t *o){(void)o;return manual_site;}
static void o_set_site(const ls_opt_t *o,int v){(void)o;manual_site=v!=0;}
static void o_report(const ls_opt_t *o){(void)o;action(6);}
static void o_report_show(const ls_opt_t *o,char *out,size_t n){(void)o;cell_report_status(out,n);}
static void history_choose(int i){(void)i;}
static void o_history(const ls_opt_t *o)
{
    (void)o;
    static EXT_RAM_BSS_ATTR char lines[8][32],details[8][32],record[512];
    unsigned count=0,next=0;
    FILE *f=ls_sdcard_mounted()?fopen("/sdcard/cell/lte.jsonl","rb"):NULL;
    if(f) {
        if(fseek(f,0,SEEK_END)==0) {
            long size=ftell(f);
            if(size>16384) {fseek(f,size-16384,SEEK_SET);fgets(record,sizeof(record),f);}
            else rewind(f);
            while(fgets(record,sizeof(record),f)) {
                if(!strstr(record,"\"kind\":\"LTE_CELL\""))continue;
                char *hz=strstr(record,"\"hz\":"),*pci=strstr(record,"\"pci\":"),*over=strstr(record,"\"sinr_db\":");
                unsigned long frequency;int id;float db;
                if(!hz || !pci || !over || sscanf(hz+5,"%lu",&frequency)!=1 ||
                   sscanf(pci+6,"%d",&id)!=1 || sscanf(over+10,"%f",&db)!=1)continue;
                snprintf(lines[next],sizeof(lines[next]),"%.3f MHz / PCI %d",frequency/1e6,id);
                LS_SNPRINTF(t_scr_cell_d_repeats_saved_on, details[next],sizeof(details[next]),"%+.0f dB over the rest",(double)db);
                next=(next+1)%8;if(count<8)count++;
            }
        }
        fclose(f);
    }
    ls_picker_open(LS_TEXT(t_scr_cell_recent_sd_lte_pci, "RECENT SD LTE / PCI ONLY"),history_choose);
    if(!count)ls_picker_add(LS_TEXT(t_scr_cell_no_saved_lte_observations, "No saved LTE observations"),ls_sdcard_mounted()?"No recent sync records":"SD missing");
    for(unsigned i=0;i<count;i++) {unsigned index=(next+7-i)%8;ls_picker_add(lines[index],details[index]);}
}
static const char *const SCAN[]={"GATED","FULL"};
static int o_scan(const ls_opt_t *o){(void)o;cell_status_t s;cell_monitor_get(&s);return !s.gated;}
static void o_set_scan(const ls_opt_t *o,int v){(void)o;cell_monitor_set_full_scan(v!=0);}
/* The names follow cell_gains, and a baseline is only compared at the gain it
   was learned at, which the row says when it is not the usual one. */
static const char *const GAIN[CELL_GAINS]={"7.7 dB","14.4 dB","19.7 dB","25.4 dB","29.7 dB","37.2 dB"};
static int o_gain(const ls_opt_t *o)
{
    (void)o;cell_status_t s;cell_monitor_get(&s);
    for(int i=0;i<CELL_GAINS;i++)if(cell_gains[i]==s.gain)return i;
    return -1;
}
static void o_set_gain(const ls_opt_t *o,int v){(void)o;if(v>=0 && v<CELL_GAINS)cell_monitor_set_gain(cell_gains[v]);}
static const char *o_rtl_why(const ls_opt_t *o)
{return cell_monitor_receiver()==CELL_RX_LR?"RTL-SDR only":o_cell_busy(o);}
static void o_gain_show(const ls_opt_t *o,char *out,size_t n)
{
    int i=o_gain(o);
    if(i<0)snprintf(out,n,"?");
    else if(cell_gains[i]==CELL_GAIN)snprintf(out,n,"%s",GAIN[i]);
    else LS_SNPRINTF(t_scr_cell_s_learn_at_this_gain, out,n,"%s / LEARN at this gain",GAIN[i]);
}
static void o_ppm(const ls_opt_t *o){(void)o;cell_monitor_clear_ppm();}
static void o_ppm_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    cell_status_t s;cell_monitor_get(&s);
    if(!s.ppm_known)snprintf(out,n,"unknown");
    else snprintf(out,n,"%+.1f/%+d",(double)s.ppm,s.ppm_value);
}
static void o_drive(const ls_opt_t *o){(void)o;ls_app_open_id("wardrive");}
static void o_reads(const ls_opt_t *o){(void)o;survey_view=false;cell_list_reads_set(true);}
static const char *const ORDER[]={"newest","strongest","channel"};
static int o_order(const ls_opt_t *o){(void)o;return cell_list_order();}
static void o_set_order(const ls_opt_t *o,int v){(void)o;cell_list_set_order(v);}
static void o_checked(const ls_opt_t *o){(void)o;cell_store_seen(0,0);}
static void o_checked_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%u",cell_store_counts(0).why);}
/* REGION: which bands a search takes, and what an overlap is called. */
static const char *REGION[CELL_REGIONS];
static int o_region(const ls_opt_t *o)
{
    (void)o;
    for(unsigned r=0;r<CELL_REGIONS;r++)REGION[r]=cell_region_name(r);
    return (int)cell_store_region();
}
static void o_set_region(const ls_opt_t *o,int v)
{
    (void)o;
    if(v<0 || v>=CELL_REGIONS)return;
    cell_store_set_region((unsigned)v);
    /* A single band from the previous profile may no longer be in the
       picker. SEARCH must agree with the new selection. */
    if(!(cell_region_rows(cell_region())>>band&1)) {
        uint8_t rows[32];
        if(cell_region_walk(cell_region(),CELL_REACH_RTL,rows))band=rows[0];
        search_all=true;
        if(hrf_plan==CELL_PLAN_BAND)hrf_plan=CELL_PLAN_ALL;
    }
}
static void o_region_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    snprintf(out,n,"%s",cell_region_name(cell_store_region()));
}
static void clear_choose(int i){if(i==1)cell_store_clear();}
static void o_clear(const ls_opt_t *o)
{
    (void)o;
    ls_picker_open("CLEAR ALL CELLS?",clear_choose);
    ls_picker_add("Keep them","Cancel");
    ls_picker_add("Clear the list",LS_TEXT(t_scr_cell_clear_also_sd, "The saved list too"));
    ls_picker_kind(0,LS_PICK_DO,false);ls_picker_kind(1,LS_PICK_ERASE,false);
}
static void o_clear_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%u cells",cell_store_counts(0).total);}
/* SURVEY REPORT: this visit as a file to hand on, a text and the same as a
   table. Where it was goes in only when switched on, and is off after a start. */
static uint8_t paper_by(void)
{return cell_performance_active()?CELL_BY_HACKRF:cell_monitor_receiver()==CELL_RX_LR?CELL_BY_LR:CELL_BY_RTL;}
static void o_paper(const ls_opt_t *o){(void)o;cell_paper_start(paper_by(),paper_place);}
static void o_paper_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,ls_sdcard_mounted()?"to SD":"SD missing");}

static int o_place(const ls_opt_t *o){(void)o;return paper_place;}
static void o_set_place(const ls_opt_t *o,int v){(void)o;paper_place=v!=0;}
static void o_report_test(const ls_opt_t *o)
{
    (void)o;
    char *args[]={"cellreport","test"};cell_report_command(2,args);
    cell_report_status(control_message,sizeof(control_message));
}
/* What left the eleven-key bar: each row runs the action its key ran. */
static void o_act(const ls_opt_t *o){action(o->arg);}
static const char *o_lte_why(const ls_opt_t *o){(void)o;cell_monitor_get(&status);return status.busy?"Stop the survey first":status.lte?NULL:NULL;}
static void o_lte_show(const ls_opt_t *o,char *out,size_t n){(void)o;cell_monitor_get(&status);snprintf(out,n,"%s",status.lte?"searched":"run one");}
static void o_load_show(const ls_opt_t *o,char *out,size_t n){(void)o;cell_monitor_get(&status);snprintf(out,n,"%s",status.baseline?(status.baseline_saved?"on SD":"in RAM"):"none");}
static void o_radio_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%s",ls_rsel_button(LS_RSEL_CELL).value);}
#if CONFIG_LS_C6_SDR
static void c6_choose(int i)
{
    static const uint32_t hz[]={0,0,0,1981200000u,1992500000u,2150000000u};
    if(!opened || i<1 || i>5)return;
    control_message[0]=0;
    ls_tui_radio_want(NULL);
    survey_view=false;
    if(!cell_monitor_c6_foreground(i==2,hz[i]))snprintf(control_message,sizeof(control_message),"C6 search unavailable");
}
static void c6_pick(const ls_opt_t *o)
{
    (void)o;
    ls_picker_open("C6 / WI-FI + BT PAUSE",c6_choose);
    ls_picker_add("CANCEL","Keep listening");ls_picker_kind(0,LS_PICK_DO,false);
    ls_picker_add("LTE / HIGH BANDS","Remote ID and network pause");
    ls_picker_add("5G NR / SS BLOCKS","Remote ID and network pause");
    ls_picker_add("LTE / 1981.2 MHz","One channel / Remote ID pauses");
    ls_picker_add("LTE / 1992.5 MHz","One channel / Remote ID pauses");
    ls_picker_add("LTE / 2150 MHz","One channel / Remote ID pauses");
}
static void c6_picked(int row)
{
    if (!row && !o_cell_busy(NULL)) c6_pick(NULL);
}
#endif
static const ls_opt_t OPT_CELL[]={
    {.label="BAND",.kind=LS_OPT_ACTION, .mark = LS_OPT_SETS,.act=o_band,.show=o_band_show,.why_not=o_cell_busy},
    {.label="REGION",.kind=LS_OPT_CYCLE,.names=REGION,.n=CELL_REGIONS,.get=o_region,.set=o_set_region,.show=o_region_show,.why_not=o_cell_busy},
    {.label="CELL SEARCH",.kind=LS_OPT_ACTION,.arg=7,.act=o_act,.show=o_lte_show,.leaves=true,.why_not=o_lte_why},
    {.label="LTE SCAN",.kind=LS_OPT_CYCLE,.names=SCAN, .n = 2,.get=o_scan,.set=o_set_scan,.why_not=o_cell_busy},
    {.label="RADIO",.kind=LS_OPT_ACTION, .mark = LS_OPT_SETS,.arg=9,.act=o_act,.show=o_radio_show,.leaves=true},
    {.label="RTL GAIN",.kind=LS_OPT_CYCLE,.names=GAIN,.n=CELL_GAINS,.get=o_gain,.set=o_set_gain,.show=o_gain_show,.why_not=o_rtl_why},
    {.label="SITE",.kind=LS_OPT_CYCLE,.names=SITE, .n = 2,.get=o_site,.set=o_set_site,.why_not=o_cell_busy},
    {.label="LIST ORDER",.kind=LS_OPT_CYCLE,.names=ORDER,.n=3,.get=o_order,.set=o_set_order},
#if CONFIG_LS_C6_SDR
    {.label="C6 HIGH BANDS",.kind=LS_OPT_ACTION, .mark = LS_OPT_OPENS,.act=c6_pick,.leaves=true,.why_not=o_cell_busy},
#endif
    {.label="HIGH RATE",.kind=LS_OPT_ACTION,.arg=8,.act=o_act,.leaves=true,.why_not=o_cell_busy},
    {.label="WHAT EACH RADIO READS",.kind=LS_OPT_ACTION, .mark = LS_OPT_OPENS,.act=o_reads,.leaves=true},
    {.label="CHECK ALL",.kind=LS_OPT_ACTION,.act=o_checked,.show=o_checked_show},
    {.label="CLEAR CELLS",.kind=LS_OPT_ACTION, .mark = LS_OPT_ERASES,.act=o_clear,.show=o_clear_show,.why_not=o_cell_busy},
    {.label="LOAD BASELINE",.kind=LS_OPT_ACTION,.arg=3,.act=o_act,.show=o_load_show,.why_not=o_cell_busy},
    {.label="DONGLE PPM",.kind=LS_OPT_ACTION, .mark = LS_OPT_SETS,.act=o_ppm,.show=o_ppm_show,.why_not=o_rtl_why},
    {.label="LOG IN WARDRIVE",.kind=LS_OPT_ACTION,.act=o_drive,.leaves=true,.why_not=o_cell_busy},
    {.label="SURVEY REPORT",.kind=LS_OPT_ACTION,.act=o_paper,.show=o_paper_show,.leaves=true},
    {.label="PLACE IN REPORT",.kind=LS_OPT_TOGGLE,.get=o_place,.set=o_set_place},
    {.label="LORA REPORTS",.kind=LS_OPT_ACTION, .mark = LS_OPT_SETS,.act=o_report,.show=o_report_show},
    {.label="RECENT SD LTE",.kind=LS_OPT_ACTION, .mark = LS_OPT_OPENS,.act=o_history},
    {.label="REPORT TEST / HEALTH",.kind=LS_OPT_ACTION,.act=o_report_test,.show=o_report_show},
    {.label="SAVE TO FREQS",.kind=LS_OPT_ACTION,.act=o_freqs,.show=o_freqs_show,.why_not=o_freqs_why},
};
static const ls_opt_ctx_t CTX_CELL={.name="CELL",.job=LS_RSEL_CELL,.radio=LS_RSEL_NONE,LS_OPT_ROWS(OPT_CELL),.tag="RTL-SDR"};
static ls_btn_t options_button(void)
{ls_btn_t b=ls_opt_button(&CTX_CELL);if(!survey_view)b.value=radio_name();return b;}

/* The capture and GPS snapshots this screen reads are static and in PSRAM:
   on the TUI's 6 KB internal stack they leave a HIGH RATE redraw too little
   room. Only the TUI task draws, so one copy each is enough. */
static const char *o_hrf_busy(const ls_opt_t *o)
{
    (void)o;
    static EXT_RAM_BSS_ATTR cell_iq_status_t iq;cell_iq_get_status(&iq);
    return iq.busy?"Stop the capture first":NULL;
}
static void where_open(void);
static void where_text(char *out,size_t n)
{
    char all[24];all_text(all,sizeof(all));
    if(cell_performance_active()) {
        if(hrf_plan==CELL_PLAN_CHANNEL)snprintf(out,n,"%.3f",hrf_frequency/1e6);
        else snprintf(out,n,"%s",hrf_plan==CELL_PLAN_ALL?all:hrf_plan==CELL_PLAN_PRESETS?"9 presets":cell_bands[band].name);
    } else snprintf(out,n,"%s",search_all?all:cell_bands[band].name);
}
static void o_plan(const ls_opt_t *o){(void)o;where_open();}
static void o_plan_show(const ls_opt_t *o,char *out,size_t n){(void)o;where_text(out,n);}
static const char *const HRF_CH[CELL_HRF_CHANNELS]={"739.000 MHz","751.000 MHz","881.500 MHz","1981.250 MHz","1992.500 MHz","2150.000 MHz",
    "763.000 MHz","773.000 MHz","785.500 MHz"};
static int o_hrf_ch(const ls_opt_t *o){(void)o;for(int i=0;i<CELL_HRF_CHANNELS;i++)if(cell_hrf_centers[i]==hrf_frequency)return i;return -1;}
static void o_set_hrf_ch(const ls_opt_t *o,int v){(void)o;hrf_choose_frequency(v);}
static void o_hrf_ch_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    char label[32];band_label(hrf_frequency,label,sizeof(label));
    snprintf(out,n,"%.3f MHz / %s",hrf_frequency/1e6,label);
}
static const char *const RATE[]={"8.0 MS/s","10.0 MS/s","19.2 MS/s","20.0 MS/s"};
static int o_rate(const ls_opt_t *o){(void)o;for(int i=0;i<4;i++)if(hrf_rates[i]==hrf_rate)return i;return 0;}
static void o_set_rate(const ls_opt_t *o,int v){(void)o;hrf_choose_rate(v);}
static const char *const LENGTH[]={"30 ms","80 ms","100 ms"};
static int o_length(const ls_opt_t *o){(void)o;return hrf_ms==30?0:hrf_ms==80?1:2;}
static void o_set_length(const ls_opt_t *o,int v){(void)o;hrf_choose_duration(v);}
static void o_rate_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%.1f MS/s%s",hrf_rate/1e6,hrf_rate==8000000?"":" EXPERIMENTAL");}
static const ls_opt_t OPT_HRF[]={
    {.label="SEARCH WHERE",.kind=LS_OPT_ACTION, .mark = LS_OPT_SETS,.act=o_plan,.show=o_plan_show,.why_not=o_hrf_busy},
    {.label="REGION",.kind=LS_OPT_CYCLE,.names=REGION,.n=CELL_REGIONS,.get=o_region,.set=o_set_region,.show=o_region_show,.why_not=o_hrf_busy},
    {.label="ONCE: CHANNEL",.kind=LS_OPT_CYCLE,.names=HRF_CH,.n=CELL_HRF_CHANNELS,.get=o_hrf_ch,.set=o_set_hrf_ch,.show=o_hrf_ch_show,.why_not=o_hrf_busy},
    {.label="ONCE: SAMPLE RATE",.kind=LS_OPT_CYCLE,.names=RATE,.n=4,.get=o_rate,.set=o_set_rate,.show=o_rate_show,.why_not=o_hrf_busy},
    {.label="ONCE: LENGTH",.kind=LS_OPT_CYCLE,.names=LENGTH,.n=3,.get=o_length,.set=o_set_length,.why_not=o_hrf_busy},
    {.label="LIST ORDER",.kind=LS_OPT_CYCLE,.names=ORDER,.n=3,.get=o_order,.set=o_set_order},
    {.label="DISPLAY",.kind=LS_OPT_ACTION, .mark = LS_OPT_OPENS,.arg=3,.act=o_act,.leaves=true},
    {.label="SURVEY REPORT",.kind=LS_OPT_ACTION,.act=o_paper,.show=o_paper_show,.leaves=true},
    {.label="WHAT EACH RADIO READS",.kind=LS_OPT_ACTION, .mark = LS_OPT_OPENS,.act=o_reads,.leaves=true},
    {.label="CHECK ALL",.kind=LS_OPT_ACTION,.act=o_checked,.show=o_checked_show},
    {.label="CLEAR CELLS",.kind=LS_OPT_ACTION, .mark = LS_OPT_ERASES,.act=o_clear,.show=o_clear_show,.why_not=o_hrf_busy},
    {.label="PLACE IN REPORT",.kind=LS_OPT_TOGGLE,.get=o_place,.set=o_set_place},
    {.label="EXIT TO NORMAL OS",.kind=LS_OPT_ACTION,.arg=5,.act=o_act,.leaves=true,.why_not=o_hrf_busy},
};
static const ls_opt_ctx_t CTX_HRF={.name="HIGH RATE",.job=-1,.radio=LS_RSEL_SDR_HACKRF,LS_OPT_ROWS(OPT_HRF),.tag="CAPTURE"};

/* Where to search: all bands, one band, and for HIGH RATE its presets or one
   channel, which keep the raw samples on SD. */
static void where_choose(int i)
{
    const bool high=cell_performance_active();
    const int bands=(int)pick_n;
    if(i<0)return;
    if(i==0){search_all=true;hrf_plan=CELL_PLAN_ALL;return;}
    if(i<=bands){band=pick_row[i-1];search_all=false;hrf_plan=CELL_PLAN_BAND;return;}
    if(!high)return;
    if(i==bands+1){hrf_plan=CELL_PLAN_PRESETS;return;}
    hrf_plan=CELL_PLAN_CHANNEL;hrf_choose_frequency(i-bands-2);
}
static void where_open(void)
{
    const bool high=cell_performance_active();
    const unsigned bands=pick_n=pick_rows(high?CELL_REACH_HACKRF:cell_monitor_reach(),false);
    char text[48],label[32];
    unsigned at=0;uint32_t low=UINT32_MAX,top=0;
    for(unsigned i=0;i<bands;i++) {
        const cell_band_t *b=&cell_bands[pick_row[i]];
        if(pick_row[i]==band)at=i;
        if(b->low<low)low=b->low;
        if(b->high>top)top=b->high;
    }
    ls_picker_open("SEARCH WHERE",where_choose);
    all_text(label,sizeof(label));label[0]=(char)toupper((unsigned char)label[0]);
    snprintf(text,sizeof(text),"%.0f to %.0f MHz",low/1e6,top/1e6);
    ls_picker_add(label,text);
    ls_picker_group("REGION");
    pick_add(bands);
    if(high) {
        ls_picker_add("9 presets",LS_TEXT(t_scr_cell_raw_samples_on_sd, "raw samples on SD"));
        ls_picker_group("PRESETS");
        for(int n=0;n<CELL_HRF_CHANNELS;n++) {
            snprintf(text,sizeof(text),"%.3f MHz",cell_hrf_centers[n]/1e6);
            band_label(cell_hrf_centers[n],label,sizeof(label));ls_picker_add(text,label);
            ls_picker_group("CHANNELS");
        }
    }
    int selected = search_all ? 0 : (int)at+1;
    if (high) {
        selected = hrf_plan==CELL_PLAN_ALL ? 0 : hrf_plan==CELL_PLAN_BAND ? (int)at+1 : (int)bands+1;
        if (hrf_plan==CELL_PLAN_CHANNEL) selected += 1 + o_hrf_ch(NULL);
    }
    ls_picker_select(selected);
}
static void action(int i)
{
    if(cell_performance_active()) {
        static EXT_RAM_BSS_ATTR cell_iq_status_t iq;cell_iq_get_status(&iq);
        if(i==0 && iq.busy){cell_iq_stop();return;}
        if(i==3){ls_picker_open("DISPLAY",view_choose);ls_picker_add(ls_tui_daylight()?"Dark theme":"Light theme","Change now");ls_picker_add(ls_tui_font_index()==2?"Compact text":"Large text",LS_TEXT(t_scr_cell_change_text_touch_targets, "Change text + touch targets"));ls_picker_add(ls_tui_crisp_text()?"Smooth text":"Crisp text",LS_TEXT(t_scr_cell_change_edge_rendering, "Change edge rendering"));return;}
        if(iq.busy)return;
        control_message[0]=0;
        if(i==0){if(!cell_iq_auto_begin(hrf_plan,band,hrf_frequency)) {
            if(hrf_plan>=CELL_PLAN_PRESETS && !ls_sdcard_mounted())LS_SNPUTS(t_scr_cell_auto_needs_mounted_sd, control_message, sizeof(control_message), "Raw samples need an SD card; other searches do not");
            else LS_SNPUTS(t_scr_cell_cannot_start_capture, control_message, sizeof(control_message), "Cannot start capture");
        }}
        if(i==1){if(!cell_iq_hackrf_begin(hrf_frequency,hrf_rate,hrf_ms))LS_SNPUTS(t_scr_cell_cannot_start_capture, control_message, sizeof(control_message), "Cannot start capture");}
        if(i==2)where_open();
        if(i==4)ls_opt_open(&CTX_HRF);
        if(i==5)performance_picker();
        return;
    }
    cell_monitor_get(&status);
    if(i==0) {if(status.busy)cell_monitor_stop();else if(survey_view)request(CELL_WATCH);else request(search_all?CELL_LTE_ALL:CELL_LTE);}
    else if(i==1 && !status.busy && !survey_view)where_open();
    else if(i==1 && !status.busy) {
        ls_picker_open(LS_TEXT(t_scr_cell_cellular_downlink_band, "CELLULAR DOWNLINK BAND"),choose);
        pick_n=pick_rows(CELL_REACH_RTL,true);
        pick_add(pick_n);
        for(unsigned k=0;k<pick_n;++k) if(pick_row[k]==band)ls_picker_select((int)k);
    } else if(i==2 && !status.busy) request(CELL_LEARN);
    else if(i==3 && !status.busy) request(CELL_LOAD);
    else if(i==4 && !status.busy) manual_site=!manual_site;
    else if(i==5) {
        const ls_app_t *a=ls_app_by_id("home");
        if(a) ls_tui_screen_show(ls_tui_screen_index_of(a->screen));
    } else if(i==6) {
        ls_picker_open(LS_TEXT(t_scr_cell_lora_report_destination, "LORA REPORT DESTINATION"),report_choose);
        ls_picker_add("Reports OFF",LS_TEXT(t_scr_cell_stop_automatic_addressed_reports, "Stop automatic addressed reports"));
        for(int n=0;n<LS_MESH_MAX_PEERS;n++) {
            ls_mesh_peer_t peer;if(!ls_mesh_peer_at(n,&peer))break;
            snprintf(report_peers[n],sizeof(report_peers[n]),"%s",peer.id);
            ls_picker_add(peer.name[0]?peer.name:peer.id,peer.id);
        }
    } else if(i==7 && !status.busy)request(!survey_view && search_all?CELL_LTE_ALL:CELL_LTE);
    else if(i==8 && !status.busy)performance_picker();
    /* The list every app has: a search runs on either, the power survey on
       the RTL-SDR. */
    else if(i==9) {
#if CONFIG_LS_C6_SDR
        static const ls_rsel_extra_t c6 = {"C6 / HIGH BANDS", "LTE and 5G NR"};
        ls_rsel_open_with(LS_RSEL_CELL, NULL, &c6, 1, c6_picked);
#else
        ls_rsel_open(LS_RSEL_CELL,NULL);
#endif
    }
    else if(i==10)ls_opt_open(&CTX_CELL);
    else if(i==11){survey_view=!survey_view;hint();}
}
/* A cell's page has its own bar in either mode. */
static void cell_action(int i)
{
    const cell_entry_t *e=cell_list_open();
    if(!e)return;
    if(i==0){cell_list_back();hint();}
    else if(i==1)ls_freqs_offer(e->hz,"LTE",NULL,"cell",control_message,sizeof(control_message));
    else if(i==2 && !cell_performance_active()) {
        double lat,lon;bool tower;
        if(cell_list_place(&lat,&lon,&tower)){ls_map_center(lat,lon);ls_app_open_id("map");}
    }
    else if(i==3)cell_store_seen(e->hz,e->pci);
}
static void draw_cell_bar(tui_surface *sf,tui_rect bar)
{
    const cell_entry_t *e=cell_list_open();
    double lat,lon;bool tower;
    const bool placed=cell_list_place(&lat,&lon,&tower);
    ls_btn_t b[]={
        {"BACK","the list",'Q',false,false},
        {"FREQS","save it",'W',false,cell_performance_active()},
        {"MAP",!placed?"no fix":tower?"tower":"best spot",'G',false,!placed || cell_performance_active()},
        {"CHECKED","seen it",'K',false,false},
    };
    ls_btn_bar_radio(sf, bar, b, e->why?4:3, focus, LS_BTN_SLOT_SCREEN,
                     LS_BTN_RADIO_APP, 0, NULL);
}
static int bar_height(tui_rect area)
{
    if(ls_dui_desk())return 0;          /* a desk window: the keys are its toolbar */
    if(ls_tui_is_square())return 4;
    int h=ls_btn_raised_height(area,survey_view ? (area.w<=52 && area.h>=48 ? 6 : 5) : 4);
    return ls_tui_is_wide() && area.h>=24 && h<5?5:h;
}
static bool gps_fix(void)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t gps;ls_gps_get(&gps);
    return cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop);
}
/* HIGH RATE: the walk over the list of cells. */
static void draw_high_rate(tui_surface *sf,tui_rect area)
{
    static const char *const PHASE[]={"Ready","Receiving","Finding cells","Reading the broadcast","Narrowing the capture",
        "Reading operator and number","Saving","Waiting","Measuring which carriers are on air"};
    static EXT_RAM_BSS_ATTR cell_iq_status_t iq;cell_iq_get_status(&iq);
    int controls=bar_height(area);
    const tui_rect body=tui_rect_make(area.x,area.y,area.w,area.h-controls),bar=tui_rect_make(area.x,area.y+area.h-controls,area.w,controls);
    char note[96]="";
    if(control_message[0])snprintf(note,sizeof(note),"%s",control_message);
    else if(iq.attempts && !iq.complete)snprintf(note,sizeof(note),"%s",iq.message);
    else if(iq.message[0] && (!iq.automatic || iq.plan>=CELL_PLAN_PRESETS))snprintf(note,sizeof(note),"%s",iq.message);
    cell_now_t now={.busy=iq.busy,.radio="HACKRF",.names=true,.fix=gps_fix(),.note=note,
        .bad=iq.attempts && !iq.complete && !control_message[0],
        .phase=iq.stopping?"Stopping after this look":PHASE[iq.busy && iq.phase<=CELL_IQ_SURVEYING?iq.phase:0],
        .hz=iq.busy?iq.active_hz:0,.gain_db=iq.attempts?iq.gain_db:0,.at=iq.stops?iq.at+1:0,.stops=iq.stops,.round=iq.round,
        .here=iq.cells,.named=iq.named};
    if (!iq.busy && hrf_plan<=CELL_PLAN_BAND) {
        uint8_t walk[32];
        const unsigned n=cell_region_walk(cell_region(),CELL_REACH_HACKRF,walk);
        now.bands=hrf_plan==CELL_PLAN_ALL ? cell_rows_mask(walk,n) : 1u<<band;
    }
    cell_list_draw(sf,body,&now);
    if(cell_list_open()){draw_cell_bar(sf,bar);return;}
    char where[24],once[16];where_text(where,sizeof(where));snprintf(once,sizeof(once),"%.3f",hrf_frequency/1e6);
    ls_btn_t buttons[]={
        {iq.busy?"STOP":"SEARCH",iq.busy?"keep all":"cells",'S',iq.busy,false},
        {"ONCE",once,'C',false,iq.busy},
        {"WHERE",where,'B',false,iq.busy},
        ls_opt_button(&CTX_HRF)};
    ls_btn_bar_radio(sf, bar, buttons, 4, focus, LS_BTN_SLOT_SCREEN,
                     LS_BTN_RADIO_APP, 0, NULL);
}
static uint32_t walk_mask(void)
{
    uint8_t row[32];
    return cell_rows_mask(row,cell_region_walk(cell_region(),cell_monitor_reach(),row));
}
/* The RTL-SDR's or the LR2021's search over the same list. */
static void draw_search(tui_surface *sf,tui_rect area)
{
    static const char *const PHASE[]={"Ready","Measuring which carriers are on air","Finding cells","Reading the broadcast"};
    int controls=bar_height(area);
    /* Allow one row for the gain grip between the filters and the key. */
    const int grip=controls==4 && ls_rf_aux_swipe(cell_monitor_gain_owner(),area.y+area.h-1);
    const tui_rect body=tui_rect_make(area.x,area.y,area.w,area.h-controls-grip),bar=tui_rect_make(area.x,area.y+area.h-controls,area.w,controls);
    const bool lte=status.lte,lr=on_lr();
    char note[96]="",name_phase[40];
    const bool reading_name=status.busy && status.phase==CELL_PH_NAMES;
    if(reading_name)snprintf(name_phase,sizeof(name_phase),"READING NAME %u of %u",status.name_at,status.name_total);
    bool bad=false;
    radios_key=tui_rect_make(0,-1,0,0);
    if(control_message[0])snprintf(note,sizeof(note),"%s",control_message);
    else if(status.c6 && (status.busy || status.failed || status.stopped)){
        snprintf(note,sizeof(note),"%s",status.busy?"C6 looks / Wi-Fi + BT paused":status.message);
        bad=status.failed;
    }
    else if(status.receiver_missing && !lr && !status.c6){LS_SNPUTS(t_scr_cell_no_rtl, note,sizeof(note),"No RTL-SDR on the USB port");bad=true;}
    else if(!status.busy && status.lr && strstr(status.message,": busy")){LS_SNPUTS(t_scr_cell_lr_held, note,sizeof(note),"The LR2021 is in use: tap here or X");bad=true;}
    else if(!status.busy && strstr(status.message,": busy")) {
        char who[24]="";
        if(ls_radios_holder && ls_radios_holder(LS_RADIO_ENDPOINT_RTL_USB,who,sizeof(who)) && strcmp(who,"CELL"))
            LS_SNPRINTF(t_scr_cell_held_by, note,sizeof(note),"%.12s has the RTL-SDR: tap here or X",who);
        else LS_SNPUTS(t_scr_cell_held, note,sizeof(note),"The RTL-SDR is in use: tap here or X");
        bad=true;
    } else if(lte && status.overload)LS_SNPRINTF(t_scr_cell_rtl_overloaded_at_lower, note,sizeof(note),"RTL overloaded at %lu MHz: O, lower RTL GAIN",(unsigned long)((status.overload_hz+500000)/1000000));
    else if(lte && !status.busy && status.searched && status.band_missed) {
        /* Rows of one band number are its halves: named once. */
        unsigned said=0;size_t n=(size_t)snprintf(note,sizeof(note),"Not measured:");
        for(unsigned i=0;i<cell_band_total && n<sizeof(note)-8;i++)
            if(status.band_missed>>i&1 && cell_bands[i].band!=said){said=cell_bands[i].band;n+=(size_t)snprintf(note+n,sizeof(note)-n," B%u",said);}
        bad=true;
    }
    else if(lte && !status.busy && !strncmp(status.message,"LTE receiver",12)){snprintf(note,sizeof(note),"%s",status.message);bad=true;}
    else if(lte && !status.busy && !status.stopped && status.name_weak)
        snprintf(note,sizeof(note),"TOO WEAK FOR A NAME (%+.1f dB)",status.name_margin10/10.);
    else if(lte && !status.busy && !status.stopped && !strncmp(status.message,"RTL names",9))
        snprintf(note,sizeof(note),"%s",status.message);
    cell_now_t now={.busy=status.busy && lte,.names=status.c6 || !lr,.reading_name=reading_name,.radio=radio_name(),.fix=gps_fix(),.note=note,.bad=bad,
        .phase=reading_name?name_phase:status.lr_waiting?"Waiting for the LR2021":status.busy?lte?PHASE[status.phase<4?status.phase:0]:"The power survey is running":!lte?"Ready":status.stopped?"Search stopped":status.searched?"Search done":"Ready",
        .hz=status.busy && lte?status.frequency:0,.at=reading_name?status.name_at:lte?status.tune:0,.stops=reading_name?status.name_total:lte?status.tunes:0,
        .here=lte?(status.c6?status.lte_count:status.lte_sure):0,.named=status.lte_named,
        .bands=status.search_at?status.band_plan:walk_mask(),.done=status.band_done,.missed=status.band_missed,.since=status.search_at,
        .reading=status.busy && lte && !reading_name?1u<<status.band:0};
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk()){cell_list_desk(sf,body,&now);return;}
#endif
    cell_list_draw(sf,body,&now);
    if(cell_list_open()){draw_cell_bar(sf,bar);return;}
    if(bad && ls_radios_open && strstr(note,"tap here"))radios_key=tui_rect_make(body.x,cell_list_note_row()-2,body.w,4);
    char where[24];where_text(where,sizeof(where));
    ls_btn_t buttons[]={
        {status.busy?"STOP":"SEARCH",status.busy?"keep all":status.c6?(lr?"LR2021":"RTL-SDR"):"cells",'S',status.busy,false},
        {"BAND",where,'B',false,status.busy},
        {"SURVEY","power",'V',false,false},
        options_button()};
    ls_btn_bar_radio(sf, bar, buttons, 4, focus, LS_BTN_SLOT_SCREEN,
                     LS_BTN_RADIO_APP, 0, NULL);
}
/* The LTE search's cells, strongest first: the list is the worker's, copied
 * here once a frame into PSRAM (only the TUI task draws). */
static EXT_RAM_BSS_ATTR cell_lte_t shown[CELL_MAX_CELLS];
static uint8_t order[CELL_MAX_CELLS];
static unsigned shown_n;
static tui_rect table_area;     /* where the list was last drawn; a tap there opens it */
static void load_cells(bool same_setup,bool lte)
{
    shown_n=same_setup && lte?cell_monitor_cells(shown,CELL_MAX_CELLS):0;
    for(unsigned i=0;i<shown_n;i++) {
        unsigned j=i;
        while(j && shown[order[j-1]].rsrp10<shown[i].rsrp10){order[j]=order[j-1];j--;}
        order[j]=(uint8_t)i;
    }
}
static const char *bw_text(int n_rb)
{
    switch(n_rb) {
        case 6: return "1.4M"; case 15: return "3M"; case 25: return "5M";
        case 50: return "10M"; case 75: return "15M"; case 100: return "20M";
    }
    return "?";
}
static uint8_t power_ink(int rsrp10)
{
    if(status.lr && rsrp10!=CELL_NO_POWER)rsrp10+=400;      /* dBm: a strong cell is -95, not -55 */
    return rsrp10==CELL_NO_POWER?TUI_WHITE:rsrp10>=-550?(TUI_GREEN|TUI_BRIGHT):
           rsrp10>=-700?(TUI_YELLOW|TUI_BRIGHT):(TUI_RED|TUI_BRIGHT);
}
/* A mast whose arcs light as cells are heard: none, one, two, three. */
static void draw_tower(tui_surface *sf,tui_rect clip,int x,int y,unsigned lit)
{
    uint8_t off=LS_ATTR_FAINT,outer=lit>=3?TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK):off;
    uint8_t mid=lit>=2?ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)):off,core=lit>=1?ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)):off;
    tui_put_str(sf,clip,x,y,"((",outer);tui_put_char(sf,clip,x+2,y,'(',mid);tui_put_char(sf,clip,x+3,y,'o',core);
    tui_put_char(sf,clip,x+4,y,')',mid);tui_put_str(sf,clip,x+5,y,"))",outer);
    tui_put_char(sf,clip,x+3,y+1,'|',TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    uint8_t leg=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
    tui_put_char(sf,clip,x+2,y+2,'/',leg);tui_put_char(sf,clip,x+3,y+2,'|',TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));tui_put_char(sf,clip,x+4,y+2,'\\',leg);
    tui_put_str(sf,clip,x+1,y+3,"/_|_\\",ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)));
}
/* HOW HIGH, AGAINST WHAT.

   Against the pass's own noise floor, not a fixed dBFS range. The receiver
   alone reads about -68..-57 dBFS in a 25 kHz bin peak-held over its tune,
   so on -110..-30 its noise was more than half the plot and a carrier 15 dB
   up barely cleared it: the "huge noise" was the scale. The plot now runs
   from CHART_BELOW dB under the floor to CHART_DB above that, less when the pass fits in less, the floor is a
   dotted line, and a column within CHART_NOISE dB of it is faint - that is
   the receiver, and it should read as a calm baseline. Carriers the plateau
   reading found are green, as in the LTE view; anything else clear of the
   noise is cyan. Without a floor (no pass yet) the old fixed range stands. */
#define CHART_DB 60
#define CHART_BELOW 6
#define CHART_NOISE 5
typedef struct {int lo,levels,span;bool relative;} chart_scale_t;
static chart_scale_t chart_scale(const cell_status_t *s,int rows)
{
    if(s->floor==CELL_MISSING)return (chart_scale_t){-110,rows*4,80,false};
    /* 30 dB, 45 or CHART_DB: the least that holds the pass, so a quiet band
       still uses the height and the scale does not move with every pass. */
    int peak=s->floor;
    for(unsigned i=0;i<s->spectrum_count && i<96;i++) {
        if(s->spectrum[i]>peak)peak=s->spectrum[i];
        if(s->reference[i]>peak)peak=s->reference[i];
    }
    const int need=peak-s->floor+CHART_BELOW+3;
    return (chart_scale_t){s->floor-CHART_BELOW,rows*4,need<=30?30:need<=45?45:CHART_DB,true};
}
static int chart_level(chart_scale_t c,int db)
{
    int h=(db-c.lo)*c.levels/c.span;
    return h<0?0:h>c.levels?c.levels:h;
}
/* The occupancy or survey trace as bars: one column a cell, eighth-block
 * tops, rising from the floor line, coloured by what the search made of it.
 * The receiver's own noise (within CHART_NOISE of the floor) is faint, so
 * it reads as a calm baseline and a carrier towers over it. */
static void draw_plot(tui_surface *sf,tui_rect plot,const cell_status_t *s,bool lte,bool same)
{
    uint8_t cyan=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK),green=ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
    uint8_t magenta=TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK),yellow=ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    uint8_t white=TUI_ATTR(TUI_WHITE,TUI_BLACK),faint=LS_ATTR_FAINT;
    if(!(same && s->spectrum_count) && ls_tui_is_square()) {
        for(int y=1;y<plot.h;y+=4)tui_hline(sf,plot,plot.x,plot.y+y,plot.w,'.',faint);      /* the levels, nothing on them yet */
        return;
    }
    if(!(same && s->spectrum_count)) {
        ls_fill_dither(sf,plot,LS_DITHER_LIGHT,lte?TUI_MAGENTA:TUI_CYAN);
        ls_dither_label(sf,plot,plot.h/2,lte?"Occupancy appears after the first pass":"Spectrum appears after a full pass",white);
        return;
    }
    chart_scale_t scale=chart_scale(s,plot.h*2);   /* levels in eighths */
    const int floor_e=scale.relative?chart_level(scale,s->floor):0;
    /* The floor: one thin line, the same in every column. */
    const int floor_row=plot.h-1-floor_e/8;
    for(int x=0;x<plot.w;x++)tui_put_char(sf,plot,plot.x+x,plot.y+floor_row,LS_TUI_TRACE(1),TUI_ATTR(TUI_CYAN,TUI_BLACK));
    for(int x=0;x<plot.w;x++) {
        unsigned begin=(unsigned)x*s->spectrum_count/(unsigned)plot.w,end=(unsigned)(x+1)*s->spectrum_count/(unsigned)plot.w;
        if(end<=begin)end=begin+1;
        if(end>s->spectrum_count)end=s->spectrum_count;
        int value=CELL_MISSING,reference=CELL_MISSING;uint8_t marks=0;
        for(unsigned i=begin;i<end;i++) {if(s->spectrum[i]>value)value=s->spectrum[i];if(s->reference[i]>reference)reference=s->reference[i];marks|=s->mark[i];}
        if(value==CELL_MISSING)continue;
        int top=chart_level(scale,value);
        if(top<=floor_e+1)top=floor_e+2;          /* a reading always shows */
        uint8_t ink=(marks&4)?magenta:(marks&1)?green:
            scale.relative && value<=s->floor+CHART_NOISE?faint:cyan;
        for(int row=0;row<plot.h;row++) {
            const int base=(plot.h-1-row)*8;
            int lo=floor_e+1>base?floor_e+1:base,hi=top<base+8?top:base+8;
            if(hi<=lo)continue;
            tui_put_char(sf,plot,plot.x+x,plot.y+row,LS_TUI_TRACE(hi-base),ink);
        }
        /* A baseline that was only receiver noise is the floor line
           already; a dash there would only jitter between two rows. */
        if(!lte && s->compared && reference!=CELL_MISSING && !(scale.relative && reference<=s->floor+CHART_NOISE)) {
            int rh=chart_level(scale,reference)/8;if(rh>=plot.h)rh=plot.h-1;
            tui_put_char(sf,plot,plot.x+x,plot.y+plot.h-1-rh,'-',yellow);
        }
    }
}
/* One row under the trace: which columns were occupied, searched, and gave a cell. */
static void draw_marks(tui_surface *sf,tui_rect plot,int y,const cell_status_t *s)
{
    plot=tui_rect_make(plot.x,y,plot.w,1);
    for(int x=0;x<plot.w;x++) {
        unsigned begin=(unsigned)x*96/(unsigned)plot.w,end=(unsigned)(x+1)*96/(unsigned)plot.w;
        if(end<=begin)end=begin+1;
        uint8_t m=0;
        for(unsigned i=begin;i<end && i<96;i++)m|=s->mark[i];
        if(m&4)tui_put_char(sf,plot,plot.x+x,y,'*',TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK));
        else if(m&2)tui_put_char(sf,plot,plot.x+x,y,'+',ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
        else if(m&1)tui_put_char(sf,plot,plot.x+x,y,'=',ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)));
        else tui_put_char(sf,plot,plot.x+x,y,'-',LS_ATTR_FAINT);
    }
}
static void draw_chart(tui_surface *sf,tui_rect chart,const cell_status_t *s,bool lte,bool same,unsigned band)
{
    uint8_t white=TUI_ATTR(TUI_WHITE,TUI_BLACK),yellow=ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)),faint=LS_ATTR_FAINT;
    ls_panel_box(sf,chart,lte?"BAND OCCUPANCY / CELLS":"RF POWER / LAST COMPLETE PASS",lte?TUI_MAGENTA:TUI_CYAN);
    tui_rect plot=tui_rect_make(chart.x+2,chart.y+1,chart.w-4,chart.h-4);
    char text[48];
    /* The PCIs take the top two rows: bars drawn up into them broke the
       numbers into fragments ("190?88???302"). */
    const bool labels=lte && same && plot.h>=5;
    draw_plot(sf,labels?tui_rect_make(plot.x,plot.y+2,plot.w,plot.h-2):plot,s,lte,same);
    const uint32_t low=cell_bands[band].low,span=cell_bands[band].high-low;
    if(lte && same) {
        /* A cell's PCI above its carrier, staggered so neighbours stay legible. */
        /* Strongest first, on one of two rows, and only where there is room. */
        uint8_t used[2][128];memset(used,0,sizeof(used));
        for(unsigned k=0;k<shown_n && plot.w<=128;k++) {
            const cell_lte_t *c=&shown[order[k]];
            if(c->hz<low || c->hz>=low+span)continue;
            int x=plot.x+(int)((uint64_t)(c->hz-low)*(plot.w-1)/span);
            snprintf(text,sizeof(text),"%u",c->pci);
            int len=(int)strlen(text),at=x-len/2;
            if(at<plot.x)at=plot.x;
            if(at+len>plot.x+plot.w)at=plot.x+plot.w-len;
            for(int row=0;row<2;row++) {
                bool free_=true;
                for(int i=-1;i<=len && free_;i++) {int col=at-plot.x+i;if(col>=0 && col<plot.w && used[row][col])free_=false;}
                if(!free_)continue;
                for(int i=0;i<len;i++)used[row][at-plot.x+i]=1;
                tui_put_str(sf,plot,at,plot.y+row,text,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
                break;
            }
        }
        draw_marks(sf,plot,plot.y+plot.h,s);
    }
    if(s->busy && same && s->frequency>=low && s->frequency<low+span) {
        int x=plot.x+(int)((uint64_t)(s->frequency-low)*(plot.w-1)/span);
        tui_put_char(sf,plot,x,plot.y+plot.h-1,'^',yellow);
    }
    int legend=chart.y+chart.h-2,x=chart.x+2;
    uint8_t green=ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
    /* The key to marks that are there: under "Spectrum appears after a full
       pass" it explained carriers nobody could see. */
    const bool marks=same && s->spectrum_count;
    if(marks && lte) {
        tui_put_str(sf,chart,x,legend,"=",green);tui_put_str(sf,chart,x+1,legend," carrier  ",white);
        tui_put_str(sf,chart,x+11,legend,"+",yellow);tui_put_str(sf,chart,x+12,legend," searched  ",white);
        tui_put_str(sf,chart,x+23,legend,"*",TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK));tui_put_str(sf,chart,x+24,legend," cell",white);
        x+=31;
    } else if(marks) {
        tui_put_str(sf,chart,x,legend,"=",green);tui_put_str(sf,chart,x+1,legend," carrier",white);x+=11;
        if(same && s->compared){tui_put_str(sf,chart,x,legend,"-",yellow);tui_put_str(sf,chart,x+1,legend," baseline",white);x+=12;}
    }
    /* What the dotted line is, where there is room for it. */
    if(same && s->spectrum_count && s->floor!=CELL_MISSING) {
        snprintf(text,sizeof(text),"floor %d dB%s",s->floor,s->lr?"m":"FS");
        int at=chart.x+chart.w-2-(int)strlen(text);
        if(at>=x)tui_put_str(sf,chart,at,legend,text,faint);
    }
    snprintf(text,sizeof(text),"%.0f MHz",low/1e6);
    tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-1,text,white);
    snprintf(text,sizeof(text),"%.0f",(low+span/2)/1e6);
    tui_put_str(sf,chart,chart.x+chart.w/2-(int)strlen(text)/2,chart.y+chart.h-1,text,white);
    snprintf(text,sizeof(text),"%.0f MHz",(low+span)/1e6);
    tui_put_str(sf,chart,chart.x+chart.w-(int)strlen(text)-2,chart.y+chart.h-1,text,white);
}
/* PCI, carrier, level and what the MIB said, one row a cell. */
static int draw_cells(tui_surface *sf,tui_rect area,int y,int last)
{
    uint8_t cyan=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK),white=TUI_ATTR(TUI_WHITE,TUI_BLACK);
    uint8_t magenta=TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK),green=ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
    table_area=tui_rect_make(area.x,y,area.w,0);
    tui_put_str(sf,area,area.x+1,y,status.lr?"MHz      EARFCN PCI  POWER dBm       BW  ANT":"MHz      EARFCN PCI  POWER dBFS      BW  ANT",LS_ATTR_FAINT);
    y++;
    unsigned drawn=0;
    for(unsigned k=0;k<shown_n && y<=last-(k+1<shown_n?1:0);k++,y++,drawn++) {
        const cell_lte_t *c=&shown[order[k]];
        char text[24];int x=area.x+1;
        snprintf(text,sizeof(text),"%-8.3f",c->hz/1e6);tui_put_str(sf,area,x,y,text,white);x+=9;
        snprintf(text,sizeof(text),"%5lu",(unsigned long)c->earfcn);tui_put_str(sf,area,x,y,text,cyan);x+=7;
        snprintf(text,sizeof(text),"%3u",c->pci);tui_put_str(sf,area,x,y,text,magenta);x+=5;
        uint8_t ink=power_ink(c->rsrp10);
        if(c->rsrp10==CELL_NO_POWER) {
            tui_put_str(sf,area,x,y,"[--------] --",LS_ATTR_FAINT);
        } else {
            ls_meter_ascii(sf,area,x,y,10,(c->rsrp10/10.f+(status.lr?140.f:100.f))/70.f,ink);
            snprintf(text,sizeof(text),"%d",(int)lroundf(c->rsrp10/10.f));
            tui_put_str(sf,area,x+11,y,text,ls_ink_hue(TUI_ATTR(ink,TUI_BLACK)));
        }
        x+=16;
        snprintf(text,sizeof(text),"%4s",c->mib==CELL_MIB_OK?bw_text(c->n_rb):"-");
        tui_put_str(sf,area,x,y,text,c->mib==CELL_MIB_OK?green:LS_ATTR_FAINT);x+=5;
        if(c->mib==CELL_MIB_OK){snprintf(text,sizeof(text),"%dx",c->ports);tui_put_str(sf,area,x,y,text,white);}
        else tui_put_char(sf,area,x,y,c->mib==CELL_MIB_FAILED?'?':'-',LS_ATTR_FAINT);
    }
    table_area.h=y-table_area.y;
    if(drawn<shown_n) {
        char text[40];if(ls_tui_keys_shown())LS_SNPRINTF(t_scr_cell_u_more_tap_here, text,sizeof(text),"+%u more: tap here or N",shown_n-drawn);else snprintf(text,sizeof(text),"+%u more: tap for the list",shown_n-drawn);
        tui_put_str(sf,area,area.x+1,y++,text,ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
        table_area.h=y-table_area.y;
    }
    return y;
}
/* The survey's five keys and the list's four, and which action each one is;
   the rest answer their letters and sit in OPTIONS. */
static const int BAR_ACT[5]={0,1,2,11,10},LIST_ACT[4]={0,1,11,10};
static const char KEY_ACT[]="sbldghtep";   /* 0..8; r 9, o 10 */
/* The header band: the band and its EARFCN range, the mast whose arcs light
   as cells are heard (in a survey: as the pass goes), the frequency in the
   house digits, a rail of chips for the state, and the pass meter. Returns
   the row under it. */
static int header(tui_surface *sf,tui_rect a,bool lte,bool same,bool fix,bool wide)
{
    const uint8_t hue=lte?TUI_MAGENTA:TUI_CYAN;
    uint8_t white=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),yellow=ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)),green=ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
    const int h=wide?6:11;
    tui_rect box=tui_rect_make(a.x,a.y,a.w,h);
    ls_panel_box(sf,box,lte?"LTE CELL SEARCH":"SPECTRUM OBSERVATORY",hue);
    const unsigned completed=same?status.tune:0,total=same?status.tunes:0;
    unsigned lit=same && lte?status.lte_count:0;
    if(!lte && status.busy && total)lit=completed*3/total;
    draw_tower(sf,box,box.x+box.w-9,box.y+1,lit);
    char text[64];unsigned first,last;cell_band_earfcns(band,&first,&last);
    tui_put_str(sf,box,box.x+2,box.y+1,cell_bands[band].name,white);
    snprintf(text,sizeof(text),"EARFCN %u-%u",first,last);
    tui_put_str(sf,box,box.x+4+(int)strlen(cell_bands[band].name),box.y+1,text,yellow);
    int y=box.y+2;
    const uint32_t hz=same?status.frequency:0;
    if(!wide) {
        tui_rect digits=tui_rect_make(box.x+1,box.y,box.w-12,box.h);
        if(hz)ls_radio_frequency_draw(sf,digits,2,hz,ls_ink_hue(TUI_ATTR(hue|TUI_BRIGHT,TUI_BLACK)));
        else ls_radio_digits_draw(sf,digits,2,"0.0000",LS_ATTR_FAINT);
        tui_put_str(sf,box,box.x+box.w-9,box.y+6,hz?"MHz":"idle",hz?white:LS_ATTR_FAINT);
        y+=5;
        /* By the window being swept: 795 MHz in B28 hi is EARFCN 9580,
         * not the B20 6190 the table's first match would give. */
        unsigned e,b;
        if(hz && cell_bands_at(hz,(int)band,&b,1) && cell_hz_to_earfcn(b,hz,&e)) {
            snprintf(text,sizeof(text),"EARFCN %u",e);
            tui_put_str(sf,box,box.x+2,y,text,yellow);
        }
        y++;
    } else {
        if(hz)snprintf(text,sizeof(text),"%.4f MHz",hz/1e6);else snprintf(text,sizeof(text),"---.---- MHz");
        tui_put_str(sf,box,box.x+2,y++,text,ls_ink_hue(TUI_ATTR(hue|TUI_BRIGHT,TUI_BLACK)));
    }
    /* Chips: what it is doing, where it thinks it is, what it has. */
    int x=box.x+2;
    x=ls_radio_chip(sf,box,x,y,status.busy?"RECEIVING":same && hz?"HELD":"READY",status.busy,TUI_GREEN)+1;
    if(lte && same && (status.busy || status.phase)) {
        static const char *const phase[]={"","OCCUPANCY","CELLS","MIB"};
        x=ls_radio_chip(sf,box,x,y,phase[status.phase<4?status.phase:0],true,TUI_MAGENTA)+1;
    }
    x=ls_radio_chip(sf,box,x,y,manual_site?"LOCAL":fix?"GPS FIX":"NO FIX",manual_site||fix,manual_site?TUI_YELLOW:TUI_CYAN)+1;
    if(!lte)x=ls_radio_chip(sf,box,x,y,status.baseline && same?(status.baseline_saved?"SD BASELINE":"RAM BASELINE"):"NO BASELINE",status.baseline && same,TUI_YELLOW)+1;
    y++;
    int mw=box.w-14;if(mw>40)mw=40;
    ls_meter_ascii(sf,box,box.x+2,y,mw,total?(float)completed/total:0.f,TUI_GREEN|TUI_BRIGHT);
    snprintf(text,sizeof(text),"%3u%%",total?completed*100/total:0);
    tui_put_str(sf,box,box.x+3+mw,y,text,green);
    (void)x;
    return box.y+box.h;
}
static tui_rect sq_hit[3];
static void draw_square(tui_surface *sf,tui_rect a,bool lte,bool same)
{
    const bool gone=!status.busy && ls_rsel_absent(LS_RSEL_SDR_RTL);
    const uint32_t hz=same?status.frequency:0,lo=cell_bands[band].low,hi=cell_bands[band].high;
    const unsigned done=same?status.tune:0,all=same?status.tunes:0;
    char t[64],w[48];
    snprintf(t,sizeof(t),"%.0f-%.0f MHz",lo/1e6,hi/1e6);
    sq_rule(sf,a,a.y,cell_bands[band].name,t,lte?TUI_MAGENTA:TUI_CYAN);
    /* One line of how it stands: what is wrong first, then how far it is. */
    uint8_t hue=TUI_GREEN;
    if(gone){snprintf(t,sizeof(t),"NO RTL-SDR");hue=TUI_YELLOW;}
    else if(same && status.overload){snprintf(t,sizeof(t),"OVERLOADED AT %lu MHz",(unsigned long)((status.overload_hz+500000)/1000000));hue=TUI_RED;}
    else if(control_message[0]){snprintf(t,sizeof(t),"%.40s",control_message);hue=TUI_YELLOW;}
    else if(status.busy && !hz)snprintf(t,sizeof(t),"STARTING");
    else if(status.busy)snprintf(t,sizeof(t),"%.3f MHz  %u of %u",hz/1e6,done,all);
    else if(lte && same)snprintf(t,sizeof(t),"%u cells, %u of %u searched",status.lte_count,done,all);
    else if(done)snprintf(t,sizeof(t),"%u passes, %u changed",status.passes,status.changed);
    else {snprintf(t,sizeof(t),"READY");hue=TUI_WHITE;}
    tui_put_str(sf,a,a.x+1,a.y+1,t,SQ_BRIGHT(hue));
    snprintf(w,sizeof(w),"%s",status.baseline && same?(status.baseline_saved?"baseline on SD":"baseline kept"):"no baseline");
    if((int)(strlen(t)+strlen(w))+3<a.w)tui_put_str(sf,a,a.x+a.w-1-(int)strlen(w),a.y+1,w,SQ_INK(status.baseline && same?TUI_GREEN:TUI_WHITE));
    const int keys=a.y+a.h-4,rows=lte?(int)shown_n:same?(int)status.rows:0,list=rows>5?5:rows;
    const tui_rect chart=tui_rect_make(a.x,a.y+3,a.w,keys-a.y-4-(list?list+1:0));
    draw_chart(sf,chart,&status,lte,same,band);
    int y=chart.y+chart.h;
    table_area=tui_rect_make(0,0,0,0);
    if(lte && list)draw_cells(sf,a,y,keys-2);
    else for(int i=0;i<list;i++) {
        snprintf(t,sizeof(t),"%.3f MHz",status.row[i].hz/1e6);
        tui_put_str(sf,a,a.x+1,y+i,t,SQ_BRIGHT(status.row[i].flagged?TUI_YELLOW:TUI_WHITE));
        snprintf(t,sizeof(t),"%d dBFS",status.row[i].power);
        tui_put_str(sf,a,a.x+17,y+i,t,SQ_INK(TUI_CYAN));
        if(status.compared){snprintf(t,sizeof(t),"%+d dB",status.row[i].delta);tui_put_str(sf,a,a.x+a.w-1-(int)strlen(t),y+i,t,SQ_BRIGHT(status.row[i].delta>0?TUI_YELLOW:TUI_GREEN));}
    }
    for(int i=0;i<3;i++)sq_hit[i]=ls_key_slot(tui_rect_make(a.x,keys,a.w,4),3,i);
    char number[8];
    snprintf(number,sizeof(number),"B%u",cell_bands[band].band);
    ls_key_face(sf,sq_hit[0],ls_tr(gone?"PICK RADIO":status.busy?"STOP":"START"),gone?ls_rsel_sdr_need(false):status.busy && lte?"search":"survey",
                (status.busy?TUI_RED:TUI_GREEN)|TUI_BRIGHT,status.busy,"app");
    ls_key_face(sf,sq_hit[1],ls_tr("BAND"),number,TUI_CYAN|TUI_BRIGHT,false,"app");
    ls_key_face(sf,sq_hit[2],ls_tr(gone?"FOUND":"LEARN"),gone?(lte?"cells":"none yet"):"3 passes",
                (gone?TUI_MAGENTA:TUI_YELLOW)|TUI_BRIGHT,false,"app");
    ls_btn_t b[]={{status.busy?"STOP":"START",status.busy && lte?"search":"survey",'S',status.busy,gone},
                  {"BAND","range",'B',false,status.busy},{"LEARN","3 passes",'L',false,status.busy || gone},ls_opt_button(&CTX_CELL)};
    ls_btn_bar_raised(sf,tui_rect_make(a.x,a.y,a.w,0),b,4,-1);
}
#if LS_TUI_HAS_COMPACT
/* The desk window's menus: every key the handheld has, and the list's order. */
static bool key(ls_tk_t k,char ch);
enum {DESK_NEWEST,DESK_LEVEL,DESK_CHANNEL,DESK_READS};
static void desk_cmd(int id){if(id==DESK_READS){cell_list_reads_set(!cell_list_reads());return;}cell_list_set_order(id==DESK_LEVEL?CELL_ORDER_LEVEL:id==DESK_CHANNEL?CELL_ORDER_CHANNEL:CELL_ORDER_NEWEST);}
static const char *const DESK_MENUS[]={"Search","View","Cell"};
static void desk_fill(int menu,ls_dui_menu_t *m)
{
    const cell_entry_t *e=survey_view?NULL:cell_list_open();
    const int still=status.busy?LS_DUI_OFF:0;
    if(menu==0) {
        ls_dui_menu_item(m,status.busy?"Stop, keep what was heard":survey_view?"Survey the band":"Search for cells","S",LS_DAB_CH('s'),0);
        ls_dui_menu_item(m,survey_view?"Band...":"Where to search...","B",LS_DAB_CH('b'),still);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Learn this band (3 passes)","L",LS_DAB_CH('l'),still|(survey_view?0:LS_DUI_OFF));
        ls_dui_menu_item(m,"Load the saved baseline","D",LS_DAB_CH('d'),still|(survey_view?0:LS_DUI_OFF));
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Radio...","R",LS_DAB_CH('r'),0);
        ls_dui_menu_item(m,"Options...","O",LS_DAB_CH('o'),0);
    } else if(menu==1) {
        static const char *const SHOW[]={"All cells","Named cells","Worth a look","Since the last visit"},*const BY[]={"Newest first","Strongest first","By channel"};
        const int list=survey_view?LS_DUI_OFF:0;
        ls_dui_menu_item(m,"The list of cells","N",survey_view?LS_DAB_CH('n'):-1,survey_view?0:LS_DUI_CHECK);
        ls_dui_menu_item(m,"The power survey","V",survey_view?-1:LS_DAB_CH('v'),survey_view?LS_DUI_CHECK:0);
        ls_dui_menu_rule(m);
        for(int i=0;i<4;i++){const char k[2]={(char)('1'+i),0};ls_dui_menu_item(m,SHOW[i],k,LS_DAB_CH('1'+i),list|(cell_list_showing()==i?LS_DUI_CHECK:0));}
        ls_dui_menu_rule(m);
        for(int i=0;i<3;i++)ls_dui_menu_item(m,BY[i],NULL,LS_DAB_CMD(i),list|(cell_list_order()==(i==0?CELL_ORDER_NEWEST:i==1?CELL_ORDER_LEVEL:CELL_ORDER_CHANNEL)?LS_DUI_CHECK:0));
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"What each radio reads",NULL,LS_DAB_CMD(DESK_READS),list|(cell_list_reads()?LS_DUI_CHECK:0));
    } else {
        ls_dui_menu_item(m,"Save to FREQS","W",LS_DAB_CH('w'),e?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Show on MAP","G",LS_DAB_CH('g'),e && e->fix?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Mark as looked at","K",LS_DAB_CH('k'),e && e->why?0:LS_DUI_OFF);
    }
}
static const ls_dab_t DAB={DESK_MENUS,3,desk_fill,key,desk_cmd,TUI_MAGENTA};
static tui_rect desk_frame(tui_surface *sf,tui_rect a)
{
    const cell_entry_t *e=survey_view?NULL:cell_list_open();
    static char where[24];
    char right[48];
    where_text(where,sizeof(where));
    if(survey_view)snprintf(where,sizeof(where),"%s",cell_bands[band].name);
    const ls_btn_t list[]={
        {status.busy?"STOP":"SEARCH",NULL,'s',status.busy,false},{"BAND",where,'b',false,status.busy},
        {"SURVEY",NULL,'v',false,false},{"FREQS",NULL,'w',false,!e},{"MAP",NULL,'g',false,!e || !e->fix},
        {"CHECKED",NULL,'k',false,!e || !e->why},{"OPTIONS",NULL,'o',false,false}};
    const ls_btn_t survey[]={
        {status.busy?"STOP":"START",NULL,'s',status.busy,false},{"BAND",where,'b',false,status.busy},
        {"LEARN",NULL,'l',false,status.busy},{"CELLS",NULL,'n',false,false},{"OPTIONS",NULL,'o',false,false}};
    snprintf(right,sizeof(right),"%s  %s",survey_view?"RTL-SDR":radio_name(),gps_fix()?"GPS fix":"no GPS fix");
    a=ls_dab_frame(sf,a,&DAB,survey_view?survey:list,survey_view?5:7,right);
    a.y++;a.h--;
    ls_tui_status_set(mode_hint,NULL);
    return a;
}
#endif
static void draw_page(tui_surface *sf,tui_rect area);
static void draw_cell(tui_surface *sf,tui_rect area)
{
    area=ls_tui_below_camera(area);
    picker_columns=area.w;
    /* A cell read or loaded since may say which country this is. */
    static uint32_t revision;
    if(revision!=cell_store_revision()){revision=cell_store_revision();cell_store_region_refresh();}
    (void)cell_paper_news(control_message,sizeof(control_message));
    hint();
    if(cell_performance_active()){draw_high_rate(sf,area);return;}
    cell_monitor_get(&status);
    /* The bands above the RTL-SDR's tuner go with the LR2021 or HIGH RATE. */
    if(!status.busy && !(cell_row_reach(band)&(survey_view?CELL_REACH_RTL:cell_monitor_reach())))band=0;
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk()) {
        const tui_rect all=area;
        draw_page(sf,desk_frame(sf,area));
        ls_dab_end(sf,all,&DAB);
        return;
    }
#endif
    draw_page(sf,area);
}
static void draw_page(tui_surface *sf,tui_rect area)
{
    if(!survey_view){draw_search(sf,area);return;}
    bool same_setup=status.band==band && status.manual_site==manual_site;
    bool lte=status.lte;
    static EXT_RAM_BSS_ATTR ls_gps_state_t gps;ls_gps_get(&gps);
    bool fix=cell_gps_valid(gps.fix,gps.last_fix_us,esp_timer_get_time(),gps.lat_deg,gps.lon_deg,gps.hdop);
    uint8_t white=TUI_ATTR(TUI_WHITE,TUI_BLACK), cyan=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
    uint8_t yellow=ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)),green=ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)),faint=LS_ATTR_FAINT;
    int controls=bar_height(area);
    tui_rect body=tui_rect_make(area.x,area.y,area.w,area.h-controls);
    bool wide=body.w>=90 && !ls_dui_desk();     /* a desk window gives the chart its whole width */
    tui_rect left=wide?tui_rect_make(body.x,body.y,body.w/2-1,body.h):body;
    tui_rect right=wide?tui_rect_make(body.x+body.w/2+1,body.y,body.w-body.w/2-1,body.h):body;
    char text[100];
    load_cells(same_setup,lte);
    if(ls_tui_is_square()){radios_key=tui_rect_make(0,-1,0,0);draw_square(sf,area,lte,same_setup);return;}
    int y=header(sf,left,lte,same_setup,fix,wide);
    unsigned completed=same_setup?status.tune:0,total=same_setup?status.tunes:0;
    LS_SNPRINTF(t_scr_cell_s_u_u_1f, text,sizeof(text),"%s %u/%u  |  %.1f s  |  %s",lte?"POINTS":"TUNES",completed,total,
        (lte?status.scan_ms:status.elapsed_ms)/1000.,status.busy?"IN PROGRESS":completed?"FINISHED":"READY");
    ls_safe_line(sf,left,y++,text,white);
    /* Clipping outranks the worker's message: the pass was neither learned
       nor compared, and the next one is no better until the gain comes down.
       It stays up through that next sweep, until a pass comes back clean. */
    if(!control_message[0] && same_setup && status.overload) {
        LS_SNPRINTF(t_scr_cell_rtl_overloaded_at_lower, text,sizeof(text),"RTL overloaded at %lu MHz: O, lower RTL GAIN",
            (unsigned long)((status.overload_hz+500000)/1000000));
        ls_safe_line(sf,left,y++,text,ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK)));
    } else ls_safe_line(sf,left,y++,control_message[0]?control_message:status.message,yellow);
    /* "Sweep failed: busy" / "LTE receiver: busy" named nobody and offered
       nothing: another app had the RTL-SDR. Say who, and the key to RADIOS. */
    radios_key=tui_rect_make(0,-1,0,0);
    if(!status.busy && !control_message[0] && strstr(status.message,": busy") && ls_radios_open) {
        char who[24]="",detail[32];
        if(ls_radios_holder && ls_radios_holder(LS_RADIO_ENDPOINT_RTL_USB,who,sizeof(who)) && strcmp(who,"CELL"))
            snprintf(detail,sizeof(detail),"STOP %.12s  x",who);
        else snprintf(detail,sizeof(detail),"who has the RTL  x");
        if(!wide && body.h>=46) {
            radios_key=tui_rect_make(left.x,y,left.w,4);
            ls_key_face(sf,radios_key,"RADIOS",detail,TUI_YELLOW|TUI_BRIGHT,false,"app");
            y+=4;
        } else {
            char k[48];
            snprintf(k,sizeof(k)," RADIOS: %s ",detail);
            radios_key=tui_rect_make(left.x+1,y,(int)strlen(k),1);
            tui_put_str(sf,left,left.x+1,y++,k,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        }
    }
    if(lte) {
        if(status.ppm_known) {
            LS_SNPRINTF(t_scr_cell_clock_ppm, text,sizeof(text),"%s %+.1f ppm / %u cell%s / +-%.1f%s",status.lr?"LR2021":"DONGLE",(double)status.ppm,status.ppm_cells,
                status.ppm_cells==1?"":"s",(double)status.ppm_spread,
                status.lr?"":status.ppm_applied?" / APPLIED":" / not applied");
            if(status.ppm_applied)snprintf(text+strlen(text),sizeof(text)-strlen(text)," %+d",status.ppm_value);
        } else LS_SNPUTS(t_scr_cell_clock_unknown, text, sizeof(text), "Clock unknown until a cell is heard");
        ls_safe_line(sf,left,y++,text,status.ppm_known?(status.ppm_applied?green:yellow):faint);
        if(same_setup && (status.plateaus || status.candidates)) {
            LS_SNPRINTF(t_scr_cell_s_u_carriers_u, text,sizeof(text),"%s: %u carriers / %u points to search",status.gated?"GATED":"FULL",status.plateaus,
                status.candidates);
        } else snprintf(text,sizeof(text),"%s search",status.gated?"GATED":"FULL");
        ls_safe_line(sf,left,y++,text,white);
    }
    cell_report_status(text,sizeof(text));ls_safe_line(sf,left,y++,text,cyan);

    /* The chart takes what the lines under it leave. */
    const int below=wide?0:lte?4+(int)shown_n:3+(same_setup && status.rows?1+(int)status.rows:0);
    int chart_h=left.y+left.h-y-4-below;
    if(chart_h<9)chart_h=left.y+left.h-y-3>=9?9:left.y+left.h-y-3;
    if(chart_h>=8) {
        tui_rect chart=tui_rect_make(left.x+1,y+1,left.w-2,chart_h);
#if LS_TUI_HAS_COMPACT
        /* Asked once: ls_dui_desk() is false inside the art, so asking again skips the end. */
        const bool art=ls_dui_desk();
        if(art)ls_dui_art_begin(sf,chart,true);
#endif
        draw_chart(sf,chart,&status,lte,same_setup,band);
#if LS_TUI_HAS_COMPACT
        if(art)ls_dui_art_end();
#endif
        y=chart.y+chart.h+1;
    }
    int last=(wide?right.y+right.h:left.y+left.h)-4;
    int top=wide?right.y:y;
    if(lte) {
        LS_SNPRINTF(t_scr_cell_u_cells_u_searched, text,sizeof(text),"%u cells / %u searched / %u usable / %u discarded",same_setup?status.lte_count:0,
            same_setup?status.lte_attempted:0,same_setup?status.lte_usable:0,same_setup?status.lte_discarded:0);
        ls_safe_line(sf,wide?right:left,top++,text,cyan);
        if(same_setup && status.mib_tried) {
            LS_SNPRINTF(t_scr_cell_mib_u_of_u, text,sizeof(text),"MIB %u of %u decoded",status.mib_done,status.mib_tried);
            ls_safe_line(sf,wide?right:left,top++,text,white);
        }
        if(shown_n)top=draw_cells(sf,wide?right:left,top,last);
        else {table_area=tui_rect_make(0,0,0,0);ls_safe_line(sf,wide?right:left,top++,LS_TEXT(t_scr_cell_waiting_for_repeated_cell, "No cell on this band yet"),faint);}
        if(top<=last+1 && status.lr)ls_safe_line(sf,wide?right:left,top++,LS_TEXT(t_scr_cell_pci_power_bandwidth_only, "Operator and cell number need HIGH RATE."),white);
    } else {
        table_area=tui_rect_make(0,0,0,0);
        snprintf(text,sizeof(text),"%s | %s | %s",status.baseline && same_setup?(status.baseline_saved?"SD BASELINE":"RAM BASELINE"):"BASELINE NEEDED",manual_site?"LOCAL":fix?"GPS FIX":"GPS NO FIX",status.busy?(status.quiet?"IMU QUIET":"MOTION/IMU STALE"):"READY");
        /* Only when it is not the usual gain: a baseline is per gain. */
        if(status.gain!=CELL_GAIN)snprintf(text+strlen(text),sizeof(text)-strlen(text)," | %.1f dB",status.gain/10.);
        ls_safe_line(sf,wide?right:left,top++,text,cyan);
        LS_SNPRINTF(t_scr_cell_u_passes_u_persistent, text,sizeof(text),"%u passes  /  %u persistent changes  /  %.1fs",status.passes,status.changed,status.elapsed_ms/1000.);
        if(top<body.y+body.h-2)ls_safe_line(sf,wide?right:left,top++,text,status.changed?yellow:white);   /* not under the note */
        if(same_setup && status.rows && top<last)   /* a header over rows, not over nothing */
            ls_safe_line(sf,wide?right:left,top++,LS_TEXT(t_scr_cell_mhz_dbfs_rise_persistent, "MHz        dBFS   rise   persistent"),faint);
        for(unsigned i=0;same_setup && i<status.rows && top<=last;i++) {
            char delta[12];if(status.compared)snprintf(delta,sizeof(delta),"%+d",status.row[i].delta);else snprintf(delta,sizeof(delta),"--");
            LS_SNPRINTF(t_scr_cell_9_3f_4d_4s, text,sizeof(text),"%9.3f  %4d   %4s   %s",status.row[i].hz/1e6,status.row[i].power,delta,status.row[i].flagged?"REVIEW":"-");
            ls_safe_line(sf,wide?right:left,top++,text,status.row[i].flagged?yellow:white);
        }
    }
    ls_safe_line(sf,body,body.y+body.h-2,LS_TEXT(t_scr_cell_rf_changes_do_not, "RF changes do not prove a simulator."),yellow);
    /* LOAD, SITE, HOME, REPORT, LTE, HIGH RATE and RADIO are OPTIONS rows
       now, and still answer D G H T E P R. */
    ls_btn_t buttons[]={
        /* Idle, START is always the power survey (E is the LTE search); it
           said "search" after an LTE pass and then ran a survey. */
        {status.busy?"STOP":"START",status.busy && lte?"search":"survey",'S',status.busy,false},
        {"BAND","range",'B',false,status.busy},
        {"LEARN","x3",'L',false,status.busy},
        {"CELLS","list",'N',false,false},
        options_button(),
    };
    if(!ls_dui_desk())ls_btn_bar_radio(sf, tui_rect_make(area.x,area.y+area.h-controls,area.w,controls), buttons, 5, focus, LS_BTN_SLOT_SCREEN,
                                       LS_BTN_RADIO_APP, 0, NULL);
}
static const int HRF_ACT[4]={0,1,2,4};
static void bar_action(int i)
{
    if(cell_list_open() && (cell_performance_active() || !survey_view)){if(i<4)cell_action(i);}
    else if(cell_performance_active()){if(i<4)action(HRF_ACT[i]);}
    else if(survey_view){if(i<5)action(BAR_ACT[i]);}
    else if(i<4)action(LIST_ACT[i]);
}
static void draw(tui_surface *sf,tui_rect area)
{
    if (cell_monitor_receiver_closing()) {
        (void)ls_rf_aux_begin(area,-1,cell_monitor_gain_owner());
        ls_panel_box(sf,area,"CELL WATCH",TUI_CYAN);
        ls_safe_line(sf,area,area.y+2,"Receiver closing",TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        return;
    }
    tui_rect body=ls_rf_aux_begin(area,cell_performance_active() || status.busy || on_lr() ? -1 : LS_RSEL_CELL,cell_monitor_gain_owner());
    draw_cell(sf,body);
    ls_rf_aux_draw(sf,area);
}

static bool key(ls_tk_t k,char ch)
{
    if(k==LS_TK_ESC) {
        if(ls_rf_aux_key(cell_monitor_gain_owner(),k,ch))return true;
#if LS_TUI_HAS_COMPACT
        if(ls_tui_compact() && s_dab.d==&DAB && s_dab.menu.pop.open){ls_dab_close();return true;}
#endif
        return cell_list_close_reads();  /* otherwise the router leaves the app */
    }
    if(cell_monitor_receiver_closing())return false;
    if (ls_rf_aux_key(cell_monitor_gain_owner(),k,ch)) return true;
    const bool high=cell_performance_active(),list=high || !survey_view;
#if LS_TUI_HAS_COMPACT
    if(!high && ls_tui_compact()) {
        if(ls_dab_key(&DAB,k,ch))return true;
        if(list && cell_list_desk_key(k,ch))return true;
        const char *p=k==LS_TK_CHAR && ch && list?strchr("wgk",ch|32):NULL;
        if(p){cell_action((int)(p-"wgk")+1);return true;}
        if(k!=LS_TK_CHAR)return false;
    } else
#endif
    if(k==LS_TK_ENTER && focus>=0 && ls_btn_enabled(slot,focus)) {bar_action(focus);return true;}
    if(list && cell_list_key(k,ch)){focus=-1;return true;}
    if(ls_btn_navigate(k,&slot,&focus,false)) return true;
    if(k!=LS_TK_CHAR)return false;
    if(ch>='A' && ch<='Z')ch+='a'-'A';
    if(list && cell_list_open() && !ls_tui_compact()) {
        const char *p=ch?strchr("qwgk",ch):NULL;
        if(p)cell_action((int)(p-"qwgk"));
        return p!=NULL;
    }
    if(high) {
        const char *p=strchr("scbvoh",ch);
        if(ch && p){action((int)(p-"scbvoh"));return true;}
        return false;
    }
    if(ch=='n' || (ch=='v' && !survey_view)){action(11);return true;}
    if(ch=='x' && radios_key.w && ls_radios_open){ls_radios_open();return true;}
    if(ch=='r'){action(9);return true;}
    if(ch=='o'){action(10);return true;}
    const char *p=strchr(KEY_ACT,ch);
    if(ch && p){action((int)(p-KEY_ACT));return true;}
    return false;
}
static bool touch(int col,int row)
{
    if(cell_monitor_receiver_closing())return false;
    if (ls_rf_aux_touch(cell_monitor_gain_owner(),col,row)) return true;
    const bool high=cell_performance_active(),list=high || !survey_view;
#if LS_TUI_HAS_COMPACT
    if(!high && ls_tui_compact())return ls_dab_touch(&DAB,col,row) || (list && cell_list_desk_touch(col,row));
#endif
    int i=ls_btn_hit(col,row);
    if(i<0 && ls_tui_is_square() && !list)for(int k=0;k<3;k++)if(tui_rect_contains(sq_hit[k],col,row)) {
        const bool gone=!status.busy && ls_rsel_absent(LS_RSEL_SDR_RTL);
        action(gone && k==2?11:gone && k==0?9:k);
        return true;
    }
    if(i>=0){bar_action(i);return true;}
    if(!high && radios_key.w && tui_rect_contains(radios_key,col,row) && ls_radios_open){ls_radios_open();return true;}
    if(list)return cell_list_touch(col,row);
    if(table_area.h && tui_rect_contains(table_area,col,row)){action(11);return true;}
    return false;
}
bool ls_cell_value_busy(ls_val_t *out)
{out->kind=LS_VAL_BOOL;if(cell_performance_active()){static EXT_RAM_BSS_ATTR cell_iq_status_t iq;cell_iq_get_status(&iq);out->i=iq.busy;}else {cell_status_t s;cell_monitor_get(&s);out->i=s.busy;}return true;}
bool ls_cell_value_changed(ls_val_t *out)
{if(cell_performance_active())return false;cell_status_t s;cell_monitor_get(&s);if(!s.compared)return false;out->kind=LS_VAL_INT;out->i=s.changed;return true;}
bool ls_cell_value_frequency(ls_val_t *out)
{if(cell_performance_active()){static EXT_RAM_BSS_ATTR cell_iq_status_t iq;cell_iq_get_status(&iq);if(!iq.busy || !iq.active_hz)return false;out->kind=LS_VAL_FLOAT;out->f=iq.active_hz/1e6f;return true;}cell_status_t s;cell_monitor_get(&s);if(!s.busy || !s.frequency)return false;out->kind=LS_VAL_FLOAT;out->f=s.frequency/1e6f;return true;}
/* The square glass: the next sheet of a cell, the next tab of the list. */
static bool swipe(int dx,int dy,int col,int row)
{
    (void)dy;(void)col;(void)row;
    if(!dx || (survey_view && !cell_performance_active()))return false;
    focus=-1;
    return cell_list_turn(dx<0?1:-1);
}
ls_act_status_t ls_cell_action_start(const ls_args_t *in,ls_val_t *out)
{(void)in;(void)out;if(!opened || cell_monitor_receiver_closing())return LS_ACT_BUSY;return (cell_performance_active()?cell_iq_auto_begin(hrf_plan,band,hrf_frequency):request(survey_view?CELL_WATCH:search_all?CELL_LTE_ALL:CELL_LTE))?LS_ACT_OK:LS_ACT_BUSY;}
ls_act_status_t ls_cell_action_stop(const ls_args_t *in,ls_val_t *out)
{(void)in;(void)out;cell_iq_stop();cell_monitor_stop();return LS_ACT_OK;}
#if !LS_MODULE_BUILD
void ls_cell_publish(void)
{
    ls_value_publish("cell.busy","",ls_cell_value_busy);
    ls_value_publish("cell.changed_bins","bins",ls_cell_value_changed);
    ls_value_publish("cell.frequency","MHz",ls_cell_value_frequency);
    ls_action_register("cell.start","",LS_CAP_TUNE,ls_cell_action_start,LS_TEXT(t_scr_cell_start_visible_cell_mode, "start visible CELL mode; open CELL first"));
    ls_action_register("cell.stop","",LS_CAP_TUNE,ls_cell_action_stop,LS_TEXT(t_scr_cell_stop_all_cell_workers, "stop all CELL workers"));
}
#endif
const ls_tui_screen_t ls_scr_cell={
    .name="CELL WATCH",.hint=mode_hint,
    .enter=enter,.leave=leave,.draw=draw,.key=key,.touch=touch,.swipe=swipe,.diff_switch=true,
};
