/* Production game, deterministic clock/input/card, real lap3d renderer. */
#include <assert.h>
#include "../../app-sdk/apps/pinball/pinball.c"

static uint32_t clock_now=1000;
static int cols=52,rows=70;
static lap_touch_t finger;
static char card[128],legacy[64];
static bool writing,fail_write;
static char log_card[4200];
static int log_at,log_len;
static lap_aircraft_t sky[4];
static int sky_n;
static lap_mesh_self_t mesh;
static lap_mesh_node_t near[5];
static int near_n;
static bool immersive,exit_requested;
int lap_cols(void) { return cols; }
int lap_rows(void) { return rows; }
bool lap_value_text(const char *path, char *out, size_t cap)
{
    (void)path; (void)out; (void)cap;
    return false;
}
void lap_ui_face(int x, int y, int w, int h, int count, int index, const char *name,
                 const char *value, uint8_t hue, bool active)
{
    (void)value; (void)hue; (void)active;
    assert(name && *name && index >= 0 && index < count);
    assert(x >= 0 && x + w <= cols && y >= 0 && y + h <= rows);
    assert(w >= count * 3 && h >= 3);
}
uint32_t lap_millis(void) { return clock_now; }
uint32_t lap_random(void) { static uint32_t r=42; r=r*1664525u+1013904223u; return r; }
void lap_clear(uint8_t a) { (void)a; }
void lap_put_str(int x,int y,const char *s,uint8_t a) { (void)x;(void)y;(void)s;(void)a; }
void lap_fullscreen(bool b) { (void)b; }
void lap_immersive(bool b) { immersive=b; }
void lap_exit(void) { exit_requested=true; }
void lap_image(int x,int y,int w,int h,const uint16_t *p,int pw,int ph,uint32_t serial) {
    (void)x;(void)y;(void)serial;assert(w==cols && h==rows && p && pw==cols*2 && ph==rows*3);
}
void lap_hold_rotation(bool b) { (void)b; }
void lap_keep_awake(bool b) { (void)b; }
bool lap_touch(lap_touch_t *t) { *t=finger; return finger.down; }
bool lap_motion(lap_motion_t *m) { (void)m;return false; }
bool lap_tone(int h,int ms,int v,int w) { (void)h;(void)ms;(void)v;(void)w;return true; }
void lap_tone_stop(void) {}
bool lap_haptic(int n) { (void)n;return true; }
bool lap_vibrate(int m,int s) { (void)m;(void)s;return true; }
int lap_aircraft(lap_aircraft_t *o,int max) { int n=sky_n<max?sky_n:max;memcpy(o,sky,(size_t)n*sizeof(*o));return n; }
bool lap_mesh_self(lap_mesh_self_t *o) { *o=mesh;return true; }
int lap_mesh_nodes(lap_mesh_node_t *o,int max) { int n=near_n<max?near_n:max;memcpy(o,near,(size_t)n*sizeof(*o));return n; }
void lap_time(lap_time_t *t) { *t=(lap_time_t){.year=2026,.month=6,.day=14,.hour=9,.minute=5,.synced=true}; }
void lap_dots(int x,int y,int w,int h,const uint8_t *d);
int lap_file_open(const char *n,const char *mode) {
    if(!strcmp(n,"caught.txt")) { log_at=0;if(mode[0]=='w')log_len=0;return mode[0]=='w'||log_len?3:-1; }
    writing=mode[0]=='w';
    if(!strcmp(n,"machines.txt")) return writing || card[0] ? 1:-1;
    return legacy[0]?2:-1;
}
int lap_file_read(int fd,void *b,size_t n) {
    if(fd==3) { int k=log_len-log_at;if(k>(int)n)k=(int)n;memcpy(b,log_card+log_at,(size_t)k);log_at+=k;return k; }
    const char *s=fd==1?card:legacy;size_t k=strlen(s);if(k>n)k=n;memcpy(b,s,k);return (int)k;
}
int lap_file_write(int fd,const void *b,size_t n) {
    if(fd==3) { assert(log_len+(int)n<(int)sizeof(log_card));memcpy(log_card+log_len,b,n);log_len+=(int)n;return (int)n; }
    assert(fd==1 && writing && n<sizeof(card));
    if(fail_write)return -1;
    memcpy(card,b,n);card[n]=0;return (int)n;
}
void lap_file_close(int fd) { (void)fd; }

