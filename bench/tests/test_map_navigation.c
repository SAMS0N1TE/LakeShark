/* Production drag/wheel handlers, viewport projection and finger channels. */
#include "ls_test.h"

static int options_opened;
static void test_open_options(void) { options_opened++; }

/* Observe calls into the picker while keeping its menu and action graph out of
   this navigation fixture. The (void) declarations still name the real function. */
#define MAP_OPTIONS_ENTRY(entry, ...) entry
#define open_options(...) MAP_OPTIONS_ENTRY(__VA_OPT__(open_options,) test_open_options)(__VA_ARGS__)
#include "../../components/apps/tui/screens/ext/scr_map.c"
#undef open_options
#undef MAP_OPTIONS_ENTRY

#include "ls_touch.h"
extern void ls_touch_frame(const ls_touch_contact_t *,unsigned);
static int cell_w=10,cell_h=17;
enum { GRID_COLS = 160, GRID_ROWS = 60 };
static int picker_closed;
int ls_picker_body_top(void) { return panel_top()+1; }
void ls_picker_close(void) { picker_closed++; }
void ls_tui_geometry(int *cols,int *rows,int *cw,int *ch)
{
    if(cols)*cols=GRID_COLS;
    if(rows)*rows=GRID_ROWS;
    if(cw)*cw=cell_w;
    if(ch)*ch=cell_h;
}
int ls_tui_turned(int *w, int *h)
{
    if (w) *w = GRID_COLS * cell_w;
    if (h) *h = GRID_ROWS * cell_h;
    return 0;
}
void ls_tui_inset(int *ox, int *oy)
{
    if (ox) *ox = 0;
    if (oy) *oy = 0;
}
/* This fixture draws the app without a cached tray underlay. */
bool ls_tui_tray_freeze(tui_surface *sf, tui_rect area, const void *owner, bool moving)
{
    (void)sf; (void)area; (void)owner; (void)moving;
    return false;
}
void ls_tui_tray_save(void) {}
void ls_tui_tray_note(uint32_t draw_us) { (void)draw_us; }
static int glass_x,glass_y;
static bool glass_down;
__attribute__((externally_visible)) bool ls_touch_read(uint16_t *x,uint16_t *y,bool *pressed)
{ *x=glass_x;*y=glass_y;*pressed=glass_down;return true; }
__attribute__((externally_visible)) bool ls_tui_pixel_to_cell(int x,int y,int *col,int *row)
{ if(col)*col=x/cell_w;if(row)*row=y/cell_h;return x>=0 && y>=0; }
__attribute__((externally_visible)) bool ls_tui_pixel_to_grid(int x,int y,int *gx,int *gy)
{ if(gx)*gx=x;if(gy)*gy=y;return true; }

static void finger(bool window,int x,int y,bool down)
{
    if(window) ls_tui_touch_client(x/cell_w,y/cell_h,x,y,down);
    else {
        glass_x=x;glass_y=y;glass_down=down;
        ls_tui_touch_poll(NULL);
    }
}
static void prepare(int view,int width,int height)
{
    ls_tui_touch_client_clear();
    ls_tui_touch_remote(0,0,0,0,false);
    glass_down=false;ls_tui_touch_poll(NULL);
    drag_reset();s_view=(map_view_t)view;
    s_map_cells=(tui_rect){3,5,width,height};
    s_pw=width*sub_x();s_ph=height*sub_y();
    ls_map_external_view(s_pw,s_ph);
    ls_map_set_tile_px(cartocore_view()?256:256*sub_x()/cell_w);
    ls_map_zoom_by(14-ls_map_zoom());ls_map_center(28.5400,-81.3800);
}
static void check_pointer(double lat,double lon,int x,int y)
{
    double fx,fy;
    LS_CHECK(frame_px(lat,lon,s_pw,s_ph,&fx,&fy));
    LS_NEAR((x/(double)cell_w-s_map_cells.x)*sub_x(),fx,1e-7);
    LS_NEAR((y/(double)cell_h-s_map_cells.y)*sub_y(),fy,1e-7);
}
LS_CASE(every_view_follows_grid_pixels_on_glass_and_in_a_window)
{
    const int geometry[][2]={{10,17},{8,14},{12,24}};
    for(int g=0;g<3;g++) for(int window=0;window<2;window++)
    for(int view=0;view<MAP_VIEW__COUNT;view++) {
        cell_w=geometry[g][0];cell_h=geometry[g][1];
        prepare(view,window?115:52,window?20:56);
        const int x0=43*cell_w+3,y0=15*cell_h+2;
        double lat,lon;
        frame_ll((x0/(double)cell_w-s_map_cells.x)*sub_x(),
                 (y0/(double)cell_h-s_map_cells.y)*sub_y(),s_pw,s_ph,&lat,&lon);
        finger(window,x0,y0,true);drag_pan();LS_CHECK(!s_dragging);
        int x=x0-20*cell_w,y=y0-6*cell_h;
        finger(window,x,y,true);drag_pan();LS_CHECK(s_dragging);
        check_pointer(lat,lon,x,y);
        /* Sub-cell steps and a stationary redraw must not lose or add motion. */
        for(int i=0;i<25;i++) {
            x++;y+=2;finger(window,x,y,true);drag_pan();check_pointer(lat,lon,x,y);
            drag_pan();check_pointer(lat,lon,x,y);
        }
        finger(window,x,y,false);drag_pan();LS_CHECK(!s_dragging);
    }
}
LS_CASE(two_contacts_anchor_the_real_frame_and_one_remaining_finger_cannot_coast)
{
    cell_w=10;cell_h=17;
    for(int i=0;i<2;i++) {
        prepare(i?MAP_VIEW_CC_PICTURE:MAP_VIEW_FIELD,52,56);
        ls_touch_contact_t p[2]={{1,130,300},{2,330,300}};
        double lat,lon;
        frame_ll(20*sub_x(),(300.0/17-5)*sub_y(),s_pw,s_ph,&lat,&lon);
        ls_touch_frame(p,2);drag_pan();LS_CHECK(pinching);
        check_pointer(lat,lon,230,300);
        p[0].x=105;p[1].x=355;
        ls_touch_frame(p,2);drag_pan();
        LS_NEAR(pinch_scale,1.25,.0001);check_pointer(lat,lon,230,300);
        p[0].x=45;p[1].x=445;p[1].y=p[0].y=340;
        ls_touch_frame(p,2);drag_pan();
        LS_EQ_INT(ls_map_zoom(),15);check_pointer(lat,lon,245,340);
        p[0].x=175;ls_touch_frame(p,1);drag_pan();
        check_pointer(lat,lon,245,340);
        ls_touch_frame(p,0);drag_pan();LS_CHECK(!pinching);
        for(int n=0;n<20;n++) { drag_pan();check_pointer(lat,lon,245,340); }
    }
}

