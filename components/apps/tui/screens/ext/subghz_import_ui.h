/* IMPORT: pick a folder or a .zip on the card, see what is in it, take it
   into the library. Part of scr_subghz.c; the work is subghz_import.c's, on
   the library's task. */

static int imp_sel,imp_first,imp_row_h=3;
static bool imp_free;
static ls_drag_scroll_t imp_drag;
static tui_rect imp_list;
/* What is in the source, worked out once it has been read. */
typedef struct { uint8_t id; uint32_t n; } imp_count_t;
static EXT_RAM_BSS_ATTR struct {
    bool made;
    uint32_t sends,keys,rolling,band[SGB_COUNT];
    imp_count_t proto[SGL_PROTOS];
    int protos;
} imp_sum;

static void imp_read_dir(const char *dir)
{
    if(dir!=imp_dir)snprintf(imp_dir,sizeof(imp_dir),"%s",dir);
    atomic_store(&imp_listed,0);
    imp_sel=imp_first=0;imp_free=false;
    lib_do(LJ_BROWSE);
}
static void imp_open(void)
{
    sgi_status_t st;
    lib_open();
    sgi_status(&st);
    go(PG_IMPORT);
    if(st.phase==SGI_OFF)imp_read_dir(imp_dir[0]?imp_dir:SUBGHZ_CARD);
}
static int imp_by_count(const void *a,const void *b)
{
    const imp_count_t *x=a,*y=b;
    return x->n!=y->n?x->n<y->n?1:-1:(int)x->id-(int)y->id;
}
static void imp_sum_up(void)
{
    const sgl_model_t *m=sgi_model();
    memset(&imp_sum,0,sizeof(imp_sum));
    for(int i=0;i<m->protos && i<SGL_PROTOS;i++)imp_sum.proto[i].id=(uint8_t)i;
    for(uint32_t i=0;i<m->files;i++) {
        const sgl_file_t *f=&m->file[i];
        if(!sgi_counts(f))continue;
        imp_sum.sends+=sgl_can_send(f,lib_q.range,lib_q.ranges);
        imp_sum.keys+=(f->flags&SGF_KEY)!=0;
        imp_sum.rolling+=f->why==SGW_ROLLING;
        imp_sum.band[sgl_band(f->freq_hz)]++;
        if(f->proto<SGL_PROTOS)imp_sum.proto[f->proto].n++;
    }
    qsort(imp_sum.proto,SGL_PROTOS,sizeof(imp_sum.proto[0]),imp_by_count);
    while(imp_sum.protos<SGL_PROTOS && imp_sum.proto[imp_sum.protos].n)imp_sum.protos++;
    imp_sum.made=true;
}

