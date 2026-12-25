/* SOUNDINGS: a dive along the road of a drowned city.
   The city is dead and always there. A Wi-Fi network in reach wakes one of its
   towers: a few windows burn, more when it comes in stronger, amber behind a
   password and blue when it is open to all, and the lamp on its mast. When it is
   gone the windows go out one by one and the tower is a ruin again. With no
   network the city is dark. No name is shown and nothing is joined.
   What carries the mood and is not to be lightened: water that is nearly black
   at depth, ruins packed in five distances with their feet in fog, masts with
   torn cables, the streaks of the dive, the shadows of fish, a road of dim lamps.
   A scan would start a Wi-Fi that somebody has switched off, so it asks first. */
#include <stdio.h>
#include <string.h>
#include "lakeshark_app.h"
#include "lap_paint.h"

/* 3.7.0 can say whether the Wi-Fi is on. That call would keep the app off 3.6.0,
   so there it only scans while the board is on a network. Take the slashes off
   this one line for the 3.7.0 build. */
//#define THE_BOARD_KNOWS_ITS_SWITCH

typedef uint8_t U;
typedef uint16_t Ink;
#define N (216*104)
static Ink slow[N],glass[N*9],water[N*9];         /* the slow light, the picture, the water it is laid on */
static int w,h,t,pulse;
static uint32_t weather=13517;

#define NETS 16                                 /* a seat: which of four blocks, which side, how far from the road */
typedef struct {
    bool used,secure;
    U missed;
    uint32_t id;
    int awake,windows;                          /* 0 dead .. 1000; how many of 1024 panes burn */
} net_t;
static net_t net[NETS];

