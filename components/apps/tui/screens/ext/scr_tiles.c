#include "../../ls_maptiles.h"
#include "../../ls_drag_scroll.h"
bool ls_scr_map_download_view(void);
#include "../../ls_cells.h"
/* TILES: a region library and live transfers, with no I/O in draw. */
#include "../../ls_tiles.h"
#include "../../ls_tui_ui.h"
#include "../../ls_slide.h"
#include "../../ls_square_list.h"
#include "../../ls_keyboard.h"
#include "../../ls_desk_appbar.h"
#include "../../ls_deskui.h"
#include "../../ls_radio_panel.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_glyph.h"
#include "../../ls_text.h"
#include "../../ls_map.h"
#include "../../ls_value.h"
#include "../../ls_action.h"
#include "../../ls_quick.h"
#include "../../ls_i18n.h"
#include "../../ls_globe.h"
#include "../../ls_tui_touch.h"
#include "../../ls_map_ink.h"
#include "../../ls_braille.h"
#include "../../ls_calls.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"
#include <stdlib.h>
#include "esp_timer.h"
#include "esp_attr.h"
#include <math.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"

static EXT_RAM_BSS_ATTR ls_tiles_catalog catalog;
static ls_carto_transfer transfer;
static int selected, first, page, focus=-1, slot, confirm;
static int info_scroll,info_max;
static bool refreshed,opening;
static int64_t seen_transfer;
static char active_file[128];
static char hint[96]="UP/DOWN pick  ENTER manage  M get maps  S search  BACK";
static tui_rect list_area,content_area,get_maps_key;
static bool no_back;                     /* the key row starts at OPTIONS */
static int visible;
static const char *const STATES[]={"NOT INSTALLED","INSTALLED","PARTIAL","UPDATE AVAILABLE"};
#define INK TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK)
#define GOOD ls_ink_hue(TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK))

/* 5-degree land cells, a 324-byte mask built from coarse original polygons. */
#include "../../ls_tiles_world.h"
typedef struct { int16_t lon,lat; uint8_t shade,valid; } sphere_cell;
static EXT_RAM_BSS_ATTR sphere_cell sphere[60*24];
static int sphere_w,sphere_h;
static void sphere_prepare(int w,int h) {
    if(w==sphere_w && h==sphere_h) return;
    sphere_w=w; sphere_h=h;
    for(int y=0;y<h;y++) for(int x=0;x<w;x++) {
        sphere_cell *p=&sphere[y*w+x]; float nx=(x+.5f-w*.5f)/(w*.5f),ny=(h*.5f-y-.5f)/(h*.5f);
        float r=nx*nx+ny*ny; p->valid=r<1;
        if(!p->valid) continue;
        float z=sqrtf(1-r);
        p->lat=(int16_t)lroundf(asinf(ny)*180/3.14159265f);
        p->lon=(int16_t)lroundf(atan2f(nx,z)*180/3.14159265f);
        p->shade=(uint8_t)(1+4*fmaxf(0,(z*.8f-nx*.4f+ny*.2f)));
        if(p->shade>5) p->shade=5;
    }
}
static bool search_globe;
static double search_lat,search_lon;
static void globe(tui_surface *sf,tui_rect a,float progress) {
    int h=a.h<24?a.h:24,w=h*2; if(w>a.w-2) { w=a.w-2; h=w/2; }
    if(h<4) return;
    sphere_prepare(w,h); int left=a.x+(a.w-w)/2,top=a.y+(a.h-h)/2;
    ls_tile_region incoming={0};
    ls_tile_region *r=catalog.count?&catalog.region[selected]:NULL;
    if(page==2) {
        r=NULL;
        if(!transfer.receiving) for(int i=0;i<catalog.count;i++)
            if(!strcmp(catalog.region[i].file,transfer.file)) r=&catalog.region[i];
    }
    if(page==2 && transfer.has_bbox) {
        memcpy(incoming.bbox,transfer.bbox,sizeof(incoming.bbox)); r=&incoming;
    }
    if(search_globe) { incoming.bbox[0]=search_lon-2;incoming.bbox[2]=search_lon+2;incoming.bbox[1]=search_lat-2;incoming.bbox[3]=search_lat+2;r=&incoming; }
    int centre=r?(int)((r->bbox[0]+r->bbox[2])*.5):0;
    int offset=centre;
    static const char ramp[]=" .:-=+#";
    for(int y=0;y<h;y++) for(int x=0;x<w;x++) {
        sphere_cell *p=&sphere[y*w+x]; if(!p->valid) continue;
        int lon=(p->lon+offset+540)%360-180,lat=p->lat;
        int mx=(lon+180)/5,my=(90-lat)/5; if(my>35) my=35;
        bool land=(tiles_world[my][mx/8]>>(mx%8))&1;
        bool region=r && lon>=r->bbox[0]-3 && lon<=r->bbox[2]+3 && lat>=r->bbox[1]-3 && lat<=r->bbox[3]+3;
        char glyph=land?ramp[p->shade+1]:ramp[p->shade>3?2:1];
        uint8_t at=land?INK:LS_ATTR_FAINT;
        if(region) { glyph=".*+#@"[(int)(progress*4)]; at=progress>0?GOOD:LS_ATTR_DIM; }
        tui_put_char(sf,a,left+x,top+y,glyph,at);
    }
}
void ls_tiles_search_globe(tui_surface *sf,tui_rect a,float progress,double lat,double lon) {
    search_globe=true;search_lat=lat;search_lon=lon;globe(sf,a,progress);search_globe=false;
}
static void home(void) {
    const ls_app_t *a=ls_app_by_id("home"); if(a) ls_tui_screen_show(ls_tui_screen_index_of(a->screen));
}
/* Pages: 0 ON THIS CARD, 1 region info, 2 transfer, 3 confirm, 4 world picker,
   5 region files. Region info and its delete go back to where they came from. */
static int info_from=5;
static void back(void) {
    if(page==2 && transfer.state==1) { confirm=1; page=3; }
    else if(page==3) { page=confirm==1?2:info_from; confirm=0; }
    else if(page==1) page=info_from;
    else if(page) page=0;
    else home();
}
static void map_open(void) {
    if(!catalog.count) return;
    if(!opening && ls_tiles_action(2,&catalog.region[selected])) { opening=true;page=0; }
}
static bool map_open_done(bool copied) {
    if(!opening || !copied || catalog.open_state<2)return false;
    opening=false;
    if(catalog.open_state!=2)return false;
    const ls_app_t *app=ls_app_by_id("map");if(app)ls_tui_screen_show(ls_tui_screen_index_of(app->screen));
    return true;
}
static void action(const ls_opt_t *o) {
    if(catalog.busy) return;
    switch(o->arg) {
    case 0: if(catalog.count && ls_tiles_action(0,&catalog.region[selected])) { page=2; refreshed=false; transfer=(ls_carto_transfer){0}; } break;
    case 1: if(ls_tiles_action(1,NULL)) { page=2; refreshed=false; transfer=(ls_carto_transfer){0}; } break;
    case 2: map_open(); break;
    case 3: if(catalog.count) { page=3; confirm=2; } break;
    case 4: page=1; info_scroll=0; break;
    case 5: ls_tiles_refresh(true); break;
    case 6: if(catalog.count) {
        ls_tile_region *r=&catalog.region[selected];
        ls_map_center((r->bbox[1]+r->bbox[3])*.5,(r->bbox[0]+r->bbox[2])*.5);
        const ls_app_t *a=ls_app_by_id("map"); if(a) ls_tui_screen_show(ls_tui_screen_index_of(a->screen));
    } break;
    case 7: if(catalog.count && ls_tiles_action(4,&catalog.region[selected])) {
        page=2; refreshed=false; transfer=(ls_carto_transfer){0};
    } break;
    case 8: page=5; break;
    }
}
static const char *available(const ls_opt_t *o) {
    if(o->arg==8) return NULL;
    if(catalog.busy) return "Working";
    if(transfer.state==1 && (o->arg==0 || o->arg==1 || o->arg==3 || o->arg==7)) return "Transfer active";
    if(o->arg==1 || o->arg==5) return NULL;
    if(!catalog.count) return "No region selected";
    if(o->arg==0 && !catalog.region[selected].catalog) return "Refresh catalog to download";
    if(o->arg==2 && !catalog.region[selected].local_bytes) return "Install first";
    if(o->arg==3 && !catalog.region[selected].status) return "Not installed";
    if(o->arg==7 && !catalog.region[selected].local_bytes) return "Install first";
    if(o->arg==7 && !catalog.region[selected].sha256[0]) return "Refresh catalog for SHA256";
    return NULL;
}
static const ls_opt_t region_opts[]={
    {.label="OPEN MAP",.kind=LS_OPT_ACTION,.arg=2,.act=action,.why_not=available,.leaves=true},
    {.label="SHOW ON MAP",.kind=LS_OPT_ACTION,.arg=6,.act=action,.why_not=available,.leaves=true},
    {.label="DOWNLOAD",.kind=LS_OPT_ACTION,.arg=0,.act=action,.why_not=available,.leaves=true},
    {.label="VERIFY",.kind=LS_OPT_ACTION,.arg=7,.act=action,.why_not=available,.leaves=true},
    {.label="DELETE",.kind=LS_OPT_ACTION, .mark = LS_OPT_ERASES,.arg=3,.act=action,.why_not=available,.leaves=true},
    {.label="INFO",.kind=LS_OPT_ACTION,.mark=LS_OPT_OPENS,.arg=4,.act=action,.why_not=available,.leaves=true}
};
static const ls_opt_ctx_t region_ctx={.name="REGION",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(region_opts)};
/* The world tiles MAP keeps on the card: what is there, fetching the ground
   MAP is showing, and clearing them. Clearing asks twice. */
static void world_show(const ls_opt_t *o,char *text,size_t n) {
    ls_maptiles_stats_t st; ls_maptiles_stats(&st);
    if(o->arg==0) {
        if(!st.counted) snprintf(text,n,"uncounted");
        else snprintf(text,n,"%u TILES %u MB",(unsigned)st.files,(unsigned)((st.bytes+524288u)>>20));
    } else if(o->arg==1) {
        if(st.job) snprintf(text,n,"STOP %u/%u",(unsigned)st.job_done,(unsigned)st.job_total);
        else snprintf(text,n,"%s",st.note[0]?st.note:"map view");
    } else snprintf(text,n,"%s",st.job?"STOP DOWNLOAD FIRST":"");
}
static void world_action(const ls_opt_t *o) {
    static int64_t armed;
    ls_maptiles_stats_t st; ls_maptiles_stats(&st);
    if(o->arg==0) ls_maptiles_count();
    else if(o->arg==1) { if(st.job) ls_maptiles_cancel(); else ls_scr_map_download_view(); }
    else if(!st.job) {
        const int64_t now=esp_timer_get_time();
        if(armed && now-armed<6000000) { armed=0; ls_maptiles_clear(); ls_tui_status_set("saved world tiles cleared",NULL); }
        else { armed=now; ls_tui_status_set("select again to clear every saved world tile",NULL); }
    }
}
static void search_action(const ls_opt_t *arg) { if(arg->arg)ls_place_search_progress();else ls_place_search_open(false); }
static const ls_opt_t options[]={
    {.label="REGION FILES",.kind=LS_OPT_ACTION,.mark=LS_OPT_OPENS,.arg=8,.act=action,.why_not=available,.leaves=true},
    {.label="SELECTED REGION",.kind=LS_OPT_MENU,.sub=&region_ctx},
    {.label="REFRESH CATALOG",.kind=LS_OPT_ACTION,.arg=5,.act=action,.why_not=available,.leaves=true},
    {.label="RECEIVE FROM LAPTOP",.kind=LS_OPT_ACTION,.arg=1,.act=action,.why_not=available,.leaves=true},
    {.label="SEARCH PLACES",.kind=LS_OPT_ACTION,.mark=LS_OPT_OPENS,.act=search_action,.leaves=true},
    {.label="PROGRESS",.kind=LS_OPT_ACTION,.mark=LS_OPT_OPENS,.act=search_action,.arg=1,.leaves=true},
    {.label="COUNT TILES",.kind=LS_OPT_ACTION,.arg=0,.act=world_action,.show=world_show},
    {.label="GET AREA",.kind=LS_OPT_ACTION,.arg=1,.act=world_action,.show=world_show},
    {.label="CLEAR WORLD TILES",.kind=LS_OPT_ACTION, .mark = LS_OPT_ERASES,.arg=2,.act=world_action,.show=world_show},
};
static const ls_opt_ctx_t ctx={.name="TILES",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(options)};
static void enter(void) {
    focus=-1; page=0; refreshed=false;opening=false;
    ls_tiles_refresh(true);
    ls_carto_transfer_snapshot(&transfer); seen_transfer=transfer.start_us; if(transfer.state==1) page=2;
#ifdef LS_TILES_HOST
    extern void ls_tiles_host_page(int *); ls_tiles_host_page(&page);
#endif
}
static void line(tui_surface *sf,tui_rect a,int y,const char *s,uint8_t at) { ls_safe_line(sf,a,y,s,at); }

/* The US adapter keeps the legacy action keys and cached state rows. */
#define US_N 52
typedef struct { char code[3],name[48]; bool known, detail; unsigned cells, have, partial, outdated; unsigned long long base, extra; } us_state_t;
static EXT_RAM_BSS_ATTR us_state_t us_state[US_N];
static float us_progress;
static bool us_plus; static int us_free_z=12;

static int us_index(const char *st) {
    for(int i=0;i<US_N;i++)if(!strcmp(us_state[i].code,st) && us_state[i].known)return i;
    return -1;
}

/* maps.states rows: "ST|name|tier|cells|bytes|installed|partial|base|detail|detail_on|outdated";
   the tier field is legacy and ignored, and old 7-field rows are all base. */
/* A read that fails (the worker publishing at that instant) keeps what the
   last good read said: blanking it drew one empty frame and the map flashed. */
