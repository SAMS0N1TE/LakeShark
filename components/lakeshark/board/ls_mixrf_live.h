#pragma once
/* Private to the MIXRF worker and its host bench. Publish only complete samples.
   All histories use newest-first reads, with head pointing at the next write. */
#include "ls_mixrf.h"
#include <string.h>

typedef struct {
    uint32_t hz, step;
    uint8_t bins;
    bool pulses;
    ls_mixrf_profile_t profile;
    subghz_cc_fsk_t regs;
} cc_plan_t;

typedef struct {
    uint32_t address;
    uint8_t channel,width;
    bool crc;
} packet_plan_t;

static inline int cc_path(uint32_t hz)
{
    if(hz>=300000000 && hz<=348000000)return 4;
    if(hz>=387000000 && hz<=464000000)return hz<400000000?4:6;
    if(hz>=779000000 && hz<=928000000)return 2;
    return 0;
}

static inline bool cc_plan_valid(cc_plan_t *p)
{
    uint64_t end=p->hz;
    if(p->bins) {
        if(p->bins<2 || p->bins>64 || p->pulses || !p->step)return false;
        end+=(uint64_t)(p->bins-1)*p->step;
    }
    if(!cc_path(p->hz) || end>928000000 || cc_path(p->hz)!=cc_path(end) ||
       (p->hz<=348000000 && end>348000000))return false;

    /* 26 MHz reference. BW = f / (8*(4+M)*2^E).
       Rate = f*(256+M)*2^E / 2^28. 2-FSK deviation ~20.6 kHz. */
    unsigned bw=p->profile.bw_khz;
    int filter=bw==650?0x10:bw==406?0x40:bw==203?0x80:bw==102?0xc0:-1;
    unsigned rate=p->profile.bps;
    int exp=rate==1200?5:rate==3800?7:rate==9600?8:rate==38400?10:-1;
    if(filter<0 || exp<0)return false;
    p->regs=(subghz_cc_fsk_t){filter|exp,rate==3800?0x32:0x83,0x35,0};
    return true;
}

typedef struct { uint8_t head,count; } live_ring_t;
static inline unsigned live_push(live_ring_t *ring,unsigned cap)
{
    unsigned index=ring->head;
    ring->head=(index+1)%cap;
    if(ring->count<cap)ring->count++;
    return index;
}
static inline unsigned live_index(live_ring_t ring,unsigned cap,unsigned age)
{
    return (ring.head+cap-1-age)%cap;
}

#define LIVE_CAP(array) (sizeof(array)/sizeof((array)[0]))
#define LIVE_ADD(name,value) live.name[live_push(&live.name##_ring,LIVE_CAP(live.name))]=(value)
typedef struct {
    ls_mixrf_level_t level[128];
    ls_mixrf_row_t row[32];
    ls_mixrf_packet_t packet[16];
    ls_mixrf_nfc_point_t nfc_point[64];
    live_ring_t level_ring,row_ring,packet_ring,nfc_point_ring;
    ls_mixrf_spectrum_t spectrum,building;
    ls_mixrf_row_t sampling;
    cc_plan_t caught;
    uint32_t caught_ms;
    uint16_t edges;
    int32_t us[1024];
    ls_mixrf_tag_t tag;
    bool have_tag;
} live_t;

static inline bool packet_valid(packet_plan_t p)
{
    return p.channel<=125 && p.address<=0xffffff && p.width>=1 && p.width<=32;
}
