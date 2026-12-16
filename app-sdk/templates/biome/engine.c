/* RF BIOME. Shared freestanding renderer. No SDK, OS, files or device IDs. */
#include "engine.h"
#if defined(__GNUC__) && defined(__riscv) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif
typedef uint8_t U;
typedef uint16_t Ink;
#define N (216*104)
static Ink fb[N], colors[4];
static U grid[N/4], scratch[N/4], petals[24], bloom[24];
static int fish_x[24],fish_linger[24];
static int w,h,gw,gh,t,pulse,level;
static uint32_t rng,sky_rng;
static Pack custom,active;
static const Pack sub={{'B','M',1},4,{34,69,70,105,150,134,229,224,191},2,15,54,
    {{3,14,64,15},{3,50,60,15},{0},{0}}};
static const Pack scenes[]={
    {{'B','M',1},0,{93,75,164,255,141,128,255,241,165},4,18,53,
        {{3,14,92,8},{3,50,80,4},{3,50,40,8},{0}}},
    {{'B','M',1},1,{13,102,139,36,228,198,218,255,217},5,35,42,
        {{3,14,70,8},{3,50,80,8},{3,194,80,4},{0}}},
    {{'B','M',1},2,{100,177,95,236,242,98,255,255,192},3,24,65,
        {{3,14,58,8},{3,50,52,12},{3,194,50,4},{0}}}
};
static int min(int a,int b){return a<b?a:b;}
static int max(int a,int b){return a>b?a:b;}
static int ab(int a){return a<0?-a:a;}
static unsigned hash(unsigned a){
    a^=a>>16; a*=0x7feb352du; a^=a>>15; a*=0x846ca68bu; return a^(a>>16);
}
static unsigned rnd(void){
    rng^=rng<<13; rng^=rng>>17; rng^=rng<<5; return rng;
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
    if((unsigned)x<(unsigned)w && (unsigned)y<(unsigned)h)fb[y*w+x]=c;
}
static void line(int x,int y,int n,Ink c){
    if((unsigned)y>=(unsigned)h)return;
    int b=min(w,x+n);
    for(int i=max(x,0);i<b;i++)fb[y*w+i]=c;
}
static void band(int a,int b,unsigned c,unsigned d){
    for(int y=a;y<b;y++)line(0,y,w,mix(c,d,y-a,b-a));
}
static void disk(int x,int y,int r,Ink c){
    for(int i=-r;i<=r;i++){
        int j=r;
        while(j*j+i*i>r*r)j--;
        line(x-j,y+i,2*j+1,c);
    }
}
int width(void){return active.skin==4?w*3:w;}
int height(void){return active.skin==4?h*3:h;}
int ticks(void){return t;}
Pack *edit(void){return &custom;}
int valid(void){
    if(custom.magic[0]!='B'||custom.magic[1]!='M'||custom.magic[2]!=1||
       custom.skin>4||custom.chance>100||custom.gain>100||custom.decay<1||custom.decay>100)return 0;
    for(int i=0;i<4;i++){
        const U *r=custom.rule[i];
        if(r[2]>100||r[3]>15||(r[2]&&(!(r[0]&3)||!r[3])))return 0;
    }
    return 1;
}
void reset(int portrait,int scene){
    w=portrait?104:216; h=portrait?216:104;gw=w/2;gh=h/2;
    active=scene==4?sub:(scene==3&&valid())?custom:scenes[scene>=0&&scene<3?scene:0];
    custom=active;
    for(int i=0;i<3;i++){
        U *p=active.rgb+3*i;
        colors[i+1]=ink((p[0]<<16)|(p[1]<<8)|p[2]);
    }
    for(int i=0;i<24;i++){petals[i]=bloom[i]=0;fish_x[i]=-8-i*3;fish_linger[i]=0;} rng=active.skin==0&&sky_rng?sky_rng:157315u;t=0;pulse=0;level=0;
    for(int i=0;i<N/4;i++)grid[i]=0;
}
/* Match 2x2 patterns in place, at most one rewrite per original anchor.
   Rotate the neighborhood clockwise. Read from grid, mark claimed cells in
   scratch so overlapping writes cannot overwrite each other. */
