#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_deskframe.h"
#include "../../ls_radio_panel.h"
#include "../../ls_field.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_motion.h"
#include "ls_mixrf.h"
#include "ls_mixrf_control.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include "ls_textpack.h"

static int button_focus=-1, button_slot;
extern const ls_tui_screen_t ls_scr_nfc;
static bool card_suite;
static ls_mixrf_status_t state;
static uint32_t frequency=433920000;
static bool enabled;
static bool scan_enabled,view_24,view_nfc,nfc_enabled;
static float trace[48];
static uint32_t last_samples;
static char feedback[64];
static char hint[96];
static bool provider(ls_field_sample_t *out)
{
    ls_mixrf_status_t s;ls_mixrf_snapshot(&s);
    if(!s.receiving)return false;
    out->frequency=s.frequency;out->packets=0;
    out->rssi=s.rssi;out->snr=NAN;out->signal_valid=true;out->radio_valid=true;
    return true;
}
static bool provider_24(ls_field_sample_t *out)
{
    ls_mixrf_status_t s;ls_mixrf_snapshot(&s);
    if(!s.scanning || !s.sweeps)return false;
    out->frequency=2400000000u+(uint32_t)s.channel*1000000u;
    out->packets=0;out->rssi=out->snr=NAN;
    out->signal_valid=false;out->radio_valid=true;
    return true;
}
static bool provider_nfc(ls_field_sample_t *out)
{
    ls_mixrf_status_t s;ls_mixrf_snapshot(&s);
    if(!(s.nfc_watching && s.nfc_samples) && !(s.card_scanning && s.card_polls))return false;
    out->frequency=13560000;out->packets=0;out->rssi=out->snr=NAN;
    out->signal_valid=false;out->radio_valid=true;return true;
}
static void band_done(int i)
{
    static const uint32_t hz[]={315000000,433920000,868350000,915000000};
    if(i<0 || i>3)return;
    ls_mixrf_snapshot(&state);
    if(state.cc_owner!=LS_MIXRF_OWNER_NONE && state.cc_owner!=LS_MIXRF_OWNER_MONITOR) {
        snprintf(feedback,sizeof(feedback),"%s",ls_mixrf_cc_refusal(&state));return;
    }
    if(enabled && !ls_mixrf_receive(true,hz[i])) {
        ls_mixrf_snapshot(&state);snprintf(feedback,sizeof(feedback),"%s",ls_mixrf_cc_refusal(&state));return;
    }
    frequency=hz[i];
}
/* OPTIONS holds the CC1101 receive band. */
static const char *const BAND_NAME[]={"315 MHz","433.920 MHz","868.350 MHz","915 MHz"};
static const uint32_t BAND_HZ[]={315000000,433920000,868350000,915000000};
static int o_band(const ls_opt_t *o){(void)o;for(int i=0;i<4;i++)if(BAND_HZ[i]==frequency)return i;return -1;}
static void o_set_band(const ls_opt_t *o,int v){(void)o;band_done(v);}
static void o_band_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%.3f MHz",frequency/1e6);}
/* RADIO picks which of the board's three radios the view shows. */
static ls_rsel_radio_t viewed(void) { return view_nfc?LS_RSEL_NFC:view_24?LS_RSEL_NRF24:LS_RSEL_CC1101; }
/* The one list, for every view: the band row says when it does not apply,
   and the keys that left the face (PROBE, CARDS, STOP ALL, RADIO) are rows
   that run what their letters run. */
static void action(int i);
static void o_action(const ls_opt_t *o){action(o->arg);}
static const char *o_band_why(const ls_opt_t *o){(void)o;return viewed()==LS_RSEL_CC1101?NULL:"Sub-GHz view only";}
static const char *o_probe_why(const ls_opt_t *o){(void)o;return state.busy||state.receive_requested||state.scan_requested||state.card_requested||state.nfc_requested?"Stop the radios first":NULL;}
static const char *o_cards_why(const ls_opt_t *o){(void)o;return !state.nfc||state.busy?"NFC reader unavailable":NULL;}
static const char *o_stop_why(const ls_opt_t *o){(void)o;return state.receive_requested||state.scan_requested||state.card_requested||state.nfc_requested?NULL:"Nothing running";}
static const ls_opt_t OPT_MIXRF[]={
    {.label="RECEIVE BAND",.kind=LS_OPT_CYCLE,.names=BAND_NAME,.n=4,.get=o_band,.set=o_set_band,.show=o_band_show,.why_not=o_band_why},
    {.label="PROBE RADIOS",.kind=LS_OPT_ACTION,.arg=0,.act=o_action,.why_not=o_probe_why},
    {.label="NFC CARDS",.kind=LS_OPT_ACTION,.arg=2,.act=o_action,.leaves=true,.why_not=o_cards_why},
    {.label="STOP ALL",.kind=LS_OPT_ACTION,.arg=7,.act=o_action,.why_not=o_stop_why},
    {.label="RADIO",.kind=LS_OPT_ACTION,.arg=8,.act=o_action,.leaves=true}};
