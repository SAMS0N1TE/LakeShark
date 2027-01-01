/* Part of the shared waterfall. Keep the hit rectangles with the values
   drawn this frame, since changing source can remove a whole row. */
#include "ls_rf_panel.h"
#include "ls_options.h"
#include "ls_picker.h"
#include "ls_pull.h"
#include "ls_key_face.h"
#include "ls_tui_screen.h"

void ls_rf_add(ls_rf_panel_t *p, char id, const char *label, const char *value, uint8_t hue, bool on, bool level)
{
    if (p->count >= (int)(sizeof(p->keys)/sizeof(p->keys[0]))) return;
    ls_rf_key_t *k = &p->keys[p->count++];
    *k = (ls_rf_key_t){.label=label, .id=id, .hue=hue, .on=on, .level=level, .span=level?2:1};
    snprintf(k->value, sizeof(k->value), "%s", value ? value : "");
}

static void display_keys(ls_rf_panel_t *p, bool band)
{
    ls_btn_t b[LS_WF_BTNS];
    char v[LS_WF_BTNS][12];
    ls_rf_buttons(b,v);
    static const int order[] = {3,9,6,11,7,8,5,0,4,2,1};
    for (unsigned i=0; i<sizeof(order)/sizeof(order[0]); i++) {
        const int a = order[i];
        if (band && a!=7 && a!=3 && a!=5 && a!=2 && a!=9 && a!=6) continue;
        ls_rf_add(p,b[a].key,a==9 ? "CONTRAST" : a==3 ? "COLOURS" : a==6 ? "PEAKS" : b[a].label,v[a],
                  a==11 ? TUI_BLUE : a==7 ? TUI_WHITE : TUI_MAGENTA,b[a].on,false);
    }
}

void ls_rf_display(ls_rf_panel_t *p) { display_keys(p,false); }
void ls_rf_band_display(ls_rf_panel_t *p) { display_keys(p,true); }

static int bounded(int n,int max) { return n < 0 || max < 0 ? 0 : n > max ? max : n; }

#include "ls_gain_impl.h"

#define GAIN_SLIDE '\1'
#define GAIN_AUTO  '\2'

void ls_rf_gain(ls_rf_panel_t *p, int job)
{
    if (!ls_gain_read(&p->gain,job)) {
        if (p->gain.job == job && p->gain.count == 0 && p->gain.radio == LS_RSEL_SDR_RTL)
            ls_rf_add(p,GAIN_AUTO,"AUTO","RTL-SDR",TUI_CYAN,false,false);
        return;
    }
    p->has_gain = true;
    ls_rf_add(p,GAIN_SLIDE,"GAIN","",TUI_MAGENTA,false,true);
    if (job==LS_RSEL_CELL) {
        ls_rf_add(p,GAIN_AUTO,"RESET","RTL-SDR",TUI_CYAN,false,false);
        return;
    }
    if (job==LS_RSEL_ADSB && p->gain.radio==LS_RSEL_LORA) {
        ls_rf_add(p,GAIN_AUTO,"MAX","LR2021",TUI_CYAN,false,false);
        return;
    }
    ls_rf_add(p,GAIN_AUTO,"AUTO",job == LS_GAIN_C6 ? "C6" : p->gain.radio == LS_RSEL_LORA ? "LR2021" :
              p->gain.radio == LS_RSEL_SDR_HACKRF ? "HackRF" : "RTL-SDR",
              TUI_CYAN,false,false);
}

/* A key that says AUTO is on switches it off, at the step the radio is on. */
static void gain_auto(ls_rf_panel_t *p, bool on)
{
    ls_gain_t *g = &p->gain;
    ls_gain_set(g,!on ? -1 : g->live && g->applied > 0 ? gain_nearest(g,g->applied) : g->index,true);
}

static void gain_step(ls_rf_panel_t *p, int dir, bool save)
{
    ls_gain_t *g = &p->gain;
    const int next = !g->setting ? (dir > 0 ? 0 : g->count-1) : g->index + dir;
    ls_gain_set(g,bounded(next,g->count-1),save);
}

/* A tray with nothing but the gain in it. Upright the slider has a row to
   itself and AUTO the next one; sideways AUTO stands beside it. */
