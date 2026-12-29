/* The notice probe runs on the UI task, which owns the sketches.
   Read the reported fixes, never interpolated positions or replay cursors. */
#include "mk.h"
#include "../ls_map_marks.h"
#include "../../../../app-sdk/include/lap_fence.h"
#include <stdio.h>
#include <string.h>

typedef struct { uint32_t last; uint16_t gen; uint8_t state[LS_SKETCH_MAX]; } watched;
static EXT_RAM_BSS_ATTR watched seen[MK_THINGS];
static EXT_RAM_BSS_ATTR char pending[16][80];
static unsigned head,count;
static uint32_t area[LS_SKETCH_MAX];

bool mk_crossing(char *out,size_t cap)
{
    static uint32_t checked,sent;
    uint32_t now=mk_now();
    if(!mk_book) return false;
    if(checked!=now) {
        int n=ls_sketch_count(),active=0;
        const ls_sketch_t *f[LS_SKETCH_MAX];
        for(int i=0;i<LS_SKETCH_MAX;i++) {
            const ls_sketch_t *s=i<n ? ls_sketch_at(i) : NULL;
            f[i]=s && s->fence && !s->origin.received ? s : NULL;
            uint32_t id=f[i]?s->id:0;
            if(area[i]!=id) {
                for(int k=0;k<MK_THINGS;k++) { seen[k].state[i]=0;seen[k].last=0; }
                area[i]=id;
                head=count=0;
            }
            if(id) active++;
        }
        if(!active) { checked=now;return false; }
        if(!mk_hold()) return false;
        checked=now;
        for(int k=0;k<mk_book->things;k++) {
            const mk_thing *p=&mk_book->thing[k];
            if(p->kind!=MK_AIR && p->kind!=MK_NODE && p->kind!=MK_ME) continue;
            watched *w=&seen[k];
            if(w->gen!=p->gen) *w=(watched){.gen=p->gen};
            if(p->last<=w->last || p->last>now) continue;
            w->last=p->last;
            for(int i=0;i<n;i++) if(f[i]) {
                const ls_sketch_t *s=f[i];
                int event=lap_fence_update(s->lat,s->lon,s->n,p->lat/1e6,p->lon/1e6,&w->state[i]);
                if(!event) continue;
                char who[32];
                const char *kind=p->kind==MK_AIR?"AIR":"NODE";
                if(p->kind==MK_ME) strcpy(who,"YOU");
                else if(p->name[0]) snprintf(who,sizeof who,"%s %.13s",kind,p->name);
                else snprintf(who,sizeof who,"%s %08lx",kind,(unsigned long)(uint32_t)p->id);
                snprintf(pending[(head+count)%16],80,"%s %s %s",who,event>0?"entered":"left",s->name);
                if(count<16) count++;else head=(head+1)%16;
            }
        }
        mk_drop();
    }
    if(!count || (sent && now-sent<4)) return false;
    snprintf(out,cap,"%s",pending[head]);
    head=(head+1)%16;count--;sent=now;
    return true;
}
