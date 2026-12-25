/* Included by ls_cells_worker.h: the two cell catalogs' copies in PSRAM.

   A copy is only for speed: without it a row is read from the card, about
   30 ms a cell. carto-idle alone fills and frees them, and frees them under
   command_lock, which every other reader (the console's map commands) holds. */
#include "ls_psram_room.h"
#include "../../lakeshark/core/ls_mem_plain.h"
/* Left free after a copy is read back: for the open map, or for the next app. */
#define KEEP_MARGIN(map) ((map)?1024u*1024u:LS_PSRAM_OPEN)
#define KEEP_HOLD_MS 20000u            /* given to an app: not taken back for this long */
static atomic_bool keep_ask;           /* an app needs the room */
static atomic_uint keep_used_ms;
static uint32_t keep_hold_ms;
static bool keep_held;
static uint32_t keep_now(void) { return (uint32_t)(esp_timer_get_time()/1000); }

/* The copy to read a row from, read back from the open file when it was given
   away and there is room again; NULL: read the card. */
static const uint8_t *keep_rows(uint8_t **mem,int fd,uint64_t bytes,uint64_t most,bool owner,bool map) {
    const uint32_t now=keep_now();
    atomic_store(&keep_used_ms,now);
    if(*mem || !owner || fd<0 || !bytes || bytes>most)return *mem;
    if(keep_held && (map || (int32_t)(now-keep_hold_ms)>=0))keep_held=false;
    if(keep_held || heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<bytes+KEEP_MARGIN(map))return NULL;
    uint8_t *p=ls_mem_plain(heap_caps_malloc((size_t)bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(p && !carto_sd_read_at(fd,bytes,0,p,(size_t)bytes,NULL,0)) { heap_caps_free(p);p=NULL; }
    __atomic_store_n(mem,p,__ATOMIC_RELEASE);      /* a console command may be reading */
    return p;
}
/* Whether the copies go now. Not while a map or a download reads them: an app
   that asks then gets nothing from here. */
static bool keep_due(bool held,bool busy) {
    const bool asked=atomic_load(&keep_ask);
    if(!held || busy) { atomic_store(&keep_ask,false);return false; }
    return ls_keep_over(keep_now(),atomic_load(&keep_used_ms),asked);
}
static void keep_free(uint8_t **us,uint8_t **world) {
    heap_caps_free(*us);*us=NULL;heap_caps_free(*world);*world=NULL;
    keep_held=atomic_load(&keep_ask);keep_hold_ms=keep_now()+KEEP_HOLD_MS;
    atomic_store(&keep_ask,false);
}
