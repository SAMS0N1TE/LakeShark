/* SPDX-License-Identifier: GPL-3.0-only
 * The receiver around the modem: finds the sync slot, keeps time and tuning,
 * and hands every block to the decoder. */
#define SPT (SL_FS/SL_RATE)                              /* samples a symbol */
#define BIN (SL_RATE/128)                                /* Hz between search tunings */
enum { TAPS=16, PHASES=32, REF=2*SL_WORD, BINS=121, HALVES=1024, STAY=160 };
static float pulse[PHASES+1][12],low[PHASES+1][TAPS],cs[64][2],hann;
/* fine() gives 230 for a clean slot, 45 at the weakest signal that carries
   voice and at most 32 for a strong signal that only resembles one. */
#define WEAKEST 34
#define BAR 2.f                                          /* noise alone passes this one time in ten */
#define RISE .002f
#define FALL .0003f
static sl_c ref[1+SL_OPEN][REF];
static void search_init(void){
    (void)hann;
    for(int p=0;p<=PHASES;p++){const float f=p/(float)PHASES;float sum=0;
        for(int k=0;k<12;k++){const float d=(k-5-f)/SPT;pulse[p][k]=fabsf(d)<1?cosf(TAU/4*d):0;}
        for(int k=0;k<TAPS;k++){const float d=k-(TAPS/2-1)-f,x=TAU/2*d*2*4800/SL_FS;low[p][k]=(fabsf(x)<1e-4f?1:sinf(x)/x)*(.5f+.5f*cosf(TAU/2*d/(TAPS/2+1)));sum+=low[p][k];}
        for(int k=0;k<TAPS;k++)low[p][k]/=sum;}
    for(int k=0;k<64;k++){cs[k][0]=cosf(TAU*k/128);cs[k][1]=-sinf(TAU*k/128);}
    /* the words as they look two samples a symbol, at full energy one */
    for(int w=0;w<=SL_OPEN;w++){const int8_t *s=w?closing[w-1]:word;float e=0;
        for(int i=0;i<REF;i++){sl_c v={0,0};
            for(int n=0;n<SL_WORD;n++){const float d=i*.5f-n;if(fabsf(d)>=1)continue;const float a=cosf(TAU/4*d)*s[n];switch(n&3){case 0:v.re+=a;break;case 1:v.im+=a;break;case 2:v.re-=a;break;default:v.im-=a;}}
            ref[w][i]=v;e+=v.re*v.re+v.im*v.im;}
        e=1/sqrtf(e);for(int i=0;i<REF;i++){ref[w][i].re*=e;ref[w][i].im*=-e;}}
}
static void fft128(sl_c *x){
    for(int i=1,j=0;i<128;i++){int b=64;for(;j&b;b>>=1)j^=b;j^=b;if(i<j){const sl_c t=x[i];x[i]=x[j];x[j]=t;}}
    for(int n=1;n<128;n*=2)for(int k=0;k<n;k++){const float c=cs[k*(64/n)][0],s=cs[k*(64/n)][1];
        for(int i=k;i<128;i+=2*n){sl_c *a=x+i,*b=a+n;const float r=b->re*c-b->im*s,m=b->re*s+b->im*c;b->re=a->re-r;b->im=a->im-m;a->re+=r;a->im+=m;}}
}
/* Matched filter on n symbols; the first one peaks at sample position at. */
static void symbols(const sl_rx_t *r,double at,float hz,int first,int n,sl_c *y){
    const float w=-TAU*hz/SL_FS;const sl_c one=turn(w),back=turn(-5*w);const long base=(long)floor(at);const float rest=(float)(at-base);
    for(int k=0;k<n;k++){const float c=rest+k*SPT;const int o=(int)c;const float *p=pulse[(int)((c-o)*PHASES+.5f)];float re=0,im=0;sl_c a=back;
        for(int q=0;q<12;q++){const int16_t *x=r->ring+2*((uint32_t)(base+o-5+q)%SL_RING);
            re+=p[q]*(x[0]*a.re-x[1]*a.im);im+=p[q]*(x[0]*a.im+x[1]*a.re);a=mul(a,one);}
        const sl_c z=mul((sl_c){re,im},turn(w*o));
        switch((first+k+1)&3){case 0:y[k]=z;break;case 1:y[k]=(sl_c){z.im,-z.re};break;case 2:y[k]=(sl_c){-z.re,-z.im};break;default:y[k]=(sl_c){-z.im,z.re};}}
}
/* Time and tuning of a sync slot from all of its symbols. Returns the signal
   over the noise it stands in, summed over quarters. */