static const ls_opt_ctx_t CTX_MIXRF={.name="MIX-RF",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(OPT_MIXRF),.tag="MONITOR"};
static const ls_opt_ctx_t *mixrf_options(void) { return &CTX_MIXRF; }
static void radio_chosen(ls_rsel_radio_t r)
{
    view_24=r==LS_RSEL_NRF24;
    view_nfc=r==LS_RSEL_NFC;
}
static void cards_open(void)
{
    ls_mixrf_snapshot(&state);
    if(!state.nfc || state.busy){LS_SNPUTS(t_scr_mixrf_nfc_reader_unavailable_use, feedback, sizeof(feedback), "NFC reader unavailable; use PROBE");return;}
    card_suite=true;ls_scr_nfc.enter();
    LS_SNPUTS(t_scr_mixrf_i_scan_r_read, hint, sizeof(hint), "I scan  R read  A/B keys  S save  J mark  Esc back");
}
static void nfc_mode(int i)
{
    ls_mixrf_card_scan(false);ls_mixrf_nfc_watch(false);
    bool ok=true;
    if(i==1)ok=ls_mixrf_card_scan(true);
    if(i==2)ok=ls_mixrf_nfc_watch(true);
    radio_chosen(LS_RSEL_NFC);ls_rsel_set(LS_RSEL_MIXRF,LS_RSEL_NFC);
    /* With no keyboard (or a busy reader) the start fails: say so, rather
       than showing the NFC OFF banner as if it had been asked for. */
    if(!ok)LS_SNPUTS(t_scr_mixrf_nfc_reader_unavailable_use, feedback, sizeof(feedback), "NFC reader unavailable; use PROBE");
}
static void action(int i)
{
    feedback[0]=0;
    if(i==3 && (view_nfc?!((state.nfc_watching && state.nfc_samples) || (state.card_scanning && state.card_polls)):view_24?!(state.scanning && state.sweeps):!state.receiving))return;
    if(i==0)ls_mixrf_start();
    else if(i==1) {bool on=!enabled;if(ls_mixrf_receive(on,frequency))enabled=on;
        else {ls_mixrf_snapshot(&state);snprintf(feedback,sizeof(feedback),"%s",ls_mixrf_cc_refusal(&state));}}
    else if(i==2) {cards_open();}
    else if(i==3 && view_nfc && state.card_scanning) {
        char text[192];LS_SNPRINTF(t_scr_mixrf_nfc_a_detector_s, text,sizeof(text),"NFC-A detector: %s, last ATQA %04X; %lu polls, %lu valid responses. Card UID and sectors not read.",state.card_present?"card present":"no current response",state.card_atqa,(unsigned long)state.card_polls,(unsigned long)state.card_hits);
        bool ok=ls_field_mark_radio(LS_TEXT(t_scr_mixrf_nfc_card_observation, "NFC card observation"),text,LS_FIELD_NFC,13560000,0);
        snprintf(feedback,sizeof(feedback),"%s",ok?"Note queued; check Journal save status":"Journal busy");
    } else if(i==3 && view_nfc) {
        char text[128];LS_SNPRINTF(t_scr_mixrf_passive_nfc_field_s, text,sizeof(text),"Passive NFC field %s; %lu sampled arrivals.",state.nfc_field?"present":"absent",(unsigned long)state.nfc_events);
        bool ok=ls_field_mark_radio(LS_TEXT(t_scr_mixrf_nfc_field_observation, "NFC field observation"),text,LS_FIELD_NFC,13560000,0);
        snprintf(feedback,sizeof(feedback),"%s",ok?"Note queued; check Journal save status":"Journal busy");
    } else if(i==3 && view_24 && state.sweeps) {
        unsigned peak=0;
        for(unsigned n=1;n<LS_MIXRF_CHANNELS;n++)if(state.occupancy[n]>state.occupancy[peak])peak=n;
        char text[192];LS_SNPRINTF(t_scr_mixrf_2_4_ghz_energy, text,sizeof(text),"2.4 GHz energy survey: %lu sweeps, %lu threshold hits. "
            "Highest recent activity at %u MHz: %u%% of smoothed samples. RPD threshold about -64 dBm; no packets decoded.",
            (unsigned long)state.sweeps,(unsigned long)state.energy_hits,2400+peak,state.occupancy[peak]*100/255);
        bool ok=ls_field_mark_radio("2.4 GHz observation",text,LS_FIELD_NRF24,2400000000u+peak*1000000u,0);
        snprintf(feedback,sizeof(feedback),"%s",ok?"Note queued; check Journal save status":"Journal busy");
    } else if(i==3 && state.receiving) {
        char text[160];LS_SNPRINTF(t_scr_mixrf_cc1101_channel_energy_at, text,sizeof(text),"CC1101 channel energy at %.4f MHz: approximately %.1f dBm. "
            "Receiver estimate, not calibrated; no packet decoded.",state.frequency/1e6,state.rssi);
        bool ok=ls_field_mark_radio("CC1101 observation",text,LS_FIELD_CC1101,state.frequency,0);
        snprintf(feedback,sizeof(feedback),"%s",ok?"Note queued; check Journal save status":"Journal busy");
    } else if(i==4) {bool on=!scan_enabled;if(ls_mixrf_scan(on)){scan_enabled=on;view_24=true;view_nfc=false;}
        else {ls_mixrf_snapshot(&state);snprintf(feedback,sizeof(feedback),state.scan_owner!=LS_MIXRF_OWNER_NONE?"nRF24 in use by %s":"nRF24 unavailable",ls_mixrf_owner_name(state.scan_owner));}}
    else if(i==5){ls_rsel_radio_t r=view_nfc?LS_RSEL_CC1101:view_24?LS_RSEL_NFC:LS_RSEL_NRF24;radio_chosen(r);ls_rsel_set(LS_RSEL_MIXRF,r);}
    else if(i==6){ls_picker_open(LS_TEXT(t_scr_mixrf_nfc_observation_mode, "NFC OBSERVATION MODE"),nfc_mode);
        ls_picker_add("OFF","No NFC observation");ls_picker_add("SCAN",LS_TEXT(t_scr_mixrf_active_nfc_a_card, "Active NFC-A card requests"));
        ls_picker_add("FIELD",LS_TEXT(t_scr_mixrf_passive_external_reader_field, "Passive external reader field"));
        ls_picker_select(state.nfc_requested?2:state.card_requested?1:0);}
    else if(i==7){ls_mixrf_receive(false,frequency);ls_mixrf_scan(false);ls_mixrf_nfc_watch(false);ls_mixrf_card_scan(false);enabled=scan_enabled=nfc_enabled=false;}
    else if(i==8)ls_rsel_open(LS_RSEL_MIXRF,radio_chosen);
    else if(i==9)ls_opt_open(mixrf_options());
}
/* ------------------------------------------------------------ the deck --
   The keyboard's three radios as modules on its bus, each under its own
   antenna: the CC1101's whip, the nRF24's PCB meander, the NFC loop. A
   module is faint until PROBE finds it, cyan when found, green while it
   works, yellow while another app holds it. Waves at an antenna come only
   from a reading: the CC1101's RSSI, the nRF24's busiest channel, a reader
   field or a card. 10 rows. */