static ls_tray_grid_t solo_grid(int width,int limit)
{
    ls_tray_grid_t g=ls_tray_grid(width,limit);
    const int rows=g.cols>4?1:2;
    if (limit<2+rows*5) return g;
    g.head=2;
    g.rows=rows;
    g.key=limit>=2+rows*6?6:5;
    return g;
}
static void solo_spans(ls_rf_panel_t *p)
{
    const int cols=p->grid.cols, beside=cols>4?2:1;
    if (!p->solo || p->count!=2 || p->keys[0].id!=GAIN_SLIDE) return;
    p->keys[0].span=p->grid.rows>1?cols:cols-beside;
    p->keys[1].span=p->grid.rows>1?cols:beside;
}
/* The step under a finger on the slider's track, its first and last step
   standing where the pointer is drawn for them. */
static int solo_index(const ls_rf_panel_t *p,int x,int cw);

static int level_end(const ls_rf_key_t *k)
{
    const int text = k->id==GAIN_SLIDE ? 9 : (int)strlen(k->label);
    const int approved = k->id==GAIN_SLIDE ? 5 : 4;
    return bounded((k->box.w-text-6)/2,approved);
}

static int rf_hit(const ls_rf_panel_t *p,int x,int y,int cw,int ch,int *dir)
{
    for (int i=0;p->open && i<p->count;i++) {
        const ls_rf_key_t *k=p->keys+i;
        tui_rect r=k->box;
        if (k->dim || !ls_tray_face_hit(r,k->split,x,y,cw,ch)) continue;
        if (!k->level) *dir=1;
        else {
            const bool tall=p->solo && k->id==GAIN_SLIDE;
            const int end=level_end(k)+1, top=tall?r.y:r.y+(r.h-2)/2, deep=tall?r.h:2;
            *dir=y/ch<top || y/ch>=top+deep ? 0 :
                 x>=(r.x+1)*cw && x<(r.x+end)*cw ? -1 :
                 x>=(r.x+r.w-end)*cw && x<(r.x+r.w-1)*cw;
        }
        return i;
    }
    return -1;
}

static int solo_index(const ls_rf_panel_t *p,int x,int cw)
{
    const ls_rf_key_t *k=&p->keys[0];
    const int pad=level_end(k)+2, steps=p->gain.count-1;
    const int from=(2*(k->box.x+pad+1)+1)*cw/2, travel=(k->box.w-2*pad-3)*cw;
    if (travel<1 || steps<1) return 0;
    return bounded(((x-from)*steps+(x<from?0:travel/2))/travel,steps);
}

static void finish_level(ls_rf_panel_t *p,bool save)
{
    if (p->changed && p->level_id==GAIN_SLIDE)
        ls_gain_set(&p->gain,save?p->preview:p->origin,save);
    if (p->changed && p->level_id=='V') {
        if (save) audio_volume_set(p->preview);
        else audio_volume_preview(p->origin);
    }
    p->adjusting=p->changed=false;
    p->repeat=0;
}

static void follow_level(ls_rf_panel_t *p,bool lift,int64_t since,int x0,int y0,int x,int y,int cw,int ch)
{
    int64_t now=esp_timer_get_time();
    if (!p->adjusting) {
        if (lift || ls_tui_touch_blocked() || (!p->solo && ls_tui_touch_excursion()>=64)) return;
        int dir=0,last=0,i=rf_hit(p,x0,y0,cw,ch,&dir);
        if (i<0 || !p->keys[i].level) return;
        const ls_rf_key_t *k=p->keys+i;
        /* On the long slider a finger takes hold as soon as it moves along it. */
        const bool grab=p->solo && !dir && k->id==GAIN_SLIDE;
        if (grab) {
            if (abs(x-x0)<6 && now-since<200000) return;
        } else {
            if (i!=rf_hit(p,x,y,cw,ch,&last) || dir!=last) return;
            if (!dir && (k->id!=GAIN_SLIDE || y0/ch!=k->box.y+(k->box.h-2)/2+1)) return;
            if (now-since<(dir?400000:300000)) return;
        }
        p->level_id=k->id;
        p->dir=dir;
        p->adjusting=true;
        p->origin=p->preview=k->id=='V'?audio_volume_get():p->gain.setting?p->gain.index:-1;
    }
    ls_tui_touch_claim();
    if (!p->dir && p->solo) {
        const int index=solo_index(p,x,cw);
        if (index!=p->preview) {
            p->preview=index;
            p->changed=true;
            ls_gain_set(&p->gain,index,false);
        }
    } else if (!p->dir) {
        int travel=(p->keys[0].box.w-2*(level_end(&p->keys[0])+2))*cw;
        if (travel>0) {
            int n=(abs(x-x0)*(p->gain.count-1)+travel/2)/travel;
            int index=bounded((p->origin<0?0:p->origin)+(x<x0?-n:n),p->gain.count-1);
            if (index!=p->preview && (n || p->changed)) {
                p->preview=index;
                p->changed=true;
                ls_gain_set(&p->gain,index,false);
            }
        }
    } else if (!lift && now>=p->repeat) {
        if (p->level_id==GAIN_SLIDE) {
            gain_step(p,p->dir,false);
            p->preview=p->gain.index;
        } else if (p->level_id=='V') {
            p->preview=bounded(p->preview+5*p->dir,100);
            audio_volume_preview(p->preview);
        } else ls_rf_adjust('Q',p->dir);
        p->changed=true;
        p->repeat=now+130000;
    }
    if (lift) finish_level(p,true);
}

