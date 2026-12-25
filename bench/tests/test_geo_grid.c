#include "ls_geo_grid.h"
#include <math.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MD(p) _mkdir(p)
#else
#define MD(p) mkdir(p,0700)
#endif

static geo_store store;
static geo_stat stats[16];
enum { DAY=20500, NOW=DAY*86400 };
static geo_sample a={-123400000,-10000,GEO_SERIES(GEO_WIFI,0,6),NOW+10,1,-900};
static void see(const geo_row *r,void *unused)
{
    assert(geo_accumulate(&stats[r->key>>56],r,NOW+7*86400+10,30*86400));
}
static void save(void)
{
    while(store.page.used || store.used==31) {
        unsigned w=store.written;
        assert(geo_flush(&store,a.utc,true));
        assert(store.written==w+1);
    }
}
int main(int argc,char **argv)
{
    assert(argc==2);
    const char *sd=argv[1];
    const char *mode=getenv("GEO_CASE");
    assert(mode);
    assert(!geo_open(&store,"missing",DAY,NULL,NULL));
    assert(geo_open(&store,sd,DAY,NULL,NULL));
    if(!strcmp(mode,"merge")) {
        assert(geo_key(0,1800000000,15)==geo_key(0,-1800000000,15));
        assert((geo_key(900000000,0,15)&0xffffff)==0);
        assert((geo_key(-900000000,0,15)&0xffffff)==GEO_WORLD-1);
        assert(((geo_key(-1,-1,15)>>24)&0xffffff)==GEO_WORLD/2-1);
        assert(geo_store_add(&store,&a)); save();
        assert(geo_open(&store,sd,DAY+7,NULL,NULL));
        a.utc+=604800; a.value=-600;
        assert(geo_store_add(&store,&a)); save();
        assert(geo_open(&store,sd,DAY+7,see,NULL));
        for(int i=0;i<3;i++) {
            geo_stat s=stats[(int[]){8,12,15}[i]];
            assert(s.n==2 && s.raw/2==-750 && s.peak==-600 && s.sum/s.weight==-700);
        }
        assert(!geo_open(&store,sd,DAY,NULL,NULL));
        assert(geo_open(&store,sd,DAY+40,see,NULL) && stats[8].n==2);
        geo_row x={.n=UINT32_MAX},y={.n=1};
        assert(!geo_merge(&x,&y));
        x.n=0; x.sum=INT64_MAX; y.sum=1;
        assert(!geo_merge(&x,&y) && x.sum==INT64_MAX);
    } else if(!strcmp(mode,"recover")) {
        for(int i=0;i<64;i++) {
            assert(geo_store_add(&store,&a)); save();
            if(i==2) {
                FILE *f=fopen(store.path,"r+b");
                assert(f && !fseek(f,65*4096+103,SEEK_SET));
                fputc(0x7e,f);
                fclose(f);
            }
            memset(stats,0,sizeof(stats));
            assert(geo_open(&store,sd,DAY,see,NULL));
            assert(stats[15].n==i+1-(i>=2) && stats[8].n==stats[15].n);
        }
        assert(!geo_store_add(&store,&a) && store.reserved==2048 && store.torn==1);
    } else {
        for(int i=0;i<1440;i++) {
            a.utc=NOW+60*i;
            for(int j=0;j<100;j++) assert(geo_store_add(&store,&a));
            assert(store.page.used==3);
            save();
        }
        assert(store.written==1536);
        for(int i=0;i<480;i++) {
            for(int j=0;j<28;j++) { a.site=j+2; assert(geo_store_add(&store,&a)); }
            a.site=100;
            assert(!geo_store_add(&store,&a) && store.page.used==84);
            save();
        }
        assert(store.written==2048 && !geo_store_add(&store,&a));
        assert(geo_flush(&store,a.utc,true) && store.written==2048);
        assert(geo_open(&store,sd,DAY+1,NULL,NULL));
        a.utc=NOW+86400;
        assert(geo_store_add(&store,&a));
        assert(geo_flush(&store,a.utc,false) && !store.written);
        strcpy(store.path,"absent/failed.geo");
        assert(!geo_flush(&store,a.utc+60,false) && store.fault && store.page.used==3);
        assert(!geo_store_add(&store,&a));
    }
    puts("OK");
}