#define DECK_H 10
#define FALL_ROWS 16
static uint8_t fall[FALL_ROWS][LS_MIXRF_CHANNELS];   /* 2.4 GHz occupancy, a row per sweep seen */
static int fall_n;
static uint32_t fall_sweeps;
#define MA(c) TUI_ATTR((c),TUI_BLACK)
static void deck_module(tui_surface *sf,tui_rect c,int cx,int y,int kind,uint8_t ink,int waves,
                        const char *name,const char *band,const char *cap)
{
    const uint8_t wave=MA(TUI_GREEN|TUI_BRIGHT);
    if(kind==0) {                               /* a whip */
        tui_put_char(sf,c,cx,y,'o',ink);
        tui_put_char(sf,c,cx,y+1,'|',ink);tui_put_char(sf,c,cx,y+2,'|',ink);
        for(int k=1;k<=waves;k++){tui_put_char(sf,c,cx-1-k,y+(k>1),'(',wave);tui_put_char(sf,c,cx+1+k,y+(k>1),')',wave);}
    } else if(kind==1) {                        /* a PCB meander */
        tui_put_str(sf,c,cx-3,y,".-. .-.",ink);
        tui_put_str(sf,c,cx-4,y+1,"-' '-' '",ink);
        tui_put_char(sf,c,cx,y+2,'|',ink);
        for(int k=1;k<=waves;k++){tui_put_char(sf,c,cx-4-2*k,y,'(',wave);tui_put_char(sf,c,cx+3+2*k,y,')',wave);}
    } else {                                    /* a loop, seen from above */
        tui_put_str(sf,c,cx-3,y,".-----.",ink);
        tui_put_str(sf,c,cx-3,y+1,waves?"|((*))|":"|.---.|",waves?wave:ink);
        if(waves){tui_put_char(sf,c,cx-3,y+1,'|',ink);tui_put_char(sf,c,cx+3,y+1,'|',ink);}
        tui_put_str(sf,c,cx-3,y+2,"'-'-'-'",ink);
    }
    /* the module: an oblique box, 8 across, 1 deep */
    const int x=cx-4;
    for(int k=1;k<8;k++)tui_put_char(sf,c,x+k,y+3,'_',ink);
    tui_put_char(sf,c,x,y+4,'/',ink);for(int k=1;k<7;k++)tui_put_char(sf,c,x+k,y+4,'_',ink);
    tui_put_char(sf,c,x+7,y+4,'/',ink);tui_put_char(sf,c,x+8,y+4,'|',ink);
    for(int r=5;r<=7;r++){tui_put_char(sf,c,x,y+r,'|',ink);tui_put_char(sf,c,x+7,y+r,'|',ink);tui_put_char(sf,c,x+8,y+r,r<7?'|':'/',ink);}
    for(int k=1;k<7;k++)tui_put_char(sf,c,x+k,y+7,'_',ink);
    tui_put_str(sf,c,x+1+(6-(int)strlen(name))/2,y+5,name,ink==LS_ATTR_FAINT?ink:MA(TUI_WHITE|TUI_BRIGHT));
    tui_put_str(sf,c,x+1+(6-(int)strlen(band))/2,y+6,band,ink);
    tui_put_char(sf,c,cx,y+8,'+',ink);
    tui_put_str(sf,c,cx-(int)strlen(cap)/2,y+9,cap,ink);
}
static void draw_deck(tui_surface *sf,tui_rect c,int y)
{
    const int sw=(c.w-4)/3,x0=c.x+2;
    const uint8_t bus=state.power?MA(TUI_GREEN):state.keyboard?MA(TUI_YELLOW):LS_ATTR_FAINT;
    tui_hline(sf,c,x0+sw/2,y+8,sw*2+1,'=',bus);
    bool held=state.cc_owner!=LS_MIXRF_OWNER_NONE && state.cc_owner!=LS_MIXRF_OWNER_MONITOR;
    char cap[3][16],band[8];
    /* CC1101: the whip, its waves from the RSSI */
    uint8_t ink=!state.cc?LS_ATTR_FAINT:held?MA(TUI_YELLOW|TUI_BRIGHT):state.receiving?MA(TUI_GREEN|TUI_BRIGHT):MA(TUI_CYAN);
    int w=0;
    if(state.receiving && isfinite(state.rssi)) w=state.rssi>-60?3:state.rssi>-85?2:state.rssi>-105?1:0;
    snprintf(band,sizeof(band),"%.2f",(state.receive_requested?state.frequency:frequency)/1e6);
    if(held)snprintf(cap[0],sizeof(cap[0]),"held");
    else if(state.receiving)snprintf(cap[0],sizeof(cap[0]),"%.0f dBm",state.rssi);
    else snprintf(cap[0],sizeof(cap[0]),"%s",state.cc?"idle":"--");
    deck_module(sf,c,x0+sw/2,y,0,ink,w,"CC1101",band,cap[0]);
    /* nRF24: the meander, its waves from the busiest channel */
    ink=!state.nrf?LS_ATTR_FAINT:state.scanning?MA(TUI_GREEN|TUI_BRIGHT):MA(TUI_CYAN);
    unsigned peak=0;
    for(int i=0;i<LS_MIXRF_CHANNELS;i++)if(state.occupancy[i]>peak)peak=state.occupancy[i];
    w=state.scanning && state.sweeps?(peak>170?3:peak>85?2:peak>0?1:0):0;
    if(state.scanning)snprintf(cap[1],sizeof(cap[1]),"%u MHz",2400+state.channel);
    else snprintf(cap[1],sizeof(cap[1]),"%s",state.nrf?"idle":"--");
    deck_module(sf,c,x0+sw+sw/2,y,1,ink,w,"NRF24","2.4GHz",cap[1]);
    /* NFC: the loop, lit by a field or a card */
    const bool on=state.nfc_watching||state.card_scanning;
    const bool hit=(state.nfc_watching && state.nfc_field)||(state.card_scanning && state.card_present);
    ink=!state.nfc?LS_ATTR_FAINT:on?MA(TUI_GREEN|TUI_BRIGHT):MA(TUI_CYAN);
    snprintf(cap[2],sizeof(cap[2]),"%s",!state.nfc?"--":hit?(state.card_present?"CARD":"FIELD"):on?"watch":"idle");
    deck_module(sf,c,x0+2*sw+sw/2,y,2,ink,hit?1:0,"NFC","13.56",cap[2]);
    /* the bus ends at the keyboard's connector */
    const int kx=x0+2*sw+sw/2+1;
    if(kx+6<c.x+c.w-1) {
        tui_hline(sf,c,kx,y+8,c.x+c.w-2-kx-4,'=',bus);
        tui_put_str(sf,c,c.x+c.w-6,y+8,"[KB]",state.keyboard?MA(TUI_WHITE|TUI_BRIGHT):LS_ATTR_FAINT);
    }
}
/* The level a chart row stands for, coloured low to high. */
static uint8_t ramp(float level)
{
    return level>0.66f?MA(TUI_RED|TUI_BRIGHT):level>0.4f?MA(TUI_YELLOW|TUI_BRIGHT):MA(TUI_GREEN|TUI_BRIGHT);
}
/* Sub-GHz: RSSI history on a dBm grid, shaded under the line. */
static void chart_energy(tui_surface *sf,tui_rect c,int top,int bottom)
{
    const int x0=c.x+7,w=c.x+c.w-2-x0,h=bottom-top;
    if(w<8 || h<4)return;
    static const struct {int dbm;const char *s;} GRID[]={{-20,"-20"},{-45,"-45"},{-70,"-70"},{-95,"-95"},{-120,"-120"}};
    for(int g=0;g<5;g++) {
        const int y=bottom-(int)((GRID[g].dbm+120)/100.0f*h+0.5f);
        tui_put_str(sf,c,c.x+2,y,GRID[g].s,LS_ATTR_DIM);
        for(int x=0;x<w;x+=2)tui_put_char(sf,c,x0+x,y,g==4?'-':'.',LS_ATTR_FAINT);
    }
    tui_put_str(sf,c,c.x+2,top-1,"dBm",LS_ATTR_DIM);
    if(!last_samples) {
        const char *m=enabled?" waiting for the first sample ":" MONITOR is off: M starts the CC1101 ";
        tui_put_str(sf,c,x0+(w-(int)strlen(m))/2,top+h/2,m,LS_ATTR_DIM);
        return;
    }
    int prev=-1;
    for(int x=0;x<w;x++) {
        const int n=w<=48?48-w+x:x*48/w;     /* the newest sample is the last column */
        if(!isfinite(trace[n])){prev=-1;continue;}
        float level=(trace[n]+120)/100;
        if(level<0)level=0;
        if(level>1)level=1;
        const int y=bottom-(int)(level*h+0.5f);
        for(int row=y+1;row<bottom;row++)tui_put_char(sf,c,x0+x,row,row==y+1?':':'.',ls_ink_hue(MA(TUI_GREEN)));
        if(prev>=0)for(int row=(prev<y?prev:y)+1;row<(prev<y?y:prev);row++)tui_put_char(sf,c,x0+x,row,'|',ramp(level));
        tui_put_char(sf,c,x0+x,y,'*',ramp(level));
        prev=y;
    }
}
/* 2.4 GHz: occupancy bars over the band plan, and under it a fall of the
   sweeps seen while the screen was open, newest on top. */
