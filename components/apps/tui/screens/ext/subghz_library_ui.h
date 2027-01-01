/* SAVED as it is drawn and touched: the library as tiles or as rows, the
   search, the order, the filter, and IMPORT. Part of scr_subghz.c; what it
   lists is worked out in subghz_library.h. */

static bool word_in(const char *name,const char *word,size_t n)
{
    for(const char *p=name;*p;p++) {
        if(strncasecmp(p,word,n))continue;
        /* A short word is one of its own: no car in a card. */
        if(n>4)return true;
        const char a=p>name?p[-1]:0,b=p[n];
        if(!((a|32)>='a' && (a|32)<='z') && (!((b|32)>='a' && (b|32)<='z') || ((b|32)=='s' && !((p[n+1]|32)>='a' && (p[n+1]|32)<='z'))))return true;
    }
    return false;
}
static const emblem_t *emblem_of(const char *name)
{
    for(unsigned i=0;i<sizeof(EMBLEM)/sizeof(EMBLEM[0]);i++)
        for(const char *w=EMBLEM[i].words;*w;) {
            const size_t n=strcspn(w," ");
            if(word_in(name,w,n))return &EMBLEM[i];
            w+=n;
            while(*w==' ')w++;
        }
    return &FOLDER_ART;
}

/* ------------------------------------------------------------ words */

/* Why a file cannot be sent, in a few words; NULL when it can. */
static const char *lib_reason(const sgl_file_t *f)
{
    static const char *const WHY[SGW_COUNT]={"","ROLLING CODE","no timings","bad key","too many edges","too short",
                                             "over 10 s","damaged","other preset","no frequency",""};
    if(!(f->flags&SGF_FACTS))return NULL;
    if(f->why)return WHY[f->why<SGW_COUNT?f->why:0];
    return sgl_can_send(f,lib_q.range,lib_q.ranges)?NULL:f->mod==SGM_IQ?"needs LR2021":"out of band";
}
static const char *lib_why(int id)
{
    sgl_lock();
    const char *why=id>=0 && id<(int)sgl_model()->files?lib_reason(&sgl_model()->file[id]):NULL;
    sgl_unlock();
    return why;
}
static void lib_size(uint64_t b,char *out,size_t n)
{
    if(b<1024u)snprintf(out,n,"%lu B",(unsigned long)b);
    else if(b<10u*1024u)snprintf(out,n,"%.1f KB",b/1024.);
    else if(b<1024u*1024u)snprintf(out,n,"%lu KB",(unsigned long)(b/1024u));
    else if(b<10u*1024u*1024u)snprintf(out,n,"%.1f MB",b/1048576.);
    else if(b<1024ull*1024u*1024u)snprintf(out,n,"%lu MB",(unsigned long)(b/1048576u));
    else snprintf(out,n,"%.1f GB",b/1073741824.);
}
/* A library file in RECORD RAW's terms, so both lists say the same of it. */
static void lib_as_saved(const sgl_file_t *f,saved_file_t *out)
{
    static const char *const MOD[]={"","OOK","FSK","",""};
    const sgl_model_t *m=sgl_model();
    out->path[0]=0;
    snprintf(out->name,sizeof(out->name),"%.47s",m->names+f->name);
    out->size=f->size;out->mtime=(long)sgl_when(f);
    out->freq_hz=f->freq_hz;out->hdr=true;
    snprintf(out->mod,sizeof(out->mod),"%s",MOD[f->mod<5?f->mod:0]);
    snprintf(out->proto,sizeof(out->proto),"%s",f->mod==SGM_IQ?"LR2021_IQ":f->flags&SGF_FACTS?m->proto[f->proto]:"");
}
/* "Princeton 24 bit", or nothing for a recording. */
static void lib_key_text(const sgl_file_t *f,char *out,size_t n)
{
    out[0]=0;
    if(!(f->flags&SGF_KEY) || !(f->flags&SGF_FACTS))return;
    const char *p=sgl_model()->proto[f->proto];
    if(f->edges)snprintf(out,n,"%.23s %u bit",p,f->edges);
    else snprintf(out,n,"%.23s",p);
}
static const char *const SORT_NAME[SGS_COUNT]={"NEWEST","OLDEST","NAME","FREQUENCY","PROTOCOL","SIZE"};
static const char *const BAND_NAMES[SGB_COUNT]={"ANY","315 MHz","433 MHz","868/915 MHz","OTHER"};
static const char *const KIND_NAMES[]={"ANY","RAW","KEY"};

/* ------------------------------------------------------------ search, order, filter */