static bool us_listed;
static int64_t us_read_at;      /* TILES' last look; 0 asks for one now */
static bool us_load(void) {
    ls_val_t v; bool any=false;
    if(ls_value_read("maps.progress",&v,NULL)) {
        /* A download that ended changed the card: count its space again, or
           the SD line keeps what it read before (0.00 GB used on a full state). */
        const bool was=us_progress>0.0f && us_progress<1.0f;
        us_progress=v.f;
        if(was && !(us_progress>0.0f && us_progress<1.0f)) (void)ls_tiles_refresh(false);
    }
    if(ls_value_read("maps.plus",&v,NULL)) us_plus=v.i;
    if(ls_value_read("maps.free_max_zoom",&v,NULL) && v.kind==LS_VAL_INT && v.i>0 && v.i<16) us_free_z=(int)v.i;
    const char *rows=NULL;
    if(ls_value_read("maps.states",&v,NULL) && v.kind==LS_VAL_TEXT && v.s && v.s[0]) rows=v.s;
#ifdef LS_TILES_HOST
    /* lssim has no map host: a sample list so the page can be looked at. */
    if(!rows) { rows="NY|New York|free|7|248000000|7|2|79000000|169000000|1\nVT|Vermont|free|7|190000000|3|3|61000000|129000000|0\n"
        "ME|Maine|free|16|300000000|0|9|96000000|204000000|0\nGA|Georgia|free|7|260000000|7|3|83000000|177000000|0\n"
        "CO|Colorado|plus|30|900000000|0|10|288000000|612000000|0\nTX|Texas|plus|57|2100000000|0|20|672000000|1428000000|0\n"
        "CA|California|plus|43|1900000000|0|18|608000000|1292000000|0\nNH|New Hampshire|plus|21|800000000|0|9|256000000|544000000|0\n";
        us_progress=0.42f; us_plus=getenv("LSSIM_MAPS_TOKEN")!=NULL;
    }
#endif
    if(!rows) return us_listed;
    int i=0;
    for(const char *p=rows;*p;) {
        const char *end=strchr(p,'\n'); if(!end) end=p+strlen(p);
        char row[208]; int len=(int)(end-p)<(int)sizeof(row)-1?(int)(end-p):(int)sizeof(row)-1;
        memcpy(row,p,(size_t)len); row[len]=0;
        char st[3]={0},name[48]={0},tier[8]={0}; unsigned cells=0,have=0,partial=0,on=0,outdated=0; unsigned long long bytes=0,base=0,extra=0;
        const int n=sscanf(row,"%2[A-Z]|%47[^|]|%7[^|]|%u|%llu|%u|%u|%llu|%llu|%u|%u",st,name,tier,&cells,&bytes,&have,&partial,&base,&extra,&on,&outdated);
        if(n==7 || n==10 || n==11) {
            if(i<US_N) { us_state_t *s=&us_state[i++]; memcpy(s->code,st,sizeof(st)); memcpy(s->name,name,sizeof(name)); s->known=true;
                s->cells=cells; s->have=have; s->partial=partial; any=true;
                s->base=n>=10?base:bytes; s->extra=n>=10?extra:0; s->detail=n>=10 && on; s->outdated=n==11?outdated:0; }
        }
        p=*end?end+1:end;
    }
    if(i<US_N)memset(us_state+i,0,(US_N-i)*sizeof(*us_state));
    us_listed=any;
    return any;
}

/* MAP's outline view, where the card has no tiles, asks which regions are
   on it: green whole, yellow part. Read at most every two seconds; a change
   tells the outlines to redraw. */
uint8_t ls_maps_region_fill(const char *code,void *ctx) {
    (void)ctx; static int64_t at; static uint32_t sum;
    const int64_t now=esp_timer_get_time();
    if(!at || now-at>2000000) {
        at=now; (void)us_load();
        uint32_t s=0; for(int i=0;i<US_N;i++) s=s*31u+(us_state[i].have+us_state[i].outdated)*7u+us_state[i].cells;
        if(s!=sum) { sum=s; ls_globe_refill(); }
    }
    if(strncmp(code,"US-",3)) return 0;
    const int i=us_index(code+3);
    /* Cells older than the server are still on the card and still draw:
       counted with the current ones, a state waiting on UPDATE is not a gap. */
    const unsigned on=i<0?0:us_state[i].have+us_state[i].outdated;
    if(i<0 || !us_state[i].known || !on) return 0;
    return on>=us_state[i].cells?TUI_GREEN:TUI_YELLOW;
}
static void us_call(const char *act,const char *st) {
    ls_args_t a={.n=st?1:0}; if(st) { a.v[0].kind=LS_VAL_TEXT; a.v[0].s=st; }
    ls_val_t out; (void)ls_action_call(act,&a,&out,ls_quick_grant_builtin());
    us_read_at=0;
}
#include "scr_tiles_world.h"

/* ---- WHAT IS DOWNLOADING ------------------------------------------------
   Four ways put maps on the card: a whole state, the cells around a searched
   place, a region file, a push from a laptop. Each showed its progress on
   its own page, if at all, so nothing said what was downloading. This asks
   all of them; TILES and MAP draw the answer. */
static EXT_RAM_BSS_ATTR ls_cells_view activity_cells;
int ls_maps_activity(char lines[][64],float *fraction,int max) {
    static int64_t at; static int n, empty_reads; static char l[LS_MAPS_ACTIVITY_MAX][64]; static float f[LS_MAPS_ACTIVITY_MAX];
    const int64_t now=esp_timer_get_time();
    if(!at || now-at>500000) {
        at=now;
        /* Built aside and kept only when every source answered: a read that
           lost the worker's lock is not "nothing downloading". */
        int m=0; char ml[LS_MAPS_ACTIVITY_MAX][64]; float mf[LS_MAPS_ACTIVITY_MAX];
        float p=0;
        const bool got_p=ls_cells_maps_progress(&p), got_c=ls_cells_snapshot(&activity_cells);
        const bool state=got_p && p>0.0f && p<1.0f && (activity_cells.queue_key>>16)==0x5354u;
        if(state) {
            /* The queue's name is the state's code while a state downloads. */
            const char *code=got_c && activity_cells.queue_name[0]?activity_cells.queue_name:"";
            const int i=code[0]?us_index(code):-1;
            snprintf(ml[m],64,"REGION %.55s",i>=0 && us_state[i].name[0]?us_state[i].name:code[0]?code:"maps"); mf[m++]=p;
        }
        /* The worker does one thing at a time: a state download is not also
           shown as a place. */
        if(!state && got_c && activity_cells.queued && activity_cells.queue_name[0]) {
            /* a state's queue resumed after a restart carries its code as the name */
            const char *q=activity_cells.queue_name; const int si=strlen(q)==2?us_index(q):-1;
            if(si>=0) snprintf(ml[m],64,"REGION %.55s",us_state[si].name[0]?us_state[si].name:q);
            else snprintf(ml[m],64,"%s %.55s",LS_WORLD_KEY(activity_cells.queue_key)?"REGION":"PLACE",q);
            mf[m++]=LS_WORLD_KEY(activity_cells.queue_key)?p:activity_cells.downloading && activity_cells.total?(float)activity_cells.done/activity_cells.total:-1.0f;
        }
        ls_carto_transfer t; ls_carto_transfer_snapshot(&t);
        if(m<LS_MAPS_ACTIVITY_MAX && t.state==1) {
            snprintf(ml[m],64,"%s %.55s",t.receiving?"LAPTOP":"FILE",t.file[0]?t.file:"starting");
            mf[m++]=t.total?(float)t.bytes/t.total:-1.0f;
        }
        ls_maptiles_stats_t ws; ls_maptiles_stats(&ws);
        if(m<LS_MAPS_ACTIVITY_MAX && ws.job) {
            snprintf(ml[m],64,"AREA %u of %u tiles",(unsigned)ws.job_done,(unsigned)ws.job_total);
            mf[m++]=ws.job_total?(float)ws.job_done/(float)ws.job_total:-1.0f;
        }
        /* An empty answer counts after two in a row (a second): the step
           between one cell and the next reads as idle for an instant. */
        const bool answered=got_p && got_c;
        if(m) { empty_reads=0; n=m; memcpy(l,ml,sizeof(ml[0])*(size_t)m); memcpy(f,mf,sizeof(mf[0])*(size_t)m); }
        else if(answered && ++empty_reads>=2) n=0;
    }
    const int k=n<max?n:max;
    for(int i=0;i<k;i++) { snprintf(lines[i],64,"%s",l[i]); if(fraction) fraction[i]=f[i]; }
    return k;
}
/* ---- ON THIS CARD -------------------------------------------------------
   The front page: what is downloading, then every map on the card in one
   list (states, places, region files), each to open or manage. */
typedef struct { char kind; int index; } card_row_t;   /* 's' state, 'p' place, 'r' region file */
static EXT_RAM_BSS_ATTR card_row_t card[US_N+LS_CELLS_PLACES+LS_TILES_MAX];
static EXT_RAM_BSS_ATTR ls_cells_view card_places;
static int card_n, card_sel, card_first, card_visible, card_states, card_place_n, card_files;
/* The state list has been read since boot. Before that "0 states" read as "your maps are gone". */
static bool card_listed;
/* UPDATE ALL: outdated states, fetched one after another. */
static char card_update[US_N][3]; static int card_update_n, card_update_row=-1; static int64_t card_update_at;
static tui_rect card_area;
static void card_build(void) {
    static int64_t places_at;
    const int64_t now=esp_timer_get_time();
    /* A read that lost the worker's lock keeps the last list, which is still
       true; emptying it made places vanish for a second. */
    if(!places_at || now-places_at>1000000) { places_at=now; (void)ls_cells_snapshot(&card_places); }
    /* The states are text to read through, 51 lines: twice a second, and at
       once after a key asked for something. */
    if(!card_listed || !us_read_at || now-us_read_at>500000) { us_read_at=now; card_listed=us_load(); }
    card_n=card_states=card_place_n=card_files=0;
    for(int i=0;i<US_N;i++) if(us_state[i].known && (us_state[i].have || us_state[i].outdated)) { card[card_n++]=(card_row_t){'s',i}; card_states++; }
    for(unsigned i=0;i<card_places.library_count && i<LS_CELLS_PLACES;i++) {
        if((card_places.keys[i]>>16)==0x5354u) continue;   /* a state download, not a place */
        if(LS_WORLD_KEY(card_places.keys[i])) { card[card_n++]=(card_row_t){'w',(int)i};card_states++; }
        else { card[card_n++]=(card_row_t){'p',(int)i};card_place_n++; }
    }
    for(int i=0;i<catalog.count;i++) if(catalog.region[i].local_bytes) { card[card_n++]=(card_row_t){'r',i}; card_files++; }
    if(card_sel>=card_n) card_sel=card_n?card_n-1:0;
    /* Next state of UPDATE ALL once nothing is downloading; a few seconds
       between asks so the worker has started the last one. */
    const bool busy=(us_progress>0.0f && us_progress<1.0f) || card_places.queued;
    if(card_update_n && !busy && now-card_update_at>6000000) {
        us_call("maps.state.get",card_update[0]); card_update_at=now;
        memmove(card_update,card_update+1,sizeof(card_update[0])*(size_t)(--card_update_n));
    }
}
/* The card against the server, in words: what a region's file on it lacks. */
static bool card_matches(char *t, size_t n) {
    int older=0, part=0;
    for(int i=0;i<catalog.count;i++) if(catalog.region[i].local_bytes) { older+=catalog.region[i].status==3; part+=catalog.region[i].status==2; }
    if(older) snprintf(t,n,"%d file%s older than the server",older,older==1?" is":"s are");
    else if(part) snprintf(t,n,"%d file%s only part there",part,part==1?" is":"s are");
    else snprintf(t,n,"all match the server");
    return !older && !part;
}
static void card_update_all(void) {
    card_update_n=0;
    for(int i=0;i<US_N;i++) if(us_state[i].known && us_state[i].outdated) memcpy(card_update[card_update_n++],us_state[i].code,3);
    card_update_at=0;
}
static void card_manage(void) {
    if(card_sel>=card_n) return;
    const card_row_t r=card[card_sel];
    if(r.kind=='s') picker_manage("US",us_state[r.index].code);
    else if(r.kind=='w') {
        const char *name=card_places.library[r.index];
        if(!strncmp(name,"[queued] ",9))name+=9;
        char cc[3]={name[0],name[1],0},code[8];
        snprintf(code,sizeof(code),"%.*s",(int)strcspn(name," "),name);
        picker_manage(cc,code);
    } else if(r.kind=='p') ls_place_search_installed();
    else { selected=r.index; info_from=0; page=1; info_scroll=0; }
}
/* A whole state on the screen. MAP kept its own zoom before, z12 after a
   boot: Florida's centre at z12 is open water off Cedar Key, and the state
   "did not work". z6 fits Florida or Texas on the portrait map. */
#define CARD_STATE_ZOOM 6
/* OPEN before the outlines are in (just after a boot) waits for them. */
static int card_open_to=-1;
static bool card_open_state(int i) {
    float la,lo; char code[8]; snprintf(code,sizeof(code),"US-%s",us_state[i].code);
    if(!ls_globe_region(code,NULL,0,&la,&lo)) return false;
    ls_map_center(la,lo);
    ls_map_zoom_by(CARD_STATE_ZOOM-ls_map_zoom());
    const ls_app_t *app=ls_app_by_id("map"); if(app) ls_tui_screen_show(ls_tui_screen_index_of(app->screen));
    return true;
}
/* OPEN: show it in MAP. A place has no stored centre; its list opens instead. */
static void card_open(void) {
    if(card_sel>=card_n) return;
    const card_row_t r=card[card_sel];
    if(r.kind=='r') { selected=r.index; map_open(); return; }
    if(r.kind=='p') { ls_place_search_installed(); return; }
    if(r.kind=='w') { card_manage();return; }
    card_open_to=card_open_state(r.index)?-1:r.index;
    if(card_open_to>=0) (void)ls_globe_load(NULL);
}
/* Where the maps come from. A card set to another server (a test copy was
   left on one for weeks) got old maps with nothing on screen saying why; it
   is shown here, and a tap goes back to the live one. */
