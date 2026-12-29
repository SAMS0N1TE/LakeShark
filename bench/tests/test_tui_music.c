#include "ls_test.h"
#include "ls_tui_screen.h"
#include "ls_tui_ui.h"
#include "ls_music_backend.h"
#include "ls_options.h"
#include "ls_picker.h"
#include "ls_audio_view.h"
#include "ls_audio_layers.h"
#include "ls_music_options.h"
#include "ls_spectro.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <malloc.h>
#include <time.h>
#ifdef _WIN32
/* mingw has no mallinfo2: count what the CRT heap has handed out. */
struct mallinfo2 { size_t uordblks; };
static struct mallinfo2 mallinfo2(void)
{
    struct mallinfo2 m = { 0 };
    _HEAPINFO h = { 0 };
    while (_heapwalk(&h) == _HEAPOK) if (h._useflag == _USEDENTRY) m.uordblks += h._size;
    return m;
}
#endif

extern const ls_tui_screen_t ls_scr_music;
bool ls_scr_music_play_file(const char *path);
static ls_audio_analysis *analysis;
ls_audio_analysis *ls_music_analysis(void){return analysis;}
static ls_audio_overview *overview_now;
ls_audio_overview *ls_music_overview(void){return overview_now;}
ls_audio_tools *ls_music_tools(void){return NULL;}
bool ls_tui_cutout(tui_rect *cells){if(cells)*cells=tui_rect_make(0,0,0,0);return false;}
static unsigned speed=1000;static uint32_t loop_a,loop_b;static bool looping;
bool ls_music_speed_set(unsigned v){speed=v;return true;}
unsigned ls_music_speed_get(void){return speed;}
bool ls_music_loop_set(uint32_t a,uint32_t b,bool on){loop_a=a;loop_b=b;looping=on;return true;}
bool ls_music_loop_get(uint32_t *a,uint32_t *b){*a=loop_a;*b=loop_b;return looping;}
bool ls_music_marker_add(void){return true;}
void ls_music_markers_clear(void){}
unsigned ls_music_marker_count(void){return 0;}
bool ls_music_marker_get(unsigned i,uint32_t *at){(void)i;(void)at;return false;}
bool ls_music_tone_start(ls_gen_kind k,unsigned a,unsigned b,unsigned t,int db){(void)k;(void)a;(void)b;(void)t;(void)db;return true;}
bool ls_music_tone_active(void){return false;}
static bool wide;
static int rounded_height;
static int tracks=24, last_play=-1, volume=35, closes;
static ls_music_state_t state;
static unsigned format_epoch;
bool ls_tui_is_wide(void){return wide;}
int ls_tui_corner_pad(int row){return rounded_height && row>=rounded_height-4?5:0;}
bool ls_music_open(void){if(!analysis)analysis=ls_audio_analysis_new();state=LS_MUSIC_STOPPED;return true;}
void ls_music_close(void){ls_audio_analysis_free(analysis);analysis=NULL;state=LS_MUSIC_STOPPED;closes++;}
bool ls_music_scan(int source){(void)source;state=LS_MUSIC_STOPPED;return true;}
int ls_music_count(void){return tracks;}
const char *ls_music_name(int i){static const char *names[]={"Night Dive.wav","Neon Reef.wav","Shark After Dark.wav","Coral Radio.wav"};return i==5?"REC-007.wav":i>=0&&i<tracks?names[i%4]:"";}
const char *ls_music_error(void){return "";}
bool ls_music_play(int i){if(i<0||i>=tracks)return false;last_play=i;state=LS_MUSIC_PLAYING;return true;}
static char played_path[512];static int screen_now,screen_shows;
bool ls_music_play_path(const char *p){snprintf(played_path,sizeof(played_path),"%s",p);state=LS_MUSIC_PLAYING;return true;}
int ls_tui_screen_index_of(const ls_tui_screen_t *s){return s==&ls_scr_music?3:-1;}
int ls_tui_screen_current(void){return screen_now;}
void ls_tui_screen_show(int i){screen_shows++;if(i!=screen_now){screen_now=i;ls_scr_music.enter();}}
static const char *radio_wanted="FM";static int radio_wants;
void ls_tui_radio_want(const char *m){radio_wanted=m;radio_wants++;}
bool ls_music_seek_ms(uint32_t ms){(void)ms;return true;}
bool ls_music_toggle(void){state=state==LS_MUSIC_PLAYING?LS_MUSIC_PAUSED:LS_MUSIC_PLAYING;return true;}
void ls_music_stop(void){state=LS_MUSIC_STOPPED;}
void ls_music_close_request(void) { ls_music_close(); }
bool ls_music_close_pending(void) { return false; }
ls_music_state_t ls_music_state(void){return state;}
int ls_music_volume(void){return volume;}
int audio_volume_get(void){return volume;}void audio_volume_set(int v){volume=v;}void audio_volume_preview(int v){volume=v;}
bool audio_is_muted(void){return ls_music_muted();}
static uint32_t position_ms=73000,duration_ms=594000;
uint32_t ls_music_position_ms(void){return position_ms;}
uint32_t ls_music_duration_ms(void){return duration_ms;}
static unsigned fixed_peak;
unsigned ls_music_peak(int ch){static unsigned phase;if(fixed_peak)return state==LS_MUSIC_PLAYING?fixed_peak:0;return (phase++*997+ch*401)%32769;}
static bool warm;
bool ls_music_warm(void){return warm;}
void ls_music_set_warm(bool enabled){warm=enabled;}
static int eq_db[LS_MUSIC_EQ_BANDS],pre_db;
const char *ls_music_eq_name(int b){(void)b;return "";}
int ls_music_eq_get(int b){return b>=0&&b<LS_MUSIC_EQ_BANDS?eq_db[b]:0;}
void ls_music_eq_set(int b,int d){if(b>=0&&b<LS_MUSIC_EQ_BANDS)eq_db[b]=d;}
int ls_music_preamp_get(void){return pre_db;}
void ls_music_preamp_set(int d){pre_db=d;}
int ls_music_eq_preset(void){return 4;}
void ls_music_eq_preset_set(int p){(void)p;for(int i=0;i<LS_MUSIC_EQ_BANDS;i++)eq_db[i]=0;}
void ls_music_volume_step(int d){volume+=d;}
const char *ls_music_output(void){return "TEST AUDIO";}
static bool keypad;
static int spectrum_calls;
bool ls_tui_keyboard_mode(void){return keypad;}
int ls_music_spectrum(float lo,float hi,int n,float *db){(void)lo;(void)hi;spectrum_calls++;for(int i=0;i<n;i++)db[i]=-12.0f-3*i;return state==LS_MUSIC_PLAYING?n:0;}
bool ls_music_format(ls_music_format_t *f){f->epoch=format_epoch;f->rate_hz=44100;f->bits=16;f->channels=2;f->mono_out=true;return true;}
float ls_music_volume_db(void){return (volume-100)*0.5f;}
static ls_music_mic_t mic;static int mic_starts;
bool ls_music_mic_start(bool record){mic_starts++;if(state==LS_MUSIC_PLAYING)state=LS_MUSIC_STOPPED;mic=record?LS_MIC_RECORDING:LS_MIC_LIVE;return true;}
void ls_music_mic_stop(void){mic=LS_MIC_OFF;}
ls_music_mic_t ls_music_mic_state(void){return mic;}
const char *ls_music_mic_file(void){return "/sdcard/music/REC-007.wav";}
uint32_t ls_music_mic_ms(void){return 12000;}
bool ls_music_mic_step(void){return true;}
bool ls_music_live(void){return state==LS_MUSIC_PLAYING||mic!=LS_MIC_OFF;}
static int gram_calls,cursor_restarts;static unsigned last_hop;
/* One line in two, a 1 kHz tone at -30 dB over a -110 dB floor. */
bool ls_music_spectrogram_line(ls_music_cursor_t *c,unsigned hop,float *p){gram_calls++;last_hop=hop;if(!c->started){cursor_restarts++;c->started=true;}if(state!=LS_MUSIC_PLAYING||(c->next++ & 1))return false;for(int i=0;i<LS_MUSIC_FFT_SIZE/2;i++)p[i]=i==46?1e-3f:1e-11f;return true;}
/* The panel's image cells: what the waterfall last handed over. */
static tui_rect image_cells;static const uint16_t *image_px;static int image_w,image_h;static uint32_t image_serial;
void ls_tui_geometry(int *cols,int *rows,int *cw,int *ch){if(cols)*cols=0;if(rows)*rows=0;if(cw)*cw=10;if(ch)*ch=17;}
static int image_x0,image_moved;
/* Whole new pictures handed over (not a ring that moved): each one the
   present compares and copies in full on the P4. */
