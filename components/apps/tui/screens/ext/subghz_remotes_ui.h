/* REMOTES: remotes somebody puts together from saved signals. Part of
   scr_subghz.c, which includes it below ON THE AIR. */

#define REM_MAX 32
static const uint8_t REM_HUE[SGR_HUES]={TUI_CYAN,TUI_GREEN,TUI_YELLOW,TUI_MAGENTA,TUI_BLUE,TUI_RED,TUI_WHITE};
static const char *const REM_HUE_NAME[SGR_HUES]={"CYAN","GREEN","YELLOW","MAGENTA","BLUE","RED","WHITE"};
typedef struct { char file[48], name[41]; uint8_t hue, n, hues[10]; bool read; } rem_entry_t;
static EXT_RAM_BSS_ATTR rem_entry_t rem_list[REM_MAX];
static EXT_RAM_BSS_ATTR sgr_remote_t rem;      /* the open one; on the list, room to read into */
static char rem_path[112];                     /* empty: none open */
static int rem_listed,rem_cur,rem_first,rem_key_sel,rem_row_first;
static bool rem_edit,rem_dirty,rem_free,rem_cursor;
static int rem_moving=-1;                      /* the key being carried to another place */
static ls_drag_scroll_t rem_drag;
static tui_rect rem_body,rem_hit[SGR_BUTTONS];
static int rem_row_h;

static int rem_cmp(const void *a,const void *b) { return strcasecmp(((const rem_entry_t *)a)->file,((const rem_entry_t *)b)->file); }
static void rem_path_of(const char *file,char *out,size_t size) { snprintf(out,size,"%s/%s",SGR_DIR,file); }
/* The names now; what is in each, one a frame. */
static void rem_scan(void)
{
    rem_listed=0;
    sgr_recover(SGR_DIR);
    DIR *d=opendir(SGR_DIR);
    if(!d)return;
    for(struct dirent *e;rem_listed<REM_MAX && (e=readdir(d))!=NULL;) {
        const size_t n=strlen(e->d_name),x=strlen(SGR_EXT);
        if(e->d_name[0]=='.' || n<=x || n>=sizeof(rem_list[0].file) || strcasecmp(e->d_name+n-x,SGR_EXT))continue;
        rem_entry_t *r=&rem_list[rem_listed++];
        memset(r,0,sizeof(*r));
        snprintf(r->file,sizeof(r->file),"%s",e->d_name);
        snprintf(r->name,sizeof(r->name),"%.*s",(int)(n-x<40?n-x:40),e->d_name);
    }
    closedir(d);
    qsort(rem_list,(size_t)rem_listed,sizeof(rem_list[0]),rem_cmp);
}
static bool rem_read_one(void)
{
    if(rem_path[0])return false;
    for(int i=0;i<rem_listed;i++)if(!rem_list[i].read) {
        rem_entry_t *e=&rem_list[i];
        char path[112];
        rem_path_of(e->file,path,sizeof(path));
        e->read=true;
        if(!sgr_load(path,&rem))return true;
        if(rem.name[0])snprintf(e->name,sizeof(e->name),"%s",rem.name);
        e->hue=rem.hue;e->n=0;
        for(int k=0;k<rem.n;k++)if(!rem.b[k].space) {
            if(e->n<sizeof(e->hues))e->hues[e->n]=rem.b[k].hue;
            e->n++;
        }
        return true;
    }
    return false;
}
static void rem_save(void)
{
    if(!rem_dirty || !rem_path[0])return;
    rem_dirty=false;
    if(!sgr_save(rem_path,&rem))snprintf(feedback,sizeof(feedback),"The card did not take the change");
}

/* ------------------------------------------------ sending a key's signals */

