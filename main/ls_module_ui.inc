/* Native MODULES screen. The UI alone owns buttons and navigation. */
typedef enum { B_RUN, B_SAVE, B_PIN, B_PARK, B_RESCAN, B_PREV, B_NEXT, B_BACK,
               B_CANCEL, B_CONFIRM, B_HOME, B_FILE=100 } mod_button_t;
static struct {
    struct { tui_rect r; int id; } hits[24];
    int n, focus, page, rows;
    bool park, home, refresh, outgoing;
    unsigned since;
    const char *notice;
    char ask[24];           /* the STORE sent this program here to be loaded */
} mui;

static void mod_start(mod_op_t op)
{
    if (mod_working()) return;
    mui.park=mui.home=false;
    mui.n=mui.focus=0;
    mui.notice=NULL;
    library.reviewed=false;
    if (op==M_HOME) {
        /* The updater's own job: it writes a slot and restarts. */
        library.op=op;
        mod_step(1);
        __atomic_store_n(&mod_busy,true,__ATOMIC_RELEASE);
        const start_t started=start_job(JOB_HOME);
        if (started==JOB_STARTED) return;
        __atomic_store_n(&mod_busy,false,__ATOMIC_RELEASE);
        mui.notice=started==JOB_BUSY ? "Update busy. Try again soon." : "Not enough RAM to move";
        return;
    }
    if (!ls_ota_c6_acquire()) {
        /* A reset now would roll a fresh update back: never suggest one. */
        mui.notice = __atomic_load_n(&s_trial_state,__ATOMIC_ACQUIRE)!=LS_OTA_TRIAL_VALID ?
                     "Update on trial. Rescan soon." : "Update busy. Try again soon.";
        return;
    }
    mui.outgoing=library.present;
    library.op=op;
    mui.refresh=true;
    mod_step(1);
    __atomic_store_n(&mod_busy,true,__ATOMIC_RELEASE);
    if (xTaskCreatePinnedToCoreWithCaps(mod_worker,"modules",TASK_STACK,NULL,3,NULL,
                   tskNO_AFFINITY,MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)!=pdPASS) {
        __atomic_store_n(&mod_busy,false,__ATOMIC_RELEASE);
        ls_ota_c6_release();
        mui.notice="Not enough RAM for SD task";
    }
}
static void mod_enter(void)
{
    mui.page=mui.focus=mui.n=0;
    mui.park=mui.home=false;
    (void)ls_app_asked(mui.ask,sizeof(mui.ask));
    if (!mod_working()) mod_start(M_SCAN);
}

static void mod_action(int id)
{
    if (mod_working()) return;
    mui.n=mui.focus=0;
    if (id>=B_FILE) {
        int i=id-B_FILE;
        if (i<library.count) {
            strcpy(library.file,library.names[i]);
            mod_start(M_PREVIEW);
        }
        return;
    }
    switch (id) {
    case B_RUN:
        if (ls_nvs_run(game_slot,NULL,0)==ESP_OK) {
            game_start();
            mui.notice=game_note;
        }
        break;
    case B_SAVE: mod_start(M_SAVE); break;
    case B_PIN: mod_start(library.pinned ? M_RELEASE : M_LOCK); break;
    case B_PARK: if (!library.pinned && library.present) mui.park=true; break;
    case B_RESCAN: mod_start(M_SCAN); break;
    case B_PREV: if (mui.page>0) --mui.page; break;
    case B_NEXT: if ((mui.page+1)*mui.rows<library.count) ++mui.page; break;
    case B_HOME: if (library.away) mui.home=true; break;
    case B_CANCEL: library.reviewed=mui.park=mui.home=false; break;
    case B_CONFIRM:
        if (mui.park) mod_start(M_PARK);
        else if (mui.home) mod_start(M_HOME);
        else if (library.reviewed) mod_start(M_LOAD);
        break;
    case B_BACK: ls_app_open_id("home"); break;
    }
}

