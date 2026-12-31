/* SPDX-License-Identifier: GPL-3.0-only
 * The mode dial: the edge of a wheel, seen straight on. The seven modes are
 * around it, so they get narrower towards both sides. It turns under the
 * finger and clicks into the nearest one. Each one draws what its mode puts
 * on the air. */
#include <math.h>
static const char *const mode_labels[DIAL_FACES]={"FM","P25","DMR","FLRC","GFSK","LORA","LS-SL"};
static const char *const mode_notes[DIAL_FACES]={"ANALOG","12.5 kHz","TWO SLOT","260 kbit/s","100 kbit/s","LONG REACH","700 bit/s"};
static const uint8_t mode_hues[DIAL_FACES]={LAP_GREEN,LAP_CYAN,LAP_YELLOW,LAP_MAGENTA,LAP_BLUE,LAP_RED,LAP_CYAN};
static struct { float at,from; bool held,moved; int speed,last,front; } dial;   /* at: the mode in front, front: 1 more than the last one there */
static float ring(float d) { while(d>=DIAL_FACES*.5f) d-=DIAL_FACES;while(d<-DIAL_FACES*.5f) d+=DIAL_FACES;return d; }
/* Where the wheel, turned by d modes from the front, meets the panel. */
#define DIAL_STEP .49f                  /* radians between two modes */
static float dial_off(float d) {
    const float a=d*DIAL_STEP;
    return deck.w*.515f*sinf(a<-1.33f?-1.33f:a>1.33f?1.33f:a);
}
static int dial_x(float d) { return deck.x+(int)lrintf(deck.w*.5f+dial_off(d)); }
static int dial_mode(int m) { return (m%DIAL_FACES+DIAL_FACES)%DIAL_FACES; }
/* The motor ticks as each mode comes to the front. */
static void dial_click(void) {
    const int front=1+dial_mode((int)lrintf(dial.at));
    if(dial.front && front!=dial.front) lap_haptic(LAP_HAPTIC_CLICK);
    dial.front=front;
}
static bool dial_shown(void) { return page==KEYS && drawer==CLOSED && deck.h>=6; }
static bool dial_moving(const lap_touch_t *t) {
    int cw,ch;
    lap_cell_px(&cw,&ch);
    const int dx=t->x-t->x0;
    return cw>0 && (dx>cw || dx<-cw);
}
static void dial_step(void) {
    lap_touch_t t={0};
    int cw,ch;
    lap_cell_px(&cw,&ch);
    const bool down=lap_touch(&t) && t.down;
    if(!dial_shown() || menu_blocked() || cw<=0 || ch<=0) dial.held=dial.moved=false;
    else if(down && t.x0>=0 && t.y0>=0) {
        if(!dial.held && inside(deck,t.x0/cw,t.y0/ch)) {dial.held=true;dial.moved=false;dial.from=dial.at;dial.last=t.x;dial.speed=0;}
        if(dial.held) {
            dial.moved|=dial_moving(&t);
            dial.speed=(dial.speed+2*(t.x-dial.last))/3;dial.last=t.x;
            const float unit=(dial_x(.5f)-dial_x(-.5f))*cw;
            /* The wheel is a little heavier than the finger, and clicks under it. */
            if(dial.moved) dial.at=ring(dial.from-.8f*(t.x-t.x0)/unit);
            dial_click();
            return;
        }
    } else if(dial.held) {
        dial.held=false;
        if(dial.moved) {
            /* A short flick still turns one click. */
            const float unit=(dial_x(.5f)-dial_x(-.5f))*cw;
            /* A throw carries it on by less than half a click. */
            float push=.6f*dial.speed/unit;
            push=push>.35f?.35f:push<-.35f?-.35f:push;
            float to=dial.at-push;
            const float went=ring(to-dial.from);
            if(fabsf(went)<.5f && fabsf(went)>.12f) to=dial.from+(went>0?.51f:-.51f);
            go_mode(((int)lrintf(to)%DIAL_FACES+DIAL_FACES)%DIAL_FACES);
        }
        dial.moved=false;
    }
    const float left=ring(mode_at()-dial.at);
    dial.at=ring(fabsf(left)<.03f?mode_at():dial.at+left*.4f);
    dial_click();
}
static int dial_hit(int x) {
    const int turn=(int)floorf(dial.at);
    for(int m=-3;m<=4;m++) {
        const float d=m-(dial.at-turn);
        if(x>=dial_x(d-.5f) && x<dial_x(d+.5f)) return dial_mode(turn+m);
    }
    return -1;
}
/* What each mode puts on the air, -1..1 over u 0..1: a tone, four levels,
 * shared slots, square bits, rounded bits, climbing chirps and hops. */
