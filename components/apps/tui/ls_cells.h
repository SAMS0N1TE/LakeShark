#ifndef LS_CELLS_H
#define LS_CELLS_H
#include "ls_cartocore_map.h"
#include "ls_tui_screen.h"
#define LS_CELLS_HITS 8
#define LS_CELLS_PLACES 32
#define LS_CELLS_PREVIEW 48
typedef struct { char name[64],parent[64]; double lat,lon; unsigned kind; } ls_place_row;
typedef struct {
    char states[8192],state[128],progress[128],outlines[128],free_max_zoom[8];float maps_progress;
    char query[64],server[256],message[128],credit[160],queue_name[64];
    ls_place_row hits[LS_CELLS_HITS],picked;double queue_lat,queue_lon;
    unsigned count,radius,cells,installed,unavailable,preview_count,generation,action_done;
    uint16_t preview[LS_CELLS_PREVIEW];uint8_t present[LS_CELLS_PREVIEW];
    uint64_t bytes,free,done,total;bool busy,ready,downloading,queued;
    uint64_t received;
    unsigned queue_cells,verified_cells;
    bool queue_base_only;
    char library[LS_CELLS_PLACES][64];uint32_t keys[LS_CELLS_PLACES];unsigned library_count;
    uint32_t queue_key;
} ls_cells_view;
/* Global availability and the region rows of the open country. */
#define LS_WORLD_ROWS 256
#define LS_WORLD_KEY(k) (((k)>>16)==0x5752u)
#define LS_REGION_GRID_W 34
#define LS_REGION_GRID_H 14
enum { LS_CELL_EMPTY, LS_CELL_MISSING, LS_CELL_HAVE, LS_CELL_PARTIAL, LS_CELL_OLD };
typedef struct {
    char code[8],name[48];
    float box[4];
    uint32_t cells,have,outdated,detail_cells,partial;
    uint64_t base,detail;
    uint32_t built,need;
    bool ready,owned,resumable,queued; /* queued: a download waits on the card */
} ls_world_row;
typedef struct {
    uint16_t built,need,position,eta_tenths; /* ETA is one plus the estimate, zero if absent */
} ls_world_build;
typedef struct {
    char code[8];
    uint8_t w,h,scale,xmin,ymin;
    uint8_t grid[LS_REGION_GRID_H][LS_REGION_GRID_W];
    float lat,lon;
    uint64_t base_needed,detail_needed,overview_needed,free;
    bool space_known, sizes_known;
} ls_region_grid;
typedef struct {
    unsigned serial,regions;
    char open[3];
    bool indexed,status_known;
    enum { LS_WORLD_CHECKING, LS_WORLD_LIVE, LS_WORLD_OFFLINE } source;
    char card_date[11];
    uint8_t published[85],building[85];
    ls_world_build build[676];
    ls_region_grid grid;
    ls_world_row region[LS_WORLD_ROWS];
} ls_world_view;
static inline unsigned ls_world_iso(const char *code) {
    return (unsigned)(code[0]-'A')*26u+(unsigned)(code[1]-'A');
}
static inline bool ls_world_has(const uint8_t bits[85],const char *code) {
    unsigned i=ls_world_iso(code);
    return i<676 && (bits[i/8]&(1u<<(i&7)));
}
#if LS_CARTOCORE_AVAILABLE
bool ls_cells_snapshot(ls_cells_view *out);
/* Text slots: 0 states, 1 progress, 2 state, 3 outline availability, 4 free maximum zoom. */
bool ls_cells_maps_text(unsigned which,char *out,size_t cap);
bool ls_cells_maps_progress(float *out);
bool ls_cells_state_action(bool remove,const char *st);
bool ls_cells_query(const char *text);
bool ls_cells_pick(unsigned index,unsigned radius);
bool ls_cells_action(unsigned action,uint32_t key); /* 1 download, 2 delete, 3 update, 4 refresh */
bool ls_cells_server(const char *url);
/* Copies the world view when its serial is not *seen; false: unchanged or busy. */
bool ls_cells_world(ls_world_view *out,unsigned *seen);
/* 0 list a country ("AR"), 1 get or 2 remove a region ("AR-C"), 3 refresh. */
bool ls_cells_world_action(unsigned what,const char *code);
/* Select the region for the grid; US uses its two-letter state code. */
void ls_cells_region_preview(const char *code, bool us);
bool ls_cells_region_get(const char *code, bool us, bool detail);
#else
static inline bool ls_cells_world(ls_world_view *o,unsigned *s) { (void)o;(void)s;return false; }
static inline bool ls_cells_world_action(unsigned w,const char *c) { (void)w;(void)c;return false; }
static inline void ls_cells_region_preview(const char *c,bool u) { (void)c;(void)u; }
static inline bool ls_cells_region_get(const char *c,bool u,bool d) { (void)c;(void)u;(void)d;return false; }
static inline bool ls_cells_maps_progress(float *out) { if(out)*out=0;return false; }
static inline bool ls_cells_maps_text(unsigned w,char *o,size_t n) { (void)w;if(n)o[0]=0;return false; }
static inline bool ls_cells_state_action(bool r,const char *s) { (void)r;(void)s;return false; }
static inline bool ls_cells_snapshot(ls_cells_view *v) { (void)v;return false; }
static inline bool ls_cells_query(const char *s) { (void)s;return false; }
static inline bool ls_cells_pick(unsigned i,unsigned r) { (void)i;(void)r;return false; }
static inline bool ls_cells_action(unsigned a,uint32_t k) { (void)a;(void)k;return false; }
static inline bool ls_cells_server(const char *s) { (void)s;return false; }
#endif
void ls_place_search_open(bool jump);
void ls_place_search_goto(void (*go)(double lat,double lon));
void ls_place_search_progress(void);
/* Opens on the downloaded places, to look at or delete one. */
void ls_place_search_installed(void);
void ls_place_search_close(void);
bool ls_place_search_active(void);
const char *ls_place_search_hint(void);
bool ls_place_search_key(ls_tk_t key,char ch);
bool ls_place_search_touch(int x,int y);
void ls_place_search_draw(tui_surface *sf,tui_rect area);
#endif
