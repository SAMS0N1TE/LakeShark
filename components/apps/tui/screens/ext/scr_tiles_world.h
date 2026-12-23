/* GET MAPS uses the same list and detail controls for every country. */
#include "../../ls_tiles_countries.h"

enum { PICK_WORLD,PICK_COUNTRY,PICK_REGION,PICK_DOWNLOAD };
static EXT_RAM_BSS_ATTR ls_world_view picker_view;
static EXT_RAM_BSS_ATTR ls_cells_view picker_cells;
static const char continent_keys[]="aienso";
static const char *const continents[]={"AFRICA","ASIA","EUROPE","NORTH AMERICA","SOUTH AMERICA","OCEANIA"};
static const uint8_t continent_hue[]={TUI_GREEN,TUI_RED,TUI_MAGENTA,TUI_BLUE,TUI_YELLOW,TUI_CYAN};
static unsigned picker_seen;
static int picker_page,picker_continent,picker_country,picker_sel,picker_first,picker_count,picker_visible,picker_row_h;
static char picker_code[8],picker_tapped[8],picker_query[32],picker_notice[64],picker_keys[5];
static bool picker_find,picker_here,picker_remove,picker_no_detail;
static bool picker_aim,picker_wait_grid;
static unsigned picker_action_seen;
static int64_t picker_rate_at;
static uint64_t picker_rate_bytes;
static float picker_rate;
static double picker_lat,picker_lon;
static int64_t picker_poll_at;
static tui_rect picker_rows,picker_here_key,picker_pager,picker_planet;
static struct { float lat,lon; bool held,moved; int64_t seen; } picker_drag;
#define PICK_COUNTRIES ((int)(sizeof(countries)/sizeof(*countries)))

