#include "ls_geo_grid.h"
#include <math.h>
#include <string.h>
#include <limits.h>

static uint64_t pack(unsigned z,uint32_t x,uint32_t y)
{
    return (uint64_t)z<<56 | (uint64_t)x<<24 | y;
}

uint64_t geo_parent(uint64_t key,unsigned z)
{
    unsigned level=key>>56;
    if(level<z || level>15) return 0;
    return pack(z,((key>>24)&0xffffff)>>(level-z),(key&0xffffff)>>(level-z));
}

uint64_t geo_key(int32_t lat,int32_t lon,unsigned z)
{
    double a=fmax(-85.05112878,fmin(85.05112878,lat/1e7));
    double y=.5-asinh(tan(a*0.0174532925199433))/6.283185307179586;
    uint32_t x=(uint32_t)(((int64_t)lon+1800000000)*GEO_WORLD/3600000000LL);
    uint32_t iy=(uint32_t)fmax(0,fmin(GEO_WORLD-1,y*GEO_WORLD));
    return geo_parent(pack(15,x&(GEO_WORLD-1),iy),z);
}

bool geo_valid(const geo_sample *p)
{
    unsigned k=GEO_KIND(p->series);
    return k>0 && k<GEO_COUNT && p->lat_e7>=-900000000 && p->lat_e7<=900000000 &&
        p->lon_e7>=-1800000000 && p->lon_e7<=1800000000 && p->value>=-2000 &&
        p->value<=(k==GEO_AIR ? 32000 : 1000);
}

bool geo_merge(geo_row *a,const geo_row *b)
{
    int64_t sum;
    if(a->series!=b->series || a->site!=b->site || a->key!=b->key || a->hour!=b->hour ||
       UINT32_MAX-a->n<b->n || __builtin_add_overflow(a->sum,b->sum,&sum)) return false;
    a->sum=sum;
    if(!a->n || a->peak<b->peak) a->peak=b->peak;
    a->n+=b->n;
    if(a->last<b->last) a->last=b->last;
    a->flags|=b->flags;
    return true;
}

bool geo_accumulate(geo_stat *s,const geo_row *r,uint32_t now,uint32_t span)
{
    int64_t raw;
    if(!r->n || now<r->last || now-r->last>span || UINT32_MAX-s->n<r->n ||
       __builtin_add_overflow(r->sum,s->raw,&raw)) return false;
    s->raw=raw;
    double w=exp2(-(double)(now-r->last)/604800.);
    s->sum+=w*r->sum;
    s->weight+=w*r->n;
    if(!s->n || r->peak>s->peak) s->peak=r->peak;
    if(r->last>s->last) s->last=r->last;
    s->n+=r->n;
    return true;
}

/* Fixed -100 to -40 dBm. Never stretch a quiet visit to fill the scale. */
int geo_colour(int v)
{
    return (v>=-880)+(v>=-760)+(v>=-640)+(v>=-520);
}

uint8_t geo_dots(uint32_t age,uint32_t span,unsigned n,unsigned phase)
{
    static const uint8_t masks[2][5]={{1,129,149,189,255},{8,72,106,123,255}};
    if(!n || age>span) return 0;
    if(n==1) return phase&1 ? 8 : 64;
    int level=age>span*3/4 ? 0 : age>span/2 ? 1 : age>span/4 ? 2 : age>span/12 ? 3 : 4;
    if(n<4 && level>2) level=2;
    return masks[phase&1][level];
}
