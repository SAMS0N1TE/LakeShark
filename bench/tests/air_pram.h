/* Execute the instruction subset in the generated AIR1 image, with no I/O.
 * ARC instruction fields checked with GNU binutils arc-tbl.h, GPL-3+.
 * ROM calling convention from Alex Beal's lr2021-re, MIT notice in image. */
#include "../../components/lakeshark/board/lr2021_air_image.h"
#include "../../app-sdk/lib/lap_air_pairs.h"
#include <time.h>
#ifdef _WIN32
/* MinGW clock() reports elapsed time. Use kernel + user time of this thread. */
__declspec(dllimport) int __stdcall GetThreadTimes(void *, void *, void *, void *, void *);
static double air_cpu_ms(void)
{
    unsigned long long created, exited, kernel, user;
    if (!GetThreadTimes((void *)(intptr_t)-2,&created,&exited,&kernel,&user)) return -1;
    return (kernel+user)/10000.;
}
#else
static double air_cpu_ms(void) { return 1000.*clock()/CLOCKS_PER_SEC; }
#endif


static uint32_t fetch_air(unsigned pc)
{
    uint32_t word=lr_air_image[pc];
    return (word<<16)|(word>>16);
}

static int run_air(unsigned entry,const uint8_t *word,uint8_t reply[8])
{
    uint32_t r[64]={0};
    r[0]=entry==1?1:entry==3?4:0;
    r[1]=0x100; r[2]=0x200;
    unsigned pc=(lr_air_image[2+entry]-0x101000)/4, length=0;
    for (unsigned i=0;i<64 && pc<sizeof lr_air_image/4;i++) {
        uint32_t op=fetch_air(pc++);
        unsigned a=op&63,b=((op>>24)&7)|((op>>9)&56),c=(op>>6)&63,d=(op>>16)&255;
        if (op==0x202007c0) return r[0]==3?(int)length:r[0]==2?0:-1;
        if ((op>>27)==2) {
            uint32_t ptr=r[b]+d;
            if (op&128) {
                if (ptr<0x100 || ptr>=0x100+(entry==1?1:4)) return -1;
                r[a]=entry==1?28:word[ptr-0x100];
            } else if (ptr==0x204) r[a]=0x300;
            else if (ptr==0x806140+28) memcpy(&r[a],word,4);
            else return -1;
        } else if ((op>>27)==3) {
            uint32_t ptr=r[b]+d;
            if ((op&2) && ptr>=0x300 && ptr<0x308) reply[ptr-0x300]=(uint8_t)r[c];
            else if (ptr==0x200) length=r[c];
            else return -1;
        } else if ((op>>27)==5 && c<32) {
            r[a]=(op&65536)?r[b]>>c:r[b]<<c;
        } else if ((op>>27)==4) {
            uint32_t v=(op&(1<<22))?c:c==62?fetch_air(pc++):r[c];
            switch (d&63) {
            case 10: r[b]=v; break;
            case 0: r[a]=r[b]+v; break;
            case 2: r[a]=r[b]-v; break;
            case 4: r[a]=r[b]&v; break;
            case 7: r[a]=r[b]^v; break;
            default: return -1;
            }
        } else return -1;
    }
    return -1;
}

LS_CASE(air_image_control_and_all_bad_pair_patterns)
{
    uint8_t b[4], out[8];
    LS_EQ_INT(run_air(0,NULL,out),0);
    LS_EQ_INT(run_air(2,NULL,out),4);
    LS_CHECK(!memcmp(out,"AIR1",4));
    for (unsigned mask=0;mask<65536;mask++) {
        unsigned bad=0;
        memset(b,0,4);
        for (unsigned j=0;j<16;j++) {
            bool invalid=(mask>>j)&1;
            bad+=invalid;
            b[j/4]|=(invalid?(j&1?0:3):(j&1?2:1))<<((j%4)*2);
        }
        for (unsigned e=1;e<=3;e+=2) {
            bool drop;
            LS_EQ_INT(run_air(e,b,out),8);
            LS_CHECK(lap_air_pair_reply(b,out,&drop) && drop==(bad>=3));
            out[4]^=1;
            LS_CHECK(!lap_air_pair_reply(b,out,&drop) && !drop);
        }
    }
}

LS_CASE(air_image_same_air)
{
    enum { N=4096, LOOPS=200 };
    static uint8_t samples[N][28], answers[N][8], accepted[N];
    uint32_t x=741;
    for (int k=0;k<N;k++) {
        uint8_t msg[14]={0x8d,0x23,0x45,0x67,0x20,0x04,0x20,0xc4};
        msg[8]=k>>8;msg[9]=k;
        uint32_t crc=mode_s_checksum(msg,112);
        msg[11]=crc>>16;msg[12]=crc>>8;msg[13]=crc;
        for (int i=0;i<112;i++) samples[k][i/4]|=(msg[i/8]&(128>>(i%8))?2:1)<<(6-2*(i%4));
        if (k%16==1) samples[k][10]^=1;
        if (k%16==2) samples[k][27]^=3;
        if (k%16>2) for (int i=0;i<28;i++) {
            x=1664525u*x+1013904223u;
            samples[k][i]=x>>24;
        }
        LS_EQ_INT(run_air(1,samples[k],answers[k]),8);
    }
    for (int filter=0;filter<2;filter++) {
        fresh();
        unsigned good=0,passed=0,changed=0;
        double start=air_cpu_ms();
        for (int loop=0;loop<LOOPS;loop++) for (int i=0;i<N;i++) {
            bool drop=false;
            if (filter) lap_air_pair_reply(samples[i],answers[i],&drop);
            if (!drop) passed++;
            bool ok=!drop && adsb_on_chips(samples[i],28,ADSB_CHIPS_FULL,-700)==ADSB_FRAME_OK;
            if (!loop) {
                if (filter) changed+=ok!=accepted[i];
                else accepted[i]=ok;
            }
            good+=ok;
        }
        double elapsed=air_cpu_ms()-start;
        printf("AIR1 host filter=%d input=%d passed=%u accepted=%u changed=%u loops=%d cpu_ms=%.1f\n",
               filter,N,passed/LOOPS,good/LOOPS,changed,LOOPS,elapsed);
        LS_CHECK(!changed && good==LOOPS*512);
        LS_EQ_INT(passed,LOOPS*(filter ? 779 : N));
    }
}
