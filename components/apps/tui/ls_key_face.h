#pragma once
#include "ls_tui_ui.h"
#include "ls_slide.h"
#include <string.h>
#ifdef LSSIM_AIR
#include <stdio.h>
#include <stdlib.h>
#endif

/* When an overlay crosses a face, erase only its exposed fragment.
   Return the first covered row so a hidden control cannot take a tap. */
static inline int ls_key_trim_above(tui_surface *sf, tui_rect a)
{
    int first = a.y;
    if (a.y > 0 && a.y < sf->h) {
        for (int x = a.x; x < a.x + a.w && x < sf->w; ++x) {
            if (x < 0) continue;
            for (int y = a.y-1; y >= 0; --y) {
                tui_cell *cell = &sf->back[y*sf->w+x];
                const unsigned flags = cell->face;
                /* Both rule bits together describe a glyph, including spaces. */
                if (!(flags & TUI_FACE) || (flags & TUI_TEXT)==TUI_BOTTOM) break;
                *cell = (tui_cell){' ', TUI_ATTR(TUI_WHITE,TUI_BLACK), 0};
                if (y < first) first = y;
                if ((flags & TUI_TEXT)==TUI_TOP) break;
            }
        }
#ifdef LSSIM_AIR
        if (first < a.y && getenv("LSSIM_LAYOUT")) {
            int ch,oy;
            ls_tui_geometry(NULL,NULL,NULL,&ch);
            ls_tui_inset(NULL,&oy);
            printf("layout-trim %d,%d\n",oy + first*ch,oy + a.y*ch);
        }
#endif
    }
    return first;
}

/* For a banner laid over a page: all of it below the lens of the upright TFT. */
static inline tui_rect ls_key_clear_camera(tui_rect area)
{
    tui_rect hole;
    if (area.w<72 && ls_tui_cutout(&hole) && hole.y<=area.y && hole.y+hole.h>area.y) {
        int rows=hole.y+hole.h-area.y;
        area.y+=rows;
        area.h-=rows;
    }
    return area;
}

/* How a row of n keys gets past a lens in the upright glass. Keys whose words
   miss it stay as they are. Where the keys are tall enough, *down is how many
   rows lower every key writes its words, which clears the lens. Otherwise the
   answer is how many keys go left of it, and the rest go right. text[] is how
   wide each key's words are. */
static inline int ls_lens_keys(tui_rect row, int n, const int *text, int lines, int *down)
{
    tui_rect h;
    *down=0;
    if (n<1 || !ls_tui_cutout(&h) || h.y>=row.y+row.h || h.y+h.h<=row.y ||
        h.x<=row.x || h.x+h.w>=row.x+row.w) return 0;
    const int top=row.y+(row.h-lines)/2, under=h.y+h.h;
    if (top>=under) return 0;
    bool hit=false;
    for (int i=0; i<n && !hit; i++) {
        const int room=row.w/n-3, wide=text[i]<room ? text[i] : room;
        const int x=row.x+((2*i+1)*row.w/n-wide)/2;
        hit=x<h.x+h.w && x+wide>h.x;
    }
    if (!hit) return 0;
    if (under+lines<row.y+row.h) { *down=under-top; return 0; }
    const int nl=(n+1)/2;
    return n>1 && (h.x-1-row.x)/nl>=5 && (row.x+row.w-h.x-h.w-1)/(n-nl)>=5 ? nl : 0;
}
/* The part of the row on key *i's side of the lens. *n and *i become the keys
   there and the key's place among them. */
static inline tui_rect ls_lens_side(tui_rect row, int left, int *n, int *i)
{
    tui_rect h;
    if (!left || !ls_tui_cutout(&h)) return row;
    if (*i<left) { *n=left; row.w=h.x-1-row.x; }
    else {
        const int x=h.x+h.w+1;
        *i-=left; *n-=left;
        row.w-=x-row.x; row.x=x;
    }
    return row;
}
/* Rows lower the next keys write their words (ls_lens_keys' *down). */
static int ls_key_down;

/* In landscape, reserve the lens columns only for panes that cross it.
   Navigation above and below the lens still uses the full width. */
