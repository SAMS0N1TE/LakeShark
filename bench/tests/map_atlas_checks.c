/* Exercise the same compositor and renderer as lssim, with no font or
 * display quantization between the raster and the assertions. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include "carto/style.h"
#include "carto/raster.h"
#include <stdio.h>
#include <string.h>
#include "cartocore/core.h"
#include "ls_map_ink.h"

static tui_cell back[LS_INK_COLS*LS_INK_ROWS];

static void wide(int w, int h)
{
    tui_surface sf = {.w=w,.h=h,.back=back};
    memset(back,0,sizeof(back));
    assert(ls_ink_begin_braille(tui_rect_make(3,7,w,h)));
    ls_ink_line(-1,4*h-1,2*w,4*h-1,5,3,0);
    ls_ink_line(2*w-1,-1,2*w-1,4*h,5,3,0);
    ls_ink_flush_cache(&sf);
    for(int x=0;x<w;x++) {
        assert((back[w*(h-1)+x].ch&192)==192);
        assert(ls_ink_reserved(x,x,h-1));
    }
    for(int y=0;y<h;y++) assert((back[w*y+w-1].ch&184)==184);
    assert(!ls_ink_reserved(0,w-2,h-2));
    assert(ls_ink_begin(tui_rect_make(0,0,w,h)));
    assert(!ls_ink_reserved(0,w-1,h-1));
    ls_ink_line(0,0,2*w-1,3*h-1,7,3,0);
    for(int x=0;x<w;x++) {
        int y=(int)((long long)x*2*(3*h-1)/(2*w-1))/3;
        assert(ls_ink_cell_used(x,y) || ls_ink_cell_used(x,y+1));
    }
}

static void priority(void)
{
    const int w=384,h=112;
    tui_surface sf = {.w=w,.h=h,.back=back};
    for(int reverse=0;reverse<2;reverse++) {
        assert(ls_ink_begin_braille(tui_rect_make(0,0,w,h)));
        ls_ink_protect_symbols();
        for(int y=0;y<h;y++) {
            if(!reverse) ls_ink_line(0,4*y,2*w-1,4*y,3,1,0);
            for(int x=1;x<w;x+=2) ls_ink_dot(2*x+1,4*y+3,12,6);
            if(reverse) ls_ink_line(0,4*y,2*w-1,4*y,3,1,0);
        }
        ls_ink_flush_cache(&sf);
        for(int y=0;y<h;y++) for(int x=1;x<w;x+=2) {
            assert(ls_ink_reserved(x-1,x,y) && !ls_ink_reserved(x-1,x-1,y));
            assert(ls_ink_cell_prio(x,y)==6);
            assert(back[w*y+x].attr==12 && back[w*y+x].ch==0x2880);
        }
    }
    ls_ink_reserve(-2,20,0);
    assert(ls_ink_reserved(0,0,0));
    assert(ls_ink_begin(tui_rect_make(0,0,w,h)));
    ls_ink_pulse(true);
    ls_ink_dot(0,0,7,2);
    ls_ink_pulse(false);
    assert(!ls_ink_cell_used(0,0) && !ls_ink_reserved(0,0,0));
}

static void roads(cc_planes *p,int x,int y,int i)
{
    /* Adjacent tile origins on either side of a wrap. Rasterize the same
       world segment independently into each local half-open rectangle. */
    cc_point a={-97-x,((i*37)%617)-83-y}, b={870-x,((i*19)%647)-101-y};
    if(i&2) { a.x+=450; b.x-=510; a.y-=480; b.y+=480; }
    cc_line(p,i&1?b:a,i&1?a:b,3,4);
}

extern void ls_map_audit_span(double,double,double,int,double *,double *,double *);
extern void ls_map_audit_field(const uint16_t *,uint16_t *,int,int);

static void field_edges(void)
{
    enum { W=384*3,H=17 };
    static uint16_t src[W*H], out[W*H];
    carto_style st;
    carto_style_default(&st);
    /* Repeat every 32 pixels. The 478-pixel strip width moves the seams
       across that period. Compare with interior, unsplit samples. */
    for(int y=0;y<H;y++) for(int x=0;x<W;x++) {
        int k=(x+y)%32;
        src[y*W+x]=carto_rgb565(y==8?st.road_color:k<9?st.water:
                                 k<19?st.park:k<27?st.boundary:st.bg);
    }
    ls_map_audit_field(src,out,W,H);
    for(int y=0;y<H;y++) for(int x=1;x<W-1;x++)
        assert(out[y*W+x]==out[y*W+32+x%32]);
}

static void seams(void)
{
    field_edges();
    for(int i=-1;i<=1;i++) {
        double a,b,world;
        ls_map_audit_span(180*i,179.99,-179.99,768,&a,&b,&world);
        assert(fabs(b-a-world*.02/360)<1);
        if(i) assert(fabs((a+b)*.5-384)<1);
        else assert((a<0 && b<0) || (a>=768 && b>=768));
    }
    static unsigned char buf[2*1024*1024];
    cc_arena ar;
    cc_planes full,part;
    cc_arena_init(&ar,buf,sizeof(buf));
    assert(cc_planes_init(&full,&ar,384,112));
    full.native_unclipped_lines=1;
    size_t mark=ar.used;
    for(int i=0;i<96;i++) {
        cc_planes_clear(&full);
        roads(&full,0,0,i);
        for(int y=0;y<112;y+=100) for(int x=0;x<384;x+=160) {
            int w=x==320?64:160,h=y?12:100;
            ar.used=mark;
            assert(cc_planes_init(&part,&ar,w,h));
            roads(&part,2*x,4*y,i);
            for(int j=0;j<h;j++)
                assert(!memcmp(part.dots+j*w,full.dots+(y+j)*384+x,w));
        }
    }
    /* Dense crossing road replays must stay within their original arena. */
    for(int z=8;z<=12;z+=4) {
        full.zoom=z;
        full.native_unclipped_lines=0;
        for(int i=0;i<16000;i++) roads(&full,0,0,i);
        assert(!ar.fails);
        printf("z%d 16000 segments, full planes %zu bytes, peak with strip %zu\n",z,mark,ar.peak);
    }
}

int lssim_atlas_checks(const char *which)
{
    if(!strcmp(which,"priority")) priority();
    else if(!strcmp(which,"seams")) seams();
    else if(!strcmp(which,"wide")) {
        const int widths[]={159,160,161,320,321,384}, heights[]={99,100,101,112};
        for(int i=0;i<6;i++) for(int j=0;j<4;j++) wide(widths[i],heights[j]);
    } else return 1;
    printf("atlas %s passed\n",which);
    return 0;
}
