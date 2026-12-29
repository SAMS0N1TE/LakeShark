/* Only the map worker touches the card and the JPEG engine. The UI lends
   one destination and replaces the wanted tile list on each change of view. */
#include "mk.h"
#include "../ls_lap_jpeg.h"
#include "mk_mbtiles.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

enum { SLOTS=12, MAX_JPEG=192*1024 };
typedef struct { unsigned x,y,z,layer; } tile_id;
typedef struct { tile_id key; uint16_t *pixels; unsigned tried; } slot;
static EXT_RAM_BSS_ATTR slot tiles[SLOTS];
static EXT_RAM_BSS_ATTR tile_id wanted[SLOTS];
static int count;
static atomic_flag lock=ATOMIC_FLAG_INIT;
static atomic_bool stop;
static unsigned revision;
static bool equal(tile_id a,tile_id b)
{
    return a.x==b.x && a.y==b.y && a.z==b.z && a.layer==b.layer;
}
static bool visible(tile_id k)
{
    for(int i=0;i<count;i++) if(equal(wanted[i],k)) return true;
    return false;
}
static int find_tile(tile_id k)
{
    for(int i=0;i<SLOTS;i++) if(equal(tiles[i].key,k)) return i;
    return -1;
}

static uint16_t *load(tile_id k)
{
    static const char *const names[]={"","street","satellite","topo"};
#ifdef ESP_PLATFORM
    const char *root="/sdcard/maps";
    if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<2*1024*1024) return NULL;
#else
    const char *root=getenv("LSSIM_IMAGES");
    if(!root) return NULL;
#endif
    char path[320];
    if(strlen(root)>260 || k.layer<1 || k.layer>3) return NULL;
    snprintf(path,sizeof path,"%s/%s/%u/%u/%u.jpg",root,names[k.layer],k.z,k.x,k.y);
    FILE *f=fopen(path,"rb");
    if(!f) {
        snprintf(path,sizeof path,"%s/%s/%u/%u/%u.jpeg",root,names[k.layer],k.z,k.x,k.y);
        f=fopen(path,"rb");
    }
    bool db=!f;
    if(db) {
        snprintf(path,sizeof path,"%s/%s.mbtiles",root,names[k.layer]);
        f=fopen(path,"rb");
    }
    if(!f) return NULL;
    uint8_t *buf=ls_jpeg_alloc(MAX_JPEG+65536);
    size_t n=0;
    if(buf) {
        if(db) n=mb_read(f,k.z,k.x,k.y,buf,MAX_JPEG,buf+MAX_JPEG);
        else {
            n=fread(buf,1,MAX_JPEG+1,f);
            if(n>MAX_JPEG || ferror(f)) n=0;
        }
    }
    fclose(f);
    ls_jpeg_head_t h;
    int stride=0;
    bool room=false;
    uint16_t *px=NULL;
    if(n>4 && buf[n-2]==255 && buf[n-1]==217 && ls_jpeg_head(buf,n,&h) &&
       h.baseline && h.w==256 && h.h==256) {
        px=ls_jpeg_engine_decode(buf,n,&h,&stride,&room);
        if(px && stride!=256) { ls_jpeg_free(px);px=NULL; }
    }
    ls_jpeg_free(buf);
    return px;
}

static void unlock(void) { atomic_flag_clear(&lock); }
void mk_photo_step(void)
{
    if(atomic_flag_test_and_set(&lock)) return;
    if(atomic_exchange(&stop,false)) {
        count=0;
        unlock();
        for(int i=0;i<SLOTS;i++) {
            if(atomic_flag_test_and_set(&lock)) { atomic_store(&stop,true);return; }
            uint16_t *old=tiles[i].pixels;tiles[i]=(slot){0};revision++;
            unlock();
            ls_jpeg_free(old);
        }
        return;
    }
    unsigned now=mk_now();
    tile_id k={0};
    int at=-1;
    for(int i=0;i<count;i++) {
        int hit=find_tile(wanted[i]);
        if(hit>=0 && (tiles[hit].pixels || now-tiles[hit].tried<15)) continue;
        k=wanted[i];at=hit;break;
    }
    if(!k.layer) { unlock();return; }
    if(at<0) for(int i=0;i<SLOTS;i++) {
        if(!visible(tiles[i].key) && (at<0 || tiles[i].tried<tiles[at].tried)) at=i;
    }
    unlock();
    if(at<0) return;
    uint16_t *px=load(k);
    if(!atomic_flag_test_and_set(&lock)) {
        if(visible(k)) {
            uint16_t *old=tiles[at].pixels;
            tiles[at]=(slot){k,px,now};revision++;
            px=old;
        }
        unlock();
    }
    ls_jpeg_free(px);
}