#define LIVE_MAP_SERVER "https://cartocore-maps.pages.dev/"
static int card_server_row=-1;
static void card_use_live_server(void) { if(ls_cells_server(LIVE_MAP_SERVER)) card_server_row=-1; }
static void card_server_draw(tui_surface *sf,tui_rect body,int *y) {
    const char *url=card_places.server; const char *host=strstr(url,"://"); host=host?host+3:url;
    char text[160]; char shown[64]; snprintf(shown,sizeof(shown),"%.*s",(int)strcspn(host,"/"),host);
    card_server_row=-1;
    if(!url[0]) return;
    if(!strcmp(url,LIVE_MAP_SERVER)) return;      /* as it should be: nothing to say */
    snprintf(text,sizeof(text),"NOT LIVE: maps from %s",shown);
    line(sf,body,(*y)++,text,ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
    card_server_row=*y;
    line(sf,body,(*y)++,"  USE THE LIVE MAP SERVER  ",TUI_ATTR(TUI_BLACK,TUI_YELLOW|TUI_BRIGHT));
}
/* ---- THE HERO PANEL -----------------------------------------------------
   The top of ON THIS CARD, readable from arm's length: what is happening to
   the maps, in large type. Downloading: the state or place by name, a big
   percent, a smooth bar, cells, speed and time left. Idle: updates waiting
   (one key updates them all), everything ready, or nothing yet. Everything
   in it follows real numbers; the RX light shows only while bytes arrive. */
/* net: bytes taken off the network so far (one cell's count while a cell
   downloads), net_ok while there is such a count; checking cells already on
   the card moves frac but not net, so it never reads as download speed. */
typedef struct { bool on, waiting, net_ok; char what[24], name[32], big[8]; float frac; unsigned have, cells; double bytes_total; uint64_t net; } hero_job_t;

/* Stopped, not just between two cells: the worker drops "downloading" for a
   tick after each install, which is no reason to turn the panel yellow. */
static bool hero_stopped(bool downloading) {
    static int64_t since;
    const int64_t now = esp_timer_get_time();
    if (downloading) { since = 0; return false; }
    if (!since) since = now;
    return now - since > 1500000;
}

static void hero_job(hero_job_t *j) {
    memset(j, 0, sizeof(*j));
    ls_carto_transfer t; ls_carto_transfer_snapshot(&t);
    const bool state = us_progress > 0.0f && us_progress < 1.0f && (card_places.queue_key>>16)==0x5354u;
    if (state) {
        const char *code = card_places.queue_name; int i = code[0] ? us_index(code) : -1;
        j->on = true; snprintf(j->what, sizeof(j->what), "REGION");
        if (i >= 0) {
            snprintf(j->name, sizeof(j->name), "%s", us_state[i].name[0] ? us_state[i].name : us_state[i].code);
            snprintf(j->big, sizeof(j->big), "%s", us_state[i].code);
            j->have = us_state[i].have; j->cells = us_state[i].cells;
            j->bytes_total = (double)us_state[i].base + (us_state[i].detail ? (double)us_state[i].extra : 0);
        } else snprintf(j->name, sizeof(j->name), "%s", code[0] ? code : "REGION MAPS");
        j->frac = us_progress;
        /* a state stopped on a failed cell said DOWNLOADING with "no data" for hours (2026-10-30) */
        j->waiting = card_places.queued && hero_stopped(card_places.downloading);
        j->net_ok = card_places.downloading; j->net = card_places.done;
    } else if (card_places.queued && card_places.queue_name[0]) {
        /* a state's queue resumed after a restart is named by its code */
        const char *q = card_places.queue_name; const int si = strlen(q) == 2 ? us_index(q) : -1;
        j->on = true; snprintf(j->what, sizeof(j->what), "%s", si >= 0 || LS_WORLD_KEY(card_places.queue_key) ? "REGION" : "PLACE");
        if (si >= 0) {
            snprintf(j->name, sizeof(j->name), "%s", us_state[si].name[0] ? us_state[si].name : q);
            snprintf(j->big, sizeof(j->big), "%s", us_state[si].code);
            j->have = us_state[si].have; j->cells = us_state[si].cells;
        } else snprintf(j->name, sizeof(j->name), "%s", q);
        j->frac = LS_WORLD_KEY(card_places.queue_key) ? us_progress : card_places.downloading && card_places.total ? (float)card_places.done / card_places.total : -1.0f;
        j->bytes_total = card_places.total;
        /* queued but not fetching: between tries, or blocked; the worker says why */
        j->waiting = hero_stopped(card_places.downloading);
        j->net_ok = card_places.downloading; j->net = card_places.done;
    } else if (t.state == 1) {
        j->on = true; snprintf(j->what, sizeof(j->what), "%s", t.receiving ? "FROM LAPTOP" : "REGION FILE");
        snprintf(j->name, sizeof(j->name), "%.31s", t.file[0] ? t.file : "starting");
        j->frac = t.total ? (float)t.bytes / t.total : -1.0f; j->bytes_total = (double)t.total;
        j->net_ok = true; j->net = t.bytes;
    }
}

/* Speed, measured once a second from the network bytes that arrived: the
   trace, the figures and the RX lamp show nothing else. `steps` counts each
   move of the job (a cell checked or fetched); the meter's pattern and the
   cell spinner advance on it and on nothing else. */
#define HERO_HIST 48
static struct {
    float frac; int64_t at, moved_at, rx_at, sample_at; char name[32];
    uint64_t last_net; bool have_net; double got;
    float hist[HERO_HIST]; int hist_n; uint32_t steps;
} hero_rate;
static void hero_track(const hero_job_t *j) {
    const int64_t now = esp_timer_get_time();
    if (!j->on || strcmp(j->name, hero_rate.name)) {
        memset(&hero_rate, 0, sizeof(hero_rate)); snprintf(hero_rate.name, sizeof(hero_rate.name), "%s", j->name);
        hero_rate.frac = j->frac; hero_rate.at = hero_rate.sample_at = now;
        hero_rate.last_net = j->net; hero_rate.have_net = j->net_ok; return;
    }
    if (j->frac >= 0 && j->frac > hero_rate.frac) { hero_rate.frac = j->frac; hero_rate.at = hero_rate.moved_at = now; hero_rate.steps++; }
    if (j->net_ok) {
        /* a smaller count is the next cell starting from nothing */
        const uint64_t add = !hero_rate.have_net ? 0 : j->net >= hero_rate.last_net ? j->net - hero_rate.last_net : j->net;
        if (add) { hero_rate.got += (double)add; hero_rate.rx_at = now; }
        hero_rate.last_net = j->net; hero_rate.have_net = true;
    } else hero_rate.have_net = false;
    if (now - hero_rate.sample_at >= 1000000) {
        const double dt = (now - hero_rate.sample_at) / 1e6, got = hero_rate.got;
        hero_rate.got = 0;
        if (hero_rate.hist_n == HERO_HIST) memmove(hero_rate.hist, hero_rate.hist + 1, sizeof(hero_rate.hist[0]) * (HERO_HIST - 1));
        else hero_rate.hist_n++;
        hero_rate.hist[hero_rate.hist_n - 1] = (float)(got / dt);
        hero_rate.sample_at = now;
    }
}
/* Bytes a second over the last eight seconds (cells arrive in bursts);
   0 when nothing came. */
static double hero_speed(void) {
    double s = 0; int n = 0;
    for (int i = hero_rate.hist_n - 1; i >= 0 && n < 8; i--, n++) s += hero_rate.hist[i];
    return n ? s / n : 0;
}

/* The meter: '=' up to the fill behind a '>' head, '.' after it, quarter
   ticks and figures under it. A '-' every sixth character of the run steps
   along with each piece that arrives. */
static void hero_meter(tui_surface *sf, tui_rect clip, int x, int y, int w, float frac, uint8_t hue) {
    const float f = frac < 0 ? 0 : frac > 1 ? 1 : frac;
    const int inner = w - 2, lit = (int)(f * inner + 0.5f), phase = (int)(hero_rate.steps % 6u);
    tui_put_char(sf, clip, x, y, '[', LS_ATTR_DIM); tui_put_char(sf, clip, x + w - 1, y, ']', LS_ATTR_DIM);
    for (int i = 0; i < inner; i++) {
        char c = '.'; uint8_t at = LS_ATTR_FAINT;
        if (i < lit && (i < lit - 1 || lit == inner)) {
            const bool gap = ((i - phase) % 6 + 6) % 6 == 0;
            c = gap ? '-' : '='; at = ls_ink_hue(TUI_ATTR(hue | (gap ? 0 : TUI_BRIGHT), TUI_BLACK));
        } else if (i == lit - 1) { c = '>'; at = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK); }
        tui_put_char(sf, clip, x + 1 + i, y, c, at);
    }
    for (int e = 0; e <= 8; e++) {
        const int tx = x + 1 + (inner - 1) * e / 8;
        tui_put_char(sf, clip, tx, y + 1, e % 2 ? '.' : '\'', e % 2 ? LS_ATTR_FAINT : LS_ATTR_DIM);
        if (e % 2) continue;
        char n[4]; snprintf(n, sizeof(n), "%d", e * 25 / 2);
        const int len = (int)strlen(n), nx = e == 0 ? tx : e == 8 ? tx - len + 1 : tx - len / 2;
        tui_put_str(sf, clip, nx, y + 2, n, LS_ATTR_FAINT);
    }
}

/* The job's cells, one character each (several to a character on a big
   region): 'o' on the card, the spinner on the one arriving, '.' to come. */