static void evolve(int activity,int packets){
    int n=gw*gh;
    for(int i=0;i<n;i++){
        int v=grid[i];
        scratch[i]=v==3?2:(v && (int)(rnd()%100)<active.decay?v-1:v);
    }
    int d[4]={1,gw,-1,-gw};
    int start=rnd()%n;
    for(int k=0;k<n;k++){
        int j=(k+start)%n;
        if(!grid[j]||(scratch[j]&128)||j<gw||j>=n-gw||j%gw==0||j%gw==gw-1)continue;
        int rot=rnd()&3;
        for(int i=0;i<4;i++){
            const U *rule=active.rule[i];
            if(!rule[2]||(rule[0]&3)!=grid[j]||(int)(rnd()%100)>=rule[2])continue;
            for(int a=0;a<4;a++){
                int z=(rot+a)&3;
                if(!(rule[3]&(1<<z)))continue;
                int b=j+d[z],c=b+d[(z+1)&3],e=j+d[(z+1)&3];
                if((scratch[b]|scratch[c]|scratch[e])&128)continue;
                int code=grid[j]|(grid[b]<<2)|(grid[c]<<4)|(grid[e]<<6);
                if(code!=rule[0])continue;
                int v=rule[1];
                scratch[j]=128|(v&3);scratch[b]=128|((v>>2)&3);
                scratch[c]=128|((v>>4)&3);scratch[e]=128|(v>>6);
                goto matched;
            }
        }
        matched:;
    }
    for(int i=0;i<n;i++)grid[i]=scratch[i]&3;
    int rate=active.chance+active.gain*activity/100;
    int seeds=rate/100+((int)(rnd()%100)<rate%100)+packets*3;
    if(active.skin==2)seeds=min(seeds,4);
    while(seeds--){
        int x=2+rnd()%(gw-4),y=2+rnd()%(gh-4);
        if(active.skin==0)y=gh*5/9-rnd()%(gh/4);
        if(active.skin==1)y=gh-3;
        grid[y*gw+x]=3;
    }
}
static void pine(int x,int y,int size,Ink col){
    for(int i=0;i<size;i++){
        int r=(i*15/size+i%4)/4;
        if(i>size-3)r=0;
        line(x-r,y-size+i,r*2+1,col);
    }
}
/* Smooth independent random tracks. A ripple's direction and length
   interpolate between new random targets, with no repeating wave table. */