static void rf_set(ls_rf_panel_t *p,bool open)
{
    if (p->open!=open) ls_tui_touch_changed();
    p->open=open;
    p->depth=open?p->height:0;
    p->first=0;
    p->focus=-1;
    p->moving=p->turning=false;
    p->settling=false;
    p->travel=0;
    p->lit=open;
    p->shift=0;
}

static ls_rf_panel_t *active_tray;
bool ls_rf_owns_bottom(void) { return active_tray && active_tray->enabled; }

void ls_rf_leave(void)
{
    if (!active_tray) return;
    finish_level(active_tray,false);
    *active_tray=(ls_rf_panel_t){0};
    active_tray=NULL;
}

static void rf_fire(ls_rf_panel_t *p,ls_rf_action_t fire,char id,int dir)
{
    fire(id,dir);
    if (id=='O' && ls_picker_active()) rf_set(p,false);
}

void ls_rf_begin(ls_rf_panel_t *p, tui_rect a, bool enabled, int limit)
{
    int x=0,y=0,x0=0,y0=0,cw,ch;
    const uint32_t seq = ls_tui_touch_drags(&x0,&y0,&x,&y);
    const bool lift = p->enabled && seq != p->seen;
    p->seen = seq;
    p->more=false;
#ifdef LSSIM_AIR
    extern void lssim_tray(const ls_rf_panel_t *);
    lssim_tray(p);
#endif
    p->enabled = enabled && !ls_tui_compact() && a.h >= 12;
    active_tray=p;
    p->top=p->bottom=a.y+a.h;
    p->boundary=p->bottom-p->enabled;
    if (!p->enabled || ls_picker_active()) {
        finish_level(p,false);
        if (p->open || p->moving) ls_tui_touch_changed();
        p->count = 0;
        p->moving = p->turning = p->settling = false;
        p->has_gain = p->adjusting = false;
        p->open = false;
        p->depth = p->first = 0;
        return;
    }
    /* Use FM's two-row allowance for the standard RF trays. */
    const int max=bounded(p->solo?14:limit==8?10:limit,a.h*45/100-1);
    const ls_tray_grid_t grid=p->solo?solo_grid(a.w,max<4?5:max):ls_tray_grid(a.w,max<4?5:max+1);
    const int height=ls_tray_height(grid);
    p->grid=grid;
    if (height != p->height || p->width != a.w) {
        if (p->width != a.w) {
            p->first = 0;
            p->focus = -1;
        }
        p->height = height;
        p->width = a.w;
        p->moving = p->turning = p->settling = false;
        p->travel=0;
    }
    ls_tui_touch_tray(true);
    int64_t since=0;
    bool held=!lift && ls_tui_touch_px(&x,&y,&x0,&y0,&since);
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    p->center=(2*a.x+a.w)*cw/2;
    const int grip=p->bottom-1-(p->open?height:0);
    int dy=y-y0, dx=x-x0, page=grid.rows;
    const int extent=height*ch;
    if ((held || lift) && ch>0 && cw>0 &&
        (p->adjusting || p->moving || p->turning ||
         (p->open ? (y0>=grip*ch || ls_pull_handle(x0,y0,p->center,(12+(a.w&1))*cw,grip*ch,ch))
                  : ls_pull_closed_landing(y0,p->bottom,ch)))) {
        if (!p->moving && !p->turning && !p->adjusting) {
            if (p->open && !p->solo && abs(dx)>=14 && abs(dx)>abs(dy)) {
                p->turning=true;
                p->start=bounded(p->first+(dx>0?-page:page),(p->pages-1)*page);
            } else if ((p->open?dy:-dy)>=10 && abs(dy)>abs(dx)) {
                p->moving=true;
                p->travel=0;
                p->lit=p->open;
            }
        }
        if (p->moving || p->turning) ls_tui_touch_claim();
        if (p->turning) {
            p->focus=-1;
            if (lift) {
                p->more=dx<0 && p->first==p->start && p->first==(p->pages-1)*page;
                if (p->first!=p->start) {
                    p->first=p->start;
                    ls_tui_touch_changed();
                }
            }
        } else if (p->moving) {
            const bool commit=ls_pull_commit(p->open,dy,extent);
            p->pixels=ls_pull_depth(p->open,dy,extent);
            p->finger=x;
            p->travel=bounded(p->open?extent-p->pixels:p->pixels,LS_PULL_TRAVEL);
            p->lit=ls_pull_lit(p->lit,p->open,dy,extent);
            if (lift) {
                p->release_pixels=p->pixels;
                p->release_travel=p->travel;
                p->released=esp_timer_get_time();
                if (commit) rf_set(p,!p->open);
                p->settling=true;
            }
        } else if (p->open) follow_level(p,lift,since,x0,y0,x,y,cw,ch);
    }
    if (!held) {
        p->moving=p->turning=false;
        finish_level(p,false);
    }
    const int target=p->open?extent:0;
    if (!p->moving) {
        const int progress=p->settling?ls_pull_progress(esp_timer_get_time()-p->released):256;
        p->pixels=ls_pull_step(p->release_pixels,target,progress);
        p->travel=ls_pull_step(p->release_travel,0,progress);
        p->settling=progress<256;
        if (!p->settling) p->lit=p->open;
    }
    const int pixels=p->pixels;
    p->depth=ch>0?pixels/ch:0;
    p->shift=pixels-p->depth*ch;
    p->top=p->bottom-1-p->depth;
    p->has_gain=p->positioned=false;
    p->count=0;
}