static bool mod_touch(int x,int y)
{
    if (!mod_working()) for (int i=0;i<mui.n;i++)
        if (game_hit(mui.hits[i].r,x,y)) { mod_action(mui.hits[i].id); break; }
    return true;
}
static bool mod_key(ls_tk_t k,char c)
{
    (void)c;
    if (mod_working()) return true;
    if ((k==LS_TK_ESC || k==LS_TK_BACKSPACE) && (mui.park || mui.home || library.reviewed)) {
        mod_action(B_CANCEL);
        return true;
    }
    if (!mui.n) return false;
    if (k==LS_TK_ENTER) mod_action(mui.hits[mui.focus].id);
    else if (k==LS_TK_UP || k==LS_TK_LEFT) mui.focus=(mui.focus+mui.n-1)%mui.n;
    else if (k==LS_TK_DOWN || k==LS_TK_RIGHT) mui.focus=(mui.focus+1)%mui.n;
    else return false;
    return true;
}
#include "tui/ls_tui_ui.h"
#define MC_TITLE ls_ink(LS_INK_ACCENT,TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK))
#define MC_BODY ls_ink(LS_INK_TEXT,TUI_ATTR(TUI_WHITE,TUI_BLACK))
#define MC_WARN ls_ink(LS_INK_WARN,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK))
#define MC_EDGE ls_ink(LS_INK_RULE,TUI_ATTR(TUI_CYAN,TUI_BLACK))
#define MC_LIT ls_ink(LS_INK_STRONG,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK))

/* The clock is independent of paint speed. Art never covers tap targets. */
static void mod_water(tui_surface *sf,tui_rect r,unsigned tick)
{
    if (r.h<4 || r.w<22) return;
    int floor=r.y+r.h-1;
    for (int i=0;i<r.w;i++) {
        int k=(i*7+i*i*3)%31;
        tui_put_char(sf,r,r.x+i,floor,".:,._-:..."[k%10],MC_EDGE);
        if (k<4) {
            int sway=((tick/6+i)%8)<4 ? 1 : -1;
            tui_put_char(sf,r,r.x+i,floor-1,'|',MC_EDGE);
            tui_put_char(sf,r,r.x+i,floor-2,sway>0?'/':'\\',MC_EDGE);
            if (r.h>7) tui_put_char(sf,r,r.x+i+sway,floor-3,sway>0?'(':')',MC_EDGE);
        }
    }
    for (int i=0;i<r.w*r.h/58;i++) {
        int rise=(tick/(3+i%4)+i*11u)%(r.h-1);
        int x=r.x+(13*i+7*i*i+(rise/3)%3)%r.w;
        tui_put_char(sf,r,x,floor-1-rise,i%5==0 ? 'o':'.',i%4 ? LS_ATTR_FAINT : MC_EDGE);
    }
    if (r.h>=10) {
        int x=r.x+r.w-(int)((tick/2)%(r.w+19));
        for (int j=0;j<3;j++)
            tui_put_str(sf,r,x+j*6,floor-4-(j%2)*2,(tick/5+j)%2 ? "<><" : "<>-",MC_EDGE);
    }
    /* Dorsal fin, gills, belly and a hinged tail. Swim back mirrored. */
    static const char *body[]={
        "           /|",
        "     _____/ |___",
        "  __/  o   )))  '---.__",
        " <____    ___    ___.--",
        "      '--'   \\_\\'"
    };
    if (r.h<7) return;
    int span=r.w+29;
    unsigned phase=(tick/2)%(2*span);
    bool right=phase>=(unsigned)span;
    int nose=(int)(phase%span);
    int y=r.y+(r.h-6)/3+(int)((tick/19)%3==1);
    for (int j=0;j<5;j++) {
        const char *tail=(tick/4)%4==0 ? (j==2?"\\":j==3?"/":"") :
            (j==1?"  /|":j==2?"-' |":j==3?"-. |":j==4?"  \\|":"");
        for (int i=0;i<27;i++) {
            if (i>=(int)strlen(body[j]) && i<23) continue;
            if (i>=23 && i-23>=(int)strlen(tail)) break;
            char c=i>=23 ? tail[i-23] : body[j][i];
            if (c==' ') continue;
            if (right) {
                if (c=='<') c='>';
                else if (c==')') c='(';
                else if (c=='/' || c=='\\') c=c=='/'?'\\':'/';
            }
            tui_put_char(sf,r,r.x+(right?nose-i:r.w-1-nose+i),y+j,c,
                         c=='o' ? MC_WARN : j>2 ? MC_EDGE : MC_TITLE);
        }
    }
}

/* A live SD-to-flash link. Arrows reverse while archiving the outgoing
 * image. The meter is driven by the writer, never by the animation clock. */