static uint32_t weather=13517;
static int sky_age;
void sky_seed(uint32_t seed){weather=seed;sky_age=0;sky_rng=hash(seed);}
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
static void sky(void){
    if(++sky_age>=4000000)sky_age=1;
    int age=sky_age;
    int horizon=h*67/100;
    int phase=age%4000;
    int night=min(100,min(phase,4000-phase)/13);
    int alt=phase<=2000?phase:4000-phase;
    int x0=w*(57+alt/95)/100;
    int y0=horizon-h*28/100+alt*h/5300;
    int r=min(w,h)*18/100;
    unsigned mid=fade(0x90417d,0x19264e,night);
    band(0,horizon*2/3,fade(0x0b1236,0x040c22,night),mid);
    band(horizon*2/3,horizon,mid,fade(0xff9959,0x536295,night));
    for(int i=0;i<w*h/130;i++){
        unsigned v=hash(i*9u+weather);
        int x=v%w,y=(v>>12)%(horizon*2/3);
        if((int)(v%100)<47+night/2)dot(x,y,drift(i,age,8+i%27)>60?ink(0xffefce):ink(0xaf86ac));
    }
    for(int i=-r;i<=r;i++){
        int j=r;while(j*j+i*i>r*r)j--;
        if(i>4 && i%4==0)continue;
        line(x0-j,y0+i,j*2+1,mix(0xfff7b0,0xff644f,i+r,2*r));
    }
    if(night>45){
        int mx=w/5+phase*w/9200,my=h/6+(100-night)*h/135;
        for(int y=-8;y<=8;y++)for(int x=-8;x<=8;x++)
            if(x*x+y*y<=64&&(x-4)*(x-4)+(y+3)*(y+3)>52)
                dot(mx+x,my+y,mix(0x4e4370,0xfff9ce,night-45,55));
    }
    for(int i=0;i<18;i++){
        unsigned a=hash(i+weather);
        int travel=age/(4+i%9)+(int)(a%(w+44));
        int x=travel%(w+44)-44;
        int y=horizon*2/3+(int)(hash(a+travel/(w+44))%(r*2))-r;
        line(x,y,8+(int)(a%22)+drift(i,age,40)/20,mix(i&1?0xff9578:0xcc5776,0x303665,night,100));
    }
    unsigned peaks[]={0x723665,0x482b60,0x27234b,0x151936};
    for(int l=0;l<4;l++)for(int x=0;x<w;x++){
        int u=x+l*37;
        int m=ab(wave(2*u+84))+wave(u*5+19)/3+wave(u*11)/5+(int)(hash(u)%5);
        int y=min(horizon,horizon-(4-l)*h/23-m/7+min(x,w-x)/10);
        Ink col=mix(peaks[l],0x060d21,night,154);
        for(int i=y;i<=horizon;i++)dot(x,i,col);
        if(l==3 && (hash(x)%4==1))pine(x,y+2,4+hash(x+31)%8,col);
    }
    unsigned light=fade(0xffbd7d,0xadcde2,night);
    int center=night<78?x0:w/5+phase*w/9200;
    for(int y=horizon+1;y<h;y++){
        int dep=y-horizon;
        line(0,y,w,mix(fade(0x754578,0x283965,night),0x0a152e,dep,h-horizon));
        int x=center+drift(y*7,age,6+y%9)/17+drift(dep,age,34)/17;
        int len=9+drift(y,age,7+y%17)/13+drift(y+413,age,19)/28;
        len=len*min(100,ab(night-78)*2)/100;
        if(len>0)line(x-len/2,y,len,mix(light,0x503961,dep,h-horizon));
        for(int j=0;j<w/14;j++){
            unsigned id=hash(y*159+j);
            int px=(id%w)+drift(id,age,11+j)/25;
            line(px,y,4+drift(id+41,age,15)/31,ink(j&1?0x462c5d:0x232042));
        }
    }

    for(int side=0;side<2;side++){
        int size=side?w/4:w/3;
        for(int x=0;x<size;x++){
            int xx=side?w-1-x:x;
            int y=horizon+3+(size-x)/5+side*8;
            for(int j=y-(size-x)/3;j<=y;j++)dot(xx,j,ink(0x090e20));
            if(hash(x+side)%5==0)pine(xx,y-1,6+(size-x)*32/size*(7+hash(x)%9)/16,ink(0x090e20));
        }
    }
    /* Cabin, window and reflection. */
    int a=w/4,b=horizon;
    for(int y=-6;y<1;y++)line(a-6,b+y,14,ink(0x130f24));
    for(int y=0;y<6;y++)line(a-y-1,b-12+y,y*2+4,ink(0x080d20));
    for(int j=0;j<3;j++){
        line(a-4,b-5+j,3,ink(0xffac59));line(a+2,b-5+j,3,ink(0xffdd74));
    }
    for(int j=0;j<6;j++)line(a+drift(j+599,age,9+j)/31,b+5+j*2,1+j%4,ink(0xf38065));
    if(pulse>0){
        int u=100-pulse,xx=x0-w/3+u/2,yy=h/10+u/4;
        for(int j=0;j<14;j++)dot(xx-j,yy-j/2,mix(0xffffca,0x733577,j,14));
    }
}
/* The narrow peduncle extends behind the body before the tail spreads.
   A traveling lateral wave reaches its maximum excursion at the fork. */