static struct { bool on,sent; uint8_t key,step,round; int64_t next; } rem_job;
static uint8_t rem_lit;                         /* the key last sent, for its lamp */
static void rem_stop(void) { rem_job.on=false; }
static void rem_start_step(void)
{
    const sgr_button_t *b=&rem.b[rem_job.key];
    const sgr_step_t *st=&b->step[rem_job.step];
    struct stat have;
    if(stat(st->path,&have)!=0) {
        rem_stop();
        snprintf(feedback,sizeof(feedback),"%.48s is not on the card",path_name(st->path));
        return;
    }
    if(!tx_take_radio()){rem_stop();return;}
    air_tx_open=false;                          /* it is drawn under the keys here */
    snprintf(pending_file,sizeof(pending_file),"%s",st->path);
    ls_mixrf_status_t mix;ls_mixrf_snapshot(&mix);
    const bool cc=mix.cc && !st->iq;
    tx_pend_dbm=b->power && b->power<=TX_STEPS?subghz_tx_step_dbm(b->power-1,cc):tx_dbm(cc?REC_SOURCE_CC1101:REC_SOURCE_SX1262);
    tx_pend_kind=3;
    rem_job.sent=true;
    tx_pump();
}
static void rem_send(int i)
{
    if(i<0 || i>=rem.n || rem.b[i].space)return;
    if(rem_job.on){rem_stop();snprintf(feedback,sizeof(feedback),"Stopped");return;}
    if(!rem.b[i].steps){snprintf(feedback,sizeof(feedback),"%s has no signal yet",rem.b[i].label);return;}
    if(tx_busy()){snprintf(feedback,sizeof(feedback),"Wait for the send to finish");return;}
    memset(&rem_job,0,sizeof(rem_job));
    rem_job.on=true;rem_job.key=rem_lit=(uint8_t)i;
    feedback[0]=0;
    rem_start_step();
}
/* Each frame: the next signal once the last is out and its pause is over. */
static void rem_pump(void)
{
    if(!rem_job.on || tx_busy())return;
    const sgr_button_t *b=&rem.b[rem_job.key];
    if(rem_job.sent) {
        rem_job.sent=false;
        if(!tx_sent_ok()){rem_stop();return;}
        if(++rem_job.step>=b->steps){rem_job.step=0;rem_job.round++;}
        if(rem_job.round>=b->times){rem_stop();snprintf(feedback,sizeof(feedback),"Sent %s",b->label);return;}
        rem_job.next=esp_timer_get_time()+(int64_t)b->gap_ms*1000;
    }
    if(esp_timer_get_time()>=rem_job.next)rem_start_step();
}

/* ------------------------------------------------------------ building one */

static void rem_open(const char *path)
{
    if(!sgr_load(path,&rem)){rem_path[0]=0;snprintf(feedback,sizeof(feedback),"That remote cannot be read");return;}
    snprintf(rem_path,sizeof(rem_path),"%s",path);
    rem_edit=!rem.n;rem_moving=-1;rem_key_sel=rem_row_first=0;rem_free=rem_cursor=false;
    go(PG_REMOTE);
}
static int rem_target=-1,rem_step=-1;           /* the key a signal is picked for; -1 a new one */
/* What a signal file says of itself. */
static sgr_step_t rem_step_of(const char *path)
{
    sgr_step_t st={0};
    snprintf(st.path,sizeof(st.path),"%s",path);
    sgl_file_t f;
    if(lib_entry(path,&f,NULL)){st.hz=f.freq_hz;st.iq=f.mod==SGM_IQ;}
    return st;
}
static sgr_button_t *rem_new_key(const char *path)
{
    char label[SGL_NAME];
    path_stem(path,label,sizeof(label));
    for(char *c=label;*c;c++)if(*c=='_')*c=' ';
    sgr_button_t *b=sgr_add(&rem,label);
    if(b){b->step[0]=rem_step_of(path);b->steps=1;}
    return b;
}
static void rem_add_signal(const char *path)
{
    char label[24]="";
    if(rem_target>=0 && rem_target<rem.n) {
        sgr_button_t *b=&rem.b[rem_target];
        const int k=rem_step>=0 && rem_step<b->steps?rem_step:b->steps;
        if(k<SGR_STEPS) {
            b->step[k]=rem_step_of(path);
            if(k==b->steps)b->steps++;
            snprintf(label,sizeof(label),"%s",b->label);
        }
    } else {
        const sgr_button_t *b=rem_new_key(path);
        if(b){snprintf(label,sizeof(label),"%s",b->label);rem_key_sel=rem.n-1;}
    }
    rem_dirty=true;rem_save();
    go(PG_REMOTE);
    rem_edit=true;
    if(label[0])snprintf(feedback,sizeof(feedback),"%s: %.48s",label,path_name(path));
    else snprintf(feedback,sizeof(feedback),"This remote is full");
}
static void rem_pick_signal(int key_index,int step)
{
    rem_target=key_index;rem_step=step;
    go(PG_SAVED);
    saved_picking=true;
}
/* A new remote's file is named as the remote is. */
static char rem_pending[SGR_PATH];                  /* the signal waiting for it */
static void rem_named_new(const char *text)
{
    char file[41],path[112];
    struct stat st;
    if(!text || !card_name(text,file,sizeof(file)))return;
    (void)card_mkdir(SGR_DIR);
    for(int i=1;;i++) {
        if(i==1)snprintf(path,sizeof(path),"%s/%s%s",SGR_DIR,file,SGR_EXT);
        else snprintf(path,sizeof(path),"%s/%s_%d%s",SGR_DIR,file,i,SGR_EXT);
        if(stat(path,&st)!=0)break;
        if(i==99)return;
    }
    sgr_new(&rem,text);
    rem.hue=(uint8_t)(rem_listed%SGR_HUES);
    if(rem_pending[0])(void)rem_new_key(rem_pending);
    if(!sgr_save(path,&rem)){rem_path[0]=0;snprintf(feedback,sizeof(feedback),"No remote made: is a card in?");return;}
    if(rem_pending[0]) {
        rem_pending[0]=0;
        snprintf(feedback,sizeof(feedback),"Added to %s",rem.name);
        rem_scan();
        return;
    }
    rem_scan();
    rem_open(path);
}
static void rem_new_open(void)
{
    if(rem_listed>=REM_MAX){snprintf(feedback,sizeof(feedback),"%d remotes is all it holds",REM_MAX);return;}
    ls_keyboard_open("NEW REMOTE","",40,rem_named_new);
}
/* ADD TO REMOTE, from SAVED and from a capture. */
static void rem_add_picked(int i)
{
    if(i<0 || i>rem_listed)return;
    if(i==rem_listed){rem_new_open();return;}
    char path[112];
    rem_path_of(rem_list[i].file,path,sizeof(path));
    if(!sgr_load(path,&rem))snprintf(feedback,sizeof(feedback),"That remote cannot be read");
    else if(!rem_new_key(rem_pending))snprintf(feedback,sizeof(feedback),"%s is full",rem.name);
    else if(!sgr_save(path,&rem))snprintf(feedback,sizeof(feedback),"The card did not take the change");
    else snprintf(feedback,sizeof(feedback),"Added to %s",rem.name);
    rem_pending[0]=0;rem_list[i].read=false;
}
static void rem_add_from(const char *path)
{
    rem_path[0]=0;
    snprintf(rem_pending,sizeof(rem_pending),"%s",path);
    rem_scan();
    while(rem_read_one()) { }
    if(!rem_listed){rem_new_open();return;}
    ls_picker_open("ADD TO",rem_add_picked);
    for(int i=0;i<rem_listed;i++) {
        char keys[24],name[LS_PICKER_TEXT];
        snprintf(keys,sizeof(keys),rem_list[i].n==1?"1 key":"%d keys",rem_list[i].n);
        snprintf(name,sizeof(name),"%.31s",rem_list[i].name);
        ls_picker_add(name,keys);
    }
    ls_picker_add("NEW REMOTE","Name one");
    ls_picker_as(LS_PICK_DO);
}

