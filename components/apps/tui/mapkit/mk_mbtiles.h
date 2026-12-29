/* Read-only SQLite 3 file format, flat MBTiles schema. One page of
   scratch and one bounded payload, no SQL interpreter or file writes. */
#pragma once
#include <stdio.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

typedef struct { FILE *file; uint8_t *page; unsigned size,usable; } mb_db;
typedef struct { const uint8_t *p,*end; } mb_span;
typedef struct { unsigned type,n; const uint8_t *data; } mb_field;
static unsigned mb16(const uint8_t *p) { return p[0]*256u+p[1]; }
static uint32_t mb32(const uint8_t *p) { return (uint32_t)mb16(p)<<16 | mb16(p+2); }
static bool mb_page(mb_db *db,uint32_t page)
{
    if(!page || page-1>(unsigned long)LONG_MAX/db->size) return false;
    long offset=(long)(page-1)*db->size;
    return !fseek(db->file,offset,SEEK_SET) && fread(db->page,1,db->size,db->file)==db->size;
}
static bool mb_var(mb_span *s,uint64_t *out)
{
    uint64_t v=0;
    for(int i=0;i<9 && s->p<s->end;i++) {
        unsigned b=*s->p++;
        if(i==8) { *out=v*256+b;return true; }
        v=v*128+(b&127);
        if(b<128) { *out=v;return true; }
    }
    return false;
}
static bool mb_record(mb_span s,mb_field *fields,int n)
{
    static const uint8_t widths[]={0,1,2,3,4,6,8,8,0,0};
    uint64_t len;
    const uint8_t *start=s.p;
    if(!mb_var(&s,&len) || len>(size_t)(s.end-start) || len<(size_t)(s.p-start)) return false;
    const uint8_t *data=start+len,*end=s.end;
    s.end=data;
    for(int i=0;i<n;i++) {
        uint64_t t;
        if(!mb_var(&s,&t) || t>UINT32_MAX || t==10 || t==11) return false;
        unsigned bytes=t<10 ? widths[t] : (unsigned)(t-12)/2;
        if(bytes>(size_t)(end-data)) return false;
        fields[i]=(mb_field){(unsigned)t,bytes,data};
        data+=bytes;
    }
    return s.p==s.end && data==end;
}
static uint64_t mb_number(mb_field f)
{
    if(f.type==8 || f.type==9) return f.type-8;
    if(f.type<1 || f.type>6 || (f.data[0]&128)) return UINT64_MAX;
    uint64_t v=0;
    for(unsigned i=0;i<f.n;i++) v=v*256+f.data[i];
    return v;
}
static bool mb_equal(mb_field f,const char *str)
{
    return f.n==strlen(str) && !memcmp(f.data,str,f.n);
}
static bool mb_schema(mb_db *db,uint32_t *table,uint32_t *index)
{
    if(!mb_page(db,1)) return false;
    uint8_t *p=db->page+100,*end=db->page+db->usable;
    unsigned cells=mb16(p+3);
    if(p[0]!=13 || cells>(db->usable-108)/2) return false;
    for(unsigned i=0;i<cells;i++) {
        unsigned off=mb16(p+8+2*i);
        if(off>=db->usable) return false;
        mb_span s={db->page+off,end};
        uint64_t len,id;
        mb_field f[5];
        if(!mb_var(&s,&len) || !mb_var(&s,&id) || len>(size_t)(end-s.p)) return false;
        s.end=s.p+len;
        if(!mb_record(s,f,5) || !mb_equal(f[2],"tiles")) continue;
        uint64_t root=mb_number(f[3]);
        if(root<2 || root>UINT32_MAX) continue;
        if(mb_equal(f[0],"table")) *table=(uint32_t)root;
        if(mb_equal(f[0],"index")) *index=(uint32_t)root;
    }
    return *table && *index;
}
static int mb_compare(const mb_field *f,const unsigned *key)
{
    for(int i=0;i<3;i++) {
        uint64_t n=mb_number(f[i]);
        if(n!=key[i]) return n<key[i] ? -1 : 1;
    }
    return 0;
}
/* Search the coordinate index, then the rowid tree. In an index a
   separator can itself be the requested record. */