static inline tui_rect ls_clear_side_camera(tui_rect area)
{
    tui_rect hole;
    if (ls_tui_cutout(&hole) && hole.y < area.y+area.h && hole.y+hole.h > area.y &&
        hole.x >= area.x+20 && hole.x < area.x+area.w && hole.x+hole.w >= area.x+area.w-1)
        area.w = hole.x-area.x;
    return area;
}

/* Place equal keys on a pixel grid. The hit box contains every cell
   touched by the key. Its two edge cells retain the exact insets. */
static inline int ls_key_bounds(int width,int count,int index,int span,int *x,int *end)
{
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (cw<=0 || cw>15) cw=10;
    const int total=(width+1)*cw;
    int pitch=total/count;
    if ((total-pitch*count)&1) pitch--;
    const int start=(total-count*pitch)/2+pitch*index;
    const int stop=start+span*pitch-cw;
    *x=start/cw;
    *end=(stop+cw-1)/cw;
    return (start-*x*cw) | ((*end*cw-stop)<<4);
}

static inline tui_rect ls_key_slot(tui_rect r, int count, int index)
{
    int x,end;
    ls_key_bounds(r.w,count,index,1,&x,&end);
    r.x+=x;
    r.w=end-x;
    return r;
}

static inline int ls_key_split(int width,int count,int k)
{
    int x,end;
    return ls_key_bounds(width,count,k,1,&x,&end);
}

/* Edge cells can be shared by two adjacent hit boxes. Fit text to the
   painted pixels with half a character of clearance on either side. */
static inline int ls_key_capacity(tui_rect r, int split, int cw)
{
    return (r.w*cw-(split&15)-(split>>4))/cw-1;
}

static inline int ls_key_room(tui_rect r, int split)
{
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (cw<=0 || cw>15) cw=10;
    return ls_key_capacity(r,split,cw);
}

/* One logical face in the cell feed. Native panels draw the text shifted
   by half a cell when the spare space is odd. */