static void chart_24(tui_surface *sf,tui_rect c,int top,int bottom)
{
    const int x0=c.x+2,w=c.w-4;
    const int hb=(bottom-top)*5/9;
    const int by=top+hb;            /* the bars' floor, then the band plan */
    if(state.sweeps!=fall_sweeps && state.scanning) {
        fall_sweeps=state.sweeps;
        memmove(fall[1],fall[0],sizeof(fall[0])*(FALL_ROWS-1));
        memcpy(fall[0],state.occupancy,sizeof(fall[0]));
        if(fall_n<FALL_ROWS)fall_n++;
    }
    for(int x=0;x<w;x++) {
        const int n=x*LS_MIXRF_CHANNELS/w,end=(x+1)*LS_MIXRF_CHANNELS/w;
        float level=0;
        for(int b=n;b<(end>n?end:n+1) && b<LS_MIXRF_CHANNELS;b++)if(state.occupancy[b]/255.0f>level)level=state.occupancy[b]/255.0f;
        const int y=by-(int)(level*hb+0.5f);
        if(state.sweeps && level>0)for(int row=y;row<by;row++)tui_put_char(sf,c,x0+x,row,row==y?'^':'|',row==y?ramp(level):MA(TUI_CYAN|TUI_BRIGHT));
        else tui_put_char(sf,c,x0+x,by-1,'.',LS_ATTR_FAINT);
    }
    /* the band plan: Wi-Fi 1/6/11 and BLE's three advertising channels */
    tui_hline(sf,c,x0,by,w,'-',LS_ATTR_DIM);
    static const struct {int mhz;const char *s;bool ble;} PLAN[]={{2402,"37",true},{2412,"1",false},{2426,"38",true},
        {2437,"6",false},{2462,"11",false},{2480,"39",true}};
    for(int i=0;i<6;i++) {
        const int x=x0+(PLAN[i].mhz-2400)*w/LS_MIXRF_CHANNELS;
        const uint8_t at=PLAN[i].ble?MA(TUI_MAGENTA|TUI_BRIGHT):MA(TUI_YELLOW|TUI_BRIGHT);
        tui_put_char(sf,c,x,by,PLAN[i].ble?'^':'+',at);
        tui_put_str(sf,c,x-(int)strlen(PLAN[i].s)/2,by+1,PLAN[i].s,at);
    }
    tui_put_str(sf,c,x0,by+2,"+ Wi-Fi channel",MA(TUI_YELLOW));
    tui_put_str(sf,c,x0+w-15,by+2,"^ BLE advert",MA(TUI_MAGENTA));
    /* the fall */
    static const char RAMP[]=" .:-=+*#";
    const int fy=by+3,rows=bottom-fy+1;
    for(int r=0;r<rows && r<FALL_ROWS;r++) {
        if(r>=fall_n){if(!fall_n && r==rows/2){const char *m=state.scanning?"waiting for a sweep":"2.4 SCAN is off: S starts the nRF24";
            tui_put_str(sf,c,x0+(w-(int)strlen(m))/2,fy+r,m,LS_ATTR_DIM);}continue;}
        for(int x=0;x<w;x++) {
            const int n=x*LS_MIXRF_CHANNELS/w,end=(x+1)*LS_MIXRF_CHANNELS/w;
            unsigned v=0;
            for(int b=n;b<(end>n?end:n+1) && b<LS_MIXRF_CHANNELS;b++)if(fall[r][b]>v)v=fall[r][b];
            const int k=(int)(v*7+254)/255;
            if(!k)continue;
            tui_put_char(sf,c,x0+x,fy+r,RAMP[k],k>5?MA(TUI_YELLOW|TUI_BRIGHT):k>3?MA(TUI_CYAN|TUI_BRIGHT):MA(TUI_CYAN));
        }
    }
}
static void enter(void)
{
    button_focus=-1;button_slot=0;card_suite=false;
    fall_n=0;fall_sweeps=0;
    radio_chosen(ls_rsel_get(LS_RSEL_MIXRF));
    LS_SNPUTS(t_scr_mixrf_m_monitor_r_radio, hint, sizeof(hint), "M monitor  S scan  N NFC  V view  J mark  O options  (P probe  C cards  X stop  R radio)");
    ls_rsel_track(LS_RSEL_MIXRF,viewed);
    ls_field_start();ls_field_watch(true);ls_field_provider(LS_FIELD_CC1101,provider);
    ls_field_provider(LS_FIELD_NRF24,provider_24);ls_field_provider(LS_FIELD_NFC,provider_nfc);ls_mixrf_start();
    feedback[0]=0;
    for(int i=0;i<48;i++)trace[i]=NAN;
    last_samples=0;
}
static void leave(void){card_suite=false;ls_field_watch(false);}
static bool key(ls_tk_t k,char c);
#if LS_TUI_HAS_COMPACT
/* ------------------------------------------------------------ desk window --
   A menu bar and one toolbar for the letters, the radios as a form, the
   receive readout on a VFD, the chart on glass. Every key the handheld face
   had is a toolbar key or a menu row. */