static unsigned plain_pictures;static bool in_ring;
void ls_tui_image(tui_rect cells,const uint16_t *src,int w,int h,uint32_t serial){if(src&&!in_ring&&(serial!=image_serial||src!=image_px))plain_pictures++;image_cells=cells;image_px=src;image_w=w;image_h=h;image_serial=serial;image_x0=0;}
void ls_tui_image_ring(tui_rect cells,const uint16_t *src,int w,int h,int x0,int y0,int dx,int dy,uint32_t serial){(void)y0;(void)dy;in_ring=true;ls_tui_image(cells,src,w,h,serial);in_ring=false;image_x0=x0;image_moved=dx;}
/* The picture as seen: column x of the ring starts at x0. */
static uint16_t seen(int row,int col){return image_px[(size_t)row*image_w+(col+image_x0)%image_w];}
bool ls_tui_image_now(tui_rect *cells,const uint16_t **src,int *w,int *h,uint32_t *serial){if(!image_px)return false;if(cells)*cells=image_cells;if(src)*src=image_px;if(w)*w=image_w;if(h)*h=image_h;if(serial)*serial=image_serial;return true;}

static bool locate(tui_cell *cells,int w,int h,const char*text,int*x,int*y) {
    int n=(int)strlen(text);
    for(int yy=0;yy<h;yy++)for(int xx=0;xx+n<=w;xx++) {
        int j=0;while(j<n && cells[yy*w+xx+j].ch==text[j])j++;
        if(j==n && (xx+n==w || cells[yy*w+xx+n].ch==' ' || cells[yy*w+xx+n].ch=='|')){*x=xx+n/2;*y=yy;return true;}
    }
    return false;
}
/* OPTIONS is the shared list's to draw; here it is enough that the player asks for its own. */
static const ls_opt_ctx_t *opened;
void ls_opt_open(const ls_opt_ctx_t *ctx){opened=ctx;}
static void paint(tui_surface*sf,int w,int h){tui_frame_begin(sf);ls_scr_music.draw(sf,tui_rect_make(0,0,w,h));}
static void tap_label(tui_surface*sf,tui_cell*c,int w,int h,const char*text){
    int x=-1,y=-1;paint(sf,w,h);if(!strcmp(text,"TRACKS") && !locate(c,w,h,text,&x,&y))text="LIST";LS_CHECK_MSG(locate(c,w,h,text,&x,&y),"missing button %s at %dx%d",text,w,h);
    if(x>=0)LS_CHECK(ls_scr_music.touch(x,y));
}
/* The volume's thin - and +, at the ends of its travel (ls_level.h): beside the
   name, or on its row. */
static void tap_volume(tui_surface*sf,tui_cell*c,int w,int h,char sign){
    int x=-1,y=-1;paint(sf,w,h);
    for(int yy=h-2;yy>=0&&x<0;yy--)for(int xx=0;xx+6<=w;xx++){
        if(c[(yy+1)*w+xx].ch!=LS_TUI_TRACE(8))continue;     /* LEVEL says VOLUME too, with no travel */
        int j=0;while(j<6&&c[yy*w+xx+j].ch=="VOLUME"[j])j++;
        if(j==6){x=xx;y=yy;break;}
    }
    LS_CHECK_MSG(x>=0,"no volume at %dx%d",w,h);if(x<0)return;
    for(int yy=y;yy<y+2&&yy<h;yy++)for(int xx=x;xx>=0&&xx>=x-8&&xx<w;xx+=sign=='-'?-1:1){
        if(c[yy*w+xx].ch!=sign)continue;
        LS_CHECK(ls_scr_music.touch(xx,yy));return;
    }
    LS_CHECK_MSG(false,"no volume %c at %dx%d",sign,w,h);
}
static void exercise(int w,int h) {
    wide=w>h;volume=35;warm=false;last_play=-1;
    size_t n=(size_t)w*h;tui_cell *back=calloc(n+2,sizeof(*back)),*front=calloc(n+2,sizeof(*front));LS_CHECK(back&&front);
    back[0].ch='A';back[n+1].ch='Z';tui_surface sf;tui_surface_setup(&sf,back+1,front+1,w,h);
    ls_scr_music.enter();paint(&sf,w,h);
    /* A button where the row can spell it, and the key everywhere. */
    if(!wide){opened=NULL;tap_label(&sf,back+1,w,h,"OPTIONS");
        LS_CHECK_MSG(opened && !strcmp(opened->name,"MUSIC") && opened->n==12,"MUSIC options n=%d",opened?(int)opened->n:-1);}
    opened=NULL;LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'o'));LS_CHECK(opened!=NULL);
    tap_label(&sf,back+1,w,h,"PLAY");LS_EQ_INT(last_play,0);LS_EQ_INT(state,LS_MUSIC_PLAYING);
    tap_label(&sf,back+1,w,h,"PAUSE");LS_EQ_INT(state,LS_MUSIC_PAUSED);
    tap_label(&sf,back+1,w,h,"PLAY");LS_EQ_INT(state,LS_MUSIC_PLAYING);
    tap_volume(&sf,back+1,w,h,'+');LS_EQ_INT(volume,40);
    tap_volume(&sf,back+1,w,h,'-');LS_EQ_INT(volume,35);
    tap_label(&sf,back+1,w,h,"MUTE");LS_EQ_INT(volume,35);LS_CHECK(ls_music_muted());
    tap_label(&sf,back+1,w,h,"UNMUTE");LS_EQ_INT(volume,35);LS_CHECK(!ls_music_muted());
    tap_label(&sf,back+1,w,h,"TRACKS");
    paint(&sf,w,h);ls_scr_music.key(LS_TK_DOWN,0);ls_scr_music.key(LS_TK_ENTER,0);
    LS_EQ_INT(last_play,1);LS_EQ_INT(state,LS_MUSIC_PLAYING);
    tap_label(&sf,back+1,w,h,"TRACKS");tap_label(&sf,back+1,w,h,"TONE FLAT");LS_CHECK(warm);
    tap_label(&sf,back+1,w,h,"TONE WARM");LS_CHECK(!warm);
    tap_label(&sf,back+1,w,h,"NEXT PAGE");
    paint(&sf,w,h);ls_scr_music.key(LS_TK_ENTER,0);LS_CHECK(last_play>1);
    ls_scr_music.key(LS_TK_CHAR,'s');LS_EQ_INT(state,LS_MUSIC_STOPPED);
    for(int i=0;i<48;i++)paint(&sf,w,h);
    if(n==2600){int rw=w==40?100:40,rh=h==65?26:65;wide=rw>rh;tui_surface_setup(&sf,back+1,front+1,rw,rh);paint(&sf,rw,rh);tap_label(&sf,back+1,rw,rh,"PLAY");LS_EQ_INT(state,LS_MUSIC_PLAYING);}
    LS_EQ_INT(back[0].ch,'A');LS_EQ_INT(back[n+1].ch,'Z');ls_scr_music.leave();free(back);free(front);
}
LS_CASE(portrait_touch_and_keys){exercise(40,65);}
LS_CASE(p4_portrait){exercise(52,70);}
LS_CASE(p4_controls_clear_rounded_corners){rounded_height=70;exercise(52,70);rounded_height=0;}
LS_CASE(landscape_keyboard_and_touch){exercise(100,26);}
LS_CASE(compact_landscape){exercise(65,20);}
LS_CASE(empty_playlist_never_starts_invalid_track){tracks=0;last_play=-1;ls_scr_music.enter();ls_scr_music.key(LS_TK_ENTER,0);ls_scr_music.key(LS_TK_RIGHT,0);LS_EQ_INT(last_play,-1);ls_scr_music.leave();tracks=24;}

