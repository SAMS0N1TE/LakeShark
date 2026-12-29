#pragma once
#include "lakeshark_ui.h"

/* A full-width page strip. Draw it before the direct keys, which own
   lap_ui_key_hit. Desk keys move to a toolbar, so keep tabs in the window. */
static inline void lap_ui_tabs(int y, int h, const lap_btn_t *tabs, int n, int page, int colour)
{
    const int w = lap_cols();
    if (lap_ui_keys_rows(n)) {
        lap_ui_keys(0, y, w, h, tabs, n, page);
        return;
    }
    for (int i = 0; i < n; i++) {
        const int x = i*w/n, width = (i+1)*w/n-x;
#ifdef LAP_API_224
        if (h>=3) {
            lap_ui_face(x,y,width-1,h,1,0,tabs[i].label,tabs[i].value,colour,i==page);
            continue;
        }
#endif
        const int face = i == page ? LAP_ATTR(LAP_BLACK, colour) : LAP_ATTR(LAP_WHITE, LAP_BLACK);
        const char *t = tabs[i].label;
        int len = 0;
        while (t[len]) ++len;
        lap_box(x, y, width, h, NULL, LAP_ATTR(colour, LAP_BLACK));
        lap_fill(x+1, y+1, width-2, h-2, ' ', face);
        lap_put_str(x+(width-len)/2, y+h/2, t, face);
    }
}

/* Match the cell span occupied by a fractional-width lap_ui_face. */
static inline void lap_ui_span(int width, int count, int index, int *x, int *w)
{
    if (width<count || count<1 || count>LAP_KEYS_MAX || index<0 || index>=count) { *x=*w=0; return; }
    int cw, ch;
    lap_cell_px(&cw, &ch);
    if (cw<=0 || cw>15) cw=10;
    const int total=(width+1)*cw;
    int pitch=total/count;
    if ((total-pitch*count)&1) --pitch;
    const int left=(total-pitch*count)/2+index*pitch;
    *x=left/cw;
    *w=(left+pitch-1)/cw-*x;
}

static inline int lap_ui_tab_hit(int col, int width, int n)
{
    if (n < 1 || width < n || col < 0 || col >= width) return -1;
    if (!lap_ui_keys_rows(n)) return ((col+1)*n-1)/width;
    for (int i=0;i<n;++i) {
        int x,w;
        lap_ui_span(width,n,i,&x,&w);
        if (col>=x && col<x+w) return i;
    }
    return -1;
}