LS_CASE(cartocore_pan_uses_its_own_scale_even_before_the_next_draw)
{
    cell_w=10;cell_h=17;
    for(int view=MAP_VIEW_CC_SMOOTH;view<MAP_VIEW__COUNT;view++) {
        prepare(view,115,20);
        double lat,lon;frame_ll(40,30,s_pw,s_ph,&lat,&lon);
        ls_map_set_tile_px(76); /* Previous libcarto preview / view. */
        pan(7.25,-3.75);
        double x,y;LS_CHECK(frame_px(lat,lon,s_pw,s_ph,&x,&y));
        LS_NEAR(32.75,x,1e-7);LS_NEAR(33.75,y,1e-7);
    }
}
LS_CASE(wheel_direction_and_pointer_anchor_work_for_every_view)
{
    cell_w=10;cell_h=17;
    LS_CHECK(ls_scr_map.wheel);
    for(int view=0;view<MAP_VIEW__COUNT;view++) {
        prepare(view,115,20);
        int c=29,r=12;double lat,lon;
        frame_ll((c-s_map_cells.x+0.5)*sub_x(),(r-s_map_cells.y+0.5)*sub_y(),s_pw,s_ph,&lat,&lon);
        ls_tui_pointer_set(c,r);
        LS_CHECK(wheel_zoom(LS_TK_WHEEL_UP));LS_EQ_INT(15,ls_map_zoom());
        /* Check the exact cell centre for odd cell heights as well. */
        double x,y;frame_px(lat,lon,s_pw,s_ph,&x,&y);
        LS_NEAR((c-s_map_cells.x+0.5)*sub_x(),x,1e-7);
        LS_NEAR((r-s_map_cells.y+0.5)*sub_y(),y,1e-7);
        LS_CHECK(wheel_zoom(LS_TK_WHEEL_DOWN));LS_EQ_INT(14,ls_map_zoom());
        double clat,clon;ls_map_get_center(&clat,&clon);
        LS_NEAR(28.5400,clat,1e-9);LS_NEAR(-81.3800,clon,1e-9);
        ls_tui_pointer_set(-1,-1);
        LS_CHECK(wheel_zoom(LS_TK_WHEEL_UP));
        double a,b;ls_map_get_center(&a,&b);LS_NEAR(clat,a,1e-12);LS_NEAR(clon,b,1e-12);
        LS_CHECK(!wheel_zoom(LS_TK_UP));LS_CHECK(!wheel_zoom(LS_TK_CHAR));
        ls_tui_pointer_set(c,r);ls_map_zoom_by(100);
        ls_map_get_center(&a,&b);LS_CHECK(wheel_zoom(LS_TK_WHEEL_UP));
        ls_map_get_center(&clat,&clon);LS_NEAR(a,clat,1e-12);LS_NEAR(b,clon,1e-12);
    }
    ls_tui_pointer_set(-1,-1);
}