static EXT_RAM_BSS_ATTR char search_was[40];
static bool search_open;
static void search_done(const char *text)
{
    search_open=false;
    snprintf(lib_q.text,sizeof(lib_q.text),"%.39s",text?text:search_was);
    lib_go();
}
static void search_start(void)
{
    snprintf(search_was,sizeof(search_was),"%s",lib_q.text);
    search_open=true;
    ls_keyboard_open("SEARCH",lib_q.text,39,search_done);
}
/* What is typed is looked for while it is typed. */
static void search_follow(void)
{
    if(!search_open)return;
    if(!ls_keyboard_active()){search_open=false;return;}
    const char *t=ls_keyboard_text();
    if(t && strcmp(t,lib_q.text)){snprintf(lib_q.text,sizeof(lib_q.text),"%.39s",t);lib_go();}
}
static void sort_done(int i)
{
    if(i<0 || i>=SGS_COUNT)return;
    lib_q.sort=(uint8_t)i;
    expert_save();
    lib_go();
}
static void sort_open(void)
{
    static const char *const HOW[SGS_COUNT]={NULL,NULL,"A to Z","Low first","By kind","Big first"};
    ls_picker_open("ORDER",sort_done);
    for(int i=0;i<SGS_COUNT;i++)ls_picker_add(SORT_NAME[i],HOW[i]);
    ls_picker_select(lib_q.sort);
}
#define FILTER_PROTOS 46
static EXT_RAM_BSS_ATTR const char *proto_name[FILTER_PROTOS+1];
static EXT_RAM_BSS_ATTR char proto_text[FILTER_PROTOS][24];
static EXT_RAM_BSS_ATTR uint8_t proto_id[FILTER_PROTOS+1];
static int proto_n;
static int f_get(const ls_opt_t *o)
{
    if(o->arg==0)return lib_q.band;
    if(o->arg==1)return lib_q.kind;
    if(o->arg==3)return lib_q.sendable;
    for(int i=0;i<proto_n;i++)if(proto_id[i]==lib_q.proto)return i;
    return 0;
}
static void f_set(const ls_opt_t *o,int v)
{
    if(o->arg==0)lib_q.band=(uint8_t)v;
    else if(o->arg==1)lib_q.kind=(uint8_t)v;
    else if(o->arg==3)lib_q.sendable=v!=0;
    else lib_q.proto=v>=0 && v<proto_n?proto_id[v]:0;
    lib_go();
}
static void f_clear(const ls_opt_t *o)
{
    (void)o;
    lib_q.band=lib_q.kind=lib_q.proto=0;lib_q.sendable=false;
    lib_go();
}
static EXT_RAM_BSS_ATTR ls_opt_t filter_opt[6];
static ls_opt_ctx_t filter_ctx={.name="FILTER",.job=-1,.radio=LS_RSEL_NONE};
static void filter_open(void)
{
    /* The protocols that are there, by name. */
    static EXT_RAM_BSS_ATTR uint16_t has[SGL_PROTOS];
    memset(has,0,sizeof(has));
    proto_n=1;proto_name[0]="ANY";proto_id[0]=0;
    sgl_lock();
    const sgl_model_t *m=sgl_model();
    for(uint32_t i=0;i<m->files;i++)if(!(m->file[i].flags&SGF_DEAD) && m->file[i].flags&SGF_FACTS && has[m->file[i].proto]<60000)has[m->file[i].proto]++;
    for(int k=0;k<FILTER_PROTOS;k++) {
        int best=0;
        for(int i=1;i<m->protos;i++)if(has[i] && (!best || strcasecmp(m->proto[i],m->proto[best])<0))best=i;
        if(!best)break;
        has[best]=0;
        snprintf(proto_text[k],sizeof(proto_text[0]),"%s",m->proto[best]);
        proto_name[proto_n]=proto_text[k];proto_id[proto_n++]=(uint8_t)best;
    }
    sgl_unlock();
    int n=0;
    filter_opt[n++]=(ls_opt_t){.label="Band",.kind=LS_OPT_CYCLE,.names=BAND_NAMES,.n=SGB_COUNT,.get=f_get,.set=f_set,.arg=0};
    filter_opt[n++]=(ls_opt_t){.label="Kind",.kind=LS_OPT_CYCLE,.names=KIND_NAMES,.n=3,.get=f_get,.set=f_set,.arg=1};
    filter_opt[n++]=(ls_opt_t){.label="Protocol",.kind=LS_OPT_CYCLE,.names=proto_name,.n=proto_n,.get=f_get,.set=f_set,.arg=2};
    filter_opt[n++]=(ls_opt_t){.label="Sendable",.kind=LS_OPT_TOGGLE,.get=f_get,.set=f_set,.arg=3};
    filter_opt[n++]=(ls_opt_t){.label="Clear",.kind=LS_OPT_ACTION,.act=f_clear,.mark=LS_OPT_ERASES};
    filter_ctx.opt=filter_opt;filter_ctx.n=n;
    ls_opt_open(&filter_ctx);
}
static bool lib_all_marked(void)
{
    for(int i=lib_v.folders;i<lib_v.n;i++)if(!lib_marked(lib_v.id[i]))return false;
    return lib_v.n>lib_v.folders;
}

/* ------------------------------------------------------------ the page */

/* The page is lines: a capture, a few tiles side by side, a row. What the
   finger carries is the line at the top. */