static void focus_navigation(int w,int h,int corner_height){
    size_t n=(size_t)w*h;
    tui_cell *back=calloc(n,sizeof(*back)),*front=calloc(n,sizeof(*front));
    LS_CHECK(back&&front);
    if(!back||!front){free(back);free(front);return;}
    tui_surface sf;
    wide=w>h;rounded_height=corner_height;last_play=-1;volume=35;tracks=24;
    tui_surface_setup(&sf,back,front,w,h);
    ls_scr_music.enter();
    paint(&sf,w,h);
    LS_CHECK(ls_scr_music.key(LS_TK_TAB,0)); /* Player PREV has focus. */
    LS_CHECK(ls_scr_music.key(LS_TK_DOWN,0));
    LS_CHECK(ls_scr_music.key(LS_TK_ENTER,0)); /* No redraw between keys. */
    LS_EQ_INT(last_play,1);
    paint(&sf,w,h);
    LS_CHECK(ls_scr_music.key(LS_TK_TAB,0));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'l'));
    LS_CHECK(ls_scr_music.key(LS_TK_ENTER,0)); /* View switch clears player focus. */
    LS_EQ_INT(last_play,1);
    paint(&sf,w,h);
    LS_CHECK(ls_scr_music.key(LS_TK_TAB,0)); /* Player PREV has focus again after starting a track. */
    LS_CHECK(ls_scr_music.key(LS_TK_DOWN,0));
    LS_CHECK(ls_scr_music.key(LS_TK_ENTER,0)); /* Selection clears library focus. */
    LS_EQ_INT(last_play,2);
    paint(&sf,w,h);
    LS_CHECK(ls_scr_music.key(LS_TK_TAB,0));
    LS_CHECK(ls_scr_music.key(LS_TK_UP,0));
    LS_CHECK(ls_scr_music.key(LS_TK_ENTER,0));
    LS_EQ_INT(last_play,1);
    paint(&sf,w,h);
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'l'));
    paint(&sf,w,h);
    LS_CHECK(ls_scr_music.key(LS_TK_TAB,0));
    LS_CHECK(ls_scr_music.key(LS_TK_UP,0));
    LS_CHECK(ls_scr_music.key(LS_TK_ENTER,0));
    LS_EQ_INT(last_play,0);
    ls_scr_music.leave();
    rounded_height=0;free(back);free(front);
}
LS_CASE(portrait_selection_clears_stale_focus){focus_navigation(40,65,0);}
LS_CASE(landscape_selection_clears_stale_focus){focus_navigation(100,26,0);}
LS_CASE(rounded_landscape_selection_clears_stale_focus){focus_navigation(100,26,26);}

LS_CASE(rounded_landscape_touch_controls){rounded_height=26;exercise(100,26);rounded_height=0;}

static bool contains(tui_cell *cells,int w,int h,const char *text){
    int n=(int)strlen(text);
    for(int yy=0;yy<h;yy++)for(int xx=0;xx+n<=w;xx++){
        int j=0;while(j<n && cells[yy*w+xx+j].ch==text[j])j++;
        if(j==n)return true;
    }
    return false;
}
/* Lit steps of the volume's travel, the row under its name, scaled to 20;
   -1 no travel, -3 lit steps that are not the volume. */
static int gauge_lit(tui_cell *cells,int w,int h,int value){
    for(int yy=h-2;yy>=0;yy--)for(int xx=0;xx+6<=w;xx++){
        int j=0;while(j<6&&cells[yy*w+xx+j].ch=="VOLUME"[j])j++;
        if(j<6)continue;
        int lit=0,steps=0;
        for(int k=xx;k<w&&cells[(yy+1)*w+k].ch==LS_TUI_TRACE(8);k+=2){steps++;if(TUI_ATTR_FG(cells[(yy+1)*w+k].attr)!=LS_FAINT_FG)lit++;}
        if(!steps)continue;
        return lit==(value*steps+50)/100?value/5:-3;
    }
    return -1;
}
static void volume_display(int w,int h){
    size_t n=(size_t)w*h;
    tui_cell *back=calloc(n,sizeof(*back)),*front=calloc(n,sizeof(*front));
    LS_CHECK(back&&front);
    if(!back||!front){free(back);free(front);return;}
    tui_surface sf;int x,y;
    wide=w>h;rounded_height=0;volume=0;
    tui_surface_setup(&sf,back,front,w,h);ls_scr_music.enter();
    paint(&sf,w,h);
    LS_CHECK(locate(back,w,h,"MUTED",&x,&y));
    LS_EQ_INT(gauge_lit(back,w,h,0),0);
    volume=50;paint(&sf,w,h);
    LS_CHECK(contains(back,w,h,"-25.0 dB")||(w<100&&h<30&&contains(back,w,h,"50%")));
    LS_EQ_INT(gauge_lit(back,w,h,50),10);
    volume=100;paint(&sf,w,h);
    LS_EQ_INT(gauge_lit(back,w,h,100),20);
    ls_scr_music.leave();free(back);free(front);
}
LS_CASE(volume_gauge_portrait){volume_display(52,70);}
LS_CASE(volume_gauge_landscape){volume_display(118,28);}
LS_CASE(volume_gauge_compact){volume_display(65,20);}

LS_CASE(volume_moves_in_five_point_steps_and_clamps){
    ls_scr_music.enter();
    volume=43;ls_scr_music.key(LS_TK_CHAR,'+');LS_EQ_INT(volume,45);
    ls_scr_music.key(LS_TK_CHAR,'=');LS_EQ_INT(volume,50);
    ls_scr_music.key(LS_TK_CHAR,'-');LS_EQ_INT(volume,45);
    volume=43;ls_scr_music.key(LS_TK_CHAR,'-');LS_EQ_INT(volume,40);
    volume=98;ls_scr_music.key(LS_TK_CHAR,'+');LS_EQ_INT(volume,100);
    ls_scr_music.key(LS_TK_CHAR,'+');LS_EQ_INT(volume,100);
    volume=3;ls_scr_music.key(LS_TK_CHAR,'-');LS_EQ_INT(volume,0);
    ls_scr_music.key(LS_TK_CHAR,'-');LS_EQ_INT(volume,0);
    ls_scr_music.leave();volume=35;
}