static void rf_caption(tui_surface *sf,tui_rect r,int y,const char *text,uint8_t ink)
{
    char fit[24];
    if ((int)strlen(text)>r.w && r.w>1) {
        snprintf(fit,sizeof(fit),"%.*s~",r.w-1,text);
        text=fit;
    }
    tui_put_str(sf,r,r.x+(r.w-(int)strlen(text))/2,y,text,ink);
}

static void gain_captions(tui_surface *sf,tui_rect r,const ls_gain_t *g,uint8_t dim)
{
    const int right=r.x+r.w-1, y=r.y+r.h-1;
    int left=r.x+1;
    char detail[32]="";
    if (g->clips) snprintf(detail,sizeof(detail),"OVERLOAD");
    else if (g->radio==LS_RSEL_SDR_HACKRF && g->live)
        snprintf(detail,sizeof(detail),"LNA%d VGA%d AMP %s",g->lna,g->vga,g->amp?"ON":"OFF");
    else if (g->radio==LS_RSEL_LORA && g->applied>0 && (g->live || g->job==LS_RSEL_ADSB)) {
        const int relative=(g->applied-1)*38;
        snprintf(detail,sizeof(detail),"~%d.%d dB REL",relative/10,relative%10);
    }

    const int detail_w=(int)strlen(detail);
    if (detail_w && detail_w<=right-left) {
        const uint8_t attr=g->clips?TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK):dim;
        tui_put_str(sf,r,left,y,detail,attr);
        left+=detail_w+1;
    }
    const int room=right-left;
    if (room<=0) return;
    char stats[32];
    if (!g->live) snprintf(stats,sizeof(stats),"LEVEL --  NOISE --");
    else {
        char level[8], noise[8];
        if (g->peak<10 && g->noise<10) {
            snprintf(level,sizeof(level),"%d.%d%%",bounded(g->peak,9),bounded(g->levelpm%10,9));
            snprintf(noise,sizeof(noise),"%d.%d%%",bounded(g->noise,9),bounded(g->noisepm%10,9));
        } else {
            snprintf(level,sizeof(level),"%d%%",bounded(g->peak,100));
            snprintf(noise,sizeof(noise),"%d%%",bounded(g->noise,100));
        }
        if (snprintf(stats,sizeof(stats),"LEVEL %s NOISE %s",level,noise)>room &&
            snprintf(stats,sizeof(stats),"L %s N %s",level,noise)>room)
            snprintf(stats,sizeof(stats),"L%s N%s",level,noise);
    }
    rf_caption(sf,tui_rect_make(left,r.y,room,r.h),y,stats,dim);
}

/* The long slider: what it is set to, the track two rows deep with the knob a
   finger takes, and the steps under it. Set is shown as set, also while the
   receiver is stopped and has nothing to report. */