typedef struct { const char *head; int first,n,cols,h; bool tile; } lib_part_t;
static lib_part_t lib_part[3];
static int lib_parts,lib_lines;
static void lib_lay(tui_rect l,int row_h)
{
    lib_parts=lib_lines=0;
    const bool tiles=lib_tiles && l.h>=9,square=ls_tui_is_square(),wide=!square && l.h<30;      /* the emblem beside the name */
    const int across=l.w>=100?2:1,mid=lib_places_n+lib_v.folders,files=lib_v.n-lib_v.folders;
    if(lib_caps)lib_part[lib_parts++]=(lib_part_t){lib_place?NULL:ls_tui_is_square()?"CAUGHT":"CAUGHT - this boot and the archive",0,lib_caps,across,row_h,false};
    if(mid)lib_part[lib_parts++]=(lib_part_t){lib_caps?"LIBRARY":NULL,lib_caps,mid,tiles?l.w/(wide?23:square?20:16):across,tiles?wide?7:square?8:10:row_h,tiles};
    if(files)lib_part[lib_parts++]=(lib_part_t){lib_flat || !(lib_caps || mid)?NULL:saved_dir[0]?"SIGNALS":"FILES ON THE CARD",saved_base()+lib_v.folders,files,
                                              tiles?l.w/(square?20:23):across,tiles?7:row_h,tiles};
    for(int i=0;i<lib_parts;i++)lib_lines+=(lib_part[i].n+lib_part[i].cols-1)/lib_part[i].cols;
}
/* Line `line`: its part, its first item and its height; the heading above it counts. */
static const lib_part_t *lib_line(int line,int *item,int *h)
{
    for(int i=0;i<lib_parts;i++) {
        const lib_part_t *p=&lib_part[i];
        const int n=(p->n+p->cols-1)/p->cols;
        if(line<n){*item=p->first+line*p->cols;*h=p->h+(!line && p->head);return p;}
        line-=n;
    }
    return NULL;
}
static int lib_line_of(int item)
{
    int line=0;
    for(int i=0;i<lib_parts;i++) {
        const lib_part_t *p=&lib_part[i];
        if(item<p->first+p->n)return line+(item-p->first)/p->cols;
        line+=(p->n+p->cols-1)/p->cols;
    }
    return line;
}
/* The first line that still leaves the page full. */
static int lib_last_top(int room)
{
    int line=lib_lines,item,h;
    while(line>0 && lib_line(line-1,&item,&h) && h<=room){room-=h;line--;}
    return line;
}
static tui_rect lib_slot(const lib_part_t *p,int y,int c)
{
    return tui_rect_make(saved_list.x+c*saved_list.w/p->cols,y,(c+1)*saved_list.w/p->cols-c*saved_list.w/p->cols,p->h);
}