/* -------------------------------------------------- what a key can be given */

static sgr_button_t *rem_picked(void) { return rem_key_sel>=0 && rem_key_sel<rem.n?&rem.b[rem_key_sel]:NULL; }
static void rem_key_menu(void);
static void rem_label_done(const char *text)
{
    sgr_button_t *b=rem_picked();
    if(!b || !text || !text[0])return;
    snprintf(b->label,sizeof(b->label),"%s",text);
    rem_dirty=true;
}
static void rem_hue_done(int i)
{
    sgr_button_t *b=rem_picked();
    if(i<0 || i>=SGR_HUES)return;
    if(rem_path[0] && b)b->hue=(uint8_t)i;
    rem_dirty=true;
}
static void rem_hue_open(const char *title,int now,ls_picker_done_t done)
{
    ls_picker_open(title,done);
    for(int i=0;i<SGR_HUES;i++)ls_picker_add(REM_HUE_NAME[i],i==now?"now":NULL);
    ls_picker_select(now);
}
static int rem_sig_at;
static void rem_sig_menu_done(int i)
{
    sgr_button_t *b=rem_picked();
    if(!b || rem_sig_at>=b->steps)return;
    if(i==0)rem_pick_signal(rem_key_sel,rem_sig_at);
    else if(i==1 && rem_sig_at) {
        const sgr_step_t t=b->step[rem_sig_at];
        b->step[rem_sig_at]=b->step[rem_sig_at-1];b->step[rem_sig_at-1]=t;
        rem_dirty=true;
    } else if(i==2) {
        for(int k=rem_sig_at;k+1<b->steps;k++)b->step[k]=b->step[k+1];
        b->steps--;rem_dirty=true;
    }
}
static void rem_signals_done(int i)
{
    const sgr_button_t *b=rem_picked();
    if(!b || i<0)return;
    if(i>=b->steps){rem_pick_signal(rem_key_sel,-1);return;}
    rem_sig_at=i;
    char title[LS_PICKER_TEXT];
    snprintf(title,sizeof(title),"%.31s",path_name(b->step[i].path));
    ls_picker_open(title,rem_sig_menu_done);
    ls_picker_add("CHANGE","Another signal here");ls_picker_as(LS_PICK_OPEN);
    ls_picker_add("SEND EARLIER",i?"Before the one above":"It is the first");ls_picker_as(LS_PICK_DO);
    ls_picker_off(1,!i);
    ls_picker_add("TAKE OUT","The file stays");ls_picker_as(LS_PICK_ERASE);
}
static void rem_signals_open(void)
{
    const sgr_button_t *b=rem_picked();
    if(!b)return;
    if(!b->steps){rem_pick_signal(rem_key_sel,-1);return;}
    ls_picker_open("SIGNALS, IN ORDER",rem_signals_done);
    for(int i=0;i<b->steps;i++) {
        char name[LS_PICKER_TEXT],hz[24]="";
        snprintf(name,sizeof(name),"%d %.28s",i+1,path_name(b->step[i].path));
        if(b->step[i].hz)snprintf(hz,sizeof(hz),"%.3f MHz",b->step[i].hz/1e6);
        ls_picker_add(name,hz);
    }
    if(b->steps<SGR_STEPS){ls_picker_add("ADD SIGNAL","Sent after these");ls_picker_as(LS_PICK_DO);}
}
static void rem_value(char id,const sgr_button_t *b,char *out,size_t n)
{
    switch(id) {
    case 'W': snprintf(out,n,b->w==1?"1 column":"%d columns",b->w); break;
    case 'H': snprintf(out,n,b->h==1?"1 row":"%d rows",b->h); break;
    case 'T': snprintf(out,n,b->times==1?"once":"%d times",b->times); break;
    case 'G': snprintf(out,n,"%d ms",b->gap_ms); break;
    case 'P': if(b->power)snprintf(out,n,"%d dBm",subghz_tx_step_dbm(b->power-1,false));else snprintf(out,n,"as set"); break;
    case 'S': if(b->steps==1)snprintf(out,n,"%.38s",path_name(b->step[0].path));else snprintf(out,n,b->steps?"%d, in order":"pick one",b->steps); break;
    case 'C': snprintf(out,n,"%s",REM_HUE_NAME[b->hue]); break;
    default:  out[0]=0;
    }
}
static int rem_turn(int v,int d,int lo,int hi) { v+=d;return v<lo?lo:v>hi?hi:v; }
static void rem_key_step(int index,int dir)
{
    sgr_button_t *b=rem_picked();
    if(!b || index<0 || index>=menu_n)return;
    static const uint16_t GAP[]={0,50,100,250,500,1000,2000,5000};
    int g=0;
    switch(menu_id[index]) {
    case 'W': b->w=(uint8_t)rem_turn(b->w,dir,1,rem.cols); break;
    case 'H': b->h=(uint8_t)rem_turn(b->h,dir,1,2); break;
    case 'T': b->times=(uint8_t)rem_turn(b->times,dir,1,SGR_TIMES); break;
    case 'G':
        while(g<7 && GAP[g]<b->gap_ms)g++;
        b->gap_ms=GAP[rem_turn(g,dir,0,7)];
        break;
    case 'P': b->power=(uint8_t)rem_turn(b->power,dir,0,TX_STEPS); break;
    default: return;
    }
    char v[LS_PICKER_DETAIL];
    rem_value(menu_id[index],b,v,sizeof(v));
    ls_picker_set_detail(index,v);
    rem_dirty=true;
}
static void rem_key_done(int index)
{
    sgr_button_t *b=rem_picked();
    if(!b || index<0 || index>=menu_n)return;
    switch(menu_id[index]) {
    case 'X': rem_send(rem_key_sel); break;
    case 'N': ls_keyboard_open_lower("KEY NAME",b->label,23,rem_label_done); break;
    case 'S': rem_signals_open(); break;
    case 'C': rem_hue_open("KEY COLOUR",b->hue,rem_hue_done); break;
    case 'M': rem_moving=rem_key_sel;snprintf(feedback,sizeof(feedback),"Tap the place for %s",b->space?"the space":b->label); break;
    case 'Y': if(sgr_copy(&rem,rem_key_sel)){rem_key_sel++;rem_dirty=true;}else snprintf(feedback,sizeof(feedback),"This remote is full"); break;
    case 'D': sgr_remove(&rem,rem_key_sel);if(rem_key_sel>=rem.n && rem_key_sel)rem_key_sel--;rem_dirty=true; break;
    default: break;
    }
}
static void rem_key_row(char id,const char *label,bool level,ls_pick_kind_t kind)
{
    char v[LS_PICKER_DETAIL];
    rem_value(id,rem_picked(),v,sizeof(v));
    menu_add(id,label,v[0]?v:NULL);
    ls_picker_as(kind);
    if(level)ls_picker_stepper(menu_n-1,rem_key_step);
}
static void rem_key_menu(void)
{
    const sgr_button_t *b=rem_picked();
    if(!b)return;
    char title[40];
    snprintf(title,sizeof(title),"%s",b->space?"SPACE":b->label);
    menu_n=0;
    ls_picker_open(title,rem_key_done);
    if(!b->space) {
        rem_key_row('S',"SIGNAL",false,LS_PICK_OPEN);
        rem_key_row('N',"NAME",false,LS_PICK_SET);
        rem_key_row('C',"COLOUR",false,LS_PICK_SET);
        rem_key_row('T',"SEND",true,LS_PICK_SET);
        rem_key_row('G',"PAUSE",true,LS_PICK_SET);
        rem_key_row('P',"POWER",true,LS_PICK_SET);
    }
    rem_key_row('W',"WIDTH",true,LS_PICK_SET);
    rem_key_row('H',"HEIGHT",true,LS_PICK_SET);
    if(!b->space && b->steps)rem_key_row('X',"TRY IT",false,LS_PICK_DO);
    rem_key_row('M',"MOVE",false,LS_PICK_DO);
    rem_key_row('Y',"COPY",false,LS_PICK_DO);
    rem_key_row('D',"REMOVE",false,LS_PICK_ERASE);
}
static void rem_add_done(int i)
{
    if(i==0)rem_pick_signal(-1,-1);
    else if(i==1) {
        sgr_button_t *b=sgr_add(&rem,"");
        if(b){b->space=true;rem_key_sel=rem.n-1;rem_dirty=true;}
    }
}

