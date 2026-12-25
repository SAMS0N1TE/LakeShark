/* Transition state for READ and READ RAW landing on a capture card. */
#ifndef SUBGHZ_CARD_H
#define SUBGHZ_CARD_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t seen, capture;
    bool waiting, info;
} subghz_card_t;

static inline void subghz_card_arm(subghz_card_t *card,uint32_t heard)
{
    card->seen=heard;
    card->waiting=true;
}

static inline void subghz_card_open(subghz_card_t *card,uint32_t id)
{
    card->capture=id;
    card->info=false;
    card->waiting=false;
}

static inline bool subghz_card_arrived(subghz_card_t *card,uint32_t heard,uint32_t id)
{
    if (!card->waiting || heard==card->seen || !id) return false;
    subghz_card_open(card,id);
    return true;
}

/* A burst's edges (microseconds, positive with the carrier on) as `dots`
   columns to scale in time: bit 0 where it was off, bit 1 where it was on,
   both where it changed. */
static inline void subghz_wave_columns(const int32_t *edge,int n,uint8_t *col,int dots)
{
    uint64_t span=0,at=0;
    for (int i=0;i<n;i++) span+=(uint64_t)(edge[i]<0?-(int64_t)edge[i]:edge[i]);
    for (int x=0;x<dots;x++) col[x]=0;
    if (!span || dots<1) return;
    for (int i=0;i<n;i++) {
        const uint64_t end=at+(uint64_t)(edge[i]<0?-(int64_t)edge[i]:edge[i]);
        int x0=(int)(at*(uint64_t)dots/span),x1=(int)((end*(uint64_t)dots+span-1)/span);
        if (x1>dots) x1=dots;
        if (x1<=x0) x1=x0+1;
        for (int x=x0;x<x1 && x<dots;x++) col[x]|=edge[i]>0?2:1;
        /* a change that falls between two columns has its upright too: a
           remote's even timing on an even width lost every one of them */
        if (i && x0<dots) col[x0]=3;
        at=end;
    }
}
/* The braille dots of one cell of that drawing, `rows` cells high. */
static inline int subghz_wave_cell(uint8_t left,uint8_t right,int row,int rows)
{
    static const uint8_t bit[2][4]={{0x01,0x02,0x04,0x40},{0x08,0x10,0x20,0x80}};
    int bits=0;
    for (int k=0;k<2;k++) {
        const uint8_t v=k?right:left;
        for (int d=0;d<4;d++)
            if (v==3 || (v==2 && row==0 && d==0) || (v==1 && row==rows-1 && d==3)) bits|=bit[k][d];
    }
    return bits;
}
#endif
