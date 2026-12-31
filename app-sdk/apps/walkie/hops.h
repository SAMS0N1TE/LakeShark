/* SPDX-License-Identifier: GPL-3.0-only
 * StarLight on the air: frequency across, time running down from the top, and
 * every hop a burst on the channel it had. Its light is how clean it was. */
#include <math.h>
enum { HOP_CHANNELS=49, HOP_ROWS=8, HOP_SEEN=PIX_H/HOP_ROWS+2, HOP_KEPT=32, NAME_MS=2900, NAME_W=53 };
#define HOP_MS 58.78f
static struct { uint32_t last; float at; int run; } hops;    /* at: hops of this call that are out by now */
static bool hops_on(void) { return st.mode==LONG && prefs.view==FALL && prefs.audio==SHOW_RF; }
static void hops_step(uint32_t now) {
    const lap_long_status_t *f=&wire.far;
    const uint32_t past=now-hops.last;
    const float lag=f->out?1.5f:5;       /* a block, four hops, is known at once */
    hops.last=now;
    hops.at+=(past>500?500:past)/HOP_MS;
    if(f->run!=hops.run || hops.at<(float)f->hops-lag-4) {hops.run=f->run;hops.at=(float)f->hops-lag;}
    if((f->sending || f->receiving) && hops.at>(float)f->hops) hops.at=(float)f->hops;
}
static bool hops_fly(void) { return wire.far.hops && hops.at<(float)wire.far.hops+HOP_SEEN; }
/* The mode says its full name once, when it is chosen. */
static uint32_t name_ms(uint32_t now) {
    const uint32_t ms=now-named_at;
    return !named_at || st.mode!=LONG || ms>=NAME_MS || ptt.mic || wire.far.sending || wire.far.receiving?0:ms+1;
}
static const char *name_typed(uint32_t now) {
    static char a[24];
    const uint32_t ms=name_ms(now);
    if(!ms || (plot.h && page!=MESSAGES && hops_on())) return NULL;
    snprintf(a,sizeof a,"%.*s",(int)(ms/45)+1,"LAKESHARK STARLIGHT");
    return a;
}
static float ease(float t) { t=t<0?0:t>1?1:t;t=1-t;return 1-t*t*t; }
/* Middle and reach of the sky, in fine dots. */
typedef struct { float x,y,rx,ry; } sky_t;
/* Its name, put together from stars that come in from all around. */
static void draw_name(const sky_t *s,int x,int y,int w,int h,uint32_t ms) {
    static const uint8_t letters[9][7]={
        {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{14,17,17,31,17,17,17},{30,17,17,30,20,18,17},{16,16,16,16,16,16,31},
        {14,4,4,4,4,4,14},{14,17,16,23,17,17,14},{17,17,17,31,17,17,17},{31,4,4,4,4,4,4}};
    const int row=(h-2)/2,left=(2*w-NAME_W)/2;
    int n=0;
    for(int l=0;l<9;l++) for(int r=0;r<7;r++) for(int c=0;c<5;c++) {
        if(!(letters[l][r]>>(4-c)&1)) continue;
        const float a=2.4f*n,in=ease(((float)ms-2*n)/750),out=((float)ms-2350)/500;
        const float ox=s->x+s->rx*cosf(a),oy=s->y+s->ry*sinf(a),hx=left+6*l+c,hy=4*row+r;
        float px=ox+(hx-ox)*in,py=oy+(hy-oy)*in;
        n++;
        if(out>0) {const float k=out>1?1:out*out;px+=(s->x-px)*k;py+=(s->y-py)*k;}
        const float glint=((float)ms-1100)/700*(NAME_W+12)-6-(hx-left);
        fine_dot((int)lrintf(px),(int)lrintf(py),glint>-4 && glint<4?ATTR(LAP_WHITE):in<1 || out>0?LAP_ATTR(LAP_CYAN,LAP_BLACK):ATTR(LAP_CYAN));
    }
    fine_show(x,y,w,h);
    if(ms<700 || ms>2350) return;
    static const char over[]="L A K E S H A R K",under[]="long range voice";
    if(row>=2) lap_put_str(x+(w-(int)sizeof over+1)/2,y+row-2,over,LAP_UI_DIM);
    if(row+3<h) lap_put_str(x+(w-(int)sizeof under+1)/2,y+row+3,under,LAP_UI_DIM);
}
/* Black to white by way of blue for theirs and red for ours. */
static uint16_t heat(float v,bool out) {
    v=v<0?0:v>1?1:v;
    const float hot=v*2>1?1:v*2,mid=v>.15f?(v-.15f)*1.17f:0,top=v>.65f?(v-.65f)*2.8f:0;
    const float r=out?hot:top,b=out?top:hot;
    return (uint16_t)((int)(r*31)<<11|(int)(mid*63)<<5|(int)(b>1?31:b*31));
}
static int hop_x(int channel) { return (int)((channel+.5f)*PIX_W/HOP_CHANNELS); }
static void paint_hops(int home) {
    /* Main lobe and first side lobes of the modulation, from the middle out. */
    static const float lobe[]={1,.96f,.82f,.56f,.22f,.04f,.17f,.26f,.17f,.04f,.08f,.12f,.07f};
    enum { REACH=sizeof lobe/sizeof lobe[0] };
    static const float light[]={0,.42f,.68f,1};
    const lap_long_status_t *t=&wire.far;
    for(int x=0;x<PIX_W;x++) pixels[0][x]=0;
    for(int c=0;c<HOP_CHANNELS;c++) pixels[0][hop_x(c)]=c==home?0x4a00:0x10a3;
    for(int y=1;y<PIX_H;y++) memcpy(pixels[y],pixels[0],sizeof pixels[0]);
    for(unsigned k=t->hops>HOP_KEPT?t->hops-HOP_KEPT:0;k<t->hops;k++) {
        const int end=(int)lrintf((hops.at-(float)k)*HOP_ROWS),hop=t->trail[k%HOP_KEPT],clean=hop>>6,x=hop_x(hop&63);
        /* One row dark: the pause in which the radio moves. */
        for(int row=1;row<HOP_ROWS;row++) {
            const int y=end-row;
            if(y<0 || y>=PIX_H) continue;
            if(!clean) {                                  /* lost: an empty red frame */
                const bool edge=row==1 || row==HOP_ROWS-1;
                for(int d=-4;d<=4;d++) if((edge || d==-4 || d==4) && x+d>=0 && x+d<PIX_W) pixels[y][x+d]=0xe8e4;
                continue;
            }
            for(int d=1-REACH;d<REACH;d++) {
                const int m=d<0?-d:d;
                if(x+d<0 || x+d>=PIX_W || (m>5 && clean<3)) continue;
                pixels[y][x+d]=heat(lobe[m]*light[clean],t->out);
            }
        }
    }
}
static void draw_hops(face_t f,uint32_t now) {
    const lap_long_status_t *t=&wire.far;
    const lap_long_config_t band=long_band();
    const uint32_t ms=name_ms(now);
    const int x=f.x+1,y=f.y+1,w=f.w-2,h=f.h-3;
    static uint32_t rev,at;
    static int shown=-1,home=-1,run=-1;
    if(w<20 || h<2) return;
    if(ms) {
        const int nw=w<FINE_W?w:FINE_W,nh=h<FINE_H?h:FINE_H;
        const sky_t sky={2*(nw/2)+.5f,4*(nh/2)+1.5f,2*(nw/2)-2,4*(nh/2)-(nh&1?.5f:2.5f)};
        fine_clear();
        if(nh>=2) draw_name(&sky,x+(w-nw)/2,y,nw,nh,ms);
    } else {
        /* Drawn again when it has moved by a row, or after somebody else had the pixels. */
        const int row=hops_fly()?(int)lrintf(hops.at*HOP_ROWS):-1;
        if(row!=shown || home!=band.home || run!=t->run || now-at>200) {
            paint_hops(band.home);
            shown=row;home=band.home;run=t->run;rev++;
        }
        at=now;
        lap_image(x,y,w,h,&pixels[0][0],PIX_W,PIX_H,0x80000000u|rev);
    }
    char a[32];
    const uint32_t lo=band.base/10000,hi=(band.base+(HOP_CHANNELS-1)*band.spacing)/10000;
    snprintf(a,sizeof a,"%u.%02u",(unsigned)(lo/100),(unsigned)(lo%100));lap_put_str(f.x+2,f.y+f.h-2,a,ATTR(LAP_YELLOW));
    snprintf(a,sizeof a,"%u.%02u MHz",(unsigned)(hi/100),(unsigned)(hi%100));lap_put_str(f.x+f.w-2-(int)strlen(a),f.y+f.h-2,a,ATTR(LAP_YELLOW));
    if(t->out && hops_fly()) snprintf(a,sizeof a,t->late?"%u hops, %u late":"%u hops",(unsigned)t->sent,(unsigned)t->late);
    else if(t->blocks+t->lost) snprintf(a,sizeof a,"%u of %u blocks",(unsigned)t->blocks,(unsigned)(t->blocks+t->lost));
    else strcpy(a,"49 channels");
    lap_put_str(f.x+(f.w-(int)strlen(a))/2,f.y+f.h-2,a,ATTR(LAP_CYAN));
}