/* -------------------------------------------- what a remote can be given */

static char rem_menu_file[112];
static void rem_renamed(const char *text)
{
    if(!text || !text[0] || !sgr_load(rem_menu_file,&rem))return;
    sgr_new(&rem,text);                         /* cleans the name; read again for the rest */
    char name[sizeof(rem.name)];
    snprintf(name,sizeof(name),"%s",rem.name);
    if(!name[0] || !sgr_load(rem_menu_file,&rem))return;
    snprintf(rem.name,sizeof(rem.name),"%s",name);
    if(!sgr_save(rem_menu_file,&rem))snprintf(feedback,sizeof(feedback),"The card did not take the change");
    if(page==PG_REMOTES)rem_scan();
}
static void rem_remote_hue(int i)
{
    if(i<0 || i>=SGR_HUES || !sgr_load(rem_menu_file,&rem))return;
    rem.hue=(uint8_t)i;
    (void)sgr_save(rem_menu_file,&rem);
    if(page==PG_REMOTES)rem_scan();
}
static void rem_delete_done(int i)
{
    if(i!=0)return;
    const bool ok=unlink(rem_menu_file)==0;
    rem_path[0]=0;rem_dirty=false;
    if(page==PG_REMOTE)go(PG_REMOTES);
    else rem_scan();
    snprintf(feedback,sizeof(feedback),ok?"Remote deleted, its signals stay":"Could not delete it");
}
static void rem_cols_step(int index,int dir)
{
    (void)index;
    rem.cols=(uint8_t)rem_turn(rem.cols,dir,1,SGR_COLS);
    char v[16];
    snprintf(v,sizeof(v),"%d",rem.cols);
    ls_picker_set_detail(index,v);
    rem_dirty=true;
}
static void rem_menu_done(int index)
{
    if(index<0 || index>=menu_n)return;
    char path[112];
    rem_save();             /* the columns turned in this menu, before the file is read again */
    switch(menu_id[index]) {
    case 'O': snprintf(path,sizeof(path),"%s",rem_menu_file);rem_open(path); break;
    case 'N': ls_keyboard_open_lower("REMOTE NAME",rem_path[0]?rem.name:rem_list[rem_cur].name,40,rem_renamed); break;
    case 'C': rem_hue_open("REMOTE COLOUR",rem_path[0]?rem.hue:rem_list[rem_cur].hue,rem_remote_hue); break;
    case 'Y': {
        char stem[48];
        const size_t n=strlen(path_name(rem_menu_file))-strlen(SGR_EXT);
        snprintf(stem,sizeof(stem),"%.*s",(int)n,path_name(rem_menu_file));
        struct stat st;
        for(int i=2;i<99;i++) {
            snprintf(path,sizeof(path),"%s/%.38s_%d%s",SGR_DIR,stem,i,SGR_EXT);
            if(stat(path,&st)!=0)break;
        }
        if(rem_listed>=REM_MAX || stat(path,&st)==0 || !sgr_load(rem_menu_file,&rem))break;
        const size_t at=strlen(rem.name);
        if(at<sizeof(rem.name)-5)snprintf(rem.name+at,sizeof(rem.name)-at," copy");
        if(!sgr_save(path,&rem))snprintf(feedback,sizeof(feedback),"The card did not take the copy");
        rem_scan();
        break;
    }
    case 'D': {
        char title[LS_PICKER_TEXT];
        snprintf(title,sizeof(title),"DELETE %.20s?",rem_path[0]?rem.name:rem_list[rem_cur].name);
        ls_picker_open(title,rem_delete_done);
        ls_picker_add("DELETE","The signal files stay");ls_picker_as(LS_PICK_ERASE);
        ls_picker_add("KEEP","Go back");
        ls_picker_select(1);
        break;
    }
    default: break;
    }
}
static void rem_menu(bool open)
{
    if(!open && (rem_cur<0 || rem_cur>=rem_listed))return;
    rem_save();
    if(open)snprintf(rem_menu_file,sizeof(rem_menu_file),"%s",rem_path);
    else rem_path_of(rem_list[rem_cur].file,rem_menu_file,sizeof(rem_menu_file));
    char title[48],cols[8];
    snprintf(title,sizeof(title),"%s",open?rem.name:rem_list[rem_cur].name);
    menu_n=0;
    ls_picker_open(title,rem_menu_done);
    if(!open){menu_add('O',"OPEN",NULL);ls_picker_as(LS_PICK_OPEN);}
    else {
        snprintf(cols,sizeof(cols),"%d",rem.cols);
        menu_add('K',"COLUMNS",cols);ls_picker_as(LS_PICK_SET);
        ls_picker_stepper(menu_n-1,rem_cols_step);
    }
    menu_add('N',"RENAME",NULL);ls_picker_as(LS_PICK_SET);
    menu_add('C',"COLOUR",REM_HUE_NAME[open?rem.hue:rem_list[rem_cur].hue]);ls_picker_as(LS_PICK_SET);
    if(!open){menu_add('Y',"COPY",NULL);ls_picker_as(LS_PICK_DO);}
    menu_add('D',"DELETE",NULL);ls_picker_as(LS_PICK_ERASE);
}

