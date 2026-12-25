#include "ls_deskui.h"
#include "ls_skyview.h"
#include "ls_skyplot.h"
#include "ls_tui_ui.h"
#include "ls_slide.h"
#include "ls_braille.h"
#include <math.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_attr.h"
#include <stdio.h>
#include "ls_textpack.h"

static EXT_RAM_BSS_ATTR tui_rect s_hits[LS_GPS_MAX_SATS * 2 + 2];
static EXT_RAM_BSS_ATTR int s_ids[LS_GPS_MAX_SATS * 2 + 2];
static int s_nhits;
/* A mark per satellite, without N E S W: those letters are the rim's.
   54 marks, more than LS_GPS_MAX_SATS. */
static const char MARKS[] = "ABCDFGHIJKLMOPQRTUVXYZabcdfghijklmopqrtuvxyz0123456789";
static void hit(tui_rect r, int id)
{
    if (s_nhits >= (int)(sizeof(s_hits) / sizeof(s_hits[0]))) return;
    s_hits[s_nhits] = r;
    s_ids[s_nhits++] = id;
}
int ls_skyview_touch(int col, int row)
{
    for (int i = s_nhits - 1; i >= 0; i--)
        if (tui_rect_contains(s_hits[i], col, row)) return s_ids[i];
    return -1;
}

/* The end of the plot's art block; nothing off the desk. */
static void ls_skyview_art_end(void)
{
#if LS_TUI_HAS_COMPACT
    ls_dui_art_end();
#endif
}

/* The square glass: a dial with N E S W on its bezel, each satellite a dot as
   big as it is strong where it stands in the sky, and the same satellites as
   bars under it. Green is in the fix, amber only heard, cyan the chosen one. */