static void corner_key(tui_surface *sf,tui_rect r,int i,int kind,int at)
{
    const bool mark=saved_marking && kind==IT_FILE,on=mark && lib_marked((uint16_t)at);
    if(kind==IT_PLACE || (saved_marking && !mark))return;
    ls_key_paint(sf,tui_rect_make(r.x+r.w-5,r.y,5,3),mark?on?"[x]":"[ ]":"...",NULL,on?TUI_GREEN:kind==IT_FOLDER?TUI_YELLOW:TUI_CYAN,on,"widget",0);
    (void)i;
}
/* A name on up to `rows` lines of `w`, broken where its words end. Returns the lines. */
static int name_lines(tui_surface *sf,tui_rect r,int x,int y,int w,int rows,const char *name,uint8_t attr)
{
    int used=0;
    while(*name && used<rows) {
        int n=(int)strlen(name);
        if(n>w) {
            n=w;
            if(used+1<rows)for(int k=w;k>w/4;k--)if(strchr(" _-",name[k-1])){n=k;break;}
        }
        char line[64];
        snprintf(line,sizeof(line),"%.*s",n,name);
        if(used+1==rows && name[n] && n>1)line[n-1]='~';
        tui_put_str(sf,r,x,y+used,line,attr);
        name+=n;used++;
    }
    return used;
}
/* What a place holds. */
static void place_text(int place,char *out,size_t n,bool brief)
{
    sgl_status_t st;
    sgi_status_t im;
    sgl_status(&st);
    const int c=place==PL_CAUGHT?s.count:place==PL_FAVOURITE?lib_favourites:place==PL_RECENT?lib_sent:(int)st.files;
    if(place==PL_IMPORT) {
        sgi_status(&im);
        if(im.phase==SGI_RUNNING || im.phase==SGI_PAUSED)snprintf(out,n,"%lu/%lu",(unsigned long)im.done,(unsigned long)im.todo);
        else snprintf(out,n,brief?"folder, .zip":"a folder or a .zip");
    } else if(brief)snprintf(out,n,"%d",c);
    else snprintf(out,n,c==1?"1 signal":"%d signals",c);
}
/* A name, on a ground of its colour where the cursor is. */
static uint8_t name_ink(uint8_t hue,bool picked)
{
    return picked && !ls_tui_is_square()?TUI_ATTR(TUI_BLACK,hue):TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);
}
static void tile_draw(tui_surface *sf,tui_rect r,int kind,int at,bool picked,int i)
{
    const emblem_t *e=&FOLDER_ART;
    char name[SGL_NAME],count[40];
    if(kind==IT_PLACE) {
        e=&PLACE_ART[at-1];
        snprintf(name,sizeof(name),"%s",e->words);
        place_text(at,count,sizeof(count),at==PL_IMPORT);
    } else {
        const sgl_model_t *m=sgl_model();
        const sgl_folder_t *f=&m->folder[at];
        snprintf(name,sizeof(name),"%s",m->names+f->name);
        e=emblem_of(name);
        snprintf(count,sizeof(count),f->total==1?"%d signal":"%d signals",f->total);
    }
    r.w--;
    ls_panel_box(sf,r,NULL,picked?e->hue|TUI_BRIGHT:e->hue);
    emblem_draw(sf,r,r.x+2,r.y+1,e);
    /* Upright the name is under the emblem; on a low page beside it. */
    const bool beside=r.h==7;
    const int x=r.x+1+(beside?EMBLEM_W+2:0),y=r.y+(beside?3:6);
    const tui_rect in=tui_rect_make(x,y,r.x+r.w-1-x,r.h);
    name_lines(sf,in,x,y,in.w,r.h==8?1:2,name,name_ink(e->hue,picked));
    if((int)strlen(count)>in.w)count[strcspn(count," ")]=0;
    if(r.h==8) {                        /* no row left for it but the frame */
        const size_t n=strlen(count);
        memmove(count+1,count,n+1);count[0]=' ';count[n+1]=' ';count[n+2]=0;
        tui_put_str(sf,r,r.x+r.w-4-(int)n,r.y+7,count,signal_ink(e->hue));
    } else tui_put_str(sf,in,x,y+2,count,signal_ink(e->hue));
    corner_key(sf,r,i,kind,at);
}
static uint8_t mod_hue(const sgl_file_t *f){return f->mod==SGM_OOK?TUI_GREEN:f->mod==SGM_FSK?TUI_MAGENTA:TUI_BLUE;}
static void file_tile(tui_surface *sf,tui_rect r,int at,bool picked,int i)
{
    const sgl_model_t *m=sgl_model();
    const sgl_file_t *f=&m->file[at];
    const uint8_t hue=mod_hue(f);
    static EXT_RAM_BSS_ATTR saved_file_t v;
    char stem[SGL_NAME],key[40],line[48],size[16];
    lib_as_saved(f,&v);
    path_stem(m->names+f->name,stem,sizeof(stem));
    r.w--;
    ls_panel_box(sf,r,NULL,picked?hue|TUI_BRIGHT:hue);
    const tui_rect in=tui_rect_make(r.x+1,r.y+1,r.w-2,r.h-2);
    name_lines(sf,in,in.x,in.y,in.w-4,2,stem,name_ink(hue,picked));
    if(f->flags&SGF_FAV)tui_put_str(sf,r,r.x+1,r.y," * ",signal_ink(TUI_YELLOW));
    if(f->flags&SGF_FACTS && f->freq_hz)snprintf(line,sizeof(line),"%.3f MHz",f->freq_hz/1e6);
    else snprintf(line,sizeof(line),f->flags&SGF_FACTS?"no frequency":"...");
    put_lr(sf,in,in.y+2,line,v.mod[0]?!strcmp(v.mod,"FSK")?"2-FSK":v.mod:f->mod==SGM_IQ?"I/Q":NULL,signal_ink(TUI_CYAN),signal_ink(hue));
    lib_key_text(f,key,sizeof(key));
    const char *why=lib_reason(f);
    tui_put_str(sf,in,in.x,in.y+3,key[0]?key:"",signal_ink(TUI_YELLOW));
    lib_size(f->size,size,sizeof(size));
    if(why)tui_put_str(sf,in,in.x,in.y+4,why,signal_ink(TUI_RED));
    else {
        saved_date(&v,line,sizeof(line));
        char *clock=strchr(line,' ');
        if(clock && (clock=strchr(clock+1,' '))!=NULL)*clock=0;      /* the day is enough here */
        tui_put_str(sf,in,in.x,in.y+4,line,LS_ATTR_DIM);
    }
    if(!why || (int)(strlen(why)+strlen(size))<in.w)tui_put_str(sf,in,in.x+in.w-(int)strlen(size),in.y+4,size,LS_ATTR_DIM);
    corner_key(sf,r,i,IT_FILE,at);
}
static void place_row(tui_surface *sf,tui_rect r,int kind,int at,bool picked)
{
    char name[SGL_NAME],count[40];
    const emblem_t *e;
    if(kind==IT_PLACE) {
        e=&PLACE_ART[at-1];
        snprintf(name,sizeof(name),"%s",e->words);
        place_text(at,count,sizeof(count),false);
    } else {
        const sgl_model_t *m=sgl_model();
        const sgl_folder_t *f=&m->folder[at];
        int in=0;
        for(uint16_t c=f->child;c!=SGL_NONE && in<9999;c=m->folder[c].next)in++;
        snprintf(name,sizeof(name),"%s",m->names+f->name);
        e=emblem_of(name);
        snprintf(count,sizeof(count),f->total==1?"1 signal":"%d signals",f->total);
        if(in){const size_t k=strlen(count);snprintf(count+k,sizeof(count)-k,in==1?" in 1 folder":" in %d folders",in);}
    }
    if(picked && !ls_tui_is_square())ls_fill_dither(sf,r,LS_DITHER_LIGHT,e->hue);
    tui_put_char(sf,r,r.x,r.y+1,picked?'>':' ',signal_ink(TUI_CYAN));
    emblem_mini(sf,r,r.x+2,r.y,e);
    const int x=r.x+11;
    const tui_rect t=tui_rect_make(x,r.y,r.x+r.w-x,r.h);
    name_lines(sf,t,x,r.y,t.w,1,name,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    tui_put_str(sf,t,x,r.y+1,count,signal_ink(e->hue));
}
static void lib_file_row(tui_surface *sf,tui_rect r,int at,bool picked)
{
    const sgl_model_t *m=sgl_model();
    const sgl_file_t *f=&m->file[at];
    static EXT_RAM_BSS_ATTR saved_file_t v;
    char top[112],top_r[24],low[64],low_r[16],key[40];
    lib_as_saved(f,&v);
    lib_key_text(f,key,sizeof(key));
    if(picked && !ls_tui_is_square())ls_fill_dither(sf,r,LS_DITHER_LIGHT,TUI_CYAN);
    file_row(&v,top,sizeof(top),top_r,sizeof(top_r),low,sizeof(low),low_r,sizeof(low_r));
    const char *mod=f->mod==SGM_FSK?"2-FSK":f->mod==SGM_OOK?"OOK":f->mod==SGM_IQ?"I/Q":"SUB";
    const tui_rect row=signal_row(sf,r,r.y+1,mod,picked);
    const uint8_t white=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);
    /* A name somebody gave it leads; the recorder's own say less than the facts. */
    if(!strncmp(v.name,"LS_",3) || !strncmp(v.name,"lriq_",5) || !strncmp(v.name,"pattern-",8)) {
        put_lr(sf,r,r.y,top,top_r,white,LS_ATTR_DIM);
        put_lr(sf,row,r.y+1,low,low_r,LS_ATTR_DIM,LS_ATTR_DIM);
    } else {
        char stem[SGL_NAME],facts[40]="";
        path_stem(m->names+f->name,stem,sizeof(stem));
        const tui_rect n=tui_rect_make(r.x,r.y,r.w-(top_r[0]?(int)strlen(top_r)+1:0),1);
        name_lines(sf,n,n.x,n.y,n.w,1,stem,white);
        put_lr(sf,r,r.y,"",top_r,white,LS_ATTR_DIM);
        if(f->freq_hz)snprintf(facts,sizeof(facts),"%.3f MHz",f->freq_hz/1e6);
        put_lr(sf,row,r.y+1,facts,low_r,signal_ink(TUI_CYAN),LS_ATTR_DIM);
    }
    /* The third line: a key's protocol, or in a list of many folders where it is; and why it stays here. */
    const char *why=lib_reason(f);
    if(f->flags&SGF_FAV)tui_put_char(sf,r,r.x+2,r.y+2,'*',signal_ink(TUI_YELLOW));
    if(!key[0] && lib_flat && f->folder>1)snprintf(key,sizeof(key),"%.39s",m->names+m->folder[f->folder].name);
    const tui_rect low_row=tui_rect_make(r.x+6,r.y,r.w-6,r.h);
    put_lr(sf,low_row,r.y+2,key,why,signal_ink(f->flags&SGF_KEY?TUI_YELLOW:TUI_BLUE),signal_ink(TUI_RED));
}