static void solo_face(ls_rf_panel_t *p, tui_surface *sf, tui_rect r, int split, int end)
{
    const ls_gain_t *g=&p->gain;
    const uint8_t ink=TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK);
    const uint8_t dim=TUI_ATTR(TUI_MAGENTA,TUI_BLACK), white=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);
    const bool tenths=g->radio==LS_RSEL_SDR_RTL || g->radio==LS_RSEL_SDR_HACKRF;
    const int pad=end+2;
    const tui_rect body=tui_rect_make(r.x+pad,r.y+1,r.w-2*pad,r.h-2);
    char text[40];
    ls_key_paint(sf,r,"","",TUI_MAGENTA|TUI_BRIGHT,false,"gain",split);
    if (body.w<12) return;
    tui_fill(sf,body,' ',ink);
    const int at=g->setting?g->index:gain_pointer(g);
    if (g->job==LS_GAIN_C6) snprintf(text,sizeof(text),g->automatic?"GAIN  AUTO":"GAIN  %d/79",g->index+1);
    else if (!tenths) snprintf(text,sizeof(text),g->setting?"GAIN  %d/%d":"GAIN  AUTO",g->index+1,g->count);
    else if (g->setting) snprintf(text,sizeof(text),"GAIN  %d.%d dB",g->steps[g->index]/10,g->steps[g->index]%10);
    else if (g->live && g->applied>0) snprintf(text,sizeof(text),"GAIN  AUTO  %d.%d dB",g->applied/10,g->applied%10);
    else snprintf(text,sizeof(text),"GAIN  AUTO");
    rf_caption(sf,body,body.y,text,white);
    if (g->clips) tui_put_str(sf,body,body.x+body.w-8,body.y,"OVERLOAD",TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK));
    const int deep=body.h>=4?2:1;
    for (int k=0;k<deep;k++) {
        ls_meter_steps(sf,body,body.x,body.y+1+k,body.w,at,g->count,g->setting?TUI_MAGENTA|TUI_BRIGHT:TUI_MAGENTA);
        if (at>=0) tui_put_char(sf,body,body.x+1+at*(body.w-3)/(g->count-1),body.y+1+k,LS_TUI_SHADE_FULL,white);
    }
    const int y=body.y+1+deep;
    for (int k=0;k<=4 && y<body.y+body.h;k++) {
        const int step=k*(g->count-1)/4, x=body.x+1+step*(body.w-3)/(g->count-1);
        if (tenths) snprintf(text,sizeof(text),"%d",(g->steps[step]+5)/10);
        else snprintf(text,sizeof(text),"%d",step+1);
        const int n=(int)strlen(text);
        tui_put_str(sf,body,k==4?body.x+body.w-n:x-n/2,y,text,dim);
    }
    if (g->live && g->job!=LS_GAIN_C6) gain_captions(sf,r,g,dim);
}

static void gain_face(ls_rf_panel_t *p, tui_surface *sf, tui_rect r, int split, int end)
{
    if (p->solo && r.h>=5) { solo_face(p,sf,r,split,end); return; }
    const ls_gain_t *g=&p->gain;
    const uint8_t ink=TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK);
    const uint8_t dim=TUI_ATTR(TUI_MAGENTA,TUI_BLACK);
    const char *lr_mode=g->automatic ? "AUTO" : g->read_step>0 ? "STEP" : "SET";
    char label[48];
    if (!g->live && g->job!=LS_RSEL_ADSB && g->job!=LS_RSEL_CELL)
        snprintf(label,sizeof(label),"GAIN  --");
    else if (g->job==LS_GAIN_C6)
        snprintf(label,sizeof(label),g->automatic?"GAIN AUTO":"GAIN %d/79",g->index);
    else if (g->radio==LS_RSEL_LORA) {
        /* ADS-B has a separate MAX key. Keep the slider name and step. */
        if (g->clips || g->job==LS_RSEL_ADSB) snprintf(label,sizeof(label),"GAIN %d/13",g->applied);
        else snprintf(label,sizeof(label),"GAIN  %s %d/13",lr_mode,g->applied);
    }
    else if (g->automatic && g->radio==LS_RSEL_SDR_RTL)
        snprintf(label,sizeof(label),"GAIN  AUTO");
    else snprintf(label,sizeof(label),"GAIN  %d.%d dB",g->applied/10,g->applied%10);

    const int pad=end+2;
    tui_rect body=tui_rect_make(r.x+pad,r.y+(r.h-2)/2,r.w-2*pad,2);
    const int room=body.w;
    if (room<(int)strlen(label)) {
        if (g->radio==LS_RSEL_LORA && g->job==LS_RSEL_ADSB)
            snprintf(label,sizeof(label),"GAIN %d",g->applied);
        else if (g->radio==LS_RSEL_LORA) {
            snprintf(label,sizeof(label),"%s %d/13",lr_mode,g->applied);
            if (room<(int)strlen(label)) snprintf(label,sizeof(label),"%s%d/13",lr_mode,g->applied);
            if (room<(int)strlen(label)) snprintf(label,sizeof(label),"%d/13",g->applied);
        } else if (g->automatic) snprintf(label,sizeof(label),"GAIN AUTO");
        else if (g->job==LS_GAIN_C6) snprintf(label,sizeof(label),"GAIN %d",g->index);
        else snprintf(label,sizeof(label),"GAIN %d",g->applied/10);
    }
    char lower[128];
    if (room>0) {
        snprintf(lower,sizeof(lower),"%*s",room,"");
        ls_key_paint(sf,r,label,lower,TUI_MAGENTA|TUI_BRIGHT,false,"gain",split);
    } else rf_caption(sf,body,body.y,label,ink);
    if (g->clips && r.h<4 && room>=(int)strlen(label)+9) {
        tui_fill(sf,tui_rect_make(body.x,body.y,room,1),' ',dim);
        tui_put_str(sf,body,body.x,body.y,label,ink);
        tui_put_str(sf,body,body.x+room-8,body.y,"OVERLOAD",TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK));
    }
    ls_meter_steps(sf,body,body.x,body.y+1,room,gain_pointer(g),g->count,TUI_MAGENTA);
    if (r.h>=4 && g->job!=LS_GAIN_C6) gain_captions(sf,r,g,dim);
}