/* ------------------------------------------------------------ on the glass */

static void draw_remotes(tui_surface *sf,tui_rect a)
{
    (void)rem_read_one();
    const ls_btn_t side[]={{"NEW REMOTE",NULL,'N',false,false}};
    page_keys(sf,&a,"MENU",side,1,NULL,false);
    const tui_rect body=body_of(a);
    page_body=body;
    page_box(sf,body,"REMOTES",TUI_CYAN);
    const tui_rect l=tui_rect_make(body.x+1,body.y+1,body.w-2,body.h-2);
    rem_body=tui_rect_make(0,0,0,0);
    hint_line(sf,a,feedback,LS_ATTR_DIM);
    if(!rem_listed) {
        const char *none="No remotes yet";
        tui_put_str(sf,l,l.x+(l.w-(int)strlen(none))/2,l.y+l.h/2-4,none,LS_ATTR_DIM);
        const int w=l.w>34?30:l.w-4;
        mid_key(sf,tui_rect_make(l.x+(l.w-w)/2,l.y+l.h/2-2,w,5),0,"NEW REMOTE",'N',TUI_GREEN);
        return;
    }
    rem_row_h=l.h>=18?6:l.h>=10?5:4;
    const int vis=l.h/rem_row_h>0?l.h/rem_row_h:1;
    if(rem_cur>=rem_listed)rem_cur=rem_listed-1;
    if(rem_listed>vis && ls_drag_scroll(&rem_drag,l,rem_row_h,&rem_first,rem_listed,vis))rem_free=true;
    if(!rem_free) {
        if(rem_cur<rem_first)rem_first=rem_cur;
        if(rem_cur>=rem_first+vis)rem_first=rem_cur-vis+1;
    }
    if(rem_first>rem_listed-vis)rem_first=rem_listed-vis;
    if(rem_first<0)rem_first=0;
    rem_body=tui_rect_make(l.x,l.y,l.w,vis*rem_row_h);
    saved_more_w=9;
    for(int i=rem_first;i<rem_listed && i<rem_first+vis;i++) {
        const rem_entry_t *e=&rem_list[i];
        const tui_rect r=tui_rect_make(l.x,l.y+(i-rem_first)*rem_row_h,l.w-saved_more_w,rem_row_h-1);
        const uint8_t hue=REM_HUE[e->hue];
        char keys[24];
        ls_key_paint(sf,r,"",NULL,hue,rem_cursor && i==rem_cur,"widget",0);
        const tui_rect in=tui_rect_make(r.x+2,r.y+1,r.w-4,r.h-2);
        snprintf(keys,sizeof(keys),e->read?e->n==1?"1 key":"%d keys":"",e->n);
        put_lr(sf,in,in.y,e->name,keys,TUI_ATTR(hue|TUI_BRIGHT,TUI_BLACK),LS_ATTR_DIM);
        for(int k=0;k<e->n && k<(int)sizeof(e->hues) && in.h>1 && k*4+3<=in.w;k++)
            for(int y=1;y<in.h && y<3;y++)
                tui_put_str(sf,in,in.x+k*4,in.y+y,y==1?in.h>2?".-.":"[#]":"'-'",signal_ink(REM_HUE[e->hues[k]]));
        more_key(sf,tui_rect_make(l.x,r.y,l.w,r.h),saved_more_w,hue,"...",false);
    }
}
/* What is going out, drawn small under the keys. */
static void rem_air(tui_surface *sf,tui_rect r)
{
    const bool busy=tx_busy();
    const bool have=rec_watch_air(true,&air_view) && air_view.seq!=air_tx_press && rem_lit<rem.n;
    char line[80];
    if(rem_job.on) {
        const sgr_button_t *b=&rem.b[rem_job.key];
        const int n=b->steps*b->times,at=rem_job.round*b->steps+rem_job.step+1;
        if(n>1)snprintf(line,sizeof(line)," SENDING %s  %d/%d ",b->label,at,n);
        else snprintf(line,sizeof(line)," SENDING %s ",b->label);
        air_chip(sf,r,r.x,r.y,line,TUI_RED);
    } else if(feedback[0])tui_put_str(sf,r,r.x,r.y,feedback,signal_ink(TUI_YELLOW));
    if(!have || r.h<4)return;
    snprintf(line,sizeof(line),"%.3f MHz  %d dBm",air_view.freq_hz/1e6,air_view.dbm);
    tui_put_str(sf,r,r.x+r.w-(int)strlen(line),r.y,line,LS_ATTR_DIM);
    const uint32_t dur=air_view.dur_us?air_view.dur_us:1;
    air_dots(sf,tui_rect_make(r.x,r.y+1,r.w,r.h-1),&air_view,air_elapsed(&air_view,!busy),0,(uint64_t)dur*1000/(unsigned)r.w+1,0);
}
static void draw_remote(tui_surface *sf,tui_rect a)
{
    if(rem_dirty && !ls_picker_active())rem_save();
    ls_btn_t side[3];int ns=0;
    side[ns++]=(ls_btn_t){rem_edit?"DONE":"EDIT",NULL,'E',rem_edit,false};
    if(rem_edit) {
        side[ns++]=(ls_btn_t){"ADD KEY",NULL,'N',false,rem.n>=SGR_BUTTONS};
        side[ns++]=(ls_btn_t){"REMOTE","LAYOUT",'L',false,false};
    } else side[ns++]=settings_key(TX_STEP_NAME(tx_step));
    page_keys(sf,&a,"REMOTES",side,ns,NULL,false);
    const tui_rect body=body_of(a);
    page_body=body;
    page_box(sf,body,rem.name,REM_HUE[rem.hue]);
    const int air_h=body.h>=34?8:body.h>=20?5:1;
    const tui_rect g=tui_rect_make(body.x+1,body.y+1,body.w-2,body.h-2-air_h);
    rem_air(sf,tui_rect_make(body.x+2,body.y+body.h-1-air_h,body.w-4,air_h));
    memset(rem_hit,0,sizeof(rem_hit));
    rem_body=g;
    if(!rem.n) {
        const char *none="No keys yet";
        tui_put_str(sf,g,g.x+(g.w-(int)strlen(none))/2,g.y+g.h/2-4,none,LS_ATTR_DIM);
        const int w=g.w>34?30:g.w-4;
        mid_key(sf,tui_rect_make(g.x+(g.w-w)/2,g.y+g.h/2-2,w,5),0,"ADD KEY",'N',TUI_GREEN);
        return;
    }
    sgr_places_t at;
    sgr_place(&rem,&at);
    int h=g.h/at.rows;
    h=h>9?9:h<5?g.h>=5?5:g.h:h;
    const int vis=g.h/h>0?g.h/h:1;
    rem_row_h=h;
    if(at.rows>vis && ls_drag_scroll(&rem_drag,g,h,&rem_row_first,at.rows,vis))rem_free=true;
    if(rem_key_sel>=rem.n)rem_key_sel=rem.n-1;
    if(!rem_free && rem_cursor) {
        if(at.row[rem_key_sel]<rem_row_first)rem_row_first=at.row[rem_key_sel];
        if(at.row[rem_key_sel]+rem.b[rem_key_sel].h>rem_row_first+vis)rem_row_first=at.row[rem_key_sel]+rem.b[rem_key_sel].h-vis;
    }
    if(rem_row_first>at.rows-vis)rem_row_first=at.rows-vis;
    if(rem_row_first<0)rem_row_first=0;
    for(int i=0;i<rem.n;i++) {
        const sgr_button_t *b=&rem.b[i];
        const int w=b->w>rem.cols?rem.cols:b->w,row=at.row[i]-rem_row_first;
        if(row<0 || row+b->h>vis || (b->space && !rem_edit))continue;
        const int x0=g.x+g.w*at.col[i]/rem.cols,x1=g.x+g.w*(at.col[i]+w)/rem.cols;
        const tui_rect r=tui_rect_make(x0,g.y+row*h,x1-x0-(at.col[i]+w<rem.cols),b->h*h-1);
        rem_hit[i]=r;
        char value[24]="";
        const bool live=rem_job.on && rem_job.key==i,cursor=rem_cursor && i==rem_key_sel;
        if(b->space)snprintf(value,sizeof(value),"empty");
        else if(!b->steps)snprintf(value,sizeof(value),"no signal");
        else if(live)snprintf(value,sizeof(value),"SENDING");
        else if(b->steps>1)snprintf(value,sizeof(value),"%d signals",b->steps);
        else if(b->step[0].hz)snprintf(value,sizeof(value),"%.2f",b->step[0].hz/1e6);
        if((int)strlen(value)>r.w-2)value[0]=0;
        char label[24];
        snprintf(label,sizeof(label),"%.*s",r.w-2>23?23:r.w-2>0?r.w-2:0,b->space?"SPACE":b->label);
        ls_key_paint(sf,r,label,value[0]?value:NULL,b->space?TUI_WHITE:REM_HUE[b->hue],live || cursor || rem_moving==i,"widget",0);
    }
}

