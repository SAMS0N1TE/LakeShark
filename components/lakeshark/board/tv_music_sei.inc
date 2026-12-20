/* A PC studio channel carries its soundtrack inside its pictures: the first
 * picture of a 100 ms group can hold, right after its access unit
 * delimiter, an H.264 SEI (user data unregistered) tagged LAKE-OPUS-24K-V1
 * with five 40-byte Opus packets, 20 ms each, mono. Pictures without it
 * are silent. No board state here: bench/tests/test_tv_music.c includes it. */
#define MUSIC_PACKETS 5
#define MUSIC_PACKET 40
#define MUSIC_BYTES (MUSIC_PACKETS*MUSIC_PACKET)
/* Where the SEI starts: after 00 00 00 01 09 and the delimiter's one byte. */
#define MUSIC_AT 6

/* -> how many bytes the SEI takes from MUSIC_AT on (0: none, or one that
 * does not read whole, which is left for the picture decoder to skip), and
 * out[] holds the packets with the emulation prevention bytes taken out. */
static unsigned music_take(const uint8_t *pic,unsigned n,uint8_t out[MUSIC_BYTES])
{
    static const uint8_t head[]={0,0,0,1,6,5,16+MUSIC_BYTES,
        'L','A','K','E','-','O','P','U','S','-','2','4','K','-','V','1'};
    if(n<MUSIC_AT+sizeof head+MUSIC_BYTES+1||memcmp(pic,"\0\0\0\1\x09",5)||
       memcmp(pic+MUSIC_AT,head,sizeof head))return 0;
    unsigned p=MUSIC_AT+sizeof head,k=0,zeros=0;
    while(k<MUSIC_BYTES&&p<n){
        const uint8_t c=pic[p++];
        /* 00 00 03: the 03 was added so the payload cannot look like a start code. */
        if(zeros>=2&&c==3){zeros=0;continue;}
        out[k++]=c;
        zeros=c?0:zeros+1;
    }
    if(k<MUSIC_BYTES||p>=n||pic[p]!=0x80)return 0;
    return p+1-MUSIC_AT;
}
/* Takes the SEI out in place, so the decoder sees the picture as the
 * station sent it before the studio added sound. `rest` counts the bytes
 * from the picture's start to the end of the group (the pictures after it
 * move up too). -> the new count. */
static unsigned music_cut(uint8_t *pic,unsigned rest,unsigned cut)
{
    memmove(pic+MUSIC_AT,pic+MUSIC_AT+cut,rest-MUSIC_AT-cut);
    return rest-cut;
}
