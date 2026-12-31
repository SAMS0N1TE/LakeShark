/* SPDX-License-Identifier: GPL-3.0-only */
#include "codec2/codec2.c"
#include "star_long_voice.h"
#include "star_long_mic.inc"
enum { BANDS=20, LEVEL=20, PITCH=21, HALF=SLV_SLICES/2 };
static void put(uint8_t *b,int *at,uint32_t v,int n){while(n--){if(v>>n&1)b[*at/8]|=(uint8_t)(0x80>>*at%8);(*at)++;}}
static uint32_t get(const uint8_t *b,int *at,int n){uint32_t v=0;while(n--){v=v*2+(b[*at/8]>>(7-*at%8)&1);(*at)++;}return v;}
bool slv_tx_open(slv_tx_t *t){memset(t,0,sizeof *t);t->codec=codec2_create(CODEC2_MODE_700C);return t->codec!=NULL;}
void slv_tx_close(slv_tx_t *t){if(t->codec)codec2_destroy(t->codec);t->codec=NULL;}
void slv_tx_block(slv_tx_t *t,const int16_t *pcm,uint8_t *out){
    uint32_t s[SLV_SLICES];
    for(int k=0;k<SLV_SLICES;k++){short x[SLV_SLICE];uint8_t b[4]={0};int at=0;memcpy(x,pcm+k*SLV_SLICE,sizeof x);codec2_encode_700c(t->codec,b,x);s[k]=get(b,&at,28);}
    int at=0;memset(out,0,SL_BYTES);
    for(int k=0;k<HALF;k++){put(out,&at,s[2*k],28);put(out,&at,t->late[k],28);t->late[k]=s[2*k+1];}
}
void slv_note(uint8_t *block,uint8_t note[SLV_NOTE],bool write){
    for(int i=0;i<28*HALF;i++){const int at=28+56*(i/28)+i%28;uint8_t *b=block+at/8,*n=note+i/8;const uint8_t bit=(uint8_t)(0x80>>at%8),mine=(uint8_t)(0x80>>i%8);
        if(write){*b&=(uint8_t)~bit;if(*n&mine)*b|=bit;}else{if(!(i%8))*n=0;if(*b&bit)*n|=mine;*b&=(uint8_t)~bit;}}
}
static void put_who(const slv_who_t *w,uint8_t *b,int at){
    put(b,&at,w->id&0xffffff,24);put(b,&at,w->located,1);
    if(w->located){put(b,&at,(uint32_t)((w->lat_e6+90000000)/11),24);put(b,&at,(uint32_t)((w->lon_e6+180000000)/11),25);}
}
static void get_who(slv_who_t *w,const uint8_t *b,int at){
    memset(w,0,sizeof *w);w->id=get(b,&at,24);w->located=get(b,&at,1);
    if(w->located){w->lat_e6=(int32_t)(get(b,&at,24)*11)-90000000;w->lon_e6=(int32_t)(get(b,&at,25)*11)-180000000;}
}
void slv_note_who(const slv_who_t *w,uint8_t note[SLV_NOTE]){memset(note,0,SLV_NOTE);put_who(w,note,0);}
void slv_note_read(const uint8_t note[SLV_NOTE],slv_who_t *w){get_who(w,note,0);}
void slv_tx_last(slv_tx_t *t,const slv_who_t *w,uint8_t *out){
    int at=0;memset(out,0,SL_BYTES);
    for(int k=0;k<HALF;k++)put(out,&at,t->late[k],28);
    put_who(w,out,at);
}
bool slv_rx_open(slv_rx_t *r){memset(r,0,sizeof *r);r->codec=codec2_create(CODEC2_MODE_700C);return r->codec!=NULL;}
void slv_rx_close(slv_rx_t *r){if(r->codec)codec2_destroy(r->codec);r->codec=NULL;}
void slv_rx_start(slv_rx_t *r){r->have_early=r->started=false;r->run=0;memset(r->last,0,sizeof r->last);r->last[LEVEL]=-20;}
static void unpack_slice(struct CODEC2 *c,uint32_t bits,float *p){
    uint8_t b[4]={(uint8_t)(bits>>20),(uint8_t)(bits>>12),(uint8_t)(bits>>4),(uint8_t)(bits<<4)};unsigned n=0;
    const int one=unpack_natural_or_gray(b,&n,9,0),two=unpack_natural_or_gray(b,&n,9,0),level=unpack_natural_or_gray(b,&n,4,0),pitch=unpack_natural_or_gray(b,&n,6,0);
    for(int k=0;k<BANDS;k++)p[k]=newamp1vq_cb[0].cb[BANDS*one+k]+newamp1vq_cb[1].cb[BANDS*two+k];
    p[LEVEL]=newamp1_energy_cb[0].cb[level];p[PITCH]=pitch?log2f(decode_log_Wo(&c->c2const,pitch,6)):0;
}
/* codec2_decode_700c() from numbers instead of bits. */
static void speak_slice(struct CODEC2 *c,const float *p,int16_t *out){
    MODEL model[4];static COMP H[4][MAX_AMP+1]; /* mod-lint: ok on the T-Display only */float surface[4*BANDS],shape[BANDS],now[BANDS],w[4];int voiced[4],harmonics[4];
    memcpy(shape,p,sizeof shape);
    if(c->post_filter_en)post_filter_newamp1(shape,c->rate_K_sample_freqs_kHz,BANDS,1.5f);
    for(int k=0;k<BANDS;k++)now[k]=shape[k]+p[LEVEL];
    const int v=p[PITCH]!=0;const float Wo=v?exp2f(p[PITCH]):2*(float)M_PI/100;
    newamp1_interpolate(surface,c->prev_rate_K_vec_,now,BANDS);
    interp_Wo_v(w,harmonics,voiced,c->Wo_left,Wo,c->voicing_left,v);
    for(int i=0;i<4;i++){model[i].Wo=w[i];model[i].L=harmonics[i];model[i].voiced=voiced[i];
        resample_rate_L(&c->c2const,&model[i],&surface[BANDS*i],c->rate_K_sample_freqs_kHz,BANDS);
        determine_phase(&c->c2const,H[i],&model[i],NEWAMP1_PHASE_NFFT,c->phase_fft_fwd_cfg,c->phase_fft_inv_cfg);}
    memcpy(c->prev_rate_K_vec_,now,sizeof now);c->Wo_left=Wo;c->voicing_left=v;
    for(int i=0;i<4;i++)synthesise_one_frame(c,&out[c->n_samp*i],&model[i],H[i],1.5f);
}
int slv_rx_block(slv_rx_t *r,const uint8_t *data,bool end,int16_t *pcm,slv_who_t *who){
    float p[SLV_SLICES+1][SLV_PARAMS],early[HALF][SLV_PARAMS];bool have[SLV_SLICES+1]={0};const bool speaking=r->started;
    if(data){int at=0;
        for(int k=0;k<HALF;k++){
            if(!end)unpack_slice(r->codec,get(data,&at,28),early[k]);
            unpack_slice(r->codec,get(data,&at,28),p[2*k+1]);have[2*k+1]=true;}
        if(!end){memcpy(p[SLV_SLICES],early[0],sizeof early[0]);have[SLV_SLICES]=true;}
        else if(who)get_who(who,data,at);}
    for(int k=0;k<HALF;k++)if(r->have_early){memcpy(p[2*k],r->early[k],sizeof r->early[k]);have[2*k]=true;}
    r->have_early=data&&!end;if(r->have_early)memcpy(r->early,early,sizeof early);
    r->started=true;
    if(!speaking)return 0;                               /* only half of what came before the first block */
    for(int k=0;k<SLV_SLICES;k++){
        if(!have[k]){int next=k+1;while(next<=SLV_SLICES&&!have[next])next++;
            const float *from=k?p[k-1]:r->last;float *to=p[k];
            if(next<=SLV_SLICES&&r->run<SLV_SLICES){const float *goal=p[next],part=1.f/(next-k+1);
                for(int i=0;i<=LEVEL;i++)to[i]=from[i]+part*(goal[i]-from[i]);
                to[PITCH]=from[PITCH]!=0&&goal[PITCH]!=0?from[PITCH]+part*(goal[PITCH]-from[PITCH]):part<.6f?from[PITCH]:goal[PITCH];
            }else{memcpy(to,from,sizeof p[k]);to[LEVEL]-=r->run<2?2:8;}
            if(to[LEVEL]<-20)to[LEVEL]=-20;
            r->run++;if(to[LEVEL]>-20)r->filled++;else r->silent++;
        }else r->run=0;
        speak_slice(r->codec,p[k],pcm+k*SLV_SLICE);
    }
    memcpy(r->last,p[SLV_SLICES-1],sizeof r->last);
    return SLV_PCM;
}
static unsigned check(const uint8_t *b,int n){unsigned c=0x5d;for(int i=0;i<n;i++){const unsigned f=(c>>7^(b[i/8]>>(7-i%8)))&1;c=c<<1&0xff;if(f)c^=0x2f;}return c;}
void slv_ping(const slv_who_t *w,bool place,uint8_t *tag){
    uint8_t b[6]={0};int at=0;place=place&&w->located;put(b,&at,place?2:1,2);
    if(place){put(b,&at,(uint32_t)((int64_t)(w->lat_e6+90000000)*524287/180000000),19);put(b,&at,(uint32_t)((int64_t)(w->lon_e6+180000000)*524287/360000000),19);}
    else{put(b,&at,w->id&0xffffff,24);put(b,&at,0,14);}
    put(b,&at,check(b,40),8);for(int k=0;k<SL_BLOCKS;k++)tag[k]=b[k/2]>>(k&1?0:4)&15;
}
bool slv_ping_read(const uint8_t *tag,slv_who_t *w){
    uint8_t b[6]={0};int at=0;for(int k=0;k<SL_BLOCKS;k++)b[k/2]|=(uint8_t)(tag[k]<<(k&1?0:4));
    if(check(b,40)!=b[5])return false;
    const unsigned kind=get(b,&at,2);
    if(kind==2){w->lat_e6=(int32_t)((int64_t)get(b,&at,19)*180000000/524287)-90000000;w->lon_e6=(int32_t)((int64_t)get(b,&at,19)*360000000/524287)-180000000;w->located=true;return true;}
    if(kind!=1)return false;
    w->id=get(b,&at,24);return true;
}
