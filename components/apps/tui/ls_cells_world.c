/* World manifest, build feeds and region grid, run by the cells worker. */
#include "esp_attr.h"
#include "esp_timer.h"
#ifndef LS_CARTOCORE_HOST
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_sdcard.h"
#endif
#include "ls_cells_world_service.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef LS_CARTOCORE_HOST
#include "lssim_carto_card.h"
#define vTaskDelay(ticks) ((void)(ticks))
#endif

/* Read the pod's merged region manifest in bounded space. Only the requested
   country gets region rows. The same reader handles the two build feeds. */
#define WORLD_JSON CELLS_ROOT CELLS_WORLD "cells/regions.json"
static EXT_RAM_BSS_ATTR ls_world_view world_work,world_pub;
static EXT_RAM_BSS_ATTR uint8_t world_cover[CELLS_BITS],world_want[CELLS_BITS],world_record_cover[CELLS_BITS];
static EXT_RAM_BSS_ATTR uint8_t world_inventory[65536];
static struct {
    bool loaded,dirty;
    unsigned stage,feeds;
    uint32_t generation;
    int64_t scanned_at,status_at;
    char country[3],preview[8];
    uint32_t preview_generation;
    int64_t preview_at;
    bool preview_us;

} world;
static EXT_RAM_BSS_ATTR char world_preview_mail[8];
static bool world_preview_us;
static EXT_RAM_BSS_ATTR int64_t world_seen_until; /* guarded by cells_take */
static EXT_RAM_BSS_ATTR struct {
    int fd;
    size_t at,n;
    bool error;
    int64_t since;
    char key[8][24],text[1353],want[8],cc[3];
    char queue[1353],next[1353];
    unsigned built,need,region_count,region_first,next_count;
    double eta;
    ls_world_build build[676];
    struct { char code[8];uint16_t built,need; } region[LS_WORLD_ROWS];
    unsigned version,ix[8],x,mask;
    double number;
    bool active,matched,building,status,live,regions,countries;
    ls_world_row row;
    uint8_t bytes[8192],published[85],building_bits[85];
} wj;

static int world_peek(void) {
    if(wj.at==wj.n) {
        ssize_t n=read(wj.fd,wj.bytes,sizeof(wj.bytes));
        ls_cells_world_io.pause(&wj.since);
        if(n<=0) { wj.error|=n<0;return -1; }
        wj.at=0;wj.n=(size_t)n;
    }
    return wj.bytes[wj.at];
}
static int world_space(void) {
    int c;
    while((c=world_peek())>=0 && isspace(c))wj.at++;
    return c;
}
static bool world_string(char *out,size_t cap) {
    static const char latin[]="AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    size_t n=0;
    for(;;) {
        int c=world_peek();
        if(c<0)return false;
        wj.at++;
        if(c=='"')break;
        if(c=='\\') {
            c=world_peek();
            if(c<0)return false;
            wj.at++;
            if(c=='u') {
                unsigned u=0;
                for(unsigned i=0;i<4;i++) {
                    int h=world_peek();
                    if(h<0 || !isxdigit(h))return false;
                    wj.at++;u=u*16+(unsigned)(h<='9'?h-'0':(h|32)-'a'+10);
                }
                c=u>=32 && u<127?(int)u:u>=192 && u<=255?latin[u-192]:' ';
            } else if(strchr("bfnrt",c))c=' ';
            else if(!strchr("\"\\/",c))return false;
        } else if(c<32)return false;
        // Publisher escapes Unicode. Also accept raw UTF-8 continuation bytes unchanged.
        if(n+1<cap)out[n++]=(char)c;
    }
    out[n]=0;
    return true;
}
static bool world_code(const char *s) {
    if(strlen(s)<2 || s[0]<'A' || s[0]>'Z' || s[1]<'A' || s[1]>'Z')return false;
    if(!s[2])return true;
    if(s[2]!='-' || !s[3] || strlen(s)>7)return false;
    for(const char *p=s+3;*p;p++)if(!isupper((unsigned char)*p) && !isdigit((unsigned char)*p))return false;
    return true;
}
static void world_mark(uint8_t bits[85],const char *code) {
    unsigned i=ls_world_iso(code);bits[i/8]|=(uint8_t)(1u<<(i&7));
}
static bool world_is(unsigned d,const char *key) { return !strcmp(wj.key[d],key); }
static bool world_entry(uint32_t id,uint32_t *size,uint8_t sha[32]) {
    return ls_cells_world_io.find(true,id,size,sha,NULL);
}
static uint32_t world_key_queued(const char *code,bool create,bool *was_queued) {
    uint32_t h=2166136261u;
    for(const char *p=code;*p;p++)h=(h^(uint8_t)*p)*16777619u;
    uint32_t free_key=0;
    size_t n=strlen(code);
    for(unsigned i=0;i<8;i++) {
        const uint32_t key=0x57520000u|((h+i)&0xffffu);
        char name[64];bool queued;struct stat st;
        char path[64];
        snprintf(path,sizeof(path),CELLS_ROOT "installed/%08lx.ccpi",(unsigned long)key);
        if(stat(path,&st)) { if(errno==ENOENT && !free_key)free_key=key;continue; }
        if(ls_cells_world_io.record_read(path,world_record_cover,name,&queued) && !strncmp(name,code,n) && name[n]==' ') {
            if(was_queued)*was_queued=queued;
            return key;
        }
    }
    return create?free_key:0;
}
static uint32_t world_key(const char *code,bool create) { return world_key_queued(code,create,NULL); }
/* Inventory starts at zero, with the names found on the card marked below.
   Cache one size/SHA check per layer per cell even when regions overlap. */