static void shark(int x,int y,int dir,int s,int phase){
    Ink back=ink(0x05162a),silver=ink(0x54adbb);
    int wag=wave(phase)/23;
    for(int u=-19;u<=16;u++){
        int dy=u<-5?wag*(-u-5)/14:0;
        int r=u<-10?1:max(0,(294-u*u)/62);
        if(u<-8)r=1+(u+19)/6;
        int fin=(u>=-6&&u<=2)?min((u+6)*4,(3-u)*4/5):0;
        int bot=0;
        for(int j=-r-fin;j<=r+bot;j++)
            for(int q=0;q<s;q++)line(x+u*s*dir,y+(dy+j)*s+q,s,
                j>=r-1&&j<=r&&u>2?silver:back);
    }
    /* Sweep the pectoral fin aft. Join consecutive spans even at extreme flex. */
    for(int j=0;j<6;j++)for(int i=0;i<6-j;i++)for(int q=0;q<s;q++)
        line(x+(i-1-j)*s*dir,y+(j+3)*s+q,s,back);
    for(int lobe=-1;lobe<=1;lobe+=2){
        int last=-19;
        int depth=lobe<0?10:7;
        for(int j=0;j<=depth;j++){
            int u=-19-(j*(lobe<0?8:5)+depth/2)/depth+(wag*j)/9;
            int len=1+(depth-j)*4/depth;
            for(int i=min(last,u);i<=max(last,u+len-1);i++)for(int q=0;q<s;q++)
                line(x+i*s*dir,y+(wag+lobe*j)*s+q,s,back);
            last=u;
        }
    }
    dot(x+11*s*dir,y-s,ink(0xeaffde));
    for(int i=0;i<3;i++)dot(x+(6-i*2)*s*dir,y,ink(0x20495a));
}
static const Ink letters[96]={['0']=31599,['1']=11415,['2']=29351,['3']=29327,['4']=23497,['5']=31119,['6']=27119,['7']=29266,['8']=31727,['9']=31691,['A']=11245,['B']=27566,['C']=14627,['D']=27502,['E']=31143,['F']=31140,['G']=14699,['H']=23533,['I']=29847,['J']=4714,['K']=23469,['L']=18727,['M']=24557,['N']=24573,['O']=11114,['P']=27556,['Q']=11131,['R']=27565,['S']=14478,['T']=29842,['U']=23407,['V']=23402,['W']=23549,['X']=23213,['Y']=23186,['Z']=29351,['>']=17492,['+']=1488,['-']=448};
static void label(int x,int y,const char *s,Ink c){
    while(*s){
        unsigned bits=letters[(int)*s++];
        for(int i=0;i<15;i++)if(bits&(1u<<(14-i)))dot(x+i%3,y+i/3,c);
        x+=4;
    }
}
static void number(int x,int y,int n,Ink c){
    char buf[3]={(char)('0'+n/10),(char)('0'+n%10),0};label(x,y,buf,c);
}
static int dots_count,hud,simulated,mesh_count;
void inputs(int count,int show,int sim,int mesh){
    dots_count=min(24,max(count,0));hud=show;simulated=sim;mesh_count=min(99,max(0,mesh));
}
static void followers(int strength){
    int skin=active.skin;
    Ink gold=ink(0xffcb68),white=ink(0xfff5c3);
    for(int i=0;i<(skin==1?24:dots_count);i++){
        int v=wave(t*3+37*i);
        if(skin==0){
            int x=6+((i*43+w/4)%(w-12))+drift(i+202,sky_age,68+i)/37;
            int y=8+(i*23+13)%(h/4)+drift(i+517,sky_age,63+i)/41;
            int r=1+(drift(i+521,sky_age,7+i%27)>116-strength/2);
            line(x-r,y,2*r+1,gold);
            for(int j=-r;j<=r;j++)dot(x,y+j,gold);
            dot(x,y,white);
        }else if(skin==1){
            /* Hold through brief gaps in BLE scans. Missing fish swim
               through the right boundary. Returning fish enter on the left. */
            if(i<dots_count)fish_linger[i]=42;
            else if(fish_linger[i]>0)fish_linger[i]--;
            int target=w/2+wave(t*2)/4+(i%6-3)*10+v/30;
            int d=wave(t*2+64)>0?1:-1;
            int x=fish_x[i];
            if(fish_linger[i]){
                int dx=target-x;
                x+=min(3,max(-3,dx));
                if(ab(dx)>4)d=dx>0?1:-1;
            }else{
                if(x<-4)continue;
                d=1;x+=2;
                if(x>w+5)x=-8-i*3;
            }
            fish_x[i]=x;
            int y=h*46/100+(i%3)*3+(i/6)*5+wave(t*4+i*33)/31;
            line(x-2,y,5,gold);line(x-1,y-1,3,white);line(x-1,y+1,3,gold);
            dot(x-3*d,y+1,gold);dot(x-3*d,y-1,gold);
        }else{
            int x=5+(i*47+w/2)%(w-10),y=6+(i*31+h/4)%(h-33);
            disk(x,y,2,colors[2]);disk(x,y,1,colors[3]);
            if((t+7*i)%17==0)grid[(y/2)*gw+x/2]=3;
        }
    }
}
static void meter(int strength){
    int x=(w-94)/2+wave(t/3)/24,y=h-22+wave(t/4)/32;
    Ink a=ink(0x72ecd1),b=ink(0xe0eaf4),g=ink(0xffc66b);
    for(int j=-3;j<16;j++)line(x-3,y+j,100,ink(0x071020));
    label(x,y,simulated?"RF SIM":"RF LIVE",a);
    for(int j=0;j<9;j++){
        int n=1+j/2;
        for(int i=0;i<n;i++)line(x+33+3*j,y+4-i,2,j*11<strength?a:ink(0x264059));
    }
    label(x+64,y,"MESH",b);number(x+85,y,mesh_count,a);
    label(x,y+8,"BLE",b);number(x+16,y+8,dots_count,a);
    label(x+30,y+8,">",b);number(x+39,y+8,dots_count,g);
    label(x+51,y+8,active.skin==0?(dots_count==1?"GOLD STAR":"GOLD STARS"):active.skin==1?"FISH":active.skin==2?"BLOOMS":active.skin==4?"LIGHTS":(dots_count==1?"NODE":"NODES"),g);
}
/* A glade seen from beneath the canopy. Light follows a slowly moving
   gap, with narrow sun shafts falling through the farther branches. */
