"""Exercise the on-device module layout with the real cell renderer, no hardware."""
from pathlib import Path
import subprocess
import tempfile

fw = Path(__file__).resolve().parents[2]
core = fw/'components/apps/tui/tuilib'
ui = (fw/'main/ls_module_ui.inc').read_text(encoding='utf8')
store = (fw/'main/ls_module_store.inc').read_text(encoding='utf8')
src = r'''
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "tui_core.h"
typedef int esp_partition_t;
typedef int esp_app_desc_t;
#define EXT_RAM_BSS_ATTR
#define LS_ATTR_FAINT 8
#define ls_ink(role,attr) (attr)
#define ESP_OK 0
static int ls_nvs_run(int job,void *data,int len) { return ESP_OK; }
#define game_slot 0
#define game_start() assert(0)
#define game_note NULL
#define ls_app_open_id(id) assert(0)
#define ls_fill_dither(sf,r,kind,hue) tui_fill(sf,r,'.',hue)
static unsigned now;
#define esp_timer_get_time() ((uint64_t)now*85000)
static unsigned s_saved;
static char guest_title[16]="LONG TITLE 1234";
#define guest_broken(d) false
''' + store[store.index('#define MOD_ROOT'):store.index('/* A guest is locked')] + \
    ui[ui.index('typedef enum'):ui.index('static void mod_start')] + \
    r'''
static int jobs;
static void mod_start(mod_op_t op) { ++jobs; library.op=op; }
''' + ui[ui.index('static void mod_action'):ui.index('static bool mod_touch')] + \
    ui[ui.index('#define MC_TITLE'):ui.index('static void mod_register')] + r'''
static tui_cell back[140*80],front[140*80];
static tui_surface sf;
static int frames;
static void check(tui_rect a) {
    tui_frame_begin(&sf);
    mod_draw(&sf,a);
    ++frames;
    for (int i=0;i<mui.n;i++) {
        tui_rect r=mui.hits[i].r;
        assert(r.w>=7 && r.h>=3 && r.x>=a.x && r.y>=a.y);
        assert(r.x+r.w<=a.x+a.w && r.y+r.h<=a.y+a.h);
        for (int j=0;j<i;j++) assert(tui_rect_empty(tui_rect_intersect(r,mui.hits[j].r)));
        assert(back[r.y*sf.w+r.x].ch=='+');
        assert(back[(r.y+2)*sf.w+r.x+r.w-1].ch=='+');
        if (library.pinned && library.present) assert(mui.hits[i].id!=B_CONFIRM);
    }
    for (int y=0;y<sf.h;y++) for(int x=0;x<sf.w;x++)
        if(!tui_rect_contains(a,x,y)) assert(back[y*sf.w+x].ch==' ');
}
int main(void) {
    for(int i=0;i<64;i++) snprintf(library.names[i],96,"%.90d.bin",i);
    library.card=library.ready=library.present=true;
    int sizes[][2]={{52,64},{118,28},{38,22},{88,22},{40,40},{70,25},{64,60},{90,48}};
    for (unsigned s=0;s<sizeof(sizes)/sizeof(*sizes);s++) {
        int w=sizes[s][0], h=sizes[s][1];
        tui_surface_setup(&sf,back,front,w+4,h+4);
        tui_rect a=tui_rect_make(2,2,w,h);
        for (int pin=0;pin<2;pin++) {
            library.pinned=pin;
            for(int n=0;n<=64;n++) {
                library.count=n;
                int found=0;
                mui.page=0;
                do {
                    now+=7;
                    check(a);
                    for (int i=0;i<mui.n;i++) if (mui.hits[i].id>=B_FILE)
                        assert(mui.hits[i].id==B_FILE+found++);
                    ++mui.page;
                } while(mui.page*mui.rows<n);
                assert(found==n);
            }
            mui.park=true; check(a); mui.park=false;
            library.reviewed=true; check(a); library.reviewed=false;
            mod_busy=true; library.op=M_LOAD;
            for(unsigned p=1;p<=95;p++){mod_step(p);check(a);assert(!mui.n);}
            library.op=M_PARK;
            for(unsigned p=1;p<=25;p++){mod_step(p);check(a);assert(!mui.n);}
            library.op=M_HOME;
            for(unsigned p=1;p<=99;p++){mod_step(p);check(a);assert(!mui.n);}
            mod_busy=false;
        }
        library.count=1;
        for(now=0;now<360;now++) check(a);
        library.ready=false;
        library.held="Update on trial. Rescan soon."; check(a);
        library.held=0; check(a);
        /* running from slot 2: the slot panel offers the move, and only the
           sheet behind it confirms */
        library.present=false; library.away=true; library.held="LakeShark runs in slot 2."; check(a);
        int found=0;
        for (int i=0;i<mui.n;i++) { found+=mui.hits[i].id==B_HOME; assert(mui.hits[i].id!=B_CONFIRM); }
        assert(found==1);
        mui.home=true; check(a);
        assert(mui.n==2 && mui.hits[0].id==B_CANCEL && mui.hits[1].id==B_CONFIRM);
        mui.home=library.away=false;
        /* back in slot 1: the spare copy counts as free */
        library.ready=library.spare=true; check(a);
        library.reviewed=true; library.pinned=true; check(a);
        found=0;
        for (int i=0;i<mui.n;i++) found+=mui.hits[i].id==B_CONFIRM;
        assert(found==1);
        library.reviewed=library.spare=false;
        library.ready=library.present=true;
    }
    /* A STORE request waits for the scan and opens one matching preview. */
    tui_rect a=tui_rect_make(2,2,90,48);
    library.count=3;
    strcpy(library.names[0],"demo-1.0.bin");
    strcpy(library.names[1],"demo-more-2.0.bin");
    strcpy(library.names[2],"demox-2.0.bin");
    strcpy(mui.ask,"demo");
    mui.refresh=mod_busy=true;
    library.op=M_SCAN;
    check(a);
    assert(!jobs && mui.ask[0]);
    mod_busy=false;
    check(a);
    assert(jobs==1 && library.op==M_PREVIEW && !strcmp(library.file,library.names[0]));
    assert(!mui.ask[0]);
    mui.refresh=true;
    check(a);
    assert(jobs==1);
    strcpy(mui.ask,"absent");
    mui.refresh=true;
    check(a);
    assert(!mui.ask[0] && jobs==1);
    printf("%d module frames OK, 8 screen sizes, all page counts, pin states, reviews and transfers\n",frames);
}
'''
with tempfile.TemporaryDirectory() as td:
    f = Path(td)/'ui.c'
    f.write_text(src, encoding='utf8')
    exe = f.with_suffix('.exe')
    subprocess.run(['gcc','-std=c11','-Wall','-I',str(core),str(f),str(core/'tui_core.c'),'-o',str(exe)], check=True)
    subprocess.run([str(exe)],check=True)
