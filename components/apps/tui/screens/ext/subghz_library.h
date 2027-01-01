/* SAVED's side of the library (subghz_lib.h) and of an import into it
   (subghz_import.h): the task that works on the card, what the page lists,
   and where in it the page is. Part of scr_subghz.c; the drawing is
   subghz_library_ui.h. */

/* ------------------------------------------------------------ the worker

   Everything that touches the card for the library runs on one task, made
   when there is work and gone when there is none. The bench does the same
   work a little at a time, in lib_poll. */
enum { LJ_NONE, LJ_BROWSE, LJ_OPEN, LJ_START, LJ_CLOSE, LJ_LEAVE };
typedef struct { char name[SGL_NAME]; uint32_t size; bool dir; } imp_entry_t;
#define IMP_ENTRIES 400
static EXT_RAM_BSS_ATTR imp_entry_t imp_entry[IMP_ENTRIES];
static EXT_RAM_BSS_ATTR char imp_dir[SGL_PATH], lib_job_path[SGL_PATH], lib_job_into[64];
static EXT_RAM_BSS_ATTR sgi_left_t imp_left;
static int imp_entries, imp_left_out;
static bool imp_have_left;
static _Atomic int lib_job, lib_run, imp_listed;
static _Atomic bool lib_want, lib_halt;
static bool lib_away;           /* the app was closed: other apps write to the card too */

static int imp_cmp(const void *a,const void *b)
{
    const imp_entry_t *x=a,*y=b;
    return x->dir!=y->dir?y->dir-x->dir:strcasecmp(x->name,y->name);
}
static bool is_zip(const char *name)
{
    const size_t n=strlen(name);
    return n>4 && !strcasecmp(name+n-4,".zip");
}
/* The folders and the archives in imp_dir. */
static void imp_browse(void)
{
    int n=0,out=0;
    DIR *d=opendir(imp_dir);
    for(struct dirent *e;d && (e=readdir(d))!=NULL;) {
        char path[SGL_PATH+SGL_NAME];
        struct stat st;
        if(e->d_name[0]=='.' || strlen(e->d_name)>=SGL_NAME)continue;
        snprintf(path,sizeof(path),"%s/%s",imp_dir,e->d_name);
        const bool zip=is_zip(e->d_name);
#ifdef ESP_PLATFORM
        bool dir=e->d_type==DT_DIR;
        if(zip && stat(path,&st)!=0)continue;
#else
        if(stat(path,&st)!=0)continue;
        const bool dir=S_ISDIR(st.st_mode);
#endif
        if(!dir && !zip)continue;
        if(!strcasecmp(path,SAVED_ROOT))continue;       /* the library itself */
        if(n>=IMP_ENTRIES){out++;continue;}
        imp_entry_t *t=&imp_entry[n++];
        snprintf(t->name,sizeof(t->name),"%s",e->d_name);
        t->dir=dir;t->size=dir?0:(uint32_t)st.st_size;
    }
    if(d)closedir(d);
    qsort(imp_entry,(size_t)n,sizeof(imp_entry[0]),imp_cmp);
    imp_have_left=sgi_left(&imp_left);
    imp_left_out=out;imp_entries=n;
    atomic_store(&imp_listed,1);
}
static uint64_t imp_room(uint32_t *cluster)
{
#ifdef ESP_PLATFORM
    uint64_t total=0,have=0;
    *cluster=32768;
    return esp_vfs_fat_info("/sdcard",&total,&have)==ESP_OK?have:0;
#else
    *cluster=32768;
    return (uint64_t)4<<30;
#endif
}
static bool lib_once(void)
{
    switch(atomic_exchange(&lib_job,LJ_NONE)) {
    case LJ_BROWSE: imp_browse(); break;
    case LJ_OPEN:   if(!sgi_open(lib_job_path,lib_job_into[0]?lib_job_into:NULL))atomic_store(&imp_listed,2); break;
    case LJ_START:  sgi_start(); break;
    case LJ_CLOSE:  sgi_close(); break;
    case LJ_LEAVE:  sgi_close(); imp_browse(); break;
    default: break;
    }
    const bool a=sgi_step(),b=sgl_step();
    return a || b || atomic_load(&lib_job)!=LJ_NONE;
}
#ifdef ESP_PLATFORM
static void lib_task(void *arg)
{
    (void)arg;
    int64_t rest=esp_timer_get_time();
    do {
        atomic_store(&lib_want,false);
        while(!atomic_load(&lib_halt) && lib_once())
            if(esp_timer_get_time()-rest>200000){vTaskDelay(1);rest=esp_timer_get_time();}
    } while(!atomic_load(&lib_halt) && atomic_load(&lib_want));
    atomic_store(&lib_run,0);
    vTaskDeleteWithCaps(NULL);
}
#endif
static void lib_kick(void)
{
    atomic_store(&lib_want,true);
#ifdef ESP_PLATFORM
    if(atomic_load(&lib_halt) || atomic_exchange(&lib_run,1))return;
    if(sg_file_task(lib_task,"sg_lib",sg_on_card(rec_dir()))!=pdPASS)atomic_store(&lib_run,0);
#endif
}
static void lib_do(int job){atomic_store(&lib_job,job);lib_kick();}
static void lib_open(void)
{
    sgl_status_t st;
    atomic_store(&lib_halt,false);
    sgl_status(&st);
    if(st.phase!=SGL_OFF && atomic_load(&lib_run))return;       /* at work on it: where it is does not change */
    static const sgi_hooks_t HOOKS={.room=imp_room};
    sgi_hooks(&HOOKS);
    sgl_open(SAVED_ROOT,rec_dir());
    if(lib_away){lib_away=false;sgl_check_all();}
    lib_kick();
}
/* Once a frame. */
static void lib_poll(void)
{
#ifdef ESP_PLATFORM
    if(atomic_load(&lib_want) && !atomic_load(&lib_run))lib_kick();
#else
    for(int i=0;i<64 && lib_once();i++);
#endif
}
/* The app is closed: the library can wait, an import goes on. */
static void lib_leave(void)
{
    lib_away=true;
    if(!sgi_busy())atomic_store(&lib_halt,true);
}