enum { W_FILE=1,W_DETAIL_FILE=2,W_CHECKED=4,W_HAVE=8,W_DETAIL=16,W_OLD=32,W_NEEDS_DETAIL=64,W_RESUME=128 };
static void world_files(void) {
    memset(world_inventory,0,sizeof(world_inventory));
    DIR *d=opendir(CELLS_ROOT CELLS_WORLD "cells");
    if(!d)return;
    struct dirent *e;
    while((e=readdir(d))) {
        unsigned x,y;int end=0;
        ls_cells_world_io.pause(&wj.since);
        if(sscanf(e->d_name,"8-%u-%u%n",&x,&y,&end)!=2 || x>255 || y>255)continue;
        const char *suffix=e->d_name+end;
        if(!strcmp(suffix,".ctile"))world_inventory[x*256+y]|=W_FILE;
        else if(!strcmp(suffix,".detail.ctile"))world_inventory[x*256+y]|=W_DETAIL_FILE;
        else if(!strcmp(suffix,".ctile.part") || !strcmp(suffix,".detail.ctile.part"))world_inventory[x*256+y]|=W_RESUME;
    }
    closedir(d);
}
static void world_count_cell(unsigned at) {
    uint8_t bit=(uint8_t)(1u<<(at&7));
    if(world_cover[at/8]&bit) { wj.error=true;return; }
    world_cover[at/8]|=bit;
    ls_world_row *r=&wj.row;
    r->cells++;
    uint8_t *f=world_inventory+at;
    if(!(*f&W_CHECKED)) {
        *f|=W_CHECKED;
        if(*f&W_FILE)*f|=ls_cells_world_io.present(true,at+1)?W_HAVE:W_OLD;
        uint32_t bytes;uint8_t sha[32];
        if(world_entry(at+65537,&bytes,sha)) {
            *f|=W_NEEDS_DETAIL;
            if((*f&W_DETAIL_FILE) && ls_cells_world_io.present(true,at+65537))*f|=W_DETAIL;
        }
    }
    r->have+=!!(*f&W_HAVE);
    r->outdated+=!!(*f&W_OLD);
    r->resumable|=!!(*f&W_RESUME);
    r->detail_cells+=!(*f&W_NEEDS_DETAIL) || !!(*f&W_DETAIL);
}
static void world_open(unsigned d) {
    if(wj.status && d==2 && world_is(0,"now")) { wj.cc[0]=0;wj.building=false;wj.built=wj.need=0;wj.region_first=wj.region_count; }
    if(!wj.status && d==1) {
        wj.regions|=world_is(0,"regions");wj.countries|=world_is(0,"countries");
    }
    if(wj.status || d!=2 || !world_is(0,"regions"))return;
    const char *code=wj.key[1];
    wj.active=world_code(code) && code[2]=='-' && wj.want[0] &&
        (wj.want[2]?!strcmp(code,wj.want):!strncmp(code,wj.want,2));
    if(!wj.active)return;
    memset(&wj.row,0,sizeof(wj.row));memset(world_cover,0,sizeof(world_cover));wj.mask=0;
    snprintf(wj.row.code,sizeof(wj.row.code),"%.7s",code);
}
static void world_close(unsigned d) {
    if(d!=2)return;
    const char *code=wj.key[1];
    if(wj.status) {
        if(!world_is(0,"now"))return;
        if(world_is(0,"now") && wj.cc[0] && wj.building) {
            world_mark(wj.building_bits,wj.cc);
            ls_world_build *build=wj.build+ls_world_iso(wj.cc);
            build->built=wj.built;build->need=wj.need;
        } else wj.region_count=wj.region_first;
        return;
    }
    if(world_is(0,"countries") && world_code(code) && !code[2])world_mark(wj.published,code);
    if(!world_is(0,"regions") || !wj.active)return;
    wj.active=false;
    ls_world_row *r=&wj.row;
    if(!r->cells || wj.mask!=15 || r->box[1]>r->box[3]) { wj.error=true;return; }
    if(r->name[strspn(r->name," ")]==0)snprintf(r->name,sizeof(r->name),"%s",r->code);
    if(wj.want[2]) {
        memcpy(world_want,world_cover,sizeof(world_cover));
        wj.matched=r->ready;
    } else if(world_work.regions<LS_WORLD_ROWS) {
        bool queued=false;
        const uint32_t key=world_key_queued(r->code,false,&queued);
        r->owned=r->have==r->cells && key!=0;r->queued=key && queued;
        world_work.region[world_work.regions++]=*r;
    } else wj.error=true;
}
static void world_scalar(unsigned d,int type) {
    bool string=type=='"';
    double n=wj.number;
    if(wj.status) {
        if(d==1 && world_is(0,"status") && string)wj.live=!strcmp(wj.text,"building");
        if(d==1 && world_is(0,"queued") && string)
            memcpy(wj.queue,wj.text,strlen(wj.text)+1);
        if(d==1 && (world_is(0,"eta_hours") || world_is(0,"eta")) && type=='#' && n>=0)
            wj.eta=n;
        if(d==3 && world_is(0,"next") && world_is(2,"cc") && string &&
           world_code(wj.text) && !wj.text[2] && wj.next_count<676) {
            memcpy(wj.next+wj.next_count*2,wj.text,3);wj.next_count++;
        }
        if(d==3 && world_is(0,"now") && type=='#' && n>=0 && n<=65535 && floor(n)==n) {
            if(world_is(2,"built"))wj.built=(unsigned)n;
            if(world_is(2,"need"))wj.need=(unsigned)n;
        }
        if(d==5 && world_is(0,"now") && world_is(2,"regions") &&
           world_code(wj.key[3]) && wj.key[3][2]=='-' && !strncmp(wj.key[3],world.country,2) &&
           wj.region_count<LS_WORLD_ROWS && type=='#' && n>=0 && n<=65535 && floor(n)==n) {
            if(!wj.ix[4])wj.x=(unsigned)n;
            if(wj.ix[4]==1 && wj.x<=n) {
                snprintf(wj.region[wj.region_count].code,8,"%.7s",wj.key[3]);
                wj.region[wj.region_count].built=(unsigned)wj.x;
                wj.region[wj.region_count++].need=(unsigned)n;
            }
        }
        if(d==3 && world_is(0,"now") && string) {
            if(world_is(2,"cc") && world_code(wj.text) && !wj.text[2])memcpy(wj.cc,wj.text,3);
            if(world_is(2,"step"))wj.building=strcmp(wj.text,"done") && strcmp(wj.text,"failed") && strcmp(wj.text,"paused") && strcmp(wj.text,"queued");
        }
        return;
    }
    if(d==1 && world_is(0,"version") && type=='#' && n==2)wj.version=2;
    if(!wj.active || d<3)return;
    ls_world_row *r=&wj.row;
    if(d==3) {
        if(world_is(2,"name") && string)snprintf(r->name,sizeof(r->name),"%.47s",wj.text);
        if(world_is(2,"complete"))r->ready=type=='t';
        if(type=='#' && n>=0 && n<=1e15 && floor(n)==n) {
            if(world_is(2,"base_bytes"))r->base=(uint64_t)n;
            if(world_is(2,"detail_bytes"))r->detail=(uint64_t)n;
        }
    }
    if(d==4 && world_is(2,"bbox")) {
        unsigned i=wj.ix[3];int limit=i%2?90:180;
        if(type!='#' || i>3 || n< -limit || n>limit)wj.error=true;
        else { r->box[i]=(float)n;wj.mask|=1u<<i; }
    }
    if(d==5 && (world_is(2,"cells") || world_is(2,"partial"))) {
        if(type!='#' || n<0 || n>255 || floor(n)!=n || wj.ix[4]>1) { wj.error=true;return; }
        if(!wj.ix[4])wj.x=(unsigned)n;
        else if(world_is(2,"partial"))r->partial++;
        else world_count_cell(wj.x*256+(unsigned)n);
    }
}
static bool world_value(unsigned d) {
    int c=world_space();
    if(d>=7 || wj.error)return false;
    if(c=='{' || c=='[') {
        bool object=c=='{';int end=object?'}':']';
        wj.at++;wj.ix[d]=0;
        if(object)world_open(d);
        if(world_space()!=end)for(;;) {
            if(object) {
                if(world_space()!='"')return false;
                wj.at++;
                if(!world_string(wj.key[d],sizeof(wj.key[d])) || world_space()!=':')return false;
                wj.at++;
            } else wj.key[d][0]=0;
            if(!world_value(d+1))return false;
            wj.ix[d]++;
            if(world_space()==end)break;
            if(world_space()!=',')return false;
            wj.at++;
        }
        wj.at++;
        if(wj.active && d==4 && (world_is(2,"cells") || world_is(2,"partial")) && (object || wj.ix[d]!=2))return false;
        if(object)world_close(d);
        return !wj.error;
    }
    if(c=='"') { wj.at++;if(!world_string(wj.text,sizeof(wj.text)))return false; }
    else {
        char token[40];unsigned n=0;
        while((c=world_peek())>=0 && (isalnum(c) || c=='-' || c=='+' || c=='.')) {
            if(n==sizeof(token)-1)return false;
            token[n++]=(char)c;wj.at++;
        }
        token[n]=0;
        if(!n)return false;
        if(!strcmp(token,"true") || !strcmp(token,"false") || !strcmp(token,"null"))c=token[0];
        else {
            char *end;wj.number=strtod(token,&end);
            if(end==token || *end || !isfinite(wj.number))return false;
            c='#';
        }
    }
    world_scalar(d,c);
    return !wj.error;
}
static bool world_scan(const char *path,const char *want,bool status) {
    wj.fd=open(path,O_RDONLY);
    if(wj.fd<0)return false;
    wj.at=wj.n=0;wj.error=wj.matched=wj.active=wj.live=false;
    wj.row.code[0]=0;
    wj.status=status;wj.version=0;wj.regions=wj.countries=false;wj.since=esp_timer_get_time();
    snprintf(wj.want,sizeof(wj.want),"%s",want?want:"");
    memset(wj.published,0,sizeof(wj.published));memset(wj.building_bits,0,sizeof(wj.building_bits));
    if(status) {
        wj.queue[0]=wj.next[0]=0;wj.next_count=wj.region_count=wj.region_first=0;wj.eta=-1;
        memset(wj.build,0,sizeof(wj.build));
    }
    if(want)world_files();
    bool ok=world_space()=='{' && world_value(0) && world_space()<0 && !wj.error && (status || (wj.version==2 && wj.regions && wj.countries));
    close(wj.fd);
    return ok;
}
static bool world_parse(const char *path) { return world_scan(path,NULL,false); }
static void world_status(void);
static void world_list(void) {
    world_work.regions=0;
    memcpy(world_work.open,world.country,3);
    world_work.indexed=world_scan(WORLD_JSON,world.country[0]?world.country:NULL,false);
    world_work.card_date[0]=0;
    if(world_work.indexed) {
        memcpy(world_work.published,wj.published,sizeof(wj.published));
        struct stat st;
        if(!stat(WORLD_JSON,&st) && st.st_mtime>=1600000000) {
            struct tm *date=gmtime(&st.st_mtime);
            if(date)strftime(world_work.card_date,sizeof(world_work.card_date),"%Y-%m-%d",date);
        }
    } else world_work.regions=0;
    world_status();
    world.generation=ls_cells_world_io.generation();world.scanned_at=esp_timer_get_time();world.dirty=true;
}
static bool world_get(const char *code,bool base_only) {
    if(!world_scan(WORLD_JSON,code,false) || !wj.matched) { ls_cells_world_io.message("Region still building or unavailable");return false; }
    bool detail=ls_cells_world_io.entitled() && !base_only;
    uint64_t needed=0;int64_t since=esp_timer_get_time();
    for(unsigned id=0;id<65536;id++)if(world_want[id/8]&(1u<<(id&7))) {
        ls_cells_world_io.pause(&since);
        uint32_t bytes;uint8_t sha[32];
        if(!world_entry(id+1,&bytes,sha)) { ls_cells_world_io.message("Region catalog incomplete; refresh");return false; }
        if(!(world_inventory[id]&W_HAVE))needed+=bytes;
        if(detail && world_entry(id+65537,&bytes,sha) && !(world_inventory[id]&W_DETAIL))needed+=bytes;
    }
#ifndef LS_CARTOCORE_HOST
    uint64_t total=0,free=0;ls_sdcard_size(&total,&free);
    uint32_t bytes;uint8_t sha[32];char path[96]=CELLS_ROOT CELLS_WORLD "cells/overview.ctile";
    if(world_entry(0,&bytes,sha) && !ls_cells_world_io.matches(path,bytes,sha))needed+=bytes;
    if(needed>free) { ls_cells_world_io.message("Not enough SD space; remove maps first");return false; }
#else
    (void)needed;
#endif
    char name[64];snprintf(name,sizeof(name),"%s %s",code,wj.row.name);
    const uint32_t key=world_key(code,true);
    if(!key || !ls_cells_world_io.queue(key,name,world_want,base_only)) {
        ls_cells_world_io.message("Cannot save download queue; retry");return false;
    }
    ls_cells_world_io.message("Queued; safe to leave TILES");
    return true;
}
enum { WORLD_CATALOG=9,WORLD_MANIFEST,WORLD_POD,WORLD_PC };
static const char *const world_paths[]={"cells/catalog.ccm","cells/regions.json","build-pod.json","build.json"};
static void world_queue_status(const char *queue,double eta) {
    unsigned count=(unsigned)strlen(queue)/2;
    for(unsigned i=0;i<count;i++) {
        const char *cc=queue+i*2;
        unsigned code=ls_world_iso(cc);
        if(code>=676 || cc[0]<'A' || cc[0]>'Z' || cc[1]<'A' || cc[1]>'Z')continue;
        ls_world_build *build=world_work.build+code;
        unsigned hours=eta>=0?1+(unsigned)fmin(65534,round(eta*10*(i+1)/count)):0;
        if(!build->position || (hours && (!build->eta_tenths || hours<build->eta_tenths))) {
            build->position=i+1;build->eta_tenths=hours;
        }
    }
}
static void world_status(void) {
    memset(world_work.building,0,sizeof(world_work.building));
    memset(world_work.build,0,sizeof(world_work.build));
    world_work.status_known=false;
    /* Discard the previous feed's rows before merging the current reports. */
    unsigned n=0;
    for(unsigned i=0;i<world_work.regions;i++)if(world_work.region[i].cells) {
        world_work.region[n]=world_work.region[i];
        world_work.region[n].built=world_work.region[n].need=0;n++;
    }
    world_work.regions=n;
    for(unsigned i=2;i<4;i++) {
        if(!(world.feeds&(1u<<i)))continue;
        char path[96];snprintf(path,sizeof(path),CELLS_ROOT CELLS_WORLD "%s",world_paths[i]);
        if(!world_scan(path,NULL,true))continue;
        world_work.status_known=true;
        if(!wj.live)continue;
        world_queue_status(wj.queue[0]?wj.queue:wj.next,wj.queue[0]?wj.eta:-1);
        if(wj.queue[0]) {
            /* A feed can publish next before it updates the packed queue. */
            for(unsigned j=0;j<wj.next_count;j++) {
                unsigned code=ls_world_iso(wj.next+j*2);
                if(!world_work.build[code].position)world_work.build[code].position=j+1;
            }
        }
        for(unsigned j=0;j<sizeof(wj.building_bits);j++)world_work.building[j]|=wj.building_bits[j];
        for(unsigned j=0;j<676;j++)if(wj.build[j].need && wj.build[j].built>=world_work.build[j].built) {
            world_work.build[j].built=wj.build[j].built;world_work.build[j].need=wj.build[j].need;
        }
        for(unsigned j=0;j<wj.region_count;j++) {
            n=0;
            while(n<world_work.regions && strcmp(world_work.region[n].code,wj.region[j].code))n++;
            if(n==LS_WORLD_ROWS)break;
            ls_world_row *r=world_work.region+n;
            if(n==world_work.regions) {
                *r=(ls_world_row){0};world_work.regions++;
                snprintf(r->code,sizeof(r->code),"%s",wj.region[j].code);
                snprintf(r->name,sizeof(r->name),"%s",r->code);
            }
            if(wj.region[j].built>=r->built) { r->built=wj.region[j].built;r->need=wj.region[j].need; }
        }
    }
    world.dirty=true;
}
static void world_finish(unsigned kind,bool ok) {
    if(kind!=world.stage)return;
    if(kind==WORLD_MANIFEST) {
        world_work.source=ok?LS_WORLD_LIVE:LS_WORLD_OFFLINE;
        world.feeds=0;
        if(ok)world_list();
        else world_status();
        world.stage=WORLD_CATALOG;
    } else if(kind==WORLD_CATALOG) {
        if(!ok)ls_cells_world_io.prepare();
        if(world.country[0])world_list();
        world.stage=ok || world_work.source==LS_WORLD_LIVE?WORLD_POD:0;
    } else {
        if(ok)world.feeds|=1u<<(kind-WORLD_CATALOG);
        world_status();
        world.stage=kind==WORLD_POD?WORLD_PC:0;
    }
}
static void world_done(unsigned kind) { world_finish(kind,true); }
static void world_download(unsigned kind) {
    if(!ls_cells_world_io.fetch(kind,world_paths[kind-WORLD_CATALOG]))world_finish(kind,false);
}
static void world_refresh(int64_t now) {
    world.stage=WORLD_MANIFEST;
    world.status_at=now;
    world_work.source=LS_WORLD_CHECKING;
    world.dirty=true;
}
static uint8_t region_cell(bool us,unsigned at,ls_region_grid *grid) {
    uint32_t bytes;uint8_t sha[32];
    bool have=false,old=false,partial=false,detail_have=false;
    if(us) {
        char name[64],path[112];struct stat st;
        ls_cells_world_io.local(false,at+1,name,sizeof(name));
        snprintf(path,sizeof(path),CELLS_ROOT "%s",name);
        if(!stat(path,&st)) {
            have=ls_cells_world_io.present(false,at+1);old=!have;
        }
        snprintf(path,sizeof(path),CELLS_ROOT "%s.part",name);
        partial=!stat(path,&st) && st.st_size>0;
        ls_cells_world_io.local(false,at+65537,name,sizeof(name));
        snprintf(path,sizeof(path),CELLS_ROOT "%s",name);
        if(!stat(path,&st)) {
            detail_have=ls_cells_world_io.present(false,at+65537);old|=!detail_have;
        }
        snprintf(path,sizeof(path),CELLS_ROOT "%s.part",name);
        partial|=!stat(path,&st) && st.st_size>0;
    } else {
        uint8_t f=world_inventory[at];
        have=f&W_HAVE;partial=f&W_RESUME;detail_have=f&W_DETAIL;
        old=(f&W_OLD) || (!detail_have && (f&(W_DETAIL_FILE|W_NEEDS_DETAIL))==(W_DETAIL_FILE|W_NEEDS_DETAIL));
    }
    if(ls_cells_world_io.find(!us,at+1,&bytes,sha,NULL)) {
        if(!have)grid->base_needed+=bytes;
    } else grid->sizes_known=false;
    if(!detail_have && ls_cells_world_io.find(!us,at+65537,&bytes,sha,NULL))grid->detail_needed+=bytes;
    return old?LS_CELL_OLD:partial?LS_CELL_PARTIAL:have?LS_CELL_HAVE:LS_CELL_MISSING;
}
static void world_preview(void) {
    ls_region_grid *grid=&world_work.grid;
    *grid=(ls_region_grid){0};
    const uint8_t *cover=NULL;
    const bool us=world.preview_us;
    if(us)cover=ls_cells_world_io.state_cover(world.preview);
    else if(world.preview[0] && world_scan(WORLD_JSON,world.preview,false) && wj.row.cells &&
              !strcmp(wj.row.code,world.preview))cover=world_want;
    world.preview_generation=ls_cells_world_io.generation();world.preview_at=esp_timer_get_time();world.dirty=true;
    if(!cover)return;
    unsigned ymin=256,ymax=0;
    bool columns[256]={0};
    for(unsigned x=0;x<256;x++)for(unsigned y=0;y<256;y++) {
        unsigned at=x*256+y;
        if(!(cover[at/8]&(1u<<(at&7))))continue;
        columns[x]=true;
        if(y<ymin)ymin=y;
        if(y>ymax)ymax=y;
    }
    if(ymin==256)return;
    /* Cut x at the longest gap, so Aleutian and Pacific cells stay adjacent. */
    unsigned gap=0,longest=0,xmin=0;
    for(unsigned i=0;i<512;i++) {
        if(columns[i&255])gap=0;
        else if(++gap>longest) { longest=gap;xmin=(i+1)&255; }
    }
    unsigned width=256-longest,height=ymax-ymin+1;
    unsigned sx=(width+LS_REGION_GRID_W-1)/LS_REGION_GRID_W;
    unsigned sy=(height+LS_REGION_GRID_H-1)/LS_REGION_GRID_H;
    unsigned scale=sx>sy?sx:sy;
    grid->w=(width+scale-1)/scale;grid->h=(height+scale-1)/scale;grid->scale=scale;grid->xmin=xmin;grid->ymin=ymin;
    grid->lon=fmodf((xmin+width*.5f)*360/256,360)-180;
    grid->lat=atanf(sinhf(3.14159265f*(1-(ymin+height*.5f)/128)))*180/3.14159265f;
    grid->sizes_known=true;
    int64_t since=esp_timer_get_time();
    for(unsigned x=0;x<width;x++)for(unsigned y=0;y<height;y++) {
        unsigned at=((x+xmin)&255)*256+y+ymin;
        if(!(cover[at/8]&(1u<<(at&7))))continue;
        ls_cells_world_io.pause(&since);
        uint8_t cell=region_cell(us,at,grid);
        uint8_t *out=&grid->grid[y/scale][x/scale];
        if(!*out)*out=cell;
        else if(*out!=cell)*out=(*out==LS_CELL_OLD || cell==LS_CELL_OLD)?LS_CELL_OLD:LS_CELL_PARTIAL;
    }
    uint32_t bytes;uint8_t sha[32];
    if(ls_cells_world_io.find(!us,0,&bytes,sha,NULL)) {
        const char *path=us?CELLS_ROOT "cells/overview.ctile":CELLS_ROOT CELLS_WORLD "cells/overview.ctile";
        if(!ls_cells_world_io.matches(path,bytes,sha))grid->overview_needed=bytes;
    }
#ifdef LS_CARTOCORE_HOST
    grid->free=4ULL*1024*1024*1024;grid->space_known=true;
#else
    uint64_t total=0;
    ls_sdcard_size(&total,&grid->free);grid->space_known=total>0;
#endif
    memcpy(grid->code,world.preview,sizeof(grid->code));
}
static void world_step(void) {
    int64_t now=esp_timer_get_time();
    bool looking=false;
    if(ls_cells_world_io.take()) { looking=now<world_seen_until;ls_cells_world_io.give(); }
    if(looking && !world.loaded) {
        world.loaded=true;
        world_list();
        if(!world.stage)world_refresh(now);
        /* Publish card availability before opening an HTTPS connection. */
    } else {
        if(looking && !world.stage && now-world.status_at>120000000)world_refresh(now);
        if(world.stage)world_download(world.stage);
    }
    if(looking && !ls_cells_world_io.receiving() && world.generation!=ls_cells_world_io.generation() && now-world.scanned_at>5000000)world_list();
    if(looking && !ls_cells_world_io.receiving() && ls_cells_world_io.take()) {
        bool changed=world_preview_us!=world.preview_us || strcmp(world.preview,world_preview_mail);
        memcpy(world.preview,world_preview_mail,sizeof(world.preview));world.preview_us=world_preview_us;
        ls_cells_world_io.give();
        if(changed || (world.preview[0] && now-world.preview_at>5000000 &&
           (!world_work.grid.code[0] || world.preview_generation!=ls_cells_world_io.generation())))world_preview();
    }
    if(!world.dirty)return;
    world_work.serial++;world.dirty=false;
    while(!ls_cells_world_io.take())vTaskDelay(2);
    memcpy(&world_pub,&world_work,sizeof(world_pub));
    ls_cells_world_io.give();
}
bool ls_cells_world(ls_world_view *out,unsigned *seen) {
    if(!out || !seen || !ls_cells_world_io.take_reader())return false;
    world_seen_until=esp_timer_get_time()+10000000;
    bool fresh=world_pub.serial!=*seen;
    if(fresh) { memcpy(out,&world_pub,sizeof(*out));*seen=world_pub.serial; }
    ls_cells_world_io.give();return fresh;
}
/* Every built region of a country that the card lacks, each queued as its
   own region so the rows read ON CARD one by one and remove one by one. */