static void mod_link(tui_surface *sf,tui_rect r,unsigned tick,bool saving,bool self)
{
    int x=r.x,y=r.y,end=x+r.w-9,from=x+(self?9:8);
    const char *sd[]={"  _____ "," / ||| |","|  SD  |","|______|"};
    const char *chip[]={"  |||||  "," +-----+ ","=| P4  |="," +-----+ ","  |||||  "};
    for (int j=0;j<5;j++) {
        if (self) tui_put_str(sf,r,x,y+j,chip[j],MC_TITLE);
        else if (j<4) tui_put_str(sf,r,x,y+j,sd[j],MC_TITLE);
        tui_put_str(sf,r,end,y+j,chip[j],MC_TITLE);
    }
    for (int i=from;i<end;i++) {
        unsigned k=(tick+(saving ? i-x : end-i))%11;
        tui_put_char(sf,r,i,y+2,k<2 ? (saving?'<':'>') : k<4 ? '=' : '.',
                     k<2 ? MC_WARN : k<4 ? MC_TITLE : MC_EDGE);
    }
}

static void mod_button(tui_surface *sf,tui_rect r,const char *label,int id)
{
    int i=mui.n;
    if (i>=24) return;
    mui.hits[i].r=r;
    mui.hits[i].id=id;
    mui.n++;
    bool on=i==mui.focus,file=id>=B_FILE;
    int len=(int)strlen(label),y=r.y+r.h/2;
    uint8_t edge=on?MC_TITLE:id==B_CONFIRM?MC_WARN:MC_EDGE;
    uint8_t text=on?ls_ink(LS_INK_SELECT,TUI_ATTR(TUI_BLACK,TUI_CYAN|TUI_BRIGHT)):
                 id==B_CONFIRM?MC_WARN:MC_LIT;
    if (!file || on) ls_fill_dither(sf,r,on?LS_DITHER_MEDIUM:LS_DITHER_LIGHT,TUI_CYAN);
    tui_box(sf,r,NULL,edge);
    if (file) {
        tui_put_str(sf,r,r.x+2,y,on?">>":"[]",edge);
        tui_put_char(sf,r,r.x+r.w-3,y,'>',edge);
    }
    int pos=r.x+(file?5:(r.w-len)/2);
    if (!file && len+4<=r.w) tui_hline(sf,r,pos-1,y,len+2,' ',text);
    tui_put_str(sf,r,pos,y,label,text);
}

static void mod_slot(tui_surface *sf,tui_rect r,bool loaded,unsigned tick)
{
    int x=r.x,y=r.y,w=r.w;
    tui_box(sf,r,"SLOT 2",MC_EDGE);
    tui_put_str(sf,r,x+3,y+2,loaded?guest_title:library.spare?"SPARE LAKESHARK":
                library.ready?"EMPTY":library.away?"LAKESHARK":"RESERVED",MC_LIT);
    if (!loaded && library.away) {
        tui_put_str(sf,r,x+w-13,y+2,"RUNS HERE",MC_WARN);
        mod_button(sf,tui_rect_make(x+1,y+4,w-2,3),"MOVE TO SLOT 1",B_HOME);
        return;
    }
    if (!loaded) {
        tui_put_str(sf,r,x+3,y+4,library.ready ? "Pick a module from SD." :
                    library.held ? library.held : "Needs a confirmed Home slot.",MC_BODY);
        return;
    }
    bool pin=library.pinned;
    int latch=x+w-13;
    unsigned age=tick-mui.since;
    int shift=age<10 ? (10-age)/3 : 0;
    tui_put_str(sf,r,latch+(pin?-shift:shift),y+1,pin?" __":"  __",MC_WARN);
    tui_put_str(sf,r,latch+(pin?-shift:shift),y+2,pin?"|  |":" |  ",MC_WARN);
    tui_put_str(sf,r,latch,y+3,"[##]",MC_WARN);
    tui_put_str(sf,r,latch+5,y+2,pin?"PINNED":"FREE",MC_WARN);
    int n=pin?3:4;
    for (int i=0;i<n;i++) {
        const char *b=i==0 ? "OPEN" : i==1 ? "SAVE" : i==2 ? (pin ? "UNPIN" : "PIN") : "PARK";
        mod_button(sf,tui_rect_make(x+1+i*(w-2)/n,y+4,(i+1)*(w-2)/n-i*(w-2)/n,3),b,i);
    }
}