static void hero_cells(tui_surface *sf, tui_rect clip, int x, int y, int w, int rows, unsigned have, unsigned cells, bool live, uint8_t hue) {
    if (!cells || w <= 0 || rows <= 0) return;
    const unsigned cap = (unsigned)(w * rows), per = (cells + cap - 1) / cap;
    const unsigned slots = (cells + per - 1) / per, done = (have > cells ? cells : have) / per;
    static const char SPIN[4] = { '|', '/', '-', '\\' };
    for (unsigned s = 0; s < slots; s++) {
        const int cx = x + (int)(s % (unsigned)w), cy = y + (int)(s / (unsigned)w);
        if (s < done) tui_put_char(sf, clip, cx, cy, 'o', ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
        else if (s == done && have < cells) tui_put_char(sf, clip, cx, cy, live ? SPIN[hero_rate.steps % 4u] : ':', live ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
        else tui_put_char(sf, clip, cx, cy, '.', LS_ATTR_FAINT);
    }
}

/* Speed over the last stretch as a braille trace two rows (eight dots)
   tall, two seconds to a character, newest on the right, scaled to the
   fastest second shown; a faint baseline where nothing came. */
static void hero_trace(tui_surface *sf, tui_rect clip, int x, int y, int w, uint8_t hue) {
    float top = 1;
    for (int i = 0; i < hero_rate.hist_n; i++) if (hero_rate.hist[i] > top) top = hero_rate.hist[i];
    for (int c = 0; c < w; c++) {
        unsigned hi = 0, lo = 0;
        for (int half = 0; half < 2; half++) {
            const int k = hero_rate.hist_n - (w - c) * 2 + half;
            unsigned h = k >= 0 && k < hero_rate.hist_n && hero_rate.hist[k] > 0 ? (unsigned)(hero_rate.hist[k] / top * 8.0f + 0.5f) : 0;
            if (k >= 0 && k < hero_rate.hist_n && hero_rate.hist[k] > 0 && !h) h = 1;
            lo |= ls_braille_column(h > 4 ? 4 : h, half);
            hi |= ls_braille_column(h > 4 ? h - 4 : 0, half);
        }
        const uint8_t at = ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        if (hi) ls_braille_put(sf, clip, x + c, y, (int16_t)(0x2800 | hi), at);
        if (lo) ls_braille_put(sf, clip, x + c, y + 1, (int16_t)(0x2800 | lo), at);
        else tui_put_char(sf, clip, x + c, y + 1, '_', LS_ATTR_FAINT);
    }
}

/* Character art for the quiet panels, five rows each. */
static const char *const HERO_GLOBE[5] = { "  .-'''-.  ", " / |   | \\ ", "|--+---+--|", " \\ |   | / ", "  '-...-'  " };
static const char *const HERO_MAP[5]   = { " ___.___.___ ", "|  /|\\  |  /|", "| / | \\ | / |", "|/__|__\\|/__|", "             " };
static const char *const HERO_FETCH[5] = { "    _|_    ", "    \\ /    ", "  ___V___  ", " |_______| ", "           " };
static void hero_art(tui_surface *sf, tui_rect clip, int x, int y, const char *const *art, uint8_t hue) {
    for (int r = 0; r < 5; r++)
        for (int c = 0; art[r][c]; c++) {
            const char ch = art[r][c]; if (ch == ' ') continue;
            const bool joint = ch == '+' || ch == 'V' || ch == '.';
            tui_put_char(sf, clip, x + c, y + r, ch, ls_ink_hue(TUI_ATTR(hue | (joint ? TUI_BRIGHT : 0), TUI_BLACK)));
        }
}

static int hero_draw(tui_surface *sf, tui_rect body, int y) {
    hero_job_t j; hero_job(&j); hero_track(&j);
    char text[96];
    const int64_t now = esp_timer_get_time();
    if (j.on) {
        const uint8_t hue = j.waiting ? TUI_YELLOW : TUI_GREEN;
        const uint8_t bright = ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)), white = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
        const bool live = hero_rate.moved_at && now - hero_rate.moved_at < 1500000;
        tui_rect box = tui_rect_make(body.x, y, body.w, j.cells ? 17 : 13);
        ls_panel_box(sf, box, j.waiting ? "WAITING" : "DOWNLOADING", hue);
        /* the RX lamp on the frame: lit while bytes arrive */
        const bool rx = hero_rate.rx_at && now - hero_rate.rx_at < 1500000;
        tui_put_str(sf, box, box.x + box.w - 7, box.y, " RX ", rx ? TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT) : LS_ATTR_FAINT);
        const int x = box.x + 2, inner = box.w - 4;
        /* headline: the percent on the right as a dot-matrix sign, the region's
           name on the left, or its code when the name will not fit */
        int pw = 0;
        if (j.frac >= 0) {
            snprintf(text, sizeof(text), "%d", (int)(j.frac * 100.0f));
            pw = ls_calls_big_width(text) + 2;
            const int px = x + inner - pw;
            if (ls_tui_compact()) {      /* a desk window: the percentage on a VFD */
                char v[12];
                snprintf(v, sizeof(v), "%s%%", text);
                pw = 16;
                ls_dui_vfd(sf, tui_rect_make(x + inner - pw, box.y + 1, pw, 3), v, hue == TUI_GREEN ? LS_DUI_VFD_GREEN : LS_DUI_VFD_AMBER);
            } else {
            ls_calls_big_text(sf, box, px, box.y + 1, text, bright);
            tui_put_char(sf, box, px + pw - 1, box.y + 3, '%', bright);
            }
        }
        char up[32]; int n = 0;
        for (const char *p = j.name; *p && n < 31; p++) up[n++] = (char)toupper((unsigned char)*p);
        up[n] = 0;
        const bool sign_name = ls_calls_big_width(up) <= inner - pw - 2;
        if (sign_name || j.big[0]) ls_calls_big_text(sf, box, x, box.y + 1, sign_name ? up : j.big, white);
        else {   /* no code and too long for the sign: one bright line, clear of the percent */
            snprintf(text, sizeof(text), "%.*s", inner - pw - 2 > 0 ? inner - pw - 2 : 0, j.name);
            tui_put_str(sf, box, x, box.y + 2, text, white);
        }
        /* the kind, the code and (if the sign shows the code) the name */
        const bool named = sign_name || !j.big[0];   /* the name is already up there */
        snprintf(text, sizeof(text), "%s%s%s%s%s", j.what, j.big[0] ? "  " : "", j.big, named ? "" : "  ", named ? "" : j.name);
        snprintf(up, sizeof(up), "%.*s", inner > 0 && inner < 31 ? inner : 31, text);
        tui_put_str(sf, box, x, box.y + 4, up, LS_ATTR_DIM);
        hero_meter(sf, box, x, box.y + 6, inner, j.frac, hue);
        int ry = box.y + 10;
        if (j.cells) {
            tui_put_str(sf, box, x, ry, "CELLS", LS_ATTR_DIM);
            snprintf(text, sizeof(text), "%u/%u", j.have, j.cells);
            if ((int)strlen(text) <= 7) tui_put_str(sf, box, x, ry + 1, text, LS_ATTR_DIM);
            hero_cells(sf, box, x + 7, ry, inner - 7, 3, j.have, j.cells, live, hue);
            ry += 4;
        }
        /* speed: the trace, then the figures beside it */
        tui_put_str(sf, box, x, ry, "SPEED", LS_ATTR_DIM);
        const int tw = inner - 7 - 14 > 24 ? 24 : inner - 7 - 14;
        hero_trace(sf, box, x + 7, ry, tw, hue);
        const int fx = x + 7 + tw + 2; const double sp = hero_speed();
        if (j.waiting && card_places.message[0]) {
            snprintf(text, sizeof(text), "%.*s", inner > 0 ? inner : 0, card_places.message);
            tui_put_str(sf, box, x, ry + 2, text, bright);
        } else if (sp > 1000) {
            snprintf(text, sizeof(text), "%.1f MB/s", sp / 1e6); tui_put_str(sf, box, fx, ry, text, white);
            if (j.frac > 0 && j.bytes_total > 0) {
                const double left = (1.0 - j.frac) * j.bytes_total / sp;
                if (left < 3600) snprintf(text, sizeof(text), "%dm%02ds left", (int)left / 60, (int)left % 60);
                else snprintf(text, sizeof(text), "%.1fh left", left / 3600);
                tui_put_str(sf, box, fx, ry + 1, text, LS_ATTR_DIM);
            }
        } else tui_put_str(sf, box, fx, ry, live ? "starting" : "no data", LS_ATTR_FAINT);
        return box.y + box.h + 1;
    }
    /* idle: updates waiting, all ready, or nothing yet; each with its picture */
    int stale = 0; for (int i = 0; i < US_N; i++) if (us_state[i].known && us_state[i].outdated) stale++;
    tui_rect box = tui_rect_make(body.x, y, body.w, 7);
    const int ax = box.x + 2, tx = box.x + 16;
    const tui_rect tr = tui_rect_make(tx, box.y + 1, box.w - (tx - box.x) - 2, 5);
    const uint8_t yel = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    if (card_update_n || stale) {
        const int count = card_update_n ? card_update_n : stale;
        ls_panel_box(sf, box, card_update_n ? "UPDATING" : "UPDATES READY", TUI_YELLOW);
        hero_art(sf, box, ax, box.y + 1, HERO_FETCH, TUI_YELLOW);
        snprintf(text, sizeof(text), "%d", count);
        const int end = ls_calls_big_text(sf, tr, tx, box.y + 1, text, yel);
        tui_put_str(sf, tr, end + 2, box.y + 2, card_update_n ? "waiting" : "newer", INK);
        tui_put_str(sf, tr, end + 2, box.y + 3, card_update_n ? "to update" : (count == 1 ? "region" : "regions"), LS_ATTR_DIM);
        if (card_update_n) tui_put_str(sf, tr, tx, box.y + 5, "one after another", LS_ATTR_DIM);
        else { tui_put_str(sf, tr, tx, box.y + 5, " U  UPDATE ALL ", TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)); card_update_row = box.y + 5; }
    } else if (card_n) {
        ls_panel_box(sf, box, "MAPS READY", TUI_GREEN);
        hero_art(sf, box, ax, box.y + 1, HERO_MAP, TUI_GREEN);
        ls_calls_big_text(sf, tr, tx, box.y + 1, "READY", ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
        snprintf(text, sizeof(text), "%d region%s %d place%s %d file%s", card_states, card_states == 1 ? "" : "s",
                 card_place_n, card_place_n == 1 ? "" : "s", card_files, card_files == 1 ? "" : "s");
        text[ls_fit_words(text, tr.w)] = 0;
        tui_put_str(sf, tr, tx, box.y + 4, text, INK);
        const bool same = card_matches(text, sizeof(text));
        tui_put_str(sf, tr, tx, box.y + 5, text, same ? LS_ATTR_DIM : yel);
    } else {
        ls_panel_box(sf, box, "NO MAPS YET", TUI_CYAN);
        hero_art(sf, box, ax, box.y + 1, HERO_GLOBE, TUI_CYAN);
        tui_put_str(sf, tr, tx, box.y + 1, "GET MAPS", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, tr, tx, box.y + 2, "whole regions, free to z12", INK);
        tui_put_str(sf, tr, tx, box.y + 4, "SEARCH", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, tr, tx, box.y + 5, "the area around one place", INK);
    }
    return box.y + box.h + 1;
}

/* ---- the desk window's top of ON THIS CARD --------------------------------
   A download as a desktop would show it: a group with the region's name on
   its frame, the bar and its scale, the percent on a VFD, cells, and the
   speed trace with its figures. Idle: one line in a short group. All of it
   follows the same real numbers as the handheld's hero panel. */
static int card_row_h = 2;
static ls_slide_pick_t card_slide;
#if LS_TUI_HAS_COMPACT
static int desk_hero(tui_surface *sf, tui_rect body, int y) {
    hero_job_t j; hero_job(&j); hero_track(&j);
    char text[96], cap[48];
    const int64_t now = esp_timer_get_time();
    const uint8_t white = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    if (j.on) {
        const uint8_t hue = j.waiting ? TUI_YELLOW : TUI_GREEN;
        snprintf(cap, sizeof(cap), "%s %.28s", j.waiting ? "Waiting:" : "Downloading", j.name);
        const tui_rect g = ls_dui_group(sf, tui_rect_make(body.x, y, body.w, 8), cap);
        const bool rx = hero_rate.rx_at && now - hero_rate.rx_at < 1500000;
        tui_put_str(sf, body, body.x + body.w - 7, y, " RX ", rx ? TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT) : LS_ATTR_FAINT);
        const int x = g.x + 1, w = g.w - 2;
        snprintf(text, sizeof(text), "%s%s%s", j.what, j.big[0] ? "  " : "", j.big);
        tui_put_str(sf, g, x, g.y, text, LS_ATTR_DIM);
        if (j.cells) {
            snprintf(text, sizeof(text), "%u of %u cells", j.have, j.cells);
            tui_put_str(sf, g, x + w - (int)strlen(text), g.y, text, white);
        }
        const int vw = 9;
        if (j.frac >= 0) {
            snprintf(text, sizeof(text), "%d%%", (int)(j.frac * 100.0f));
            ls_dui_vfd(sf, tui_rect_make(x + w - vw, g.y + 1, vw, 1), text,
                       (hue == TUI_GREEN ? LS_DUI_VFD_GREEN : LS_DUI_VFD_AMBER) | LS_DUI_VFD_SMALL);
        }
        hero_meter(sf, g, x, g.y + 1, w - vw - 1, j.frac, hue);
        tui_put_str(sf, g, x, g.y + 4, "Speed", LS_ATTR_DIM);
        const int tw = w - 8 - 22 > 30 ? 30 : w - 8 - 22;
        if (tw > 4) {             /* the speed trace is a graph: a black strip of its own */
            ls_dab_art_strip(sf, tui_rect_make(x + 7, g.y + 4, tw, 2));
            hero_trace(sf, g, x + 7, g.y + 4, tw, hue);
            ls_dab_art_end();
        }
        const int fx = x + 7 + (tw > 4 ? tw : 0) + 2;
        const double sp = hero_speed();
        if (j.waiting && card_places.message[0]) {
            snprintf(text, sizeof(text), "%.*s", w - (fx - x) > 0 ? w - (fx - x) : 0, card_places.message);
            tui_put_str(sf, g, fx, g.y + 4, text, white);
        } else if (sp > 1000) {
            snprintf(text, sizeof(text), "%.1f MB/s", sp / 1e6);
            tui_put_str(sf, g, fx, g.y + 4, text, white);
            if (j.frac > 0 && j.bytes_total > 0) {
                const double left = (1.0 - j.frac) * j.bytes_total / sp;
                if (left < 3600) snprintf(text, sizeof(text), "%dm%02ds left", (int)left / 60, (int)left % 60);
                else snprintf(text, sizeof(text), "%.1fh left", left / 3600);
                tui_put_str(sf, g, fx, g.y + 5, text, LS_ATTR_DIM);
            }
        } else tui_put_str(sf, g, fx, g.y + 4, rx ? "starting" : "no data yet", LS_ATTR_FAINT);
        return y + 9;
    }
    int stale = 0; for (int i = 0; i < US_N; i++) if (us_state[i].known && us_state[i].outdated) stale++;
    const tui_rect g = ls_dui_group(sf, tui_rect_make(body.x, y, body.w, 3), "Downloads");
    if (card_update_n) {
        snprintf(text, sizeof(text), "Updating %d region%s, one after another.", card_update_n, card_update_n == 1 ? "" : "s");
        tui_put_str(sf, g, g.x + 1, g.y, text, white);
    } else if (stale) {
        snprintf(text, sizeof(text), "%d region%s newer on the server.", stale, stale == 1 ? " is" : "s are");
        tui_put_str(sf, g, g.x + 1, g.y, text, white);
        ls_dui_key(sf, g, g.x + (int)strlen(text) + 3, g.y, "Update all  U", false, false, TUI_YELLOW, NULL);
        card_update_row = g.y;
    } else if (card_n) {
        char how[48];
        const bool same = card_matches(how, sizeof(how));
        snprintf(text, sizeof(text), "No download running. %s.", same ? "Every region matches the server" : how);
        tui_put_str(sf, g, g.x + 1, g.y, text, same ? LS_ATTR_DIM : ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
    }
    else tui_put_str(sf, g, g.x + 1, g.y, "No download running. Get maps fetches whole regions; Search, one place.", LS_ATTR_DIM);
    return y + 4;
}

/* The card's regions as a table in the well: one row each, under a header. */
static void desk_card_rows(tui_surface *sf, tui_rect area) {
    const uint8_t head = ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const int cn = area.x + 1, cm = area.x + 30, cs = area.x + area.w - 22, cc = area.x + area.w - 12;
    tui_put_str(sf, area, cn, area.y, "Region", head);
    tui_put_str(sf, area, cm, area.y, "Maps", head);
    tui_put_str(sf, area, cs, area.y, "Size", head);
    tui_put_str(sf, area, cc, area.y, "Cells", head);
    card_area = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    card_row_h = 1;
    card_visible = card_area.h > 0 ? card_area.h : 1;
    if (card_sel < card_first) card_first = card_sel;
    if (card_sel >= card_first + card_visible) card_first = card_sel - card_visible + 1;
    if (!card_n) {
        line(sf, card_area, card_area.y, catalog.sd ? "No maps on the card yet." : "No SD card. Insert a card to install maps.", LS_ATTR_DIM);
        return;
    }
    for (int i = card_first; i < card_n && i < card_first + card_visible; i++) {
        const card_row_t r = card[i]; const int ry = card_area.y + i - card_first;
        const tui_rect row = tui_rect_make(card_area.x, ry, card_area.w, 1);
        const uint8_t band = ls_dui_line(sf, row, i == card_sel, true);
        uint8_t ink = band ? band : INK, state = ink;
        char name[48] = "", maps[40] = "", size[16] = "", cells[24] = "";
        if (r.kind == 's') {
            const us_state_t *s = &us_state[r.index]; const bool all = s->cells && s->have >= s->cells;
            snprintf(name, sizeof(name), "%s  %s", us_state[r.index].code, s->name);
            if (s->outdated) {
                snprintf(maps, sizeof(maps), "update %u", s->outdated);
                if (!band) state = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
            } else {
                snprintf(maps, sizeof(maps), "z0-%d%s%s", us_free_z, all ? "" : " part", s->detail ? " + detail" : "");
                if (!band) state = all ? (s->detail ? TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK) : GOOD)
                                       : ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
            }
            snprintf(size, sizeof(size), "%.0f MB", (s->base + (s->detail ? s->extra : 0)) / 1e6);
            snprintf(cells, sizeof(cells), "%u/%u", s->have, s->cells);
        } else if (r.kind == 'p') {
            const char *pn = card_places.library[r.index]; const bool queued = !strncmp(pn, "[queued] ", 9);
            snprintf(name, sizeof(name), "Place  %s", queued ? pn + 9 : pn);
            snprintf(maps, sizeof(maps), "%s", queued ? "queued" : "around a place");
            if (!band) state = queued ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : GOOD;
        } else {
            static const char *const SHORT[] = { "not on card", "on card", "partial", "update" };
            const ls_tile_region *g = &catalog.region[r.index];
            snprintf(name, sizeof(name), "File  %s%s", g->name, !strcmp(g->file, active_file) ? " [in MAP]" : "");
            snprintf(maps, sizeof(maps), "z%d-%d %s", g->zmin, g->zmax, SHORT[g->status & 3]);
            snprintf(size, sizeof(size), "%.1f MB", g->local_bytes / 1e6);
            if (!band) state = g->status == 1 ? GOOD : LS_ATTR_DIM;
        }
        const tui_rect cut = tui_rect_make(cn, ry, cm - cn - 1, 1);
        tui_put_str(sf, cut, cn, ry, name, ink);
        tui_put_str(sf, tui_rect_make(cm, ry, cs - cm - 1, 1), cm, ry, maps, state);
        tui_put_str(sf, row, cs, ry, size, ink);
        tui_put_str(sf, row, cc, ry, cells, ink);
    }
}
#endif /* LS_TUI_HAS_COMPACT */