#define DIAL_W 45
#define DIAL_H 22
static EXT_RAM_BSS_ATTR uint8_t s_dot[DIAL_H][DIAL_W], s_ink[DIAL_H][DIAL_W];
static void dot(int w, int h, int x, int y, uint8_t ink)
{
    if(x<0 || y<0 || x>=w*2 || y>=h*4) return;
    s_dot[y/4][x/2]|=ls_braille_dot(3-y%4,x%2);
    s_ink[y/4][x/2]=ink;
}
static bool placed(const ls_gps_sat_t *s) { return s->prn && s->azimuth<360 && s->elevation<=90 && ls_sky_located(s->azimuth,s->elevation); }
static void draw_square(tui_surface *sf, tui_rect a, const ls_gps_state_t *g, int sel)
{
    char t[64];
    const int64_t age=(esp_timer_get_time()-g->last_gsv_us)/1000000;
    const bool fresh=ls_gps_recent(g->last_gsv_us,esp_timer_get_time());
    const int count=!g->last_gsv_us?0:g->sat_count<LS_GPS_MAX_SATS?g->sat_count:LS_GPS_MAX_SATS;
    if(sel<0 || sel>=count) sel=0;
    const int bars=a.h>=20?5:4, w=a.w<DIAL_W?a.w:DIAL_W, h=a.h-bars-3<DIAL_H?a.h-bars-3:DIAL_H;
    if(h<7 || w<20) return;
    memset(s_dot,0,sizeof(s_dot));
    /* In dots, 5 by 4.25 pixels each: the biggest circle that leaves a letter's
       room round it. */
    const double ry=h*2-5, rx=ry*4.25/5, cx=w, cy=h*2;
    for(int d=0;d<360;d+=2) {
        const double q=d*0.01745329, sx=sin(q)*rx, sy=-cos(q)*ry;
        dot(w,h,(int)lround(cx+sx),(int)lround(cy+sy),TUI_WHITE|TUI_BRIGHT);
        if(d%30==0) for(int k=1;k<=(d%90?2:4);k++) dot(w,h,(int)lround(cx+sx*(1-k/ry)),(int)lround(cy+sy*(1-k/ry)),TUI_WHITE);
        if(d%8==0) dot(w,h,(int)lround(cx+sx/2),(int)lround(cy+sy/2),TUI_BLUE);
    }
    dot(w,h,(int)cx,(int)cy,TUI_WHITE); dot(w,h,(int)cx-1,(int)cy,TUI_WHITE); dot(w,h,(int)cx+1,(int)cy,TUI_WHITE);
    int at[LS_GPS_MAX_SATS][2];
    for(int k=0;k<count;k++) {
        /* The chosen one last, so it is never under another. */
        const int i=(sel+1+k)%count;
        const ls_gps_sat_t *s=&g->sats[i];
        at[i][0]=-1;
        if(!placed(s)) continue;
        const double q=s->azimuth*0.01745329, f=(90-s->elevation)/90.0;
        const int x=(int)lround(cx+sin(q)*rx*f), y=(int)lround(cy-cos(q)*ry*f);
        const uint8_t ink=!fresh?TUI_BLUE:i==sel?TUI_CYAN|TUI_BRIGHT:s->used?TUI_GREEN|TUI_BRIGHT:TUI_YELLOW|TUI_BRIGHT;
        const int size=s->snr>=35?2:s->snr>=20?1:0;
        for(int v=-size;v<=size;v++) for(int u=-size;u<=size;u++)
            if(u*u+v*v<=size*size+1 && (size || (!u && !v))) dot(w,h,x+u,y+v,ink);
        at[i][0]=x/2; at[i][1]=y/4;
    }
    const tui_rect p=tui_rect_make(a.x+(a.w-w)/2,a.y,w,h);
    for(int y=0;y<h;y++) for(int x=0;x<w;x++)
        if(s_dot[y][x]) ls_braille_put(sf,p,p.x+x,p.y+y,(int16_t)(0x2800|s_dot[y][x]),TUI_ATTR(s_ink[y][x],TUI_BLACK));
    const int ex=(int)lround(rx/2)+2;
    tui_put_char(sf,p,p.x+w/2,p.y,'N',TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK));
    tui_put_char(sf,p,p.x+w/2,p.y+h-1,'S',TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    tui_put_char(sf,p,p.x+w/2+ex,p.y+h/2,'E',TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    tui_put_char(sf,p,p.x+w/2-ex,p.y+h/2,'W',TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    for(int i=0;i<count;i++) if(at[i][0]>=0) hit(tui_rect_make(p.x+at[i][0]-2,p.y+at[i][1]-1,5,3),i);
    /* The corners beside the dial: how many, and how old. */
    int used=0; for(int i=0;i<count;i++) used+=g->sats[i].used;
    if(count) {
        snprintf(t,sizeof(t),"%d in fix",used); tui_put_str(sf,a,a.x+1,a.y,t,TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
        snprintf(t,sizeof(t),"%d heard",count); tui_put_str(sf,a,a.x+a.w-1-(int)strlen(t),a.y,t,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    }
    int y=a.y+h;
    if(!count) { tui_put_str(sf,a,a.x+(a.w-19)/2,y+1,"NO SATELLITES HEARD",TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)); return; }
    const ls_gps_sat_t *s=&g->sats[sel];
    static const char C8[8][3]={"N","NE","E","SE","S","SW","W","NW"};
    if(!fresh) snprintf(t,sizeof(t),"last heard %d %s ago",(int)(age<120?age:age/60),age<120?"s":"min");
    else if(placed(s)) snprintf(t,sizeof(t),"#%u  %u deg up  %s  %u dB  %s",s->prn,s->elevation,C8[(s->azimuth+22)/45%8],s->snr,s->used?"in the fix":"not used");
    else snprintf(t,sizeof(t),"#%u  no place given  %u dB",s->prn,s->snr);
    tui_put_str(sf,a,a.x+1,y,t,TUI_ATTR(!fresh?TUI_YELLOW:TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    y+=2;
    /* As many as fit at three cells, the page with the chosen one. */
    int fit=(a.w-1)/3; if(fit>count) fit=count;
    const int first=sel/fit*fit, cw=(a.w-1)/fit<5?(a.w-1)/fit:5;
    for(int i=first;i<count && i<first+fit;i++) {
        const int x=a.x+1+(i-first)*cw, up=g->sats[i].snr*bars*4/50;
        const uint8_t ink=TUI_ATTR(!fresh?TUI_BLUE:i==sel?TUI_CYAN|TUI_BRIGHT:g->sats[i].used?TUI_GREEN|TUI_BRIGHT:TUI_YELLOW|TUI_BRIGHT,TUI_BLACK);
        for(int k=0;k<bars;k++) {
            const int e=up-4*k; const unsigned v=e<0?0:e>4?4:(unsigned)e;
            if(v) for(int c=0;c<cw-1;c++) ls_braille_put(sf,a,x+c,y+bars-1-k,(int16_t)(0x2800|ls_braille_column(v,0)|ls_braille_column(v,1)),ink);
        }
        snprintf(t,sizeof(t),"%u",g->sats[i].prn%100);
        tui_put_str(sf,a,x,y+bars,t,i==sel?ink:LS_ATTR_DIM);
        hit(tui_rect_make(x,y-1,cw,bars+2),i);
    }
}

void ls_level_dial_draw(tui_surface *sf, tui_rect a, float pitch, float roll, uint8_t hue)
{
    const int w=a.w<DIAL_W?a.w:DIAL_W, h=a.h<DIAL_H?a.h:DIAL_H;
    if(h<7 || w<20 || !isfinite(pitch) || !isfinite(roll)) return;
    memset(s_dot,0,sizeof(s_dot));
    const double off=hypot(pitch,roll), ry=h*2-2, rx=ry*4.25/5, cx=w, cy=h*2;
    const int span=off<=15?15:off<=45?45:90;
    for(int d=0;d<360;d+=2) {
        const double q=d*0.01745329, sx=sin(q)*rx, sy=-cos(q)*ry;
        dot(w,h,(int)lround(cx+sx),(int)lround(cy+sy),TUI_WHITE|TUI_BRIGHT);
        if(d%30==0) for(int k=1;k<=(d%90?2:4);k++) dot(w,h,(int)lround(cx+sx*(1-k/ry)),(int)lround(cy+sy*(1-k/ry)),TUI_WHITE);
        if(d%6==0) for(int k=1;k<3;k++) dot(w,h,(int)lround(cx+sx*k/3),(int)lround(cy+sy*k/3),TUI_BLUE);
    }
    for(int k=-(int)rx+4;k<=(int)rx-4;k+=3) dot(w,h,(int)cx+k,(int)cy,TUI_BLUE);
    for(int k=-(int)ry+4;k<=(int)ry-4;k+=3) dot(w,h,(int)cx,(int)cy+k,TUI_BLUE);
    const double bx=cx-roll/span*rx, by=cy-pitch/span*ry;
    for(int v=-5;v<=5;v++) for(int u=-5;u<=5;u++) {
        const int e=u*u+v*v;
        if(e<=26 && (e>=15 || e<=1)) dot(w,h,(int)lround(bx)+u,(int)lround(by)+v,hue|TUI_BRIGHT);
    }
    const tui_rect p=tui_rect_make(a.x+(a.w-w)/2,a.y,w,h);
    for(int y=0;y<h;y++) for(int x=0;x<w;x++)
        if(s_dot[y][x]) ls_braille_put(sf,p,p.x+x,p.y+y,(int16_t)(0x2800|s_dot[y][x]),TUI_ATTR(s_ink[y][x],TUI_BLACK));
    char t[8];
    for(int k=1;k<=3;k++) {
        snprintf(t,sizeof(t),"%d",span*k/3);
        tui_put_str(sf,p,p.x+w/2+(int)lround(rx*k/6)+(k==3?1:0),p.y+h/2+1,t,LS_ATTR_DIM);
    }
}

void ls_skyview_draw(tui_surface *sf, tui_rect a, const ls_gps_state_t *g, int selected)
{
    s_nhits = 0;
    if(!g || a.w<12 || a.h<5) return;
    if(ls_tui_is_square()) { draw_square(sf,a,g,selected); return; }
    char text[100];
    const uint8_t cyan=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
    const uint8_t green=TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK);
    const uint8_t amber=TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK);
    int64_t now=esp_timer_get_time();
    bool fresh=ls_gps_recent(g->last_gsv_us,now);
LS_SNPRINTF(t_ls_skyview_sky_gsv_rx_age, text,sizeof(text),"SKY / GSV  RX age %s",fresh?"<3s":g->last_gsv_us?"STALE":"MISSING");
    /* A desk window: no lines over the panes; the plot on black glass, the
       satellites in a white well, the chosen one in a group box. */
    const bool desk=ls_tui_compact();
    const int hdr=desk?0:2;
    if(!desk) {
    tui_put_str(sf,a,a.x,a.y,text,fresh?cyan:amber);
    tui_put_str(sf,a,a.x,a.y+1,LS_TEXT(t_ls_skyview_n_true_north_rim, "N=true north; rim=0 mid=45 +=90 deg"),LS_ATTR_DIM);
    }
    int count=g->sat_count<LS_GPS_MAX_SATS?g->sat_count:LS_GPS_MAX_SATS;
    if(selected<0 || selected>=count) selected=0;
    int located=0;
    for(int i=0;i<count;i++) if(g->sats[i].prn && g->sats[i].azimuth<360 && g->sats[i].elevation<=90 && ls_sky_located(g->sats[i].azimuth,g->sats[i].elevation)) located++;
    const bool framed=desk?(a.w>=70 && a.h>=16):(a.w>=85 && a.h>=18);
    tui_rect plot_frame=tui_rect_make(a.x,a.y+hdr,a.w/2-1,a.h-hdr);
    tui_rect table_frame=tui_rect_make(a.x+a.w/2,a.y+hdr,a.w-a.w/2,a.h-hdr-7);
    tui_rect detail_frame=tui_rect_make(table_frame.x,table_frame.y+table_frame.h,table_frame.w,7);
    bool art=false;      /* the plot is drawing as art (the kit's art block) */
    if(framed && desk) {
        const tui_rect plot_in=ls_dui_glass(sf,plot_frame);
        ls_dui_well(sf,table_frame,NULL);
        ls_dui_group(sf,detail_frame,"Selected");
#if LS_TUI_HAS_COMPACT
        /* The sky plot is art: its own colours on its glass, in every
           scheme (Amber too). The table and the selection stay the scheme's. */
        ls_dui_art_begin(sf,plot_in,false);
        art=true;
#else
        (void)plot_in;
#endif
    } else if(framed) {
        ls_panel_box(sf,plot_frame,"SKY / NORTH UP",TUI_CYAN);
        ls_panel_box(sf,table_frame,"SATELLITES",TUI_CYAN);
        ls_panel_box(sf,detail_frame,"SELECTED",TUI_CYAN);
    }
    if(!fresh) {
        tui_put_str(sf,a,a.x+2,a.y+4,g->last_gsv_us?"GSV table is stale":"No GSV reports received",LS_ATTR_DIM);
        if(framed) {
            if(art) { ls_skyview_art_end(); art=false; }
            tui_put_str(sf,table_frame,table_frame.x+2,table_frame.y+2,LS_TEXT(t_ls_skyview_waiting_for_current_gsv, "Waiting for current GSV reports"),LS_ATTR_DIM);
            tui_put_str(sf,detail_frame,detail_frame.x+2,detail_frame.y+1,LS_TEXT(t_ls_skyview_no_current_selection, "No current selection"),LS_ATTR_DIM);
        }
        if(art) ls_skyview_art_end();
        return;
    }
    int plot_h=framed?plot_frame.h-2:a.h-8;
    if(plot_h>21) plot_h=21;
    if(plot_h>=5) {
        tui_rect p=tui_rect_make(a.x+1,a.y+2,a.w>=85?a.w/2-2:a.w-2,plot_h);
        if(framed) p=tui_rect_make(plot_frame.x+1,plot_frame.y+1,plot_frame.w-2,plot_h);
        int cw=10,ch=17;ls_tui_geometry(NULL,NULL,&cw,&ch);
        for(int elev=0;elev<=45;elev+=45) for(int az=0;az<360;az+=6) {
            int r,c;
            if(ls_sky_project(az,elev,p.h,p.w,cw,ch,&r,&c))
                tui_put_char(sf,p,p.x+c,p.y+r,'.',LS_ATTR_DIM);
        }
        tui_put_char(sf,p,p.x+p.w/2,p.y+p.h/2,'+',LS_ATTR_DIM);
        static const char cardinal[]="NESW";
        for(int k=0;k<4;k++) {
            int r,c;ls_sky_project(k*90,0,p.h,p.w,cw,ch,&r,&c);
            tui_put_char(sf,p,p.x+c,p.y+r,cardinal[k],k?cyan:amber);
        }
        int rows[LS_GPS_MAX_SATS],cols[LS_GPS_MAX_SATS];
        for(int i=0;i<count;i++) {
            rows[i]=cols[i]=-1;
            const ls_gps_sat_t *s=&g->sats[i];
            if(!s->prn || s->azimuth>=360 || s->elevation>90 || !ls_sky_located(s->azimuth,s->elevation)) continue;
            if(!ls_sky_project(s->azimuth,s->elevation,p.h,p.w,cw,ch,&rows[i],&cols[i])) continue;
            hit(tui_rect_make(p.x+cols[i]-1,p.y+rows[i],3,1),i);
            char mark=MARKS[i];
            for(int j=0;j<i;j++) if(rows[j]==rows[i] && cols[j]==cols[i]) mark='*';
            tui_put_char(sf,p,p.x+cols[i],p.y+rows[i],mark,s->used?green:amber);
        }
        if(count && rows[selected]>=0)
            tui_put_char(sf,p,p.x+cols[selected],p.y+rows[selected],'@',TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    } else plot_h=0;
    if(art) ls_skyview_art_end();
    if((a.w>=85 || (desk && framed)) && plot_h>=5) {
        tui_rect table=tui_rect_make(a.x+a.w/2,a.y+2,a.w-a.w/2,plot_h);
        if(framed) table=tui_rect_make(table_frame.x+2,table_frame.y+1,table_frame.w-4,table_frame.h-2);
        tui_put_str(sf,table,table.x,table.y,LS_TEXT(t_ls_skyview_north_up_local_sky, "NORTH-UP / local sky, not orbit"),cyan);
        tui_put_str(sf,table,table.x,table.y+1,LS_TEXT(t_ls_skyview_mark_id_azdeg_eldeg, "MARK ID   AZdeg ELdeg CN0dBHz FIX"),cyan);
        int capacity=table.h-4;
        int first=capacity>0?(selected/capacity)*capacity:0;
        for(int i=first;i<count && i<first+capacity;i++) {
            const ls_gps_sat_t *sat=&g->sats[i];
            bool located=sat->prn && sat->azimuth<360 && sat->elevation<=90 && ls_sky_located(sat->azimuth,sat->elevation);
            char az[6],el[4],cn[4];
            if(located) {snprintf(az,sizeof(az),"%03u",sat->azimuth);snprintf(el,sizeof(el),"%02u",sat->elevation);}
            else {snprintf(az,sizeof(az),"---");snprintf(el,sizeof(el),"--");}
            if(sat->snr)snprintf(cn,sizeof(cn),"%u",sat->snr);else snprintf(cn,sizeof(cn),"--");
            LS_SNPRINTF(t_ls_skyview_c_c_3u_s, text,sizeof(text),"%c %c %3u    %s    %s     %2s   %s",i==selected?'>':' ',MARKS[i],sat->prn,az,el,cn,sat->used?"USED":"seen");
            hit(tui_rect_make(table.x,table.y+2+i-first,table.w,1),i);
            tui_put_str(sf,table,table.x,table.y+2+i-first,text,i==selected?cyan:sat->used?green:amber);
        }
        tui_put_str(sf,table,table.x,table.y+table.h-2,LS_TEXT(t_ls_skyview_green_used_amber_seen, "Green USED / amber seen / cyan selected"),LS_ATTR_DIM);
        if(!desk) tui_put_str(sf,table,table.x,table.y+table.h-1,LS_TEXT(t_ls_skyview_unreported_j_k_pages, "-- unreported; J/K pages through all"),LS_ATTR_DIM);
    }
    int y=plot_h?plot_h+2:3;
    if(framed) {
        a=tui_rect_make(detail_frame.x+2,detail_frame.y+1,detail_frame.w-4,detail_frame.h-2);
        y=0;
    }
    if(desk && framed) {
        /* PREV and NEXT as buttons */
        const ls_btn_t pv={"PREV","",'k',false,false,false},nx={"NEXT","",'j',false,false,false};
        const int w1=ls_key1_draw(sf,a,a.x,a.y+y,&pv,false);
        const int w2=ls_key1_draw(sf,a,a.x+w1+1,a.y+y,&nx,false);
        hit(tui_rect_make(a.x,a.y+y,w1,1),-2);
        hit(tui_rect_make(a.x+w1+1,a.y+y,w2,1),-3);
        tui_put_str(sf,a,a.x+w1+w2+3,a.y+y,"@ selected * overlap",LS_ATTR_DIM);
    } else {
    tui_put_str(sf,a,a.x,a.y+y,LS_TEXT(t_ls_skyview_prev_next_selected_overlap, "[ PREV ] [ NEXT ]  @ selected * overlap"),LS_ATTR_DIM);
    hit(tui_rect_make(a.x,a.y+y,8,1),-2);
    hit(tui_rect_make(a.x+9,a.y+y,8,1),-3);
    }
    if(!count) { tui_put_str(sf,a,a.x,a.y+y+1,LS_TEXT(t_ls_skyview_gsv_reports_an_empty, "GSV reports an empty sky"),LS_ATTR_DIM);return; }
    const ls_gps_sat_t *s=&g->sats[selected];
    snprintf(text,sizeof(text),"%c ID %u  %d/%d  %s",MARKS[selected],s->prn,selected+1,count,s->used?"USED in fix":"NOT used in fix");
    tui_put_str(sf,a,a.x,a.y+y+1,text,s->used?green:amber);
    if(s->azimuth<360 && s->elevation<=90 && ls_sky_located(s->azimuth,s->elevation))
        LS_SNPRINTF(t_ls_skyview_az_03u_deg_true, text,sizeof(text),"AZ %03u deg true  EL %02u deg",s->azimuth,s->elevation);
    else LS_SNPUTS(t_ls_skyview_az_el_unreported_not, text, sizeof(text), "AZ/EL unreported; not plotted");
    tui_put_str(sf,a,a.x,a.y+y+2,text,cyan);
    if(s->snr) snprintf(text,sizeof(text),"C/N0 %u dB-Hz (GSV)",s->snr);
    else LS_SNPUTS(t_ls_skyview_c_n0_unreported_not, text, sizeof(text), "C/N0 unreported / not tracked");
    tui_put_str(sf,a,a.x,a.y+y+3,text,s->snr?green:amber);
    LS_SNPRINTF(t_ls_skyview_plot_d_d_located, text,sizeof(text),"PLOT %d/%d located; compare sky coverage",located,count);
    tui_put_str(sf,a,a.x,a.y+y+4,text,LS_ATTR_DIM);
    /* A portrait plot is width-limited. Use its remaining height for the
       same measurements available beside the landscape plot. */
    const int table_y = y + 6;
    const int capacity = a.h - table_y - 2;
    if (a.w < 85 && a.w >= 38 && capacity >= 3) {
        tui_put_str(sf,a,a.x,a.y+table_y,LS_TEXT(t_ls_skyview_mark_id_azdeg_eldeg_2, "MARK ID  AZdeg ELdeg CN0dBHz FIX"),cyan);
        const int first = selected / capacity * capacity;
        for (int i=first; i<count && i<first+capacity; i++) {
            const ls_gps_sat_t *sat=&g->sats[i];
            bool valid=sat->prn && sat->azimuth<360 && sat->elevation<=90 &&
                       ls_sky_located(sat->azimuth,sat->elevation);
            char az[6],el[4],cn[4];
            if(valid) {snprintf(az,sizeof(az),"%03u",sat->azimuth);snprintf(el,sizeof(el),"%02u",sat->elevation);}
            else {snprintf(az,sizeof(az),"---");snprintf(el,sizeof(el),"--");}
            if(sat->snr) snprintf(cn,sizeof(cn),"%u",sat->snr);
            else snprintf(cn,sizeof(cn),"--");
            LS_SNPRINTF(t_ls_skyview_c_c_3u_s_2, text,sizeof(text),"%c%c %3u   %s    %s     %2s   %s",
                     i==selected?'>':' ',MARKS[i],sat->prn,az,el,cn,sat->used?"USED":"seen");
            hit(tui_rect_make(a.x,a.y+table_y+1+i-first,a.w,1),i);
            tui_put_str(sf,a,a.x,a.y+table_y+1+i-first,text,
                        i==selected?cyan:sat->used?green:amber);
        }
        tui_put_str(sf,a,a.x,a.y+a.h-1,LS_TEXT(t_ls_skyview_unreported_j_k_selects, "-- unreported; J/K selects / pages"),LS_ATTR_DIM);
    }
}