void ls_rf_draw(ls_rf_panel_t *p, tui_surface *sf, tui_rect a, ls_rf_action_t fire)
{
    if (!p->enabled || ls_picker_active()) return;
    if (p->more && fire) {
        for (int i=0;i<p->count;i++) {
            if (p->keys[i].id!='O' || p->keys[i].dim) continue;
            rf_fire(p,fire,'O',1);
            if (ls_picker_active()) return;
            break;
        }
    }
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (cw<=0 || cw>15) cw=10;
    tui_rect pane = tui_rect_make(a.x,p->top,a.w,p->depth+1);
    tui_rect fill=tui_rect_make(pane.x,pane.y+1,pane.w,pane.h-1);
    ls_ink_unkeep(fill);
    tui_fill(sf,fill,' ',TUI_DEFAULT_ATTR);
    const int finger=p->moving || p->settling?p->finger:-1;
    if (!p->depth) {
        ls_tui_slide_rows(pane,p->shift,finger,p->travel,p->lit,0,0);
        return;
    }
    const ls_tray_grid_t grid=p->grid;
    const int cols=grid.cols, page=grid.rows;
    tui_rect body=tui_rect_make(a.x,p->top+1,a.w,p->depth);
    int slot=0;
    uint64_t laid=0;
    if (p->positioned) slot=p->keys[p->count-1].slot+1;
    else for (int n=0;n<p->count;n++) {
        int i=0;
        while (laid & (UINT64_C(1)<<i)) i++;
        if (p->keys[i].level && slot%cols==cols-1) {
            int j=i+1;
            while (j<p->count && ((laid & (UINT64_C(1)<<j)) || p->keys[j].level)) j++;
            if (j<p->count) i=j;
            else slot++;
        }
        laid|=UINT64_C(1)<<i;
        p->keys[i].slot=slot;
        slot+=p->keys[i].span;
    }
    p->rows=(slot+cols-1)/cols;
    p->pages=(p->rows+page-1)/page;
    p->first=bounded(p->first,(p->pages-1)*page);
    ls_tui_slide_rows(pane,p->shift,finger,p->travel,p->lit,p->first/page,p->pages);
    const char *title=ls_tui_screen_name(ls_tui_screen_current());
    if (p->depth>=grid.head) ls_tray_heading(sf,body,grid.head,title,p->first/page,p->pages);

    if (p->depth==p->height) ls_tray_trace(body,grid,p->first/page,p->pages);
    for (int i=0;i<p->count;i++) {
        ls_rf_key_t *k=&p->keys[i];
        const int at=k->slot-p->first*cols;
        k->box=(tui_rect){0};
        if (at<0 || at>=cols*page) continue;
        int split;
        tui_rect r=ls_tray_slot(body,grid,at,k->span,&split);
        if (r.y>=p->bottom) continue;
        k->box=r;
        k->split=split;
        const uint8_t hue=k->dim ? TUI_WHITE : k->hue | (k->hue==TUI_WHITE?0:TUI_BRIGHT);
        const bool focus=p->focus==i;
        const int room=ls_key_capacity(r,split,cw);
        if (!k->level) {
            const char *caption=ls_tr(k->label);
            if (room<2) continue;
            if ((int)strlen(caption)>room) {
                if (!strcmp(k->label,"SPECTRUM")) caption="SPECT";
                else if (!strcmp(k->label,"CONTRAST")) caption="CONTR";
                else if (!strcmp(k->label,"IDENTIFY")) caption="ID";
            }
            if ((int)strlen(caption)>room) caption=k->label;
            /* A live band name can be wider than the preset in the
               simulator. Keep its whole key on the same painted grid. */
            const char *value=k->value;
            if ((int)strlen(value)>room) {
                if (!strcmp(value,"channels")) value="list";
                else if (!strcmp(value,"VHF land")) value="VHF LMR";
                else if (!strcmp(value,"UHF land")) value="UHF LMR";
                else if (!strcmp(value,"FM bcast")) value="FM BC";
                else if (!strcmp(value,"70 cm ham")) value="70 cm";
            }
            char short_name[24];
            if ((int)strlen(caption)>room) {
                snprintf(short_name,sizeof(short_name),"%.*s~",room-1,caption);
                caption=short_name;
            }
            if ((int)strlen(value)>room) value="";
#ifdef LSSIM_AIR
            if (p->depth==p->height) ls_tray_value(k->label,k->value,value,room);
#endif
            ls_key_paint(sf,r,caption,value,hue,k->on||focus,"tray",split);
            continue;
        }
#ifdef LSSIM_AIR
        if (p->depth==p->height && k->id!=GAIN_SLIDE) ls_tray_value(k->label,k->value,k->value,room);
#endif
        if (k->dim) {
            ls_key_paint(sf,r,k->label,k->value,hue,false,"tray",split);
            continue;
        }
        const int w=level_end(k), y=r.y+(r.h-2)/2;
        if (k->id==GAIN_SLIDE) gain_face(p,sf,r,split,w);
        else ls_key_paint(sf,r,ls_tr(k->label),k->value,hue,k->on||focus,"tray",split);
        for (int side=0;side<2;side++) {
            const bool tall=p->solo && r.h>=5;
            tui_rect end=tui_rect_make(side?r.x+r.w-1-w:r.x+1,tall?r.y+1:y,w,tall?r.h-2:2);
            ls_tray_end(sf,end,hue,side?'+':'-',cw);
        }
    }
}