/* Zoomed out MAP is the outlines alone, every frame, whatever the card holds;
   z8 hands it back to the card. ONLINE tiles and a forced view keep drawing. */
LS_CASE(zoomed_out_is_the_outline_view_and_z8_the_card)
{
    cell_w=10;cell_h=17;
    const map_source_t was_source=s_source;const int was_force=s_force_view;
    s_force_view=-1;s_source=SRC_AUTO;
    for(int view=0;view<MAP_VIEW__COUNT;view++) {
        prepare(view,115,20);
        for(int z=0;z<=14;z++) {
            ls_map_zoom_by(z-ls_map_zoom());LS_EQ_INT(z,ls_map_zoom());
            LS_CHECK(outline_zoom()==(z<MAP_DETAIL_Z));
        }
    }
    s_source=SRC_LOCAL;ls_map_zoom_by(3-ls_map_zoom());LS_CHECK(outline_zoom());
    s_source=SRC_ONLINE;LS_CHECK(!outline_zoom());
    s_source=SRC_AUTO;s_force_view=MAP_VIEW_FIELD;LS_CHECK(!outline_zoom());
    s_source=was_source;s_force_view=was_force;
}

LS_CASE(release_applies_the_last_pixels_once_even_between_frames)
{
    cell_w=10;cell_h=17;
    for(int window=0;window<2;window++) for(int view=0;view<MAP_VIEW__COUNT;view++)
    for(int drawn=0;drawn<2;drawn++) {
        prepare(view,115,20);
        int x0=433,y0=257;double lat,lon;
        frame_ll((x0/10.0-s_map_cells.x)*sub_x(),(y0/17.0-s_map_cells.y)*sub_y(),s_pw,s_ph,&lat,&lon);
        finger(window,x0,y0,true);
        if(drawn) {
            finger(window,x0-40,y0-34,true);drag_pan();
            check_pointer(lat,lon,x0-40,y0-34);
        }
        /* Glass reports its last pressed sample on release, as the driver does. */
        finger(window,x0-203,y0-105,true);
        finger(window,x0-203,y0-105,false);drag_pan();
        check_pointer(lat,lon,x0-203,y0-105);
        drag_pan();check_pointer(lat,lon,x0-203,y0-105);
    }
}

LS_CASE(handle_tracks_partial_pulls_and_release_between_frames)
{
    cell_w=10;cell_h=17;
    prepare(MAP_VIEW_FIELD,52,65);
    panel.enabled=true;
    ls_tui_touch_tray(true);
    panel.area=(tui_rect){0,1,52,69};
    panel.height=21;
    const int bottom=69*cell_h, top=bottom-panel.height*cell_h;
    for(int step=1;step<=24;step*=2) {
        panel_set(false);
        finger(false,240,bottom,true);drag_pan();
        for(int i=step;i<21;i+=step) {
            finger(false,240,bottom-i*cell_h,true);drag_pan();
            if(i>1) LS_EQ_INT(panel.depth,i);
        }
        finger(false,240,top,true);
        finger(false,240,top,false);drag_pan();
        LS_CHECK(panel.open && !panel.moving && !s_dragging);
        finger(false,240,top,true);drag_pan();
        for(int i=step;i<21;i+=step) {
            finger(false,240,top+i*cell_h,true);drag_pan();
            if(i>1) LS_EQ_INT(panel.depth,21-i);
        }
        finger(false,240,bottom,true);
        finger(false,240,bottom,false);drag_pan();
        LS_CHECK(!panel.open && !panel.moving && !s_dragging);
    }
    for(int i=0;i<=11;i++) {
        panel_set(false);
        finger(false,240,bottom,true);
        finger(false,240,bottom-i*cell_h,true);
        finger(false,240,bottom-i*cell_h,false);drag_pan();
        LS_EQ_INT(panel.open,i>=6);
    }

    /* A sideways pull advances the tray page, then reaches the picker. */
    panel.grid.cols=4;
    panel.grid.rows=2;
    panel.page=0;
    options_opened=0;
    for(int i=0;i<2;i++) {
        finger(false,240,top,true);drag_pan();
        finger(false,180,top,true);drag_pan();
        finger(false,180,top,false);drag_pan();
        LS_EQ_INT(1,panel.page);
        LS_EQ_INT(i,options_opened);
        LS_CHECK(panel.open && !panel.turning && !s_dragging);
    }

    /* An active picker owns its own pull. MAP must leave its tray and centre alone. */
    panel.list=true;
    finger(false,240,top,true);
    finger(false,240,bottom,true);
    finger(false,240,bottom,false);drag_pan();
    LS_EQ_INT(0,picker_closed);
    LS_CHECK(panel.open && panel.list && !panel.moving && !s_dragging);
    double lat,lon;ls_map_get_center(&lat,&lon);
    LS_NEAR(lat,28.54,1e-7);LS_NEAR(lon,-81.38,1e-7);
    memset(&panel,0,sizeof panel);
    ls_tui_touch_tray(false);
}