static float fine(const sl_rx_t *r,double *start,float *hz,int left,float reach,float span){
    static sl_c y[SL_AIR];int8_t s[SL_HOP];sl_sync(left,s);float best=0;double bt=*start;float bf=*hz;
    for(float d=-reach;d<=reach+.01f;d+=.6f){float power=0;
        symbols(r,*start+d+(SL_GUARD+1)*(double)SPT,*hz,SL_GUARD,SL_AIR,y);
        for(int n=0;n<SL_AIR;n++){power+=y[n].re*y[n].re+y[n].im*y[n].im;if(s[SL_GUARD+n]<0){y[n].re=-y[n].re;y[n].im=-y[n].im;}}
        /* 37 sums of eight symbols carry every tuning tried here */
        sl_c g[SL_AIR/8];for(int k=0;k<SL_AIR/8;k++){g[k]=(sl_c){0,0};for(int n=0;n<8;n++){g[k].re+=y[8*k+n].re;g[k].im+=y[8*k+n].im;}}
        for(float f=-span;f<=span+.01f;f+=2){float e=0;const sl_c w=turn(-TAU*f*8*T);sl_c t={1,0},a={0,0};
            for(int k=0;k<SL_AIR/8;k++){const sl_c v=mul(g[k],t);a.re+=v.re;a.im+=v.im;t=mul(t,w);if(k%9==8||k==SL_AIR/8-1){e+=a.re*a.re+a.im*a.im;a=(sl_c){0,0};}}
            e/=power/SL_AIR*72;if(e>best){best=e;bt=*start+d;bf=*hz+f;}}}
    *start=bt;*hz=bf;return best;
}
void sl_rx_init(sl_rx_t *r,const sl_band_t *band,const sl_gate_t *gate){memset(r,0,sizeof *r);r->band=*band;r->gate=*gate;r->gate.group&=0xffff;r->known=-1;r->at=TAPS;r->bar=BAR;}
void sl_rx_push(sl_rx_t *r,const int16_t *iq,int n){
    for(int i=0;i<n;i++){int16_t *x=r->ring+2*(r->now++%SL_RING);x[0]=iq[2*i];x[1]=iq[2*i+1];}
    if(r->locked)r->at=r->now;
}
int sl_channel(const sl_band_t *b,uint32_t slot){
    static const uint8_t order[SL_BLOCKS]={3,8,0,10,5,1,7,11,4,9,2,6};
    slot%=SL_SLOTS;if(!slot)return b->home;
    const int k=(int)slot-1,c=order[k/SL_HOPS]+(k%SL_HOPS*SL_BLOCKS+k/SL_HOPS%SL_HOPS*SL_BLOCKS)%(SL_CHANNELS-1);
    return c<b->home?c:c+1;
}
/* The energy of one word that ended at step m, at every tuning. */
static void tunings(const sl_rx_t *r,uint32_t m,float *e,bool add){
    sl_c x[128];memset(x+SL_WORD,0,(128-SL_WORD)*sizeof *x);
    for(int k=0;k<SL_WORD;k++){const sl_c a=mul(r->half[(m-REF+1+2*k)%HALVES],ref[0][2*k]),b=mul(r->half[(m-REF+2+2*k)%HALVES],ref[0][2*k+1]);x[k]=(sl_c){a.re+b.re,a.im+b.im};}
    fft128(x);
    for(int b=0;b<BINS;b++){const sl_c z=x[(b-60)&127];const float p=z.re*z.re+z.im*z.im;e[b]=add?e[b]+p:p;}
}
/* Half a symbol of searching. All tunings of a word cost far too much to try
   at every step. The word comes three times in a row, so the stream looks
   like itself one word ago wherever a sync slot ends, at any tuning. That
   costs next to nothing and picks the steps worth a closer look. A steady
   carrier always looks like itself, so the bar rises until few steps pass. */
