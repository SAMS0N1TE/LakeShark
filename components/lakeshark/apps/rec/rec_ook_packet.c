#include "rec_ook_packet.h"
#include <string.h>
static uint32_t edge_us(int32_t e) { return (uint32_t)(e<0?-(int64_t)e:e); }
uint32_t rec_ook_chip_us(const int32_t *edges,size_t count,size_t cap)
{
    if(!edges || !count || !cap)return 20;
    uint16_t width[64]={0};                 /* how many edges, by 20 us */
    uint64_t run=0,longest=0;
    for(size_t i=0;i<count;i++) {
        const uint32_t us=edge_us(edges[i]);
        if(width[us/20u<63?us/20u:63]<UINT16_MAX)width[us/20u<63?us/20u:63]++;
        if(edges[i]<0 && us>=4000)run=0;
        else if((run+=us)>longest)longest=run;
    }
    /* One edge in sixteen may be a splinter; the rest are the code's. */
    size_t seen=0,k=0;
    while(k<63 && (seen+=width[k])<=count/16)k++;
    uint64_t chip=(longest+20+cap*8-1)/(cap*8);
    const uint32_t most=(uint32_t)k*20u/6u;
    if(chip>most)chip=most;
    return chip<20?20:(uint32_t)chip;
}
/* One packet of chips placed by the time since its stretch began, so their
   rounding never adds up. */
static size_t ook_whole(rec_ook_packet_t *s,const int32_t *edges,size_t count,
                        uint8_t *out,size_t cap,uint32_t *gap_us)
{
    const uint32_t chip=s->chip_us;
    const size_t room=cap*8;
    size_t end=s->edge,part=count;
    uint64_t t=0;
    uint32_t widest=0;
    while(end<count) {
        const uint32_t us=edge_us(edges[end]);
        if(edges[end]<0 && us>=4000)break;
        if((t+us+chip/2)/chip>room)break;
        /* Where to part it, should it not fit: the widest space of its last half. */
        if(edges[end]<0 && end>s->edge && (t+chip/2)/chip>=room/2 && us>=widest){widest=us;part=end;}
        t+=us;end++;
    }
    if(end<count && !(edges[end]<0 && edge_us(edges[end])>=4000)) {
        if(part==count)return 0;
        end=part;
    }
    size_t bit=0;
    for(t=0;s->edge<end;s->edge++) {
        t+=edge_us(edges[s->edge]);
        const size_t to=(size_t)((t+chip/2)/chip);
        if(edges[s->edge]>0)for(size_t i=bit;i<to;i++)out[i/8]|=(uint8_t)(0x80u>>(i%8));
        if(to>bit)bit=to;
    }
    if(end<count)*gap_us=edge_us(edges[s->edge++]);
    return bit;
}
size_t rec_ook_packet(rec_ook_packet_t *s,const int32_t *edges,size_t count,
                      uint8_t *out,size_t cap,uint32_t *gap_us)
{
    if(!s || !edges || !out || !cap || cap>255 || !gap_us)return 0;
    memset(out,0,cap);*gap_us=0;
    if(s->chip_us && !s->remaining) {
        const size_t from=s->edge,whole=ook_whole(s,edges,count,out,cap,gap_us);
        if(whole || s->edge!=from)return whole;
    }
    const uint32_t chip=s->chip_us?s->chip_us:20u;
    size_t bit=0;
    while(s->edge<count) {
        int64_t pulse=edges[s->edge];
        uint32_t us=(uint32_t)(pulse<0?-pulse:pulse);
        if(!s->remaining) {
            if(pulse<0 && us>=4000) {*gap_us=us;s->edge++;break;}
            s->remaining=(us+chip/2u)/chip;if(!s->remaining)s->remaining=1;
        }
        size_t n=s->remaining;
        if(n>cap*8-bit)n=cap*8-bit;
        if(pulse>0)for(size_t i=0;i<n;i++)out[(bit+i)/8]|=(uint8_t)(0x80u>>((bit+i)%8));
        bit+=n;s->remaining-=n;
        if(!s->remaining)s->edge++;
        if(bit==cap*8)break;
    }
    return bit;
}