static float mode_wave(int m,float u) {
    static const int8_t four[]={-3,3,-1,1},bits[]={1,-1,1,-1};
    const int k=(int)(u*4)&3;
    switch(m) {
    case 0:return sinf(u*6.283f);
    case 1:return four[k]/3.f;
    case 3:return bits[k];
    case 4:{const float v=1.5f*cosf(u*12.566f);return v>1?1:v<-1?-1:v;}
    case 5:return 2*(u*3-(int)(u*3))-1;
    case 6:{static const int8_t hop[]={-1,5,-5,3,-3};return hop[(int)(u*5)%5]/5.f;}
    default:return 0;
    }
}
/* w and h in fine dots. */
static void draw_wave(int m,int x,int y,int w,int h,uint8_t ink) {
    if(m==2) {                            /* two slots take turns */
        const int each=w/2-1;
        for(int k=0;k<each;k+=2) fine_line(x+k,y,x+k,y+h-1,ink);
        const int a=x+w-each,b=x+w-1;
        fine_line(a,y,b,y,ink);fine_line(a,y+h-1,b,y+h-1,ink);fine_line(a,y,a,y+h-1,ink);fine_line(b,y,b,y+h-1,ink);
        return;
    }
    for(int k=0,last=0;k<w;k++) {
        const int at=y+(int)lrintf((h-1)*(1-mode_wave(m,(k+.5f)/w))*.5f);
        /* A chirp starts again from the bottom. */
        /* Hops have nothing between them. */
        if(k && !(m==5 && at>last) && !(m==6 && at!=last)) fine_line(x+k-1,last,x+k,at,ink); else fine_dot(x+k,at,ink);
        last=at;
    }
}
static void draw_dial(void) {
    const int front=(int)lrintf(dial.at),turn=(int)floorf(dial.at),h=deck.h;
    /* The front mode takes the exact middle of its name, odd or even. */
    const int odd=((int)strlen(mode_labels[dial_mode(front)])^deck.w)&1;
    const float mid=(deck.w-odd)*.5f;
    const bool marks=h>=8,tall=h>=14;
    const int top=marks,bottom=h-1-marks,rim=h>=12?2:h>=8?1:0;      /* rows of the two rails */
    const int in=top+1+rim,room=bottom-rim-in;
    fine_clear();
    /* The ridges of the rim turn with the wheel and crowd at the sides. */
    for(int k=-20;rim && k<=28;k++) {
        const float d=k/7.f-(dial.at-turn),a=d*DIAL_STEP;
        if(fabsf(a)>1.33f) continue;
        const int x=(int)lrintf(2*(mid+dial_off(d)))-1;
        const uint8_t ink=fabsf(a)<.45f?ATTR(LAP_WHITE):fabsf(a)<.95f?LAP_UI_DIM:LAP_UI_FAINT;
        fine_line(x,4*(top+1),x,4*(top+1+rim)-1,ink);
        fine_line(x,4*(bottom-rim),x,4*bottom-1,ink);
    }
    lap_hline(deck.x,deck.y+top,deck.w,'-',LAP_UI_DIM);lap_hline(deck.x,deck.y+bottom,deck.w,'-',LAP_UI_DIM);
    for(int m=-3;m<=4;m++) {
        const float d=m-(dial.at-turn),lo=(d-.5f)*DIAL_STEP,hi=(d+.5f)*DIAL_STEP;
        if(lo>1.32f || hi<-1.32f) continue;
        const int i=dial_mode(turn+m),n=(int)strlen(mode_labels[i]),v=(int)strlen(mode_notes[i]);
        const bool lit=turn+m==front;
        const float left=mid+dial_off(d-.5f),right=mid+dial_off(d+.5f);
        int a=left<mid?(int)floorf(left):(int)ceilf(left)-1,b=right<mid?(int)floorf(right):(int)ceilf(right)-1;
        a=a<-1?-1:a;b=b>deck.w?deck.w:b;
        const int space=b-a-1;
        /* The one that is chosen is filled with its colour. */
        const uint8_t on=LAP_ATTR(LAP_WHITE|LAP_BRIGHT,mode_hues[i]);
        if(lit) for(int r=0;r<room;r++) lap_hline(deck.x+a+1,deck.y+in+r,space,' ',on);
        const uint8_t ink=lit?on:fabsf(d)<1.6f?LAP_ATTR(mode_hues[i],LAP_BLACK):LAP_UI_DIM;
        if(a>=0) lap_vline(deck.x+a,deck.y+in,room,'|',LAP_UI_DIM);
        if(space<n) continue;
        const bool art=room>=5 && space>=6,note=tall && lit && v<=space;
        const int used=art?room>=8?5+note:4:1,y=in+(room-used)/2;
        if(art) {
            const int wide=space-2<10?space-2:10-((space^10)&1);
            draw_wave(i,2*(a+1+(space-wide)/2),4*y,2*wide,room>=8?12:8,ink);
        }
        lap_put_str(deck.x+a+1+(space-n)/2,deck.y+y+used-1-note,mode_labels[i],ink);
        if(note) lap_put_str(deck.x+a+1+(space-v)/2,deck.y+y+used-1,mode_notes[i],ink);
    }
    /* The front one keeps its window: bright rails and lines around it. */
    const int a=(int)floorf(mid+dial_off(-.5f)),b=(int)ceilf(mid+dial_off(.5f))-1;
    const uint8_t hue=ATTR(mode_hues[dial_mode(front)]);
    lap_hline(deck.x+a+1,deck.y+top,b-a-1,'=',hue);lap_hline(deck.x+a+1,deck.y+bottom,b-a-1,'=',hue);
    fine_show(deck.x,deck.y,deck.w,h);
    if(marks) {
        const int x=deck.x+(int)mid-!odd;
        lap_put_str(x,deck.y,odd?"V":"\\/",ATTR(LAP_WHITE));
        lap_put_str(x,deck.y+h-1,odd?"^":"/\\",ATTR(LAP_WHITE));
    }
}