static void view_switch(int w,int h,int w2,int h2){
    size_t n=(size_t)(w>w2?w:w2)*(h>h2?h:h2);
    tui_cell *back=calloc(n,sizeof(*back)),*front=calloc(n,sizeof(*front));
    LS_CHECK(back&&front);
    if(!back||!front){free(back);free(front);return;}
    tui_surface sf;wide=w>h;rounded_height=0;keypad=false;tracks=24;volume=35;
    tui_surface_setup(&sf,back,front,w,h);
    ls_scr_music.key(LS_TK_CHAR,'1');
    ls_scr_music.enter();paint(&sf,w,h);
    /* Nothing plays: the tracks have the page. Something does: the meter has it. */
    LS_CHECK(contains(back,w,h,"Shark After Dark"));
    LS_CHECK(!contains(back,w,h,"PEAK LEVEL"));
    tap_label(&sf,back,w,h,"PLAY");paint(&sf,w,h);
    LS_CHECK(contains(back,w,h,"PEAK LEVEL"));
    LS_CHECK(contains(back,w,h,"PEAK HOLD"));
    /* Only the view on screen does any analysis. */
    spectrum_calls=gram_calls=0;paint(&sf,w,h);paint(&sf,w,h);
    LS_EQ_INT(spectrum_calls,0);LS_EQ_INT(gram_calls,0);
    /* VIEW lists the ten; the second is BANDS. */
    tap_label(&sf,back,w,h,"VISUAL:");LS_CHECK(ls_picker_key(LS_TK_DOWN,0));LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    paint(&sf,w,h);
    LS_CHECK(spectrum_calls>0);LS_EQ_INT(gram_calls,0);
    LS_CHECK(contains(back,w,h," SPECTRUM 2/3 OCTAVE "));
    LS_CHECK(contains(back,w,h,"16k"));LS_CHECK(contains(back,w,h,"1.6k"));
    LS_CHECK(!contains(back,w,h,"PEAK HOLD"));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'3'));paint(&sf,w,h);
    LS_CHECK(contains(back,w,h," SCAN "));LS_CHECK(contains(back,w,h,"RAINBOW"));
    LS_CHECK(contains(back,w,h,"1k"));
    /* Thin bars in more than one colour. */
    int traces=0;uint8_t first=0;bool colours=false;
    for(size_t i=0;i<(size_t)w*h;i++)if((uint8_t)back[i].ch>=0xA0&&(uint8_t)back[i].ch<=0xA7){
        if(!traces++)first=TUI_ATTR_FG(back[i].attr);else if(TUI_ATTR_FG(back[i].attr)!=first)colours=true;}
    LS_CHECK(traces>20);LS_CHECK(colours);
    tap_label(&sf,back,w,h,"RAINBOW");paint(&sf,w,h);LS_CHECK(contains(back,w,h,"FIRE"));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'c'));paint(&sf,w,h);LS_CHECK(contains(back,w,h,"NEON"));
    spectrum_calls=gram_calls=0;
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'v'));paint(&sf,w,h);paint(&sf,w,h);
    LS_CHECK(contains(back,w,h," WATERFALL "));LS_CHECK(gram_calls>0);LS_EQ_INT(spectrum_calls,0);
    /* SPAN is the audio in one pixel column: 512, 1024, 2048 samples. */
    LS_CHECK(contains(back,w,h,"11.6 ms"));LS_EQ_INT(last_hop,512);
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'z'));paint(&sf,w,h);LS_CHECK(contains(back,w,h,"23.2 ms"));
    LS_EQ_INT(last_hop,1024);
    LS_CHECK(contains(back,w,h,"NOW"));LS_CHECK(contains(back,w,h,"10k"));
    LS_CHECK(contains(back,w,h,"Hz/BIN"));LS_CHECK(contains(back,w,h,"HOLD"));
    wide=w2>h2;tui_surface_setup(&sf,back,front,w2,h2);paint(&sf,w2,h2);
    LS_CHECK(contains(back,w2,h2," WATERFALL "));
    ls_scr_music.leave();ls_scr_music.enter();paint(&sf,w2,h2);
    LS_CHECK(contains(back,w2,h2," WATERFALL "));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'v'));paint(&sf,w2,h2);
    LS_CHECK(contains(back,w2,h2," WAVE "));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'3'));paint(&sf,w2,h2);
    LS_CHECK(contains(back,w2,h2," SCAN "));
    ls_scr_music.key(LS_TK_CHAR,'1');ls_scr_music.key(LS_TK_CHAR,'z');ls_scr_music.key(LS_TK_CHAR,'z');
    while(!contains(back,w2,h2,"RAINBOW")){ls_scr_music.key(LS_TK_CHAR,'3');ls_scr_music.key(LS_TK_CHAR,'c');paint(&sf,w2,h2);}
    ls_scr_music.key(LS_TK_CHAR,'1');
    ls_scr_music.leave();free(back);free(front);
}
LS_CASE(view_switch_landscape_then_portrait){view_switch(118,28,52,70);}
LS_CASE(view_switch_portrait_then_compact){view_switch(52,70,65,20);}

/* Every control carries its key while a keyboard is attached, and none do
   without one. The volume's keys are the - and + on its own faces. */
static void badges(int w,int h){
    size_t n=(size_t)w*h;
    tui_cell *back=calloc(n,sizeof(*back)),*front=calloc(n,sizeof(*front));
    LS_CHECK(back&&front);
    if(!back||!front){free(back);free(front);return;}
    tui_surface sf;wide=w>h;rounded_height=0;tracks=24;volume=35;
    tui_surface_setup(&sf,back,front,w,h);ls_scr_music.enter();
    ls_scr_music.key(LS_TK_CHAR,'p');keypad=true;paint(&sf,w,h);
    static const char *const player[]={"[B]","[P]","[N]","[M]","[L]","[V]"};
    for(unsigned i=0;i<sizeof(player)/sizeof(*player);i++)
        LS_CHECK_MSG(contains(back,w,h,player[i]),"missing %s at %dx%d",player[i],w,h);
    ls_scr_music.key(LS_TK_CHAR,'l');paint(&sf,w,h);
    static const char *const lib[]={"[ESC]","[U]","[J]","[E]","[D]","[R]"};
    for(unsigned i=0;i<sizeof(lib)/sizeof(*lib);i++)
        LS_CHECK_MSG(contains(back,w,h,lib[i]),"missing %s at %dx%d",lib[i],w,h);
    /* The legends are the bindings. */
    keypad=false;ls_scr_music.key(LS_TK_ESC,0);paint(&sf,w,h);
    LS_CHECK(!contains(back,w,h,"[P]"));LS_CHECK(!contains(back,w,h,"[1]"));
    ls_scr_music.leave();free(back);free(front);
}
LS_CASE(key_badges_landscape){badges(118,28);}
LS_CASE(key_badges_portrait){badges(52,70);}
LS_CASE(key_badges_compact){badges(65,20);}

LS_CASE(page_keys_only_act_in_library){
    ls_scr_music.enter();tracks=24;
    LS_CHECK(!ls_scr_music.key(LS_TK_CHAR,'j'));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'l'));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'j'));
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'u'));
    ls_scr_music.leave();
}

/* MIC listens, REC records; either feeds the plots with no track playing,
   and both are reachable by touch, by key and by the keyboard's record key. */
static void microphone(int w,int h){
    size_t n=(size_t)w*h;
    tui_cell *back=calloc(n,sizeof(*back)),*front=calloc(n,sizeof(*front));
    LS_CHECK(back&&front);
    if(!back||!front){free(back);free(front);return;}
    tui_surface sf;wide=w>h;rounded_height=0;tracks=24;keypad=false;mic=LS_MIC_OFF;
    tui_surface_setup(&sf,back,front,w,h);ls_scr_music.enter();
    ls_scr_music.key(LS_TK_CHAR,'2');paint(&sf,w,h);
    tap_label(&sf,back,w,h,"MIC");LS_EQ_INT(mic,LS_MIC_LIVE);
    spectrum_calls=0;paint(&sf,w,h);LS_CHECK(spectrum_calls>0);
    LS_CHECK(contains(back,w,h,"MICROPHONE"));LS_CHECK(contains(back,w,h,"Live input"));
    tap_label(&sf,back,w,h,"MIC");LS_EQ_INT(mic,LS_MIC_OFF);
    tap_label(&sf,back,w,h,"REC");LS_EQ_INT(mic,LS_MIC_RECORDING);paint(&sf,w,h);
    LS_CHECK(contains(back,w,h,"REC-007.wav"));LS_CHECK(contains(back,w,h,"00:12"));
    LS_CHECK(ls_scr_music.key(LS_TK_MIC,0));LS_EQ_INT(mic,LS_MIC_OFF);
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'i'));LS_EQ_INT(mic,LS_MIC_LIVE);
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'w'));LS_EQ_INT(mic,LS_MIC_RECORDING);
    keypad=true;paint(&sf,w,h);
    LS_CHECK(contains(back,w,h,"[I]"));LS_CHECK(contains(back,w,h,"[W]"));
    keypad=false;ls_scr_music.key(LS_TK_CHAR,'1');
    ls_scr_music.leave();mic=LS_MIC_OFF;free(back);free(front);
}
LS_CASE(microphone_landscape){microphone(118,28);}
LS_CASE(microphone_portrait){microphone(52,70);}
LS_CASE(microphone_compact){microphone(65,20);}

static bool music_muted;
bool ls_music_muted(void){return music_muted;}
void ls_music_mute_toggle(void){music_muted=!music_muted;}
bool ls_music_mic_repair(void){return true;}