static void tick(void) { clock_now+=40;draw(); }
static void expect_frame(void) {
    tick();
    if(camera_mode==2) {
        assert(bg_2d && !bg_2d_dirty);
        assert(X(LANE_U)>0 && X(LANE_U)<cv.w);
        const v2 at=in_lane?(v2){LANE_U,LANE_V}:ball;    /* the ball is always in the window */
        if(at.y<TH-4) assert(Y(at.y)>=hud_h && Y(at.y)<cv.h-board_rows*3);
        return;
    }
    l3_stats_t stats;l3_stats(scene,&stats);
    assert(stats.dropped==0 && stats.shapes>50);
    float x,y;
    assert(l3_project(scene,table_at(LANE_U,LANE_V,3),&x,&y));
    assert(x>0 && x<cv.w && y>hud_h && y<cv.h);
    if(cols==52 && rows==70 && camera_mode==0) {
        float top,bottom;
        assert(l3_project(scene,table_at(50,-3.5f,94),NULL,&top));
        assert(l3_project(scene,table_at(50,186,0),NULL,&bottom));
        assert(bottom-top>cv.h*.78f);
    }
    if(broad) {                       /* no small table in the middle of a wide glass */
        float l,r;
        assert(l3_project(scene,table_at(-2,186,0),&l,NULL) && l3_project(scene,table_at(102,186,0),&r,NULL));
        const float room=cv.h-hud_h-board_rows*3;        /* what the score leaves */
        if(r-l<room*(camera_mode?.6f:.9f)) { printf("%dx%d view %d: %.0f dots wide in %.0f\n",cols,rows,camera_mode,(double)(r-l),(double)room);fflush(stdout); }
        assert(r-l>=room*(camera_mode?.6f:.9f));
    }
}
static void records_and_migration(void) {
    strcpy(legacy,"100 200 300 1\n"); card[0]=0;
    machine=REEF;level=NORMAL;load_best();
    assert(records[REEF][NORMAL]==200 && records[ION][NORMAL]==0);
    records[ION][ARCADE]=400;machine=ION;level=ARCADE;camera_mode=2;save_best();
    memset(records,0,sizeof(records));machine=REEF;load_best();
    assert(machine==ION && level==ARCADE && camera_mode==2 && records[ION][ARCADE]==400 && records[REEF][NORMAL]==200);
    fail_write=true;save_best();assert(dirty_best);fail_write=false;save_best();assert(!dirty_best);
    card[0]=0;strcpy(legacy,"9876");load_best();assert(records[REEF][ARCADE]==9876);
    strcpy(card,"broken");load_best();assert(records[REEF][ARCADE]==9876);
    puts("PASS records: both machines, migration, write retry, malformed save");
}
static void tap_key(int id) {
    for(int i=0;i<nbtn;i++) if(btn[i].id==id) {
        assert(btn[i].h>=9 && btn[i].w>=14 && btn[i].x>=0 && btn[i].x+btn[i].w<=cv.w && btn[i].y+btn[i].h<=cv.h);
        menu_tap(btn[i].x+btn[i].w/2,btn[i].y+btn[i].h/2);return;
    }
    printf("no key %d\n",id);assert(0);
}
/* Every page by touch alone, on every shape. */
static void pages(void) {
    const int dimensions[][2]={{52,70},{118,31},{45,28}};
    card[0]=legacy[0]=0;
    for(int d=0;d<3;d++) {
        cols=dimensions[d][0];rows=dimensions[d][1];enter();
        #define NEXT() do { clock_now+=500;tick(); } while(0)
        NEXT();tap_key(B_CAUGHT);assert(state==ST_CAUGHT);NEXT();tap_key(B_BACK);assert(state==ST_TITLE);
        NEXT();tap_key(B_OPTIONS);assert(state==ST_OPTIONS);NEXT();tap_key(B_VIEW+2);assert(camera_mode==2);
        NEXT();tap_key(B_VIEW);assert(camera_mode==0);NEXT();tap_key(B_BACK);
        NEXT();tap_key(B_LEVEL+CHILL);assert(level==CHILL);NEXT();tap_key(B_LEVEL+NORMAL);
        NEXT();tap_key(B_PLAY);assert(state==ST_PLAY);
        ball_no=BALLS;in_lane=false;state=ST_DRAIN;state_ms=clock_now;clock_now+=1600;tick();assert(state==ST_OVER);
        clock_now+=900;tick();tap_key(B_PLAY);assert(state==ST_PLAY && ball_no==1);
        leave();
    }
    puts("PASS pages: catches, options, pace, play and play again by touch on three shapes");
}
/* The lamps carry what is heard, and nothing when nothing is. */
static void lamps(void) {
    cols=52;rows=70;machine=REEF;level=NORMAL;log_len=0;sky_n=near_n=0;memset(&mesh,0,sizeof(mesh));
    enter();tick();start();
    for(int i=0;i<3;i++) assert(!air[i].on);
    for(int i=0;i<4;i++) assert(!node[i].on);
    assert(hit_air(0,clock_now)==500 && ncaught==0);
    sky_n=3;
    sky[0]=(lap_aircraft_t){.icao=0xA1,.callsign="TST1    ",.has_alt=true,.alt_ft=34000,.age_ms=500};
    sky[1]=(lap_aircraft_t){.icao=0xA2,.has_alt=true,.alt_ft=900,.age_ms=500};
    sky[2]=(lap_aircraft_t){.icao=0xA3,.callsign="OLD",.age_ms=90000};
    mesh=(lap_mesh_self_t){.running=true,.rx_packets=7,.last_rssi=-97};
    near_n=2;
    strcpy(near[0].id,"aa");strcpy(near[0].name,"FAINT");near[0].rssi=-110;near[0].heard_s=5;
    strcpy(near[1].id,"bb");strcpy(near[1].name,"LONG AGO");near[1].rssi=-60;near[1].heard_s=4000;
    clock_now+=1100;tick();
    assert(air_n==2 && air[0].on && !strcmp(air[0].name,"TST1") && air[0].value==3400);
    assert(air[1].on && !strcmp(air[1].name,"0000A2") && air[1].value==500 && !air[2].on);
    assert(node_n==1 && node[0].on && node[0].value==1300 && !node[1].on);
    /* its target: worth the height, caught once however often it falls */
    const seg_t drop={8,66,8,74,K_DROP,0};
    int before=score;in_lane=false;ball=(v2){10,70};vel=(v2){-200,0};hit_seg(&drop,clock_now);
    assert(score-before==3400 && !drop_up[0] && ncaught==1 && caught[0].val==34000 && game_air==1 && caught[0].day==20260614);
    drop_up[0]=true;hit_air(0,clock_now);assert(ncaught==1 && caught_total==1 && game_air==1);
    /* the aircraft leaves: the standing target takes no name of its own */
    sky_n=0;clock_now+=1100;live(clock_now,true);assert(!air[0].on && !air[1].on);
    /* a packet in play lights the ball save, the first count does not */
    save_until=0;mesh.rx_packets=8;live(clock_now,true);assert(save_until==clock_now+8000 && strstr(news,"-97 dBm"));
    save_until=0;live(clock_now,true);assert(!save_until);
    mesh.running=false;live(clock_now,true);assert(!node[0].on);
    mesh.running=true;mesh.rx_packets=50;live(clock_now,true);assert(!save_until);
    /* kept on the card, and a full list drops the oldest */
    hit_node(0,clock_now);catch_it('M',5,"A NAME WITH",-88);
    leave();assert(log_len>0);
    memset(caught,0,sizeof(caught));enter();
    if(ncaught!=3) printf("caught %d of %d\n",ncaught,caught_total);
    assert(ncaught==3 && caught_total==3 && !strcmp(caught[1].name,"FAINT") && !strcmp(caught[2].name,"A NAME WITH") && caught[2].val==-88 && caught[2].hm==905);
    for(int i=0;i<60;i++) catch_it('A',1000u+(uint32_t)i,"N0",i*100);
    assert(ncaught==CAUGHT && caught_total==63 && caught[CAUGHT-1].val==5900 && caught[0].val==1200);
    leave();strcpy(log_card,"7\nrubbish\nA 1\n");log_len=(int)strlen(log_card);enter();assert(ncaught==0 && caught_total==7);
    leave();log_len=0;memset(&mesh,0,sizeof(mesh));near_n=0;
    puts("PASS lamps: aircraft by height, nodes by strength, packets save the ball, dark without a source, catches kept");
}
static void controls_and_scoring(void) {
    card[0]=legacy[0]=0;machine=REEF;level=NORMAL;camera_mode=0;enter();expect_frame();assert(immersive);
    key(LAP_KEY_CHAR,'2');assert(machine==ION && bumper_count==4 && state==ST_TITLE);
    expect_frame();
    key(LAP_KEY_RIGHT,0);assert(level==ARCADE);
    key(LAP_KEY_ENTER,0);assert(state==ST_PLAY && in_lane);
    finger=(lap_touch_t){.down=true,.x=cols*10-20,.y=400,.held_ms=900};
    tick();assert(charging && power==1);
    finger.down=false;tick();assert(!in_lane && launched && vel.y<0);
    int before=score;
    const seg_t spinner={39,105,53,105,K_SPINNER,0};
    for(int i=0;i<5;i++) {
        clock_now+=250;ball=(v2){46,104};vel=(v2){0,100};hit_seg(&spinner,clock_now);
    }
    assert(score-before==5*150+2500 && spinner_hits==5 && spinner_speed>0);
    tilted=true;clock_now+=250;hit_seg(&spinner,clock_now);assert(spinner_hits==5);
    start();assert(!tilted && spinner_hits==0 && !msg_until && !key_l && !key_r);
    clock_now+=500;
    finger=(lap_touch_t){.down=true,.x=10,.y=20};tick();
    finger.down=false;tick();
    assert(camera_mode==1 && in_lane && !charging);
    key(LAP_KEY_CHAR,'v');assert(camera_mode==2);expect_frame();
    int same_score=score,same_ball=ball_no;
    key(LAP_KEY_CHAR,'v');assert(camera_mode==0);expect_frame();
    assert(score==same_score && ball_no==same_ball && in_lane);
    state=ST_TITLE;expect_frame();clock_now+=500;
    tap_key(B_MACHINE+REEF);
    assert(machine==REEF && bumper_count==3 && state==ST_TITLE);
    menu_tap(cv.w-5,4);assert(exit_requested);
    leave();
    puts("PASS inputs: touch plunger, key/touch selection, spinner awards, reset, camera");
}
static void simulation_and_views(void) {
    const int dimensions[][2]={{52,70},{118,31},{45,28},{80,42},{40,64}};
    for(int d=0;d<5;d++) for(int m=0;m<MACHINES;m++) {
        cols=dimensions[d][0];rows=dimensions[d][1];machine=m;build_table();state=ST_TITLE;
        for(camera_mode=0;camera_mode<3;camera_mode++) { view_dirty=true;expect_frame(); }
        camera_mode=0;view_dirty=true;level=ARCADE;start();launch(.9f);
        for(int f=0;f<450;f++) {
            clock_now+=40;
            flip[0].held=f%19<8;flip[1].held=f%23<10;
            if(state==ST_PLAY) physics(.04f,clock_now);
            if(in_lane) launch(.85f);
            if(state==ST_DRAIN) {reset_ball();state=ST_PLAY;}
            assert(isfinite(ball.x) && isfinite(ball.y) && isfinite(vel.x) && isfinite(vel.y));
            assert(ball.x>=0 && ball.x<=TW && ball.y>=0 && ball.y<=TH+5);
            if(f%150==0) expect_frame();
        }
    }
    leave();puts("PASS physics/render: 4500 frames, two machines, five sizes, all 3 views, no dropped geometry");
}
/* The engine redraws only what changed (the ball, a flipper, a lamp that
   blinked) and keeps the rest of last frame. Every frame of real play must
   still be the picture a fresh scene draws from scratch. */