static int picker_country_index(const char *code) {
    for(int i=0;i<PICK_COUNTRIES;i++)if(!strcmp(countries[i].code,code))return i;
    return -1;
}
static bool picker_us(void) {
    return picker_country>=0 && !strcmp(countries[picker_country].code,"US");
}
static const char *picker_country_name(int i) { return country_names+countries[i].name; }
enum { PICK_PLANNED,PICK_BUILDING,PICK_LIVE,PICK_UNKNOWN };
static const uint8_t picker_hue[]={LS_DIM_FG,TUI_YELLOW|TUI_BRIGHT,TUI_GREEN|TUI_BRIGHT,LS_DIM_FG};
static const char *const picker_status[]={"PLANNED","BUILDING","AVAILABLE","UNKNOWN"};
static unsigned picker_availability(const char *code) {
    if(!strcmp(code,"US"))return PICK_LIVE;
    if(ls_world_has(picker_view.building,code))return PICK_BUILDING;
    if(!picker_view.indexed)return PICK_UNKNOWN;
    return ls_world_has(picker_view.published,code)?PICK_LIVE:PICK_PLANNED;
}
static bool picker_match(const char *name,const char *query) {
    for(;*name;name++) {
        unsigned i=0;
        while(query[i] && name[i] && tolower((unsigned char)name[i])==tolower((unsigned char)query[i]))i++;
        if(!query[i])return true;
    }
    return !*query;
}
static int picker_country_row(int row) {
    for(int i=0;i<PICK_COUNTRIES;i++) {
        if(!picker_find && countries[i].continent!=picker_continent)continue;
        if(picker_find && !picker_match(picker_country_name(i),picker_query) && !picker_match(countries[i].code,picker_query))continue;
        if(row--==0)return i;
    }
    return -1;
}
static bool picker_world_loaded(void) {
    return picker_country>=0 && !strcmp(picker_view.open,countries[picker_country].code);
}
static bool picker_region(int i,ls_world_row *out) {
    if(i<0)return false;
    if(!picker_us()) {
        if(!picker_world_loaded() || (unsigned)i>=picker_view.regions)return false;
        *out=picker_view.region[i];
        if(!out->cells && !strcmp(out->name,out->code))
            (void)ls_globe_region(out->code,out->name,sizeof(out->name),NULL,NULL);
        return true;
    }
    if(i>=US_N || !us_state[i].known)return false;
    const us_state_t *s=us_state+i;
    *out=(ls_world_row){.cells=s->cells,.have=s->have,.outdated=s->outdated,.partial=s->partial,
        .detail_cells=s->detail?s->cells:0,.base=s->base,.detail=s->extra,.ready=true,
        .owned=s->cells && s->have+s->outdated>=s->cells};
    snprintf(out->code,sizeof(out->code),"%s",s->code);
    snprintf(out->name,sizeof(out->name),"%s",s->name);
    return true;
}
static bool picker_selected(ls_world_row *r) {
    for(int i=0;picker_region(i,r);i++)if(!strcmp(r->code,picker_code))return true;
    return false;
}
static bool picker_current(const ls_world_row *r) {
    size_t n=strlen(r->code);
    return picker_cells.queued && !strncmp(picker_cells.queue_name,r->code,n) &&
        (picker_cells.queue_name[n]==' ' || !picker_cells.queue_name[n]);
}
/* The region downloading now, or one waiting behind it on the card. */
static bool picker_queued(const ls_world_row *r) { return picker_current(r) || (r->queued && !picker_us()); }
static const char *picker_queue_label(const ls_world_row *r) {
    return picker_current(r) && picker_cells.downloading?"DOWNLOADING":"QUEUED";
}
static const char *picker_region_status(const ls_world_row *r) {
    if(picker_queued(r))return picker_queue_label(r);
    if(!r->ready)return r->need?"BUILDING":"PENDING";
    if(r->outdated)return "UPDATE";
    if(r->cells && r->have==r->cells)return r->detail && r->detail_cells==r->cells?"MAPS + DETAIL":"ON CARD";
    return r->have || r->resumable?"PARTIAL":"AVAILABLE";
}
static uint8_t picker_region_hue(const ls_world_row *r) {
    if(picker_queued(r))return TUI_CYAN|TUI_BRIGHT;
    if(!r->ready || r->outdated)return TUI_YELLOW|TUI_BRIGHT;
    if(r->have==r->cells && r->cells)return TUI_CYAN|TUI_BRIGHT;
    return r->have || r->resumable?TUI_MAGENTA|TUI_BRIGHT:TUI_GREEN|TUI_BRIGHT;
}
static void picker_detail_start(const char *code) {
    snprintf(picker_code,sizeof(picker_code),"%s",code);
    picker_page=PICK_DOWNLOAD;
    picker_aim=true;picker_wait_grid=false;
    picker_no_detail=false;picker_remove=false;picker_rate_at=0;picker_rate=0;
    picker_action_seen=picker_cells.action_done;
    ls_cells_region_preview(code,picker_us());
}
static const ls_region_grid *picker_grid(void) {
    return !strcmp(picker_view.grid.code,picker_code) && picker_view.grid.w?&picker_view.grid:NULL;
}
static void picker_reset_list(void) { picker_sel=picker_first=0;picker_notice[0]=0; }
static void picker_start(void) {
    page=4;picker_page=PICK_WORLD;picker_country=-1;picker_find=picker_here=picker_remove=false;
    ls_cells_region_preview("",false);
    picker_aim=true;picker_tapped[0]=0;picker_drag.held=picker_drag.moved=false;picker_drag.seen=0;
    picker_query[0]=picker_code[0]=0;picker_poll_at=0;picker_reset_list();
}
static void picker_open_country(int i) {
    if(i<0)return;
    picker_country=i;picker_page=PICK_REGION;picker_reset_list();
    picker_aim=true;picker_tapped[0]=0;
    if(!picker_us() && !ls_cells_world_action(0,countries[i].code))snprintf(picker_notice,sizeof(picker_notice),"Worker busy. Use REFRESH.");
}
static void picker_manage(const char *cc,const char *code) {
    int i=picker_country_index(cc);
    if(i<0)return;
    picker_start();picker_open_country(i);
    picker_detail_start(code);
}
static void picker_location(double *lat,double *lon) {
    ls_map_get_center(lat,lon);
    ls_val_t la,lo;
    if(ls_value_read("gps.lat",&la,NULL) && ls_value_read("gps.lon",&lo,NULL)) {
        *lat=la.f;*lon=lo.f;
    }
}
static bool picker_in_box(const float b[4],double lat,double lon) {
    return lat>=b[1] && lat<=b[3] && (b[0]<=b[2]?(lon>=b[0] && lon<=b[2]):(lon>=b[0] || lon<=b[2]));
}
static int picker_nearby_country(double lat,double lon) {
    char code[8];
    if(ls_globe_at(lat,lon,0,code)) {
        int i=picker_country_index(code);
        if(i>=0)return i;
    }
    double best=1e9;int found=-1;
    for(int i=0;i<PICK_COUNTRIES;i++) {
        const int16_t *b=countries[i].box;
        float box[]={b[0]/10.f,b[1]/10.f,b[2]/10.f,b[3]/10.f};
        double area=(box[2]-box[0])*(box[3]-box[1]);
        if(area<best && picker_in_box(box,lat,lon)) { best=area;found=i; }
    }
    return found;
}
static void picker_here_open(void) {
    picker_location(&picker_lat,&picker_lon);
    (void)ls_globe_load(NULL);
    int i=picker_nearby_country(picker_lat,picker_lon);
    if(i<0) { snprintf(picker_notice,sizeof(picker_notice),"No region here. Pick a continent.");return; }
    picker_here=true;picker_open_country(i);
}
static void picker_select_here(void) {
    if(!picker_here || picker_page!=PICK_REGION)return;
    ls_world_row r;
    if(!picker_region(0,&r))return;
    int best=-1;double area=1e9;
    if(picker_us()) {
        char code[8];
        if(ls_globe_at(picker_lat,picker_lon,1,code) && !strncmp(code,"US-",3))best=us_index(code+3);
        if(best<0 && ls_globe_state()==LS_GLOBE_LOADING)return;
    } else for(int i=0;picker_region(i,&r);i++) {
        double a=(r.box[2]-r.box[0])*(r.box[3]-r.box[1]);if(a<0)a+=360*(r.box[3]-r.box[1]);
        if(a<area && picker_in_box(r.box,picker_lat,picker_lon)) { best=i;area=a; }
    }
    picker_here=false;
    if(best>=0 && picker_region(best,&r)) { picker_sel=best;picker_detail_start(r.code); }
    else snprintf(picker_notice,sizeof(picker_notice),"Pick a region near your map position.");
}
static void picker_back(void) {
    picker_here=picker_remove=false;
    picker_aim=true;picker_tapped[0]=0;
    if(picker_page==PICK_DOWNLOAD) {
        ls_cells_region_preview("",false);
        picker_page=PICK_REGION;picker_notice[0]=0;return;
    }
    if(picker_page==PICK_REGION) {
        picker_page=PICK_COUNTRY;picker_continent=countries[picker_country].continent;
    } else if(picker_page==PICK_COUNTRY) { picker_page=PICK_WORLD;picker_find=false;picker_query[0]=0; }
    else page=0;
    picker_reset_list();
}
static void picker_choose(int n) {
    picker_here=false;
    if(picker_page==PICK_WORLD) { picker_page=PICK_COUNTRY;picker_continent=n;picker_aim=true;picker_reset_list(); }
    else if(picker_page==PICK_COUNTRY)picker_open_country(picker_country_row(n));
    else if(picker_page==PICK_REGION) {
        ls_world_row r;
        if(picker_region(n,&r)) {
            picker_notice[0]=0;picker_detail_start(r.code);
        }
    }
}
static void picker_refresh(void) {
    picker_poll_at=0;
    if(picker_page>=PICK_REGION && picker_us()) {
        us_call("maps.refresh",NULL);
        snprintf(picker_notice,sizeof(picker_notice),"Refreshing maps...");
    } else if(ls_cells_world_action(3,""))picker_notice[0]=0;
    else snprintf(picker_notice,sizeof(picker_notice),"Worker busy. Use REFRESH.");
}
static void picker_map(const ls_world_row *r) {
    float lat=(r->box[1]+r->box[3])/2,lon=(r->box[0]+r->box[2])/2;
    if(picker_us()) {
        char code[8];snprintf(code,sizeof(code),"US-%.2s",r->code);
        if(!ls_globe_region(code,NULL,0,&lat,&lon)) {
            const ls_region_grid *grid=picker_grid();
            if(!grid) {
                snprintf(picker_notice,sizeof(picker_notice),"Region location loading. Retry OPEN.");return;
            }
            lat=grid->lat;lon=grid->lon;
        }
    } else if(r->box[0]>r->box[2])lon=lon<0?lon+180:lon-180;
    ls_map_center(lat,lon);ls_map_zoom_by(6-ls_map_zoom());
    const ls_app_t *app=ls_app_by_id("map");
    if(app)ls_tui_screen_show(ls_tui_screen_index_of(app->screen));
}
static bool picker_detail_on(const ls_world_row *r) {
    return us_plus && r->detail && !(picker_current(r)?picker_cells.queue_base_only:picker_no_detail);
}
static const char *picker_get_label(const ls_world_row *r) {
    if(picker_queued(r))return picker_queue_label(r);
    if(r->outdated)return "UPDATE";
    if(r->have<r->cells || (picker_detail_on(r) && r->detail_cells<r->cells))return "GET MAPS";
    return r->owned?"REMOVE":"GET MAPS";
}
static void picker_get(void) {
    ls_world_row r;
    if(!picker_selected(&r) || !r.ready || picker_queued(&r))return;
    bool remove=!strcmp(picker_get_label(&r),"REMOVE");
    if(remove && !picker_remove) {
        picker_remove=true;snprintf(picker_notice,sizeof(picker_notice),"Remove this region? Press REMOVE again.");return;
    }
    picker_remove=false;
    picker_action_seen=picker_cells.action_done;
    bool sent=remove?(picker_us()?ls_cells_state_action(true,r.code):ls_cells_world_action(2,r.code)):
        ls_cells_region_get(r.code,picker_us(),picker_detail_on(&r));
    snprintf(picker_notice,sizeof(picker_notice),"%s",!sent?"Worker busy. Try again.":remove?"Removal requested.":"Download requested.");
    picker_poll_at=0;
}
/* The regions of the open country a GET COUNTRY would fetch, and their size. */
static unsigned picker_country_missing(uint64_t *bytes) {
    unsigned n=0;uint64_t sum=0;ls_world_row r;
    if(picker_us())return 0;
    for(int i=0;picker_region(i,&r);i++) {
        if(!r.ready || !r.cells || (r.owned && !r.outdated) || picker_queued(&r))continue;
        n++;sum+=r.base+(us_plus?r.detail:0);
    }
    if(bytes)*bytes=sum;
    return n;
}
static void picker_get_country(void) {
    if(picker_page!=PICK_REGION || picker_country<0)return;
    if(picker_us()) { snprintf(picker_notice,sizeof(picker_notice),"Pick US states one at a time.");return; }
    if(!picker_country_missing(NULL)) {
        snprintf(picker_notice,sizeof(picker_notice),"Nothing to get: country on card or building.");return;
    }
    picker_action_seen=picker_cells.action_done;
    const bool sent=ls_cells_world_action(4,countries[picker_country].code);
    snprintf(picker_notice,sizeof(picker_notice),"%s",sent?"Queuing the whole country...":"Worker busy. Try again.");
    picker_poll_at=0;
}
static void picker_page_by(int delta) {
    picker_sel+=delta;
    if(picker_sel<0)picker_sel=0;
    if(picker_sel>=picker_count)picker_sel=picker_count?picker_count-1:0;
}
static bool picker_key(ls_tk_t k,char ch) {
    if(k==LS_TK_ESC) { picker_back();return true; }
    if(picker_page==PICK_COUNTRY && picker_find) {
        size_t n=strlen(picker_query);
        if(k==LS_TK_BACKSPACE) {
            if(n)picker_query[n-1]=0;
            else { picker_find=false;picker_aim=true; }
            picker_reset_list();return true;
        }
        if(k==LS_TK_CHAR && (isalnum((unsigned char)ch) || ch==' ' || ch=='-' || ch=='\'')) {
            if(n+1<sizeof(picker_query)) { picker_query[n]=ch;picker_query[n+1]=0; }
            picker_reset_list();return true;
        }
        // Enter on an unmatched query stays on the search.
    }
    if(k==LS_TK_ENTER) {
        if(picker_page==PICK_DOWNLOAD)picker_get();
        else if(picker_count)picker_choose(picker_sel);
        return true;
    }
    if(k==LS_TK_UP || k==LS_TK_DOWN) { picker_page_by(k==LS_TK_UP?-1:1);return true; }
    if(k!=LS_TK_CHAR)return false;
    ch=(char)tolower((unsigned char)ch);
    if(picker_page==PICK_WORLD && ch) {
        const char *shortcut=strchr(continent_keys,ch);
        if(shortcut) { picker_choose((int)(shortcut-continent_keys));return true; }
    }
    switch(ch) {
    case 'b': picker_back();break;
    case 'h': if(picker_page==PICK_WORLD)picker_here_open();break;
    case 'f': if(picker_page==PICK_WORLD)picker_page=PICK_COUNTRY;
              if(picker_page==PICK_COUNTRY) { picker_find=true;picker_aim=true;picker_reset_list(); }break;
    case 'r': picker_refresh();break;
    case '/': picker_find=false;picker_aim=true;picker_query[0]=0;picker_reset_list();break;
    case 'g': if(picker_page==PICK_DOWNLOAD)picker_get();break;
    case 'c': if(picker_page==PICK_REGION)picker_get_country();else return false;break;
    case 'd': if(picker_page==PICK_DOWNLOAD) {
        ls_world_row r;
        if(picker_selected(&r) && r.detail && !picker_queued(&r)) {
            if(us_plus) { picker_no_detail=!picker_no_detail;picker_notice[0]=0;picker_remove=false; }
            else snprintf(picker_notice,sizeof(picker_notice),"A Plus token is needed for z%d+.",us_free_z+1);
        }
        break;
    } else return false;
    case 'a': if(picker_page==PICK_DOWNLOAD) { ls_world_row r;if(picker_selected(&r) && r.cells)picker_map(&r); }break;
    case 'p': case '[': picker_page_by(-picker_visible);break;
    case 'n': case ']': picker_page_by(picker_visible);break;
    default:
        if(picker_page==PICK_WORLD && ch>='1' && ch<='6')picker_choose(ch-'1');
        else return false;
    }
    return true;
}
static float picker_mid_lon(float west,float east) {
    return (west+east)*.5f+(west>east?(west+east>0?-180:180):0);
}