static bool search(sl_rx_t *r){
    const long i=(long)r->at;const float *p=low[(int)(r->part*PHASES+.5f)];sl_c v={0,0};
    for(int q=0;q<TAPS;q++){const int16_t *x=r->ring+2*((uint32_t)(i-(TAPS/2-1)+q)%SL_RING);v.re+=p[q]*x[0];v.im+=p[q]*x[1];}
    const uint32_t m=r->steps++;const float part=r->part;
    r->part+=SPT/2;{const int o=(int)r->part;r->at+=(uint32_t)o;r->part-=o;}
    r->half[m%HALVES]=v;
    r->level+=(v.re*v.re+v.im*v.im-r->level)*(r->seen<256?1.f/++r->seen:1.f/128);
    const sl_c u=m<REF?(sl_c){0,0}:r->half[(m-REF)%HALVES],same={v.re*u.re+v.im*u.im,v.im*u.re-v.re*u.im};
    sl_c *old=&r->like[m%(2*REF)];
    r->sum.re+=same.re-old->re;r->sum.im+=same.im-old->im;*old=same;
    /* a second sum from scratch takes over every round, so no error stays */
    if(m%(2*REF)==0)r->anew=(sl_c){0,0};
    r->anew.re+=same.re;r->anew.im+=same.im;
    if(m%(2*REF)==2*REF-1)r->sum=r->anew;
    const float alike=(r->sum.re*r->sum.re+r->sum.im*r->sum.im)/(2*REF*r->level*r->level+1e-9f);
    const bool look=alike>r->bar;
    r->bar*=look?1+RISE:1-FALL;if(r->bar<BAR)r->bar=BAR;
    if(look&&r->seen>=256&&m>4*REF){
        static float e[BINS];const float scale=1/(r->level+1e-9f);float top=0;int bin=0;r->looked++;
        tunings(r,m,e,false);tunings(r,m-REF,e,true);tunings(r,m-2*REF,e,true);
        for(int b=0;b<BINS;b++)if(e[b]>top){top=e[b];bin=b;}
        top*=scale;
        if(top>16){float close=0;int left=0;
        for(int w=1;w<=SL_OPEN;w++)for(int b=bin-1;b<=bin+1;b++){sl_c s={0,0},t={1,0};const sl_c turnby=turn(-TAU*(b-60)*BIN*T);
            for(int k=0;k<SL_WORD;k++){sl_c d={0,0};for(int q=0;q<2;q++){const sl_c e=mul(r->half[(m-4*REF+1+2*k+q)%HALVES],ref[w][2*k+q]);d.re+=e.re;d.im+=e.im;}
                d=mul(d,t);s.re+=d.re;s.im+=d.im;t=mul(t,turnby);}
            const float e=(s.re*s.re+s.im*s.im)*scale;if(e>close){close=e;left=w-1;}}
        if(close>7&&close>.12f*top&&top+close>30&&top+close>r->hit.score){
            r->hit.score=top+close;r->hit.at=i+(double)part;r->hit.hz=(bin-60)*BIN;r->hit.left=left;r->hit.step=m;}}
    }
    return r->hit.score>0&&m-r->hit.step>=STAY;
}
/* Where the symbols of a group just read sit against where they were taken. */
static void follow(sl_rx_t *r,const sl_heard_t *g,const int8_t *before,const int8_t *now){
    int8_t s[SL_HOPS][SL_HOP];sl_weave(before,now,g->tag,s);float e[3]={0};static sl_c y[SL_AIR];const float step=SPT/4;
    if(!before)for(int i=0;i<SL_N;i++)if(age[i])s[place[i]/SL_HOP][place[i]%SL_HOP]=0;
    for(int q=0;q<SL_HOPS;q++)for(int d=0;d<3;d++){const float hz=(g->tuned+g->hz)*sl_band_hz(&r->band,sl_channel(&r->band,g->first+q))/sl_band_hz(&r->band,r->band.home);
        symbols(r,sl_rx_when(r,g->first+q)+(SL_GUARD+1)*(double)SPT+(d-1)*step,hz,SL_GUARD,SL_AIR,y);
        for(int k=0;k<8;k++){sl_c a={0,0};for(int n=k*37;n<k*37+37;n++){a.re+=y[n].re*s[q][SL_GUARD+n];a.im+=y[n].im*s[q][SL_GUARD+n];}e[d]+=a.re*a.re+a.im*a.im;}}
    const float bend=2*e[1]-e[0]-e[2];if(bend>0){float d=.5f*(e[2]-e[0])/bend;d=d>1?1:d<-1?-1:d;r->start+=.35f*d*step;}
}
/* Fading turns the phase as well, so what one slot or block says about the
   tuning is worth less the faster it is. */