static void world_get_country(const char *cc,bool base_only) {
    if(strncmp(world.country,cc,2) || !world_work.regions) {
        snprintf(world.country,sizeof(world.country),"%.2s",cc);
        world_list();
    }
    static EXT_RAM_BSS_ATTR char codes[LS_WORLD_ROWS][8];
    unsigned n=0,waiting=0;
    for(unsigned i=0;i<world_work.regions && i<LS_WORLD_ROWS;i++) {
        const ls_world_row *r=&world_work.region[i];
        if(!r->ready) { waiting++;continue; }
        if(!r->cells || (r->owned && !r->outdated))continue;
        memcpy(codes[n++],r->code,sizeof(codes[0]));
    }
    unsigned queued=0;char text[96];
    for(unsigned i=0;i<n;i++) {
        snprintf(text,sizeof(text),"Queuing %u of %u regions",i+1,n);
        ls_cells_world_io.message(text);
        if(world_get(codes[i],base_only))queued++;
        else break;   /* its own message says why: space, catalog, queue */
    }
    if(!n)snprintf(text,sizeof(text),waiting?"Nothing to get yet: %u regions still building":"Whole country is on the card",waiting);
    else if(queued<n)return;
    else if(waiting)snprintf(text,sizeof(text),"%u regions queued; %u still building",queued,waiting);
    else snprintf(text,sizeof(text),"%u regions queued; safe to leave TILES",queued);
    ls_cells_world_io.message(text);
    world_list();
}
static bool world_action(unsigned what,const char *code,uint32_t flags) {
    if(what>4 || !code)return false;
    if(what<3 && (!world_code(code) || (what==0)==(code[2]!=0)))return false;
    if(what==4 && (!world_code(code) || code[2]))return false;
    return ls_cells_world_io.enqueue(9+what,code,flags);
}
static void world_command(unsigned kind,const char *code,uint32_t flags) {
    if(kind==9) {
        snprintf(world.country,sizeof(world.country),"%.2s",code);
        world_list();
    } else if(kind==10)(void)world_get(code,(flags&CELLS_REGION_BASE_ONLY)!=0);
    else if(kind==13)world_get_country(code,(flags&CELLS_REGION_BASE_ONLY)!=0);
    else if(kind==12) {
        if(world.stage!=WORLD_MANIFEST)world_refresh(esp_timer_get_time());
    } else {
        const uint32_t key=world_key(code,false);
        if(!key || !ls_cells_world_io.remove(key))ls_cells_world_io.message("Region removal failed; retry");
        else { ls_cells_world_io.message("Region removed; shared cells retained");world_list(); }
    }
}

