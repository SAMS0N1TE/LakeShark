#pragma once

#include "ls_key_face.h"
#include "ls_pull.h"
#include <stdio.h>

/* All dimensions in cells. The painter puts the frame half a cell inside
   the top and bottom tiles, leaving a full cell between adjacent frames. */
typedef struct {
    int cols, rows, key, head;
} ls_tray_grid_t;

static inline int ls_tray_columns(int width)
{
    if (ls_tui_is_square() || !ls_tui_is_wide()) return 4;
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (width*cw<540) return 4;
    return width*cw >= 870 ? 8 : 6;
}

static inline ls_tray_grid_t ls_tray_grid(int width, int limit)
{
    const bool square=ls_tui_is_square();
    int ch;
    ls_tui_geometry(NULL,NULL,NULL,&ch);
    if (ch<=0) ch=17;
    const int min=square?48:44;
    ls_tray_grid_t g={
        .cols=ls_tray_columns(width),
        .key=1+(min-2+ch)/ch,
        .head=2
    };
    if (g.key<3) g.key=3;
    if (limit-g.key<g.head) g.head=limit-g.key;
    if (g.head<1) g.head=1;
    g.rows=(limit-g.head)/g.key;
    if (g.rows<1) g.rows=1;
    if (g.rows>(square?3:4)) g.rows=square?3:4;
    return g;
}

static inline int ls_tray_height(ls_tray_grid_t g)
{
    return g.head+g.rows*g.key;
}

static inline int ls_tray_gap(int cw, int cols)
{
    /* With an odd pixel width the grid starts half a pixel to the left
       of centre. An even gap lets both outside margins match exactly. */
    return cw<8 ? 8 : cw-((cols*cw)&1);
}

static inline tui_rect ls_tray_slot(tui_rect pane, ls_tray_grid_t g, int slot, int span, int *split)
{
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    if (cw<=0 || cw>15) cw=10;
    const int gap=ls_tray_gap(cw,pane.w), total=pane.w*cw+gap;
    const int pitch=total/g.cols;
    const int left=(total-pitch*g.cols+1)/2+pitch*(slot%g.cols), right=left+span*pitch-gap;
    const int x=left/cw, end=(right+cw-1)/cw;
    *split=(left-x*cw) | ((end*cw-right)<<4);
    return tui_rect_make(pane.x+x,pane.y+g.head+slot/g.cols*g.key,end-x,g.key);
}

/* The - and + of a level: full blocks, no frame and no black behind the sign. */
static inline void ls_tray_end(tui_surface *sf,tui_rect block,uint8_t hue,char glyph,int cw)
{
    const int middle=(block.w-1)/2, line=block.y+(block.h-1)/2;
    const tui_rect visible=tui_rect_intersect(block,tui_surface_rect(sf));
    for (int y=visible.y;y<visible.y+visible.h;y++) {
        for (int x=visible.x;x<visible.x+visible.w;x++) {
            const bool text=y==line && x==block.x+middle;
            const uint8_t offset=text && !(block.w&1) ? cw/2 : 0;
            sf->back[y*sf->w+x]=(tui_cell){
                text?glyph:' ',TUI_ATTR(hue,offset),
                TUI_FACE|TUI_LIT|(text?TUI_TEXT|(block.h&1?0:TUI_HALF_Y):0)
            };
        }
    }
}

static inline bool ls_tray_face_hit(tui_rect r,int split,int x,int y,int cw,int ch)
{
    if (r.w<=0 || r.h<=0) return false;
    const int top=r.y*ch+ch/2-3;
    const int bottom=(r.y+r.h-1)*ch+ch/2+3;
    return x>=r.x*cw+(split&15) && x<(r.x+r.w)*cw-(split>>4) &&
           y>=top && y<=bottom;
}

static inline void ls_tray_heading(tui_surface *sf, tui_rect pane, int head,
                                   const char *title, int page, int pages)
{
    char count[16]="";
    if (pages>1) snprintf(count,sizeof(count),"%d/%d",page+1,pages);
    const int y=pane.y+head-1, n=(int)strlen(count);
    const tui_rect label=tui_rect_make(pane.x+1,y,pane.w-n-3,1);
    tui_put_str(sf,label,label.x,y,title, TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    if (n) tui_put_str(sf,pane,pane.x+pane.w-1-n,y,count,TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
}

static inline int ls_tray_end_cells(int cw)
{
    return (40+cw-1)/cw;
}

#ifdef LSSIM_AIR
/* Capture both sides of the fitter. The geometry trace alone sees only
   strings that have already been shortened to the width of the key. */
static inline void ls_tray_value(const char *label, const char *source, const char *shown, int room)
{
    if (getenv("LSSIM_LAYOUT"))
        printf("layout-value %d\t%s\t%s\t%s\n",room,label,source?source:"",shown?shown:"");
}

static inline void ls_tray_trace(tui_rect pane, ls_tray_grid_t grid, int page, int pages)
{
    if (!getenv("LSSIM_LAYOUT")) return;
    int cw, ch, ox, oy, split;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    ls_tui_inset(&ox,&oy);
    const tui_rect key=ls_tray_slot(pane,grid,0,1,&split);
    printf("layout-tray %d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",ox+key.x*cw+(split&15),
           oy+pane.y*ch,key.w*cw-(split&15)-(split>>4),grid.key*ch,ls_tray_gap(cw,pane.w),grid.head*ch,
           pane.h*ch,grid.cols,grid.rows,page,pages);
}
#else
static inline void ls_tray_trace(tui_rect pane, ls_tray_grid_t grid, int page, int pages)
{
    (void)pane; (void)grid; (void)page; (void)pages;
}
#endif