static uint8_t picker_globe_fill(const char *country,void *ctx) {
    (void)ctx;
    const int index=picker_country_index(country);
    if(index>=0)return continent_hue[countries[index].continent];
    /* The outline bundle also has land without a catalog entry. */
    static const char *const extra[]={"EHKM","SAHKKA","XKIMAX","TTLCDM","SPFKGS",""};
    for(unsigned i=0;i<sizeof(extra)/sizeof(*extra);i++)
        for(const char *p=extra[i];*p;p+=2)
            if(!strncmp(p,country,2))return continent_hue[i];
    return TUI_WHITE;
}

static void picker_aim_globe(const char *focus,const ls_world_row *region) {
    static const int8_t centres[][2]={{6,19},{35,97},{49,17},{40,-100},{-16,-61},{-24,145}};
    float lat=20,lon=0,zoom=1;
    picker_wait_grid=false;
    if(picker_page==PICK_COUNTRY && !picker_find) {
        lat=centres[picker_continent][0];lon=centres[picker_continent][1];zoom=1.6f;
    } else if(picker_page>=PICK_REGION) {
        const int16_t *b=countries[picker_country].box;
        const float span=fmaxf((b[3]-b[1])*.1f,(b[2]-b[0])*.1f);
        lat=(b[1]+b[3])*.05f;lon=picker_mid_lon(b[0]*.1f,b[2]*.1f);
        zoom=fminf(32,fmaxf(1.8f,115/fmaxf(1,span)));
        if(region && !picker_us() && (region->box[1]!=region->box[3] || region->box[0]!=region->box[2])) {
            const float *box=region->box;
            const float width=box[2]-box[0]+(box[2]<box[0]?360:0);
            lat=(box[1]+box[3])*.5f;lon=picker_mid_lon(box[0],box[2]);
            zoom=fminf(40,fmaxf(zoom,65/fmaxf(1,fmaxf(width,box[3]-box[1]))));
        } else if(region && picker_us()) {
            const ls_region_grid *grid=picker_grid();
            if(grid) { lat=grid->lat;lon=grid->lon; }
            else picker_wait_grid=true;
            zoom=fmaxf(zoom,7);
        }
        if(ls_globe_region(focus,NULL,0,&lat,&lon))picker_wait_grid=false;
    }
    ls_globe_target(lat,lon,zoom);picker_aim=false;
}