LS_CASE(stop_options_and_key_stop_recording_and_playback){
    ls_scr_music.enter();ls_scr_music.key(LS_TK_CHAR,'d');ls_scr_music.key(LS_TK_CHAR,'w');LS_EQ_INT(mic,LS_MIC_RECORDING);
    ls_scr_music.key(LS_TK_CHAR,'s');LS_EQ_INT(mic,LS_MIC_OFF);LS_EQ_INT(state,LS_MUSIC_STOPPED);
    ls_scr_music.key(LS_TK_CHAR,'i');ls_scr_music.key(LS_TK_CHAR,'o');
    const ls_opt_t *stop=NULL;
    for(int i=0;i<opened->n;i++)if(!strcmp(opened->opt[i].label,"STOP"))stop=&opened->opt[i];
    LS_CHECK(stop && stop->act);stop->act(stop);LS_EQ_INT(mic,LS_MIC_OFF);
    ls_scr_music.key(LS_TK_CHAR,'p');LS_EQ_INT(state,LS_MUSIC_PLAYING);LS_EQ_INT(last_play,5);
    stop->act(stop);LS_EQ_INT(state,LS_MUSIC_STOPPED);ls_scr_music.leave();
}
LS_CASE(options_choices_are_directional_and_span_bounded){
    ls_scr_music.enter();ls_scr_music.key(LS_TK_CHAR,'o');
    for(int i=0;i<2;i++){
        const ls_opt_t *o=&opened->opt[i];LS_EQ_INT(o->kind,LS_OPT_CYCLE);LS_CHECK(o->step>0);
        o->set(o,0);o->set(o,o->n-1);LS_EQ_INT(o->get(o),o->n-1);
        o->set(o,1);LS_EQ_INT(o->get(o),1);o->set(o,0);
    }
    const ls_opt_t *span=&opened->opt[2];LS_EQ_INT(span->kind,LS_OPT_LEVEL);
    LS_EQ_INT(span->lo,0);LS_EQ_INT(span->hi,2);LS_EQ_INT(span->step,1);
    span->set_num(span,2);LS_EQ_INT(span->num(span),2);span->set_num(span,0);LS_EQ_INT(span->num(span),0);
    ls_scr_music.leave();
}

LS_CASE(waterfall_history_resets_on_source_epoch){
    tui_cell *back=calloc(52*70,sizeof(*back)),*front=calloc(52*70,sizeof(*front));
    tui_surface sf;tui_surface_setup(&sf,back,front,52,70);wide=false;
    ls_scr_music.enter();ls_scr_music.key(LS_TK_CHAR,'4');ls_scr_music.key(LS_TK_CHAR,'p');
    paint(&sf,52,70);int before=cursor_restarts;
    paint(&sf,52,70);LS_EQ_INT(cursor_restarts,before);
    format_epoch++;paint(&sf,52,70);LS_EQ_INT(cursor_restarts,before+1);
    ls_scr_music.leave();free(back);free(front);
}

/* LEVEL is what is heard: the same source peak reads lower as the volume
   comes down, nothing while muted, and the source mark stays where it was. */
LS_CASE(output_db_follows_volume_and_mute){
    LS_CHECK(fabsf(ls_audio_view_output_db(16384,100,0.0f,false)-(-6.02f))<0.01f);
    LS_CHECK(fabsf(ls_audio_view_output_db(16384,50,-25.0f,false)-(-31.02f))<0.01f);
    LS_CHECK(fabsf(ls_audio_view_output_db(32768,20,-40.0f,false)-(-40.0f))<0.01f);
    LS_CHECK(isinf(ls_audio_view_output_db(16384,50,-25.0f,true)));
    LS_CHECK(isinf(ls_audio_view_output_db(16384,0,-50.0f,false)));
    LS_CHECK(isinf(ls_audio_view_output_db(0,100,0.0f,false)));
}
static bool over_lit(tui_cell *cells,int w,int h){
    for(int y=0;y<h;y++)for(int x=0;x+4<=w;x++)
        if(cells[y*w+x].ch=='O'&&cells[y*w+x+1].ch=='V'&&cells[y*w+x+2].ch=='E'&&cells[y*w+x+3].ch=='R'&&
           TUI_ATTR_BG(cells[y*w+x].attr)==(TUI_RED|TUI_BRIGHT))return true;
    return false;
}
static void level_follows_volume(int w,int h){
    tui_cell *back=calloc((size_t)w*h,sizeof(*back)),*front=calloc((size_t)w*h,sizeof(*front));
    LS_CHECK(back&&front);if(!back||!front){free(back);free(front);return;}
    tui_surface sf;tui_surface_setup(&sf,back,front,w,h);wide=w>h;rounded_height=0;keypad=false;music_muted=false;
    ls_scr_music.enter();ls_scr_music.key(LS_TK_CHAR,'1');ls_scr_music.key(LS_TK_CHAR,'p');
    fixed_peak=16384;volume=50;paint(&sf,w,h);
    LS_CHECK_MSG(contains(back,w,h,"-31.0"),"output at volume 50 at %dx%d",w,h);
    LS_CHECK(contains(back,w,h,"SOURCE  L  -6.0  R  -6.0"));
    LS_CHECK(contains(back,w,h,"OUTPUT dBFS"));
    /* Turned up, the bars follow at once. */
    volume=100;paint(&sf,w,h);
    LS_CHECK(contains(back,w,h,"-6.0"));LS_CHECK(!contains(back,w,h,"-31.0"));
    /* Muted, they fall to nothing; the source mark does not. */
    music_muted=true;
    for(int i=0;i<16;i++){ls_shim_time_advance(250000);paint(&sf,w,h);}
    LS_CHECK(contains(back,w,h,"L   -- "));
    LS_CHECK(contains(back,w,h,"SOURCE  L  -6.0"));
    /* A clipped file is OVER only when it is heard at full scale. */
    music_muted=false;fixed_peak=32768;volume=50;paint(&sf,w,h);
    for(int i=0;i<12;i++){ls_shim_time_advance(250000);paint(&sf,w,h);}
    LS_CHECK(!over_lit(back,w,h));
    volume=100;paint(&sf,w,h);LS_CHECK(over_lit(back,w,h));
    fixed_peak=0;volume=35;ls_scr_music.key(LS_TK_CHAR,'s');ls_scr_music.leave();free(back);free(front);
}
LS_CASE(level_follows_volume_portrait){level_follows_volume(52,70);}
LS_CASE(level_follows_volume_landscape){level_follows_volume(118,28);}

/* WATERFALL is drawn in panel pixels behind image cells, one image pixel to
   one panel pixel, and HOLD freezes it while the audio plays on. */
