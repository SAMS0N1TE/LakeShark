#pragma once
#include <stdbool.h>
#include <stdint.h>

/* z15/32 per tile gives a 20-bit world. Every lower level is an exact
 * parent of a leaf, including at a negative longitude. */
enum { GEO_WIFI=1, GEO_BLE, GEO_LORA, GEO_MESH, GEO_RELAY, GEO_SNR, GEO_AIR,
       GEO_SURVEY, GEO_DBFS, GEO_SUB, GEO_BURST, GEO_COUNT };
#define GEO_SERIES(kind,radio,band) ((uint32_t)(kind)<<24 | ((radio)&255u)<<16 | ((band)&65535u))
#define GEO_KIND(series) ((series)>>24)
#define GEO_WORLD 1048576
typedef struct {
    int32_t lat_e7,lon_e7;
    uint32_t series,utc,site;
    int16_t value;  /* tenths, or integral count */
    uint16_t flags;
} geo_sample;
typedef struct {
    uint64_t key,site;
    int64_t sum;
    uint32_t series,hour,n;
    int32_t peak;
    uint32_t last,flags;
} geo_row;
typedef struct { double sum,weight; int64_t raw; uint32_t n,last; int32_t peak; } geo_stat;
uint64_t geo_key(int32_t lat,int32_t lon,unsigned z);
uint64_t geo_parent(uint64_t key,unsigned z);
bool geo_merge(geo_row *a,const geo_row *b);
bool geo_accumulate(geo_stat *s,const geo_row *r,uint32_t now,uint32_t span);
bool geo_valid(const geo_sample *p);
int geo_colour(int value);
uint8_t geo_dots(uint32_t age,uint32_t span,unsigned n,unsigned phase);
#define GEO_PAGE 4096
#define GEO_MAX_ROWS 84
#define GEO_LIMIT 2048
typedef struct {
    uint32_t magic,day,seq,kind,used,crc,first,last,west,east,south,north,series,bytes,end,version;
    geo_row rows[GEO_MAX_ROWS];
} geo_page;
typedef struct {
    geo_page page;
    uint32_t day,written,reserved,used,dirty_since,drops,torn;
    uint32_t index[30];
    char path[256];
    bool fault;
} geo_store;
typedef void (*geo_visit)(const geo_row *,void *);
bool geo_page_read(geo_page *p,uint32_t day,uint32_t seq);
#ifndef ESP_PLATFORM
bool geo_open(geo_store *s,const char *sd,uint32_t day,geo_visit visit,void *arg);
bool geo_store_add(geo_store *s,const geo_sample *p);
bool geo_flush(geo_store *s,uint32_t now,bool force);
#endif