/* ------------------------------------------------ the path, and the keys over the list */

static struct { tui_rect r; int part; } path_hit[10];
static int path_hits;
static tui_rect lib_keys_hit[4],folder_more_hit;
/* Where part `k` of saved_dir ends, counted from the root; 0 is SAVED. */
static int path_end(int k)
{
    const char *p=saved_dir+strlen(SAVED_ROOT);
    while(k-- > 0 && *p)p+=1+strcspn(p+1,"/");
    return (int)(p-saved_dir);
}
static int path_parts(void)
{
    int n=0;
    for(const char *p=saved_dir[0]?saved_dir+strlen(SAVED_ROOT):"";*p;p++)n+=*p=='/';
    return n;
}
static void path_name_of(int k,char *out,size_t n)
{
    const int a=path_end(k-1)+1,b=path_end(k);
    snprintf(out,n,"%.*s",b-a,saved_dir+a);
}
static void path_draw(tui_surface *sf,tui_rect r)
{
    char end[48]="",name[SGL_NAME];
    const int parts=path_parts();
    path_hits=0;
    folder_more_hit=tui_rect_make(0,0,0,0);
    if(lib_q.text[0])snprintf(end,sizeof(end),"\"%.30s\"",lib_q.text);
    else if(lib_filtered())snprintf(end,sizeof(end),"FILTER");
    else if(lib_place)snprintf(end,sizeof(end),"%s",PLACE_ART[lib_place-1].words);
    else if(parts && !saved_picking) {
        /* What can be done with the folder one is in. */
        folder_more_hit=tui_rect_make(r.x+r.w-5,r.y,5,r.h);
        ls_key_paint(sf,folder_more_hit,"...",NULL,TUI_YELLOW,false,"widget",0);
        r.w-=6;
    }
    /* From the end back, as many as fit; SAVED always. */
    const int root=7;
    int room=r.w-root-(end[0]?(int)strlen(end)+3:0),from=parts;
    for(;from>0;from--) {
        path_name_of(from,name,sizeof(name));
        int w=(int)strlen(name)+3;
        if(w<6)w=6;
        const int left=from>1?6:0;                       /* for the key to what is hidden */
        if(w+left>room && from<parts)break;
        if(w+left>room){from--;break;}
        room-=w;
    }
    int x=r.x;
    const bool here=!parts && !end[0];
    path_hit[path_hits].r=tui_rect_make(x,r.y,root,r.h);path_hit[path_hits++].part=0;
    ls_key_paint(sf,path_hit[0].r,"SAVED",NULL,TUI_YELLOW,here,"widget",0);
    x+=root;
    /* A narrow face has no room for the name it is in; its title says it. */
    if(from==parts-1 && !end[0] && r.x+r.w-x-(from>0?5:0)<8)from=parts;
    if(from>0 && (from<parts || from>1 || end[0])) {
        path_hit[path_hits].r=tui_rect_make(x,r.y,5,r.h);path_hit[path_hits++].part=from<parts || end[0]?from:from-1;
        ls_key_paint(sf,path_hit[path_hits-1].r,"<",NULL,TUI_YELLOW,false,"widget",0);
        x+=5;
    }
    for(int k=from+1;k<=parts && path_hits<9;k++) {
        path_name_of(k,name,sizeof(name));
        int w=(int)strlen(name)+3;
        const int most=r.x+r.w-x-(end[0]?(int)strlen(end)+3:0);
        if(w<6)w=6;
        if(w>most){w=most;if(w<5)break;name[w-4]='~';name[w-3]=0;}
        path_hit[path_hits].r=tui_rect_make(x,r.y,w,r.h);path_hit[path_hits++].part=k;
        ls_key_paint(sf,path_hit[path_hits-1].r,name,NULL,TUI_YELLOW,k==parts && !end[0],"widget",0);
        x+=w;
    }
    if(end[0]) {
        int w=(int)strlen(end)+3;
        if(w>r.x+r.w-x){w=r.x+r.w-x;if(w>=6){end[w-4]='~';end[w-3]=0;}}
        if(w>=6)ls_key_paint(sf,tui_rect_make(x,r.y,w,r.h),end,NULL,TUI_CYAN,true,"widget",0);
    }
}
static const char LIB_KEY[4]={'v','/','s','y'};
static void lib_keys(tui_surface *sf,tui_rect r,int from)
{
    const int n=4-from;
    for(int i=0;i<4;i++)lib_keys_hit[i]=tui_rect_make(0,0,0,0);
    for(int i=from;i<4;i++) {
        const tui_rect k=ls_key_slot(r,n,i-from);
        const bool tall=r.h>=4,wide=k.w>=18;
        static const char *const NAME[]={"VIEW","SEARCH","ORDER","FILTER"};
        const char *value=i==0?lib_tiles?"TILES":"ROWS":i==2?k.w<12?NAME[2]:SORT_NAME[lib_q.sort]:
                          i==3?lib_filtered()?"ON":"ALL":lib_q.text[0]?"ON":tall?"NAME, MHz":"";
        char one[40];
        snprintf(one,sizeof(one),"%s%s%s",tall || (!wide && (i==0 || i==2))?"":NAME[i],!tall && wide && value[0]?" ":"",tall?NAME[i]:wide || i==0 || i==2?value:"");
        const bool lit=i==1?lib_q.text[0]!=0:i==3?lib_filtered():false;
        static const uint8_t HUE[]={TUI_MAGENTA,TUI_GREEN,TUI_CYAN,TUI_YELLOW};
        ls_key_paint(sf,k,one,tall?value:NULL,HUE[i],lit,"widget",ls_key_split(r.w,n,i-from));
        lib_keys_hit[i]=k;
    }
}
static void lib_key(char c)
{
    if(c=='v') {
        lib_tiles=!lib_tiles;
        expert_save();
        saved_first=0;saved_free=false;
    } else if(c=='/')search_start();
    else if(c=='s')sort_open();
    else if(c=='y')filter_open();
}

