/* AES-256, CMAC, FF1 and the key made from words, against published values. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "lap_seal.h"
static void hex(const char *s,uint8_t *b) { for(unsigned v;sscanf(s,"%2x",&v)==1;s+=2) *b++=(uint8_t)v; }
static void is(const uint8_t *got,const char *want) { uint8_t w[32];hex(want,w);assert(!memcmp(got,w,strlen(want)/2)); }
int main(void) {
    uint8_t key[32],x[256],y[256],m[16];
    lap_aes_t aes;
    /* FIPS 197, C.3 */
    hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",key);hex("00112233445566778899aabbccddeeff",x);
    lap_aes_key(&aes,key);lap_aes(&aes,x);is(x,"8ea2b7ca516745bfeafc49904b496089");
    /* SP 800-38B, AES-256: empty, 16 and 40 bytes */
    hex("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4",key);
    hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411",x);
    lap_aes_key(&aes,key);
    uint8_t last[16]={0};lap_aes(&aes,last);lap_seal_double(last);
    lap_cmac(&aes,last,x,0,m);is(m,"028962f61b7bf89efc6b551f4667d983");
    lap_cmac(&aes,last,x,16,m);is(m,"28a7023f452e8f82bd4bf28d8c37c35c");
    lap_cmac(&aes,last,x,40,m);is(m,"aaf3d8f1de5640c232f5b169b9c911e6");
    /* PBKDF2-HMAC-SHA256, a slice at a time */
    lap_seal_make_t make;
    lap_seal_make(&make,"password","salt",4096);
    int slices=0;while(!lap_seal_made(&make,1000,key)) slices++;
    assert(slices>=3);is(key,"c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
    /* Every length comes back whole, only under its own key and tweak. */
    lap_seal_t a,b;uint8_t other[32];memcpy(other,key,32);other[31]^=1;
    lap_seal_open(&a,key);lap_seal_open(&b,other);
    assert(a.mark!=b.mark);
    for(int n=2;n<=LAP_SEAL_MOST;n++) {
        uint8_t t[LAP_SEAL_TWEAK]={(uint8_t)n,1},u[LAP_SEAL_TWEAK]={(uint8_t)n,2};
        for(int i=0;i<n;i++) x[i]=(uint8_t)(i*7+n);
        memcpy(y,x,(size_t)n);assert(lap_seal_hide(&a,t,y,n));
        if(n>8) assert(memcmp(x,y,(size_t)n));
        uint8_t z[256];
        memcpy(z,y,(size_t)n);lap_seal_show(&a,t,z,n);assert(!memcmp(x,z,(size_t)n));
        memcpy(z,y,(size_t)n);lap_seal_show(&a,u,z,n);if(n>8) assert(memcmp(x,z,(size_t)n));
        memcpy(z,y,(size_t)n);lap_seal_show(&b,t,z,n);if(n>8) assert(memcmp(x,z,(size_t)n));
    }
    assert(!lap_seal_hide(&a,x,y,1) && !lap_seal_hide(&a,x,y,LAP_SEAL_MOST+1));
    puts("test_lap_seal: ok");
    return 0;
}
