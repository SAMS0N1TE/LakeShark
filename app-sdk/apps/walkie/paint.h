/* SPDX-License-Identifier: GPL-3.0-only
 * How the front panel is drawn: glass digits and key wells. */
#include "lap_canvas.h"
typedef struct { int x,y,w,h; } face_t;
static bool inside(face_t f,int x,int y) {
    return x>=f.x && x<f.x+f.w && y>=f.y && y<f.y+f.h;
}
static void center(face_t f,const char *t,uint8_t ink) {
    const int n=(int)strlen(t);
    if(n<=f.w) lap_put_str(f.x+(f.w-n)/2,f.y+(f.h-1)/2,t,ink);
}
static void trace(int x,int y,int w,int h) {
    /* Two 16 ms marks per column. The newest sample is at the right.
       No stored samples or no open gate means an empty baseline. */
    if (h<3 || w<8) return;
    int mid=y+(h-1)/2, half=(h-1)/2;
    lap_hline(x,mid,w,'.',LAP_UI_FAINT);
    for(int i=0;i<w;i++) {
        unsigned back=2u*(w-1-i);
        if(back>=(unsigned)voice.n) continue;
        uint32_t end=voice.total-back, start=end-(back+1<(unsigned)voice.n?2:1);
        lap_mark_t m=lap_wave_at(&voice,0,1,start,end);
        if(!m.peak) continue;
        const int n=(m.peak*half+127)/255;
        lap_vline(x+i,mid-n,2*n+1,'|',ATTR(m.peak>200?LAP_YELLOW:LAP_GREEN));
    }
}
/* Half-cell LCD segments, so unlit ones keep the backing of their row. */
static void lcd_digit(int x,int y,int d,uint8_t ink) {
    static const uint8_t segments[10]={63,6,91,79,102,109,125,7,127,111};
    unsigned m=segments[d];
    if(m&1)  lap_hline(x,y,3,LAP_QUAD(1,1,0,0),ink);
    if(m&64) lap_hline(x,y+2,3,LAP_QUAD(1,1,0,0),ink);
    if(m&8)  lap_hline(x,y+4,3,LAP_QUAD(1,1,0,0),ink);
    for(int i=0;i<2;i++) {
        int row=y+2*i;
        bool horizontal=(m&(i?64:1))!=0;
        if (m&(i?16:32)) {
            lap_put_cell(x,row,LAP_QUAD(horizontal,horizontal,1,0),ink);
            lap_put_cell(x,row+1,LAP_QUAD(1,0,1,0),ink);
        }
        if (m&(i?4:2)) {
            lap_put_cell(x+2,row,LAP_QUAD(horizontal,horizontal,0,1),ink);
            lap_put_cell(x+2,row+1,LAP_QUAD(0,1,0,1),ink);
        }
    }
}
static uint8_t key_ink(int hue,bool on) {
    return on?LAP_UI_TEXT:hue==LAP_WHITE?LAP_UI_DIM:ATTR(hue);
}
/* One key of a row. The kit splits the row on the pixel grid and centres
   both lines to the half cell, so every key is even. */
static void key_slot(face_t row,int count,int i,const char *name,const char *value,int hue,bool on) {
    char one[40];
    if(row.h<3 || row.w<3*count) {
        const face_t f={row.x+i*row.w/count,row.y,row.w/count,row.h};
        center(f,name,key_ink(hue,on));return;
    }
    if(value && *value && row.h==3) {
        snprintf(one,sizeof one,"%s %s",name,value);
        if((int)strlen(one)+2<=row.w/count) name=one;
        value=NULL;
    }
    lap_ui_face(row.x,row.y,row.w,row.h,count,i,name,value,hue,on);
}
static void key_face(face_t f,const char *name,const char *value,int hue,bool on) {
    key_slot(f,1,0,name,value,hue,on);
}
/* Thin drawings: two by four fine dots to a cell. */
enum { FINE_W=96, FINE_H=24 };
static struct { uint8_t bits[FINE_H][FINE_W],ink[FINE_H][FINE_W]; } fine;
static void fine_clear(void) { memset(&fine,0,sizeof fine); }
static void fine_dot(int x,int y,uint8_t ink) {
    static const uint8_t bit[4][2]={{1,8},{2,16},{4,32},{64,128}};
    if(x<0 || y<0 || x>=2*FINE_W || y>=4*FINE_H) return;
    fine.bits[y/4][x/2]|=bit[y&3][x&1];fine.ink[y/4][x/2]=ink;
}
static void fine_line(int x0,int y0,int x1,int y1,uint8_t ink) {
    const int dx=abs(x1-x0),dy=abs(y1-y0),n=dx>dy?dx:dy;
    for(int k=0;k<=n;k++) fine_dot(n?x0+(int)lrintf((float)(x1-x0)*k/n):x0,n?y0+(int)lrintf((float)(y1-y0)*k/n):y0,ink);
}
static void fine_show(int x,int y,int w,int h) {
    for(int r=0;r<h && r<FINE_H;r++) for(int k=0;k<w && k<FINE_W;k++)
        if(fine.bits[r][k]) lap_put_cell(x+k,y+r,LAP_BRAILLE(fine.bits[r][k]),fine.ink[r][k]);
}
/* A key that is a picture: a frame around a black panel of dots. */
static lap_canvas_t *panel_key(lap_canvas_t *c,face_t f,int hue,bool on) {
    const uint8_t ink=on?ATTR(hue):LAP_ATTR(hue,LAP_BLACK);
    lap_hline(f.x,f.y,f.w,on?'=':'-',ink);lap_hline(f.x,f.y+f.h-1,f.w,on?'=':'-',ink);
    lap_vline(f.x,f.y,f.h,'|',ink);lap_vline(f.x+f.w-1,f.y,f.h,'|',ink);
    for(int k=0;k<4;k++) lap_put_cell(f.x+(k&1)*(f.w-1),f.y+(k>>1)*(f.h-1),'+',ink);
    if(!lap_canvas_init(c,f.w-2,f.h-2)) return NULL;
    lc_clear(c,on?hue:LC_BLACK);
    return c;
}