/* ---- WHERE THEY ARE -----------------------------------------------------
   The globe over the list, every region the card holds filled in by how it
   stands. A finger turns it, a tap on a region picks its row, and a tap on
   one the card has not got opens it under GET MAPS. */
static tui_rect planet, planet_in, planet_out;
static struct { bool held,moved; float lat,lon; int64_t lift; } planet_drag;
static int planet_aimed=-2;
static uint32_t planet_sum;

static bool card_code(const card_row_t *r,char code[8]) {
    code[0]=0;
    if(r->kind=='s') snprintf(code,8,"US-%s",us_state[r->index].code);
    else if(r->kind=='w') {
        const char *name=card_places.library[r->index];
        if(!strncmp(name,"[queued] ",9)) name+=9;
        snprintf(code,8,"%.*s",(int)strcspn(name," "),name);
    }
    return code[0]!=0;
}
/* whole green, with detail magenta, part of it yellow, older than the server bright yellow */
static uint8_t card_hue(const card_row_t *r) {
    if(r->kind=='s') {
        const us_state_t *s=&us_state[r->index];
        if(s->outdated) return TUI_YELLOW|TUI_BRIGHT;
        if(!s->cells || s->have<s->cells) return TUI_YELLOW;
        return s->detail?TUI_MAGENTA|TUI_BRIGHT:TUI_GREEN|TUI_BRIGHT;
    }
    if(r->kind=='r') { const int st=catalog.region[r->index].status; return st==1?TUI_GREEN|TUI_BRIGHT:st==3?TUI_YELLOW|TUI_BRIGHT:TUI_YELLOW; }
    return !strncmp(card_places.library[r->index],"[queued] ",9)?TUI_YELLOW:TUI_GREEN|TUI_BRIGHT;
}
/* Asked for every run of cells on the globe, so the card's list is worked out
   once before the drawing (planet_draw). */
static EXT_RAM_BSS_ATTR struct { char code[8]; uint8_t hue; } planet_card[sizeof(card)/sizeof(card[0])];
static uint8_t planet_fill(const char *code,void *ctx) {
    (void)ctx;
    for(int i=0;i<card_n;i++) if(planet_card[i].code[0] && !strcmp(planet_card[i].code,code)) return planet_card[i].hue;
    return 0;
}
static void planet_draw(tui_surface *sf,tui_rect box) {
    char code[8]="",t[48];
    const bool have=card_sel<card_n && card_code(&card[card_sel],code);
    ls_panel_box(sf,box,NULL,TUI_BLUE);
    const tui_rect in=tui_rect_make(box.x+1,box.y+1,box.w-2,box.h-2);
    planet=in; planet_in.w=planet_out.w=0;
    const int state=ls_globe_load(NULL);
    if(!ls_globe_has_shapes()) {
        planet.w=0;
        if(state==LS_GLOBE_LOADING) line(sf,in,in.y+in.h/2,"reading the outlines",LS_ATTR_DIM);
        else globe(sf,in,1);                     /* no outlines on this card yet: the built-in land */
        return;
    }
    uint32_t sum=(uint32_t)card_n;
    for(int i=0;i<card_n;i++) {
        (void)card_code(&card[i],planet_card[i].code);
        planet_card[i].hue=card_hue(&card[i]);
        sum=sum*31u+planet_card[i].hue+(uint32_t)card[i].index*7u;
    }
    if(sum!=planet_sum || planet_aimed==-2) { planet_sum=sum; ls_globe_refill(); }
    if(card_sel!=planet_aimed) {
        float la,lo;
        if(have && ls_globe_region(code,NULL,0,&la,&lo)) ls_globe_target(la,lo,code[2]?10.0f:2.0f);
        else if(planet_aimed==-2) { double a,b; ls_map_get_center(&a,&b); ls_globe_target((float)a,(float)b,3.0f); }
        planet_aimed=card_sel;
    }
    const int zx=in.x+in.w-11;
    planet_in=tui_rect_make(zx,in.y,5,2); planet_out=tui_rect_make(zx+6,in.y,5,2);
    int sc,sr,c,r; const int64_t now=esp_timer_get_time();
    if(ls_tui_touch_held(&sc,&sr,&c,&r)) {
        if(!planet_drag.held && tui_rect_contains(in,sc,sr) && !tui_rect_contains(planet_in,sc,sr) && !tui_rect_contains(planet_out,sc,sr)) {
            planet_drag.held=true; planet_drag.moved=false;
            ls_globe_view(&planet_drag.lat,&planet_drag.lon,NULL);
        }
        if(planet_drag.held && (planet_drag.moved || c!=sc || r!=sr)) {
            planet_drag.moved=true; ls_globe_drag(planet_drag.lat,planet_drag.lon,c-sc,r-sr);
        }
    } else {
        if(planet_drag.held && planet_drag.moved) planet_drag.lift=now;
        planet_drag.held=planet_drag.moved=false;
    }
    ls_globe_draw(sf,in,planet_fill,NULL,have?code:NULL,LS_GLOBE_PACKS);
    const uint8_t kc=ls_ink(LS_INK_KEY,TUI_ATTR(TUI_BLACK,TUI_WHITE));
    tui_fill(sf,planet_in,' ',kc); tui_fill(sf,planet_out,' ',kc);
    tui_put_char(sf,in,zx+2,in.y,'+',kc); tui_put_char(sf,in,zx+8,in.y,'-',kc);
    if(have) {
        char name[32]="";
        (void)ls_globe_region(code,name,sizeof(name),NULL,NULL);
        snprintf(t,sizeof(t)," %.32s ",name[0]?name:code);
        tui_put_str(sf,box,box.x+1,box.y,t,ls_ink(LS_INK_CAPTION,TUI_ATTR(TUI_BLACK,TUI_BLUE|TUI_BRIGHT)));
    }
    /* what the colours are, with how many of each */
    static const struct { uint8_t hue; const char *word; } KIND[]={{TUI_GREEN|TUI_BRIGHT,"whole"},{TUI_MAGENTA|TUI_BRIGHT,"detail"},{TUI_YELLOW,"part"},{TUI_YELLOW|TUI_BRIGHT,"update"}};
    int x=box.x+2;
    for(int k=0;k<4;k++) {
        int n=0; for(int i=0;i<card_n;i++) n+=card_hue(&card[i])==KIND[k].hue;
        if(!n) continue;
        snprintf(t,sizeof(t)," %d %s ",n,KIND[k].word);
        if(x+(int)strlen(t)>box.x+box.w-1) break;
        tui_put_str(sf,box,x,box.y+box.h-1,t,ls_ink_hue(TUI_ATTR(KIND[k].hue,TUI_BLACK)));
        x+=(int)strlen(t);
    }
}
static void planet_zoom(bool in) {
    float la,lo,z; ls_globe_view(&la,&lo,&z); ls_globe_target(la,lo,in?z*1.6f:z/1.6f);
}
static bool planet_touch(int col,int row) {
    if(tui_rect_contains(planet_in,col,row)) { planet_zoom(true); return true; }
    if(tui_rect_contains(planet_out,col,row)) { planet_zoom(false); return true; }
    if(!planet.w || !tui_rect_contains(planet,col,row)) return false;
    if(esp_timer_get_time()-planet_drag.lift<300000) return true;       /* the lift that ended a turn */
    char code[8]="",c[8];
    const int level=ls_globe_hit(col,row,code,NULL,NULL);
    if(level<0) return true;
    for(int i=0;i<card_n;i++) if(card_code(&card[i],c) && !strcmp(c,code)) {
        if(i==card_sel) card_manage(); else card_sel=i;
        return true;
    }
    char cc[3]={code[0],code[1],0};
    if(level>0) { picker_manage(cc,!strcmp(cc,"US")?code+3:code); return true; }
    const int i=picker_country_index(cc);
    if(i>=0) { picker_start(); picker_open_country(i); }
    return true;
}

/* The card as one bar: maps, everything else on it, what is free. */
static void card_storage(tui_surface *sf,tui_rect r) {
    if(!catalog.sd || !catalog.total) { line(sf,r,r.y,"NO SD CARD",LS_ATTR_DIM); return; }
    double maps=0; for(int i=0;i<card_n;i++) {
        const card_row_t *c=&card[i];
        if(c->kind=='s') { const us_state_t *s=&us_state[c->index]; if(s->cells) maps+=(double)(s->base+(s->detail?s->extra:0))*(s->have+s->outdated)/s->cells; }
        else if(c->kind=='r') maps+=(double)catalog.region[c->index].local_bytes;
    }
    const double total=(double)catalog.total,used=total-(double)catalog.free;
    if(maps>used) maps=used;
    const struct { double b; const char *word; char ch; uint8_t at; } P[3]={
        {maps,"MAPS",'#',ls_ink_hue(TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK))},
        {used-maps,"OTHER",'=',ls_ink_hue(TUI_ATTR(TUI_BLUE|TUI_BRIGHT,TUI_BLACK))},
        {(double)catalog.free,"FREE",'.',LS_ATTR_DIM}};
    char t[32]; const int w=r.w-4; int x=r.x+2,bx=r.x+2;
    tui_put_char(sf,r,r.x+1,r.y+1,'[',LS_ATTR_DIM); tui_put_char(sf,r,r.x+r.w-2,r.y+1,']',LS_ATTR_DIM);
    for(int i=0;i<3;i++) {
        int n=(int)lround(P[i].b/total*w); if(P[i].b>0 && n<1) n=1;
        if(i==2) n=r.x+2+w-bx;
        for(int k=0;k<n && bx<r.x+2+w;k++) tui_put_char(sf,r,bx++,r.y+1,P[i].ch,P[i].at);
        if(P[i].b>=1e9) snprintf(t,sizeof(t),"%s %.1f GB",P[i].word,P[i].b/1e9); else snprintf(t,sizeof(t),"%s %.0f MB",P[i].word,P[i].b/1e6);
        const int tx=i==2?r.x+r.w-2-(int)strlen(t):x;
        tui_put_str(sf,r,tx,r.y,t,P[i].at); x=tx+(int)strlen(t)+3;
    }
}

#if LS_HAS_SLIDES
/* ON THIS CARD on the square glass: the room left, what the card holds with
   how much of each is there, three keys. A download takes the top. */
