/* The LTE channel codes against published check values and exhaustive search. */
#include "ls_test.h"
#include "lte_code.h"
#include <math.h>
#include <string.h>

LS_CASE(check_bits_match_the_published_values)
{
    const char *text="123456789";uint8_t bits[72];
    for(int n=0;n<72;n++)bits[n]=(uint8_t)((text[n/8]>>(7-n%8))&1);
    LS_EQ_UINT(lte_crc(bits,72,LTE_CRC16,16),0x31c3);
    LS_EQ_UINT(lte_crc(bits,72,LTE_CRC24A,24),0xcde703);
}
static uint32_t state=1;
static float uniform(void){state=state*1664525u+1013904223u;return (float)(state>>8)/16777216.f;}
static float normal(void){float s=0;for(int n=0;n<12;n++)s+=uniform();return s-6;}
static int odd(unsigned x){int n=0;while(x){n^=1;x&=x-1;}return n;}
static float gain(const float coded[][3],int t,unsigned r)
{
    return (odd(r&0155)?-1:1)*coded[t][0]+(odd(r&0117)?-1:1)*coded[t][1]+(odd(r&0127)?-1:1)*coded[t][2];
}
/* Every start state in turn, nothing skipped. */
static float exhaustive(const float coded[][3],int bits,uint8_t *out)
{
    float best=-1e30f;static uint8_t from[64][64];
    for(int start=0;start<64;start++) {
        float a[64],b[64];
        for(int s=0;s<64;s++)a[s]=s==start?0:-1e30f;
        for(int t=0;t<bits;t++) {
            for(int s=0;s<64;s++) {
                float x=a[s>>1]+gain(coded,t,(unsigned)s),y=a[(s>>1)+32]+gain(coded,t,(unsigned)s+64);
                b[s]=x>y?x:y;from[t][s]=y>x;
            }
            memcpy(a,b,sizeof(a));
        }
        if(a[start]<=best)continue;
        best=a[start];
        for(int t=bits-1,s=start;t>=0;t--){out[t]=(uint8_t)(s&1);s=(s>>1)|(from[t][s]<<5);}
    }
    return best;
}
LS_CASE(bounded_tail_decoder_equals_the_exhaustive_one_on_noisy_codewords)
{
    static lte_tail_t ws;int right=0;
    for(int trial=0;trial<300;trial++) {
        int bits=trial%2?40:43;uint8_t sent[64],want[64],got[64];float coded[64][3],energy=0;
        for(int t=0;t<bits;t++)sent[t]=uniform()>.5f;
        unsigned r=0;for(int t=bits-6;t<bits;t++)r=(r<<1)|sent[t];
        float noise=.4f+.3f*(float)(trial%5);
        for(int t=0;t<bits;t++) {
            r=((r<<1)|sent[t])&127;
            coded[t][0]=(odd(r&0155)?-1:1)+noise*normal();coded[t][1]=(odd(r&0117)?-1:1)+noise*normal();
            coded[t][2]=(odd(r&0127)?-1:1)+noise*normal();
            for(int k=0;k<3;k++)energy+=fabsf(coded[t][k]);
        }
        bool good=exhaustive((const float (*)[3])coded,bits,want)>=.55f*energy;
        LS_EQ_INT(lte_tail_decode((const float (*)[3])coded,bits,.55f,got,&ws),good);
        if(good)LS_CHECK(!memcmp(want,got,(size_t)bits));
        right+=good && !memcmp(got,sent,(size_t)bits);
    }
    LS_CHECK(right>150);
}
LS_CASE(tail_decoder_refuses_silence_and_bad_numbers)
{
    static lte_tail_t ws;uint8_t out[64];float coded[64][3]={{0}};
    LS_CHECK(!lte_tail_decode((const float (*)[3])coded,40,.5f,out,&ws));
    coded[3][1]=NAN;
    LS_CHECK(!lte_tail_decode((const float (*)[3])coded,40,.5f,out,&ws));
    LS_CHECK(!lte_tail_decode((const float (*)[3])coded,65,.5f,out,&ws));
}