/* A 50% mix on ground, 25% on other vector ink. Compute components
   independently so green never carries into red. */
static inline uint16_t mean565(uint16_t a,uint16_t b)
{
    return (a&b)+(((a^b)&0xf7de)>>1);
}
unsigned mk_photo(unsigned layer,int z,double cx,double cy,double step,int w,int h,
                  const uint16_t *src,uint16_t *dst,uint16_t ground,unsigned serial)
{
    static unsigned last_rev,last_serial,output,generation;
    static double lx,ly,ls;
    static int lw,lh,lz;
    static unsigned ll;
    static uint16_t *last;
    if(!layer) { atomic_store(&stop,true);last=NULL;return 0; }
    if(!src || !dst || z<0 || z>22 || step<=0 || atomic_flag_test_and_set(&lock)) return 0;
    atomic_store(&stop,false);
    if(revision==last_rev && serial==last_serial && last==dst && lx==cx && ly==cy &&
       ls==step && lw==w && lh==h && lz==z && ll==layer) { unlock(); return output; }
    lx=cx;ly=cy;ls=step;lw=w;lh=h;lz=z;ll=layer;last_rev=revision;last_serial=serial;last=dst;
    int size=1<<z;
    double left=cx-w*.5*step,top=cy-h*.5*step;
    int mx=(int)floor(cx/256),my=(int)floor(cy/256);
    count=0;
    bool any=false;
    for(int r=0;r<=SLOTS && count<SLOTS;r++) for(int dy=-r;dy<=r && count<SLOTS;dy++)
        for(int dx=-r;dx<=r && count<SLOTS;dx++) {
            if(abs(dx)!=r && abs(dy)!=r) continue;
            int x=mx+dx,y=my+dy;
            if(y<0 || y>=size || (x+1)*256<=left || x*256>=left+w*step ||
               (y+1)*256<=top || y*256>=top+h*step) continue;
            tile_id k={(unsigned)x&(size-1),(unsigned)y,(unsigned)z,layer};
            if(!visible(k)) wanted[count++]=k;
            int hit=find_tile(k);
            if(hit<0 || !tiles[hit].pixels) continue;
            if(!any) memcpy(dst,src,(size_t)w*h*2);
            any=true;
            int x0=(int)ceil((x*256-left)/step),x1=(int)ceil(((x+1)*256-left)/step);
            int y0=(int)ceil((y*256-top)/step),y1=(int)ceil(((y+1)*256-top)/step);
            if(x0<0) x0=0;
            if(x1>w) x1=w;
            if(y0<0) y0=0;
            if(y1>h) y1=h;
            int32_t inc=(int32_t)lround(step*65536),sx=(int32_t)lround((left+x0*step-x*256)*65536);
            for(int j=y0;j<y1;j++) {
                int v=(int)floor(top+j*step-y*256);
                if((unsigned)v>=256) continue;
                const uint16_t *p=tiles[hit].pixels+256*v;
                int32_t fx=sx;
                for(int i=x0;i<x1;i++,fx+=inc) {
                    if((unsigned)fx>=256u*65536) continue;
                    int pos=j*w+i;
                    uint16_t a=src[pos],b=mean565(a,p[fx>>16]);
                    dst[pos]=a==ground ? b : mean565(a,b);
                }
            }
        }
    output=any ? (++generation)|0x40000000u : 0;
    unlock();
    return output;
}