/* ------------------------------------------------------------ keys, taps */

static bool rem_action(char c)
{
    if(page==PG_REMOTES) {
        if(c=='N' || c=='n'){feedback[0]=0;rem_pending[0]=0;rem_new_open();return true;}
        return false;
    }
    if(page!=PG_REMOTE)return false;
    if(c=='E' || c=='e') {
        rem_edit=!rem_edit;rem_moving=-1;feedback[0]=0;rem_stop();
        rem_save();
        return true;
    }
    if(c=='N' || c=='n') {
        rem_edit=true;
        ls_picker_open("ADD KEY",rem_add_done);
        ls_picker_add("SIGNAL","Pick one you saved");ls_picker_as(LS_PICK_OPEN);
        ls_picker_add("SPACE","An empty place");ls_picker_as(LS_PICK_SET);
        return true;
    }
    if(c=='L'){rem_menu(true);return true;}
    return false;
}
static void rem_press(int i)
{
    if(rem_moving>=0) {
        sgr_move(&rem,rem_moving,i);
        rem_moving=-1;rem_key_sel=i;rem_dirty=true;feedback[0]=0;
        return;
    }
    rem_key_sel=i;
    if(rem_edit)rem_key_menu();
    else rem_send(i);
}
static bool rem_touch(int x,int y)
{
    rem_cursor=false;
    if(!tui_rect_contains(rem_body,x,y) || ls_drag_scroll_tap_is_lift(&rem_drag))return true;
    if(page==PG_REMOTES) {
        const int i=rem_first+(y-rem_body.y)/rem_row_h;
        if(i<0 || i>=rem_listed)return true;
        rem_cur=i;
        if(x>=rem_body.x+rem_body.w-saved_more_w)rem_menu(false);
        else {char path[112];rem_path_of(rem_list[i].file,path,sizeof(path));rem_open(path);}
        return true;
    }
    for(int i=0;i<rem.n;i++)if(rem_hit[i].w>0 && tui_rect_contains(rem_hit[i],x,y)){rem_press(i);break;}
    return true;
}
static bool rem_keys(ls_tk_t k)
{
    const bool nav=k==LS_TK_UP || k==LS_TK_DOWN || k==LS_TK_LEFT || k==LS_TK_RIGHT;
    if(!nav && k!=LS_TK_ENTER)return false;
    const int n=page==PG_REMOTES?rem_listed:rem.n;
    if(!n){if(k==LS_TK_ENTER){action('N');return true;}return false;}
    rem_free=false;
    if(!rem_cursor){rem_cursor=true;return true;}
    if(page==PG_REMOTES) {
        if(k==LS_TK_UP && rem_cur)rem_cur--;
        if(k==LS_TK_DOWN && rem_cur+1<n)rem_cur++;
        if(k==LS_TK_RIGHT)rem_menu(false);
        if(k==LS_TK_ENTER){char path[112];rem_path_of(rem_list[rem_cur].file,path,sizeof(path));rem_open(path);}
        return true;
    }
    if(k==LS_TK_ENTER){rem_press(rem_key_sel);return true;}
    if(k==LS_TK_LEFT && rem_key_sel)rem_key_sel--;
    if(k==LS_TK_RIGHT && rem_key_sel+1<n)rem_key_sel++;
    if(k==LS_TK_UP || k==LS_TK_DOWN) {
        sgr_places_t at;
        sgr_place(&rem,&at);
        const int from=rem_key_sel,d=k==LS_TK_UP?-1:1;
        int best=-1;
        for(int i=0;i<n;i++) {
            const int dy=(at.row[i]-at.row[from])*d,dx=abs(at.col[i]-at.col[from]);
            if(dy>0 && (best<0 || dy*8+dx<(at.row[best]-at.row[from])*d*8+abs(at.col[best]-at.col[from])))best=i;
        }
        if(best>=0)rem_key_sel=best;
    }
    return true;
}
/* BACK on a remote: out of a move, out of EDIT, then to the list. */
static bool rem_up(void)
{
    if(rem_moving>=0){rem_moving=-1;feedback[0]=0;return true;}
    if(rem_edit && rem.n){rem_edit=false;rem_save();return true;}
    return false;
}
