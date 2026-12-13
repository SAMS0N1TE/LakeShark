/* Independently written from public ASTM F3411 byte-layout tables.
 * Ported from LakeShark (components/apps/tui/ls_rid.c; sources and receiver
 * limitations in its bench/REMOTE_ID.md). The decoder is LakeShark's; the
 * node adds ls_rid_wifi() for the same messages in a Wi-Fi beacon's vendor
 * element, and leaves out LakeShark's "seen" log hook and its console
 * command (the node's `drones` command reads ls_rid_snapshot instead). */
#include "ls_rid.h"
#include "ls_ble_ad.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
static StaticSemaphore_t lock_memory;
static SemaphoreHandle_t mutex;
static unsigned once;
static void lock(void) {
    unsigned expected=0;
    if (__atomic_compare_exchange_n(&once,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)) {
        mutex=xSemaphoreCreateMutexStatic(&lock_memory);
        __atomic_store_n(&once,2,__ATOMIC_RELEASE);
    } else while (__atomic_load_n(&once,__ATOMIC_ACQUIRE)!=2) vTaskDelay(1);
    xSemaphoreTake(mutex,portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(mutex); }
#else   /* the host test */
#include <pthread.h>
#define EXT_RAM_BSS_ATTR
static pthread_mutex_t mutex=PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&mutex); }
static void unlock(void) { pthread_mutex_unlock(&mutex); }
#endif