bool ls_rf_touch(ls_rf_panel_t *p,int col,int row,ls_rf_action_t fire)
{
    if (!p->enabled || ls_picker_active()) return false;
    int cw,ch;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    int x=col*cw+cw/2,y=row*ch+ch/2,x0=x,y0=y;
    ls_tui_touch_tap_px(&x0,&y0,&x,&y);
    int w=(12+(p->width&1))*cw;
    bool handle=ls_pull_handle(x0,y0,p->center,w,p->top*ch,ch);
    if (handle || ls_pull_handle(x,y,p->center,w,p->top*ch,ch)) {
        if (handle && ls_pull_handle(x,y,p->center,w,p->top*ch,ch)) rf_set(p,!p->open);
        return true;
    }
    if (row<p->top+1+(p->open?p->grid.head:0) || (p->open && y>=p->bottom*ch-8)) {
        if (!p->open) return false;
        rf_set(p,false);
        return true;
    }
    int dir=0,last=0,i=rf_hit(p,x0,y0,cw,ch,&dir);
    if (i>=0 && i==rf_hit(p,x,y,cw,ch,&last) && dir==last && dir) {
        const ls_rf_key_t *k=&p->keys[i];
        if (k->id==GAIN_AUTO) gain_auto(p,k->on && !p->solo);
        else if (k->id==GAIN_SLIDE) gain_step(p,dir,true);
        else {
            if (!k->level) p->focus=k->id=='s'?i:-1;
            rf_fire(p,fire,k->id,dir);
            if (!p->open) ls_tui_touch_changed();
        }
    } else if (i>=0 && p->solo && p->keys[i].id==GAIN_SLIDE && i==rf_hit(p,x,y,cw,ch,&last) && !dir && !last)
        ls_gain_set(&p->gain,solo_index(p,x,cw),true);
    return true;
}

