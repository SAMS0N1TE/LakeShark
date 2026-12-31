/* SPDX-License-Identifier: GPL-3.0-only
 * Private calls without a byte more on the air. All of it is AES-256:
 *   lap_seal_mac    AES-CMAC (NIST SP 800-38B); the front of it takes the place
 *                   of a frame's checksum, so only holders of the key pass it.
 *   lap_seal_hide   FF1 (NIST SP 800-38G) over whole bytes: a block of any
 *   lap_seal_show   length becomes one of the same length. Every bit depends
 *                   on every other, so a tweak used twice only tells whether
 *                   two blocks were equal, never what was in them.
 * The key comes from words by PBKDF2-HMAC-SHA256 (RFC 8018), a slice at a
 * time so that a screen can go on meanwhile. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define LAP_SEAL_FN static __attribute__((unused))
enum { LAP_SEAL_KEY=32, LAP_SEAL_MOST=256, LAP_SEAL_TWEAK=8, LAP_SEAL_ROUNDS=100000 };
typedef struct { uint8_t k[15][16]; } lap_aes_t;
typedef struct { lap_aes_t hide,mac; uint8_t last[16]; uint16_t mark; } lap_seal_t;   /* mark: same on every radio with the key */

static const uint8_t lap_aes_box[256]={
0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};
LAP_SEAL_FN uint8_t lap_aes_two(uint8_t x) { return (uint8_t)(x<<1^(x>>7)*0x1b); }
LAP_SEAL_FN void lap_aes_key(lap_aes_t *a,const uint8_t key[32]) {
    uint8_t *w=a->k[0],round=1;
    memcpy(w,key,32);
    for(int i=32;i<240;i+=4) {
        uint8_t t[4];
        memcpy(t,w+i-4,4);
        if(i%32==0) {
            const uint8_t first=t[0];
            t[0]=lap_aes_box[t[1]]^round;t[1]=lap_aes_box[t[2]];t[2]=lap_aes_box[t[3]];t[3]=lap_aes_box[first];
            round=lap_aes_two(round);
        } else if(i%32==16) for(int k=0;k<4;k++) t[k]=lap_aes_box[t[k]];
        for(int k=0;k<4;k++) w[i+k]=w[i-32+k]^t[k];
    }
}
LAP_SEAL_FN void lap_aes(const lap_aes_t *a,uint8_t x[16]) {
    uint8_t s[16];
    for(int i=0;i<16;i++) x[i]^=a->k[0][i];
    for(int r=1;r<15;r++) {
        for(int i=0;i<16;i++) s[i]=lap_aes_box[x[(i+4*(i&3))&15]];
        for(int c=0;c<16;c+=4) {
            const uint8_t *q=s+c,all=q[0]^q[1]^q[2]^q[3];
            for(int k=0;k<4;k++) x[c+k]=(r<14?q[k]^all^lap_aes_two(q[k]^q[(k+1)&3]):q[k])^a->k[r][c+k];
        }
    }
}
LAP_SEAL_FN void lap_seal_double(uint8_t x[16]) {
    const uint8_t top=x[0]>>7;
    for(int i=0;i<15;i++) x[i]=(uint8_t)(x[i]<<1|x[i+1]>>7);
    x[15]=(uint8_t)(x[15]<<1^top*0x87);
}
LAP_SEAL_FN void lap_cmac(const lap_aes_t *a,const uint8_t last[16],const uint8_t *p,int n,uint8_t out[16]) {
    uint8_t x[16]={0},end[16];
    for(;n>16;p+=16,n-=16) {for(int i=0;i<16;i++) x[i]^=p[i];lap_aes(a,x);}
    memcpy(end,last,16);
    if(n<16) {lap_seal_double(end);x[n]^=0x80;}
    for(int i=0;i<n;i++) x[i]^=p[i];
    for(int i=0;i<16;i++) x[i]^=end[i];
    lap_aes(a,x);
    memcpy(out,x,16);
}
LAP_SEAL_FN void lap_seal_mac(const lap_seal_t *s,const uint8_t *p,int n,uint8_t out[16]) { lap_cmac(&s->mac,s->last,p,n,out); }
LAP_SEAL_FN void lap_seal_open(lap_seal_t *s,const uint8_t key[LAP_SEAL_KEY]) {
    lap_aes_t top;
    uint8_t b[80]={0};
    lap_aes_key(&top,key);
    for(int i=0;i<5;i++) {uint8_t *x=b+16*i;memcpy(x,"LakeShark seal",14);x[15]=(uint8_t)(i+1);lap_aes(&top,x);}
    lap_aes_key(&s->hide,b);lap_aes_key(&s->mac,b+32);
    s->mark=(uint16_t)(b[64]<<8|b[65]);
    memset(s->last,0,16);lap_aes(&s->mac,s->last);lap_seal_double(s->last);
}
/* FF1, radix 256, 2 to LAP_SEAL_MOST bytes, an 8 byte tweak. */
LAP_SEAL_FN bool lap_seal_ff1(const lap_aes_t *a,const uint8_t tweak[LAP_SEAL_TWEAK],uint8_t *x,int n,bool show) {
    const int u=n/2,v=n-u,pad=(16-(LAP_SEAL_TWEAK+v+1)%16)%16,qn=LAP_SEAL_TWEAK+pad+1+v;
    uint8_t head[16]={1,2,1,0,1,0,10,(uint8_t)u,0,0,(uint8_t)(n>>8),(uint8_t)n,0,0,0,LAP_SEAL_TWEAK},q[LAP_SEAL_TWEAK+16+1+LAP_SEAL_MOST/2];
    if(n<2 || n>LAP_SEAL_MOST) return false;
    lap_aes(a,head);
    memset(q,0,sizeof q);memcpy(q,tweak,LAP_SEAL_TWEAK);
    for(int k=0;k<10;k++) {
        const int i=show?9-k:k,m=i&1?v:u,other=n-m;     /* m bytes change, by what the others say */
        uint8_t *const change=i&1?x+u:x;
        const uint8_t *const by=i&1?x:x+u;
        const int d=4*((v+3)/4)+4;
        uint8_t r[16],s[LAP_SEAL_MOST/2+20];
        q[LAP_SEAL_TWEAK+pad]=(uint8_t)i;
        memset(q+qn-v,0,(size_t)(v-other));memcpy(q+qn-other,by,(size_t)other);
        memcpy(r,head,16);
        for(int at=0;at<qn;at+=16) {for(int j=0;j<16;j++) r[j]^=q[at+j];lap_aes(a,r);}
        for(int at=0,j=0;at<d;at+=16,j++) {
            uint8_t t[16];
            memcpy(t,r,16);
            if(j) {t[14]^=(uint8_t)(j>>8);t[15]^=(uint8_t)j;lap_aes(a,t);}
            memcpy(s+at,t,(size_t)(d-at<16?d-at:16));
        }
        int carry=0;
        for(int j=m-1;j>=0;j--) {
            const int y=s[d-m+j],z=show?change[j]-y-carry:change[j]+y+carry;
            change[j]=(uint8_t)z;carry=show?z<0:z>255;
        }
    }
    return true;
}
LAP_SEAL_FN bool lap_seal_hide(const lap_seal_t *s,const uint8_t tweak[LAP_SEAL_TWEAK],uint8_t *x,int n) { return lap_seal_ff1(&s->hide,tweak,x,n,false); }
LAP_SEAL_FN bool lap_seal_show(const lap_seal_t *s,const uint8_t tweak[LAP_SEAL_TWEAK],uint8_t *x,int n) { return lap_seal_ff1(&s->hide,tweak,x,n,true); }