static void picker_globe(tui_surface *sf,tui_rect art,const ls_world_row *region,int64_t now) {
    const int state=ls_globe_load(NULL);
    if(!ls_globe_has_shapes()) {
        const char *message=state==LS_GLOBE_LOADING?"Loading outlines...":
            state==LS_GLOBE_FAILED?"Outlines could not load.":ls_fit(art.w-3,"No outlines on card. Use the list.","No map");
        line(sf,art,art.y+art.h/2,message,LS_ATTR_DIM);
        return;
    }
    char focus[8]={0};
    if(region && picker_us())snprintf(focus,sizeof(focus),"US-%.2s",region->code);
    else if(region)memcpy(focus,region->code,sizeof(focus));
    else if(picker_page>=PICK_REGION)memcpy(focus,countries[picker_country].code,3);
    if(picker_aim || (picker_wait_grid && region && picker_grid()))picker_aim_globe(focus,region);
    picker_planet=art;

    int sc,sr,c,r;
    if(ls_tui_touch_held(&sc,&sr,&c,&r)) {
        if(!picker_drag.held && tui_rect_contains(art,sc,sr)) {
            ls_globe_view(&picker_drag.lat,&picker_drag.lon,NULL);
            picker_drag.held=true;picker_drag.moved=false;
        }
        if(picker_drag.held && (picker_drag.moved || c!=sc || r!=sr)) {
            picker_drag.moved=true;picker_drag.seen=now;picker_wait_grid=false;
            ls_globe_drag(picker_drag.lat,picker_drag.lon,c-sc,r-sr);
        }
    } else picker_drag.held=false;
    bool world=picker_page==PICK_WORLD || (picker_page==PICK_COUNTRY && picker_find);
    ls_globe_draw(sf,art,picker_globe_fill,NULL,focus[0]?focus:NULL,world?LS_GLOBE_WORLD:LS_GLOBE_DETAIL);
    if(region && !ls_globe_region(focus,NULL,0,NULL,NULL))
        line(sf,art,art.y+art.h-1,"Region outline unavailable",LS_ATTR_DIM);
}

static void picker_select_tapped(void) {
    if(!picker_tapped[0])return;
    ls_world_row r;
    for(int i=0;picker_region(i,&r);i++) {
        if(strcmp(r.code,picker_tapped))continue;
        picker_tapped[0]=0;picker_sel=i;picker_choose(i);return;
    }
}