static void partial_frames_match_fresh(void) {
    cols=52;rows=70;
    for(int m=0;m<MACHINES;m++) for(int cam=0;cam<2;cam++) {
        machine=m;camera_mode=cam;enter();build_table();view_dirty=true;level=ARCADE;
        tick();start();launch(.9f);
        unsigned partial=0;
        for(int f=0;f<240;f++) {
            flip[0].held=f%19<8;flip[1].held=f%23<10;
            if(in_lane && f%7==0) launch(.85f);
            if(state==ST_DRAIN||state==ST_OVER) {reset_ball();state=ST_PLAY;}
            tick();
            l3_stats_t st;l3_stats(scene,&st);
            partial+=st.dots_shaded<(uint32_t)(cols*2*rows*3)/2;
            if(f%3) continue;
            size_t n=(size_t)cols*2*rows*3;
            uint8_t *kept=malloc(n);assert(kept);memcpy(kept,l3_dots(scene),n);
            l3_scene *live=scene;
            scene=l3_create(cols,rows);assert(scene);setup_3d();view_dirty=true;
            draw_table(clock_now);
            size_t diff=0;for(size_t i=0;i<n;i++) diff+=kept[i]!=l3_dots(scene)[i];
            if(diff>2) printf("machine %d view %d frame %d: %zu dots differ\n",m,cam,f,diff);
            /* On the very edge of a round rail a dot falls either way, by where its row was begun. */
            assert(diff<=2);
            l3_destroy(scene);scene=live;free(kept);
        }
        printf("  machine %d view %d: %u of 240 frames drew under half the dots\n",m,cam,partial);
        assert(partial>200);
        leave();
    }
    puts("PASS partial redraw: real play frames match a fresh full render, but for two dots on an edge");
}
int main(void) {
    records_and_migration();controls_and_scoring();pages();lamps();simulation_and_views();partial_frames_match_fresh();return 0;
}