static void mod_draw(tui_surface *sf,tui_rect a)
{
    mui.n=0;
    tui_fill(sf,a,' ',MC_BODY);
    if (a.h<22 || a.w<38) {
        tui_put_str(sf,a,a.x+1,a.y+1,"Open MODULES full screen",MC_WARN);
        return;
    }
    unsigned tick=(unsigned)(esp_timer_get_time()/85000);
    int w=a.w>62?58:a.w-4, x=a.x+(a.w-w)/2, y=a.y+1;
    char line[128];
    if (mod_working()) {
        const char *job[]={"Reading SD","Saving to SD","Checking module","Installing module",
                           "Pinning","Unpinning","Parking on SD","Copying LakeShark to slot 1"};
        unsigned p=__atomic_load_n(&mod_progress,__ATOMIC_RELAXED);
        y+=a.h/2-7;
        bool out=library.op==M_SAVE || library.op==M_PARK ||
            (library.op==M_LOAD && mui.outgoing && p<25);
        tui_box(sf,tui_rect_make(x-1,y-1,w+2,14),"MODULES",MC_EDGE);
        const bool self=library.op==M_HOME;
        mod_link(sf,tui_rect_make(x+2,y+1,w-4,5),tick,out,self);
        tui_put_str(sf,a,x+2,y+7,out?"Verifying SD backup":job[library.op],MC_LIT);
        int n=w-6;
        tui_put_char(sf,a,x+2,y+9,'[',MC_TITLE);
        tui_put_char(sf,a,x+w-3,y+9,']',MC_TITLE);
        bool writing=library.op==M_LOAD && p>=35;
        for (int i=0;i<n;i++) {
            bool lit=self ? (unsigned)i<p*n/100 : writing ? (unsigned)i<(p-35)*n/60 :
                out ? (unsigned)i<(p ? p-1 : 0)*n/23 : ((unsigned)i+tick)%9<3;
            tui_put_char(sf,a,x+3+i,y+9,lit?'#':'.',lit?MC_TITLE:MC_EDGE);
        }
        tui_put_str(sf,a,x+2,y+11,self ? "Keep power connected" : "Keep SD and power connected",MC_BODY);
        return;
    }
    if (mui.refresh) {
        mui.refresh=false;
        mui.since=tick;
        if (library.present) ls_nvs_run(game_slot,NULL,0);
        else if (library.ready) strcpy(guest_title,"SLOT 2");
        if (mui.ask[0]) {
            /* Card files of a store program are "<id>-<version>.bin". */
            const size_t len=strlen(mui.ask);
            int at=library.count-1;
            while (at>=0 && (strncmp(library.names[at],mui.ask,len) || library.names[at][len]!='-' ||
                             library.names[at][len+1]<'0' || library.names[at][len+1]>'9')) --at;
            mui.ask[0]=0;
            if (at>=0) { mod_action(B_FILE+at); return; }
        }
    }
    if (mui.park || mui.home || library.reviewed) {
        int half=(w-1)/2;
        y+=(a.h-18)/2;
        tui_box(sf,tui_rect_make(x-1,y-1,w+2,18),mui.home ? "MOVE LAKESHARK" : mui.park ? "PARK RESIDENT" : "REVIEW MODULE",MC_TITLE);
        if (mui.home) {
            tui_put_str(sf,a,x+1,y+2,"SLOT 2  ->  SLOT 1",MC_WARN);
            tui_put_str(sf,a,x+1,y+4,"LakeShark copies itself.",MC_BODY);
            tui_put_str(sf,a,x+1,y+6,"The board restarts once.",MC_BODY);
            tui_put_str(sf,a,x+1,y+9,"Slot 2 then takes a module.",MC_TITLE);
        } else if (mui.park) {
            tui_put_str(sf,a,x+1,y+2,guest_title,MC_WARN);
            const bool broken=guest_broken(&library.resident);
            tui_put_str(sf,a,x+1,y+4,broken ? "It fails its check: no copy." : "Save and verify a copy on SD.",broken ? MC_WARN : MC_BODY);
            tui_put_str(sf,a,x+1,y+6,broken ? "It is erased from slot 2." : "Then free slot 2 for updates.",MC_BODY);
            tui_put_str(sf,a,x+1,y+9,"Home and SD saves stay intact.",MC_TITLE);
        } else {
            tui_put_str(sf,a,x+1,y+2,library.preview.project,MC_LIT);
            snprintf(line,sizeof(line),"Build  %.24s",library.preview.version);
            tui_put_str(sf,a,x+1,y+3,line,MC_BODY);
            snprintf(line,sizeof(line),"%lu KiB   SHA %.12s",(unsigned long)(library.preview.len+1023)/1024,library.preview.id);
            tui_put_str(sf,a,x+1,y+4,line,MC_TITLE);
            tui_put_str(sf,a,x+1,y+6,"Full access to your board.",MC_WARN);
            tui_put_str(sf,a,x+1,y+7,"Only load trusted firmware.",MC_WARN);
            tui_put_str(sf,a,x+1,y+9,!library.ready ? "System slot reserved" :
                library.present && library.pinned ? "Unpin the resident first." :
                library.present ? "Saves current module to SD." :
                library.spare ? "Replaces the spare LakeShark." : "Installs into empty slot 2.",MC_BODY);
        }
        mod_button(sf,tui_rect_make(x,y+12,half,3),"CANCEL",B_CANCEL);
        if (mui.home || (library.ready && (!library.present || !library.pinned)))
            mod_button(sf,tui_rect_make(x+half+1,y+12,w-half-1,3),mui.home ? "MOVE" : mui.park ? "PARK" : "LOAD + PIN",B_CONFIRM);
        mod_water(sf,tui_rect_make(x,y+18,w,a.y+a.h-y-19),tick);
        return;
    }
    bool loaded=library.ready && library.present, wide=a.w>=88;
    x=a.x+2; w=a.w-4;
    int left=wide?w*2/5:w,bottom=a.y+a.h-4;
    mod_slot(sf,tui_rect_make(x,y,left,8),loaded,tick);
    if (wide) {
        mod_water(sf,tui_rect_make(x+1,y+9,left-2,bottom-y-12),tick);
        x+=left+2; w-=left+2;
    } else y+=9;
    int rows=(bottom-y-4)/3;
    if (rows<1) rows=1;
    if (rows>15) rows=15;
    mui.rows=rows;
    int pages=library.count? (library.count+rows-1)/rows:1;
    if (mui.page>=pages) mui.page=pages-1;
    tui_hline(sf,a,x,y,w,'-',MC_EDGE);
    tui_put_str(sf,a,x,y,"[ SD /modules ]",MC_TITLE);
    snprintf(line,sizeof(line)," %d/%d ",mui.page+1,pages);
    tui_put_str(sf,a,x+w-(int)strlen(line),y,line,MC_BODY);
    y+=2;
    if (!library.count) {
        tui_put_str(sf,a,x+1,y+1,!library.card?"No SD card mounted":loaded?"SAVE creates a verified copy.":"Add trusted .bin files here.",MC_BODY);
        y+=3;
    }
    for (int i=0; i<rows && i+mui.page*rows<library.count; ++i) {
        int j=i+mui.page*rows;
        const char *name=library.names[j];
        if ((int)strlen(name)>w-9)
            snprintf(line,sizeof(line),"%.*s...%.16s",w-28,name,name+strlen(name)-16);
        else snprintf(line,sizeof(line),"%s",name);
        mod_button(sf,tui_rect_make(x,y,w,3),line,B_FILE+j);
        y+=3;
    }
    if (!wide) mod_water(sf,tui_rect_make(x+1,y+1,w-2,bottom-y-5),tick);
    const char *note=mui.notice ? mui.notice : library.note;
    if (library.away && note && !strcmp(note,"Reserved for system recovery")) note=NULL;
    if (!note) note=library.away ? "Slot 1 frees slot 2 for modules." : library.full ? "Showing first 64 modules" :
        loaded && library.pinned ? "Unpin to swap or park." :
        loaded ? "Park frees slot 2 for OTA." : "Tap a file to verify it.";
    x=a.x+2; w=a.w-4;
    tui_put_str(sf,a,x,bottom-2,note,MC_TITLE);
    int q=wide?16:w/4;
    mod_button(sf,tui_rect_make(x,bottom,q,3),"BACK",B_BACK);
    if (mui.page>0) mod_button(sf,tui_rect_make(x+q,bottom,q,3),"PREV",B_PREV);
    if (mui.page+1<pages) mod_button(sf,tui_rect_make(x+w-2*q,bottom,q,3),"NEXT",B_NEXT);
    mod_button(sf,tui_rect_make(x+w-q,bottom,q,3),"RESCAN",B_RESCAN);
    if (mui.focus>=mui.n) mui.focus=0;
}

static void mod_register(void)
{
    static const ls_app_doc_t doc={
        .purpose="Save, pin and swap trusted native firmware on SD.",
        .records=LS_APP_RECORDS_AUTOMATIC,
        .record_note="Verified module copies are kept in /modules.",
        .gps=LS_APP_GPS_UNUSED
    };
    static const ls_tui_screen_t screen={
        .name="MODULES",.hint="ENTER  select   BACK  close",.enter=mod_enter,
        .draw=mod_draw,.touch=mod_touch,.key=mod_key
    };
    const ls_app_t app={.id="modules",.name="MODULES",.sub="SD library",
        .hue=TUI_CYAN,.cat=LS_APP_EXTRA,.icon=LS_ICON_FILES,.screen=&screen,.doc=&doc};
    int rc=ls_app_register(&app);
    if (rc<0) ESP_LOGW(TAG,"Modules: %s",ls_app_register_why(rc));
}