bool ls_rf_key(ls_rf_panel_t *p,ls_tk_t key,char ch,ls_rf_action_t fire)
{
    if (!p->enabled || ls_picker_active()) return false;
    if (key==LS_TK_MENU || (key==LS_TK_CHAR && ch==';') || (p->open && key==LS_TK_ESC)) {
        rf_set(p,!p->open);
        p->focus = p->first = 0;
        return true;
    }
    if (!p->open || !p->count) return false;
    int i = bounded(p->focus,p->count-1);
    if (p->keys[i].dim && (key==LS_TK_ENTER || ch=='-' || ch=='+')) return true;
    if (key==LS_TK_ENTER && p->keys[i].id==GAIN_AUTO) {
        gain_auto(p,p->keys[i].on && !p->solo);
        return true;
    }
    if ((p->has_gain || p->keys[i].id == GAIN_AUTO) && !p->first) {
        if (key==LS_TK_CHAR && (ch=='a' || ch=='A')) {
            ls_gain_set(&p->gain,-1,true);
            return true;
        }
        if (p->keys[i].id == GAIN_SLIDE &&
            (key==LS_TK_ENTER || (key==LS_TK_CHAR && (ch=='-' || ch=='+')))) {
            gain_step(p,ch=='-' ? -1 : 1,true);
            return true;
        }
    }
    if (p->keys[i].id == GAIN_AUTO || p->keys[i].id == GAIN_SLIDE) {
        if (key==LS_TK_ENTER) return true;
    }
    if (key==LS_TK_ENTER) { rf_fire(p,fire,p->keys[i].id,1); return true; }
    if (key==LS_TK_CHAR && (ch=='-' || ch=='+') && p->keys[i].level) {
        fire(p->keys[i].id,ch=='-' ? -1 : 1);
        return true;
    }
    int d = key==LS_TK_LEFT || key==LS_TK_UP ? -1 : key==LS_TK_DOWN || key==LS_TK_RIGHT ? 1 : 0;
    if (!d) return false;
    p->focus = (i + d + p->count)%p->count;
    const int row=p->keys[p->focus].slot/p->grid.cols;
    const int page=p->grid.rows;
    p->first=row/page*page;
    return true;
}

static EXT_RAM_BSS_ATTR ls_rf_panel_t aux;
static const void *aux_owner;

static void aux_action(char id, int direction)
{
    if (id == 'Q' || id == 'V') ls_rf_adjust(id,direction);
}

static int aux_job;
tui_rect ls_rf_aux_begin(tui_rect area,int job,const void *owner)
{
    if (owner != aux_owner) {
        memset(&aux,0,sizeof(aux));
        aux_owner = owner;
    }
    if (job >= LS_GAIN_FIND && job <= LS_GAIN_CATCH && capture_radio(job) == LS_RSEL_NONE) job = -1;
    aux.solo = job!=LS_RSEL_FM && !ls_tui_is_square();
    ls_rf_begin(&aux,area,job>=0,job==LS_RSEL_FM ? 8 : 4);
    aux_job=job;
    if (aux.enabled) {
        area.h=aux.boundary-area.y;
        if (!ls_picker_active()) ls_tui_touch_limit(aux.open ? aux.top : aux.bottom-4);
    }
    return area;
}

void ls_rf_aux_draw(tui_surface *sf,tui_rect area)
{
    if (!aux.enabled) return;
    ls_tui_touch_limit(0);
    if (ls_picker_active()) return;
    int job=aux_job;
    if (aux.depth) {
        ls_rf_gain(&aux,job);
        solo_spans(&aux);
        if (aux.solo && aux.count==2 && !strcmp(aux.keys[1].label,"AUTO")) aux.keys[1].on=!aux.gain.setting;
        if (job==LS_RSEL_FM) {
            char value[16];
            snprintf(value,sizeof(value),"%d%%",audio_volume_get());
            ls_rf_add(&aux,'V',"VOLUME",value,TUI_GREEN,false,true);
            snprintf(value,sizeof(value),"%d%%",(int)lakeshark_fm_squelch_get());
            ls_rf_add(&aux,'Q',"SQUELCH",value,TUI_CYAN,false,true);
        }
    }
    ls_rf_draw(&aux,sf,area,NULL);
}
bool ls_rf_aux_key(const void *owner, ls_tk_t key, char ch)
{
    return owner==aux_owner && ls_rf_key(&aux,key,ch,aux_action);
}
bool ls_rf_aux_touch(const void *owner, int col, int row)
{
    return owner==aux_owner && ls_rf_touch(&aux,col,row,aux_action);
}
bool ls_rf_aux_swipe(const void *owner, int row)
{
    return owner==aux_owner && aux.enabled && (aux.moving || aux.depth) && row>=aux.top;
}