static ls_sq_key_t sq_k[3]; static tui_rect sq_keys_at,sq_tab[2]; static bool sq_globe;
static void card_square(tui_surface *sf,tui_rect a) {
    char t[96];
    hero_job_t j; hero_job(&j);
    int stale=0; for(int i=0;i<US_N;i++) if(us_state[i].known && us_state[i].outdated) stale++;
    tui_rect b=tui_rect_make(a.x+1,a.y,a.w-2,a.h-5);
    const bool shapes=ls_globe_load(NULL)==LS_GLOBE_READY || ls_globe_has_shapes();
    memset(sq_tab,0,sizeof(sq_tab)); planet.w=0;
    if(shapes) { static const char *const TAB[2]={"LIST","GLOBE"}; sq_tabs(sf,a,TAB,2,sq_globe,NULL,sq_tab); b.y+=SQ_TAB_ROWS; b.h-=SQ_TAB_ROWS; }
    int y=b.y;
    sq_k[0]=(ls_sq_key_t){"GET MAPS",TUI_GREEN,false,'m',"world"};
    sq_k[1]=stale?(ls_sq_key_t){"UPDATE",TUI_MAGENTA,false,'u',"all"}:(ls_sq_key_t){"SEARCH",TUI_YELLOW,false,'s',"a place"};
    sq_k[2]=(ls_sq_key_t){"MAP",TUI_CYAN,false,'a',"open"};
    sq_keys_at=tui_rect_make(a.x,a.y+a.h-4,a.w,4);
    ls_sq_keys_draw(sf,sq_keys_at,sq_k,3);
    if(shapes && sq_globe) {
        card_row_h=3; card_area=tui_rect_make(0,0,0,0);
        planet_draw(sf,tui_rect_make(b.x,b.y,b.w,b.h-2));
        card_storage(sf,tui_rect_make(b.x,b.y+b.h-2,b.w,2));
        return;
    }
    if(catalog.sd) snprintf(t,sizeof(t),"%.1f GB free",catalog.free/1e9); else snprintf(t,sizeof(t),"NO SD CARD");
    tui_put_str(sf,b,b.x,y,t,SQ_BRIGHT(catalog.sd?TUI_GREEN:TUI_RED));
    if(!catalog.sd) t[0]=0;
    else if(!card_listed && !card_n) snprintf(t,sizeof(t),"reading the card");
    else snprintf(t,sizeof(t),card_place_n?"%d region%s, %d place%s":"%d region%s",card_states+card_files,card_states+card_files==1?"":"s",card_place_n,card_place_n==1?"":"s");
    tui_put_str(sf,b,b.x+b.w-(int)strlen(t),y++,t,SQ_BRIGHT(TUI_CYAN));
    card_server_draw(sf,b,&y);
    if(j.on) y=hero_draw(sf,b,y)-1;
    else if(stale) { snprintf(t,sizeof(t),"%d region%s newer on the server",stale,stale==1?" is":"s are"); tui_put_str(sf,b,b.x,y++,t,SQ_BRIGHT(TUI_YELLOW)); }
    y++;
    card_row_h=3;
    card_area=tui_rect_make(b.x,y,b.w,b.y+b.h-y-1);
    card_visible=card_area.h/3; if(card_visible<1) card_visible=1;
    if(card_first>card_n-card_visible) card_first=card_n-card_visible;
    if(card_first<0) card_first=0;
    if(!card_n && catalog.sd && card_listed && !j.on) tui_put_str(sf,card_area,b.x,y+1,"No maps on the card yet",SQ_BRIGHT(TUI_YELLOW));
    for(int i=card_first;i<card_n && i<card_first+card_visible;i++) {
        const card_row_t r=card[i]; const tui_rect w=tui_rect_make(b.x,y+(i-card_first)*3,b.w,3);
        char name[64],right[24]="",low[64]=""; uint8_t hue=TUI_CYAN; unsigned have=0,all=0;
        if(r.kind=='s') {
            const us_state_t *s=&us_state[r.index]; have=s->have; all=s->cells;
            hue=s->outdated?TUI_MAGENTA:have>=all?TUI_GREEN:TUI_YELLOW;
            snprintf(name,sizeof(name),"%s  %s",s->code,s->name);
            snprintf(right,sizeof(right),"%.0f MB",(s->base+(s->detail?s->extra:0))/1e6);
            if(s->outdated) { have=s->outdated; snprintf(low,sizeof(low),"%u older",s->outdated); }
            else snprintf(low,sizeof(low),have>=all?"all of it":"%u of %u",have,all);
        } else if(r.kind=='p' || r.kind=='w') {
            const char *n=card_places.library[r.index]; const bool q=!strncmp(n,"[queued] ",9);
            snprintf(name,sizeof(name),"%.60s",q?n+9:n); hue=q?TUI_YELLOW:TUI_GREEN;
            snprintf(low,sizeof(low),"%s%s",r.kind=='w'?"region":"place",q?", waiting to download":", on the card");
        } else {
            const ls_tile_region *g=&catalog.region[r.index];
            snprintf(name,sizeof(name),"%.60s",g->name); snprintf(right,sizeof(right),"%.1f MB",g->local_bytes/1e6);
            hue=g->status==1?TUI_GREEN:TUI_YELLOW;
            snprintf(low,sizeof(low),"file z%d-%d, %s%s",g->zmin,g->zmax,g->status==1?"on the card":g->status==3?"an older one":"part of it",!strcmp(g->file,active_file)?", in MAP":"");
        }
        tui_put_str(sf,tui_rect_make(w.x,w.y,w.w-10,1),w.x,w.y,name,SQ_BRIGHT(TUI_WHITE));
        tui_put_str(sf,w,w.x+w.w-(int)strlen(right),w.y,right,SQ_BRIGHT(hue));
        if(all) {                        /* a mark a cell while they fit, else their share */
            const int room=w.w-12, n=all<=(unsigned)room/2?(int)all*2:room, lit=(int)((uint64_t)have*(unsigned)n/all);
            for(int k=0;k<n;k++) { if(n<room && (k&1)) continue; tui_put_char(sf,w,w.x+k,w.y+1,k<lit?'#':'-',k<lit?SQ_BRIGHT(hue):LS_ATTR_FAINT); }
            tui_put_str(sf,w,w.x+w.w-(int)strlen(low),w.y+1,low,SQ_INK(hue));
        } else tui_put_str(sf,w,w.x,w.y+1,low,SQ_INK(hue));
    }
    sq_place(sf,tui_rect_make(a.x,card_area.y,a.w,card_area.h),card_first,card_n,card_visible,TUI_CYAN);
}
#endif

static void card_draw(tui_surface *sf,tui_rect body) {
    card_build();
    if(card_open_to>=0) {                     /* an OPEN waiting for the outlines; no file: give up */
        const int v=ls_globe_load(NULL), i=card_open_to;
        if(v!=LS_GLOBE_LOADING) { card_open_to=-1; if(ls_globe_has_shapes() && card_open_state(i)) return; }
    }
    int y=body.y;
    card_update_row=-1;
#if LS_HAS_SLIDES
    if(ls_tui_is_square() && !card_n && sq_no_wifi_module()) {       /* nothing to manage and no way to fetch: the world this board carries */
        char t[64];
        card_row_h=2;card_visible=1;card_area=tui_rect_make(0,0,0,0);card_server_row=-1;
        tui_put_str(sf,body,body.x+1,y,"NO WI-FI ADD-ON",TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        snprintf(t,sizeof(t),catalog.sd?"SD %.1f GB free":"NO SD CARD",catalog.free/1e9);
        tui_put_str(sf,body,body.x+body.w-1-(int)strlen(t),y,t,TUI_ATTR(catalog.sd?TUI_GREEN:TUI_YELLOW,TUI_BLACK));
        (void)ls_globe_load(NULL);
        if(ls_globe_has_shapes()) ls_globe_draw(sf,tui_rect_make(body.x,y+2,body.w,body.h-5),NULL,NULL,NULL,LS_GLOBE_PACKS);
        snprintf(t,sizeof(t),"coastlines built in, 0 maps on the card");
        tui_put_str(sf,body,body.x+(body.w-(int)strlen(t))/2,body.y+body.h-2,t,INK);
        return;
    }
#endif
#if LS_HAS_SLIDES
    if(ls_tui_is_square()) { card_square(sf,body); return; }
#endif
    card_server_draw(sf,body,&y);
    card_row_h=2; planet.w=planet_in.w=planet_out.w=0;
    const int need=card_n*2+1;
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk()) y=desk_hero(sf,body,y); else
#endif
    if(!ls_tui_compact() && body.w>=100 && body.h<40) {
        /* landscape: the panel on the left and the list beside it; full
           width, a download left room for one region */
        const int top=y, hw=body.w/2-1;
        const int hy=hero_draw(sf,tui_rect_make(body.x,y,hw,body.h),y)-1, ph=body.y+body.h-hy;
        if(ph>=8) planet_draw(sf,tui_rect_make(body.x,hy,hw,ph));
        body.x+=hw+2; body.w-=hw+2; y=top;
    } else if(!ls_tui_compact() && body.h<34) {
        /* a square: the globe stands in for the READY panel; news still has its own */
        bool news=!card_n || card_update_n; hero_job_t j; hero_job(&j);
        for(int i=0;i<US_N;i++) news|=us_state[i].known && us_state[i].outdated;
        if(news || j.on) y=hero_draw(sf,body,y);
        else { const int ph=body.h-3-1-6<14?body.h-3-1-6:14; if(ph>=6) { planet_draw(sf,tui_rect_make(body.x,y,body.w,ph)); y+=ph; } }
    } else {
        y=hero_draw(sf,body,y)-(ls_tui_compact()?0:1);
        const int room=body.y+body.h-4-y;
        int ph=room-need; if(ph<14) ph=14; if(ph>30) ph=30;
        if(!ls_tui_compact() && room-ph>=9) { planet_draw(sf,tui_rect_make(body.x,y,body.w,ph)); y+=ph; }
    }
    char text[160];
    if(catalog.sd && !card_listed) snprintf(text,sizeof(text),"ON THIS CARD   checking the region maps...");
    else snprintf(text,sizeof(text),body.w<46?"ON CARD  %d region%s  %d place%s  %d file%s":"ON THIS CARD   %d region%s  %d place%s  %d file%s",card_states,card_states==1?"":"s",
             card_place_n,card_place_n==1?"":"s",card_files,card_files==1?"":"s");
    line(sf,body,y++,text,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    tui_rect storage=tui_rect_make(body.x,body.y+body.h-3,body.w,3);
    card_area=tui_rect_make(body.x,y,body.w,storage.y-y-1);
    if(ls_tui_compact()) {
        /* A desk window: the regions in a white well, the card in a group box. */
        const tui_rect g=ls_dui_group(sf,tui_rect_make(body.x,body.y+body.h-4,body.w,4),"Storage");
        storage=tui_rect_make(g.x+1,g.y,g.w-2,2);
        const tui_rect w=ls_dui_well(sf,tui_rect_make(body.x,y,body.w,body.y+body.h-4-y),NULL);
        card_area=tui_rect_make(w.x+1,w.y,w.w-2,w.h);
#if LS_TUI_HAS_COMPACT
        if(ls_dui_desk()) { desk_card_rows(sf,card_area); goto storage_line; }
#endif
    }
    if(card_n) {                                     /* under the list and its page line */
        tui_rect all=card_area; all.h++;
        ls_open_key(sf,&all,"MANAGE",TUI_GREEN);
        card_area.h=all.h-1;
    }
    card_visible=card_area.h/2; if(card_visible<1) card_visible=1;
    ls_slide_view(&card_slide,tui_rect_make(card_area.x,card_area.y,card_area.w,card_visible*2),2,&card_first,card_n,card_visible,&card_sel);
    if(!card_n) {
        line(sf,card_area,card_area.y+1,catalog.sd?"No maps on the card yet.":"No SD card. Insert a card to install maps.",LS_ATTR_DIM);
    }
    for(int i=card_first;i<card_n && i<card_first+card_visible;i++) {
        const card_row_t r=card[i]; const int ry=card_area.y+(i-card_first)*2;
        tui_rect row=tui_rect_make(card_area.x,ry,card_area.w,2);
        const bool band=i==card_sel && ls_tui_compact();
        const uint8_t bd=ls_ink(LS_INK_SELECT,TUI_ATTR(TUI_WHITE,TUI_BLUE));
        if(band) tui_fill(sf,row,' ',bd);
        else if(i==card_sel) ls_fill_dither(sf,row,LS_DITHER_LIGHT,TUI_CYAN);
        const char *mark=i==card_sel?"> ":"  ";
        if(r.kind=='s') {
            const us_state_t *s=&us_state[r.index]; const bool all=s->cells && s->have>=s->cells;
            if(s->outdated) {
                snprintf(text,sizeof(text),"%s%s  %s",mark,us_state[r.index].code,s->name); line(sf,row,ry,text,band?bd:(INK));
                snprintf(text,sizeof(text),"    UPDATE  %u/%u cells older than server",s->outdated,s->cells);
                line(sf,row,ry+1,text,band?bd:(ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK))));
                continue;
            }
            snprintf(text,sizeof(text),"%s%s  %s",mark,us_state[r.index].code,s->name); line(sf,row,ry,text,band?bd:(INK));
            snprintf(text,sizeof(text),"    z0-%d%s  %.0f MB  %u/%u",us_free_z,s->detail?" + DETAIL":"",
                     (s->base+(s->detail?s->extra:0))/1e6,s->have,s->cells);
            if(!band && row.w>=(int)strlen(text)+12) {      /* a mark a cell, as they lie on the card */
                const int cw=s->cells<14?(int)s->cells:14;
                hero_cells(sf,row,row.x+row.w-cw-1,ry+1,cw,1,s->have,s->cells,false,all?s->detail?TUI_MAGENTA:TUI_GREEN:TUI_YELLOW);
            }
            line(sf,row,ry+1,text,band?bd:(all?(s->detail?TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK):GOOD):ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK))));
        } else if(r.kind=='p' || r.kind=='w') {
            const char *name=card_places.library[r.index]; const bool queued=!strncmp(name,"[queued] ",9);
            snprintf(text,sizeof(text),"%s%s  %s",mark,r.kind=='w'?"REGION":"PLACE",queued?name+9:name); line(sf,row,ry,text,band?bd:(INK));
            line(sf,row,ry+1,queued?"    waiting in the download queue":r.kind=='w'?"    offline region":"    the area around a searched place",band?bd:(queued?ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)):GOOD));
        } else {
            const ls_tile_region *g=&catalog.region[r.index];
            snprintf(text,sizeof(text),"%sFILE  %s%s",mark,g->name,!strcmp(g->file,active_file)?"  [IN MAP]":""); line(sf,row,ry,text,band?bd:(INK));
            static const char *const SHORT[]={"NOT ON CARD","ON CARD","PARTIAL","UPDATE"};
            snprintf(text,sizeof(text),"    region file  %.1f MB  z%d-%d  %s",g->local_bytes/1e6,g->zmin,g->zmax,SHORT[g->status&3]);
            line(sf,row,ry+1,text,band?bd:(g->status==1?GOOD:LS_ATTR_DIM));
        }
    }
    if(card_n>card_visible) {      /* a finger pages with the row's halves */
        const int py=card_area.y+card_area.h;
        snprintf(text,sizeof(text),"%d-%d of %d",card_first+1,card_first+card_visible<card_n?card_first+card_visible:card_n,card_n);
        tui_put_str(sf,body,body.x+(body.w-(int)strlen(text))/2,py,text,LS_ATTR_DIM);
        if(!ls_tui_is_square()) {
        tui_put_str(sf,body,body.x+1,py,"< PREV",card_first?INK:LS_ATTR_FAINT);
        tui_put_str(sf,body,body.x+body.w-7,py,"NEXT >",card_first+card_visible<card_n?INK:LS_ATTR_FAINT);
        }
    }
#if LS_TUI_HAS_COMPACT
storage_line:
#endif
    if(!ls_tui_compact()) { card_storage(sf,storage); return; }
    snprintf(text,sizeof(text),"SD %.2f GB free / %.2f GB used",catalog.free/1e9,(catalog.total-catalog.free)/1e9);
    line(sf,storage,storage.y,catalog.sd?text:"SD unavailable",LS_ATTR_DIM);
    ls_bar(sf,storage,1,storage.x+1,storage.w-2,catalog.total?(float)(catalog.total-catalog.free)/catalog.total:0);
}

/* The page's name, for the window's status bar. */
static const char *page_name(void) {
    return page==1?"Region info":page==2?transfer.verifying?"Verify":transfer.receiving?"Receive":"Transfer":page==3?"Confirm":page==4?"Get maps":page==5?"Region files":"On this card";
}