static void waterfall_pixels(int w,int h){
    tui_cell *back=calloc((size_t)w*h,sizeof(*back)),*front=calloc((size_t)w*h,sizeof(*front));
    LS_CHECK(back&&front);if(!back||!front){free(back);free(front);return;}
    tui_surface sf;tui_surface_setup(&sf,back,front,w,h);wide=w>h;rounded_height=0;keypad=false;
    ls_scr_music.enter();ls_scr_music.key(LS_TK_CHAR,'4');ls_scr_music.key(LS_TK_CHAR,'p');
    /* A frame every 40 ms, the board's idle cadence. */
    for(int i=0;i<6;i++){ls_shim_time_advance(40000);paint(&sf,w,h);}
    LS_CHECK(image_px!=NULL);if(!image_px){ls_scr_music.leave();free(back);free(front);return;}
    LS_EQ_INT(image_w,image_cells.w*10);LS_EQ_INT(image_h,image_cells.h*17);
    LS_CHECK(image_cells.w>=30 && image_cells.h>=10);
    int cells=0;
    for(int y=image_cells.y;y<image_cells.y+image_cells.h;y++)for(int x=image_cells.x;x<image_cells.x+image_cells.w;x++)
        cells+=(uint8_t)back[y*w+x].ch==(uint8_t)LS_TUI_IMAGE_CELL;
    LS_EQ_INT(cells,image_cells.w*image_cells.h);
    /* The 990 Hz line shows at the right edge, at its row on a linear axis;
       far from it, and to the left where nothing has arrived yet, is black. */
    int tone=ls_spectro_hz_row(46*44100.0f/LS_MUSIC_FFT_SIZE,image_h,false,22050.0f);
    int quiet=ls_spectro_hz_row(15000.0f,image_h,false,22050.0f);
    LS_CHECK(tone>0 && quiet>=0);
    LS_CHECK(seen(tone,image_w-1)!=0);
    LS_EQ_INT(seen(quiet,image_w-1),0);
    LS_EQ_INT(seen(tone,image_w/2),0);
    /* HOLD: no more lines read, the picture unchanged, and it says so. */
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'h'));paint(&sf,w,h);
    uint32_t serial=image_serial;int calls=gram_calls;
    for(int i=0;i<4;i++)paint(&sf,w,h);
    LS_EQ_INT(gram_calls,calls);LS_EQ_INT(image_serial,serial);
    LS_CHECK(contains(back,w,h," HOLD "));LS_CHECK(contains(back,w,h,"HELD"));
    /* Held, the reading can still change: a log axis redraws the history. */
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'a'));paint(&sf,w,h);
    LS_CHECK(image_serial!=serial);LS_EQ_INT(gram_calls,calls);
    int tone_log=ls_spectro_hz_row(46*44100.0f/LS_MUSIC_FFT_SIZE,image_h,true,22050.0f);
    LS_CHECK(seen(tone_log,image_w-1)!=0);
    ls_scr_music.key(LS_TK_CHAR,'a');
    LS_CHECK(ls_scr_music.key(LS_TK_CHAR,'h'));for(int i=0;i<3;i++)paint(&sf,w,h);LS_CHECK(gram_calls>calls);
    /* Another view, or leaving, hands the cells back. */
    ls_scr_music.key(LS_TK_CHAR,'1');paint(&sf,w,h);LS_CHECK(image_px==NULL);
    ls_scr_music.key(LS_TK_CHAR,'4');paint(&sf,w,h);LS_CHECK(image_px!=NULL);
    ls_scr_music.key(LS_TK_CHAR,'s');ls_scr_music.leave();LS_CHECK(image_px==NULL);
    ls_scr_music.key(LS_TK_CHAR,'1');free(back);free(front);
}
LS_CASE(waterfall_pixels_portrait){waterfall_pixels(52,70);}
LS_CASE(waterfall_pixels_landscape){waterfall_pixels(118,28);}

LS_CASE(waterfall_options_are_one_level_down){
    ls_scr_music.enter();opened=NULL;ls_scr_music.key(LS_TK_CHAR,'o');LS_CHECK(opened!=NULL);
    const ls_opt_t *menu=NULL;
    for(int i=0;i<opened->n;i++)if(opened->opt[i].kind==LS_OPT_MENU)menu=&opened->opt[i];
    LS_CHECK(menu && !strcmp(menu->label,"WATERFALL") && menu->sub);
    if(menu && menu->sub){
        const ls_opt_ctx_t *wf=menu->sub;
        for(int i=0;i<wf->n;i++){
            const ls_opt_t *o=&wf->opt[i];
            if(o->kind==LS_OPT_LEVEL){
                /* Floor and range step by 5 dB and hold to their range. */
                double was=o->num(o);
                LS_CHECK(o->step==5);o->set_num(o,o->hi+50);LS_CHECK(o->num(o)==o->hi);
                o->set_num(o,o->lo-50);LS_CHECK(o->num(o)==o->lo);
                o->set_num(o,was);LS_CHECK(o->num(o)==was);
            }
        }
    }
    ls_scr_music.leave();
}

/* FILES hands over a WAV: one in the music folder is that row of the list,
   one anywhere else plays on its own under its file name. */
LS_CASE(files_hand_over_plays_inside_and_outside_the_list){
    tui_cell back[100*26],front[100*26];tui_surface sf;tui_surface_setup(&sf,back,front,100,26);
    screen_now=0;last_play=-1;played_path[0]=0;
    LS_CHECK(ls_scr_music_play_file("/sdcard/music/Neon Reef.wav"));
    LS_EQ_INT(screen_now,3);LS_EQ_INT(last_play,1);LS_EQ_STR(played_path,"");
    LS_CHECK(ls_scr_music_play_file("/sdcard/lakeshark/calls/20261007/120000_42.wav"));
    LS_EQ_STR(played_path,"/sdcard/lakeshark/calls/20261007/120000_42.wav");
    paint(&sf,100,26);int x,y;LS_CHECK(locate(back,100,26,"120000_42",&x,&y));LS_CHECK(locate(back,100,26,"FROM",&x,&y));
    ls_scr_music.key(LS_TK_CHAR,'s');LS_EQ_INT(state,LS_MUSIC_STOPPED);
    ls_scr_music.leave();screen_now=0;
}

/* The player parks the radio, so it has to say it wants none: otherwise FM
   or P25 shown next asks for what it believes is still running, and stays
   deaf. */
LS_CASE(opening_the_player_releases_the_receiver){
    radio_wanted="FM";radio_wants=0;
    ls_scr_music.enter();LS_CHECK(radio_wants>=1);LS_CHECK(radio_wanted==NULL);ls_scr_music.leave();
}

