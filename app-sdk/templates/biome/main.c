/* RF BIOME • LakeShark adapter. The graphics never see packets or addresses. */
#include "lakeshark_app.h"
#include "engine.h"
#include "biome_scene.h"
#include <string.h>
static int show_meter;
static int portrait,ble,activity,strength,packets,have_mesh;
static uint32_t last_frame,last_poll,last_mesh,mesh_total,serial;
static lap_ble_dev_t nearby[24];
static lap_mesh_self_t mesh;
static uint16_t *image;
static void restart(void){
    memcpy(edit(),biome_scene,sizeof(Pack));
    reset(portrait,3);
    image=0;
}
static void enter(void){
    sky_seed(lap_random());
    show_meter=0;portrait=-1;have_mesh=0;
    last_frame=last_poll=last_mesh=mesh_total=serial=0;
    ble=activity=strength=packets=0;image=0;
    lap_immersive(true);
    lap_keep_awake(true);
    lap_ble_scan(true);
}
static void leave(void){
    lap_ble_scan(false);lap_keep_awake(false);lap_immersive(false);
}
static void sample(void){
    int n=lap_ble_devices(nearby,24);
    ble=strength=0;
    for(int i=0;i<n;i++){
        if(nearby[i].age_ms>=1800)continue;
        ble++;
        int s=(nearby[i].rssi+100)*100/65;
        if(s>strength)strength=s>100?100:s;
    }
    memset(nearby,0,sizeof(nearby));
    if(lap_mesh_self(&mesh)&&mesh.running){
        if(have_mesh && mesh.rx_packets>last_mesh){
            uint32_t delta=mesh.rx_packets-last_mesh;
            packets=delta>4?4:(int)delta;
            mesh_total+=delta;
        }
        last_mesh=mesh.rx_packets;have_mesh=1;
    }else have_mesh=0;
    memset(&mesh,0,sizeof(mesh));
    activity=ble>12?100:ble*8;
}
static void draw(void){
    int cols=lap_cols(),rows=lap_rows(),cw=0,ch=0;
    if(cols<1||rows<1)return;
    lap_cell_px(&cw,&ch);
    int p=cols*cw<rows*ch;
    if(p!=portrait){portrait=p;restart();}
    uint32_t now=lap_millis();
    if(!image||now-last_poll>=500){last_poll=now;sample();}
    if(!image||now-last_frame>=(width()>216||height()>216?30u:48u)){
        inputs(ble,show_meter,0,mesh_total>99?99:(int)mesh_total);
        last_frame=now; image=render(activity,strength,packets);
        packets=0;serial++;
    }
    lap_image(0,0,cols,rows,image,width(),height(),serial);
}
static bool key(lap_key_t k,char c){
    if(k==LAP_KEY_CHAR&&c=='h'){show_meter=!show_meter;return true;}
    return false;
}
static bool touch(int x,int y){(void)x;(void)y;lap_exit();return true;}
/* SETTINGS > DISPLAY > Screensaver offers it, and HOME opens it when idle. */
LAP_SCREENSAVER();
LAP_APP(.id="@ID@",.name="@NAME@",.sub="@SUB@",.version="1.0",
        .author="@AUTHOR@",.color=LAP_CYAN,
        .icon_art={"     .    ","  . (O)   ","   /\\  /\\ ","  /  \\/  \\"," ~~~~~~~~ ","   ~~~~   "},
        .enter=enter,.leave=leave,.draw=draw,.key=key,.touch=touch);
