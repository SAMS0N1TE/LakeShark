#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* Systematic Cauchy code over GF(256), polynomial 0x11d.
 * Packets already pass an independent CRC. The code deals only with
 * known erasures. Row r uses y/(y XOR r), y = column + 32, so row zero
 * is simple XOR and every square submatrix has full rank.
 * A single worker owns these tables on each target. */
#define TV_RS_G 24
#define TV_RS_N 96
static uint8_t tv_rs_exp[510],tv_rs_log[256];
static inline void tv_rs_init(void)
{
    if(tv_rs_exp[0])return;
    for(int i=0,v=1;i<255;i++){
        tv_rs_exp[i]=tv_rs_exp[255+i]=v;
        tv_rs_log[v]=i;
        v<<=1;if(v&256)v^=0x11d;
    }
}
static inline uint8_t tv_rs_mul(uint8_t a,uint8_t b)
{
    return a&&b?tv_rs_exp[tv_rs_log[a]+tv_rs_log[b]]:0;
}
static inline uint8_t tv_rs_coeff(int r,int col)
{
    int y=col+32;
    return tv_rs_exp[255+tv_rs_log[y]-tv_rs_log[y^r]];
}
static inline void tv_rs_add(uint8_t *d,const uint8_t *s,uint8_t k,int bytes)
{
    if(!k)return;
    if(k==1){
        for(int i=0;i<bytes;i++)d[i]^=s[i];
    }else{
        const uint8_t *tab=tv_rs_exp+tv_rs_log[k];
        for(int i=0;i<bytes;i++)if(s[i])d[i]^=tab[tv_rs_log[s[i]]];
    }
}
static inline void tv_rs_encode(uint8_t *p,int n,int g,int bytes,int stride)
{
    tv_rs_init();
    for(int r=0;r<g;r++){
        uint8_t *dst=p+(n+r)*stride;
        memset(dst,0,bytes);
        for(int j=0;j<n;j++)tv_rs_add(dst,p+j*stride,tv_rs_coeff(r,j),bytes);
    }
}
/* Destroy used parity rows, never received data. The inverse operates
 * only on the missing columns. No heap calls in the receive loop. */
static inline int tv_rs_recover(uint8_t *p,uint8_t *seen,int n,int g,int bytes)
{
    if(n<1||n>TV_RS_N||g<1||g>TV_RS_G)return -1;
    uint8_t lost[TV_RS_G],rows[TV_RS_G];
    int count=0,have=0;
    for(int j=0;j<n;j++)if(!seen[j]){
        if(count>=g)return -1;
        lost[count++]=j;
    }
    if(!count)return 0;
    for(int r=0;r<g&&have<count;r++)if(seen[n+r])rows[have++]=r;
    if(have<count)return -1;
    tv_rs_init();
    static uint8_t a[TV_RS_G][TV_RS_G];
    for(int i=0;i<count;i++){
        int r=rows[i];
        uint8_t *q=p+(n+r)*bytes;
        for(int j=0;j<n;j++)if(seen[j])tv_rs_add(q,p+j*bytes,tv_rs_coeff(r,j),bytes);
        for(int j=0;j<count;j++)a[i][j]=tv_rs_coeff(r,lost[j]);
    }
    for(int i=0;i<count;i++){
        uint8_t *q=p+(n+rows[i])*bytes;
        if(!a[i][i])return -1;
        uint8_t inv=tv_rs_exp[255-tv_rs_log[a[i][i]]];
        for(int j=i;j<count;j++)a[i][j]=tv_rs_mul(a[i][j],inv);
        for(int j=0;j<bytes;j++)q[j]=tv_rs_mul(q[j],inv);
        for(int k=0;k<count;k++)if(i!=k){
            uint8_t b=a[k][i];
            tv_rs_add(&a[k][i],&a[i][i],b,count-i);
            tv_rs_add(p+(n+rows[k])*bytes,q,b,bytes);
        }
    }
    for(int i=0;i<count;i++){
        memcpy(p+lost[i]*bytes,p+(n+rows[i])*bytes,bytes);
        seen[lost[i]]=2;
    }
    return count;
}