static void feed_real_tone(ls_audio_analysis *a,float hz){
    int16_t pcm[512];
    for(unsigned at=0;at<44100;at+=256){
        for(unsigned i=0;i<256;i++)pcm[2*i]=pcm[2*i+1]=(int16_t)(16000*sin(6.28318530718*hz*(at+i)/44100));
        ls_audio_analysis_append(a,pcm,256,2,44100);ls_audio_analysis_process(a,2);
    }
}
LS_CASE(new_layers_use_pcm_and_cursor_and_hold){
    ls_audio_analysis *a=ls_audio_analysis_new();ls_audio_layers *p=ls_audio_layers_new();LS_CHECK(a&&p);
    ls_aa_config c=ls_audio_analysis_defaults();c.log_axis=false;c.lo_hz=1;c.hi_hz=20000;ls_audio_analysis_configure(a,&c);
    feed_real_tone(a,1000);
    tui_cell *back=calloc(80*30+2,sizeof(*back)),*front=calloc(80*30+2,sizeof(*front));tui_surface sf;
    back[0].ch='A';back[80*30+1].ch='Z';tui_surface_setup(&sf,back+1,front+1,80,30);
    for(int layer=0;layer<LS_LAYERS;layer++){
        tui_frame_begin(&sf);ls_audio_layers_draw(p,&sf,tui_rect_make(0,0,80,30),layer,a,NULL,NULL,1000,false);
        LS_CHECK(contains(back+1,80,30,"Hz"));LS_CHECK(contains(back+1,80,30,"dBFS"));
        /* SPECTRO keeps a 5-cell frequency scale and MELODIC 4 cells of note names left of the picture. */
        if(layer!=LS_LAYER_TOOLS)LS_CHECK(image_px&&image_w==(layer==LS_LAYER_SPECTRO?750:layer==LS_LAYER_MELODIC?760:800)&&image_h==(layer==LS_LAYER_SPECTRUM?20:22)*17);
        if(layer==LS_LAYER_SPECTRUM){
            /* A real 1 kHz tone lies 5% across this linear 1..20 kHz axis. */
            int top_at=-1;for(int x=32;x<49;x++)for(int y=0;y<image_h/3;y++)if(image_px[y*image_w+x]==0x07ff)top_at=x;
            LS_CHECK(top_at>=32&&top_at<49);
        }
        LS_EQ_INT(back[0].ch,'A');LS_EQ_INT(back[80*30+1].ch,'Z');
    }
    ls_audio_layers_draw(p,&sf,tui_rect_make(0,0,80,30),LS_LAYER_SPECTRO,a,NULL,NULL,1000,false);
    uint32_t serial=image_serial;feed_real_tone(a,2000);
    ls_audio_layers_draw(p,&sf,tui_rect_make(0,0,80,30),LS_LAYER_SPECTRO,a,NULL,NULL,1000,true);
    LS_EQ_INT(image_serial,serial);
    LS_CHECK(ls_audio_layers_touch(p,40,10));LS_CHECK(ls_audio_layers_frequency(p)>10000);
    ls_audio_layers_free(p);ls_audio_analysis_free(a);free(back);free(front);
}
LS_CASE(file_wave_zoom_and_precise_cursor_slice){
    char source[512],cache[512];snprintf(source,sizeof(source),"%s/tone.wav",LS_MUSIC_FIXTURES);snprintf(cache,sizeof(cache),"%s/ui-cache",LS_MUSIC_FIXTURES);
    ls_audio_overview *o=ls_audio_overview_new(cache);LS_CHECK(o&&ls_audio_overview_request(o,source,false));
    for(int i=0;i<1000&&!ls_audio_overview_ready(o);i++)ls_audio_overview_step(o,2048);
    LS_CHECK(ls_audio_overview_ready(o));
    ls_audio_analysis *a=ls_audio_analysis_new();ls_audio_layers *p=ls_audio_layers_new();feed_real_tone(a,1000);
    tui_cell back[80*30],front[80*30];tui_surface sf;tui_surface_setup(&sf,back,front,80,30);tui_frame_begin(&sf);
    ls_audio_layers_draw(p,&sf,tui_rect_make(0,0,80,30),LS_LAYER_WAVE,a,o,NULL,1000,false);
    /* The two-row strip is the screen's to seek with; the layers leave it alone. */
    tui_rect strip=ls_audio_layers_strip(p);LS_CHECK(strip.y==26&&strip.h==2&&strip.w==80);
    LS_CHECK(!ls_audio_layers_touch(p,20,27));LS_CHECK(!ls_audio_layers_pinned(p));
    /* A tap on the plot holds that instant: a quarter of the way across. */
    LS_CHECK(ls_audio_layers_touch(p,20,10));LS_CHECK(ls_audio_layers_pinned(p));
    LS_CHECK(ls_audio_layers_time(p)>490&&ls_audio_layers_time(p)<520);
    ls_audio_layers_zoom(p);
    ls_audio_layers_draw(p,&sf,tui_rect_make(0,0,80,30),LS_LAYER_WAVE,a,o,NULL,1500,false);
    LS_CHECK(contains(back,80,30,"WHOLE TRACK 2x"));
    ls_audio_overview_step(o,1);
    ls_audio_layers_draw(p,&sf,tui_rect_make(0,0,80,30),LS_LAYER_SPECTRUM,a,o,NULL,1500,false);
    LS_CHECK(contains(back,80,30,"SLICE"));
    LS_CHECK(ls_audio_layers_time(p)<520);
    ls_audio_layers_unpin(p);LS_CHECK(!ls_audio_layers_pinned(p));
    ls_audio_layers_free(p);ls_audio_analysis_free(a);LS_CHECK(ls_audio_overview_free(o));
}
LS_CASE(all_ten_views_are_reachable_and_options_have_safe_defaults){
    tui_cell back[52*70],front[52*70];tui_surface sf;tui_surface_setup(&sf,back,front,52,70);
    ls_scr_music.enter();feed_real_tone(analysis,440);
    const char *titles[]={" WAVE "," SPECTRO "," MELODIC "," SPECTRUM "," SCOPE "," TOOLS "};
    for(int i=0;i<6;i++){LS_CHECK(ls_scr_music.key(LS_TK_CHAR,i==5?'0':(char)('5'+i)));paint(&sf,52,70);LS_CHECK(contains(back,52,70,titles[i]));LS_CHECK(contains(back,52,70,"dBFS"));}
    const ls_opt_t *fft=&ls_music_analysis_options.opt[0];fft->set(fft,4);LS_EQ_INT(ls_audio_analysis_config(analysis).fft_size,4096);
    const ls_opt_t *speed_opt=&ls_music_playback_options.opt[0];speed_opt->set_num(speed_opt,9);LS_EQ_INT(speed,2000);speed_opt->set_num(speed_opt,0);LS_EQ_INT(speed,500);
    const ls_opt_t *level=&ls_music_generator_options.opt[4];LS_CHECK(level->num(level)==-24);level->set_num(level,1);LS_CHECK(level->num(level)==-12);level->set_num(level,-24);
    ls_scr_music.key(LS_TK_CHAR,'1');ls_scr_music.leave();
}

/* ------------------------------------------------ every view, timed -- */

/* The P4 measured (tui cost, 2.21.3, MUSIC playing): the cell views draw in
   about 2.2 ms with 0.2 ms of present; WAVE, SPECTRUM, SCOPE and MELODIC drew
   in 7-14 ms and then spent 13-16 ms presenting a whole new picture every
   frame; SPECTRO over a cached track drew in 160 ms, five frames a second,
   which is the player "locking up". These cases run every view for a stretch
   of frames with real audio arriving 40 ms at a time, the way the decoder
   feeds it, over a whole-track overview and without one, in both
   orientations, and hold each to:
   - host time per frame within a margin of LEVEL's (the cheapest view): a
     ratio, so the machine running the bench does not matter;
   - a new picture (what the present has to compare and copy) at most every
     other frame;
   - no heap growth once the view has settled;
   - a tap on PAUSE and PLAY answered on the next frame, whatever is shown. */
#define VIS_RATE 44100u
#define VIS_SECONDS 12u
#define VIS_FRAME_MS 40u
static int16_t *vis_pcm;
static unsigned vis_at;
static char vis_path[512];
/* A tune with harmonics and a kick, left and right a little different, so
   every view has something to draw: pitch, bands, a stereo scope. */
static void vis_fixture(void){
    if(vis_pcm)return;
    const unsigned n=VIS_RATE*VIS_SECONDS;vis_pcm=malloc((size_t)n*4);
    static const double notes[]={220,262,330,392,330,262,196,247};
    uint32_t seed=1;
    for(unsigned i=0;i<n;i++){
        double t=(double)i/VIS_RATE,beat=fmod(t,.5),f=notes[(int)(t/.5)%8],s=0;
        for(int h=1;h<=5;h++)s+=sin(2*M_PI*f*h*t)/h;
        s*=.25*exp(-beat*3);
        if(beat<.08)s+=.4*exp(-beat*40)*sin(2*M_PI*60*t);
        seed=seed*1664525u+1013904223u;s+=.02*((seed>>16)/65536.0-.5);
        double r=s*.8+.05*sin(2*M_PI*3000*t);
        vis_pcm[2*i]=(int16_t)(fmax(-1,fmin(1,s))*20000);vis_pcm[2*i+1]=(int16_t)(fmax(-1,fmin(1,r))*20000);
    }
    snprintf(vis_path,sizeof(vis_path),"%s/visual-tune.wav",LS_MUSIC_FIXTURES);
    FILE *f=fopen(vis_path,"wb");LS_CHECK(f!=NULL);if(!f)return;
    uint32_t bytes=n*4,v;uint16_t u;
    fwrite("RIFF",1,4,f);v=36+bytes;fwrite(&v,4,1,f);fwrite("WAVEfmt ",1,8,f);v=16;fwrite(&v,4,1,f);
    u=1;fwrite(&u,2,1,f);u=2;fwrite(&u,2,1,f);v=VIS_RATE;fwrite(&v,4,1,f);v=VIS_RATE*4;fwrite(&v,4,1,f);
    u=4;fwrite(&u,2,1,f);u=16;fwrite(&u,2,1,f);fwrite("data",1,4,f);fwrite(&bytes,4,1,f);
    fwrite(vis_pcm,4,n,f);fclose(f);
}
/* One frame of the device: 40 ms of audio in, the clock on, a draw. */
static double vis_frame(tui_surface *sf,int w,int h){
    const unsigned step=VIS_RATE*VIS_FRAME_MS/1000,n=VIS_RATE*VIS_SECONDS;
    if(analysis){
        if(vis_at+step>n)vis_at=0;
        ls_audio_analysis_append(analysis,vis_pcm+2*vis_at,step,2,VIS_RATE);vis_at+=step;
    }
    position_ms=(uint32_t)((uint64_t)vis_at*1000/VIS_RATE);
    ls_shim_time_advance(VIS_FRAME_MS*1000);
    struct timespec a,b;clock_gettime(CLOCK_MONOTONIC,&a);
    paint(sf,w,h);
    clock_gettime(CLOCK_MONOTONIC,&b);
    return (b.tv_sec-a.tv_sec)*1e6+(b.tv_nsec-a.tv_nsec)/1e3;
}
typedef struct{double us;unsigned pictures;long grew;bool answered;}vis_cost;
static const char VIS_KEYS[10]={'1','2','3','4','5','6','7','8','9','0'};
static const char *const VIS_NAME[10]={"LEVEL","BANDS","SCAN","WATERFALL","WAVE","SPECTRO","MELODIC","SPECTRUM","SCOPE","TOOLS"};
#define VIS_FRAMES 40
static vis_cost vis_run(tui_surface *sf,tui_cell *cells,int w,int h,int view){
    vis_cost c={0};
    ls_scr_music.key(LS_TK_CHAR,VIS_KEYS[view]);
    for(int i=0;i<8;i++)vis_frame(sf,w,h);         /* settle: buffers sized, caches warm */
    struct mallinfo2 m0=mallinfo2();
    unsigned pictures=plain_pictures;
    double best=1e30;
    /* The best of three runs: the least disturbed by whatever else the
       machine is doing, the same rule for every view. */
    for(int run=0;run<3;run++){
        double total=0;
        for(int i=0;i<VIS_FRAMES;i++){
            total+=vis_frame(sf,w,h);
        }
        if(total<best)best=total;
    }
    c.us=best/VIS_FRAMES;c.pictures=(plain_pictures-pictures)/3;
    struct mallinfo2 m1=mallinfo2();c.grew=(long)m1.uordblks-(long)m0.uordblks;
    /* Input while this view runs: PAUSE then PLAY, each taken on the next frame. */
    int x,y;
    c.answered=locate(cells,w,h,"PAUSE",&x,&y)&&ls_scr_music.touch(x,y)&&state==LS_MUSIC_PAUSED;
    vis_frame(sf,w,h);
    c.answered=c.answered&&locate(cells,w,h,"PLAY",&x,&y)&&ls_scr_music.touch(x,y)&&state==LS_MUSIC_PLAYING;
    vis_frame(sf,w,h);
    return c;
}
/* Generous: LEVEL is the floor, and a picture view does real work. Before
   the fix, SPECTRO over a cached track measured 55-100x here (73x on the P4),
   MELODIC and SPECTRUM 17-18x; after it every view is under 11x, most of
   that the analysis itself, which LEVEL does not run. */