static inline void ls_key_paint_frame(tui_surface *sf, tui_rect r, const char *label,
                                    const char *value, uint8_t hue, bool lit,
                                    const char *kind, int split, bool thin)
{
    if (r.w<3 || r.h<3 || r.x<0 || r.y<0 || r.x+r.w>sf->w || r.y>=sf->h) return;
    const int visible = r.h < sf->h-r.y ? r.h : sf->h-r.y;
    const bool tray=!strcmp(kind,"tray") || !strcmp(kind,"sheet") ||
                    !strcmp(kind,"gain") || !strcmp(kind,"navigation");
    const int two = value && *value && (r.h>=4 || tray);
    if (!label) label="";
    int a=(int)strlen(label), b=two ? (int)strlen(value) : 0;
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (cw<=0 || cw>15) cw=10;
    const int left=split&15, right=split>>4, pixels=r.w*cw-left-right;
    const int capacity=ls_key_capacity(r,split,cw);
    if (capacity<1) return;
#ifdef LSSIM_AIR
    if (visible==r.h && (a>capacity || b>capacity)) {
        extern void ls_layout_overflow(const char *, const char *, const char *, int);
        ls_layout_overflow(kind,label,two ? value : "",capacity);
    }
#endif
    if (a>capacity) a=capacity;
    if (b>capacity) b=capacity;
    int dx=left+(pixels-a*cw)/2, dx2=left+(pixels-b*cw)/2;
    const int y=r.y+(r.h-1-two)/2+ls_key_down;
    /* Words that would stand under the lens go beside it, in the wider part
       of the key that takes them. */
    tui_rect lens;
    if (ls_tui_cutout(&lens) && y<lens.y+lens.h && y+two>=lens.y) {
        const int wide=a>b ? a : b, from=r.x+(a>b ? dx : dx2)/cw, end=lens.x+lens.w;
        const int lw=lens.x-r.x-1, rw=r.x+r.w-1-end;
        if (from<end && from+wide>lens.x && (lw>=wide || rw>=wide)) {
            const int at=rw>=lw ? end-r.x : 1, room=rw>=lw ? rw : lw;
            dx=(at+(room-a)/2)*cw;
            dx2=(at+(room-b)/2)*cw;
        }
    }
    const int x=r.x+dx/cw, x2=r.x+dx2/cw;
    const uint8_t attr=TUI_ATTR(hue,0);
    tui_fill(sf,r,' ',attr);
    tui_box(sf,r,NULL,attr);
    const bool square=ls_tui_is_square();
    if (!square && !strcmp(kind,"direct") && !two) {
        tui_hline(sf,r,r.x,r.y,r.w,'=',attr);
        tui_hline(sf,r,r.x,r.y+r.h-1,r.w,'=',attr);
    }
    tui_put_str(sf,tui_rect_make(x,y,a,1),x,y,label,attr);
    if (two) tui_put_str(sf,tui_rect_make(x2,y+1,b,1),x2,y+1,value,attr);
    for (int j=0; j<visible; j++) for (int i=0; i<r.w; i++) {
        tui_cell *cell=&sf->back[(r.y+j)*sf->w+r.x+i];
        const bool second=two && r.y+j==y+1;
        const int n=second ? b : a;
        unsigned face=TUI_FACE | (lit ? TUI_LIT : 0);
        if (!j) face|=TUI_TOP;
        if (j==r.h-1) face|=TUI_BOTTOM;
        /* A large-font, three-row sheet has text on the upper rule
           tiles. Mark both rules for the square pixel renderer. */
        if (r.h==3 && cw==15 && square && j!=1) face|=TUI_HALF_Y;
        if (!i) face|=TUI_LEFT;
        if (i==r.w-1) face|=TUI_RIGHT;
        /* A glyph uses both rule bits. Its background nibble carries
           the pixel offset, except in the first column where the frame
           needs that nibble and the next glyph shares the offset. */
        int offset=!i ? left : i==r.w-1 ? right : 0;
        if ((second || r.y+j==y) && r.x+i>=(second?x2:x) && r.x+i<(second?x2:x)+n) {
            face|=TUI_TEXT;
            if (second) face|=TUI_KEY_VALUE;
            if (i) offset=(second ? dx2 : dx)%cw;
            if ((r.h-1-two)%2) face|=TUI_HALF_Y;
        }
        cell->attr=TUI_ATTR(hue,offset);
        if ((face&TUI_TEXT)!=TUI_TEXT) {
            if (tray || thin) face|=TUI_KEY_VALUE; /* on a non-glyph cell, a continuous frame */
            /* A plain lit cell without it is the full block of - and +. */
            if (lit && !(face&(TUI_LEFT|TUI_RIGHT|TUI_TEXT))) face|=TUI_KEY_VALUE;
            if (square && (!j || j==r.h-1) && (face&(TUI_LEFT|TUI_RIGHT))) cell->ch='=';
        }
        cell->face=face;
    }
    (void)kind;
#ifdef LSSIM_AIR
    extern void ls_layout_split(const char *,tui_rect,int,int,int,int,int,int);
    if (visible==r.h) ls_layout_split(kind,r,x,y,a,x2,b,split);
#endif
}

static inline void ls_key_paint(tui_surface *sf, tui_rect r, const char *label,
                               const char *value, uint8_t hue, bool lit, const char *kind, int split)
{
    ls_key_paint_frame(sf,r,label,value,hue,lit,kind,split,false);
}

/* The second line of a name is the name too, so it takes the same ink. */
static inline void ls_key_one_ink(tui_surface *sf, tui_rect r)
{
    r=tui_rect_intersect(r,tui_surface_rect(sf));
    for (int y=r.y;y<r.y+r.h;y++) for (int x=r.x;x<r.x+r.w;x++) {
        tui_cell *cell=&sf->back[y*sf->w+x];
        if ((cell->face&TUI_TEXT)==TUI_TEXT) cell->face&=~TUI_KEY_VALUE;
    }
}

static inline void ls_key_face(tui_surface *sf, tui_rect r, const char *label,
                               const char *value, uint8_t hue, bool lit, const char *kind)
{
    ls_key_paint(sf,r,label,value,hue,lit,kind,0);
}