static void leaf(int x,int y,int side,int len,Ink shade,Ink light){
    for(int k=0;k<len;k++){
        int r=min(2,min(k,len-1-k));
        int a=x+side*k,b=y-k/2;
        for(int j=-r;j<=r;j++)dot(a,b+j,j<0?light:shade);
        if(r==2)dot(a,b,light);
    }
}
static void blossom(int x,int y,int n,int size){
    const unsigned bright[]={0xffcf94,0xff96ab,0xfff8c1,0xffaa8c,0xffd4e0};
    const unsigned deep[]={0xe17046,0xdb426b,0xe8bc5b,0xf3624e,0xd766ad};
    int k=n%5;
    Ink a=ink(bright[k]),b=ink(deep[k]);
    if(size<2){disk(x,y,1,b);dot(x,y-1,a);return;}
    for(int i=0;i<5;i++){
        int u=x+wave(51*i+n*13)*size/62;
        int v=y+wave(51*i+64+n*13)*size/66;
        disk(u,v+1,size-1,b);disk(u,v,size-1,a);
        dot(u,v-size+1,ink(0xfffee2));
    }
    disk(x,y,2,ink(0xc2562c));disk(x,y-1,1,ink(0xffdf56));dot(x,y-2,ink(0xffffc5));
}
static void garden(int strength){
    int wide=w>h, sx=w*63/100+wave(t/3)/11,sy=h/5+wave(t/5)/18;
    band(0,h/3,0x306e75,0xace6b3);band(h/3,h,0xace6b3,0x064d54);
    /* Mist, distant tree trunks and hanging greenery. */
    for(int i=0;i<12;i++){
        int u=(i*47+12)%w;
        if(ab(u-sx)<w/7)continue;
        for(int y=0;y<h;y++){
            int x=u+wave(y/2+17*i)/14+y/16;
            line(x,y,2+i%6,mix(0x397c76,0x79ba94,y,h));
        }
    }
    for(int i=0;i<130;i++){
        int x=hash(i+551)%w,y=(int)(hash(i+82)%(h/2))+h/2;
        disk(x,y,4+hash(i+366)%12,mix(0x54987a,0x0d5157,y-h/2,h/2));
    }
    for(int i=0;i<18;i++){
        int x=hash(i+19)%w;
        if(ab(x-sx)<w/6)continue;
        int n=h/9+hash(i+21)%(h/3);
        for(int j=0;j<n;j++){
            int xx=x+wave(j*4+t+21*i)/24;
            dot(xx,j,ink(0x347961));
            if(j%6==0)leaf(xx,j,(j%12)?1:-1,4,ink(0x276e59),ink(0x4a9968));
        }
    }
    /* A soft halo plus independent shafts entering through the canopy.
       The radiance envelope starts under the leaves, not at the sun's y.
       The 8-bit smoothstep table feathers each edge and both ends. */
    static U ease[257];
    if(!ease[256])for(int i=0;i<=256;i++)
        ease[i]=(i*i*(768-2*i)*255u+8388608u)>>24;
    int power=wave(t*2)/10+strength/7+pulse/4;
    int glow=wide?38:50;
    int shaft[216];
    for(int y=0;y<h;y++){
        for(int x=0;x<w;x++)shaft[x]=0;
        /* Independent offsets, spreads and phase keep adjacent shafts apart. */
        static const int path[7][6]={
            /* x%, slope%, width, start%, end%, strength */
            {21,-23, 6, 5,60,49}, {30,-18,3, 8,78,30},
            {58,-34, 9, 2,80,68}, {66,-29,4, 6,86,55},
            {72,-17, 3, 4,56,22}, {82, 19,7, 5,75,62},
            {89, 26, 3, 1,53,45}
        };
        for(int j=0;j<7;j++){
            const int *a=path[j];
            int top=a[3]*h/100+wave(t/2+j*57)/28;
            int bottom=a[4]*h/100;
            int fadeIn=max(12,h*(12+(j*3)%8)/100);
            int light=ease[min(256,max(0,(y-top)*256/fadeIn))];
            light=light*ease[min(256,max(0,(bottom-y)*256/max(1,bottom-sy)))]/255;
            if(!light)continue;
            int bright=light*(a[5]+power+wave(t+j*83)/8)/255;
            int axis=(a[0]*w*16)/100+y*a[1]*(wide?28:16)/100+wave(t/2+37*j);
            int radius=a[2]*(wide?24:16)+y*(j%2?1:2);
            int lo=max(0,(axis-radius)/16),hi=min(w-1,(axis+radius)/16);
            for(int x=lo;x<=hi;x++){
                int dist=ab(x*16-axis);
                int intensity=ease[max(0,256-dist*256/radius)];
                shaft[x]+=intensity*bright/255;
            }
        }
        for(int x=0;x<w;x++){
            int dx=x-sx,dy=y-sy;
            int dist=dx*dx+dy*dy;
            int halo=ease[max(0,256-dist*256/(glow*glow))]*61/255;
            int f=min(96,halo+shaft[x]*(110-halo)/110);
            if(f<=0)continue;
            Ink p=fb[y*w+x];
            int red=(((p>>11)&31)*(100-f)+31*f+50)/100;
            int green=(((p>>5)&63)*(100-f)+62*f+50)/100;
            int blue=((p&31)*(100-f)+21*f+50)/100;
            fb[y*w+x]=(red<<11)|(green<<5)|blue;
        }
    }
    disk(sx,sy,10+power/12,ink(0xffef9c));disk(sx,sy,8,ink(0xfffed4));
    for(int i=0;i<115;i++){
        int x=hash(i+301)%w;
        int lim=3+ab(x-sx)/4;
        int y=(int)(hash(i+216)%lim)-7;
        int r=4+hash(i+496)%11;
        disk(x,y+3,r,ink(0x589954));disk(x,y,r,ink(i%2?0x10514b:0x17705a));
        disk(x,y-4,r,ink(0x0b393f));
        if(i%4==0)leaf(x,y+r+2,i%3?-1:1,7,ink(0x53a054),ink(0x9acb66));
    }
    for(int i=0;i<90;i++){
        int x=hash(i+112)%w;
        int y=h-1-(int)(hash(i+887)%(h/9));
        disk(x,y,5+hash(i+996)%10,ink(i%2?0x104544:0x0a353b));
    }
    /* Vines keep growing in staggered waves, even during radio silence.
       A recent BLE observation opens its own bloom at a moving tip. */
    for(int i=23;i>=0;i--){
        int index=i%12,row=i/12;
        int u=12+((index*7+1)%12)*(w-26)/11+row*3;
        int v=hash(i+372)%45;
        int full=h*(24+v/2+ab(u-w/2)*58/w-row*13)/100;
        int cycle=(t+37*i)%440;
        int rise=min(100,min(cycle*2,(440-cycle)*4));
        if(t<100)rise=min(rise,21+t*2+(int)(hash(i)%40));
        int n=max(6,full*rise/100);
        int x=u;
        Ink stem=ink(i%2?0x0a5141:0x115e4d);
        Ink leaflit=ink(i%3?0x91d957:0xc2e76a);
        Ink leafdark=ink(i%3?0x2c9853:0x289465);
        for(int j=0;j<n;j++){
            int y=h-1-j;
            x=u+wave(j*4+57*i)/12+wave(t*2+13*i+j)*j/(h*11);
            line(x-1,y,2,stem);dot(x+1,y,leaflit);
            if(j%12==5&&j<n-3)leaf(x,y,j%24==5?-1:1,5+(i+j)%5,leafdark,leaflit);
        }
        /* A bloom stays open until its device has been missing for about
           three seconds, so a scan that misses it does not shut it, and it
           grows and folds with its vine instead of snapping at one height. */
        if(i<dots_count)petals[i]=75; else if(petals[i])petals[i]--;
        int want=petals[i]?rise:0;
        bloom[i]=bloom[i]<want?min(want,bloom[i]+4):max(want,bloom[i]-4);
        int size=(bloom[i]*(i%3==0?4:3)+50)/100;
        if(size)blossom(x,h-n,i,size);
        else leaf(x,h-n+2,i%2?1:-1,5,leafdark,leaflit);
    }
    for(int i=0;i<50+level/2;i++){
        int x=(int)(hash(i+99)%w)+wave(t+9*i)/12,y=h-1-(int)((hash(i)+t/2)%h);
        if(wave(t*3+39*i)>0)dot(x,y,ink(0xfff7ad));
    }
}