static size_t mb_lookup(mb_db *db,uint32_t root,const unsigned key[3],uint64_t *id,
                        uint8_t *payload,size_t cap)
{
    for(int depth=0;depth<16;depth++) {
        if(!mb_page(db,root)) return 0;
        uint8_t *p=db->page,*end=p+db->usable;
        bool leaf=p[0]==(payload?13:10);
        if(!leaf && p[0]!=(payload?5:2)) return 0;
        unsigned base=leaf?8:12,lo=0,hi=mb16(p+3);
        if(hi>(db->usable-base)/2) return 0;
        uint32_t child=leaf?0:mb32(p+8);
        while(lo<hi) {
            unsigned mid=(lo+hi)/2,off=mb16(p+base+2*mid);
            if(off>=db->usable-(leaf?0:4)) return 0;
            mb_span s={p+off+(leaf?0:4),end};
            uint64_t len=0,row;
            if((leaf || !payload) && !mb_var(&s,&len)) return 0;
            int cmp;
            if(!payload) {
                mb_field f[4];
                if(len>(size_t)(end-s.p)) return 0;
                s.end=s.p+len;
                if(!mb_record(s,f,4)) return 0;
                cmp=mb_compare(f,key);
                if(!cmp) { *id=mb_number(f[3]);return *id && *id!=UINT64_MAX; }
            } else {
                if(!mb_var(&s,&row)) return 0;
                cmp=row<*id?-1:row>*id?1:0;
                if(!cmp && leaf) {
                    if(!len || len>cap) return 0;
                    unsigned u=db->usable,local=(unsigned)len;
                    if(len>u-35) {
                        unsigned min=(u-12)*32/255-23;
                        local=min+((unsigned)len-min)%(u-4);
                        if(local>u-35) local=min;
                    }
                    if(local+(len>local?4:0)>(size_t)(end-s.p)) return 0;
                    memcpy(payload,s.p,local);
                    const uint8_t *next=s.p+local;
                    for(size_t done=local;done<len;) {
                        uint32_t pg=mb32(next);
                        if(!mb_page(db,pg)) return 0;
                        size_t take=len-done<u-4 ? len-done : u-4;
                        memcpy(payload+done,p+4,take);
                        next=p;done+=take;
                    }
                    mb_field f[4];
                    if(!mb_record((mb_span){payload,payload+len},f,4) || mb_compare(f,key) ||
                       f[3].type<12 || (f[3].type&1)) return 0;
                    memmove(payload,f[3].data,f[3].n);
                    return f[3].n;
                }
            }
            if(cmp<0) lo=mid+1;
            else { hi=mid;if(!leaf) child=mb32(p+off); }
        }
        if(!child) break;
        root=child;
    }
    return 0;
}
static size_t mb_read(FILE *file,unsigned z,unsigned x,unsigned y,uint8_t *buf,size_t cap,uint8_t *page)
{
    if(z>22 || x>=(1u<<z) || y>=(1u<<z) || fread(page,1,100,file)!=100 ||
       memcmp(page,"SQLite format 3",16)) return 0;
    unsigned size=mb16(page+16);
    if(size==1) size=65536;
    if(size<512 || (size&(size-1)) || size-page[20]<480) return 0;
    mb_db db={file,page,size,size-page[20]};
    unsigned key[]={z,x,(1u<<z)-1-y};
    uint32_t table=0,index=0;
    uint64_t id=0;
    if(!mb_schema(&db,&table,&index) || !mb_lookup(&db,index,key,&id,NULL,0)) return 0;
    return mb_lookup(&db,table,key,&id,buf,cap);
}
