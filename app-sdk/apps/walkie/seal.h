/* SPDX-License-Identifier: GPL-3.0-only
 * The key for Talk's own modes, LS-SL, LORA, FLRC and GFSK. It is made from
 * words that every radio of the group types in. With a key set, calls go out
 * under AES-256 and nothing else is heard; a frame stays as long as it was
 * (see lap_seal.h). The card keeps the key, not the words. */
#include "lap_seal.h"
enum { SECRET_ON=0x4b455931, WORDS_LEAST=8, WORDS_MOST=63, MAKE_STEP=250, MAKE_MS=14 };
typedef struct { uint32_t on; uint8_t key[LAP_SEAL_KEY]; } secret_t;
static struct { secret_t s; lap_seal_t seal; lap_seal_make_t make; bool making,dirty; int job; } secret={.job=-1};
#define keyed (secret.s.on==SECRET_ON)
static void link_close(void);
static void secret_use(void) {
    if(keyed) lap_seal_open(&secret.seal,secret.s.key);
    else memset(&secret.seal,0,sizeof secret.seal);
}
static void secret_load(void) {
    memset(&secret,0,sizeof secret);secret.job=-1;
    if(lap_settings_get("secret",&secret.s,sizeof secret.s)!=(int)sizeof secret.s || !keyed) memset(&secret.s,0,sizeof secret.s);
    secret_use();
}
static void secret_set(const uint8_t *key) {
    memset(&secret.s,0,sizeof secret.s);
    if(key) {secret.s.on=SECRET_ON;memcpy(secret.s.key,key,LAP_SEAL_KEY);}
    secret_use();
    secret.dirty=true;
    if(linked) link_close();                 /* it opens again under the new key */
}
/* Capitals and spare spaces make no difference: the words are typed by hand on
   every radio. NULL when it is settled, else what is wrong. */
static const char *secret_words(const char *text) {
    char w[WORDS_MOST+1];
    int n=0;
    for(;*text && n<WORDS_MOST;text++) {
        const char c=*text>='A' && *text<='Z'?*text+32:*text;
        if(c==' ' && (!n || w[n-1]==' ')) continue;
        w[n++]=c;
    }
    while(n && w[n-1]==' ') n--;
    w[n]=0;
    if(!n) {secret.making=false;secret_set(NULL);return "Key off: anyone can listen";}
    if(n<WORDS_LEAST) return "Use 8 letters or more";
    lap_seal_make(&secret.make,w,"LakeShark TALK 1",LAP_SEAL_ROUNDS);
    memset(w,0,sizeof w);
    secret.making=true;
    return NULL;
}
static void secret_step(bool busy) {
    if(secret.making) {
        uint8_t key[LAP_SEAL_KEY];
        const uint32_t from=lap_millis();
        bool made;
        do made=lap_seal_made(&secret.make,MAKE_STEP,key); while(!made && lap_millis()-from<MAKE_MS);
        if(!made) return;
        secret_set(key);
        memset(key,0,sizeof key);memset(&secret.make,0,sizeof secret.make);
        secret.making=false;
    }
    if(secret.job>=0) {
        if(lap_sd_poll(secret.job)==LAP_SD_PENDING) return;
        secret.job=-1;
    }
    if(!secret.dirty || busy) return;
    secret.job=lap_settings_set("secret",&secret.s,sizeof secret.s);
    if(secret.job!=LAP_SD_EBUSY) secret.dirty=false;
}
/* Four letters that are the same on every radio with the same words. */
static void secret_name(char *a,int n) {
    if(secret.making) snprintf(a,(size_t)n,"%d%%",100-(int)(100ll*secret.make.left/LAP_SEAL_ROUNDS));
    else if(keyed) snprintf(a,(size_t)n,"%04X",secret.seal.mark);
    else snprintf(a,(size_t)n,"OFF");
}