static void reef(void){
    band(0,h/2,0x159ca7,0x064369);band(h/2,h,0x064369,0x050e29);
    for(int y=0;y<h*3/5;y++){
        for(int j=0;j<6;j++){
            int x=(j*w/4-y/3+wave(t+j*97)/7+w)%w;
            if(j<4)line(x,y,4+j%3*4,mix(0x28b6b7,0x064369,y,h*3/5));
        }
    }
    for(int i=0;i<75;i++)line((hash(i)%w+t/3)%w,hash(i+75)%9,hash(i+123)%12,ink(0x7ceacc));
    for(int i=0;i<45+level/2;i++){
        unsigned a=hash(i+100);
        int x=a%w+wave(t*3+i*13)/16,y=h-1-((a>>14)+t*(1+i%2)/2)%h;
        dot(x,y,ink(0x61bdbf));if(i%6==0){dot(x+1,y-1,ink(0xabe9cb));dot(x+2,y,ink(0x51afba));}
    }
    for(int i=0;i<2;i++){
        int s=(i==0&&w>120)?2:1;
        int x=((t/(1+i)+w/2+45+i*25)%(w+100))-50;
        shark(i?w-x:x,h*(w>h?(i?79:29):(i?62:32))/100+wave(t*2+i*80)/(w>h?18:9),i?-1:1,s,t*11+i*45);
    }
    for(int x=0;x<w;x++){
        int base=h-7+wave(3*x)/12-hash(x)%4;
        for(int y=base;y<h;y++)dot(x,y,ink(0x041022));
        if(hash(x)%5==0)for(int j=0;j<9+(int)(hash(x+42)%(h/6));j++){
            int xx=x+wave(j*7+t*2+x)/19;
            line(xx,base-j,2,ink(0x09626b));
            if(j%4==1)line(xx+(j%8==1?-2:1),base-j,3,ink(0x11a38f));
        }
    }
    if(pulse) disk(w/2+wave(t*3)/8,h*pulse/100,2,ink(0xb4ffdf));
}
/* Soundings. The shafts and water are lit at low resolution. Architecture,
   cables, windows, suspended silt and the fish use the full resolution. */