bool ls_cells_world_action(unsigned what,const char *code) { return world_action(what,code,0); }
bool ls_cells_region_get(const char *code,bool us,bool detail) {
    uint32_t flags=detail?0:CELLS_REGION_BASE_ONLY;
    if(!us)return world_action(1,code,flags);
    if(!code || !world_code(code) || code[2])return false;
    return ls_cells_action(7,flags|((uint32_t)(uint8_t)code[0]<<8)|(uint8_t)code[1]);
}
void ls_cells_region_preview(const char *code,bool us) {
    if(!code || (*code && (!world_code(code) || us==(code[2]!=0))) || !ls_cells_world_io.take_reader())return;
    snprintf(world_preview_mail,sizeof(world_preview_mail),"%s",code);
    world_preview_us=us;
    ls_cells_world_io.give();
}

void ls_cells_world_init(void) {
    static const ls_cells_world_jobs jobs = {
        .manifest_valid=world_parse,
        .step=world_step,
        .command=world_command,
        .downloaded=world_done,
    };
    ls_cells_world_attach(&jobs);
}

/* Before the module leaves memory (ls_mod.c); false: a list or a download is under way. */
bool ls_cells_world_release(void);
bool ls_tiles_end(void);       /* the other half of the module */
bool ls_cells_world_release(void) {
    if(world.stage || world.dirty || esp_timer_get_time()<world_seen_until)return false;
#ifdef LS_MODULE_BUILD
    if(!ls_tiles_end())return false;
#endif
    ls_cells_world_attach(NULL);
    return true;
}