static void imp_start_source(const char *path,const char *into)
{
    snprintf(lib_job_path,sizeof(lib_job_path),"%s",path);
    snprintf(lib_job_into,sizeof(lib_job_into),"%s",into);
    imp_sum.made=false;
    atomic_store(&imp_listed,0);
    lib_do(LJ_OPEN);
}
static void imp_left_done(int i)
{
    if(i==0)imp_start_source(imp_left.source,imp_left.into);
    else if(i==1){sgi_forget();imp_have_left=false;}
}
static void imp_named(const char *text)
{
    char name[64];
    if(text && sgi_clean(text,strlen(text),name,sizeof(name)))sgi_into(name);
}
static void imp_stop_done(int i){if(i==0){sgi_cancel();lib_kick();}}
static int imp_rows(void){return imp_have_left+imp_entries;}
static void imp_pick(int i)
{
    if(!atomic_load(&imp_listed) || i<0 || i>=imp_rows())return;
    imp_sel=i;
    if(imp_have_left && !i--) {
        ls_picker_open("UNFINISHED IMPORT",imp_left_done);
        ls_picker_add("GO ON",NULL);ls_picker_as(LS_PICK_DO);
        ls_picker_add("FORGET IT","Its files stay");ls_picker_as(LS_PICK_ERASE);
        return;
    }
    char path[SGL_PATH];
    if(snprintf(path,sizeof(path),"%s/%s",imp_dir,imp_entry[i].name)>=(int)sizeof(path)) {
        snprintf(feedback,sizeof(feedback),"That path is too long");
        return;
    }
    if(imp_entry[i].dir)imp_read_dir(path);
    else imp_start_source(path,"");
}
/* Back to the list of what is on the card. */
static void imp_shut(void)
{
    atomic_store(&imp_listed,0);
    imp_sel=imp_first=0;imp_free=false;
    lib_do(LJ_LEAVE);
}
/* The keys of the page. */
static bool imp_action(char c)
{
    sgi_status_t st;
    sgi_status(&st);
    if(c=='b' || c=='o')return false;
    feedback[0]=0;
    if(c=='I') {
        if(st.phase==SGI_OFF && strcmp(imp_dir,SUBGHZ_CARD))imp_start_source(imp_dir,"");
        else if(st.phase==SGI_READY && st.todo)lib_do(LJ_START);
        else if(st.phase==SGI_RUNNING || st.phase==SGI_PAUSED){sgi_pause(st.phase==SGI_RUNNING);lib_kick();}
        else if(st.phase>=SGI_READY) {
            char to[SGL_PATH];
            snprintf(to,sizeof(to),"%s/%s",SAVED_ROOT,st.into);
            sgl_lock();
            const bool there=sgl_folder_at(to)!=SGL_NONE;
            sgl_unlock();
            if(st.phase!=SGI_READY)lib_do(LJ_CLOSE);
            go(PG_SAVED);
            saved_cd(there?to:"");
        }
    } else if(c=='N' && st.phase==SGI_READY)ls_keyboard_open("FOLDER NAME",st.into,48,imp_named);
    else if(c=='X' && (st.phase==SGI_RUNNING || st.phase==SGI_PAUSED)) {
        char kept[40];
        ls_picker_open("STOP THE IMPORT?",imp_stop_done);
        snprintf(kept,sizeof(kept),"%lu files stay",(unsigned long)st.done);
        ls_picker_add("STOP",kept);ls_picker_as(LS_PICK_ERASE);
        ls_picker_add("GO ON WITH IT",NULL);ls_picker_as(LS_PICK_DO);
    }
    return true;
}
/* BACK: up a folder; out of a preview to the list. An import goes on. */
static bool imp_up(void)
{
    sgi_status_t st;
    sgi_status(&st);
    if(st.phase==SGI_RUNNING || st.phase==SGI_PAUSED)return false;
    if(st.phase!=SGI_OFF){imp_shut();return true;}
    if(strcmp(imp_dir,SUBGHZ_CARD)) {
        char up[SGL_PATH];
        snprintf(up,sizeof(up),"%.*s",(int)(path_name(imp_dir)-imp_dir)-1,imp_dir);
        imp_read_dir(up);
        return true;
    }
    return false;
}

