/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lte_fft.h"
#include <math.h>

static inline lte_cx add(lte_cx a,lte_cx b){return (lte_cx){a.r+b.r,a.i+b.i};}
static inline lte_cx sub(lte_cx a,lte_cx b){return (lte_cx){a.r-b.r,a.i-b.i};}
static inline lte_cx mul(lte_cx a,lte_cx b){return (lte_cx){a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
static inline lte_cx mul_conj(lte_cx a,lte_cx b){return (lte_cx){a.r*b.r+a.i*b.i,a.i*b.r-a.r*b.i};}

void lte_fft_table(lte_cx *w,int n)
{
    for(int len=n;len>=4;len/=4)for(int k=0;k<len/4;k++)for(int m=1;m<4;m++) {
        float a=-6.2831853071795864769f*(float)(m*k)/(float)len;
        *w++=(lte_cx){cosf(a),sinf(a)};
    }
}
void lte_fft_forward(lte_cx *x,int n,const lte_cx *w)
{
    int len=n;
    for(;len>=4;len/=4) {
        const int q=len/4;
        for(lte_cx *a=x,*end=x+n;a<end;a+=3*q) {
            const lte_cx *t=w;
            for(const lte_cx *stop=a+q;a<stop;a++,t+=3) {
                lte_cx s0=add(a[0],a[2*q]),d0=sub(a[0],a[2*q]),s1=add(a[q],a[3*q]),d1=sub(a[q],a[3*q]);
                a[0]=add(s0,s1);
                a[q]=mul((lte_cx){d0.r+d1.i,d0.i-d1.r},t[0]);
                a[2*q]=mul(sub(s0,s1),t[1]);
                a[3*q]=mul((lte_cx){d0.r-d1.i,d0.i+d1.r},t[2]);
            }
        }
        w+=3*q;
    }
    if(len==2)for(lte_cx *a=x,*end=x+n;a<end;a+=2){lte_cx s=add(a[0],a[1]);a[1]=sub(a[0],a[1]);a[0]=s;}
}
void lte_fft_inverse(lte_cx *x,int n,const lte_cx *w)
{
    int len=4,skip=0;
    for(int k=n;k>=4;k/=4)skip+=3*(k/4);
    w+=skip;
    for(int k=n;k>1;k/=4)if(k==2) {
        len=8;
        for(lte_cx *a=x,*end=x+n;a<end;a+=2){lte_cx s=add(a[0],a[1]);a[1]=sub(a[0],a[1]);a[0]=s;}
    }
    for(;len<=n;len*=4) {
        const int q=len/4;
        w-=3*q;
        for(lte_cx *a=x,*end=x+n;a<end;a+=3*q) {
            const lte_cx *t=w;
            for(const lte_cx *stop=a+q;a<stop;a++,t+=3) {
                lte_cx b=mul_conj(a[q],t[0]),c=mul_conj(a[2*q],t[1]),d=mul_conj(a[3*q],t[2]);
                lte_cx s0=add(a[0],c),d0=sub(a[0],c),s1=add(b,d),d1=sub(b,d);
                a[0]=add(s0,s1);
                a[q]=(lte_cx){d0.r-d1.i,d0.i+d1.r};
                a[2*q]=sub(s0,s1);
                a[3*q]=(lte_cx){d0.r+d1.i,d0.i-d1.r};
            }
        }
    }
}
int lte_fft_at(int n,int k)
{
    int at=0;
    for(;n>=4;n/=4,k/=4)at+=(k&3)*(n/4);
    return at+(n==2?k&1:0);
}
