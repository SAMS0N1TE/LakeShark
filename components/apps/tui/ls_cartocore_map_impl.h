#include "../../lakeshark/core/ls_mem_plain.h"
/* TUI entry points are RAM-only, nonblocking mailbox producers. The existing
 * carto-idle task owns source I/O, rendering and deferred close/recovery. */
typedef struct {
    double lat,lon; unsigned z,serial; int cols,rows; bool braille,labels;
    bool pixels; int tcols,trows,pw,ph; /* picture mode: planes cols x rows, names in a tcols x trows grid */
    bool crisp;
    int16_t rx,ry;
} map_request;
static int16_t ui_rx,ui_ry;
void ls_carto_map_receiver(int dx,int dy) { ui_rx=dx;ui_ry=dy; }
static bool ui_crisp;
void ls_carto_map_crisp(bool crisp) { ui_crisp = crisp; }
static EXT_RAM_BSS_ATTR struct {
    map_request request,completed;
    char path[256]; bool select,follow,source_ready,fit_pending,frame_ready;
    double lat,lon; unsigned z,lo,hi,epoch;
    int64_t retry_after;
} map_mail;
static atomic_int zoom_hint;
void ls_carto_zoom_hint(int dir) { atomic_store(&zoom_hint,dir); }

/* Warm a single centre tile after publication, outside view_lock. The
   decoder and the cell directory are still owned by the worker. */
static void map_warm(const map_request *r,int dir)
{
    render_state *s=shown;
    int z=(int)r->z+dir;
    if(!dir || !s || !s->idle_arena.size || !s->decoded.data || z<0 || z>22 ||
       z<(int)s->map.zmin || z>(int)s->map.zmax || s->tiles.pending) return;
    uint32_t x=(uint32_t)((s->left+r->cols)*((int64_t)1<<z)>>(8+r->z));
    uint32_t y=(uint32_t)((s->top+r->rows*2)*((int64_t)1<<z)>>(8+r->z));
    if(x>=(1u<<z) || y>=(1u<<z)) return;
    uint64_t off;uint32_t len;
    if(cc_ctile_locate(&s->map,z,x,y,&off,&len)<=0) return;
    if(s->map.cellset) {
        cc_renderer_invalidate(&s->renderer);
        s->arena.used=s->renderer.mark;
    }
    cc_str tile;
    size_t mark=s->idle_arena.used;
    int ok=cc_ctile_source_tile(&s->map,off,len,&s->idle_arena,&s->decoded,&tile);
    s->idle_arena.used=mark;
    ls_map_trace("warm z",z,ok);
}
static void map_invalidate_frame(void) { map_mail.frame_ready=false; } /* view_lock held */
/* Pictures for MAP's CartoCore view: one dot per picture pixel, painted by
   cc_pixels_rgb565 into the back buffer and swapped under frame_take. The UI
   copies the front one out, so neither side writes what the other reads. */
static EXT_RAM_BSS_ATTR struct {
    uint16_t *buf[2]; size_t cap[2]; unsigned front,serial,epoch,request; int w,h; double lat,lon; unsigned z; bool valid,cells,covered;
    bool has_tiles;
    int degraded; /* tiles drawn from a coarser zoom, 1000: the whole picture */
    size_t count,back_count; ls_carto_label names[LS_CARTO_LABEL_MAX],back_names[LS_CARTO_LABEL_MAX];
} pix;
static EXT_RAM_BSS_ATTR cc_pixel_style pix_style; /* worker only */
static EXT_RAM_BSS_ATTR cc_pixel_style requested_style; /* view_lock */
static bool ui_cells,ui_covered,ui_has_tiles;
static int ui_degraded;
static unsigned ui_frame_generation;
static atomic_bool pix_style_set;
static uint16_t (*pix_shades)[256];
static uint32_t pix_render_us; /* the last picture, raster to publish */
static uint32_t pix_raster_us,pix_paint_us; /* its two halves: decode + raster, then paint + publish */
static bool pix_commit(render_state *s,const map_request *r);
/* MAP left: the pictures go back to PSRAM. Worker only. */
static uint16_t *pix_spare; static size_t pix_spare_cap;    /* for the one in front, while it is on show in another size */
static void pix_release(void) {
    heap_caps_free(pix_shades);pix_shades=NULL;pix_style.shades=NULL;
    while(!frame_take()) vTaskDelay(1);
    for(unsigned i=0;i<2;i++) { heap_caps_free(pix.buf[i]);pix.buf[i]=NULL;pix.cap[i]=0; }
    pix.valid=false;pix.count=0;frame_give();
    heap_caps_free(pix_spare);pix_spare=NULL;pix_spare_cap=0;
}
/* Both buffers of a picture of `need` bytes, the one behind first. The one in front is on
   show when there is a picture: its successor is put by, and taken at the next picture.
   False: there is no piece that long for the one behind. Worker only. */