#if LS_TUI_HAS_COMPACT
/* The desk window: Maps and View menus over one toolbar of the page's keys. */
static bool key(ls_tk_t k,char ch);
static const char *const DESK_MENUS[] = { "Maps", "View" };
static void desk_fill(int menu, ls_dui_menu_t *m) {
    if(menu==0) {
        ls_dui_menu_item(m,"Open in MAP","A",LS_DAB_CH('a'),0);
        ls_dui_menu_item(m,"Get maps...","M",LS_DAB_CH('m'),0);
        ls_dui_menu_item(m,"Search places...","S",LS_DAB_CH('s'),0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Update all","U",LS_DAB_CH('u'),page==0?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Use the live map server","L",LS_DAB_CH('l'),page==0 && card_server_row>=0?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Refresh","R",LS_DAB_CH('r'),0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Options...","O",LS_DAB_CH('o'),0);
    } else {
        ls_dui_menu_item(m,"On this card",NULL,LS_DAB_TK(LS_TK_ESC),page==0?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,"Region files","V",LS_DAB_CH('v'),page==5?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,"Get maps","M",LS_DAB_CH('m'),page==4?LS_DUI_CHECK:0);
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 2, desk_fill, key, NULL, TUI_CYAN };
#endif

static void draw(tui_surface *sf,tui_rect a) {
    if(page!=0) planet_aimed=-2;                 /* another page turned the globe: aim it again on the way back */
    if(ls_place_search_active()) { snprintf(hint,sizeof(hint),"%s",ls_place_search_hint());ls_place_search_draw(sf,a);return; }
    snprintf(hint,sizeof(hint),"%s",page==0?"UP/DOWN pick  ENTER manage  A open in MAP  M get maps  S search  O options":
             page==3?"Y confirm  BACK keep":page==2?transfer.state==1?"BACK cancel (asks first)":"A open in MAP  BACK":
             page==1?"UP/DOWN scroll  A open in MAP  O options  BACK":"UP/DOWN region  ENTER info  M get maps  O options  BACK");
    bool copied=ls_tiles_snapshot(&catalog); ls_carto_transfer_snapshot(&transfer);
    if(map_open_done(copied))return;
    ls_carto_active_file(active_file,sizeof(active_file));
    if(transfer.state==1 && transfer.start_us!=seen_transfer) {
        seen_transfer=transfer.start_us; page=2; focus=-1; refreshed=false;
    }
    if(selected>=catalog.count) selected=catalog.count?catalog.count-1:0;
    if(page==2 && transfer.state>1 && !catalog.busy && !refreshed) { refreshed=ls_tiles_refresh(false); }
    if(page==2 && transfer.state==2 && refreshed && !catalog.busy) {
        for(int i=0;i<catalog.count;i++) if(!strcmp(catalog.region[i].file,transfer.file)) selected=i;
    }
    if(page==2 && transfer.state==0 && !catalog.busy) page=0;
    if(page==4) { picker_draw(sf,a);return; }
    const bool desk=ls_tui_compact();
    const bool sq0=ls_tui_is_square() && page==0;
    if(desk) tui_fill(sf,a,' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));
    else if(!sq0)
    ls_panel_box(sf,a,page==1?"TILES / REGION INFO":page==2?transfer.verifying?"TILES / VERIFY":transfer.receiving?"TILES / RECEIVE":"TILES / TRANSFER":page==3?"TILES / CONFIRM":page==5?"TILES / REGION FILES":"TILES / ON THIS CARD",TUI_CYAN);
    ls_btn_t btn[5]={{.label="BACK",.key='b'},{.label="OPTIONS",.value=page==5?"REGIONS":"TILES",.key='o'},
        {.label="OPEN",.value=page==0?"IN MAP":"SELECTED MAP",.key='a',.dim=page==0?card_sel>=card_n:catalog.busy || !catalog.count || !catalog.region[selected].local_bytes},{.label="SEARCH",.value="PLACES",.key='s'}};
    btn[4]=(ls_btn_t){.label="GET MAPS",.value="WORLD",.key='m'};
    int nb=5;
    const bool wide_key=a.h>=40 || a.w>=100;     /* GET MAPS across its own row, or with the rest on a square */
    get_maps_key=(tui_rect){0};
    if(page==1) { btn[1]=(ls_btn_t){.label="OPEN",.value="SELECTED MAP",.key='a',.dim=!catalog.count || !catalog.region[selected].local_bytes}; btn[2]=(ls_btn_t){.label="OPTIONS",.value="REGION",.key='o'}; nb=3; }
    if(page==2) { nb=1; btn[0].label="BACK";
        if(transfer.state==2) { btn[1]=(ls_btn_t){.label="OPEN",.value="SELECTED MAP",.key='a',.dim=catalog.busy}; nb=2; } }
    if(page==3) { btn[0].value=confirm==1?"KEEP GOING":"KEEP IT"; btn[1]=(ls_btn_t){.label="CONFIRM",.value=confirm==1?"CANCEL":"DELETE",.key='y'}; nb=2; }
    no_back=!desk && !wide_key && (page==0 || page==5);
    if(no_back) { for(int i=1;i<5;i++) btn[i-1]=btn[i]; nb=4; for(int i=0;i<4;i++) btn[i].value=NULL; }   /* a swipe is BACK here */
    int bh=ls_btn_raised_height(a,nb); tui_rect bar=tui_rect_make(a.x+1,a.y+a.h-bh-1,a.w-2,bh);
    tui_rect body=tui_rect_make(a.x+1,a.y+2,a.w-2,a.h-bh-4);
    if(sq0) body=a;
    if(!desk && !sq0 && wide_key && (page==0 || page==5)) {
        --nb;
        get_maps_key=tui_rect_make(bar.x,bar.y-bh,bar.w,bh);
        body.h-=bh;
        ls_btn_bar_grid_slot(sf,get_maps_key,btn+4,1,-1,LS_BTN_SLOT_WATERFALL,1,NULL);
    }
    if(desk) {
        /* A desk window: the keys are the toolbar on top (no BACK on the
           first page: the title bar closes the window), the chips under
           it, the page's name and news in the status bar. */
        bar=tui_rect_make(a.x,a.y,a.w,1);
        body=tui_rect_make(a.x+1,a.y+2,a.w-2,a.h-2);
        if(ls_dui_desk()) body=tui_rect_make(a.x+1,a.y+2,a.w-2,a.h-2);   /* menu bar and toolbar; the chips' news is on the bar */
        char st[96];
        snprintf(st,sizeof(st),"%s%s%s",page_name(),catalog.message[0]&&page==5?": ":"",page==5?catalog.message:"");
        ls_tui_status_set(st,NULL);
    }
    /* Chips under the title: the card, how many regions, which map is
       open, and a transfer while one runs - the state before the page. */
    if(!ls_dui_desk() && !sq0) {
        const tui_rect in=tui_rect_make(a.x+1,a.y,a.w-2,a.h);
        char chip[32];int cx=a.x+2;const int cy=a.y+1;
        if(catalog.sd)snprintf(chip,sizeof(chip),"SD %.1f GB FREE",catalog.free/1e9);else snprintf(chip,sizeof(chip),"NO SD");
        cx=ls_radio_chip(sf,in,cx,cy,chip,catalog.sd,catalog.sd?TUI_GREEN:TUI_RED)+1;
        if(page!=0) {       /* the card's own page counts what is on it, in words under this */
            snprintf(chip,sizeof(chip),"%d %s",catalog.count,catalog.count==1?"REGION":"REGIONS");
            cx=ls_radio_chip(sf,in,cx,cy,chip,catalog.count>0,TUI_CYAN)+1;
        }
        if(active_file[0])cx=ls_radio_chip(sf,in,cx,cy,"MAP OPEN",true,TUI_YELLOW)+1;
        if(transfer.state==1||transfer.state==2)cx=ls_radio_chip(sf,in,cx,cy,transfer.verifying?"VERIFYING":transfer.receiving?"RECEIVING":"TRANSFER",true,TUI_MAGENTA)+1;
        if(catalog.busy)cx=ls_radio_chip(sf,in,cx,cy,"BUSY",true,TUI_YELLOW)+1;
        (void)cx;
    }
    content_area=body;
    if(page==0) {
        card_draw(sf,body);
    } else if(page==5) {
        line(sf,body,body.y,opening?"Opening selected map...":catalog.busy?"Loading catalog / checking SD...":catalog.message,LS_ATTR_DIM);
        tui_rect storage=tui_rect_make(body.x,body.y+body.h-5,body.w,5);
        list_area=tui_rect_make(body.x,body.y+2,body.w,body.h-8); visible=list_area.h/4;
        if(body.w>90) list_area.w=body.w/2;
        if(desk) {
            const tui_rect g=ls_dui_group(sf,tui_rect_make(body.x,body.y+body.h-6,body.w,6),"Storage");
            storage=tui_rect_make(g.x+1,g.y,g.w-2,4);
            const tui_rect w=ls_dui_well(sf,tui_rect_make(list_area.x,list_area.y,list_area.w,body.h-8),NULL);
            list_area=tui_rect_make(w.x+1,w.y,w.w-2,w.h);
        }
        if(!desk && body.w<=90 && catalog.count*4+10<list_area.h) list_area.h=catalog.count?catalog.count*4:4;   /* room for the empty-library line */
        visible=list_area.h/4;
        if(visible<1) visible=1;
        if(selected<first) first=selected;
        if(selected>=first+visible) first=selected-visible+1;
        char paging[96]; LS_SNPRINTF(t_scr_tiles_prev_d_d_regions, paging,sizeof(paging),"< PREV   %d / %d REGIONS   NEXT >",catalog.count?selected+1:0,catalog.count);
        line(sf,body,body.y+1,paging,INK);
        for(int i=first;i<catalog.count && i<first+visible;i++) {
            ls_tile_region *r=&catalog.region[i]; int y=list_area.y+(i-first)*4;
            tui_rect row=tui_rect_make(list_area.x,y,list_area.w,4);
            if(i==selected) ls_fill_dither(sf,row,LS_DITHER_LIGHT,TUI_CYAN);
            char text[200]; snprintf(text,sizeof(text),"%s%s%s",i==selected?"> ":"  ",r->name,!strcmp(r->file,active_file)?" [ACTIVE]":""); line(sf,row,y,text,INK);
            LS_SNPRINTF(t_scr_tiles_s_s_2f_mb, text,sizeof(text),"  %s%s  |  %.2f MB  z%d-%d",STATES[r->status],r->verified?" verified":"",r->bytes/1e6,r->zmin,r->zmax); line(sf,row,y+1,text,r->status==1?GOOD:LS_ATTR_DIM);
            LS_SNPRINTF(t_scr_tiles_2f_2f_to_2f, text,sizeof(text),"  %.2f,%.2f to %.2f,%.2f",r->bbox[0],r->bbox[1],r->bbox[2],r->bbox[3]); line(sf,row,y+2,text,LS_ATTR_DIM);
        }
        if(!catalog.count) line(sf,list_area,list_area.y+2,catalog.sd?"No regions. REFRESH or RECEIVE to add maps.":"No SD card. Insert a card to install maps.",LS_ATTR_DIM);
        if(catalog.count && (body.w>90 || storage.y-list_area.y-list_area.h>=8)) {
            tui_rect preview=body.w>90?
                tui_rect_make(body.x+body.w/2+2,list_area.y,body.w-body.w/2-3,list_area.h):
                tui_rect_make(body.x,list_area.y+list_area.h+1,body.w,storage.y-list_area.y-list_area.h-1);
            ls_panel_box(sf,preview,"SELECTED REGION",TUI_CYAN);
            line(sf,preview,preview.y+1,catalog.region[selected].name,INK);
            globe(sf,tui_rect_make(preview.x+1,preview.y+2,preview.w-2,preview.h-4),catalog.region[selected].status==1?1:0);
            line(sf,preview,preview.y+preview.h-1,STATES[catalog.region[selected].status],LS_ATTR_DIM);
        }
        char text[160]; LS_SNPRINTF(t_scr_tiles_sd_2f_gb_free, text,sizeof(text),"SD %.2f GB free / %.2f GB used",catalog.free/1e9,(catalog.total-catalog.free)/1e9);
        line(sf,storage,storage.y,catalog.sd?text:"SD unavailable",LS_ATTR_DIM);
        ls_bar(sf,storage,1,storage.x+1,storage.w-2,catalog.total?(float)(catalog.total-catalog.free)/catalog.total:0);
        LS_SNPRINTF(t_scr_tiles_maps_2f_mb_d, text,sizeof(text),"MAPS %.2f MB  |  %d regions",catalog.maps/1e6,catalog.count); line(sf,storage,storage.y+3,text,INK);
    } else if(page==1 && catalog.count) {
        /* where it is, beside the facts or under them */
        if(!desk && body.w>90) { globe(sf,tui_rect_make(body.x+body.w/2,body.y,body.w/2,body.h),catalog.region[selected].status==1?1:0); body.w=body.w/2-1; }
        else if(!desk && body.h>=44) { globe(sf,tui_rect_make(body.x,body.y+body.h-22,body.w,22),catalog.region[selected].status==1?1:0); body.h-=23; }
        ls_tile_region *r=&catalog.region[selected]; int y=body.y-info_scroll; char text[200];
        line(sf,body,y++,r->name,INK); line(sf,body,y++,STATES[r->status],r->status==1?GOOD:LS_ATTR_DIM); y++;
        line(sf,body,y++,r->verified?"SHA256 verified":"SHA256 unverified",r->verified?GOOD:LS_ATTR_DIM);
        line(sf,body,y++,r->file,LS_ATTR_DIM);
        LS_SNPRINTF(t_scr_tiles_size_3f_mb_on, text,sizeof(text),"Size %.3f MB  |  on SD %.3f MB",r->bytes/1e6,r->local_bytes/1e6); line(sf,body,y++,text,LS_ATTR_DIM);
        if(r->partial_bytes) { LS_SNPRINTF(t_scr_tiles_partial_download_3f_mb, text,sizeof(text),"Partial download %.3f MB",r->partial_bytes/1e6); line(sf,body,y++,text,LS_ATTR_DIM); }
        snprintf(text,sizeof(text),"Zoom %d to %d",r->zmin,r->zmax); line(sf,body,y++,text,INK); y++;
        LS_SNPRINTF(t_scr_tiles_west_east_5f_5f, text,sizeof(text),"West / East  %.5f / %.5f",r->bbox[0],r->bbox[2]); line(sf,body,y++,text,LS_ATTR_DIM);
        LS_SNPRINTF(t_scr_tiles_south_north_5f_5f, text,sizeof(text),"South / North  %.5f / %.5f",r->bbox[1],r->bbox[3]); line(sf,body,y++,text,LS_ATTR_DIM); y++;
        char wrapped[6][128]; int n=ls_wrap_text(r->description,body.w-4,(char *)wrapped,sizeof(wrapped[0]),6);
        for(int i=0;i<n;i++) line(sf,body,y++,wrapped[i],LS_ATTR_DIM);
        y++;
        line(sf,body,y++,r->sha256[0]?"SHA256":"SHA256 not supplied",INK);
        int chunk=body.w-4; if(chunk>32) chunk=32; if(chunk<1) chunk=1;
        for(int i=0;r->sha256[i];i+=chunk) { snprintf(text,sizeof(text),"%.*s",chunk,r->sha256+i); line(sf,body,y++,text,LS_ATTR_DIM); }
        info_max=y+info_scroll-body.y-body.h; if(info_max<0) info_max=0;
    } else if(page==2) {
        float progress=transfer.total?(float)transfer.bytes/transfer.total:0;
        if(progress>1) progress=1;
        line(sf,body,body.y,transfer.file[0]?transfer.file:catalog.count?catalog.region[selected].name:"Starting transfer...",INK);
        tui_rect art=body,details=body;
        if(body.w>90) { art.w=body.w/2; art.y+=2; art.h-=3; details.x+=art.w; details.w-=art.w; details.y+=3; details.h-=3; }
        else { art.y+=2; art.h=body.h-16; if(art.h>25) art.h=25; details.y=art.y+art.h+1; details.h=body.y+body.h-details.y; }
        if(desk) art=ls_dab_art_begin(sf,art);    /* the globe is art: its own colours on glass */
        globe(sf,art,progress);
        ls_dab_art_end();
        char percent[8];
        if(transfer.total) snprintf(percent,sizeof(percent),"%d",(int)(progress*100));
        else snprintf(percent,sizeof(percent),"%s",transfer.state==3?"ERROR":transfer.receiving?"READY":"START");
        int len=strlen(percent),gx=details.x+(details.w-(len*6+3))/2,gy=details.y;
        if(desk) {     /* the percentage on a VFD */
            char v[12]; snprintf(v,sizeof(v),transfer.total?"%s %%":"%s",percent);
            ls_dui_vfd(sf,tui_rect_make(details.x+1,gy,details.w-2,7),v,transfer.state==3?LS_DUI_VFD_AMBER:LS_DUI_VFD_GREEN);
        } else {
        for(int i=0;i<len;i++) ls_glyph_draw(sf,tui_rect_make(gx+i*6,gy,5,7),percent[i],transfer.state==3?ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK)):GOOD);
        if(transfer.total) tui_put_char(sf,details,gx+len*6,gy+5,'%',GOOD);
        }
        int y=gy+8; double seconds=(esp_timer_get_time()-transfer.start_us)/1e6;
        double rate=seconds>0?transfer.bytes/seconds:0; char text[160];
        if(transfer.total) snprintf(text,sizeof(text),"%.2f / %.2f MB",transfer.bytes/1e6,transfer.total/1e6);
        else snprintf(text,sizeof(text),"%s",transfer.receiving?"Waiting for laptop push":"Preparing transfer");
        line(sf,details,y++,text,LS_ATTR_DIM);
        if(transfer.total && rate>0) LS_SNPRINTF(t_scr_tiles_2f_mb_s_eta, text,sizeof(text),"%.2f MB/s  |  ETA %.0f s",rate/1e6,(transfer.total-transfer.bytes)/rate);
        else LS_SNPUTS(t_scr_tiles_waiting_for_bytes, text, sizeof(text), "Waiting for bytes...");
        line(sf,details,y++,text,INK);
        snprintf(text,sizeof(text),"%llu bytes",(unsigned long long)transfer.bytes); line(sf,details,y++,text,LS_ATTR_DIM);
        line(sf,details,y++,transfer.message,transfer.state==3?ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK)):LS_ATTR_DIM);
        if(transfer.total && y<details.y+details.h) {
            int w=details.w-2,lit=(int)(progress*w);
            for(int i=0;i<w;i++) tui_put_char(sf,details,details.x+1+i,y,i<lit?'#':'.',i<lit?GOOD:LS_ATTR_FAINT);
            y++;
        }
        if(transfer.receiving) {
            extern void ls_tiles_address(char *,size_t); char ip[40]; ls_tiles_address(ip,sizeof(ip));
            LS_SNPRINTF(t_scr_tiles_http_s_d_maps, text,sizeof(text),"http://%s:%d/maps/NAME.ctile",ip,transfer.port); line(sf,details,y++,text,INK);
            snprintf(text,sizeof(text),"Code: %s",transfer.code); line(sf,details,y++,text,INK);
            line(sf,details,y++,LS_TEXT(t_scr_tiles_put_one_ctile_file, "PUT one .ctile file; expires after 5 min"),LS_ATTR_DIM);
        }

    } else if(page==3) {
        /* the region on its globe, filled as far as it has come, over the question */
        const float got=confirm==1?transfer.total?(float)transfer.bytes/transfer.total:0:1;
        tui_rect q=body;
        if(!desk && body.w>90) { globe(sf,tui_rect_make(body.x,body.y,body.w/2,body.h),got>1?1:got); q.x+=body.w/2+1; q.w-=body.w/2+1; }
        else if(!desk && body.h>=16) { const int gh=body.h-9<24?body.h-9:24; globe(sf,tui_rect_make(body.x,body.y+1,body.w,gh),got>1?1:got); q.y+=gh+1; q.h-=gh+1; }
        const char *name=confirm==1&&transfer.file[0]?transfer.file:catalog.count?catalog.region[selected].name:"";
        char text[64];
        line(sf,q,q.y+2,name,INK);
        const double mb=(confirm==1?transfer.bytes:catalog.count?catalog.region[selected].local_bytes:0)/1e6;
        snprintf(text,sizeof(text),confirm==1?"%.1f MB here":"%.1f MB on the card",mb);
        line(sf,q,q.y+4,text,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
        line(sf,q,q.y+5,confirm==1?"Cancelling removes it.":"Deleting removes the files.",ls_ink(LS_INK_WARN,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
    }
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk()) {
        char right[64];
        snprintf(right,sizeof(right),"%s  %d region%s%s%s",catalog.sd?"SD on":"no SD",catalog.count,catalog.count==1?"":"s",
                 active_file[0]?"  map open":"",catalog.busy?"  busy":"");
        /* the desk says it in words, the page's key under each */
        ls_btn_t db[5]; int dn=0;
        if(page==0) {
            db[dn++]=(ls_btn_t){.label="Open in MAP",.key='a',.dim=btn[2].dim};
            db[dn++]=(ls_btn_t){.label="Get maps",.key='m'};
            db[dn++]=(ls_btn_t){.label="Search",.key='s'};
            db[dn++]=(ls_btn_t){.label="Update all",.key='u',.dim=!card_update_n && card_update_row<0};
            db[dn++]=(ls_btn_t){.label="Options",.key='o'};
        } else for(int i=0;i<nb && dn<5;i++) { db[dn]=btn[i]; db[dn].value=NULL; dn++; }
        ls_dab_frame(sf,a,&DAB,db,dn,right);
        ls_dab_end(sf,a,&DAB);
        return;
    }
#endif
    if(desk && page==0) ls_btn_bar_raised(sf,bar,btn+1,nb-1,focus>0?focus-1:-1);
    else ls_btn_bar_raised(sf,bar,btn,nb,focus);
}
static bool key(ls_tk_t k,char ch) {
    if(ls_place_search_active())return ls_place_search_key(k,ch);
#if LS_TUI_HAS_COMPACT
    if(ls_tui_compact() && ls_dab_key(&DAB,k,ch)) return true;
#endif
    if(page==4)return picker_key(k,ch);
    if(k==LS_TK_CHAR && ch=='s') { ls_place_search_open(false);return true; }
    if(k==LS_TK_ESC || k==LS_TK_BACKSPACE || (k==LS_TK_CHAR && (ch=='b' || ch=='B'))) { back(); return true; }
    if(k==LS_TK_CHAR) {
        if(ch=='o' || ch=='O') { ls_opt_open(page==1?&region_ctx:&ctx); return true; }
        if((ch=='l' || ch=='L') && page==0 && card_server_row>=0) { card_use_live_server(); return true; }
        if((ch=='u' || ch=='U') && page==0) { card_update_all(); return true; }
        if(ch=='r' || ch=='R') { ls_tiles_refresh(true); return true; }
        if(ch=='m' || ch=='M') { picker_start();return true; }
        if(ch=='v' || ch=='V') { action(&(ls_opt_t){.arg=1}); return true; }
        if(ch=='a' || ch=='A') {
            if(page==0) card_open();
            else if(!catalog.busy && catalog.count && catalog.region[selected].local_bytes) map_open();
            return true;
        }
        if((ch=='y' || ch=='Y') && page==3) {
            if(confirm==1) { ls_carto_transfer_cancel(); page=2; }
            else { ls_tiles_action(3,&catalog.region[selected]); page=0; }
            confirm=0; return true;
        }
    }
    if(page==0 && (k==LS_TK_UP || k==LS_TK_DOWN) && focus<0) {
        card_sel+=k==LS_TK_UP?-1:1; if(card_sel<0) card_sel=0; if(card_sel>=card_n) card_sel=card_n?card_n-1:0; return true;
    }
    if(page==5 && (k==LS_TK_UP || k==LS_TK_DOWN) && focus<0) {
        selected+=k==LS_TK_UP?-1:1; if(selected<0) selected=0; if(selected>=catalog.count) selected=catalog.count?catalog.count-1:0; return true;
    }
    if(page==1 && (k==LS_TK_UP || k==LS_TK_DOWN) && focus<0) {
        info_scroll+=k==LS_TK_UP?-1:1;
        if(info_scroll<0) info_scroll=0;
        if(info_scroll>info_max) info_scroll=info_max;
        return true;
    }
    if(k==LS_TK_TAB) { focus=focus<0?0:-1; return true; }
    if(focus>=0 && ls_btn_navigate(k,&slot,&focus,false)) return true;
    if(k==LS_TK_ENTER) {
        if(focus>=0) { const char *keys=page==0||page==5?&"boasm"[no_back]:page==1?"bao":page==3?"by":"ba"; if(focus<(int)strlen(keys)) return key(LS_TK_CHAR,keys[focus]); }
        else if(page==0) card_manage();
        else if(page==5 && catalog.count) { page=1; info_from=5; info_scroll=0; }
        return true;
    }
    return false;
}
static bool touch(int col,int row) {
    if(ls_place_search_active())return ls_place_search_touch(col,row);
#if LS_TUI_HAS_COMPACT
    if(ls_tui_compact() && ls_dab_touch(&DAB,col,row)) return true;
#endif
    if(page==4)return picker_touch(col,row);
    if(ls_btn_in_bar(get_maps_key,LS_BTN_SLOT_WATERFALL,col,row))return key(LS_TK_CHAR,'m');
    int b=ls_btn_hit(col,row);
    if(b>=0 && page==0 && ls_tui_compact()) b++;          /* the desk's first page has no BACK */
    if(b>=0) { const char *keys=page==0||page==5?&"boasm"[no_back]:page==1?"bao":page==3?"by":"ba"; if(b<(int)strlen(keys)) key(LS_TK_CHAR,keys[b]); return true; }
#if LS_HAS_SLIDES
    if(page==0 && ls_tui_is_square() && sq_k[0].label && card_row_h==3) {
        const int id=ls_sq_keys_hit(sq_keys_at,sq_k,3,col,row);
        if(id>=0) return key(LS_TK_CHAR,(char)id);
        const int tab=sq_tab_hit(sq_tab,2,col,row);
        if(tab>=0) { sq_globe=tab==1; return true; }
    }
#endif
    if(page==0 && card_server_row>=0 && row==card_server_row) { card_use_live_server(); return true; }
    if(page==0 && card_update_row>=0 && row==card_update_row) { card_update_all(); return true; }
    if(page==0 && card_n>card_visible && row==card_area.y+card_area.h && col>=card_area.x) {
        card_first+=col<card_area.x+card_area.w/2?-card_visible:card_visible;
        if(card_first>card_n-card_visible) card_first=card_n-card_visible;
        if(card_first<0) card_first=0;
        card_sel=card_first; return true;
    }
    if(page==0 && planet_touch(col,row)) return true;
    if(page==0 && ls_open_key_hit(col,row)) { card_manage(); return true; }
    if(page==0 && tui_rect_contains(card_area,col,row)) {
        if(ls_slide_pick_tap_is_lift(&card_slide)) return true;
        const int i=card_first+(row-card_area.y)/card_row_h; if(i<card_n) { card_sel=i; card_manage(); } return true;
    }
    if(page==5 && row==list_area.y-1) {
        selected+=col<list_area.x+list_area.w/2?-1:1;
        if(selected<0) selected=0;
        if(selected>=catalog.count) selected=catalog.count?catalog.count-1:0;
        return true;
    }
    if(page==5 && tui_rect_contains(list_area,col,row)) {
        int i=first+(row-list_area.y)/4; if(i<catalog.count) { selected=i; page=1; info_from=5; info_scroll=0; } return true;
    }
    if(page==1 && info_max) return key(row<content_area.y+content_area.h/2?LS_TK_UP:LS_TK_DOWN,0);
    return true;
}
/* Sideways is the next page of what is on the card. */
static bool swipe(int dx,int dy,int col,int row)
{
    (void)dy;(void)col;(void)row;
#if LS_HAS_SLIDES
    if(dx && page==0 && sq_tab[1].w && (sq_globe || card_n<=card_visible)) {      /* a finger on the globe turns it */
        if(!sq_globe || !tui_rect_contains(planet,col,row)) sq_globe=!sq_globe;
        return true;
    }
#endif
    if(!dx || card_n<=card_visible || card_area.w<1) return false;
    return touch(dx<0?card_area.x+card_area.w-1:card_area.x,card_area.y+card_area.h);
}
const ls_tui_screen_t ls_scr_tiles={.swipe=swipe,.name="TILES",.hint=hint,.enter=enter,.leave=ls_place_search_close,.draw=draw,.key=key,.touch=touch};
