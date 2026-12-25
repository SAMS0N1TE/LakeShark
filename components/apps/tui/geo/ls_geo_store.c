#include "ls_geo_grid.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "geo v1 requires little endian"
#endif
_Static_assert(sizeof(geo_row)==48 && sizeof(geo_page)==GEO_PAGE &&
               offsetof(geo_page,rows)==64,"geo v1 disk layout");
enum { RESERVE=1, DATA, INDEX };
#define MAGIC 0x314f4547u
static uint32_t checksum(geo_page *p)
{
    uint32_t old=p->crc,c=~0u;
    p->crc=0;
    const uint8_t *b=(const uint8_t *)p;
    for(unsigned i=0;i<sizeof(*p);i++) {
        c^=b[i];
        for(int k=0;k<8;k++) c=c&1 ? (c>>1)^0xedb88320u : c>>1;
    }
    p->crc=old;
    return ~c;
}

/* One complete batch always fits one page. A torn page cannot publish one
 * level without the other two. The sector offset is the sequence number. */
bool geo_page_read(geo_page *p,uint32_t day,uint32_t seq)
{
    if(p->magic!=MAGIC || p->kind!=DATA || p->version!=1 || p->day!=day ||
       p->seq!=seq || seq>=GEO_LIMIT || !(seq%32) || seq%32==31 ||
       !p->used || p->used>GEO_MAX_ROWS || p->bytes!=48*p->used ||
       p->crc!=checksum(p)) return false;
    unsigned levels=0;
    for(unsigned i=0;i<p->used;i++) {
        geo_row *r=p->rows+i;
        unsigned z=r->key>>56;
        if(!r->n || r->last/86400!=day || r->hour!=r->last/3600 ||
           (z!=8 && z!=12 && z!=15) || (r->key&0xffffff)>=(1u<<(z+5)) ||
           ((r->key>>24)&0xffffff)>=(1u<<(z+5)) ||
           !GEO_KIND(r->series) || GEO_KIND(r->series)>=GEO_COUNT ||
           r->sum < -2000LL*r->n || r->sum>32000LL*r->n) return false;
        levels|=1u<<z;
    }
    return levels==((1u<<8)|(1u<<12)|(1u<<15));
}

#ifndef ESP_PLATFORM
/* Host SD writer. Board builds only have the reader. A reservation consumes
 * all 32 page numbers even if power fails before the first data write. */
#ifdef _WIN32
#include <io.h>
#define sync_file(f) _commit(_fileno(f))
#else
#include <unistd.h>
#define sync_file(f) fsync(fileno(f))
#endif
#include <errno.h>
#include <dirent.h>

bool geo_open(geo_store *s,const char *sd,uint32_t day,geo_visit visit,void *arg)
{
    memset(s,0,sizeof(*s));
    s->fault=true;
    if(!sd || day<18262 || day>49710) return false;
    s->day=day;
    char dir[224];
    if(snprintf(dir,sizeof(dir),"%s/lakeshark/geo/v1",sd)>=(int)sizeof(dir)) return false;
    DIR *d=opendir(dir);
    if(!d) return false;
    struct dirent *ent;
    while((ent=readdir(d))) {
        unsigned v;
        char suffix;
        if(strlen(ent->d_name)!=9 || sscanf(ent->d_name,"%5u.geo%c",&v,&suffix)!=1 ||
           strcmp(ent->d_name+5,".geo")) continue;
        if(v>day) { closedir(d); return false; }
        if(day-v>=30) {
            char old[256];
            snprintf(old,sizeof(old),"%s/%05u.geo",dir,v);
            if(remove(old)) { closedir(d); return false; }
        }
    }
    closedir(d);
    for(uint32_t n=day-29;n<=day;n++) {
        snprintf(s->path,sizeof(s->path),"%s/%05u.geo",dir,n);
        FILE *f=fopen(s->path,"rb");
        if(!f) { if(errno==ENOENT) continue; return false; }
        if(fseek(f,0,SEEK_END)!=0) { fclose(f); return false; }
        long len=ftell(f);
        if(len<0 || len>GEO_LIMIT*GEO_PAGE) { fclose(f); return false; }
        rewind(f);
        unsigned pages=(len+GEO_PAGE-1)/GEO_PAGE;
        if(n==day) s->reserved=(pages+31)&~31u;
        bool valid=false;
        for(unsigned j=0;j<pages;j++) {
            geo_page *p=&s->page;
            if(fread(p,1,GEO_PAGE,f)!=GEO_PAGE) { s->torn++; break; }
            if(!(j%32)) {
                valid=p->magic==MAGIC && p->kind==RESERVE && p->day==n && p->seq==j &&
                    p->end==j+32 && checksum(p)==p->crc;
                if(!valid) s->torn++;
            } else if(valid && j%32!=31 && p->magic) {
                if(!geo_page_read(p,n,j)) { s->torn++; continue; }
                if(visit) for(unsigned i=0;i<p->used;i++) visit(p->rows+i,arg);
            }
        }
        bool ok=!ferror(f);
        fclose(f);
        if(!ok) return false;
    }
    memset(&s->page,0,sizeof(s->page));
    s->fault=false;
    return true;
}