static Ink glass[N*9],water[N*9];
static int dive_clock;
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
        unsigned sea=y<cy?fade(surface,mid,z*100/(cy-top)):fade(mid,floor,min(100,v*100/(base-cy)));
        for(int x=0;x<w;x++){
            int u=x-sun+z/3;
            int a=u+wave(age/4+u)/12;
            int rays=max(0,44-ab(wave(a*4+age/6)))/3+max(0,23-ab(wave(a*9+age/3)))/3;
            int shaft=max(0,64-ab(u)*2-z*88/(base-top))+rays*max(0,base-y)/(base-top);
            int lead=ab(ab(x-cx)-w/7-v*2/3);
            int lamp=max(0,55-2*lead-ab(y-cy-10)*2);
            int k=(shaft*(104-dark*4/5)+lamp*(24+dark))/100;
            int ripple=wave(x*5+wave(y*4+age*2)/3+age);
            k+=max(0,22-ab(ripple))*max(0,h/7-y)*(100-dark)/(h*11);
            k+=max(0,22-ab(wave((x+y/4)*9+age/3)))*max(0,h-y*2)*(100-dark)/(h*400);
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


static void metropolis(int age,int dark,int cx,int cy,int base,int strength){
    int W=3*w;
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
                    Ink *dst=glass+v*W+x+a;
                    int f=fog2+max(0,v-foot)/18;
                    Ink bg=water[v*W+x+(a+b)/2];
                    Ink main=lerp8(front,bg,f),edge=lerp8(side,bg,f),rim=lerp8(metal,bg,f);
                    if(row==roof+2||row==roof+4||!row)main=edge=rim;
                    else if(row>roof&&row%29==0)main=edge;
                    int first=s==1?b:min(b,-r/3-1);
                    int last=s==1?min(b,r/3):b;
                    int m=0;
                    if(s<0)for(int j=a;j<=first;j++)dst[m++]=edge;
                    for(int j=a+m;j<=last;j++)dst[m++]=main;
                    for(int j=a+m;j<=b;j++)dst[m++]=edge;
                    for(int j=(a/7)*7;j<=b;j+=7)if(j>=a)dst[j-a]=edge;
                    if(row<=roof+7){ dst[0]=rim;dst[b-a]=rim; }
                    if(row>roof+6&&row<size+21&&row%6<2){
                        for(int j=(a/5)*5;j<b;j+=5){
                            if(j<a||ab(j)>=r-1)continue;
                            unsigned code=hash(seed+(ab(j)/5)*79u+(row/6)*511u);
                            if(code%31<(unsigned)(4+level/25)){
                                Ink lit=lerp8(main,ink(code&128?0xffb257:0x90beb1),1+((1+code%4)*(8-f))/8);
                                dst[j-a]=lit;
                                dst[j-a+1]=lit;
                            }
                        }
                    }
                }

                if(fog<7){
                    int k=8-fog;
                    unsigned light=seed&32?0xe3a153:0x78c1c3;
                    for(int j=-1;j<=1;j+=2){
                        int b=x+j*r*2/3;
                        lantern(b,crown+roof+3,7,light,k*9);
                        if(r>12){
                            lantern(b,crown+roof+25,5,light,k*4);
                            lantern(b,crown+roof+47,5,light,k*3);
                        }
                    }
                    if(seed%3==1){
                        for(int v=0;v<3;v++){
                            int q=5+v*4;
                            stroke(x-v*2,crown-q,x+v*2,crown-q,metal);
                        }
                        stroke(x,crown-15,x,crown,metal);
                        lantern(x,crown-14,7,0x94f8cf,k*(5+strength/18));
                    }
                }
                if((seed&4)&&fog<6){
                    int l=12+(int)(seed%38);
                    stroke(x,crown-l,x,crown,side);
                    stroke(x-1,crown-l/3,x-1,crown,metal);
                    int flash=wave(age*4+(int)(seed%256));
                    lantern(x,crown-l,8,0xfc5a22,(8-fog)*(6+flash/12));
                    if(pulse)lantern(x,crown-l,14,0x90ebdc,pulse*(8-fog)/8);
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
    /* The editable rule layer hangs in the water. */
    for(int i=0;i<gw*gh;i++){
        int state=grid[i];if(!state)continue;
        int j=(i/gw)*6*W+(i%gw)*6;
        glass[j]=lerp8(glass[j],colors[state],4);
    }
    (void)dark;
}
static Ink *submerged(int age,int dark,int strength){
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
        const Ink *b=fb+j*w;
        const Ink *next=j+1<h?b+w:b;
        Ink l=lerp8(b[0],next[0],k);
        for(int x=0;x<w;x++){
            int n=min(w-1,x+1);
            Ink r=lerp8(b[n],next[n],k);
            *p++=l;*p++=lerp8(l,r,3);*p++=lerp8(l,r,5);l=r;
        }
    }
    for(int i=0;i<N*9;i++)glass[i]=water[i];
    causeway(age,cx,cy,dark);
    metropolis(age,dark,cx,cy,base,strength);
    wake(age,dark,cx,cy,base);
    if(hud){
        meter(strength);
        int x=(w-94)/2+wave(t/3)/24,y=h-22+wave(t/4)/32;
        for(int j=-3;j<16;j++)for(int i=-3;i<97;i++){
            int u=x+i,v=y+j;
            for(int b=0;b<3;b++)for(int a=0;a<3;a++)point(u*3+a,v*3+b,fb[v*w+u]);
        }
    }
    return glass;
}