/* A bar of n cells and what it stands for. */
static void imp_bar(tui_surface *sf,tui_rect r,int y,const char *label,uint32_t part,uint32_t of,uint8_t hue)
{
    char num[16];
    const int lw=r.w>=60?18:15;
    snprintf(num,sizeof(num),"%lu",(unsigned long)part);
    const int x=r.x+lw,w=r.w-lw-8;
    tui_put_str(sf,tui_rect_make(r.x,r.y,lw-1,r.h),r.x,y,label,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    const int full=of?(int)((uint64_t)w*part/of):0;
    for(int i=0;i<w;i++) {
        const bool on=i<full || (!i && part);
        tui_put_char(sf,r,x+i,y,on?'=':'.',on?signal_ink(hue):LS_ATTR_DIM);
    }
    tui_put_str(sf,r,r.x+r.w-(int)strlen(num),y,num,signal_ink(hue));
}
/* The source, and where it goes. Returns the line under it. */
static int imp_head(tui_surface *sf,tui_rect in,const sgi_status_t *st)
{
    char line[SGL_PATH+8],size[16];
    const int x=in.x+EMBLEM_W+2;
    const tui_rect t=tui_rect_make(x,in.y,in.x+in.w-x,in.h);
    emblem_draw(sf,in,in.x,in.y,st->zip?&ZIP_ART:&FOLDER_ART);
    const int n=name_lines(sf,t,x,in.y,t.w,2,path_name(st->source),TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    lib_size(st->bytes,size,sizeof(size));
    snprintf(line,sizeof(line),"%lu signals, %lu folders",(unsigned long)st->files,(unsigned long)st->folders);
    tui_put_str(sf,t,x,in.y+n,line,signal_ink(TUI_CYAN));
    if(st->phase>=SGI_READY)snprintf(line,sizeof(line),"%s  to  SAVED/%s",size,st->into);
    else snprintf(line,sizeof(line),"%s",size);
    (void)name_lines(sf,t,x,in.y+n+1,t.w,2,line,signal_ink(TUI_YELLOW));
    return in.y+EMBLEM_H+1;
}
static void imp_progress(tui_surface *sf,tui_rect in,int y,const char *what,uint32_t at,uint32_t of,uint8_t hue)
{
    char line[64];
    snprintf(line,sizeof(line),"%lu of %lu",(unsigned long)at,(unsigned long)of);
    put_lr(sf,in,y,what,line,signal_ink(hue),TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    const int full=of?(int)((uint64_t)in.w*at/of):0;
    for(int k=1;k<3;k++)for(int i=0;i<in.w;i++)tui_put_char(sf,in,in.x+i,y+k,i<full?'#':'.',i<full?signal_ink(hue):LS_ATTR_DIM);
}
static void imp_fact(tui_surface *sf,tui_rect in,int *y,const char *label,uint32_t n,uint8_t hue)
{
    char num[16];
    if(!n || *y>=in.y+in.h)return;
    snprintf(num,sizeof(num),"%lu",(unsigned long)n);
    put_lr(sf,in,(*y)++,label,num,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(hue));
}
static void imp_heading(tui_surface *sf,tui_rect in,int *y,const char *text)
{
    if(*y>=in.y+in.h)return;
    tui_put_str(sf,in,in.x,(*y)++,text,ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
}
static void imp_bands(tui_surface *sf,tui_rect in,int *y,int rows)
{
    static const uint8_t HUE[]={TUI_GREEN,TUI_CYAN,TUI_MAGENTA,TUI_BLUE};
    uint32_t all=0;
    for(int b=SGB_315;b<SGB_COUNT;b++)all+=imp_sum.band[b];
    for(int b=SGB_315;b<SGB_COUNT && rows>0;b++)if(imp_sum.band[b]){imp_bar(sf,in,(*y)++,BAND_NAMES[b],imp_sum.band[b],all,HUE[b-1]);rows--;}
}
static void imp_protocols(tui_surface *sf,tui_rect in,int *y)
{
    const sgl_model_t *m=sgi_model();
    const uint32_t most=imp_sum.protos?imp_sum.proto[0].n:0;
    for(int i=0;i<imp_sum.protos;i++) {
        const int left=in.y+in.h-*y;
        if(left<=0)return;
        if(left==1 && i+1<imp_sum.protos) {
            uint32_t rest=0;
            char line[32];
            for(int k=i;k<imp_sum.protos;k++)rest+=imp_sum.proto[k].n;
            snprintf(line,sizeof(line),"%d more",imp_sum.protos-i);
            imp_bar(sf,in,(*y)++,line,rest,most,TUI_BLUE);
            return;
        }
        const char *name=m->proto[imp_sum.proto[i].id];
        imp_bar(sf,in,(*y)++,name[0]?name:"none",imp_sum.proto[i].n,most,
                sgk_class(name)==SGK_ROLLING?TUI_RED:!strcmp(name,"RAW")?TUI_GREEN:TUI_YELLOW);
    }
}
static void imp_numbers(tui_surface *sf,tui_rect in,int *y,const sgi_status_t *st)
{
    char label[40],a[16],b[16];
    imp_fact(sf,in,y,"Can be sent here",imp_sum.sends,TUI_GREEN);
    imp_fact(sf,in,y,"Key files",imp_sum.keys,TUI_YELLOW);
    imp_fact(sf,in,y,"Rolling code, kept to look at",imp_sum.rolling,TUI_RED);
    imp_fact(sf,in,y,"In the library already",st->known,TUI_BLUE);
    imp_fact(sf,in,y,"Twice in there",st->twice,TUI_BLUE);
    imp_fact(sf,in,y,"Other files, left out",st->others,TUI_BLUE);
    imp_fact(sf,in,y,"Unsafe path, left out",st->unsafe,TUI_RED);
    imp_fact(sf,in,y,"Locked, left out",st->locked,TUI_RED);
    imp_fact(sf,in,y,"Path too long, left out",st->deep,TUI_RED);
    if(*y<in.y+in.h && st->need) {
        lib_size(st->need,a,sizeof(a));
        lib_size(st->room,b,sizeof(b));
        snprintf(label,sizeof(label),"%s of %s",a,b);
        put_lr(sf,in,(*y)++,"Space it takes",label,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(st->need>st->room?TUI_RED:TUI_GREEN));
    } else if(*y<in.y+in.h && !st->zip && st->todo)
        put_lr(sf,in,(*y)++,"Space it takes","none, it moves",TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(TUI_GREEN));
}
static void imp_browser(tui_surface *sf,tui_rect in)
{
    const uint8_t white=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);
    char where[SGL_PATH];
    snprintf(where,sizeof(where),"SD CARD%s",imp_dir+strlen(SUBGHZ_CARD));
    name_lines(sf,in,in.x,in.y,in.w,1,where,signal_ink(TUI_YELLOW));
    imp_list=tui_rect_make(in.x,in.y+2,in.w,in.h-2);
    if(ls_tui_is_square()){imp_list.y--;imp_list.h++;}
    const int n=imp_rows();
    if(!atomic_load(&imp_listed) || !n) {
        const char *none=!atomic_load(&imp_listed)?"Reading the card":"No folder and no .zip in here";
        emblem_draw(sf,in,in.x+(in.w-EMBLEM_W)/2,in.y+4,&FOLDER_ART);
        tui_put_str(sf,in,in.x+(in.w-(int)strlen(none))/2,in.y+10,none,white);
        imp_list.h=0;
        return;
    }
    imp_row_h=list_row_height(imp_list);
    const int rows=imp_list.h/imp_row_h;
    if(n>rows && ls_drag_scroll(&imp_drag,imp_list,imp_row_h,&imp_first,n,rows))imp_free=true;
    if(!imp_free) {
        if(imp_sel<imp_first)imp_first=imp_sel;
        if(imp_sel>=imp_first+rows)imp_first=imp_sel-rows+1;
    }
    if(imp_first>n-rows)imp_first=n-rows;
    if(imp_first<0)imp_first=0;
    for(int i=0;i<rows && imp_first+i<n;i++) {
        const int k=imp_first+i,e=k-imp_have_left;
        const tui_rect r=tui_rect_make(imp_list.x,imp_list.y+i*imp_row_h,imp_list.w,3);
        char low[48];
        const emblem_t *art;
        const char *name;
        if(e<0) {
            name=path_name(imp_left.source);art=&PLACE_ART[PL_IMPORT-1];
            snprintf(low,sizeof(low),"unfinished, %lu of %lu done",(unsigned long)imp_left.done,(unsigned long)imp_left.total);
        } else {
            name=imp_entry[e].name;
            art=imp_entry[e].dir?&FOLDER_ART:&ZIP_ART;
            if(imp_entry[e].dir)snprintf(low,sizeof(low),"folder");
            else lib_size(imp_entry[e].size,low,sizeof(low));
        }
        if(k==imp_sel && !ls_tui_is_square())ls_fill_dither(sf,r,LS_DITHER_LIGHT,art->hue);
        tui_put_char(sf,r,r.x,r.y+1,k==imp_sel?'>':' ',signal_ink(TUI_CYAN));
        emblem_mini(sf,r,r.x+2,r.y,art);
        const tui_rect t=tui_rect_make(r.x+11,r.y,r.w-11,3);
        name_lines(sf,t,t.x,r.y,t.w,1,name,white);
        tui_put_str(sf,t,t.x,r.y+1,low,signal_ink(art->hue));
    }
    if(imp_left_out)snprintf(feedback,sizeof(feedback),"%d more are not shown",imp_left_out);
}
static void draw_import(tui_surface *sf,tui_rect a)
{
    sgi_status_t st;
    sgi_status(&st);
    if(atomic_load(&imp_listed)==2 && st.phase==SGI_OFF) {
        snprintf(feedback,sizeof(feedback),"The library is in there: pick another folder");
        imp_read_dir(imp_dir);
    }
    if(st.phase==SGI_READY && !imp_sum.made){lib_ranges();imp_sum_up();}
    const bool square=ls_tui_is_square(),run=st.phase==SGI_RUNNING,paused=st.phase==SGI_PAUSED;
    const bool top=!strcmp(imp_dir,SUBGHZ_CARD),over=st.phase>=SGI_DONE;
    ls_btn_t side[3],main_key={0};
    int ns=0;
    char count[24];
    static const char *const TITLE[]={"IMPORT","IMPORT / LOOKING","IMPORT / READING","IMPORT / COMPARING","IMPORT / READY",
                                      "IMPORT / AT WORK","IMPORT / PAUSED","IMPORT / DONE","IMPORT / STOPPED","IMPORT / FAILED"};
    if(st.phase==SGI_OFF){if(!top)main_key=(ls_btn_t){"IMPORT",path_name(imp_dir),'I',false,false};}
    else if(st.phase==SGI_READY) {
        side[ns++]=(ls_btn_t){"NAME",st.into,'N',false,false};
        snprintf(count,sizeof(count),"%lu FILES",(unsigned long)st.todo);
        main_key=st.todo?(ls_btn_t){"START",count,'I',false,false}:(ls_btn_t){"OPEN",st.into,'I',false,false};
    } else if(run || paused) {
        side[ns++]=(ls_btn_t){"STOP",NULL,'X',false,false};
        main_key=(ls_btn_t){paused?"GO ON":"PAUSE",NULL,'I',false,false};
    } else if(over && st.phase!=SGI_FAILED)main_key=(ls_btn_t){"OPEN",st.into,'I',false,false};
    page_keys(sf,&a,st.phase==SGI_OFF && !top?up_name(imp_dir,SUBGHZ_CARD,"CARD"):st.phase==SGI_OFF || run || paused?"SAVED":"CARD",side,ns,main_key.label?&main_key:NULL,false);
    const tui_rect body=body_of(a);
    page_body=body;
    page_box(sf,body,TITLE[st.phase],TUI_GREEN);
    tui_rect in=tui_rect_make(body.x+2,body.y+1,body.w-4,body.h-2);
    imp_list=tui_rect_make(0,0,0,0);
    if(st.phase==SGI_OFF){imp_browser(sf,in);hint_line(sf,a,feedback,LS_ATTR_DIM);return;}
    if(in.h>=24){in.y++;in.h-=2;}
    int y=imp_head(sf,in,&st);
    if(st.phase<SGI_READY) {
        if(st.phase==SGI_LISTING) {
            imp_fact(sf,in,&y,"Signals found",st.files,TUI_GREEN);
            imp_fact(sf,in,&y,"Other files, left out",st.others,TUI_BLUE);
        } else imp_progress(sf,in,y,st.phase==SGI_READING?"Files read":"Compared with the library",st.phase==SGI_READING?st.read:st.files,st.files,TUI_CYAN);
    } else if(st.phase==SGI_READY) {
        const bool two=in.w>=80;
        tui_rect left=in,right=in;
        if(two){left.w=in.w/2-2;right.x=in.x+in.w/2+1;right.w=in.w-in.w/2-1;right.y=in.y;}
        int ry=two?in.y:0;
        if(st.why[0])tui_put_str(sf,left,left.x,y++,st.why,signal_ink(TUI_RED));
        else if(!st.todo)tui_put_str(sf,left,left.x,y++,"All of it is in the library",signal_ink(TUI_GREEN));
        imp_numbers(sf,left,&y,&st);
        int *py=two?&ry:&y;
        if(!two && !square)y++;
        if(!square)imp_heading(sf,right,py,"BY FREQUENCY");
        else if(y<in.y+in.h)for(int i=0;i<in.w;i++)tui_put_char(sf,in,in.x+i,y,'-',LS_ATTR_DIM);
        if(square)y++;
        imp_bands(sf,right,py,right.y+right.h-*py);
        if(*py+2<right.y+right.h) {
            if(!square && right.h>=24)(*py)++;
            if(!square)imp_heading(sf,right,py,"BY PROTOCOL");
            imp_protocols(sf,right,py);
        }
    } else {
        if(st.todo) {
            imp_progress(sf,in,y,over?st.phase==SGI_DONE?"Done":st.phase==SGI_FAILED?"Failed":"Stopped":paused?"Paused":"Files in",st.done,st.todo,
                         st.phase==SGI_FAILED?TUI_RED:paused?TUI_YELLOW:TUI_GREEN);
            y+=4;
        }
        if(st.why[0])tui_put_str(sf,in,in.x,y++,st.why,signal_ink(TUI_RED));
        char line[48],size[16];
        if(st.ms>=1000 && st.done) {
            const uint32_t rate=(uint32_t)((uint64_t)st.done*1000u/st.ms),left=run && rate?(st.todo-st.done)/rate:0;
            snprintf(line,sizeof(line),"%lu a second",(unsigned long)rate);
            put_lr(sf,in,y++,"Speed",line,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(TUI_CYAN));
            if(left) {
                snprintf(line,sizeof(line),"%lu:%02lu",(unsigned long)(left/60),(unsigned long)(left%60));
                put_lr(sf,in,y++,"Time left",line,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(TUI_CYAN));
            } else if(over) {
                snprintf(line,sizeof(line),"%lu:%02lu",(unsigned long)(st.ms/60000),(unsigned long)(st.ms/1000%60));
                put_lr(sf,in,y++,"Time it took",line,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(TUI_CYAN));
            }
        }
        lib_size(st.done_bytes,size,sizeof(size));
        if(st.todo)put_lr(sf,in,y++,"Size",size,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),signal_ink(TUI_CYAN));
        imp_fact(sf,in,&y,"In the library before",st.known,TUI_BLUE);
        imp_fact(sf,in,&y,"Twice in there",st.twice,TUI_BLUE);
        imp_fact(sf,in,&y,"Given a number, name taken",st.renamed,TUI_YELLOW);
        imp_fact(sf,in,&y,"Could not be written",st.failed,TUI_RED);
    }
    hint_line(sf,a,feedback,LS_ATTR_DIM);
}
static bool imp_touch(int x,int y)
{
    if(imp_list.h<=0 || !tui_rect_contains(imp_list,x,y) || ls_drag_scroll_tap_is_lift(&imp_drag))return true;
    imp_pick(imp_first+(y-imp_list.y)/imp_row_h);
    return true;
}
static bool imp_key(ls_tk_t k)
{
    sgi_status_t st;
    sgi_status(&st);
    if(st.phase!=SGI_OFF){if(k!=LS_TK_ENTER)return false;(void)imp_action('I');return true;}
    if(k==LS_TK_UP){imp_free=false;if(imp_sel>0)imp_sel--;return true;}
    if(k==LS_TK_DOWN){imp_free=false;if(imp_sel+1<imp_rows())imp_sel++;return true;}
    if(k==LS_TK_ENTER){imp_pick(imp_sel);return true;}
    return false;
}