enum { DC_VIEW_SUB, DC_VIEW_24, DC_VIEW_NFC, DC_NFC_OFF, DC_NFC_SCAN, DC_NFC_FIELD, DC_BAND };
static const char *const DESK_MENUS[]={"Radio","View"};
static void desk_cmd(int n)
{
    if(n>=DC_VIEW_SUB && n<=DC_VIEW_NFC) {
        const ls_rsel_radio_t r=n==DC_VIEW_NFC?LS_RSEL_NFC:n==DC_VIEW_24?LS_RSEL_NRF24:LS_RSEL_CC1101;
        radio_chosen(r);ls_rsel_set(LS_RSEL_MIXRF,r);
    } else if(n>=DC_NFC_OFF && n<=DC_NFC_FIELD) nfc_mode(n-DC_NFC_OFF);
    else if(n>=DC_BAND && n<DC_BAND+4) band_done(n-DC_BAND);
}
static void desk_fill(int which,ls_dui_menu_t *m)
{
    const bool held=state.cc_owner!=LS_MIXRF_OWNER_NONE && state.cc_owner!=LS_MIXRF_OWNER_MONITOR;
    const bool any=state.receive_requested||state.scan_requested||state.card_requested||state.nfc_requested;
    if(which==0) {
        ls_dui_menu_item(m,"Sub-GHz monitor","M",'m',(enabled?LS_DUI_CHECK:0)|(!state.cc||held?LS_DUI_OFF:0));
        ls_dui_menu_item(m,"2.4 GHz energy scan","S",'s',(scan_enabled?LS_DUI_CHECK:0)|(!state.nrf||state.busy?LS_DUI_OFF:0));
        ls_dui_menu_rule(m);
        const int nfc_off=!state.nfc||state.busy?LS_DUI_OFF:0;
        ls_dui_menu_item(m,"NFC: off",NULL,LS_DF_CMD+DC_NFC_OFF,(!state.card_requested&&!state.nfc_requested?LS_DUI_CHECK:0)|nfc_off);
        ls_dui_menu_item(m,"NFC: scan for cards","N",LS_DF_CMD+DC_NFC_SCAN,(state.card_requested?LS_DUI_CHECK:0)|nfc_off);
        ls_dui_menu_item(m,"NFC: watch a reader's field","F",LS_DF_CMD+DC_NFC_FIELD,(state.nfc_requested?LS_DUI_CHECK:0)|nfc_off);
        ls_dui_menu_item(m,"NFC cards workbench...","C",'c',o_cards_why(NULL)?LS_DUI_OFF:0);
        ls_dui_menu_rule(m);
        for(int i=0;i<4;i++) ls_dui_menu_item(m,BAND_NAME[i],NULL,LS_DF_CMD+DC_BAND+i,BAND_HZ[i]==frequency?LS_DUI_CHECK:0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Mark a note","J",'j',(view_nfc?!((state.nfc_watching && state.nfc_samples)||(state.card_scanning && state.card_polls)):view_24?!(state.scanning && state.sweeps):!state.receiving)?LS_DUI_OFF:0);
        ls_dui_menu_item(m,"Probe the radios","P",'p',o_probe_why(NULL)?LS_DUI_OFF:0);
        ls_dui_menu_item(m,"Stop all","X",'x',any?0:LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Radio...","R",'r',0);
        ls_dui_menu_item(m,"Options...","O",'o',0);
    } else {
        ls_dui_menu_item(m,"Sub-GHz (CC1101)",NULL,LS_DF_CMD+DC_VIEW_SUB,!view_24&&!view_nfc?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,"2.4 GHz (nRF24)",NULL,LS_DF_CMD+DC_VIEW_24,view_24?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,"NFC 13.56 MHz",NULL,LS_DF_CMD+DC_VIEW_NFC,view_nfc?LS_DUI_CHECK:0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Next view","V",'v',0);
    }
}
static const ls_df_app_t DESK={DESK_MENUS,2,desk_fill,key,desk_cmd,TUI_CYAN};
static uint8_t dink(int role,uint8_t fb){return ls_ink(role,fb);}
static void desk_chart(tui_surface *sf,tui_rect g)
{
    const uint8_t dim=TUI_ATTR(TUI_WHITE,TUI_BLACK);
    if(view_nfc) {
        const char *banner=state.card_present?"CARD DETECTED":state.card_scanning?"Move the card slowly; hold it a second":
            state.nfc_watching?(state.nfc_field?"External reader field present":"Waiting for a reader field"):"NFC detector off";
        tui_put_str(sf,g,g.x+1,g.y,banner,state.card_present?TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK):dim);
        if(state.nfc_requested || g.h<4)return;
        const int width=g.w-6,bottom=g.y+g.h-1;
        int rows=g.h-2;
        if(rows>LS_MIXRF_CARD_HISTORY)rows=LS_MIXRF_CARD_HISTORY;
        for(int age=0;age<rows;age++) {
            const int y=bottom-age;
            tui_put_char(sf,g,g.x+1,y,age?'|':'>',LS_ATTR_DIM);
            if(age>=state.card_count)continue;
            const int i=(state.card_head+LS_MIXRF_CARD_HISTORY-1-age)%LS_MIXRF_CARD_HISTORY;
            const unsigned result=state.card_result[i];
            const uint8_t color=result==3?TUI_GREEN:result==2?TUI_WHITE:result==1?TUI_YELLOW:TUI_CYAN;
            const int fill=state.card_level[i]*width/15;
            for(int x=0;x<width;x++)
                tui_put_char(sf,g,g.x+3+x,y,x<fill?(age<3?'#':':'):'.',x<fill?TUI_ATTR(color|TUI_BRIGHT,TUI_BLACK):LS_ATTR_DIM);
            tui_put_char(sf,g,g.x+g.w-2,y,result==3?'C':result==2?'R':result==1?'!':'-',TUI_ATTR(color|TUI_BRIGHT,TUI_BLACK));
        }
        return;
    }
    const bool have=view_24?state.sweeps!=0:last_samples!=0;
    if(!have) {
        tui_put_str(sf,g,g.x+2,g.y+g.h/2,view_24?"No sweeps yet. 2.4 Scan starts the survey.":"No samples yet. Monitor starts the receiver.",dim);
        return;
    }
    const int bottom=g.y+g.h-1,height=g.h-1;
    for(int x=0;x<g.w-2;x++) {
        const int n=x*(view_24?LS_MIXRF_CHANNELS:48)/(g.w-2);
        if(!view_24 && !isfinite(trace[n]))continue;
        float level=view_24?state.occupancy[n]/255.0f:(trace[n]+120)/100;
        if(view_24) {
            const int end=(x+1)*LS_MIXRF_CHANNELS/(g.w-2);
            for(int bin=n+1;bin<end;bin++) if(state.occupancy[bin]/255.0f>level)level=state.occupancy[bin]/255.0f;
        }
        if(level<0)level=0;
        if(level>1)level=1;
        const int y=bottom-(int)(level*height);
        if(view_24) for(int row=y;row<=bottom;row++) tui_put_char(sf,g,g.x+1+x,row,'|',TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
        else tui_put_char(sf,g,g.x+1+x,y,'*',TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
    }
}
static void desk_draw(tui_surface *sf,tui_rect a)
{
    const bool held=state.cc_owner!=LS_MIXRF_OWNER_NONE && state.cc_owner!=LS_MIXRF_OWNER_MONITOR;
    const tui_rect body=ls_df_begin(sf,a,&DESK,true);
    char line[96];
    ls_df_tool(sf,enabled?"Monitor ON":"Monitor",'m',enabled,!state.cc||held,TUI_GREEN);
    ls_df_tool(sf,scan_enabled?"2.4 Scan ON":"2.4 Scan",'s',scan_enabled,!state.nrf||state.busy,TUI_CYAN);
    ls_df_tool(sf,state.nfc_requested?"NFC FIELD":nfc_enabled?"NFC SCAN":"NFC",'n',nfc_enabled||state.nfc_requested,!state.nfc||state.busy,TUI_MAGENTA);
    ls_df_gap();
    ls_df_tool(sf,view_nfc?"View: NFC":view_24?"View: 2.4 GHz":"View: Sub-GHz",'v',false,false,TUI_CYAN);
    ls_df_tool(sf,"Mark",'j',false,view_nfc?!((state.nfc_watching && state.nfc_samples)||(state.card_scanning && state.card_polls)):view_24?!(state.scanning && state.sweeps):!state.receiving,TUI_YELLOW);
    ls_df_gap();
    ls_df_tool(sf,"Probe",'p',false,o_probe_why(NULL)!=NULL,TUI_CYAN);
    ls_df_tool(sf,"Stop all",'x',false,!(state.receive_requested||state.scan_requested||state.card_requested||state.nfc_requested),TUI_RED);
    ls_df_tool(sf,"Options",'o',false,false,TUI_CYAN);
    /* Left: the radios and what they do; right: the chart. */
    int lw=body.w*2/5;
    if(lw<36)lw=36;
    if(lw>48)lw=48;
    if(body.w-lw<30)lw=body.w;
    const int gh=8;
    const tui_rect radios=tui_rect_make(body.x+1,body.y,lw-1,gh);
    tui_rect in=ls_dui_group(sf,radios,"Keyboard radios");
    const uint8_t val=dink(LS_INK_STRONG,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    const int vx=in.x+11;
    {
        int cx=in.x+1;
        cx=ls_radio_chip(sf,in,cx,in.y,"CC1101",state.cc,TUI_CYAN)+1;
        cx=ls_radio_chip(sf,in,cx,in.y,"NRF24",state.nrf,TUI_CYAN)+1;
        cx=ls_radio_chip(sf,in,cx,in.y,"NFC",state.nfc,TUI_CYAN)+1;
        (void)cx;
    }
    snprintf(line,sizeof(line),"%s, enable %s",state.keyboard?"detected":"absent",state.power?"on":"off");
    ls_df_kv(sf,in,in.x+1,in.y+2,vx,"Keyboard",line,state.keyboard?val:LS_ATTR_DIM);
    if(state.cc)snprintf(line,sizeof(line),"identified v%02X",state.cc_version);
    else snprintf(line,sizeof(line),"%s",state.busy?"probing":"unavailable");
    ls_df_kv(sf,in,in.x+1,in.y+3,vx,"CC1101",line,state.cc?val:LS_ATTR_DIM);
    ls_df_kv(sf,in,in.x+1,in.y+4,vx,"NRF24",state.nrf?"register check passed":state.busy?"probing":"unavailable",state.nrf?val:LS_ATTR_DIM);
    if(state.nfc)snprintf(line,sizeof(line),"identified ID %02X",state.nfc_identity);
    else snprintf(line,sizeof(line),"%s",state.busy?"probing":"unavailable");
    ls_df_kv(sf,in,in.x+1,in.y+5,vx,"NFC",line,state.nfc?val:LS_ATTR_DIM);
    /* What the viewed radio is doing. */
    const tui_rect rx=tui_rect_make(body.x+1,body.y+gh,lw-1,lw<body.w?body.h-gh:(body.h-gh>9?9:body.h-gh));
    in=ls_dui_group(sf,rx,view_nfc?"NFC 13.56 MHz":view_24?"2.4 GHz survey":"Sub-GHz receive");
    if(!view_nfc && !view_24) {
        ls_df_kv(sf,in,in.x+1,in.y+1,vx,"Monitor",NULL,0);
        snprintf(line,sizeof(line),"%.4f MHz",(state.receive_requested?state.frequency:frequency)/1e6);
        ls_dui_vfd(sf,tui_rect_make(vx-1,in.y+1,in.x+in.w-vx,1),line,LS_DUI_VFD_CYAN|LS_DUI_VFD_SMALL|LS_DUI_VFD_LEFT);
    } else {
        if(view_nfc && state.nfc_requested)snprintf(line,sizeof(line),"%lu samples, %lu arrivals",(unsigned long)state.nfc_samples,(unsigned long)state.nfc_events);
        else if(view_nfc)snprintf(line,sizeof(line),"%lu polls, %lu replies",(unsigned long)state.card_polls,(unsigned long)state.card_hits);
        else snprintf(line,sizeof(line),"%lu sweeps, %lu hits",(unsigned long)state.sweeps,(unsigned long)state.energy_hits);
        ls_df_kv(sf,in,in.x+1,in.y+1,vx,view_nfc?"Counts":"Survey",line,val);
    }
    if(view_nfc && !state.nfc_requested && (state.card_requested || state.card_polls)) {
        if(state.card_atqa)snprintf(line,sizeof(line),"%s, ATQA %04X",state.card_present?"card present":state.card_scanning?"waiting for a card":"stopped",state.card_atqa);
        else snprintf(line,sizeof(line),"%s",state.card_scanning?"waiting for a card":"stopped");
    }
    else if(view_nfc)snprintf(line,sizeof(line),"%s",state.nfc_watching?(state.nfc_field?"field present":"waiting for a reader field"):"off");
    else if(view_24)snprintf(line,sizeof(line),"%s, %u MHz",state.scanning?"listening":"off",2400+state.channel);
    else if(state.receiving)snprintf(line,sizeof(line),"about %.1f dBm",state.rssi);
    else snprintf(line,sizeof(line),"%s",enabled?"starting, no fresh sample":"off");
    ls_df_kv(sf,in,in.x+1,in.y+3,vx,view_nfc?"State":"Energy",line,state.receiving||state.scanning||state.card_present||state.nfc_field?
             dink(LS_INK_GOOD,TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)):LS_ATTR_DIM);
    ls_df_kv(sf,in,in.x+1,in.y+4,vx,"Owner",held?ls_mixrf_owner_name(state.cc_owner):"this window",held?dink(LS_INK_WARN,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)):val);
    if(lw<body.w) {
        const tui_rect chart=tui_rect_make(body.x+lw+1,body.y,body.w-lw-2,body.h);
        in=ls_dui_group(sf,chart,view_nfc?"NFC receive history":view_24?"2.4 GHz activity":"Channel energy");
        if(in.h>=6) {
            const tui_rect g=ls_dui_glass(sf,tui_rect_make(in.x+1,in.y,in.w-2,in.h-1));
            LS_DF_ART(sf,g,desk_chart(sf,g));
            tui_put_str(sf,in,in.x+1,in.y+in.h-1,view_nfc?"! noise  R reply  C confirmed, newest at the bottom":
                        view_24?"2400 to 2483 MHz; RPD about -64 dBm, no packet IDs":"CC1101 energy; packets are not decoded",LS_ATTR_DIM);
        }
    }
    ls_tui_status_set(feedback[0]?feedback:held?ls_mixrf_cc_refusal(&state):state.status,NULL);
    ls_df_end(sf);
}
#endif
static void draw(tui_surface *sf,tui_rect a)
{
    if(card_suite){ls_scr_nfc.draw(sf,a);return;}
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk() && a.w>=60 && a.h>=16) {
        ls_mixrf_snapshot(&state);
        enabled=state.receive_requested && state.cc_owner==LS_MIXRF_OWNER_MONITOR;scan_enabled=state.scan_requested && state.scan_owner==LS_MIXRF_OWNER_MONITOR;nfc_enabled=state.card_requested;
        if(state.samples!=last_samples) {
            for(int i=0;i<47;i++)trace[i]=trace[i+1];
            trace[47]=state.receiving?state.rssi:NAN;last_samples=state.samples;
        }
        desk_draw(sf,a);
        return;
    }
#endif
    if(a.w<30 || a.h<17){ls_panel_notice(sf,a,NULL,"Enlarge the pane",LS_TEXT(t_scr_mixrf_receive_monitor_keeps_its, "Receive monitor keeps its state"));return;}
    LS_SNPUTS(t_scr_mixrf_m_monitor_r_radio, hint, sizeof(hint), "M monitor  S scan  N NFC  V view  J mark  O options  (P probe  C cards  X stop  R radio)");
    ls_mixrf_snapshot(&state);
    enabled=state.receive_requested && state.cc_owner==LS_MIXRF_OWNER_MONITOR;scan_enabled=state.scan_requested && state.scan_owner==LS_MIXRF_OWNER_MONITOR;nfc_enabled=state.card_requested;
    if(state.samples!=last_samples) {
        for(int i=0;i<47;i++)trace[i]=trace[i+1];
        trace[47]=state.receiving?state.rssi:NAN;last_samples=state.samples;
    }
    bool held=state.cc_owner!=LS_MIXRF_OWNER_NONE && state.cc_owner!=LS_MIXRF_OWNER_MONITOR;
    /* Ten keys were here. The three radios' switches, the view and MARK
       are the face; PROBE, CARDS, STOP ALL and RADIO are OPTIONS rows and
       still answer P C X R. */
    ls_btn_t buttons[]={
        {"MONITOR",enabled?"ON":"OFF",'m',enabled,!state.cc || held},
        {"2.4 SCAN",scan_enabled?"ON":"OFF",'s',scan_enabled,!state.nrf || state.busy},
        {"NFC",state.nfc_requested?"FIELD":nfc_enabled?"SCAN":"OFF",'n',nfc_enabled || state.nfc_requested,!state.nfc || state.busy},
        {"VIEW",view_nfc?"NFC":view_24?"2.4 GHz":"SUB-GHZ",'v',view_24||view_nfc,false},
        {"MARK","NOTE",'j',false,view_nfc?!((state.nfc_watching && state.nfc_samples) || (state.card_scanning && state.card_polls)):view_24?!(state.scanning && state.sweeps):!state.receiving},
        ls_opt_button(mixrf_options())};
    const int nb=6;
    int h=ls_btn_raised_height(a,nb);
    if(a.h<22 && a.w>=72) h=6;
    ls_btn_bar_raised(sf,tui_rect_make(a.x,a.y,a.w,h),buttons,nb,button_focus);
    /* A desk window: the two status lines go to the window's status bar,
       the radios are a form with one value column, the chart is on glass. */
    const bool desk=ls_tui_compact();
    tui_rect panel=tui_rect_make(a.x,a.y+h,a.w,a.h-h-(desk?0:2));
    ls_panel_box(sf,panel,LS_TEXT(t_scr_mixrf_keyboard_radios_receive, "KEYBOARD RADIOS / RECEIVE"),TUI_CYAN);
    ls_motion_busy(sf,panel,state.busy || state.receiving || state.scanning || state.card_scanning);
    /* The three radios as chips, lit when identified; a second rail says
       which is listening now. */
    {
        int cx=panel.x+2;const int cy=panel.y+2;
        cx=ls_radio_chip(sf,panel,cx,cy,"CC1101",state.cc,TUI_CYAN)+1;
        cx=ls_radio_chip(sf,panel,cx,cy,"NRF24",state.nrf,TUI_CYAN)+1;
        cx=ls_radio_chip(sf,panel,cx,cy,"NFC",state.nfc,TUI_CYAN)+2;
        if(state.receiving)cx=ls_radio_chip(sf,panel,cx,cy,"RX",true,TUI_GREEN)+1;
        if(state.scanning)cx=ls_radio_chip(sf,panel,cx,cy,"SCAN",true,TUI_GREEN)+1;
        if(state.card_scanning||state.nfc_watching)cx=ls_radio_chip(sf,panel,cx,cy,state.card_present||state.nfc_field?"FIELD":"WATCH",true,TUI_GREEN)+1;
        (void)cx;
    }
    tui_rect chart=panel;
    bool wide=panel.w>=90;
    if(wide) { panel.w=panel.w/2; chart.x=panel.x+panel.w;chart.w-=panel.w;ls_panel_box(sf,chart,view_nfc?"NFC / RECEIVE HISTORY":view_24?"2.4 GHz ACTIVITY":"CHANNEL ENERGY",TUI_CYAN);
        if(desk && chart.h>8) ls_dui_glass(sf,tui_rect_make(chart.x+1,chart.y+1,chart.w-2,chart.h-4)); }
    char line[80];
    snprintf(line,sizeof(line),"%s / enable %s",state.keyboard?"detected":"absent",state.power?"on":"off");
    ls_kv_col(sf,panel,1,"KEYBOARD",line,LS_ATTR_DIM,12);
    if(state.cc)snprintf(line,sizeof(line),"identified v%02X",state.cc_version);
    else snprintf(line,sizeof(line),"%s",state.busy?"probing":"unavailable");
    ls_kv_col(sf,panel,3,"CC1101",line,LS_ATTR_DIM,12);
    ls_kv_col(sf,panel,4,"NRF24",state.nrf?"register check passed":state.busy?"probing":"unavailable",LS_ATTR_DIM,12);
    if(state.nfc)snprintf(line,sizeof(line),"identified ID %02X",state.nfc_identity);
    else snprintf(line,sizeof(line),"%s",state.busy?"probing":"unavailable");
    ls_kv_col(sf,panel,5,"NFC",line,LS_ATTR_DIM,12);
    if(view_nfc && state.nfc_requested)LS_SNPRINTF(t_scr_mixrf_lu_samples_lu_arrivals, line,sizeof(line),"%lu samples / %lu arrivals",(unsigned long)state.nfc_samples,(unsigned long)state.nfc_events);
    else if(view_nfc)LS_SNPRINTF(t_scr_mixrf_lu_polls_lu_replies, line,sizeof(line),"%lu polls / %lu replies",(unsigned long)state.card_polls,(unsigned long)state.card_hits);
    else if(view_24)LS_SNPRINTF(t_scr_mixrf_lu_sweeps_lu_hits, line,sizeof(line),"%lu sweeps / %lu hits",(unsigned long)state.sweeps,(unsigned long)state.energy_hits);
    else snprintf(line,sizeof(line),"%.4f MHz",(state.receive_requested?state.frequency:frequency)/1e6);
    if(desk && !view_nfc && !view_24) {
        /* The monitor's frequency is a readout: a VFD where the field would be. */
        const tui_rect f=ls_kv_col(sf,panel,a.h<22?6:7,"MONITOR",NULL,LS_ATTR_DIM,12);
        if(f.w>0) ls_dui_vfd(sf,tui_rect_make(f.x-1,f.y,f.w+2,1),line,LS_DUI_VFD_CYAN|LS_DUI_VFD_SMALL|LS_DUI_VFD_LEFT);
    } else
    ls_kv_col(sf,panel,a.h<22?6:7,view_nfc?"13.56 MHz":view_24?"SURVEY":"MONITOR",line,LS_ATTR_DIM,12);
    if(view_nfc && !state.nfc_requested && (state.card_requested || state.card_polls)){
        if(state.card_atqa)snprintf(line,sizeof(line),"%s / last ATQA %04X",state.card_present?"CARD PRESENT":state.card_scanning?"waiting for card":"stopped",state.card_atqa);
        else snprintf(line,sizeof(line),"%s / ATQA --",state.card_scanning?"waiting for card":"stopped");
    }
    else if(view_nfc)snprintf(line,sizeof(line),"%s",state.nfc_watching?(state.nfc_field?"FIELD PRESENT":"waiting for reader field"):"off");
    else if(view_24)snprintf(line,sizeof(line),"%s / %u MHz",state.scanning?"listening":"off",2400+state.channel);
    else if(state.receiving)snprintf(line,sizeof(line),"%c ~%.1f dBm",ls_motion_pip(true),state.rssi);
    else snprintf(line,sizeof(line),"%s",enabled?"starting / no fresh sample":"off");
    ls_kv_col(sf,panel,a.h<22?7:8,"ENERGY",line,LS_ATTR_DIM,12);
    /* Portrait: the keyboard deck under the readout, the chart under it. */
    const bool deck=!wide && !desk && chart.h>=36;
    if(deck)draw_deck(sf,chart,chart.y+10);
    /* Landscape's chart pane gets the same labelled grid and band plan,
       and so the same "off: M starts" line, as portrait's under the deck. */
    if((deck || (wide && !desk)) && !view_nfc) {
        const int top=deck?chart.y+11+DECK_H+1:chart.y+3,bottom=chart.y+chart.h-5;
        if(view_24)chart_24(sf,chart,top,bottom);
        else chart_energy(sf,chart,top,bottom);
        tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-3,view_24?"2400 MHz <--- activity ---> 2483 MHz":"CC1101 energy; packets not decoded",LS_ATTR_DIM);
        tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-2,view_24?"RPD ~-64 dBm threshold; no packet IDs":"V switches survey / NFC field views",LS_ATTR_DIM);
    } else
    if(view_nfc && chart.h>(wide?13:23)) {
        int top=chart.y+(wide?2:deck?10+DECK_H+1:10),bottom=chart.y+chart.h-5;
        const char *banner=state.card_present?"((( CARD DETECTED )))":state.card_scanning?"[ MOVE CARD SLOWLY / HOLD 1 SECOND ]":state.nfc_watching?(state.nfc_field?"[ EXTERNAL FIELD PRESENT ]":"[ WAITING FOR READER FIELD ]"):"[ NFC OFF: N starts SCAN or FIELD ]";
        tui_put_str(sf,chart,chart.x+2,top,banner,state.card_present?ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)):LS_ATTR_DIM);
        if(!state.nfc_requested){
        tui_put_str(sf,chart,chart.x+2,top+1,LS_TEXT(t_scr_mixrf_rx_level_0_15, "RX level 0 <--------------------> 15"),LS_ATTR_DIM);
        int rows=bottom-top-2;
        if(rows>LS_MIXRF_CARD_HISTORY)rows=LS_MIXRF_CARD_HISTORY;
        int width=chart.w-8;
        for(int age=0;age<rows;age++) {
            int y=bottom-age;
            tui_put_char(sf,chart,chart.x+2,y,age?'|':'>',LS_ATTR_DIM);
            if(age>=state.card_count)continue;
            int i=(state.card_head+LS_MIXRF_CARD_HISTORY-1-age)%LS_MIXRF_CARD_HISTORY;
            unsigned result=state.card_result[i];
            uint8_t color=result==3?TUI_GREEN:result==2?TUI_WHITE:result==1?TUI_YELLOW:TUI_CYAN;
            int fill=state.card_level[i]*width/15;
            for(int x=0;x<width;x++)
                tui_put_char(sf,chart,chart.x+4+x,y,x<fill?(age<3?'#':':'):'.',x<fill?ls_ink_hue(TUI_ATTR(color|TUI_BRIGHT,TUI_BLACK)):LS_ATTR_DIM);
            tui_put_char(sf,chart,chart.x+chart.w-3,y,result==3?'C':result==2?'R':result==1?'!':'-',ls_ink_hue(TUI_ATTR(color|TUI_BRIGHT,TUI_BLACK)));
        }
        tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-3,LS_TEXT(t_scr_mixrf_noise_r_reply_c, "! noise  R reply  C confirmed / newest below"),LS_ATTR_DIM);
        tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-2,LS_TEXT(t_scr_mixrf_13_56_mhz_rx, "13.56 MHz RX history / uncalibrated level"),LS_ATTR_DIM);
        }
    } else if(!view_nfc && chart.h>(wide?13:20)) {
        int bottom=chart.y+chart.h-5,height=wide?chart.h-7:chart.h-16;
        for(int x=0;x<chart.w-4;x++) {
            if(view_24?!state.sweeps:!last_samples)continue;
            int n=x*(view_24?LS_MIXRF_CHANNELS:48)/(chart.w-4);
            if(!view_24 && !isfinite(trace[n]))continue;
            float level=view_24?state.occupancy[n]/255.0f:(trace[n]+120)/100;
            if(view_24) {
                int end=(x+1)*LS_MIXRF_CHANNELS/(chart.w-4);
                for(int bin=n+1;bin<end;bin++)
                    if(state.occupancy[bin]/255.0f>level)level=state.occupancy[bin]/255.0f;
            }
            if(level<0)level=0;
            if(level>1)level=1;
            int y=bottom-(int)(level*height);
            if(view_24)for(int row=y;row<=bottom;row++)
                tui_put_char(sf,chart,chart.x+2+x,row,'|',TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
            else tui_put_char(sf,chart,chart.x+2+x,y,'*',desk?TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK):ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)));
        }
        tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-3,view_24?"2400 MHz <--- activity ---> 2483 MHz":"CC1101 energy; packets not decoded",LS_ATTR_DIM);
        if(!desk || view_24)
        tui_put_str(sf,chart,chart.x+2,chart.y+chart.h-2,view_24?"RPD ~-64 dBm threshold; no packet IDs":"V switches survey / NFC field views",LS_ATTR_DIM);
    }
    if(desk) {
        ls_tui_status_set(feedback[0]?feedback:held?ls_mixrf_cc_refusal(&state):state.status,NULL);
        return;
    }
    ls_safe_line(sf,a,a.y+a.h-2,held?ls_mixrf_cc_refusal(&state):state.status,LS_ATTR_DIM);
    ls_safe_line(sf,a,a.y+a.h-1,feedback[0]?feedback:ls_tui_keyboard_mode()?"M RX | S scan | N NFC | V view | X stop":"",LS_ATTR_DIM);
}
/* The bar's six, each to the action its key runs. */
static const int BAR_ACT[6]={1,4,6,5,3,9};
static bool key(ls_tk_t k,char c)
{
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if(card_suite){if(k==LS_TK_ESC){card_suite=false;return true;}return ls_scr_nfc.key(k,c);}
#if LS_TUI_HAS_COMPACT
    if(ls_df_on(&DESK) && ls_df_key(k,c))return true;
#endif
    if(k==LS_TK_CHAR && c=='c'){cards_open();return true;}
    if(ls_btn_navigate(k,&button_slot,&button_focus,false))return true;
    if(k==LS_TK_ENTER){if(button_focus>=0 && button_focus<6 && ls_btn_enabled(0,button_focus))action(BAR_ACT[button_focus]);return true;}
    if(k!=LS_TK_CHAR)return false;
    if(c=='f'){nfc_mode(state.nfc_requested?0:2);return true;}
    if(c=='b'){ls_opt_open(mixrf_options());return true;}
    if(ls_opt_key(mixrf_options(),c))return true;
    const char *p=strchr("pmbjsvnxr",c);
    if(!c || !p)return false;
    action((int)(p-"pmbjsvnxr"));return true;
}
static bool touch(int x,int y){if(card_suite){if(!ls_scr_nfc.touch(x,y))card_suite=false;return true;}
#if LS_TUI_HAS_COMPACT
    if(ls_df_on(&DESK)){ls_df_touch(x,y);return true;}
#endif
    int i=ls_btn_hit(x,y);if(i>=0 && i<6)action(BAR_ACT[i]);return true;}
const ls_tui_screen_t ls_scr_mixrf={.name="MIX-RF",.hint=hint,.enter=enter,.leave=leave,.draw=draw,.key=key,.touch=touch};