/* ---- from words to a key -------------------------------------------------- */
LAP_SEAL_FN void lap_sha256(uint32_t h[8],const uint8_t p[64]) {
    static const uint32_t K[64]={
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define LAP_ROR(x,n) ((x)>>(n)|(x)<<(32-(n)))
    uint32_t w[16],v[8];
    for(int i=0;i<16;i++) w[i]=(uint32_t)p[4*i]<<24|(uint32_t)p[4*i+1]<<16|(uint32_t)p[4*i+2]<<8|p[4*i+3];
    memcpy(v,h,32);
    for(int i=0;i<64;i++) {
        if(i>15) {
            const uint32_t a=w[(i+1)&15],b=w[(i+14)&15];
            w[i&15]+=w[(i+9)&15]+(LAP_ROR(a,7)^LAP_ROR(a,18)^a>>3)+(LAP_ROR(b,17)^LAP_ROR(b,19)^b>>10);
        }
        const uint32_t t=v[7]+(LAP_ROR(v[4],6)^LAP_ROR(v[4],11)^LAP_ROR(v[4],25))+(v[6]^(v[4]&(v[5]^v[6])))+K[i]+w[i&15];
        const uint32_t s=(LAP_ROR(v[0],2)^LAP_ROR(v[0],13)^LAP_ROR(v[0],22))+((v[0]&v[1])|(v[2]&(v[0]|v[1])));
        v[7]=v[6];v[6]=v[5];v[5]=v[4];v[4]=v[3]+t;v[3]=v[2];v[2]=v[1];v[1]=v[0];v[0]=t+s;
    }
    for(int i=0;i<8;i++) h[i]+=v[i];
#undef LAP_ROR
}
/* 32 bytes of PBKDF2-HMAC-SHA256. words up to 64 bytes, salt up to 48. */
typedef struct { uint32_t in[8],out[8],u[8],sum[8]; int left; } lap_seal_make_t;
LAP_SEAL_FN void lap_seal_hmac(lap_seal_make_t *m,const uint8_t *p,int n) {
    for(int side=0;side<2;side++) {
        uint8_t b[64]={0};
        uint32_t h[8];
        const int len=side?32:n;
        memcpy(h,side?m->out:m->in,32);
        if(side || !p) for(int i=0;i<32;i++) b[i]=(uint8_t)(m->u[i/4]>>(24-8*(i&3)));
        else memcpy(b,p,(size_t)n);
        b[len]=0x80;b[62]=(uint8_t)((64+len)*8>>8);b[63]=(uint8_t)((64+len)*8);
        lap_sha256(h,b);
        memcpy(m->u,h,32);
    }
}
/* Starts making a key from words. Then call lap_seal_made until it says true. */
LAP_SEAL_FN void lap_seal_make(lap_seal_make_t *m,const char *words,const char *salt,int rounds) {
    static const uint32_t start[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    uint8_t b[64],s[52]={0};
    const size_t n=strlen(words),k=strlen(salt)>48?48:strlen(salt);
    for(int side=0;side<2;side++) {
        memset(b,side?0x5c:0x36,64);
        for(size_t i=0;i<n && i<64;i++) b[i]^=(uint8_t)words[i];
        uint32_t *h=side?m->out:m->in;
        memcpy(h,start,32);lap_sha256(h,b);
    }
    memcpy(s,salt,k);s[k+3]=1;
    lap_seal_hmac(m,s,(int)k+4);
    memcpy(m->sum,m->u,32);m->left=rounds-1;
}
/* At most this many rounds more; true when key is ready. */
LAP_SEAL_FN bool lap_seal_made(lap_seal_make_t *m,int rounds,uint8_t key[LAP_SEAL_KEY]) {
    for(;m->left>0 && rounds>0;m->left--,rounds--) {
        lap_seal_hmac(m,NULL,32);
        for(int i=0;i<8;i++) m->sum[i]^=m->u[i];
    }
    if(m->left>0) return false;
    for(int i=0;i<32;i++) key[i]=(uint8_t)(m->sum[i/4]>>(24-8*(i&3)));
    return true;
}