static void tuned(sl_rx_t *r,float off,float part){
    const float speed=r->sure?r->info.spread:15,k=r->doubt/(r->doubt+2+part*speed*speed);
    r->hz+=k*off;r->doubt+=.3f-k*r->doubt;
}
int sl_rx_step(sl_rx_t *r){
    if(!r->locked){
        while(r->at+TAPS<r->now){
            if(r->now-r->at>SL_RING/2)r->at=r->now-SL_RING/2;
            if(!search(r))continue;
            /* The peak is the last sample of the last word. */
            double start=r->hit.at-(SL_HOP-1+.5)*(double)SPT-SPT;float hz=r->hit.hz;const int left=r->hit.left;r->hit.score=0;
            if(start<0||r->now<start+SL_SPAN+8){r->hit.score=0;}
            const float score=fine(r,&start,&hz,left,.75f*SPT,24);
            if(score<WEAKEST)continue;
            /* In a fade the repeats can win over the slot they sit in: look
               one, two and three words back as well. */
            float most=score;const double from=start;int was=left;
            for(int k=1;k<4;k++)for(int l=0;l<SL_OPEN;l++){double at=from-k*SL_WORD*(double)SPT;float f=hz;const float other=at<0?0:fine(r,&at,&f,l,0,0);if(other>most){most=other;start=at;was=l;}}
            r->score=most;r->start=start+was*SL_SPAN;r->hz=hz;r->slot=1;r->missed=0;r->sure=false;r->locked=true;r->run++;r->seen=0;r->steps=0;r->groups=0;r->doubt=900;
            /* Heard from the opening on: the half that would be an earlier block is empty. */
            r->known=was?0:-1;if(was)for(int i=0;i<SL_N;i++)r->code[0][i]=known[place[i]/SL_HOP][place[i]%SL_HOP];
            return SL_LOCK;
        }
        return SL_NOTHING;
    }
    for(;;){
        if(r->slot%SL_SLOTS==0){                          /* home again: check the clocks */
            if(r->now<sl_rx_when(r,r->slot+1)+8)return SL_NOTHING;
            double start=sl_rx_when(r,r->slot);float hz=r->hz;
            r->score=fine(r,&start,&hz,0,2.4f,8);
            if(r->score>26){const double off=start-sl_rx_when(r,r->slot);r->start+=.5*off;tuned(r,hz-r->hz,.5f);}
            r->slot++;
        }
        if(r->now<sl_rx_when(r,r->slot+SL_HOPS)+8)return SL_NOTHING;
        sl_heard_t *const b=&r->heard[r->groups&1],*const a=&r->heard[~r->groups&1];
        b->first=r->slot;b->tuned=r->hz;
        for(int q=0;q<SL_HOPS;q++){const float hz=r->hz*sl_band_hz(&r->band,sl_channel(&r->band,b->first+q))/sl_band_hz(&r->band,r->band.home);
            symbols(r,sl_rx_when(r,b->first+q)+(SL_GUARD+1)*(double)SPT,hz,SL_GUARD,SL_AIR,b->z[q]+SL_GUARD);}
        sl_hear(b,r->sure?6:15);
        r->slot+=SL_HOPS;
        if(!r->groups++)continue;                         /* a block takes two */
        r->block=a->first;r->place=(int)((a->first-1)%SL_SLOTS)/SL_HOPS;
        const int mine=r->known==0;const int8_t *before=r->known<0?NULL:r->code[(int)r->known];
        if(sl_decode(a,b,before,&r->gate,r->place,r->data,r->code[mine],&r->info)){
            r->missed=0;follow(r,a,before,r->code[mine]);r->known=(int8_t)mine;
            r->sure=true;tuned(r,a->tuned+r->info.hz-r->hz,.15f);
            if(r->info.kind==SL_LAST){r->locked=false;r->at=r->now;return SL_END;}
            return SL_VOICE;
        }
        r->known=-1;
        if(++r->missed>=6){r->locked=false;r->at=r->now;return SL_LOST;}
        return SL_HOLE;
    }
}