static bool pix_buffers(size_t need) {
    const unsigned back=pix.front^1;
    if(pix.cap[back]<need) {
        const bool put_by=pix_spare_cap>=need;
        uint16_t *p=put_by?pix_spare:ls_mem_plain(heap_caps_malloc(need,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(!p) return false;
        heap_caps_free(pix.buf[back]);pix.buf[back]=p;pix.cap[back]=need;
        if(put_by) { pix_spare=NULL;pix_spare_cap=0; }
    }
    if(pix.cap[pix.front]<need && pix_spare_cap<need) {
        heap_caps_free(pix_spare);
        pix_spare=ls_mem_plain(heap_caps_malloc(need,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        pix_spare_cap=pix_spare?need:0;
    }
    return true;
}
/* The arena takes the longest piece of memory there is, and in what was left no buffer had
   place: 1.3 MB free, 245 KB in one piece, 366 KB wanted. Trying again in the same arena
   never ends. So the arena goes, the buffers are taken first, and the worker plans the arena
   anew with what is free then. At most every ten seconds. */
static bool pix_short;
static bool pix_make_way(size_t need) {
    static int64_t next;const int64_t now=esp_timer_get_time();
    if(!pix_short || !shown || now<next) return false;
    next=now+10000000;pix_short=false;
    release(shown);shown=NULL;
    const bool ok=pix_buffers(need);
    printf("carto MAP: %s for the picture, the arena is planned again\n",ok?"room":"no room");
    return true;
}
/* The page has two pictures of its own, in one piece of 749 KB on a T-Display. The worker that
   gives it that piece is this one, and it opened the map first: the arena took the longest
   piece, and the page stood at LOADING for good behind an engine that had drawn everything.
   So both sides get their buffers before the arena is planned. False: there is no room.
   own: what was taken here, and no more than the four pictures can be (other tasks take memory
   at the same time). need: 0 for the text looks, which have none on this side. */
static bool picture_first(size_t need,size_t *own) {
    const size_t before=heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    const bool room=ls_map_buffers_now() && (!need || (pix_buffers(need) && (pix.cap[pix.front]>=need || pix_spare)));
    const size_t after=heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    const size_t most=4*need+256u*1024u;
    *own+=before>after?before-after:0;
    if(*own>most) *own=most;
    return room;
}
/* A plan is arithmetic on two numbers, the free total and the longest piece, and MAP needs ten
   pieces: four different ones have failed after a good plan, and the next try planned the same
   again. So when a try fails, everything it took goes back and all pieces of the smallest map
   are really taken, and then the arena and the tiles grow. */
typedef struct { size_t size; void **to; void *p; } carto_piece;
enum { PIECE_EDGE=64 };  /* so much less, or a hole of just this size is passed over */
static void *piece_take(size_t n) { return ls_mem_plain(heap_caps_aligned_alloc(16,n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)); }
static void piece_first(carto_piece *list,unsigned i) { const carto_piece t=list[i];for(;i;i--) list[i]=list[i-1];list[0]=t; }
/* Longest first; the piece that finds no place goes to the front and it starts again. All or
   nothing, and the list is left in the order that worked. */
static bool pieces_place(carto_piece *list,unsigned n,unsigned rounds,unsigned *tries) {
    while(rounds--) {
        unsigned i=0;
        while(++*tries,(list[i].p=piece_take(list[i].size)) && ++i<n) {}
        if(i==n) return true;
        for(unsigned k=0;k<i;k++) { heap_caps_free(list[k].p);list[k].p=NULL; }
        if(!i) return false;            /* no place even alone */
        piece_first(list,i);
    }
    return false;
}
/* The arena and the tiles again, as large as they really fit: the tiles give way until the
   arena has 2 MB. */
static bool pieces_grow(carto_pieces *m,size_t cold_most,size_t decoded_most) {
    const size_t step=256u*1024u;const uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    size_t best_cold=0,best_decoded=0;
    for(int final=0;final<2;final++) {
        for(size_t d=final?best_decoded:decoded_most;d>=CARTO_LEAN_DECODED_MIN;d-=step) {
            void *tiles=piece_take(d-PIECE_EDGE),*cold=NULL;size_t c=0;
            if(tiles) {
                const size_t keep=CARTO_PSRAM_RESERVE_LEAN+step,free_now=heap_caps_get_free_size(caps);
                c=heap_caps_get_largest_free_block(caps);
                if(c>cold_most) c=cold_most;
                if(c>(free_now>keep?free_now-keep:0)) c=free_now>keep?free_now-keep:0;
                if(c<CARTO_LEAN_COLD_MIN) c=CARTO_LEAN_COLD_MIN;
                for(c=c/step*step;c>=CARTO_LEAN_COLD_MIN && !(cold=piece_take(c-PIECE_EDGE));) c-=step;
            }
            if(cold && final) { m->decoded=tiles;m->decoded_size=d-PIECE_EDGE;m->cold=cold;m->cold_size=c-PIECE_EDGE;return true; }
            if(cold && c>best_cold) { best_cold=c;best_decoded=d; }
            heap_caps_free(cold);heap_caps_free(tiles);
            if(best_cold>=2u*CARTO_MIB || (final && d==best_decoded)) break;
        }
        if(!best_cold) break;
    }
    return false;
}
/* One line for each time it was tried. */
static bool place_said(const char *how,const carto_pieces *m,unsigned tries,int64_t began) {
    printf("carto MAP: %s, arena %zu tiles %zu, %u tries, %u us, %zu free\n",how,m->cold_size,m->decoded_size,
           tries,(unsigned)(esp_timer_get_time()-began),heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    return m->state!=NULL;
}
/* need: one picture, 0 in the text looks. True: create_placed is ready for create(), the
   pictures and the page's buffers are there. False: nothing of it is held. Worker only. */
static bool carto_place(int cols,int rows,size_t need) {
    const uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;const size_t cells=(size_t)cols*rows;
    cc_ctile map;if(!open_map(&map)) return false;
    const bool v7=(map.source?map.source->header[8]:map.bytes.data[8])==7;
    /* the page has its own copy of the picture on show */
    while(!frame_take()) vTaskDelay(1);
    for(unsigned i=0;i<2;i++) { heap_caps_free(pix.buf[i]);pix.buf[i]=NULL;pix.cap[i]=0; }
    pix.valid=false;pix.count=0;frame_give();
    heap_caps_free(pix_spare);pix_spare=NULL;pix_spare_cap=0;
    ls_map_buffers_drop();
    carto_pieces m={0};void *picture[2]={0},*later[3]={0},*page[LS_MAP_BUFFERS]={0};size_t paged[LS_MAP_BUFFERS];
    carto_piece list[12+LS_MAP_BUFFERS];unsigned n=0;size_t sum=0;
    list[n++]=(carto_piece){CARTO_LEAN_COLD_MIN-PIECE_EDGE,&m.cold,NULL};
    list[n++]=(carto_piece){CARTO_LEAN_DECODED_MIN-PIECE_EDGE,&m.decoded,NULL};
    list[n++]=(carto_piece){cells*sizeof(cc_cell),&m.cells,NULL};
    list[n++]=(carto_piece){cc_renderer_hot_bytes(cols,rows),&m.hot,NULL};
    list[n++]=(carto_piece){sizeof(render_state),&m.state,NULL};
    list[n++]=(carto_piece){64u*1024u,&later[2],NULL};      /* card blocks, shades: taken while it draws */
    for(unsigned i=0;i<2;i++)
        if(need) list[n++]=(carto_piece){need,&picture[i],NULL};
        else if(frames[i].capacity<cells) list[n++]=(carto_piece){cells*sizeof(tui_cell),&later[i],NULL};
    for(unsigned i=0;i<LS_MAP_BUFFERS;i++) {
        paged[i]=ls_map_buffer_wants(i);                /* once: the page may be turned while this runs */
        if(paged[i]) list[n++]=(carto_piece){paged[i],&page[i],NULL};
    }
    for(unsigned i=0;i<n;i++) sum+=list[i].size;
    for(unsigned i=1;i<n;i++) for(unsigned k=i;k && list[k].size>list[k-1].size;k--) { const carto_piece t=list[k];list[k]=list[k-1];list[k-1]=t; }
    /* the rest of the board keeps its half megabyte, also while this looks for places */
    const int64_t began=esp_timer_get_time();
    const size_t free_now=heap_caps_get_free_size(caps),largest=heap_caps_get_largest_free_block(caps);
    static int64_t failed_at;static size_t failed_free,failed_largest,refused_free;
    if(failed_at && began-failed_at<3000000 && free_now==failed_free && largest==failed_largest) return false;
    failed_at=0;
    unsigned tries=0;const carto_pieces none={0};
    if(free_now<sum+CARTO_PSRAM_RESERVE_LEAN || !pieces_place(list,n,3*n,&tries)) {
        failed_at=began;failed_free=free_now;failed_largest=largest;
        /* The outlines that stand in for a map are 1.5 MB, loaded after the first refusal: they kept
           the next try from fitting. They go first, and come back when there is no place without
           them either, once for the same memory. */
        const size_t shapes=ls_globe_bytes();
        if(shapes && free_now+shapes>refused_free+256u*1024u) {
            ls_globe_away(8000);
            return place_said("the outlines go first",&none,tries,began);
        }
        if(!shapes) { refused_free=free_now;ls_globe_away(0); }
        return place_said("no place for the smallest map",&none,tries,began);
    }
    refused_free=0;ls_globe_away(0);
    for(unsigned i=0;i<n;i++) *list[i].to=list[i].p;
    heap_caps_free(m.cold);heap_caps_free(m.decoded);m.cold=m.decoded=NULL;
    m.cold_size=CARTO_LEAN_COLD_MIN-PIECE_EDGE;m.decoded_size=CARTO_LEAN_DECODED_MIN-PIECE_EDGE;
    if(!pieces_grow(&m,v7?(map.cellset?CARTO_CELLS_COLD:16u*CARTO_MIB):CARTO_FILE_COLD,map.cellset?CARTO_MIB:768u*1024u)) {
        /* The heap rounds up what it looks for: a hole just left can be too short for the very same
           piece. All of it once more in the order that worked. */
        for(unsigned i=0;i<n;i++) { heap_caps_free(*list[i].to);*list[i].to=NULL; }
        if(!pieces_place(list,n,1,&tries)) return place_said("another task took a place",&none,tries,began);
        for(unsigned i=0;i<n;i++) *list[i].to=list[i].p;
    }
    for(unsigned i=0;i<LS_MAP_BUFFERS;i++) if(page[i]) ls_map_buffer_put(i,page[i],paged[i]);
    for(unsigned i=0;i<3;i++) heap_caps_free(later[i]);
    if(need) for(unsigned i=0;i<2;i++) { pix.buf[i]=picture[i];pix.cap[i]=need; }
    create_placed=m;
    return place_said("placed piece by piece",&m,tries,began);
}
/* The page asked later, with the arena already there: the arena makes way for it as well. */
static void page_make_way(void) {
    static int64_t next;const int64_t now=esp_timer_get_time();
    if(!shown || !ls_map_buffers_short() || now<next) return;
    next=now+10000000;
    release(shown);shown=NULL;
    printf("carto MAP: %s for the page, the arena is planned again\n",ls_map_buffers_now()?"room":"no room");
}
static EXT_RAM_BSS_ATTR ls_carto_label map_labels[LS_CARTO_LABEL_MAX];
static size_t map_label_count;
static int feature_name(ls_carto_label *l,const cc_feature *f) {
    size_t at=0;int k=0;
    while(at<f->name.size && k<(int)sizeof(l->text)-1) {
        uint32_t c=f->name.data[at++];unsigned extra=c>=0xf0?3:c>=0xe0?2:c>=0xc0?1:0;
        if(extra) { c&=0x3f>>extra; while(extra-- && at<f->name.size) c=(c<<6)|(f->name.data[at++]&63); }
        l->text[k++]=c>=32 && c!=127?tui_cell_codepoint_byte(c):'?';
    }
    l->text[k]=0;
    return k;
}

/* Regional views can have hundreds of towns in a single tile. Choose
   before screen-spacing and publication caps. CTILE has a place class
   but no population. Within a local area keep the source's first city
   in that class instead of breaking the tie with a hash of its text. */
static size_t regional_name(const render_state *s,const map_request *r,ls_carto_label *out,
                            size_t n,int x,int y) {
    const cc_scene *sc=&s->renderer.scene;
    const int w=s->cols*2,h=s->rows*4,radius=16<<(s->z-8);
    if(x<0 || y<0 || x>=w || y>=h) return n;
    const cc_feature *city=NULL;
    int best=INT_MAX;
    for(unsigned pr=0;pr<16 && best>radius*radius;pr++) {
        for(const cc_feature *f=sc->labels_indexed?sc->label_first[1][pr]:sc->first[pr];f;
            f=sc->labels_indexed?f->label_next:f->next) {
            cc_point a=f->anchor;
            if(f->label_class!=1 || !f->name.size || a.x<0 || a.y<0 || a.x>=w || a.y>=h) continue;
            int dx=a.x-x,dy=a.y-y,d=dx*dx+dy*dy;
            if(d>=best) continue;
            city=f;best=d;
            if(d<=radius*radius) break;
        }
    }
    if(!city) return n;
    static EXT_RAM_BSS_ATTR ls_carto_label name;
    int k=feature_name(&name,city);
    if(!k) return n;
    size_t i=0;
    while(i<n && strcmp(out[i].text,name.text)) i++;
    if(i==n) {
        if(n<LS_CARTO_LABEL_MAX) n++;
        else { do { i--; } while(i && !out[i].label_class); }
    }
    name.x=city->anchor.x*(r->pixels?r->tcols:r->cols)/w-k/2;
    name.y=city->anchor.y*(r->pixels?r->trows:r->rows)/h;
    name.label_class=0;name.attr=TUI_WHITE|TUI_BRIGHT;
    out[i]=name;
    return n;
}

static size_t regional_names(const render_state *s,const map_request *r,ls_carto_label *out,size_t n) {
    if(s->z<8 || s->z>11) return n;
    int x=s->cols,y=s->rows*2;
    n=regional_name(s,r,out,n,x,y);
    if(r->rx || r->ry) n=regional_name(s,r,out,n,x+r->rx,y+r->ry);
    return n;
}
/* Called with view_lock held, on the worker. Text spaces retain their plate. */
static void map_collect_labels(render_state *state) {
    const cc_cell *cells=state->cells;int cols=state->cols,rows=state->rows;
    map_label_count=0;
    for(int y=0;y<rows;y++) for(int x=0;x<cols;) {
        const cc_cell *c=&cells[y*cols+x];
        if(c->codepoint<=32 || c->codepoint>=0x2580) { x++;continue; }
        int start=x;
        while(x<cols && cells[y*cols+x].codepoint>=32 && cells[y*cols+x].codepoint<0x2580 &&
              cells[y*cols+x].fg==c->fg && cells[y*cols+x].bg==c->bg) x++;
        int n=x-start;
        while(n>0 && cells[y*cols+start+n-1].codepoint==32) n--;
        if(!n || n>=128 || map_label_count>=LS_CARTO_LABEL_MAX) continue;
        ls_carto_label *l=&map_labels[map_label_count++];
        l->x=start;l->y=y;l->attr=carto_attr(*c);
        /* Shown as cells (Cyrillic its own, other letters folded); matched against
         * the engine's names in the UTF-8 they are stored in, so a name with
         * Polish letters still finds its class. */
        static EXT_RAM_BSS_ATTR char utf8[128*4];
        size_t u=0;
        for(int k=0;k<n;k++) {
            uint32_t cp=cells[y*cols+start+k].codepoint;
            l->text[k]=cp!=127?tui_cell_codepoint_byte(cp):'?';
            if(cp<0x80) utf8[u++]=(char)cp;
            else if(cp<0x800) { utf8[u++]=(char)(0xC0|cp>>6);utf8[u++]=(char)(0x80|(cp&63)); }
            else if(cp<0x10000) { utf8[u++]=(char)(0xE0|cp>>12);utf8[u++]=(char)(0x80|((cp>>6)&63));utf8[u++]=(char)(0x80|(cp&63)); }
            else { utf8[u++]=(char)(0xF0|cp>>18);utf8[u++]=(char)(0x80|((cp>>12)&63));utf8[u++]=(char)(0x80|((cp>>6)&63));utf8[u++]=(char)(0x80|(cp&63)); }
        }
        l->text[n]=0;
        unsigned index=cc_index16(c->fg);
        l->label_class=index==14?3:index==11?4:2;
        /* Preserve engine metadata before the clean terrain render clears it.
         * Hash lookup is bounded by the existing label table; no extra arena. */
        const cc_planes *p=&state->renderer.planes;
        for(unsigned rank=1;rank<=5 && p->label_capacity;rank++) {
            uint64_t h=UINT64_C(14695981039346656037)^rank;
            for(size_t k=0;k<u;k++) h=(h^(uint8_t)utf8[k])*UINT64_C(1099511628211);
            size_t slot=(size_t)h&(p->label_capacity-1);
            for(size_t tries=0;tries<p->label_capacity && p->label_seen[slot];tries++) {
                const cc_feature *f=p->label_seen[slot];
                if(f->label_class==rank && f->name.size==u && !memcmp(f->name.data,utf8,u)) {
                    l->label_class=rank;break;
                }
                slot=(slot+1)&(p->label_capacity-1);
            }
        }
    }
}
static atomic_bool map_wanted;
static atomic_uint map_epoch;
static bool map_worker_session; /* worker-owned, includes cancelled opens */
static atomic_int map_status; /* 0 opening, 1 ready, -1 failed, -2 absent, -3 memory */
static EXT_RAM_BSS_ATTR char map_worker_path[256]; /* sole idle worker */

static EXT_RAM_BSS_ATTR char map_files[32][128];
static size_t map_file_count;
static EXT_RAM_BSS_ATTR ls_carto_label ui_names[LS_CARTO_LABEL_MAX];
static size_t ui_name_count;
static bool ui_map_drawn,ui_map_fresh;
static tui_rect ui_map_area;
bool ls_carto_map_fresh(void) { return ui_map_fresh; }
size_t ls_carto_map_labels(ls_carto_label *labels,size_t cap,int cols,int rows) {
    size_t n=ui_map_fresh && cols==ui_map_area.w && rows==ui_map_area.h?ui_name_count:0;
    if(n>cap) n=cap;
    memcpy(labels,ui_names,n*sizeof(*labels));return n;
}
/* The names of the picture on screen, fresh or not: MAP moves them with the
   picture while the next one renders, where they used to blink out on
   every pan step. */
size_t ls_carto_map_labels_held(ls_carto_label *labels,size_t cap,int cols,int rows) {
    size_t n=ui_map_drawn && cols==ui_map_area.w && rows==ui_map_area.h?ui_name_count:0;
    if(n>cap) n=cap;
    memcpy(labels,ui_names,n*sizeof(*labels));return n;
}
size_t ls_carto_map_files(char (*paths)[128],size_t cap) {
    if(!file_lock || xSemaphoreTake(file_lock,0)!=pdTRUE) return 0;
    size_t n=map_file_count<cap?map_file_count:cap;
    memcpy(paths,map_files,n*sizeof(map_files[0]));xSemaphoreGive(file_lock);return n;
}
/* What the card can draw, for the way back from a view it cannot: one bit
   per downloaded z8 cell and the bounds of each map file. Read with the map
   files, when MAP opens or changes source. file_lock. */
static EXT_RAM_BSS_ATTR uint8_t have_cells[8192];
static EXT_RAM_BSS_ATTR float have_box[32][4]; /* west, south, east, north */
static uint8_t have_box_lo[32]; /* the lowest zoom each map file draws */
/* The lowest zoom the cells catalog draws, once a cells source has been
   opened (0 until then). Below it, and below a map file's own lowest zoom,
   the card does not hold the view: MAP zooms out onto the world tiles. */
static atomic_uint cells_lo;
static size_t have_boxes;
static void have_scan(void) {
    memset(have_cells,0,sizeof(have_cells));have_boxes=0;
    /* US states and world regions: both folders' cells are drawn. */
    static const char *const dirs[2]={"/sdcard/maps/cells","/sdcard/maps/world/cells"};
    for(unsigned k=0;k<2;k++) {
        DIR *d=opendir(dirs[k]);struct dirent *e;
        if(!d) continue;
        while((e=readdir(d))) {
            unsigned x,y;int end=0;
            if(sscanf(e->d_name,"8-%u-%u.ctile%n",&x,&y,&end)!=2 || !end || e->d_name[end] || x>=256 || y>=256) continue;
            /* Only cells the active catalog lists: CartoCore reads no other, so
               an older download left on the card must not send MAP's view to
               an engine that draws nothing there (decided here from the list,
               never from a frame that is still rendering). */
            char path[80];snprintf(path,sizeof(path),"%s/%.40s",dirs[k],e->d_name);
            if(cells_file_listed(1u+x*256u+y,path)) have_cells[(x*256u+y)/8u]|=(uint8_t)(1u<<((x*256u+y)%8u));
        }
        closedir(d);
    }
    for(size_t i=0;i<map_file_count && have_boxes<32;i++) {
        uint8_t h[64];struct stat st;
        if(!strcmp(map_files[i],"/sdcard/maps/cells") || stat(map_files[i],&st)) continue;
        FILE *f=fopen(map_files[i],"rb");size_t got=f?fread(h,1,sizeof(h),f):0;if(f) fclose(f);
        double w,s,e2,n;
        if(!cc_ctile_header_check(h,got,st.st_size) || !carto_bounds(h,&w,&s,&e2,&n)) continue;
        have_box_lo[have_boxes]=h[28];have_box[have_boxes][0]=(float)w;have_box[have_boxes][1]=(float)s;have_box[have_boxes][2]=(float)e2;have_box[have_boxes++][3]=(float)n;
    }
}
static double have_merc(double lat) { return (1.0-asinh(tan(lat*3.14159265358979323846/180.0))/3.14159265358979323846)/2.0*256.0; }
/* 2: a downloaded cell or a map file lies under (lat,lon), and *lo is the
   lowest zoom one of them draws. 1: none does, and (*nlat,*nlon) is the
   nearest place one does. 0: the card has no map. -1: not known this frame.
   Never waits. */
int ls_carto_map_nearest_lo(double lat,double lon,double *nlat,double *nlon,unsigned *lo) {
    if(!file_lock || fabs(lat)>85.0 || xSemaphoreTake(file_lock,0)!=pdTRUE) return -1;
    const double px=(lon+180.0)/360.0*256.0,py=have_merc(lat);
    int result=0;double best=1e30;unsigned low=99;
    for(size_t i=0;i<have_boxes;i++) {
        const float *b=have_box[i];
        const double clon=lon<b[0]?b[0]:lon>b[2]?b[2]:lon,clat=lat<b[1]?b[1]:lat>b[3]?b[3]:lat;
        if(clon==lon && clat==lat) { result=2;if(have_box_lo[i]<low) low=have_box_lo[i];continue; }
        if(result==2) continue;
        double dx=fabs((clon+180.0)/360.0*256.0-px),dy=have_merc(clat)-py;if(dx>128)dx=256-dx;
        if(dx*dx+dy*dy<best) { best=dx*dx+dy*dy;*nlat=(b[1]+b[3])/2;*nlon=(b[0]+b[2])/2;result=1; }
    }
    const unsigned hx=(unsigned)px,hy=(unsigned)py;
    if(hx<256 && hy<256 && (have_cells[(hx*256u+hy)/8u]&(1u<<((hx*256u+hy)%8u)))) {
        result=2;if(cells_lo<low) low=cells_lo;
    }
    for(unsigned k=0;k<8192 && result!=2;k++) {
        if(!have_cells[k]) continue;
        for(unsigned bit=0;bit<8;bit++) if(have_cells[k]&(1u<<bit)) {
            const unsigned x=(k*8u+bit)/256u,y=(k*8u+bit)%256u;
            double dx=fabs(x+0.5-px),dy=y+0.5-py;if(dx>128)dx=256-dx;
            if(dx*dx+dy*dy<best) {
                best=dx*dx+dy*dy;result=1;
                *nlon=(x+0.5)/256.0*360.0-180.0;
                *nlat=atan(sinh(3.14159265358979323846*(1.0-2.0*(y+0.5)/256.0)))*180.0/3.14159265358979323846;
            }
        }
    }
    if(lo) *lo=result==2?low:0;
    xSemaphoreGive(file_lock);return result;
}
int ls_carto_map_nearest(double lat,double lon,double *nlat,double *nlon) { return ls_carto_map_nearest_lo(lat,lon,nlat,nlon,NULL); }
unsigned ls_carto_map_cells_lo(void) { return cells_lo; }
static atomic_bool have_scan_wanted;
static atomic_uint have_scan_serial;
void ls_carto_map_scan_request(void) { atomic_store(&have_scan_wanted,true); }
unsigned ls_carto_map_scan_serial(void) { return atomic_load(&have_scan_serial); }
static void map_scan_files(void) {
    /* A request arriving during the walk must survive until the next
       pass. Readers try the inventory lock, leaving the view writable. */
    atomic_store(&have_scan_wanted,false);
    cells_lists_load();
    xSemaphoreTake(file_lock,portMAX_DELAY);
    map_file_count=0;
    struct stat cst; /* downloaded states first: TILES > STATES */
    if(!stat("/sdcard/maps/cells/catalog.ccm",&cst) || !stat("/sdcard/maps/cells/index.cci",&cst))
        snprintf(map_files[map_file_count++],sizeof(map_files[0]),"/sdcard/maps/cells");
    DIR *d=opendir("/sdcard/maps");struct dirent *e;
    if(d) {
        while((e=readdir(d)) && map_file_count<32) {
            size_t n=strlen(e->d_name);
            if(n<=6 || n+14>sizeof(map_files[0]) || strcasecmp(e->d_name+n-6,".ctile")) continue;
            snprintf(map_files[map_file_count++],sizeof(map_files[0]),"/sdcard/maps/%s",e->d_name);
        }
        closedir(d);
    }
    have_scan();
    atomic_fetch_add(&have_scan_serial,1);
    xSemaphoreGive(file_lock);
}

const char *ls_carto_map_status(void) {
    int status=ls_carto_map_short()?-3:atomic_load(&map_status);
    return status==-3?"Making room for the map":status==-2?"No map installed":status<0?"CartoCore map unavailable":"opening map...";
}
bool ls_carto_map_prepare(double *lat,double *lon,unsigned *z) {
    if(!view_lock || xSemaphoreTake(view_lock,0)!=pdTRUE) return false;
    if(!atomic_exchange(&map_wanted,true)) {
        atomic_fetch_add(&map_epoch,1);map_mail.request.cols=0;map_mail.retry_after=0;
        map_mail.request.lat=*lat;map_mail.request.lon=*lon;map_mail.request.z=*z;
        atomic_store(&map_status,0);
    }
    bool ready=map_mail.source_ready && map_prepared && map_mail.epoch==atomic_load(&map_epoch);
    if(ready) {
        if(map_mail.fit_pending) {
            *lat=map_mail.lat;*lon=map_mail.lon;*z=map_mail.z;map_mail.fit_pending=false;
        }
        if(*z<map_mail.lo) *z=map_mail.lo;
        if(*z>map_mail.hi) *z=map_mail.hi;
    }
    xSemaphoreGive(view_lock);return ready;
}
/* MAP's STYLE over CartoCore frames (2026-10-20: the CartoCore views ignored
   it, so NIGHT and the night-vision tints only worked in FIELD). Colours are
   the theme's 16, so a style is a remap of each cell as it is copied out. */
static uint8_t carto_style_tint;    /* 0, or the one TUI colour everything takes */
static uint8_t carto_style_ground;  /* 0 theme, 1 dark, 2 light (PAPER) */
void ls_carto_map_style(uint8_t tint,uint8_t ground) { carto_style_tint=tint&7; carto_style_ground=ground; }
static uint8_t carto_style_attr(uint8_t a) {
    uint8_t fg=TUI_ATTR_FG(a), bg=TUI_ATTR_BG(a);
    if(carto_style_tint) {
        /* night vision: one hue, bright where the map is bright, on black */
        fg=(uint8_t)(carto_style_tint|(fg&TUI_BRIGHT || (fg&7)==TUI_WHITE?TUI_BRIGHT:0));
        if((a&0x0F)==TUI_BLACK) fg=TUI_BLACK;
        bg=TUI_BLACK;
    } else if(carto_style_ground==1) {
        bg&=7;                        /* fills drop to their dim shade */
        if(bg==TUI_WHITE) bg=TUI_BLACK;
    } else if(carto_style_ground==2) {
        /* PAPER: dark ink on a light ground */
        if(bg==TUI_BLACK || (bg&7)==TUI_WHITE) bg=TUI_WHITE;
        fg&=7;
        if(fg==TUI_WHITE || fg==TUI_YELLOW) fg=TUI_BLACK;
        if(fg==bg) fg=TUI_BLACK;
    }
    return TUI_ATTR(fg,bg);
}
/* The last frame moved, and in dots scaled, to the view while the next one
   renders: view dot x shows frame dot ax + x * k (a dot is a world pixel at
   256 a tile). Copying the screen as it was instead kept the map where the
   last frame had it, under markers already at the new view, with the last
   frame's markers and names baked into it. */
static bool ui_warp_ok;
static double ui_warp_ax,ui_warp_ay,ui_warp_k;
bool ls_carto_map_held_warp(double *ax,double *ay,double *k) {
    if(!ui_warp_ok) return false;
    *ax=ui_warp_ax;*ay=ui_warp_ay;*k=ui_warp_k;return true;
}
/* The view's middle in world dots, from MAP (which has the projection): no
   maths library on this side of the boundary (bench/tools/test_carto_stack.py). */
static struct { double lat,lon,x,y; unsigned z; bool set; } ui_view_dot;
void ls_carto_map_view_dot(double lat,double lon,unsigned z,double x,double y) {
    ui_view_dot.lat=lat;ui_view_dot.lon=lon;ui_view_dot.z=z;ui_view_dot.x=x;ui_view_dot.y=y;ui_view_dot.set=true;
}
static int held_floor(double v) { const int i=(int)v; return i-(v<(double)i); }
static bool held_dots(tui_cell c) { return c.ch>=0x2800 && c.ch<=0x28ff; }
/* Each column's two dots and middle in the old frame, worked out once a frame:
   doubles are done in software on the P4, eight a cell cost 10 ms. */
#define HELD_COLS_MAX 160
static EXT_RAM_BSS_ATTR int held_x[HELD_COLS_MAX*3];
static void held_moved(tui_surface *sf,tui_rect area,const carto_frame *f,unsigned z) {
    static const uint8_t BIT[4][2]={{0,3},{1,4},{2,5},{6,7}};
    const int dz=(int)f->z-(int)z,cols=f->cols,rows=f->rows,pw=cols*2,ph=rows*4;
    const double k=dz>=0?(double)(1u<<dz):1.0/(double)(1u<<-dz),ws=256.0*(double)(1u<<f->z);
    /* view dot x shows frame dot ax + x * k */
    double ax=(ui_view_dot.x-area.w)*k-(double)f->left;
    if(ax>ws/2) ax-=ws;
    if(ax<-ws/2) ax+=ws;
    double ay=(ui_view_dot.y-area.h*2)*k-(double)f->top;
    if(!dz) { ax=held_floor(ax+0.5);ay=held_floor(ay+0.5); }
    ui_warp_ax=ax;ui_warp_ay=ay;ui_warp_k=k;ui_warp_ok=true;
    /* The first cell may be water or park. Newly exposed edges always
       take the selected ground until the replacement frame arrives. */
    const uint8_t ground=carto_style_attr(TUI_ATTR(TUI_BLACK,TUI_BLACK));
    const int across=area.w;
    for(int start=0;start<across;start+=HELD_COLS_MAX) {
        const int stop=start+HELD_COLS_MAX<across?start+HELD_COLS_MAX:across;
        for(int x=start;x<stop;x++) {
            held_x[(x-start)*3]=held_floor(ax+(x*2+0.5)*k);held_x[(x-start)*3+1]=held_floor(ax+(x*2+1.5)*k);
            held_x[(x-start)*3+2]=held_floor(ax+(x*2+1)*k);
        }
        for(int y=0;y<area.h;y++) {
            int dot_y[4];
            for(int r=0;r<4;r++) dot_y[r]=held_floor(ay+(y*4+r+0.5)*k);
            const int my=held_floor(ay+(y*4+2)*k);
            for(int x=start;x<stop;x++) {
            if(!tui_rect_contains(tui_surface_rect(sf),area.x+x,area.y+y)) continue;
            /* the frame's cell under this cell's middle */
            const int mx=held_x[(x-start)*3+2];
            tui_cell c={' ',ground};
            if(mx>=0 && my>=0 && mx<pw && my<ph) {
                const tui_cell src=f->cells[(my>>2)*cols+(mx>>1)];
                c=src;
                if(f->braille && held_dots(src)) {
                    /* dots: each of the cell's eight from wherever it now falls */
                    unsigned bits=0;
                    for(int r=0;r<4;r++) for(int q=0;q<2;q++) {
                        const int sx=held_x[(x-start)*3+q],sy=dot_y[r];
                        if(sx<0 || sy<0 || sx>=pw || sy>=ph) continue;
                        const tui_cell s=f->cells[(sy>>2)*cols+(sx>>1)];
                        if(held_dots(s) && ((s.ch-0x2800)>>BIT[sy&3][sx&1]&1)) bits|=1u<<BIT[r][q];
                    }
                    c.ch=(int16_t)(0x2800+bits);
                }
                if(carto_style_tint || carto_style_ground) c.attr=carto_style_attr(c.attr);
            }
            ls_braille_put(sf,area,area.x+x,area.y+y,c.ch,c.attr);
            }
        }
    }
}
bool ls_carto_map_draw(tui_surface *sf,tui_rect area,double lat,double lon,unsigned z,bool braille,bool labels) {
    ui_map_fresh=false;ui_warp_ok=false;
    if(!view_lock || area.w<1 || area.h<1 || z>22 || !atomic_load(&map_wanted)) return false;
    unsigned request=0;
    if(xSemaphoreTake(view_lock,0)==pdTRUE) {
        map_request *r=&map_mail.request;
        if(r->pixels || r->lat!=lat || r->lon!=lon || r->z!=z || r->cols!=area.w || r->rows!=area.h ||
           r->braille!=braille || r->labels!=labels || r->crisp!=ui_crisp) {
            *r=(map_request){lat,lon,z,r->serial+1,area.w,area.h,braille,labels,.crisp=ui_crisp,.rx=ui_rx,.ry=ui_ry};
            map_mail.retry_after=0;
        }
        request=r->serial;
        xSemaphoreGive(view_lock);
    }
    bool held=ui_map_drawn && area.x==ui_map_area.x && area.y==ui_map_area.y &&
        area.w==ui_map_area.w && area.h==ui_map_area.h;
    if(frame_take()) {
        const carto_frame *f=&frames[frame_front];
        bool ready=atomic_load(&frame_valid) && !f->console && f->cells && f->epoch==atomic_load(&map_epoch);
        if(ready) ui_frame_generation=f->generation;
        ui_map_fresh=ready && request==f->request && f->lat==lat && f->lon==lon && f->z==z && f->braille==braille &&
            f->labels==labels && f->cols==area.w && f->rows==area.h;
        /* Regrid and pan both sample the original at its own scale. Odd
           size differences are one dot across, two down, not a whole cell. */
        if(ui_map_fresh) {
            for(int y=0;y<area.h;y++) for(int x=0;x<area.w;x++)
                if(tui_rect_contains(tui_surface_rect(sf),area.x+x,area.y+y))
                    { tui_cell c=f->cells[y*f->cols+x];
                      if(carto_style_tint || carto_style_ground) c.attr=carto_style_attr(c.attr);
                      ls_braille_put(sf,area,area.x+x,area.y+y,c.ch,c.attr); }
            ui_name_count=f->count;memcpy(ui_names,f->names,f->count*sizeof(*ui_names));
            ui_map_area=area;ui_map_drawn=true;frame_give();return true;
        }
        if(ready && f->braille==braille && f->z<=22 &&
           (int)f->z-(int)z>=-4 && (int)f->z-(int)z<=4 && ui_view_dot.set &&
           ui_view_dot.lat==lat && ui_view_dot.lon==lon && ui_view_dot.z==z) {
            /* Panned or zoomed, the next frame rendering: this one moved to
               the view, its names with it (draw_carto_labels). */
            held_moved(sf,area,f,z);
            ui_name_count=f->count;memcpy(ui_names,f->names,f->count*sizeof(*ui_names));
            ui_map_area=area;ui_map_drawn=true;frame_give();return true;
        }
        frame_give();
    }
    if(held) for(int y=0;y<area.h;y++) for(int x=0;x<area.w;x++) {
        if(!tui_rect_contains(tui_surface_rect(sf),area.x+x,area.y+y)) continue;
        size_t i=(area.y+y)*sf->w+area.x+x;
        ls_braille_put(sf,area,area.x+x,area.y+y,sf->front[i].ch,sf->front[i].attr);
    }
    return held;
}
static __attribute__((noinline)) uint32_t pix_mix(uint32_t a,uint32_t b,int n,int d) {
    uint32_t out=0;
    for(int k=0;k<24;k+=8) { int x=(int)((a>>k)&255),y=(int)((b>>k)&255);out|=(uint32_t)(x+(y-x)*n/d)<<k; }
    return out;
}
static void pix_style_apply(const uint32_t rgb[CC_INK_COUNT],uint32_t river,int relief);
/* MAP's palette (ground, water, park, building, road_lo, road_hi, major) to
   one colour per CartoCore ink, ranked the way FIELD draws them. */
void ls_carto_map_pixel_style(const uint32_t pal[7],int relief) {
    const uint32_t ground=pal[0],water=pal[1],park=pal[2],building=pal[3],lo=pal[4],hi=pal[5],major=pal[6];
    uint32_t rgb[CC_INK_COUNT];
    rgb[CC_NONE]=rgb[CC_LAND]=ground;
    rgb[CC_RESIDENTIAL]=pix_mix(ground,building,1,4);
    rgb[CC_INDUSTRIAL]=pix_mix(ground,building,1,2);
    rgb[CC_FARM]=pix_mix(ground,park,1,3);
    rgb[CC_PARK]=park;
    rgb[CC_WOOD]=pix_mix(ground,park,7,8);
    rgb[CC_WATER]=water;
    rgb[CC_BUILDING]=building;
    rgb[CC_SERVICE]=pix_mix(ground,lo,2,3);
    rgb[CC_MINOR]=lo;
    rgb[CC_SECONDARY]=pix_mix(lo,hi,1,2);
    rgb[CC_MAJOR]=major;
    rgb[CC_MOTORWAY]=pix_mix(major,0xffffff,1,4);
    rgb[CC_RAIL]=pix_mix(building,lo,1,2);
    rgb[CC_BOUNDARY]=pix_mix(ground,lo,1,2);
    rgb[CC_CONTOUR]=pix_mix(ground,park,1,2);
    rgb[CC_INDEX_CONTOUR]=park;
    pix_style_apply(rgb,pix_mix(water,0xffffff,1,3),relief);
}
void ls_carto_map_pixel_atlas(const uint32_t ink[LS_ATLAS__COUNT],int relief) {
    uint32_t rgb[CC_INK_COUNT];
    rgb[CC_NONE]=rgb[CC_LAND]=ink[LS_ATLAS_LAND];
    rgb[CC_RESIDENTIAL]=ink[LS_ATLAS_RESIDENTIAL];rgb[CC_INDUSTRIAL]=ink[LS_ATLAS_INDUSTRIAL];
    rgb[CC_FARM]=ink[LS_ATLAS_FARM];rgb[CC_PARK]=ink[LS_ATLAS_PARK];rgb[CC_WOOD]=ink[LS_ATLAS_WOOD];
    rgb[CC_WATER]=ink[LS_ATLAS_WATER];rgb[CC_BUILDING]=ink[LS_ATLAS_BUILDING];
    rgb[CC_SERVICE]=ink[LS_ATLAS_SERVICE];rgb[CC_MINOR]=ink[LS_ATLAS_MINOR];
    rgb[CC_SECONDARY]=ink[LS_ATLAS_SECONDARY];rgb[CC_MAJOR]=ink[LS_ATLAS_MAJOR];
    rgb[CC_MOTORWAY]=ink[LS_ATLAS_MOTORWAY];rgb[CC_RAIL]=ink[LS_ATLAS_RAIL];
    rgb[CC_BOUNDARY]=ink[LS_ATLAS_BOUNDARY];rgb[CC_CONTOUR]=ink[LS_ATLAS_CONTOUR];
    rgb[CC_INDEX_CONTOUR]=ink[LS_ATLAS_INDEX];
    pix_style_apply(rgb,ink[LS_ATLAS_RIVER],relief);
}
static void pix_style_apply(const uint32_t rgb[CC_INK_COUNT],uint32_t river,int relief) {
    if(!view_lock || xSemaphoreTake(view_lock,0)!=pdTRUE) return;
    bool same=pix_style_set && requested_style.river==river && requested_style.relief==relief;
    for(unsigned k=0;k<CC_INK_COUNT && same;k++) same=requested_style.rgb[k]==rgb[k];
    if(!same) {
        for(unsigned k=0;k<CC_INK_COUNT;k++) requested_style.rgb[k]=rgb[k];
        requested_style.river=river;requested_style.relief=relief;
        pix_style_set=true;map_mail.request.serial++;map_mail.retry_after=0;map_mail.frame_ready=false;
    }
    xSemaphoreGive(view_lock);
}
bool ls_carto_map_pixels(double lat,double lon,unsigned z,int pw,int ph,int tw,int th,bool labels,
                         uint16_t *dst,uint32_t *serial,double *flat,double *flon,unsigned *fz) {
    ui_map_fresh=false;
    if(!view_lock || pw<2 || ph<4 || z>22 || !atomic_load(&map_wanted)) return false;
    unsigned request=0;
    if(xSemaphoreTake(view_lock,0)==pdTRUE) {
        map_request *r=&map_mail.request;
        /* Planes come in 2x4 dots: render up to the next whole cell, copy out pw x ph. */
        const int cols=(pw+1)/2,rows=(ph+3)/4;
        if(!r->pixels || r->lat!=lat || r->lon!=lon || r->z!=z || r->cols!=cols || r->rows!=rows ||
           r->tcols!=tw || r->trows!=th || r->pw!=pw || r->ph!=ph || r->labels!=labels || r->crisp!=ui_crisp) {
            *r=(map_request){lat,lon,z,r->serial+1,cols,rows,false,labels,true,tw,th,pw,ph,ui_crisp,ui_rx,ui_ry};
            ls_map_trace("request",(int32_t)z,(int32_t)r->serial);
            map_mail.retry_after=0;
        }
        request=r->serial;
        xSemaphoreGive(view_lock);
    }
    if(!dst) return false;
    bool have=false;
    if(frame_take()) {
        if(pix.valid && pix.epoch==atomic_load(&map_epoch) && pix.w==(pw+1)/2*2 && pix.h==(ph+3)/4*4) {
            if(*serial!=pix.serial) {
                for(int y=0;y<ph;y++) memcpy(dst+(size_t)y*pw,pix.buf[pix.front]+(size_t)y*pix.w,(size_t)pw*sizeof(uint16_t));
                *serial=pix.serial;
                ls_map_trace("ui copy",(int32_t)pix.z,(int32_t)pix.serial);
                ui_name_count=pix.count;memcpy(ui_names,pix.names,pix.count*sizeof(ui_names[0]));
            }
            ui_cells=pix.cells;ui_covered=pix.covered;ui_has_tiles=pix.has_tiles;ui_degraded=pix.degraded;
            ui_map_fresh=pix.request==request && pix.lat==lat && pix.lon==lon && pix.z==z;
            *flat=pix.lat;*flon=pix.lon;*fz=pix.z;
            ui_map_area=tui_rect_make(0,0,tw,th);ui_map_drawn=true;have=true;
        }
        frame_give();
    }
    return have;
}
/* The newest picture came from the downloaded states' cells. Zoomed out that
   is the national overview, whose bare ground is land, not a missing map. */
bool ls_carto_map_picture_cells(void) { return ui_cells; }
/* The view asked for could not be drawn; what is on screen is an older one. */
bool ls_carto_map_failed(void) { return atomic_load(&map_status)<0; }
/* The last try could not get the memory it needed. */
bool ls_carto_map_short(void) { return atomic_load(&map_status)==-3 || ls_map_buffers_short(); }
/* Memory may be back (MAKE ROOM freed some): try again now, not at the
   next retry. Any task. */
static atomic_bool map_retry_now;
void ls_carto_map_retry(void) { atomic_store(&map_retry_now,true); }
/* The open map runs on the lean plan (ls_carto_budget.h). */
bool ls_carto_map_lean(void) { return carto_lean && atomic_load(&map_status)==1; }
/* The newest picture is centred on a downloaded cell: bare ground in it is
   open country or open water, anywhere in the world. */
bool ls_carto_map_picture_covered(void) { return ui_covered; }
bool ls_carto_map_picture_has_tiles(void) { return ui_has_tiles; }
unsigned ls_carto_map_frame_serial(void) { return ui_frame_generation; }
int ls_carto_map_picture_degraded(void) { return ui_degraded; }
void ls_carto_map_leave(void) {
    ui_rx=ui_ry=0;
    ui_map_drawn=ui_map_fresh=ui_warp_ok=false;ui_name_count=0;
    ui_cells=ui_covered=ui_has_tiles=false;ui_degraded=0;ui_frame_generation=0;
    atomic_store(&map_wanted,false);atomic_fetch_add(&map_epoch,1);
}
bool ls_carto_map_limits(unsigned *lo,unsigned *hi) {
    if(!view_lock || xSemaphoreTake(view_lock,0)!=pdTRUE) return false;
    bool ok=map_mail.source_ready && map_prepared && map_mail.epoch==atomic_load(&map_epoch);
    if(ok) { *lo=map_mail.lo;*hi=map_mail.hi; }
    xSemaphoreGive(view_lock);return ok;
}
bool ls_carto_map_select(const char *path) {
    if(!view_lock || !path || strlen(path)>=sizeof(map_mail.path) || xSemaphoreTake(view_lock,0)!=pdTRUE) return false;
    strcpy(map_mail.path,path);map_mail.select=true;map_mail.follow=false;map_mail.retry_after=0;
    atomic_store(&map_wanted,true);atomic_fetch_add(&map_epoch,1);atomic_store(&map_status,0);
    xSemaphoreGive(view_lock);return true;
}
static bool map_current(void) {
    return atomic_load(&map_wanted) && render_epoch==atomic_load(&map_epoch) &&
           render_request==map_mail.request.serial;
}
#ifdef LS_CARTOCORE_HOST
static void (*map_before_publish)(void);
#endif
static bool map_publish_begin(void) {
#ifdef LS_CARTOCORE_HOST
    if(map_before_publish) map_before_publish();
#endif
    xSemaphoreTake(view_lock,portMAX_DELAY);
    if(map_current()) return true;
    xSemaphoreGive(view_lock);return false;
}
/* Worker-only. This is deliberately outside the call graph of all TUI APIs. */
static void map_service_locked(void) {
    if(atomic_load(&view_active)) return; /* console overlay owns the shared renderer */
    if(!atomic_load(&map_wanted)) {
        if(map_worker_session) { close_hidden();pix_release();map_worker_session=false; }
        return;
    }
    if(map_owned) page_make_way();
    if(atomic_load(&map_status)==-3) ls_map_ask_room();
    if(xSemaphoreTake(view_lock,0)!=pdTRUE) return;
    unsigned epoch=atomic_load(&map_epoch);
    map_request r=map_mail.request;
    bool prepare=!map_prepared || !map_mail.source_ready || map_mail.epoch!=epoch;
    if(atomic_exchange(&map_retry_now,false)) map_mail.retry_after=0;
    if(esp_timer_get_time()<map_mail.retry_after) { xSemaphoreGive(view_lock);return; }
    bool select=map_mail.select;map_mail.select=false;
    /* A switch made by following the view keeps the view as it is. */
    bool follow=map_mail.follow;map_mail.follow=false;
    if(select) strcpy(map_worker_path,map_mail.path);
    xSemaphoreGive(view_lock);
    bool resolved=false;
    if(prepare) {
        ls_map_trace("prepare",(int32_t)r.z,select);
        map_worker_session=true;
        /* Source resolution checks the card itself. The inventory is
           for the file menu and coverage hints, not the render. */
        if(select) map_scan_files();
        else if(!atomic_load(&have_scan_serial)) ls_carto_map_scan_request();
        if(map_owned) { close_hidden();pix_release(); }
        resolved=!select && !sd_map;
        int failed=select?select_source(map_worker_path):prepare_source(r.lat,r.lon,r.z);
        cc_ctile map;
        bool ok=!failed && open_map(&map) && carto_fit_map(&map,&r.lat,&r.lon,&r.z,select && !follow);
        bool proceed=false;
        xSemaphoreTake(view_lock,portMAX_DELAY);
        if(epoch==atomic_load(&map_epoch) && atomic_load(&map_wanted)) {
            /* Frame geometry and style may already have arrived. No UI
               round-trip is needed if fitting leaves the request intact.
               A changed request or source still goes through normal fit. */
            const map_request *q=&map_mail.request;
            proceed=ok && !select && q->serial==r.serial && q->cols && q->rows &&
                    q->lat==r.lat && q->lon==r.lon && q->z==r.z;
            map_mail.epoch=epoch;map_mail.source_ready=map_prepared=ok;
            map_mail.frame_ready=false;map_mail.fit_pending=ok && !follow && !proceed;
            if(ok) {
                map_mail.lat=r.lat;map_mail.lon=r.lon;map_mail.z=r.z;
                map_mail.lo=map.zmin;if(source_is_cells()) cells_lo=map.zmin;map_mail.hi=(map.source?map.source->header[8]:map.bytes.data[8])==7?16:map.zmax;map_mail.retry_after=0;
                atomic_store(&map_status,0);
            } else {
                map_mail.retry_after=esp_timer_get_time()+5000000;atomic_store(&map_status,sd_map?-1:-2);
                carto_failure("source selection/open",r.cols,r.rows,r.z);
            }
        }
        ls_map_trace("prepared",(int32_t)r.z,proceed);
        if(!proceed) { xSemaphoreGive(view_lock);return; }
    } else xSemaphoreTake(view_lock,portMAX_DELAY);
    if(r.pixels && r.serial==map_mail.request.serial && map_mail.frame_ready &&
       map_mail.completed.serial==r.serial && epoch==atomic_load(&map_epoch) && atomic_load(&map_wanted)) {
        static unsigned last_serial,last_epoch;
        static int last_dir;
        int dir=atomic_load(&zoom_hint);
        xSemaphoreGive(view_lock);
        if(dir && (last_serial!=r.serial || last_epoch!=epoch || last_dir!=dir)) {
            last_serial=r.serial;last_epoch=epoch;last_dir=dir;
            map_warm(&r,dir);
        }
        return;
    }
    if(r.serial!=map_mail.request.serial || epoch!=atomic_load(&map_epoch) || !atomic_load(&map_wanted) || r.cols<1 || r.rows<1 ||
       map_mail.fit_pending || (map_mail.frame_ready && map_mail.completed.serial==r.serial)) {
        xSemaphoreGive(view_lock);return;
    }
    render_epoch=epoch;render_request=r.serial;
    pix_style=requested_style;
    xSemaphoreGive(view_lock);
    /* Follow the view: onto downloaded state cells when it enters one, and
       back to a single-file map that covers it when it leaves them. Checked
       once per z8 cell the centre moves into, so panning costs one stat.
       Leaving them goes only to a map that covers the view at this zoom. */
    {
        static unsigned follow_key=~0u,follow_epoch;
        unsigned key=(unsigned)floor((r.lon+180.0)/360.0*256.0)*256u+
            (unsigned)floor((1.0-asinh(tan(r.lat*3.14159265358979323846/180.0))/3.14159265358979323846)/2.0*256.0)+
            r.z*65536u; /* a zoom change asks again: a map refused at z4 may draw z12 */
        if(key!=follow_key || follow_epoch!=epoch) {
            follow_key=key;follow_epoch=epoch;
            static char want[256]; want[0]=0;
            /* prepare_source_at just resolved this exact viewport.
               Proceeding in this turn requires an unchanged fit. */
            if(!resolved && cells_cover(r.lat,r.lon)) { if(!source_is_cells()) snprintf(want,sizeof(want),"cells"); }
            else if(!resolved && source_is_cells() && !carto_file_covering("/sdcard/maps",r.lat,r.lon,r.z,want,sizeof(want))) want[0]=0;
            if(want[0] && strlen(want)<sizeof(map_mail.path)) {
                printf("carto MAP: follow -> %s at z%u\n",want,r.z);
                ls_map_trace("follow",(int32_t)r.z,0);
                if(!map_publish_begin()) return;
                strcpy(map_mail.path,want);map_mail.select=map_mail.follow=true;map_mail.retry_after=0;
                atomic_fetch_add(&map_epoch,1);atomic_store(&map_status,0);
                xSemaphoreGive(view_lock);return;
            }
        }
    }
    /* On the lean plan while memory came back: the full plan again, at
       most every 10 s. Counts what the lean map holds as free, since it is
       let go first; a full plan that still does not fit goes lean again. */
    bool grow=false;
    if(r.pixels && map_owned) (void)pix_make_way((size_t)r.cols*2*r.rows*4*sizeof(uint16_t));
    if(shown && carto_lean && map_owned) {
        static int64_t grow_at;const int64_t now=esp_timer_get_time();
        if(now>=grow_at) {
            grow_at=now+10000000;
            const uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
            const size_t held=carto_last_budget.cold+carto_last_budget.decoded;
            const size_t f=heap_caps_get_free_size(caps)+held;
            const size_t overhead=sizeof(render_state)+cc_renderer_hot_bytes(r.cols,r.rows)+(size_t)r.cols*r.rows*(sizeof(cc_cell)+2*sizeof(tui_cell));
            const bool v7=(shown->map.source?shown->map.source->header[8]:shown->map.bytes.data[8])==7;
            carto_budget b;
            /* a megabyte over what the full plan needs, so it does not flip back */
            grow=f>CARTO_MAP_HEADROOM+CARTO_MIB &&
                 carto_plan_budget(f-CARTO_MAP_HEADROOM-CARTO_MIB,f,overhead,v7,shown->map.cellset!=NULL,shown->map.source!=NULL,true,&b);
            if(grow) printf("carto MAP: memory is back, leaving the lean plan\n");
        }
    }
    if(grow || !map_owned || !shown || shown->cols!=r.cols || shown->rows!=r.rows) {
        cc_decoded_cache keep={0};
        if(!grow && map_owned && shown) {
            keep=shown->decoded;
            shown->decoded_memory=NULL;
        }
        release(shown);shown=NULL;
        const size_t need=r.pixels?(size_t)r.cols*2*r.rows*4*sizeof(uint16_t):0;
        create_own=0;
        if(picture_first(need,&create_own)) {
            shown=create(r.cols,r.rows,r.z,true,true,&keep);
        } else { carto_memory_failed=true;carto_failure("picture buffers",r.cols,r.rows,r.z); }
        map_owned=true;
        heap_caps_free(keep.data); /* create failed before the transfer */
        if(!shown && carto_memory_failed && carto_place(r.cols,r.rows,need)) shown=create(r.cols,r.rows,r.z,true,true,NULL);
    }
    bool ok=false;
    if(shown) {
        shown->z=r.z;shown->labels=r.pixels?0:r.labels;shown->raster_only=r.pixels;centre_lat=r.lat;centre_lon=r.lon;
        origin(r.cols,r.rows,r.z,&shown->left,&shown->top);
        cc_mode mode=r.braille?CC_BRAILLE:CC_QUADRANT;
        const int64_t render_start=esp_timer_get_time();
        /* The same view failing again: said once, then asked again once a
           minute (memory may come back), not every 5 s for as long as MAP is
           open. A new view, zoom or style is a new request. */
        static unsigned failed_serial;static unsigned failed_times;
        if(failed_serial!=r.serial) { failed_serial=r.serial;failed_times=0; }
        const bool again=failed_times>0;
        memset(&sd_cost,0,sizeof(sd_cost));
        /* Opening a cell or resizing the planes may have taken several
           input frames. Recheck before both expensive stages. */
        xSemaphoreTake(view_lock,portMAX_DELAY);
        bool current=map_current();
        xSemaphoreGive(view_lock);
        if(!current) return;
        ls_map_trace("render",(int32_t)r.z,(int32_t)r.serial);
        const int64_t raster_wall=carto_wall_us();
        ok=render_frame(shown,mode,r.crisp?CC_EDGES_CRISP:CC_EDGES_SMOOTH,shown->left,shown->top);
        map_label_count=0;
        if(r.pixels) {
            xSemaphoreTake(view_lock,portMAX_DELAY);
            current=map_current();
            xSemaphoreGive(view_lock);
            if(!current) { cc_renderer_invalidate(&shown->renderer);return; }
            ls_map_trace("rendered",(int32_t)r.z,ok);
            const int64_t paint_start=carto_wall_us();
            pix_raster_us=(uint32_t)(paint_start-raster_wall);
            if(ok) ok=pix_commit(shown,&r);
            pix_paint_us=(uint32_t)(carto_wall_us()-paint_start);
            ls_map_trace("committed",(int32_t)r.z,ok);
            pix_render_us=(uint32_t)(esp_timer_get_time()-render_start);sd_cost_last=sd_cost;
            if(!ok && !again) carto_failure("picture",r.cols,r.rows,r.z);
            if(ok) shown->hint_count=shown->hint_next=0;
        } else if(ok && r.labels) {
            map_collect_labels(shown);
            map_label_count=regional_names(shown,&r,map_labels,map_label_count);
            /* Publish clean terrain; MAP places whole names around its own markers. */
            shown->labels=0;
            ok=render_frame(shown,mode,r.crisp?CC_EDGES_CRISP:CC_EDGES_SMOOTH,shown->left,shown->top);
            shown->labels=r.labels;
        }
#ifdef LS_CARTOCORE_HOST
        if(!ok)printf("render failure arena peak=%zu used=%zu\n",shown->arena.peak,shown->arena.used);
#endif
        if(!r.pixels) {
        if(!ok && !again) carto_failure("render/decode",r.cols,r.rows,r.z);
        if(ok) ok=frame_commit(shown,false,r.lat,r.lon,r.braille,r.labels,map_labels,map_label_count);
        if(!ok && !again) carto_failure("complete frame publication",r.cols,r.rows,r.z);
        }
        if(ok && !r.pixels) {
            shown->hint_count=shown->hint_next=0;
            if(shown->map.source) cc_ctile_prefetch_hint(&shown->map,r.z,shown->left,shown->top,r.cols,r.rows,0,0,queue_hint,shown);
        }
        if(!map_publish_begin()) {
            /* A cancelled raster is not the base of the displayed picture. */
            shown->renderer.pixel_reuse=0;
            return;
        }
        if(ok) failed_times=0; else failed_times++;
        /* Out of memory is asked again every 2 s (the board frees it as apps
           close); a view that will not draw for other reasons once a minute. */
        if(!ok) map_mail.retry_after=esp_timer_get_time()+(carto_memory_failed?2000000:again?60000000:5000000);
    } else {
        if(!map_publish_begin()) return;
        map_mail.retry_after=esp_timer_get_time()+(carto_memory_failed?2000000:5000000);
    }
    if(ok) map_mail.completed=r;
    map_mail.frame_ready=ok;atomic_store(&map_status,ok?1:(carto_memory_failed?-3:-1));
    xSemaphoreGive(view_lock);
}

/* Place, water and road names out of the scene, for MAP to place among its
   own markers: one per name, at its anchor (a line's middle point), in the
   UI's cell grid. Worker only. */
_Static_assert(LS_CARTO_LABEL_MAX<=CC_PICTURE_NAMES,"a tile keeps fewer names than MAP takes");
static size_t pix_labels(const render_state *s,int tw,int th,ls_carto_label *out,size_t cap) {
    const cc_scene *sc=&s->renderer.scene;const int w=s->cols*2,h=s->rows*4;size_t n=0;
    if(tw<1 || th<1) return 0;
    /* Far out the names come in tile order, so the first tiles' small towns
       took every place MAP draws (the picture's corner named, its cities not):
       names keep apart there, and are handed over one per part of the picture
       at a time (below), so the few MAP draws are spread over it. */
    const bool far=s->z<=8;
    for(unsigned rank=1;rank<=5 && n<cap;rank++) for(unsigned pr=0;pr<16 && n<cap;pr++)
        for(const cc_feature *f=sc->labels_indexed?sc->label_first[rank][pr]:sc->first[pr];f && n<cap;
            f=sc->labels_indexed?f->label_next:f->next) {
            if(f->label_class!=rank || !f->name.size) continue;
            if(!cc_feature_shown(&s->renderer.planes,f)) continue;   /* a road or river not drawn: nor its name */
            cc_point a=f->anchor;
            if(f->type!=1 && f->type!=3) {
                if(!f->count || !f->paths[0].count) continue;
                a=cc_feature_point(f,&f->paths[0],f->paths[0].count/2);
            }
            if(a.x<0 || a.y<0 || a.x>=w || a.y>=h) continue;
            ls_carto_label *l=&out[n];
            int k=feature_name(l,f);
            bool seen=false;for(size_t j=0;j<n && !seen;j++) seen=!strcmp(out[j].text,l->text);
            if(seen || !k) continue;
            l->x=(int16_t)(a.x*tw/w-k/2);l->y=(int16_t)(a.y*th/h);
            if(far) {
                bool near=false;
                for(size_t j=0;j<n && !near;j++) near=abs(out[j].x-l->x)<k+8 && abs(out[j].y-l->y)<3;
                if(near) continue;
            }
            l->attr=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);l->label_class=(uint8_t)rank;n++;
        }
    if(far && n>1) {
        /* One name per sixth of the picture, then a second per sixth...:
           stable within a class (MAP orders by class, keeping this order). */
        static EXT_RAM_BSS_ATTR ls_carto_label sorted[LS_CARTO_LABEL_MAX];
        uint8_t key[LS_CARTO_LABEL_MAX],seen[6]={0};
        for(size_t i=0;i<n;i++) {
            const int bx=out[i].x<0?0:out[i].x*3/tw>2?2:out[i].x*3/tw,by=out[i].y<0?0:out[i].y*2/th>1?1:out[i].y*2/th;
            const int b=by*3+bx;key[i]=(uint8_t)(seen[b]<40?seen[b]++:40);
        }
        size_t m=0;
        for(unsigned round=0;round<=40 && m<n;round++) for(size_t i=0;i<n;i++) if(key[i]==round) sorted[m++]=out[i];
        memcpy(out,sorted,n*sizeof(*out));
    }
    return n;
}
static uint16_t packed565(uint32_t c) {
    return ((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);
}
/* SIMPLE uses the low blue bit as a water mask. Work on the unpublished
   plane, clipping the neighbourhood to the requested (unpadded) image. */
static void water_rims(uint16_t *px,int stride,int w,int h) {
    uint16_t ground=packed565(pix_style.rgb[CC_LAND]),key=ground^1;
    uint16_t shore=packed565(pix_style.river);
    for(int y=0;y<h;y++) {
        uint16_t *row=px+y*stride;
        for(int x=0;x<w;x++) if(row[x]==key &&
            ((x && row[x-1]==ground) || (x+1<w && row[x+1]==ground) ||
             (y && row[x-stride]==ground) || (y+1<h && row[x+stride]==ground))) row[x]=shore;
    }
    for(int i=0;i<h*stride;i++) if(px[i]==key) px[i]=ground;
}
static bool pix_commit(render_state *s,const map_request *r) {
    const unsigned back=pix.front^1;const size_t need=(size_t)s->cols*2*s->rows*4*sizeof(uint16_t);
    if(pix.cap[back]<need && !pix_buffers(need)) { pix_short=carto_memory_failed=true;return false; }
    if(!pix_style_set) return false;
    bool rims=!pix_style.relief && pix_style.rgb[CC_WATER]==(pix_style.rgb[CC_LAND]^8u);
    if(rims && s->z>=9 && s->z<=11) {
        /* Count occupied road cells on the worker. At z9 a dense
           city may have few side streets in the tile, yet a solid
           grid of arterial roads. Retain the hierarchy and water. */
        const cc_planes *p=&s->renderer.planes;
        int roads=0,cells=p->cols*p->rows;
        for(int i=0;i<cells;i+=17) {
            unsigned k=p->ink[i];
            if(p->dots[i] && (k==CC_SERVICE || k==CC_MINOR || k==CC_SECONDARY ||
                              k==CC_MAJOR || k==CC_MOTORWAY)) roads++;
        }
        if(roads*17*5>cells) {
            uint32_t *rgb=pix_style.rgb;
            rgb[CC_SERVICE]=pix_mix(rgb[CC_LAND],rgb[CC_SERVICE],1,3);
            rgb[CC_MINOR]=pix_mix(rgb[CC_LAND],rgb[CC_MINOR],1,3);
            rgb[CC_SECONDARY]=pix_mix(rgb[CC_LAND],rgb[CC_SECONDARY],1,3);
            rgb[CC_MAJOR]=pix_mix(rgb[CC_LAND],rgb[CC_MAJOR],3,5);
            rgb[CC_MOTORWAY]=pix_mix(rgb[CC_LAND],rgb[CC_MOTORWAY],3,4);
        }
    }
    static cc_pixel_style previous_style;
    bool new_shades=!pix_shades;
    if(!pix_shades)pix_shades=ls_mem_plain(heap_caps_malloc(CC_INK_COUNT*256u*sizeof(uint16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    pix_style.shades=(const uint16_t (*)[256])pix_shades;
    if(pix_shades && (new_shades || memcmp(&previous_style,&pix_style,sizeof(pix_style))))
        cc_pixels_rgb565_prepare(&pix_style,pix_shades);
    cc_renderer *renderer=&s->renderer;
    if(!rims && renderer->pixel_reuse && pix.valid && pix.w==s->cols*2 && pix.h==s->rows*4 &&
       !memcmp(&previous_style,&pix_style,sizeof(pix_style)))
        cc_pixels_rgb565_pan(&renderer->planes,&pix_style,pix.buf[back],pix.buf[pix.front],
                            renderer->saved,renderer->pixel_dx,renderer->pixel_dy);
    else cc_pixels_rgb565(&renderer->planes,&pix_style,pix.buf[back]);
    if(rims) water_rims(pix.buf[back],s->cols*2,r->pw,r->ph);

    pix.back_count=r->labels?pix_labels(s,r->tcols,r->trows,pix.back_names,LS_CARTO_LABEL_MAX):0;
    if(r->labels) pix.back_count=regional_names(s,r,pix.back_names,pix.back_count);
    /* The cell under the centre is one the engine holds open for this
       picture (its maps to z12, or its detail): no card I/O to ask. */
    bool covered=false;
    if(source_is_cells() && s->z>=8) {
        const uint32_t id=1u+(uint32_t)floor((r->lon+180.0)/360.0*256.0)*256u+
            (uint32_t)floor((1.0-asinh(tan(r->lat*3.14159265358979323846/180.0))/3.14159265358979323846)/2.0*256.0);
        for(unsigned i=0;i<4;i++) covered|=sd_map->set->slots[i].used && (sd_map->set->slots[i].id==id || sd_map->set->slots[i].id==id+CC_DETAIL_ID);
    }
    /* Empty downloaded terrain is still covered. For single-file sources,
       disambiguate a quiet scene from a gap in its directory on the worker. */
    bool has_tiles=covered || renderer->scene.features || renderer->scene.terrain;
    if(!has_tiles && !source_is_cells()) {
        const unsigned zoom=s->z>s->map.zmax?s->map.zmax:s->z;
        const unsigned shift=s->z-zoom;
        const int64_t x=s->left+r->pw/2,y=s->top+r->ph/2;
        uint64_t off;uint32_t len;
        if(x>=0 && y>=0) has_tiles=cc_ctile_locate(&s->map,zoom,(uint32_t)(x>>(8+shift)),
                                                  (uint32_t)(y>>(8+shift)),&off,&len)>0;
    }
    if(!map_publish_begin()) { previous_style=(cc_pixel_style){0};return false; }
    previous_style=pix_style;
    while(!frame_take()) vTaskDelay(1);
    pix.epoch=render_epoch;pix.request=render_request;
    pix.front=back;pix.w=s->cols*2;pix.h=s->rows*4;pix.lat=r->lat;pix.lon=r->lon;pix.z=s->z;pix.cells=source_is_cells();pix.covered=covered;
    pix.has_tiles=has_tiles;
    pix.degraded=s->coarse?1000:(int)s->renderer.scene.degraded;
    pix.count=pix.back_count;memcpy(pix.names,pix.back_names,pix.count*sizeof(pix.names[0]));
    pix.serial++;pix.valid=true;frame_give();xSemaphoreGive(view_lock);return true;
}
static void map_service(void) {
    if(xSemaphoreTake(command_lock,0)!=pdTRUE) return;
    /* MAP on world tiles asks what the card could draw instead. */
    /* An entry still verifies and opens the source below. Refresh
       the inventory for other maps after the first frame, so directory
       enumeration does not delay drawing the map already under the fix. */
    if(atomic_load(&have_scan_wanted) && !atomic_load(&view_active) &&
       (!atomic_load(&map_wanted) || atomic_load(&map_status)!=0)) map_scan_files();
    map_service_locked();xSemaphoreGive(command_lock);
}