static void picker_meter(tui_surface *sf,tui_rect clip,int x,int y,int width,
                         float first,float second,uint8_t hue) {
    int live=(int)lroundf(width*fminf(1,fmaxf(0,first)));
    int active=(int)lroundf(width*fminf(1,fmaxf(0,second)));
    if(first>0 && !live)live=1;
    if(second>first && active<=live && live<width)active=live+1;
    tui_put_char(sf,clip,x++,y,'[',LS_ATTR_DIM);
    for(int i=0;i<width;i++) {
        uint8_t color=i<live?hue:i<active?TUI_YELLOW|TUI_BRIGHT:LS_FAINT_FG;
        tui_put_char(sf,clip,x+i,y,i<live?'=':i<active?'+':'-',TUI_ATTR(color,TUI_BLACK));
    }
    tui_put_char(sf,clip,x+width,y,']',LS_ATTR_DIM);
}
static int picker_row(tui_surface *sf,tui_rect row,const char *name,const char *status,uint8_t hue,bool selected) {
    tui_rect face=row;face.h--;
    ls_fill_dither(sf,face,LS_DITHER_LIGHT,TUI_CYAN);
    const int y=row.y+(row.h>3?1:0);
    int badge_x=row.x+row.w-(int)strlen(status)-3;
    if(selected)tui_box(sf,row,NULL,TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    tui_rect caption=tui_rect_make(row.x+1,y,badge_x-row.x-2,1);
    tui_put_str(sf,caption,caption.x+1,y,name,TUI_ATTR(hue,TUI_BLACK));
    ls_radio_chip(sf,row,badge_x,y,status,true,hue);
    return y+1;
}
static void picker_list_row(tui_surface *sf,tui_rect row,int i) {
    char name[70],note[48];
    int x=row.x+2,y;
    const bool selected=i==picker_sel;
    if(picker_page==PICK_WORLD) {
        unsigned tally[4]={0};
        for(int c=0;c<PICK_COUNTRIES;c++)
            if(countries[c].continent==i)tally[picker_availability(countries[c].code)]++;
        unsigned total=tally[0]+tally[1]+tally[2]+tally[3];
        snprintf(name,sizeof(name),"%c  %s",toupper((unsigned char)continent_keys[i]),continents[i]);
        snprintf(note,sizeof(note),"%u countries",total);
        y=picker_row(sf,row,name,note,continent_hue[i]|TUI_BRIGHT,selected);
        if(!picker_view.indexed)return;
        const unsigned order[]={PICK_LIVE,PICK_BUILDING,PICK_PLANNED};
        const char *const label[]={"planned","building","live"};
        for(unsigned n=0;n<3;n++) {
            unsigned state=order[n];
            snprintf(note,sizeof(note),"%u %s",tally[state],label[state]);
            tui_put_str(sf,row,x,y,note,TUI_ATTR(picker_hue[state],TUI_BLACK));
            x+=(int)strlen(note)+2;
        }
        if(total && x+7<row.x+row.w)picker_meter(sf,row,row.x+row.w-9,y,5,
            (float)tally[PICK_LIVE]/total,(float)(tally[PICK_LIVE]+tally[PICK_BUILDING])/total,picker_hue[PICK_LIVE]);
    } else if(picker_page==PICK_COUNTRY) {
        int c=picker_country_row(i);
        if(c<0)return;
        const char *cc=countries[c].code;
        unsigned state=picker_availability(cc);
        const ls_world_build *build=&picker_view.build[ls_world_iso(cc)];
        y=picker_row(sf,row,picker_country_name(c),picker_status[state],picker_hue[state],selected);
        if(state==PICK_BUILDING && build->need)
            snprintf(note,sizeof(note),"%s  %u / %u cells",cc,build->built,build->need);
        else if(state==PICK_PLANNED && build->position)snprintf(note,sizeof(note),"%s  queue #%u",cc,build->position);
        else snprintf(note,sizeof(note),"%s",cc);
        tui_put_str(sf,row,x,y,note,LS_ATTR_DIM);
        if(build->need && state==PICK_BUILDING) {
            float fraction=(float)build->built/build->need;
            picker_meter(sf,row,row.x+row.w-13,y,9,fraction,fraction,picker_hue[state]);
        }
    } else {
        ls_world_row r;
        if(!picker_region(i,&r))return;
        y=picker_row(sf,row,r.name,picker_region_status(&r),picker_region_hue(&r),selected);
        if(!r.ready && r.need)snprintf(note,sizeof(note),"%s  %lu/%lu built",r.code,(unsigned long)r.built,(unsigned long)r.need);
        else if(r.cells)snprintf(note,sizeof(note),"%s  %lu/%lu on card",r.code,(unsigned long)r.have,(unsigned long)r.cells);
        else snprintf(note,sizeof(note),"%s",r.code);
        tui_put_str(sf,row,x,y,note,LS_ATTR_DIM);
        if(r.cells || r.need) {
            float f=r.ready?(float)r.have/r.cells:r.need?(float)r.built/r.need:0;
            picker_meter(sf,row,row.x+row.w-13,y,9,f,f,picker_region_hue(&r));
        }
    }
}
static void picker_grid_draw(tui_surface *sf,tui_rect area,const ls_region_grid *grid) {
    static const uint8_t hue[]={0,LS_DIM_FG,TUI_CYAN|TUI_BRIGHT,TUI_MAGENTA|TUI_BRIGHT,TUI_YELLOW|TUI_BRIGHT};
    static const char glyph[]=" .#+!";
    static const char *const label[]={"NOT YET","ON CARD","PARTIAL","OUTDATED"};
    static const char *const brief[]={"NONE","HAVE","PART","OLD"};
    ls_panel_box(sf,area,ls_fit(area.w-6,"REGION CELLS / Z8","CELLS / Z8"),TUI_CYAN);
    tui_rect field=tui_rect_make(area.x+1,area.y+1,area.w-2,area.h-4);
    ls_fill_dither(sf,field,LS_DITHER_LIGHT,LS_FAINT_FG);
    if(grid && field.w>0 && field.h>0) {
        int scale=(grid->w+field.w-1)/field.w;
        int sy=(grid->h+field.h-1)/field.h;
        if(sy>scale)scale=sy;
        int w=(grid->w+scale-1)/scale,h=(grid->h+scale-1)/scale;
        int pitch=field.w/w>=3?3:field.w/w;
        int x0=field.x+(field.w-w*pitch)/2,y0=field.y+(field.h-h)/2;
        for(int y=0;y<h;y++)for(int x=0;x<w;x++) {
            uint8_t value=0;
            for(int dy=0;dy<scale && y*scale+dy<grid->h;dy++)
                for(int dx=0;dx<scale && x*scale+dx<grid->w;dx++) {
                    uint8_t cell=grid->grid[y*scale+dy][x*scale+dx];
                    if(!value)value=cell;
                    else if(cell && cell!=value)value=cell==LS_CELL_OLD || value==LS_CELL_OLD?LS_CELL_OLD:LS_CELL_PARTIAL;
                }
            if(!value)continue;
            uint8_t attr=TUI_ATTR(hue[value],TUI_BLACK);
            int at=x0+x*pitch;
            if(pitch==3) {
                tui_put_char(sf,field,at,y0+y,'[',attr);
                tui_put_char(sf,field,at+2,y0+y,']',attr);
            }
            tui_put_char(sf,field,at+(pitch==3),y0+y,glyph[value],attr);
        }
        if(scale*grid->scale>1) {
            char text[44];snprintf(text,sizeof(text),"%d x %d cell groups",scale*grid->scale,scale*grid->scale);
            tui_put_str(sf,area,area.x+2,area.y+area.h-4,text,LS_ATTR_DIM);
        }
    } else line(sf,field,field.y+field.h/2,ls_fit(field.w-3,"Cell layout loading","Loading"),LS_ATTR_DIM);
    for(int i=0;i<4;i++) {
        char text[16];snprintf(text,sizeof(text),"%c %s",glyph[i+1],area.w<24?brief[i]:label[i]);
        tui_put_str(sf,area,area.x+(area.w<24?1:2)+(i&1)*(area.w/2-(area.w<24)),area.y+area.h-3+i/2,text,TUI_ATTR(hue[i+1],TUI_BLACK));
    }
}
static void picker_size(tui_surface *sf,tui_rect clip,int y,const char *label,uint64_t bytes,bool known,uint8_t hue) {
    char text[24];
    if(!known)snprintf(text,sizeof(text),"--");
    else if(bytes>=1000000000)snprintf(text,sizeof(text),"%.2f GB",bytes/1e9);
    else snprintf(text,sizeof(text),"%.1f MB",bytes/1e6);
    tui_fill(sf,tui_rect_make(clip.x,y,clip.w,1),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));
    tui_put_str(sf,clip,clip.x+1,y,label,TUI_ATTR(hue,TUI_BLACK));
    tui_put_str(sf,clip,clip.x+clip.w-(int)strlen(text)-1,y,text,TUI_ATTR(hue,TUI_BLACK));
}
static void picker_country_build(tui_surface *sf,tui_rect body,int *y) {
    const char *cc=countries[picker_country].code;
    unsigned state=picker_availability(cc);
    const ls_world_build *build=&picker_view.build[ls_world_iso(cc)];
    char text[62];
    ls_radio_chip(sf,body,body.x,(*y)++,picker_status[state],true,picker_hue[state]);
    if(state==PICK_BUILDING) {
        if(build->need) {
            float f=(float)build->built/build->need;
            snprintf(text,sizeof(text),"%u / %u cells built",build->built,build->need);
            line(sf,body,(*y)++,text,TUI_ATTR(picker_hue[state],TUI_BLACK));
            picker_meter(sf,body,body.x,(*y)++,body.w-4,f,f,picker_hue[state]);
        } else line(sf,body,(*y)++,"Waiting for server cell totals.",LS_ATTR_DIM);
        if(!picker_count)line(sf,body,(*y)++,"Regions have yet to be published.",LS_ATTR_DIM);
    } else if(state==PICK_PLANNED) {
        if(build->position && build->eta_tenths) {
            snprintf(text,sizeof(text),"Queue position %u   About %.1f h",build->position,(build->eta_tenths-1)/10.0);
            line(sf,body,(*y)++,text,INK);
        } else if(build->position) {
            snprintf(text,sizeof(text),"Queue position %u   ETA pending",build->position);
            line(sf,body,(*y)++,text,INK);
        } else line(sf,body,(*y)++,picker_view.status_known?"Waiting for a published queue position.":"Build status unavailable. Use REFRESH.",LS_ATTR_DIM);
    } else if(state==PICK_LIVE && !picker_count)line(sf,body,(*y)++,"Region list loading. Use REFRESH to retry.",LS_ATTR_DIM);
    (*y)++;
}
static void picker_download(tui_surface *sf,tui_rect body,bool wide,const ls_world_row *r,ls_btn_t buttons[4],int64_t now) {
    char title[80];
    if(!r) {
        line(sf,body,body.y,"Region loading. Use REFRESH to retry.",LS_ATTR_DIM);
        return;
    }
    snprintf(title,sizeof(title),"%.7s  %.47s",r->code,r->name);
    ls_radio_chip(sf,body,body.x,body.y,title,true,TUI_CYAN);
    const char *status=picker_region_status(r);
    ls_radio_chip(sf,body,body.x,body.y+1,status,true,picker_region_hue(r));
    const bool queued=picker_queued(r),current=picker_current(r),detail=picker_detail_on(r);
    buttons[1]=(ls_btn_t){.label=picker_remove?"REMOVE AGAIN":picker_get_label(r),.key='g',.dim=!r->ready || queued};
    buttons[2]=(ls_btn_t){.label="PLUS DETAIL",.value=detail?"ON":r->detail && !us_plus?"OFF / LOCKED":"OFF",
        .key='d',.on=detail,.dim=(!r->detail || queued)};
    buttons[3]=(ls_btn_t){.label="OPEN IN MAP",.key='a',.dim=!r->cells};
    if(current && !picker_cells.downloading && strncmp(picker_cells.message,"Installed",9))
        buttons[1]=(ls_btn_t){.label="REFRESH",.key='r'};
    if(!r->cells) {
        if(r->need) {
            float f=(float)r->built/r->need;
            snprintf(title,sizeof(title),"%lu / %lu cells built",(unsigned long)r->built,(unsigned long)r->need);
            line(sf,body,body.y+3,title,TUI_ATTR(picker_hue[PICK_BUILDING],TUI_BLACK));
            picker_meter(sf,body,body.x,body.y+4,body.w-4,f,f,picker_hue[PICK_BUILDING]);
        }
        line(sf,body,body.y+6,"Waiting for the region catalog.",LS_ATTR_DIM);
        return;
    }
    const ls_region_grid *grid=picker_grid();
    tui_rect cells=tui_rect_make(body.x,body.y+3,wide?body.w/2:body.w,body.h-3);
    if(!wide)cells.h=body.h-17;
    picker_grid_draw(sf,cells,grid);
    tui_rect stats=wide?tui_rect_make(cells.x+cells.w+2,cells.y,body.w-cells.w-2,cells.h):
        tui_rect_make(cells.x,cells.y+cells.h+1,body.w,13);
    const int y=stats.y;
    ls_radio_chip(sf,stats,stats.x,y,"DOWNLOAD SIZE",true,TUI_CYAN);
    snprintf(title,sizeof(title),stats.w<28?"FREE z0-%d":"FREE MAPS   z0-%d",us_free_z);
    picker_size(sf,stats,y+1,title,r->base,true,TUI_GREEN|TUI_BRIGHT);
    snprintf(title,sizeof(title),stats.w<28?"PLUS z%d+":"PLUS DETAIL  z%d+",us_free_z+1);
    picker_size(sf,stats,y+2,title,r->detail,true,TUI_MAGENTA|TUI_BRIGHT);
    picker_size(sf,stats,y+3,stats.w<28?"TOTAL":"TOTAL SELECTED",r->base+(detail?r->detail:0),true,TUI_WHITE|TUI_BRIGHT);
    uint64_t need=grid?grid->base_needed+grid->overview_needed+(detail?grid->detail_needed:0):0;
    bool free_known=grid && grid->space_known && grid->sizes_known;
    if(free_known && need>grid->free)
        line(sf,stats,y+4,ls_fit(stats.w-3,"CARD FREE AFTER   NOT ENOUGH SPACE","CARD TOO FULL"),TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    else picker_size(sf,stats,y+4,stats.w<28?"LEFT":"CARD FREE AFTER",free_known?grid->free-need:0,free_known,TUI_CYAN|TUI_BRIGHT);
    if(queued && !current) {
        line(sf,stats,y+6,"Waiting behind the download in progress.",INK);
    } else if(queued) {
        if(!picker_rate_at || picker_cells.received<picker_rate_bytes) {
            picker_rate_at=now;picker_rate_bytes=picker_cells.received;picker_rate=0;
        } else if(now-picker_rate_at>=950000) {
            picker_rate=(double)(picker_cells.received-picker_rate_bytes)/(now-picker_rate_at);
            picker_rate_at=now;picker_rate_bytes=picker_cells.received;
        }
        if(picker_cells.queue_cells) {
            snprintf(title,sizeof(title),"%u/%u cells   %.2f MB/s",picker_cells.verified_cells,picker_cells.queue_cells,picker_rate);
            line(sf,stats,y+6,title,INK);
            float f=picker_cells.maps_progress;
            picker_meter(sf,stats,stats.x,y+7,stats.w-8,f,f,TUI_CYAN|TUI_BRIGHT);
            snprintf(title,sizeof(title),"%u%%",(unsigned)(f*100));
            tui_put_str(sf,stats,stats.x+stats.w-5,y+7,title,INK);
        } else line(sf,stats,y+6,"Checking queued cells",LS_ATTR_DIM);
        line(sf,stats,y+9,picker_cells.message,LS_ATTR_DIM);
    } else {
        snprintf(title,sizeof(title),stats.w<28?"%lu/%lu cells":"%lu / %lu cells on card",(unsigned long)r->have,(unsigned long)r->cells);
        line(sf,stats,y+6,title,INK);
        if(r->outdated) {
            snprintf(title,sizeof(title),"%lu cells need an update",(unsigned long)r->outdated);
            line(sf,stats,y+7,title,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        }
        if(r->partial)line(sf,stats,y+8,ls_fit(stats.w-3,"Includes cells along the border.","With border"),LS_ATTR_DIM);
        if(picker_notice[0]) {
            const char *notice=!picker_remove && picker_cells.action_done!=picker_action_seen && picker_cells.message[0]?
                picker_cells.message:picker_notice;
            line(sf,stats,y+10,notice,LS_ATTR_DIM);
        }
    }
}
static void picker_draw(tui_surface *sf,tui_rect a) {
    int64_t now=esp_timer_get_time();
    if(!picker_poll_at || now-picker_poll_at>300000) {
        picker_poll_at=now;
        (void)ls_cells_world(&picker_view,&picker_seen);
        (void)ls_cells_snapshot(&picker_cells);
        (void)us_load();
    }
    picker_select_here();
    picker_select_tapped();
    picker_here_key=picker_pager=picker_rows=picker_planet=(tui_rect){0};
    const bool detail=picker_page==PICK_DOWNLOAD;
    const bool planned=picker_page==PICK_REGION && picker_availability(countries[picker_country].code)==PICK_PLANNED;
    snprintf(hint,sizeof(hint),"%s",picker_find && picker_page==PICK_COUNTRY?"TYPE a country  ENTER pick  ESC back":
        detail?"G get maps  D Plus detail  A open in MAP  B back":
        picker_page==PICK_REGION && !picker_us()?"ARROWS pick  ENTER select  C whole country  B back":
        "ARROWS pick  ENTER select  [ ] page  B back");
    ls_panel_box(sf,a,"TILES / GET MAPS",TUI_CYAN);
    const int kh=a.h>40?5:3,bar_h=kh*(detail?2:1);
    tui_rect body=tui_rect_make(a.x+2,a.y+2,a.w-4,a.h-bar_h-4);
    const bool wide=body.w>body.h*2;
    picker_row_h=wide?3:4;
    tui_rect art=body;
    if(wide) {
        art.w=body.w/(picker_page==PICK_WORLD?2:3)-1;
        body.x+=art.w+2;body.w-=art.w+2;
    } else {
        art.h=picker_page==PICK_WORLD?21:detail?17:planned?25:14;
        body.y+=art.h;body.h-=art.h;
    }
    const char *title=picker_page==PICK_WORLD?"WORLD":picker_page==PICK_COUNTRY?
        (picker_find?"SEARCH COUNTRIES":continents[picker_continent]):picker_country_name(picker_country);
    ls_radio_chip(sf,art,art.x,art.y,title,true,TUI_CYAN);
    tui_rect globe_art=art;
    if(wide && picker_page==PICK_WORLD)globe_art.h-=kh+1;
    tui_rect planet=tui_rect_make(globe_art.x,globe_art.y+1,globe_art.w,globe_art.h-2);
    ls_world_row region;
    const bool have_region=detail && picker_selected(&region);
    picker_globe(sf,planet,have_region?&region:NULL,now);

    int y=body.y;
    ls_btn_t buttons[4]={{.label="BACK",.key='b'},{.label="REFRESH",.key='r'},
                         {.label="PLUS DETAIL",.key='d',.dim=true},{.label="OPEN IN MAP",.key='a',.dim=true}};
    int n=detail?4:2;
    picker_count=0;
    if(picker_page==PICK_WORLD) {
        double la,lo;picker_location(&la,&lo);
        char location[32];snprintf(location,sizeof(location),"%.2f / %.2f",la,lo);
        picker_here_key=wide?tui_rect_make(art.x,art.y+art.h-kh,art.w,kh):
            tui_rect_make(body.x,y,body.w,kh);
        ls_btn_t here={.label="MAPS FOR HERE",.value=location,.key='h'};
        ls_btn_bar_grid_slot(sf,picker_here_key,&here,1,-1,LS_BTN_SLOT_WATERFALL,1,NULL);
        if(!wide)y+=kh+1;
        picker_count=6;
        buttons[n++]=(ls_btn_t){.label="FIND COUNTRY",.key='f'};
    } else if(picker_page==PICK_COUNTRY) {
        for(int i=0;i<PICK_COUNTRIES;i++)
            if(picker_find?(picker_match(picker_country_name(i),picker_query) || picker_match(countries[i].code,picker_query)):
                            countries[i].continent==picker_continent)picker_count++;
        if(picker_find) {
            char query[40];snprintf(query,sizeof(query),"/ %s",picker_query[0]?picker_query:"TYPE A COUNTRY NAME");
            ls_radio_chip(sf,body,body.x,y++,query,true,TUI_MAGENTA);
        } else buttons[n++]=(ls_btn_t){.label="SEARCH",.key='f'};
        if(!picker_count)line(sf,body,y++,"No matches. Edit the country name.",LS_ATTR_DIM);
    } else if(picker_page==PICK_REGION) {
        ls_world_row r;
        while(picker_region(picker_count,&r))picker_count++;
        picker_country_build(sf,body,&y);
        if(!picker_us()) {
            static char size[24];uint64_t bytes=0;
            const unsigned missing=picker_country_missing(&bytes);
            bool waiting=false;ls_world_row q;
            for(int i=0;!missing && picker_region(i,&q);i++)waiting|=picker_queued(&q);
            if(!missing)snprintf(size,sizeof(size),"%s",waiting?"QUEUED":picker_count?"ON CARD":"--");
            else if(bytes>=1000000000)snprintf(size,sizeof(size),"%u / %.2f GB",missing,bytes/1e9);
            else snprintf(size,sizeof(size),"%u / %.0f MB",missing,bytes/1e6);
            buttons[n++]=(ls_btn_t){.label="GET COUNTRY",.value=size,.key='c',.dim=!missing};
        }
    } else picker_download(sf,body,wide,have_region?&region:NULL,buttons,now);

    if(!detail) {
        if(picker_view.source==LS_WORLD_OFFLINE) {
            char source[44];
            if(picker_view.indexed)
                snprintf(source,sizeof(source),"Offline, card copy from %s",
                         picker_view.card_date[0]?picker_view.card_date:"unknown date");
            else snprintf(source,sizeof(source),"Offline, no world catalog on card");
            line(sf,body,y++,source,LS_ATTR_DIM);
        } else if(picker_view.source==LS_WORLD_CHECKING)
            line(sf,body,y++,picker_view.indexed?"Checking for live maps...":"Loading world catalog...",LS_ATTR_DIM);
        if(picker_notice[0]) {
            /* A country request answers in the worker's words as it goes. */
            const bool worker=picker_page==PICK_REGION && picker_cells.action_done!=picker_action_seen &&
                picker_cells.message[0];
            line(sf,body,y++,worker?picker_cells.message:picker_notice,LS_ATTR_DIM);
        }
        int bottom=body.y+body.h;
        picker_visible=(bottom-y)/picker_row_h;
        if(picker_count>picker_visible)picker_visible=(bottom-y-kh)/picker_row_h;
        if(picker_visible<1)picker_visible=1;
        picker_page_by(0);
        if(picker_sel<picker_first)picker_first=picker_sel;
        if(picker_sel>=picker_first+picker_visible)picker_first=picker_sel-picker_visible+1;
        picker_rows=tui_rect_make(body.x,y,body.w,picker_visible*picker_row_h);
        for(int n=0;n<picker_visible && n+picker_first<picker_count;n++)
            picker_list_row(sf,tui_rect_make(body.x,y+n*picker_row_h,body.w,picker_row_h),picker_first+n);
        if(picker_count>picker_visible) {
            picker_pager=tui_rect_make(body.x,bottom-kh,body.w,kh);
            ls_btn_t pager[]={{.label="PREV",.key='p',.dim=!picker_first},{.label="NEXT",.key='n',.dim=picker_first+picker_visible>=picker_count}};
            ls_btn_bar_grid_slot(sf,picker_pager,pager,2,-1,LS_BTN_SLOT_WATERFALL,1,NULL);
        }
    }
    for(int i=0;i<n;i++)picker_keys[i]=buttons[i].key;
    picker_keys[n]=0;
    ls_btn_bar_grid_slot(sf,tui_rect_make(a.x+2,a.y+a.h-bar_h-1,a.w-4,bar_h),buttons,n,-1,
        LS_BTN_SLOT_SCREEN,detail?2:1,NULL);
}
static bool picker_touch(int x,int y) {
    if((picker_drag.held && picker_drag.moved) ||
       (!picker_drag.held && picker_drag.seen && esp_timer_get_time()-picker_drag.seen<250000))return true;
    int b=ls_btn_hit(x,y);
    if(b>=0 && b<(int)strlen(picker_keys)) {
        if(picker_keys[b]=='b')picker_back();
        else if(picker_keys[b]=='r')picker_refresh();
        else picker_key(LS_TK_CHAR,picker_keys[b]);
        return true;
    }
    if(tui_rect_contains(picker_here_key,x,y)) { picker_here_open();return true; }
    if(tui_rect_contains(picker_pager,x,y)) { picker_page_by(x<picker_pager.x+picker_pager.w/2?-picker_visible:picker_visible);return true; }
    if(tui_rect_contains(picker_rows,x,y)) {
        int i=picker_first+(y-picker_rows.y)/picker_row_h;
        if(i<picker_count) { picker_sel=i;picker_choose(i); }
    } else if(tui_rect_contains(picker_planet,x,y)) {
        char code[8];
        const int level=ls_globe_hit(x,y,code,NULL,NULL);
        if(level<0)return true;
        char country[3]={code[0],code[1],0};
        int i=picker_country_index(country);
        if(i<0)return true;
        if(picker_page<PICK_REGION || i!=picker_country || level==0)picker_open_country(i);
        picker_here=false;
        if(level==1) {
            snprintf(picker_tapped,sizeof(picker_tapped),"%.7s",picker_us()?code+3:code);
            picker_select_tapped();
        }
    }
    return true;
}