#define VIS_MAX_RATIO 15.0
static void every_view(int w,int h,bool cached){
    vis_fixture();
    size_t n=(size_t)w*h;tui_cell *back=calloc(n,sizeof(*back)),*front=calloc(n,sizeof(*front));
    tui_surface sf;tui_surface_setup(&sf,back,front,w,h);wide=w>h;rounded_height=0;keypad=false;music_muted=false;fixed_peak=0;
    ls_scr_music.enter();
    ls_audio_overview *o=NULL;
    if(cached){
        char cache[512];snprintf(cache,sizeof(cache),"%s/visual-cache",LS_MUSIC_FIXTURES);
        o=ls_audio_overview_new(cache);LS_CHECK(o&&ls_audio_overview_request(o,vis_path,false));
        for(int i=0;i<20000&&o&&!ls_audio_overview_ready(o);i++)ls_audio_overview_step(o,2048);
        LS_CHECK(o&&ls_audio_overview_ready(o));
        overview_now=o;duration_ms=VIS_SECONDS*1000;
    }
    vis_at=0;
    tap_label(&sf,back,w,h,"PLAY");LS_EQ_INT(state,LS_MUSIC_PLAYING);
    vis_cost c[10];
    for(int v=0;v<10;v++)c[v]=vis_run(&sf,back,w,h,v);
    /* LEVEL is 20 us on a quiet fast host: a ratio over so small a frame measures the clock more
       than the view. The floor keeps it to what the guard is for (a view 55-100x LEVEL). */
    const double floor_us=c[0].us>40?c[0].us:40;
    for(int v=0;v<10;v++){
        double ratio=c[v].us/floor_us;
        /* Over the line once is as likely the machine as the view: the
           bench runs eight suites at a time and LEVEL's frame is 70 us, so
           one preemption moves the ratio by several x. Measured again with
           LEVEL beside it, up to three times; the regression this guards
           (55-100x) fails every time. */
        for(int again=0;again<3 && ratio>VIS_MAX_RATIO;again++){
            const vis_cost l=vis_run(&sf,back,w,h,0);
            const vis_cost r=vis_run(&sf,back,w,h,v);
            const double fresh=r.us/(l.us>40?l.us:40);
            if(fresh<ratio){ratio=fresh;c[v].us=r.us*floor_us/(l.us>40?l.us:40);}
        }
        printf("  %dx%d %s %-9s %8.1f us/frame %5.1fx LEVEL  %2u pictures/%d frames  heap %+ld\n",
               w,h,cached?"cached":"live  ",VIS_NAME[v],c[v].us,ratio,c[v].pictures,VIS_FRAMES,c[v].grew);
        LS_CHECK_MSG(ratio<=VIS_MAX_RATIO,"%s at %dx%d %s: %.1fx LEVEL's frame (%.0f us vs %.0f us)",
                     VIS_NAME[v],w,h,cached?"cached":"live",ratio,c[v].us,floor_us);
        LS_CHECK_MSG(c[v].pictures*2<=VIS_FRAMES,"%s at %dx%d: %u new pictures in %d frames - the present copies each one",
                     VIS_NAME[v],w,h,c[v].pictures,VIS_FRAMES);
        LS_CHECK_MSG(c[v].grew<=4096,"%s at %dx%d: heap grew %ld bytes while it ran",VIS_NAME[v],w,h,c[v].grew);
        LS_CHECK_MSG(c[v].answered,"%s at %dx%d: PAUSE/PLAY not answered while it ran",VIS_NAME[v],w,h);
    }
    ls_scr_music.key(LS_TK_CHAR,'1');ls_scr_music.key(LS_TK_CHAR,'s');ls_scr_music.leave();
    overview_now=NULL;duration_ms=594000;position_ms=73000;
    if(o)LS_CHECK(ls_audio_overview_free(o));
    free(back);free(front);
}
LS_CASE(every_view_cost_portrait_cached){every_view(52,70,true);}
LS_CASE(every_view_cost_portrait_live){every_view(52,70,false);}
LS_CASE(every_view_cost_landscape_cached){every_view(118,31,true);}
LS_CASE(every_view_cost_landscape_live){every_view(118,31,false);}
/* Portrait has the tracks around the one playing under the visual: a tap
   there plays that one, without opening the track list. */
LS_CASE(portrait_track_list_under_the_visual){
    tui_cell back[52*70],front[52*70];tui_surface sf;tui_surface_setup(&sf,back,front,52,70);
    wide=false;rounded_height=0;tracks=24;last_play=-1;
    ls_scr_music.enter();ls_scr_music.key(LS_TK_ENTER,0);LS_EQ_INT(last_play,0);
    paint(&sf,52,70);LS_CHECK(contains(back,52,70,"TRACKS 1/24"));LS_CHECK(contains(back,52,70,"VISUAL: LEVEL"));
    int x,y;LS_CHECK(locate(back,52,70,"Shark After Dark",&x,&y));
    LS_CHECK(ls_scr_music.touch(x,y));LS_EQ_INT(last_play,2);
    /* The row under the name is the same track's, for a finger. */
    paint(&sf,52,70);LS_CHECK(locate(back,52,70,"Coral Radio",&x,&y));
    LS_CHECK(ls_scr_music.touch(x,y+1));LS_EQ_INT(last_play,3);
    paint(&sf,52,70);LS_CHECK(contains(back,52,70,"TRACKS 4/24"));
    /* The transport is still all there below it. */
    LS_CHECK(contains(back,52,70,"PAUSE"));LS_CHECK(contains(back,52,70,"VOLUME"));LS_CHECK(contains(back,52,70,"STOP"));
    ls_scr_music.key(LS_TK_CHAR,'s');ls_scr_music.leave();
}