uint16_t *render(int activity,int strength,int packets){
    activity=min(100,max(0,activity));strength=min(100,max(0,strength));packets=min(4,max(0,packets));
    t=t%1000000+1;level=(level*7+activity+4)/8;
    pulse=packets?100:max(0,pulse-3);
    evolve(level,packets);
    if(active.skin==0){sky_rng=rng;sky();}
    else if(active.skin==1)reef();
    else if(active.skin==2)garden(strength);
    else if(active.skin==4){
        dive_clock=dive_clock%4000000+1;
        return submerged(dive_clock,dive_depth(dive_clock),strength);
    }
    else for(int i=0;i<N;i++)fb[i]=ink(0x030b11);
    for(int j=0;j<gw*gh;j++){
        int v=grid[j];if(!v)continue;
        int x=(j%gw)*2,y=(j/gw)*2;
        if(active.skin!=3){
            dot(x,y,colors[v]);
            if(v==3 && strength>35){dot(x+1,y,colors[2]);dot(x,y+1,colors[2]);}
        }else{
            line(x,y,2,colors[v]);line(x,y+1,2,colors[v]);
            if(v==3&&strength>35){dot(x-1,y,colors[2]);dot(x+2,y,colors[2]);dot(x,y-1,colors[2]);dot(x,y+2,colors[2]);}
        }
    }
    if(active.skin!=2)followers(strength);
    if(hud)meter(strength);
    return fb;
}