/* ------------------------------------------------------------ what is listed */

enum { IT_NONE, IT_CAPTURE, IT_PLACE, IT_FOLDER, IT_FILE };
enum { PL_NONE, PL_CAUGHT, PL_FAVOURITE, PL_RECENT, PL_ALL, PL_IMPORT };
static EXT_RAM_BSS_ATTR char saved_dir[SGL_PATH];    /* the folder it is in, empty at the top */
static uint8_t lib_place;                            /* or one of these */
static EXT_RAM_BSS_ATTR sgl_query_t lib_q;           /* the search, the filter and the order */
static EXT_RAM_BSS_ATTR sgl_view_t lib_v;
static bool lib_tiles=true,lib_stale,lib_flat;
static uint32_t lib_gen,lib_epoch;
static int64_t lib_built;
static int lib_caps;                                 /* captures at the top of the page */
static uint8_t lib_places[6];
static int lib_places_n,lib_favourites,lib_sent;
static bool saved_picking;                           /* a remote's key is waiting for its signal */
static bool saved_marking;
static EXT_RAM_BSS_ATTR uint8_t lib_mark[SGL_FILES_MAX/8+1];
static int lib_marks;

static bool lib_filtered(void){return lib_q.band || lib_q.kind || lib_q.proto || lib_q.sendable;}
static bool lib_top(void){return !saved_dir[0] && !lib_place && !lib_q.text[0] && !lib_filtered();}
static bool lib_marked(uint16_t id){return lib_mark[id>>3]>>(id&7)&1;}
static void lib_mark_set(uint16_t id,bool on)
{
    if(lib_marked(id)==on)return;
    lib_mark[id>>3]^=(uint8_t)(1u<<(id&7));
    lib_marks+=on?1:-1;
}
static void lib_unmark(void){memset(lib_mark,0,sizeof(lib_mark));lib_marks=0;}
/* What the radios here send. */
static void lib_ranges(void)
{
    lib_q.ranges=0;
    ls_mixrf_status_t mix;
    ls_mixrf_snapshot(&mix);
    if(mix.cc) {
        static const uint32_t CC[][2]={{300000000,348000000},{387000000,464000000},{779000000,928000000}};
        for(int i=0;i<3;i++)lib_q.range[lib_q.ranges++]=(sgl_range_t){CC[i][0],CC[i][1],true,true};
    }
    const uint32_t caps=ls_lora_caps();
    if(caps)lib_q.range[lib_q.ranges++]=(sgl_range_t){ls_lora_rx_min_hz(caps),ls_lora_rx_lf_max_hz(caps),true,true};
    if(caps && ls_lora_rx_hf_max_hz(caps))lib_q.range[lib_q.ranges++]=(sgl_range_t){LS_LORA_RX_HF_MIN_HZ,ls_lora_rx_hf_max_hz(caps),true,true};
}
static int saved_base(void){return lib_caps+lib_places_n;}
static int saved_total(void){return saved_base()+lib_v.n;}
/* *at: the capture's place in the list, the place, the folder's or the file's id. */
static int saved_item(int i,int *at)
{
    if(i<0)return IT_NONE;
    if(i<lib_caps){*at=i;return IT_CAPTURE;}
    i-=lib_caps;
    if(i<lib_places_n){*at=lib_places[i];return IT_PLACE;}
    i-=lib_places_n;
    if(i>=lib_v.n || lib_epoch!=sgl_epoch())return IT_NONE;
    *at=lib_v.id[i];
    return i<lib_v.folders?IT_FOLDER:IT_FILE;
}
static bool lib_file_path(int id,char *out,size_t n)
{
    sgl_lock();
    const bool ok=lib_epoch==sgl_epoch() && (uint32_t)id<sgl_model()->files && sgl_file_path(sgl_model(),(uint16_t)id,out,n);
    sgl_unlock();
    return ok;
}
static bool lib_folder_path(int id,char *out,size_t n)
{
    sgl_lock();
    const bool ok=lib_epoch==sgl_epoch() && (uint32_t)id<sgl_model()->folders && sgl_folder_path(sgl_model(),(uint16_t)id,out,n);
    sgl_unlock();
    return ok;
}
/* The library's line on a file, if it is in it. */
static bool lib_entry(const char *path,sgl_file_t *out,uint16_t *id)
{
    sgl_lock();
    const uint16_t i=sgl_model()->folders?sgl_file_at(path):SGL_NONE;
    if(i!=SGL_NONE){*out=sgl_model()->file[i];out->mtime=sgl_when(&sgl_model()->file[i]);}
    sgl_unlock();
    if(id)*id=i;
    return i!=SGL_NONE;
}
static void lib_build(void)
{
    int was=0;
    const int kind=saved_item(saved_sel,&was);
    if(lib_epoch!=sgl_epoch()){lib_unmark();saved_marking=false;}
    sgl_lock();
    const sgl_model_t *m=sgl_model();
    sgl_status_t st;
    sgl_status(&st);
    lib_q.folder=0;
    if(saved_dir[0]) {
        const uint16_t d=sgl_folder_at(saved_dir);
        if(d!=SGL_NONE)lib_q.folder=d;
        else if(st.phase>=SGL_READING)saved_dir[0]=0;       /* it is gone */
    }
    lib_ranges();
    lib_q.what=lib_place==PL_FAVOURITE?SGV_FAVOURITE:lib_place==PL_RECENT?SGV_RECENT:lib_place==PL_ALL?SGV_ALL:SGV_FOLDER;
    if(lib_place==PL_CAUGHT)lib_v.n=lib_v.folders=0;
    else (void)sgl_view(&lib_v,&lib_q);
    lib_flat=lib_place || lib_q.text[0] || lib_filtered();
    lib_favourites=0;
    for(uint32_t i=0;i<m->files;i++)lib_favourites+=(m->file[i].flags&(SGF_FAV|SGF_DEAD))==SGF_FAV;
    uint16_t sent[SGL_RECENT];
    lib_sent=sgl_recent(sent,SGL_RECENT);
    lib_epoch=sgl_epoch();lib_gen=sgl_gen();
    sgl_unlock();
    lib_built=esp_timer_get_time();lib_stale=false;
    /* The same one stays chosen where it still is. */
    if(kind==IT_FOLDER || kind==IT_FILE)
        for(int i=0;i<lib_v.n;i++)if(lib_v.id[i]==was && (i<lib_v.folders)==(kind==IT_FOLDER)){saved_sel=saved_base()+i;break;}
}
/* The top of SAVED: a few captures, the places, then the card. */
static void lib_follow(void)
{
    const bool due=lib_gen!=sgl_gen() && (lib_v.n<300 || esp_timer_get_time()-lib_built>500000);
    if(lib_stale || due || lib_epoch!=sgl_epoch())lib_build();
    const int most=ls_tui_is_square()?0:ls_tui_is_wide()?2:3,base=saved_base();
    lib_caps=lib_place==PL_CAUGHT?s.count:lib_top()?s.count<most?s.count:most:0;
    lib_places_n=0;
    if(lib_top()) {
        if(s.count>lib_caps)lib_places[lib_places_n++]=PL_CAUGHT;
        lib_places[lib_places_n++]=PL_FAVOURITE;
        lib_places[lib_places_n++]=PL_RECENT;
        lib_places[lib_places_n++]=PL_ALL;
        if(!saved_picking)lib_places[lib_places_n++]=PL_IMPORT;
    }
    if(base && saved_sel>=base)saved_sel+=saved_base()-base;
    if(saved_sel>=saved_total())saved_sel=saved_total()?saved_total()-1:0;
    if(saved_sel<0)saved_sel=0;
}
static void lib_go(void)
{
    saved_sel=saved_first=0;saved_free=false;
    lib_stale=true;
}
static void lib_plain(void)
{
    lib_place=PL_NONE;
    lib_q.text[0]=0;lib_q.band=lib_q.kind=lib_q.proto=0;lib_q.sendable=false;
}
static void saved_cd(const char *dir)
{
    snprintf(saved_dir,sizeof(saved_dir),"%s",dir);
    lib_plain();lib_go();
    sgl_lock();
    const uint16_t d=sgl_model()->folders?dir[0]?sgl_folder_at(dir):0:SGL_NONE;
    sgl_unlock();
    if(d!=SGL_NONE)sgl_look(d);
    lib_kick();
}
/* The card changed under these: read the folders on the screen again. */
static void lib_touched(void)
{
    sgl_status_t st;
    sgl_status(&st);
    if(st.phase==SGL_OFF)return;
    sgl_look(0);
    sgl_lock();
    const uint16_t d=saved_dir[0]?sgl_folder_at(saved_dir):SGL_NONE;
    sgl_unlock();
    if(d!=SGL_NONE && d)sgl_look(d);
    lib_kick();
}
/* A key file, for the radio's own task (rec_watch_set_expander). */
static bool lib_expand(const char *path,subghz_file_t *f,int32_t *edges,int cap,char *line,size_t line_len)
{
    sgk_key_t k;
    return sgk_load(path,f,&k,edges,cap,line,line_len);
}