static void saved_title(char *out,size_t n)
{
    sgl_status_t st;
    sgl_status(&st);
    const int files=lib_v.n-lib_v.folders;
    const char *what=saved_picking?"PICK A SIGNAL":"SAVED";
    if(st.phase==SGL_LOADING)snprintf(out,n,"%s / LOADING",what);
    else if(st.phase==SGL_LISTING && st.files_done<st.files)snprintf(out,n,"%s / %lu FILES IN %lu FOLDERS",what,(unsigned long)st.files,(unsigned long)st.folders);
    else if(st.phase==SGL_READING && st.files_done<st.files)snprintf(out,n,"%s / READ %lu OF %lu",what,(unsigned long)st.files_done,(unsigned long)st.files);
    else if(st.full)snprintf(out,n,"%s / FULL AT %lu",what,(unsigned long)st.files);
    else if(lib_place==PL_CAUGHT)snprintf(out,n,"%s / %d CAUGHT",what,s.count);
    else if(lib_flat)snprintf(out,n,"%s / %d FOUND",what,files);
    else if(saved_dir[0]) {
        sgl_lock();
        const int total=lib_q.folder<sgl_model()->folders?sgl_model()->folder[lib_q.folder].total:0;
        sgl_unlock();
        if(ls_tui_is_square())what=path_name(saved_dir);
        snprintf(out,n,total==1?"%.30s / 1 SIGNAL":"%.30s / %d SIGNALS",what,total);
    } else if(st.files)snprintf(out,n,st.files==1?"%s / 1 SIGNAL":"%s / %lu SIGNALS",what,(unsigned long)st.files);
    else snprintf(out,n,"%s",what);
}
/* BACK names where it leads: the folder this one is in, or `top`. */
static const char *up_name(const char *dir,const char *root,const char *top)
{
    static char name[20];
    const char *end=path_name(dir)-1;
    if(end<=dir+strlen(root))return top;
    const char *from=end;
    while(from[-1]!='/')from--;
    const int n=(int)(end-from);
    if(n>14)snprintf(name,sizeof(name),"%.13s~",from);
    else snprintf(name,sizeof(name),"%.*s",n,from);
    return name;
}
static void draw_saved(tui_surface *sf,tui_rect a)
{
    search_follow();
    lib_follow();
    const bool square=ls_tui_is_square();
    ls_btn_t side[6];int ns=0;
    char marked[16];
    const int files=lib_v.n-lib_v.folders;
    snprintf(marked,sizeof(marked),"%d",lib_marks);
    if(saved_marking) {
        side[ns++]=(ls_btn_t){"SELECT",lib_all_marked()?"NONE":"ALL",'J',false,!files};
        side[ns++]=(ls_btn_t){"MOVE",marked,'G',false,!lib_marks};
        side[ns++]=(ls_btn_t){"DELETE",marked,'D',false,!lib_marks};
    } else {
        side[ns++]=(ls_btn_t){"NEW FOLDER",NULL,'F',false,false};
        if(!saved_picking)side[ns++]=(ls_btn_t){"SELECT",NULL,'M',false,false};
        if(square)side[ns++]=(ls_btn_t){"VIEW",lib_tiles?"TILES":"ROWS",'v',false,false};
        if(host_files)side[ns++]=(ls_btn_t){"FILES","BROWSE",'g',false,false};
        if(!saved_picking)side[ns++]=settings_key(TX_STEP_NAME(tx_step));
    }
    int at=0;
    const int kind=saved_item(saved_sel,&at);
    const ls_btn_t send={"SEND","T",'t',false,(kind!=IT_CAPTURE && kind!=IT_FILE) || tx_busy() || (kind==IT_FILE && lib_why(at))};
    /* A square face sends from the card a tap opens: here it would not say what. */
    page_keys(sf,&a,saved_marking?"DONE":!lib_top()?saved_dir[0] && !lib_flat?up_name(saved_dir,SAVED_ROOT,"SAVED"):"SAVED":saved_picking?"REMOTE":"MENU",side,ns,
              square || saved_marking || saved_picking?NULL:&send,false);
    tui_rect body=body_of(a);
    page_body=body;
    path_hits=0;
    for(int i=0;i<4;i++)lib_keys_hit[i]=tui_rect_make(0,0,0,0);
    folder_more_hit=lib_keys_hit[0];
    if(!saved_marking && air_panel(sf,body,true)){saved_list.h=0;return;}
    char title[64];
    saved_title(title,sizeof(title));
    page_box(sf,body,title,TUI_YELLOW);
    saved_list=tui_rect_make(body.x+2,body.y+1,body.w-4,body.h-2);
    /* The path once there is one, and the keys: beside it where there is room. */
    const bool top=lib_top();
    const int from=square?1:0;
    if(saved_list.h>=12) {
        tui_rect bar=saved_list;
        int used;
        if(saved_list.w>=90 || square) {
            bar.h=used=3;
            tui_rect keys=bar;
            if(!top) {
                keys.w=square?24:saved_list.w/2;
                keys.x=bar.x+bar.w-keys.w;
                path_draw(sf,tui_rect_make(bar.x,bar.y,bar.w-keys.w-1,3));
            }
            lib_keys(sf,keys,from);
        } else {
            used=0;
            if(!top){path_draw(sf,tui_rect_make(bar.x,bar.y,bar.w,3));used=3;}
            bar.y+=used;bar.h=4;used+=4;
            lib_keys(sf,bar,from);
        }
        saved_list.y+=used;saved_list.h-=used;
    }
    if(saved_list.w>=72)saved_list=ls_clear_side_camera(saved_list);
    const int total=saved_total();
    if(!total) {
        sgl_status_t st;
        sgl_status(&st);
        const bool busy=st.phase!=SGL_READY && st.phase!=SGL_OFF && !lib_v.n;
        const char *none=busy && !lib_flat?"Reading the card":lib_place==PL_FAVOURITE?"No favourites yet":lib_place==PL_RECENT?"Nothing sent yet":
                         lib_q.text[0] || lib_filtered()?"Nothing like that here":saved_dir[0]?"This folder is empty":"Nothing saved";
        emblem_draw(sf,saved_list,saved_list.x+(saved_list.w-EMBLEM_W)/2,saved_list.y+2,lib_place?&PLACE_ART[lib_place-1]:&FOLDER_ART);
        tui_put_str(sf,saved_list,saved_list.x+(saved_list.w-(int)strlen(none))/2,saved_list.y+8,none,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
        hint_line(sf,a,feedback,LS_ATTR_DIM);
        return;
    }
    saved_row_h=list_row_height(saved_list);
    saved_more_w=saved_marking?8:7;
    lib_lay(saved_list,saved_row_h);
    const int last=lib_last_top(saved_list.h);
    int item,h;
    (void)lib_line(saved_first<last?saved_first:last,&item,&h);
    /* A long list moves faster than the finger. */
    if(last>0 && ls_drag_scroll(&saved_drag,saved_list,lib_lines>60 && h>2?2:h,&saved_first,last+1,1))saved_free=true;
    if(!saved_free) {
        const int line=lib_line_of(saved_sel);
        if(line<saved_first)saved_first=line;
        for(;;) {
            int room=saved_list.h;
            for(int l=saved_first;l<=line && lib_line(l,&item,&h);l++)room-=h;
            if(room>=0 || saved_first>=line)break;
            saved_first++;
        }
    }
    if(saved_first>last)saved_first=last;
    if(saved_first<0)saved_first=0;
    int y=saved_list.y,line=saved_first;
    sgl_lock();
    for(const lib_part_t *p;lib_epoch==sgl_epoch() && (p=lib_line(line,&item,&h))!=NULL && y+h<=saved_list.y+saved_list.h;line++) {
        if(h>p->h)tui_put_str(sf,saved_list,saved_list.x,y++,p->head,ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
        for(int c=0;c<p->cols && item+c<p->first+p->n;c++) {
            const int i=item+c,k=saved_item(i,&at);
            tui_rect whole=lib_slot(p,y,c);
            if(!p->tile && c+1<p->cols)whole.w-=2;
            const bool picked=i==saved_sel;
            if(p->tile) {
                if(k==IT_FILE)file_tile(sf,whole,at,picked,i);
                else tile_draw(sf,whole,k,at,picked,i);
                continue;
            }
            const int more=k==IT_PLACE || (saved_marking && k!=IT_FILE)?0:saved_more_w;
            const tui_rect r=tui_rect_make(whole.x,y,whole.w-(more?more:1),p->h);
            if(k==IT_CAPTURE)capture_row(sf,r,at<ord_n?ord[at]:at,picked,false);
            else if(k==IT_FILE)lib_file_row(sf,r,at,picked);
            else place_row(sf,tui_rect_make(r.x,y,r.w,3),k,at,picked);
            if(!more)continue;
            if(saved_marking)more_key(sf,whole,more,lib_marked((uint16_t)at)?TUI_GREEN:TUI_CYAN,lib_marked((uint16_t)at)?"[x]":"[ ]",lib_marked((uint16_t)at));
            else more_key(sf,whole,more,k==IT_FOLDER?TUI_YELLOW:TUI_CYAN,"...",false);
        }
        y+=p->h;
    }
    sgl_unlock();
    /* How far down it is: a mark on the frame, and the numbers under it. */
    if(last>0) {
        const int track=saved_list.h-1,mark=saved_list.y+track*saved_first/last;
        tui_put_char(sf,body,body.x+body.w-1,mark,'#',signal_ink(TUI_YELLOW));
        int end=total,skip;
        if(lib_line(line,&end,&skip)==NULL)end=total;
        (void)lib_line(saved_first,&item,&h);
        if(lib_v.n>lib_v.folders || end<total)snprintf(title,sizeof(title)," %d-%d of %d ",item+1,end,total);
        else title[0]=0;
        if(!square || !feedback[0])tui_put_str(sf,body,body.x+body.w-2-(int)strlen(title),body.y+body.h-1,title,signal_ink(TUI_YELLOW));
    }
    hint_line(sf,a,feedback,LS_ATTR_DIM);
}
/* The item under a finger, by the same walk, and whether it is on its corner key. */
static int saved_hit(int x,int y,bool *more)
{
    int top=saved_list.y,item,h,at;
    *more=false;
    for(int line=saved_first;;line++) {
        const lib_part_t *p=lib_line(line,&item,&h);
        if(!p || top+h>saved_list.y+saved_list.h)return -1;
        if(h>p->h)top++;
        for(int c=0;y>=top && y<top+p->h && c<p->cols && item+c<p->first+p->n;c++) {
            tui_rect r=lib_slot(p,top,c);
            if(!p->tile && c+1<p->cols)r.w-=2;
            if(!tui_rect_contains(r,x,y))continue;
            const int k=saved_item(item+c,&at);
            const bool tile=p->tile;
            *more=k!=IT_PLACE && !saved_marking && x>=r.x+r.w-(tile?6:saved_more_w) && (!tile || y<top+4);
            return item+c;
        }
        top+=p->h;
    }
}
static bool saved_touch(int x,int y)
{
    for(int i=0;i<4;i++)if(lib_keys_hit[i].w>0 && tui_rect_contains(lib_keys_hit[i],x,y)){lib_key(LIB_KEY[i]);return true;}
    if(folder_more_hit.w>0 && tui_rect_contains(folder_more_hit,x,y)) {
        snprintf(one_path,sizeof(one_path),"%s",saved_dir);
        folder_menu_open();
        return true;
    }
    for(int i=0;i<path_hits;i++)if(tui_rect_contains(path_hit[i].r,x,y)) {
        char to[SGL_PATH];
        const int k=path_hit[i].part;
        if(k==path_parts() && !lib_place && !lib_q.text[0] && !lib_filtered())return true;     /* it is here */
        snprintf(to,sizeof(to),"%.*s",k?path_end(k):0,saved_dir);
        saved_cd(to);
        return true;
    }
    if(saved_list.h<=0 || !tui_rect_contains(saved_list,x,y))return true;
    if(ls_drag_scroll_tap_is_lift(&saved_drag))return true;   /* the end of a drag, not a choice */
    bool more;
    const int i=saved_hit(x,y,&more);
    /* A tap opens it, as OK does on a Flipper; its ... key has the rest. */
    if(i>=0) {
        saved_free=false;saved_sel=i;
        if(more)saved_menu_open(i);
        else action('O');
    }
    return true;
}
static bool saved_key(ls_tk_t k,char c)
{
    int item,h;
    const lib_part_t *p=lib_line(lib_line_of(saved_sel),&item,&h);
    const int cols=p?p->cols:1,total=saved_total();
    if(k==LS_TK_UP || k==LS_TK_DOWN) {
        saved_free=false;
        int to=saved_sel+(k==LS_TK_UP?-cols:cols);
        /* Over the edge of a part: its neighbour's nearest line. */
        if(p && to<p->first)to=p->first>0?p->first-1:saved_sel;
        else if(p && to>=p->first+p->n)to=p->first+p->n<total?p->first+p->n:saved_sel/cols==(total-1)/cols?saved_sel:total-1;
        saved_sel=to<0?0:to>=total?total?total-1:0:to;
        return true;
    }
    if(cols>1 && (k==LS_TK_LEFT || k==LS_TK_RIGHT)) {
        saved_free=false;
        if(k==LS_TK_LEFT && saved_sel>0)saved_sel--;
        if(k==LS_TK_RIGHT && saved_sel+1<total)saved_sel++;
        return true;
    }
    if(k==LS_TK_ENTER){action('O');return true;}
    if(k==LS_TK_RIGHT || (k==LS_TK_CHAR && c=='.')){action('.');return true;}
    if(k==LS_TK_CHAR && c=='i' && !saved_picking){imp_open();return true;}
    if(k==LS_TK_CHAR && c && strchr("v/sy",c)){lib_key(c);return true;}
    return false;
}

#include "subghz_import_ui.h"