static bool write_page(geo_store *s,geo_page *p,unsigned type,unsigned seq)
{
    if(s->fault || seq>=GEO_LIMIT) return false;
    p->magic=MAGIC; p->version=1; p->kind=type; p->seq=seq; p->day=s->day;
    p->bytes=p->used*48;
    p->crc=checksum(p);
    FILE *f=fopen(s->path,"r+b");
    if(!f && !seq && errno==ENOENT) f=fopen(s->path,"w+b");
    s->written++;
    bool ok=f && !fseek(f,(long)seq*GEO_PAGE,SEEK_SET) &&
        fwrite(p,1,GEO_PAGE,f)==GEO_PAGE && !fflush(f) && !sync_file(f);
    if(f && fclose(f)!=0) ok=false;
    if(!ok) s->fault=true;
    return ok;
}

static int order(const void *va,const void *vb)
{
    const geo_row *a=va,*b=vb;
    if(a->series!=b->series) return a->series<b->series ? -1 : 1;
    if(a->key!=b->key) return a->key<b->key ? -1 : 1;
    if(a->hour!=b->hour) return a->hour<b->hour ? -1 : 1;
    return (a->site>b->site)-(a->site<b->site);
}

/* Each turn does at most one write. Continue until the page and pending
 * index are both clear. Expired reservations are never reused. */
bool geo_flush(geo_store *s,uint32_t now,bool force)
{
    geo_page *p=&s->page;
    if(s->fault || now/86400!=s->day || (p->used && now<s->dirty_since)) return false;
    if(s->used==31) {
        geo_page idx={0};
        memcpy(idx.rows,s->index,sizeof(s->index));
        if(!write_page(s,&idx,INDEX,s->reserved-1)) return false;
        s->used=0;
        return true;
    }
    if(!p->used || (!force && now-s->dirty_since<60 && p->used<=81)) return true;
    if(!s->used) {
        if(s->reserved>=GEO_LIMIT) return false;
        geo_page hdr={.end=s->reserved+32};
        if(!write_page(s,&hdr,RESERVE,s->reserved)) return false;
        s->reserved+=32;
        s->used=1;
        return true;
    }
    qsort(p->rows,p->used,sizeof(*p->rows),order);
    p->first=p->west=p->south=UINT32_MAX;
    p->series=p->rows[0].series;
    for(unsigned i=0;i<p->used;i++) {
        geo_row *r=&p->rows[i];
        uint32_t x=(r->key>>24)&0xffffff,y=r->key&0xffffff;
        if(p->first>r->last) p->first=r->last;
        if(p->last<r->last) p->last=r->last;
        if(x<p->west) p->west=x;
        if(x>p->east) p->east=x;
        if(y<p->south) p->south=y;
        if(y>p->north) p->north=y;
        if(p->series!=r->series) p->series=0;
    }
    if(!write_page(s,p,DATA,s->reserved-32+s->used)) return false;
    s->index[s->used-1]=p->last;
    s->used++;
    memset(p,0,sizeof(*p));
    s->dirty_since=0;
    return true;
}

bool geo_store_add(geo_store *s,const geo_sample *p)
{
    if(s->fault || !geo_valid(p) || p->utc/86400!=s->day ||
       ((!s->used || s->used==31) && s->reserved>=GEO_LIMIT)) { s->drops++; return false; }
    geo_page *b=&s->page;
    unsigned next=b->used,slot[3];
    const int z[]={8,12,15};
    geo_row copy[3];
    uint64_t leaf=geo_key(p->lat_e7,p->lon_e7,15);
    for(int i=0;i<3;i++) {
        geo_row r={geo_parent(leaf,z[i]),p->site,p->value,p->series,p->utc/3600,1,p->value,p->utc,p->flags};
        unsigned j=0;
        while(j<b->used && order(&b->rows[j],&r)) j++;
        if(j==b->used) { slot[i]=next++; copy[i]=r; }
        else {
            slot[i]=j;
            copy[i]=b->rows[j];
            if(!geo_merge(copy+i,&r)) { s->drops++; return false; }
        }
    }
    if(next>GEO_MAX_ROWS) { s->drops++; return false; }
    for(int i=0;i<3;i++) b->rows[slot[i]]=copy[i];
    if(!b->used) s->dirty_since=p->utc;
    b->used=next;
    return true;
}
#endif