static int min(int a,int b){return a<b?a:b;}
static int max(int a,int b){return a>b?a:b;}
static int ab(int a){return a<0?-a:a;}
static unsigned hash(unsigned a){
    a^=a>>16; a*=0x7feb352du; a^=a>>15; a*=0x846ca68bu; return a^(a>>16);
}
static int wave(int n){ /* periodic parabola, -64..64 */
    int x=(n&127)-64; return (4096-x*x)/64*((n&128)?-1:1);
}
static Ink ink(unsigned c){return ((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);}
static Ink mix(unsigned a,unsigned b,int k,int m){
    k=min(m,max(0,k));
    unsigned r=((a>>16)*(m-k)+(b>>16)*k)/m;
    unsigned g=(((a>>8)&255)*(m-k)+((b>>8)&255)*k)/m;
    unsigned l=((a&255)*(m-k)+(b&255)*k)/m;
    return ink((r<<16)|(g<<8)|l);
}
static void dot(int x,int y,Ink c){
    if((unsigned)x<(unsigned)w && (unsigned)y<(unsigned)h)slow[y*w+x]=c;
}
static int drift(unsigned key,int age,int period){
    unsigned epoch=age/period;
    unsigned q=key*68111u+weather;
    int a=(hash(q+epoch)&255)-128,b=(hash(q+epoch+1)&255)-128;
    return a+(b-a)*(age%period)/period;
}
static unsigned fade(unsigned a,unsigned b,int k){
    int r=((a>>16)*(100-k)+(b>>16)*k)/100;
    int g=(((a>>8)&255)*(100-k)+((b>>8)&255)*k)/100;
    int blue=((a&255)*(100-k)+(b&255)*k)/100;
    return (r<<16)|(g<<8)|blue;
}
/* The shafts and the water are lit at low resolution. Architecture, cables,
   windows, suspended silt and the fish use the full resolution. */
static int dive_depth(int age){
    int phase=age%493;
    int d=min(phase,493-phase);
    return min(100,max(0,(d-41)*100/138+drift(391,age,47)/14));
}
static void ocean(int age,int dark,int lo,int hi){
    int top=0,base=h;
    int cx=w/2+wave(age)/10,cy=(top+base)/2+wave(age*2)/20;
    int sun=cx+w/10+wave(age/2)/7;
    unsigned surface=fade(0x55958d,0x0b222c,dark),mid=fade(0x144953,0x05141c,dark);
    unsigned floor=fade(0x061c27,0x01070e,dark),light=fade(0xc9dbc1,0x3d625c,dark);
    for(int y=lo;y<hi;y++){
        int z=y,v=max(0,y-cy);
        const int sink=z*88/(base-top),wide=w/7+v*2/3;
        U beam[24],glint[23],caustic[23];
        for(int i=0;i<24;i++)beam[i]=(U)(i*max(0,base-y)/(base-top));
        for(int i=0;i<23;i++){
            glint[i]=(U)(i*max(0,h/7-y)*(100-dark)/(h*11));
            caustic[i]=(U)(i*max(0,h-y*2)*(100-dark)/(h*400));
        }
        unsigned sea=y<cy?fade(surface,mid,z*100/(cy-top)):fade(mid,floor,min(100,v*100/(base-cy)));
        for(int x=0;x<w;x++){
            int u=x-sun+z/3;
            int a=u+wave(age/4+u)/12;
            int rays=max(0,44-ab(wave(a*4+age/6)))/3+max(0,23-ab(wave(a*9+age/3)))/3;
            int shaft=max(0,64-ab(u)*2-sink)+beam[rays];
            int lead=ab(ab(x-cx)-wide);
            int lamp=max(0,55-2*lead-ab(y-cy-10)*2);
            int k=(shaft*(104-dark*4/5)+lamp*(24+dark))/100;
            int ripple=wave(x*5+wave(y*4+age*2)/3+age);
            k+=glint[max(0,22-ab(ripple))];
            k+=caustic[max(0,22-ab(wave((x+y/4)*9+age/3)))];
            int grain=(int)(hash((x+age/8)*1251u+y)%5)-2;
            /* Small ordered quantisation offsets break up flat bands in deep water. */
            static const U dither[16]={0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
            unsigned shade=fade(sea,light,min(100,max(0,k+grain)));
            int n=dither[(y&3)*4+(x&3)];
            int r=min(255,(int)(shade>>16)+n/2);
            int g=min(255,(int)((shade>>8)&255)+n/4);
            int b=min(255,(int)(shade&255)+n/2);
            dot(x,y,ink((r<<16)|(g<<8)|b));
        }
    }
}
/* Interpolate in packed 565 channels with enough guard bits. */
static Ink lerp8(Ink a,Ink b,int k){
    unsigned p=(a | ((unsigned)a<<16))&0x07e0f81fu;
    unsigned q=(b | ((unsigned)b<<16))&0x07e0f81fu;
    unsigned c=((p*(8-k)+q*k)>>3)&0x07e0f81fu;
    return (Ink)(c|(c>>16));
}
static void point(int x,int y,Ink value){
    if((unsigned)x<(unsigned)(3*w)&&(unsigned)y<(unsigned)(3*h))glass[y*3*w+x]=value;
}
static void stroke(int x,int y,int u,int v,Ink c){
    int dx=u-x,dy=v-y,n=max(1,max(ab(dx),ab(dy)));
    for(int i=0;i<=n;i++)point(x+i*dx/n,y+i*dy/n,c);
}
/* Compact lamps. The squared falloff keeps a tiny bright core and a dim
   spill on the surrounding water. Blend additively to preserve silhouettes. */
static void lantern(int x,int y,int radius,unsigned hue,int power){
    if(power<1)return;
    int W=w*3,H=h*3,r2=radius*radius;
    int red=hue>>16,green=(hue>>8)&255,blue=hue&255;
    for(int v=max(-radius,-y);v<=min(radius,H-1-y);v++)
        for(int u=max(-radius,-x);u<=min(radius,W-1-x);u++){
            int d=u*u+v*v;
            if(d>=r2)continue;
            int k=power*(r2-d)/r2;
            k=d?k*3/(6+d):power;
            Ink *q=&glass[(y+v)*W+x+u];
            int a=*q;
            int rr=min(31,(a>>11)+((red*k+270)>>10));
            int gg=min(63,((a>>5)&63)+((green*k+138)>>9));
            int bb=min(31,(a&31)+((blue*k+270)>>10));
            *q=(rr<<11)|(gg<<5)|bb;
        }
}
/* Paired conduits and pools of light converge on the submerged boulevard.
   Their joints and lamps are projected in depth just like the towers. */
static void causeway(int age,int cx,int cy,int dark){
    int W=3*w,H=3*h,span=H-cy;
    Ink edge=mix(0x366565,0x1c393f,dark,100);
    Ink iron=mix(0x0a202b,0x030d16,dark,100);
    for(int j=24;j<span;j++){
        int y=cy+j;
        int half=j*W/(span*5);
        int thickness=1+3*j/span;
        int dist=span*350/j;
        int z=dist+age*3;
        int fog=min(7,max(0,(j-24)*9/span));
        for(int s=-1;s<=1;s+=2){
            int x=cx+s*half;
            Ink ground=glass[y*W+x];
            for(int k=0;k<3*thickness;k++){
                Ink c=(k==0||k==thickness+1)?edge:iron;
                if(z%72<thickness+2)c=k==thickness?edge:iron;
                point(x+k*s,y,lerp8(ground,c,fog));
            }
            for(int k=0;k<6;k++){
                unsigned a=hash((z/9)*127u+k*97u);
                int u=cx+s*(half+thickness*4+(int)(a%(W/2))*j/span);
                if((unsigned)u<(unsigned)W)point(u,y,lerp8(ground,(a&1)?iron:edge,fog/3));
            }
        }
    }
    int travel=age*3;
    for(int i=1;i<=18;i++){
        int z=100*i-travel%100;
        if(z<350)continue;
        int j=span*350/z;
        int y=cy+j;
        int half=j*W/(span*5),size=2+10*j/span;
        for(int s=-1;s<=1;s+=2){
            int x=cx+s*(half+size+1);
            if((unsigned)x>=(unsigned)W)continue;
            stroke(x,y,x,y-size,iron);
            stroke(x+s,y,x+s,y-size,edge);
            int k=((i+travel/100)%4==0?130:88)*j/span;
            lantern(x,y-size,3+size,0xffab4e,k);
            lantern(x,y+3,4+size,0xc67f3c,k/4);
        }
    }
}

/* A wall is opaque from below its roof down to where the fog has it. */
typedef struct { short x0,x1,top,stop; } wall_t;
static wall_t wall[70];
static int walls(int age,int cx,int cy,int base){
    int W=3*w,travel=age*3,n=0;
    for(int layer=4;layer>=0;layer--){
        int z=(layer+1)*222-travel%222,block=travel/222+layer,fog=min(8,max(0,(z-690)/49));
        if(fog==8)continue;
        for(int s=-1;s<=1;s+=2)for(int i=0;i<7;i++){
            unsigned seed=hash((i+19)*53u+(unsigned)block*149u+(s>0?971:53));
            int x=cx+s*((73+i*52+(int)(seed%19))*423)/z,r=(15+(int)(seed%15))*402/z;
            if(x+r<0||x-r>=W)continue;
            int foot=cy+90*424/z,crown=foot-(50+(int)((seed>>9)%109))*427/z;
            wall[n++]=(wall_t){(short)max(0,x-r),(short)min(W-1,x+r),(short)max(0,crown+5+(int)(seed%9)+8),(short)min(base,foot+18*(8-min(7,fog+1)))};
        }
    }
    return n;
}
static void metropolis(int age,int dark,int cx,int cy,int base){
    int W=3*w;
    const int all=walls(age,cx,cy,base);
    int me=0;
    /* A procession of blocks at different depths. Each is already clear
       of the window before its depth wraps. Fog hides the distant spawn. */
    int travel=age*3,spacing=222;
    for(int layer=4;layer>=0;layer--){
        int z=(layer+1)*spacing-travel%spacing;
        int block=travel/spacing+layer;
        int fog=min(8,max(0,(z-690)/49));
        if(fog==8)continue;
        for(int s=-1;s<=1;s+=2){
            int prevx=-1,prevy=0;
            for(int i=0;i<7;i++){
                unsigned seed=hash((i+19)*53u+(unsigned)block*149u+(s>0?971:53));
                /* The network that lives here, if any: a ruin otherwise. */
                const net_t *here=i<2?&net[(block&3)|(s>0?4:0)|i<<3]:NULL;
                const int awake=here&&here->used?here->awake:0;       /* 0 dead .. 1000 */
                const unsigned glow=here&&here->secure?0xffb257:0x5fb4e8;
                int x=cx+s*((73+i*52+(int)(seed%19))*423)/z;
                int r=(15+(int)(seed%15))*402/z;
                if(x+r<0||x-r>=W)continue;
                int foot=cy+90*424/z;
                int size=(50+(int)((seed>>9)%109))*427/z;
                int crown=foot-size;
                int fog2=min(7,fog+1);
                Ink front=mix(0x04161c,0x01090d,dark,100);
                Ink side=lerp8(front,ink(0x010405),4),metal=lerp8(front,ink(0x526f66),2);
                if(prevx>=0&&ab(x-prevx)<180&&(seed&2)){
                    int b=ab(x-prevx);
                    for(int j=0;j<b;j++){
                        int u=prevx+s*j,v=prevy+(crown-prevy)*j/b+j*(b-j)/(b+1);
                        if((unsigned)u<(unsigned)W&&(unsigned)v<(unsigned)base)
                            point(u,v,lerp8(side,glass[v*W+u],fog2));
                    }
                }
                prevx=x;prevy=crown;
                int roof=5+(int)(seed%9);
                /* Rasterise in horizontal spans. Stop where the wall
                   disappears in fog. Shade a row once, then stamp its
                   ribs and individual lit windows in the same cache line. */
                const int lo=max(-r,-x),hi=min(r,W-1-x);
                const int stop=min(base,foot+18*(8-fog2));
                U near[70];
                int nears=0;
                for(int j=++me;j<all;j++)if(wall[j].x0<=x+hi&&wall[j].x1>=x+lo&&wall[j].stop>crown)near[nears++]=(U)j;
                for(int v=max(0,crown);v<stop;v++){
                    int row=v-crown;
                    int a=lo,b=hi;
                    if(row<roof+8){
                        int limit=row>=roof?r:row>=roof/2?r*2/3:r/3;
                        if(seed&8){
                            while(limit>0 && (limit>r*2/3?roof:limit>r/3?roof/2:0)+min(7,limit)>row)limit--;
                        }
                        a=max(lo,-limit); b=min(hi,limit);
                        if(b<a)continue;
                    }
                    int ca=x+a,cb=x+b;                          /* what is left to be seen of this row */
                    for(int j=0;j<nears&&ca<=cb;j++){
                        const wall_t *o=&wall[near[j]];
                        if(v<o->top||v>=o->stop)continue;
                        if(o->x0<=ca&&o->x1>=ca)ca=o->x1+1;
                        if(o->x1>=cb&&o->x0<=cb)cb=o->x0-1;
                    }
                    if(ca>cb)continue;
                    ca-=x;cb-=x;
                    Ink *dst=glass+v*W+x;
                    int f=fog2+max(0,v-foot)/18;
                    Ink bg=water[v*W+x+(a+b)/2];
                    Ink main=lerp8(front,bg,f),edge=lerp8(side,bg,f),rim=lerp8(metal,bg,f);
                    if(row==roof+2||row==roof+4||!row)main=edge=rim;
                    else if(row>roof&&row%29==0)main=edge;
                    /* The face toward the road, the one along it, and its ribs. */
                    const int from=s==1?ca:max(ca,-r/3),to=s==1?min(cb,r/3):cb;
                    for(int j=ca;j<min(from,cb+1);j++)dst[j]=edge;
                    for(int j=from;j<=to;j++)dst[j]=main;
                    for(int j=max(ca,to+1);j<=cb;j++)dst[j]=edge;
                    for(int j=(ca/7)*7;j<=cb;j+=7)if(j>=ca)dst[j]=edge;
                    if(row<=roof+7){if(a>=ca)dst[a]=rim;if(b<=cb)dst[b]=rim;}
                    if(row>roof+6&&row<size+21&&row%6<2){
                        for(int j=(ca/5)*5-5;j<b&&j<=cb;j+=5){
                            if(j<a||j+1<ca||ab(j)>=r-1)continue;
                            unsigned code=hash(seed+(ab(j)/5)*79u+(row/6)*511u);
                            /* One window in seven has its glass left. It burns where somebody
                               is home, and they go out one by one. */
                            const int rank=(int)(code>>8&1023);
                            const int burns=awake&&rank<awake*here->windows/1000;
                            if(burns||code%31<4){
                                Ink lit=burns?lerp8(main,ink(glow),1+((1+code%4)*(8-f))/8)
                                             :lerp8(main,ink(0x90beb1),code&128?0:(8-f)/7);
                                if(j>=ca)dst[j]=lit;
                                if(j<cb||j+1<=cb)dst[j+1]=lit;
                            }
                        }
                    }
                }

                if(fog<7){
                    int k=8-fog;
                    const unsigned light=here&&here->secure?0xe3a153:0x78c1c3;
                    if(awake>150)for(int j=-1;j<=1;j+=2){
                        int b=x+j*r*2/3;
                        lantern(b,crown+roof+3,7,light,k*9*awake/1000);
                        if(r>12){
                            lantern(b,crown+roof+25,5,light,k*4*awake/1000);
                            lantern(b,crown+roof+47,5,light,k*3*awake/1000);
                        }
                    }
                    if(seed%3==1){
                        for(int v=0;v<3;v++){
                            int q=5+v*4;
                            stroke(x-v*2,crown-q,x+v*2,crown-q,metal);
                        }
                        stroke(x,crown-15,x,crown,metal);
                        if(awake)lantern(x,crown-14,7,0x94f8cf,k*6*awake/1000);
                    }
                }
                if(((seed&4)||awake)&&fog<6){
                    int l=12+(int)(seed%38);
                    stroke(x,crown-l,x,crown,side);
                    stroke(x-1,crown-l/3,x-1,crown,metal);
                    int flash=wave(age*4+(int)(seed%256));
                    if(awake)lantern(x,crown-l,8,0xfc5a22,(8-fog)*(6+flash/12)*awake/1000);
                    if(pulse&&awake&&!here->missed)lantern(x,crown-l,14,0x90ebdc,pulse*(8-fog)/8);
                }
            }
        }
    }
    /* Backlit fish move independently of the craft's heading. */
    int school=(age*2+W/4)%(W+340)-170;
    for(int i=0;i<23;i++){
        unsigned a=hash(i+133);
        int u=school+(int)(a%155)-73,v=cy-32+(int)((a>>9)%35)+wave(age*3+i*18)/9;
        if(u<-10||u>=W+10)continue;
        Ink c=lerp8(glass[v*W+min(W-1,max(0,u))],ink(0x020d11),6);
        int r=2+i%4;
        stroke(u-r,v,u+r,v,c);
        if(r>3)stroke(u-1,v-1,u+2,v-1,c);
        point(u-r-1,v-1,c);point(u-r-1,v+1,c);
    }
}

static void wake(int age,int dark,int cx,int cy,int base){
    int W=w*3;
    /* Suspended silt. Each mote travels in depth. Its exposure streak
       length grows as it approaches the viewer. */
    for(int i=0;i<830;i++){
        unsigned seed=hash(i+821+weather);
        int flight=(int)(seed%256)+age*(2+i%3),z=269-flight%256;
        unsigned a=hash(seed+flight/256);
        int u=(int)(a&255)-128,v=(int)((a>>9)&255)-128;
        int x=cx+u*169/z,y=cy+v*169/z;
        if((unsigned)x>=(unsigned)W||y<0||y>=base)continue;
        int back=z+min(10,2+315/z);
        int m=min(7,1+(268-z)/53+(i%7==0));
        Ink shadow=glass[y*W+x];
        Ink color=lerp8(shadow,ink(i%9?0xc4dfcf:0xdcb881),m);
        if(z<135){
            stroke(cx+u*169/back,cy+v*169/back,x,y,lerp8(shadow,color,3));
            if(z<69)point(x+1,y,lerp8(shadow,color,5));
        }
        point(x,y,color);
    }
    (void)dark;
}

static void submerged(int age,int dark){
    int W=w*3,base=h*3;
    int cx=W/2+wave(age)/3,cy=base/2+wave(age*2)/9;
    /* Only the slow water illumination is shared between frames.
       Regenerate a strip on each frame, leaving moving detail uncached. */
    int start=(t-1)%4;
    int lo=t==1?0:h*start/4,hi=t==1?h:h*(start+1)/4;
    ocean(age,dark,lo,min(h,hi+1));
    for(int y=lo*3;y<hi*3;y++){
        Ink *p=water+y*W;
        int j=y/3,k=y%3*3;
        const Ink *b=slow+j*w;
        const Ink *next=j+1<h?b+w:b;
        Ink l=lerp8(b[0],next[0],k);
        for(int x=0;x<w;x++){
            int n=min(w-1,x+1);
            Ink r=lerp8(b[n],next[n],k);
            *p++=l;*p++=lerp8(l,r,3);*p++=lerp8(l,r,5);l=r;
        }
    }
    memcpy(glass,water,(size_t)N*9*2);
    causeway(age,cx,cy,dark);
    metropolis(age,dark,cx,cy,base);
    wake(age,dark,cx,cy,base);
}

/* ------------------------------------------------------------ the networks */

static uint32_t serial,last_ms,opened_ms,scan_ms,seq,asked_ms,joined_ms;
static bool joined;
static int age_of_dive;

static void listen(uint32_t now)
{
    if(!asked_ms||lap_since(now,asked_ms)>1000){
        asked_ms=now?now:1;
#ifdef THE_BOARD_KNOWS_ITS_SWITCH
        joined_ms=lap_wifi_on()?asked_ms:0;
#else
        lap_net_status_t link;
        if(!lap_net_status(&link)&&link.connected)joined_ms=asked_ms;
#endif
        const bool was=joined;
        joined=joined_ms&&lap_since(now,joined_ms)<20000;       /* a short drop is not the end */
        if(joined&&!was)seq=lap_wifi_seq();                     /* an older scan is not what is here now */
        if(!joined&&was)for(int i=0;i<NETS;i++)net[i].missed=9;
    }
    if(!joined)return;
    if(!scan_ms||lap_since(now,scan_ms)>40000){lap_wifi_scan();scan_ms=now?now:1;}
    const uint32_t s=lap_wifi_seq();
    if(s==seq)return;
    seq=s;pulse=100;
    static lap_wifi_ap_t ap[NETS];
    const int n=lap_wifi_aps(ap,NETS);
    bool still[NETS]={false};
    for(int i=0;i<n;i++){
        uint32_t id=2166136261u^(uint32_t)ap[i].channel*131u;
        for(const char *c=ap[i].ssid;*c;c++)id=(id^(U)*c)*16777619u;
        int k=-1;
        for(int j=0;j<NETS;j++)if(net[j].used&&net[j].id==id&&!still[j]){k=j;break;}
        for(int j=0;k<0&&j<NETS;j++)if(!net[j].used){k=j;memset(&net[k],0,sizeof(net[k]));net[k].used=true;net[k].id=id;}
        if(k<0)continue;
        still[k]=true;
        net[k].missed=0;net[k].secure=ap[i].secure;
        net[k].windows=60+min(60,max(0,ap[i].rssi+95))*6;       /* 6 in a hundred .. 41 */
    }
    for(int j=0;j<NETS;j++)if(net[j].used&&!still[j]&&net[j].missed<200)net[j].missed++;
}
static void breathe(void)
{
    for(int i=0;i<NETS;i++)if(net[i].used){
        const int want=net[i].missed>1?0:1000;
        net[i].awake+=want>net[i].awake?min(6,want-net[i].awake):max(-4,want-net[i].awake);
        if(!want&&!net[i].awake)net[i].used=false;
    }
}

#ifdef THE_BOARD_KNOWS_ITS_SWITCH
#define OFF "WI-FI IS OFF"
#else
#define OFF "WI-FI NOT CONNECTED"
#endif
/* Once, while the dive begins: where the light comes from. Twice the size of
   lap_paint's letters, and no brighter than the lamps. */
static void words(uint32_t now)
{
    static uint16_t px[200*6];
    const uint32_t ms=lap_since(now,opened_ms);
    if(ms>9000)return;
    const int k=ms<900?(int)(ms*5/900):ms>7800?(int)((9000-ms)*5/1200):5,W=3*w,H=3*h;
    const char *say[2]={"A TOWER WAKES FOR EACH","NETWORK IN REACH"};
    if(!joined&&ms>2500){say[0]=OFF;say[1]="NOT SCANNING";}
    for(int l=0;l<2;l++){
        const lap_paint_t small={px,200,6};
        memset(px,0,sizeof(px));
        const int wide=lap_paint_text(&small,0,0,say[l],1),x=(W-wide*2)/2,y=H*86/100+l*15;
        for(int v=0;v<10;v++)for(int u=0;u<wide*2;u++)if(px[v/2*200+u/2]&&x+u>=0&&x+u<W&&y+v<H){
            Ink *q=&glass[(y+v)*W+x+u];
            *q=lerp8(*q,ink(l?0x8a7148:0x6f9a92),k);
        }
    }
}

static void enter(void)
{
    serial=0;t=0;w=0;pulse=0;age_of_dive=0;
    last_ms=scan_ms=asked_ms=joined_ms=0;joined=false;
    weather=lap_random();
    opened_ms=lap_millis();
    seq=lap_wifi_seq();
    memset(net,0,sizeof(net));
    lap_immersive(true);
    lap_keep_awake(true);
}
static void leave(void){lap_keep_awake(false);lap_immersive(false);}
static void draw(void)
{
    const int cols=lap_cols(),rows=lap_rows();
    int cw=0,ch=0;
    if(cols<1||rows<1)return;
    lap_cell_px(&cw,&ch);
    const uint32_t now=lap_millis();
    const int wide=cols*cw<rows*ch?104:216;
    if(wide!=w){w=wide;h=N/wide;t=0;}
    if(!t||lap_since(now,last_ms)>=30){
        last_ms=now;
        t=t%1000000+1;age_of_dive=age_of_dive%4000000+1;pulse=max(0,pulse-3);
        listen(now);breathe();
        submerged(age_of_dive,dive_depth(age_of_dive));
        words(now);
        serial++;
    }
    lap_image(0,0,cols,rows,glass,3*w,3*h,serial);
}
static bool key(lap_key_t k,char c){(void)k;(void)c;lap_exit();return true;}
static bool touch(int x,int y){(void)x;(void)y;lap_exit();return true;}

LAP_SCREENSAVER();
LAP_APP(.id="biome_soundings",.name="SOUNDINGS",.sub="The Wi-Fi in a drowned city",.version="2.0",.author="LakeShark",
        .color=LAP_BLUE|LAP_BRIGHT,
        .icon_art={" \\  \\  \\  ","  \\  \\  \\ ","~~~~~~~~~~","   (( ))  ","  ((( ))) ","    ._.   "},
        .enter=enter,.leave=leave,.draw=draw,.key=key,.touch=touch);
