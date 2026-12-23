/* The transform every LTE stage uses, against the sum it stands for. */
#include "ls_test.h"
#include "lte_fft.h"
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
static lte_cx table[LTE_FFT_TABLE(4096)],x[4096],y[4096];
static float worst(int n,const lte_cx *w)
{
    float bad=0;
    srand((unsigned)n);
    for(int k=0;k<n;k++)x[k]=(lte_cx){rand()%255-127.f,rand()%255-127.f};
    memcpy(y,x,(size_t)n*sizeof(x[0]));
    lte_fft_forward(y,n,w);
    for(int k=0;k<n;k+=n/64+1) {
        double r=0,i=0;
        for(int m=0;m<n;m++) {
            double a=-6.283185307179586*((long long)m*k%n)/n;
            r+=x[m].r*cos(a)-x[m].i*sin(a);i+=x[m].r*sin(a)+x[m].i*cos(a);
        }
        lte_cx v=y[lte_fft_at(n,k)];
        bad=fmaxf(bad,(float)hypot(v.r-r,v.i-i)/(127.f*sqrtf((float)n)));
    }
    lte_fft_inverse(y,n,w);
    for(int k=0;k<n;k++)bad=fmaxf(bad,hypotf(y[k].r/n-x[k].r,y[k].i/n-x[k].i)/127);
    return bad;
}
LS_CASE(every_size_matches_the_sum_and_comes_back)
{
    for(int n=4;n<=4096;n*=2) {
        lte_fft_table(table,n);
        LS_CHECK(worst(n,table)<2e-5f);
        bool seen[4096]={false};                /* every place is used once */
        for(int k=0;k<n;k++){int at=lte_fft_at(n,k);LS_CHECK(at>=0 && at<n && !seen[at]);seen[at]=true;}
    }
}
LS_CASE(a_quarter_of_the_size_uses_the_tail_of_the_table)
{
    lte_fft_table(table,512);
    LS_CHECK(worst(128,table+3*512/4)<2e-5f);
}