static EXT_RAM_BSS_ATTR ls_rid_drone_t drones[LS_RID_MAX];
static uint32_t generation;
static uint16_t u16(const uint8_t *p) { return (uint16_t)p[0]|((uint16_t)p[1]<<8); }
static int32_t i32(const uint8_t *p) {
    uint32_t u=(uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
    return u<=INT32_MAX ? (int32_t)u : (int32_t)((int64_t)u-4294967296LL);
}
static float altitude(const uint8_t *p) { unsigned u=u16(p); return u ? u*.5f-1000 : NAN; }
static void text(char *out,const uint8_t *p,size_t n) {
    size_t i; for(i=0;i<n && p[i];i++) out[i]=p[i]>=32 && p[i]<=126 ? (char)p[i] : '?';
    out[i]=0;
}
static bool position(double lat,double lon) {
    return lat>=-90 && lat<=90 && lon>=-180 && lon<=180 && (lat!=0 || lon!=0);
}
static void expire(int64_t now) {
    for(unsigned i=0;i<LS_RID_MAX;i++) if(drones[i].serial && now-drones[i].last_us>=60000000LL)
        memset(&drones[i],0,sizeof(drones[i]));
}
static bool valid(const uint8_t *p,size_t n) {
    if(n<1 || (p[0]&15)>2) return false;
    unsigned type=p[0]>>4;
    if(type==15) {
        if(n<3 || p[1]!=25 || !p[2] || p[2]>9 || n!=3+(size_t)p[2]*25) return false;
        for(unsigned i=0;i<p[2];i++) if((p[3+i*25]>>4)>5 || !valid(p+3+i*25,25)) return false;
        return true;
    }
    if(n!=25 || type>5) return false;
    if(type==0 && ((p[1]>>4)==0 || (p[1]>>4)>4)) return false;
    return true;
}
static ls_rid_drone_t *entry(const uint8_t *mac,uint8_t at,const uint8_t *first,unsigned count,int64_t now) {
    ls_rid_drone_t *empty=NULL,*old=&drones[0],*active=NULL,*candidate=NULL;
    unsigned candidates=0; bool has_basic=false;
    for(unsigned j=0;j<count;j++) if((first[j*25]>>4)==0) has_basic=true;
    for(unsigned i=0;i<LS_RID_MAX;i++) {
        ls_rid_drone_t *d=&drones[i];
        if(!d->serial) { if(!empty) empty=d; continue; }
        if(d->last_us<old->last_us) old=d;
        if(d->address_type!=at || memcmp(d->mac,mac,6)) continue;
        bool match=false,conflict=false;
        for(unsigned j=0;j<count;j++) {
            const uint8_t *m=first+j*25; if((m[0]>>4)!=0) continue;
            unsigned id=(m[1]>>4)-1;
            if(d->alias_mask&(1u<<id)) {
                if(!memcmp(d->aliases[id],m+2,20)) match=true;
                else conflict=true;
            }
        }
        if(match && !conflict) return d;
        if(!conflict) {candidate=d;candidates++;}
        if(!active || d->basic_us>active->basic_us) active=d;
    }
    if(!has_basic && active) return active;
    if(has_basic && candidates==1) return candidate;
    ls_rid_drone_t *d=empty ? empty : old;
    memset(d,0,sizeof(*d)); memcpy(d->mac,mac,6); d->address_type=at;
    d->serial=++generation; if(!d->serial) d->serial=++generation;
    d->last_us=now;
    d->geo_m=d->baro_m=d->height_m=d->speed_mps=d->vertical_mps=d->track_deg=NAN;
    d->area_ceiling_m=d->area_floor_m=d->operator_geo_m=NAN;
    return d;
}
bool ls_rid_fresh(const ls_rid_drone_t *d,unsigned group,int64_t now) {
    if(group!=1 && group!=4 && group!=5) return false;
    int64_t seen=group==1?d->location_us:group==4?d->system_us:d->operator_us;
    return (d->messages&(1u<<group)) && now>=seen && now-seen<60000000LL;
}
static void decode(ls_rid_drone_t *d,const uint8_t *p,int64_t now) {
    unsigned t=p[0]>>4; d->messages|=(uint16_t)(1u<<t); d->version=p[0]&15;
    switch(t) {
    case 0: {
        unsigned id=p[1]>>4;
        memcpy(d->aliases[id-1],p+2,20); d->alias_mask|=1u<<(id-1); d->basic_us=now;
        if(d->id_type && d->id_type<id) break;
        d->id_type=p[1]>>4; d->ua_type=p[1]&15; memcpy(d->uas_raw,p+2,20);
        if(d->id_type>=3) { for(unsigned i=0;i<20;i++) snprintf(d->uas_id+i*2,3,"%02X",p[i+2]); }
        else text(d->uas_id,p+2,20);
        break;
    }
    case 1:
        d->status=p[1]>>4; d->height_agl=(p[1]>>2)&1;
        d->track_deg=p[2]<180 ? p[2]+((p[1]&2)?180:0) : NAN;
        d->speed_mps=p[3]==255 && (p[1]&1) ? NAN : (p[1]&1) ? 63.75f+p[3]*.75f : p[3]*.25f;
        /* 63 m/s is the standard's unavailable value (encoded 126).
           -64 is outside the signed field's specified physical range. */
        d->vertical_mps=p[4]==126 || p[4]==128 ? NAN : (p[4]<128 ? p[4] : (int)p[4]-256)*.5f;
        d->lat=i32(p+5)*1e-7; d->lon=i32(p+9)*1e-7; d->position_valid=position(d->lat,d->lon);
        d->baro_m=altitude(p+13); d->geo_m=altitude(p+15); d->height_m=altitude(p+17); d->location_us=now;
        break;
    case 2: d->auth_type=p[1]>>4; d->auth_page=p[1]&15; break;
    case 3: d->description_type=p[1]; text(d->self_id,p+2,23); break;
    case 4:
        d->system_us=now; d->system_version=p[0]&15;
        d->category=d->class_id=0; d->operator_geo_m=NAN;
        d->operator_location_type=p[1]&3; d->classification_type=(p[1]>>2)&7;
        d->operator_lat=i32(p+2)*1e-7; d->operator_lon=i32(p+6)*1e-7;
        d->operator_valid=position(d->operator_lat,d->operator_lon);
        d->area_count=u16(p+10); d->area_radius_m=p[12]*10;
        d->area_ceiling_m=altitude(p+13); d->area_floor_m=altitude(p+15);
        if(d->system_version) { d->category=p[17]>>4; d->class_id=p[17]&15; d->operator_geo_m=altitude(p+18); }
        break;
    case 5: d->operator_us=now; d->operator_id_type=p[1]; text(d->operator_id,p+2,20); break;
    }
}
static void receive(const uint8_t *mac,uint8_t at,int rssi,uint8_t counter,const uint8_t *p,size_t n,int64_t now) {
    (void)n;
    unsigned count=1; const uint8_t *first=p;
    if((p[0]>>4)==15) { count=p[2]; first=p+3; }
    ls_rid_drone_t *d=entry(mac,at,first,count,now);
    for(unsigned i=0;i<count;i++) decode(d,first+i*25,now);
    d->rssi=(int8_t)rssi; d->last_us=now; d->counter=counter;
}
bool ls_rid_is_advert(const uint8_t *data,size_t len) {
    if(!data) return false;
    for(size_t off=0;off<len && data[off];) {
        size_t n=data[off];
        if(len-off>=5 && n>=4 && data[off+1]==0x16 && data[off+2]==0xfa &&
           data[off+3]==0xff && data[off+4]==0x0d) return true;
        if(n>len-off-1) return false;
        off+=n+1;
    }
    return false;
}
bool ls_rid_advert(const uint8_t mac[6],uint8_t at,int rssi,const uint8_t *data,size_t len,int64_t now) {
    if(!mac || !data || now<0) return false;
    bool heard=false;
    /* Validate AD framing before changing state. */
    if(!ls_ble_ad_valid(data,len)) return false;
    size_t off=0; ls_ble_ad_field_t field;
    lock(); expire(now);
    while(ls_ble_ad_next(data,len,&off,&field)>0) {
        size_t n=field.len; const uint8_t *p=field.data;
        if(n>=4 && field.type==0x16 && p[0]==0xfa && p[1]==0xff && p[2]==0x0d && valid(p+4,n-4)) {
            receive(mac,at,rssi,p[3],p+4,n-4,now); heard=true;
        }
    }
    unlock();
    return heard;
}
bool ls_rid_wifi(const uint8_t sa[6],int rssi,const uint8_t *data,size_t len,int64_t now) {
    /* data: a vendor element's body after OUI FA:0B:BC and type 0x0D, that
       is the counter and then one message or a pack, as in the BLE field */
    if(!sa || !data || now<0 || len<2 || !valid(data+1,len-1)) return false;
    lock(); expire(now);
    receive(sa,LS_RID_ADDR_WIFI,rssi,data[0],data+1,len-1,now);
    unlock();
    return true;
}
size_t ls_rid_snapshot(ls_rid_drone_t *out,size_t cap,int64_t now) {
    size_t n=0; lock(); expire(now);
    if(out) for(unsigned i=0;i<LS_RID_MAX && n<cap;i++) if(drones[i].serial) out[n++]=drones[i];
    unlock(); return n;
}
void ls_rid_summary(ls_rid_summary_t *out,bool gps,double lat,double lon,int64_t now) {
    memset(out,0,sizeof(*out));out->nearest_m=-1;
    double nearest=INFINITY;
    gps=gps && isfinite(lat) && isfinite(lon) && lat>=-90 && lat<=90 && lon>=-180 && lon<=180;
    lock();expire(now);
    for(unsigned i=0;i<LS_RID_MAX;i++) {
        const ls_rid_drone_t *d=&drones[i];if(!d->serial) continue;
        out->count++;
        if(!gps || !d->position_valid || now<d->location_us || now-d->location_us>=60000000LL) continue;
        const double rad=0.017453292519943295;
        double a=sin((d->lat-lat)*rad/2),b=sin((d->lon-lon)*rad/2);
        double h=a*a+cos(lat*rad)*cos(d->lat*rad)*b*b;
        double range=12742000.0*asin(sqrt(fmin(1.0,fmax(0.0,h))));
        if(isfinite(range) && range<nearest) {
            nearest=range;snprintf(out->id,sizeof(out->id),"%.20s",d->uas_id);
        }
    }
    if(isfinite(nearest) && nearest<2147483646.0) out->nearest_m=(int)lround(nearest);
    unlock();
}
void ls_rid_clear(void) { lock(); memset(drones,0,sizeof(drones)); unlock(); }
uint32_t ls_rid_generation(void) { lock(); uint32_t g=generation; unlock(); return g; }
