/* NYC producer and reducer vectors. Standalone to exercise the same EVT
 * assembler as the app as well as the firmware's APDU decoder. */
#include "ls_wx.h"
#include "node.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define NYC 40.7549,-73.984
#define UTC 1797534600u
#define NOW 900000000LL
static node_t node;
static int kind;
static void line(const char *str,void *unused)
{
    node_ev_t ev;
    kind=node_line(&node,str,1234,NULL,&ev);
}
static void evt(void)
{
    const char msg[]="WX1 112233445566 123 4294967295 4294967200 0 -123 5460 100900 15\r\n";
    const char hi[]="HI node=tbeam1w2 mac=112233445566 wx=1";
    node_rx_t rx={0};
    for(int i=1;i<(int)sizeof(msg)-1;i++) {
        node_init(&node);
        line(hi,NULL);
        assert(kind==NL_HI && node.wx.capable);
        node_rx_feed(&rx,(const uint8_t*)msg,i,line,NULL);
        assert(kind==NL_HI);
        node_rx_feed(&rx,(const uint8_t*)msg+i,sizeof(msg)-1-i,line,NULL);
        assert(kind==NL_WX1 && node.wx.value[0]==-123 && node.wx.flags==15);
    }
    line("WX1 112233445566 123 0 40 0 2200 0 0 1",NULL);
    assert(kind==NL_WX1 && node.wx.seq==0 && node.wx.flags==1);
    line("WX1 112233445566 123 0 40 0 2200 0 0 1",NULL);
    assert(kind==NL_BAD);
    line("WX1 112233445566 123 1 41 0 2200 0",NULL);
    assert(kind==NL_BAD);
    line("WX1 112233445566 123 1 41 0 2200 0 0 4",NULL);
    assert(kind==NL_BAD);
    line("WX1 001133445566 123 1 41 0 2200 0 0 1",NULL);
    assert(kind==NL_BAD);
    line("WX1 112233445566 124 1 41 0 2200 0 0 1",NULL);
    assert(kind==NL_WX1);
    node_rx_feed(&rx,(const uint8_t*)msg,16,line,NULL);
    node_rx_reset(&rx);
    node_rx_feed(&rx,(const uint8_t*)msg+16,sizeof(msg)-17,line,NULL);
    assert(kind!=NL_WX1);
    line("HI node=tbeam1w2 mac=112233445566",NULL);
    assert(kind==NL_HI && !node.wx.capable);
    line("WX1 112233445566 124 2 42 0 2200 0 0 1",NULL);
    assert(kind==NL_BAD);
    wx_site s={0};
    lap_observation_t p={.source=LAP_OBS_BEAM,.reporter=123,.seq=7,.metric=LAP_OBS_TEMP,.value=1055,
                         .lat_e7=407549000,.lon_e7=-739840000};
    assert(!wx_beam(&s,&p,NOW));
    p.flags=LAP_OBS_LOCATED|LAP_OBS_UNVERIFIED;
    assert(wx_beam(&s,&p,NOW));
    p.metric++;p.value=4050;
    assert(wx_beam(&s,&p,NOW));
    p.metric++;p.value=101500;
    assert(wx_beam(&s,&p,NOW) && s.flags==7 && !s.trusted && s.temp==1055);
    p.seq++;
    assert(wx_beam(&s,&p,NOW) && s.flags==WX_P);
    p.fix_age=31;
    assert(!wx_beam(&s,&p,NOW));
}

static void units(void)
{
    wx_site s;
    aprs_packet_t a={.position=true,.weather=true,.lat=40.7549,.lon=-73.984,
        .heard_us=NOW,.position_us=NOW,.temperature_valid=true,.temperature_f=68,
        .humidity_valid=true,.humidity=0,.wind_valid=true,.wind_mph=10,
        .gust_valid=true,.gust_mph=20,.rain_valid=true,.rain_hour_hundredths=10,
        .pressure_valid=true,.pressure_tenths_hpa=10132};
    assert(wx_aprs(&s,&a,NOW) && s.flags==63 && s.temp==2000 && s.rh==10000);
    wx_reference home={.call="NYWX-2",.lat=40.7549,.lon=-73.984};
    wx_site match=s;
    assert(!wx_matches(&home,&match));
    strcpy(match.name,"NYWX-2");
    assert(wx_matches(&home,&match));
    strcpy(match.name,"NYWX-3");
    assert(!wx_matches(&home,&match));
    strcpy(match.name,"NYWX-2");
    match.lat+=.002;
    assert(!wx_matches(&home,&match));
    assert(s.gust==894 && s.wind==447 && s.rain==254 && s.pa==101320);
    a.humidity_valid=false;
    assert(wx_aprs(&s,&a,NOW) && !(s.flags&WX_H));
    a.position_us=100;
    assert(!wx_aprs(&s,&a,NOW));
    wx_home pin={.channel=1,.id="12",.model="WX",.lat=40.74,.lon=-73.96};
    lr433_msg_t r={.channel=1,.id="12",.model="WX",.proto=LR433_P_FINEOFFSET_WH24,
        .temp_c=12.25f,.humidity=NAN,.kpa=29,.wind_ms=NAN,.rain_mm=12};
    assert(!wx_sensor(&s,&pin,&r,915000000,NOW));
    pin.assigned=true;
    assert(wx_sensor(&s,&pin,&r,915000000,NOW) && s.temp==1225 && s.flags==WX_T && s.source==WX_915);
    r.rain_mm=13.5;
    assert(wx_sensor(&s,&pin,&r,915000000,NOW) && s.rain==150 && s.flags==(WX_R|WX_T));
    r.rain_mm=1;
    assert(wx_sensor(&s,&pin,&r,915000000,NOW) && !(s.flags&WX_R));
    r.proto=LR433_P_SCHRADER;
    assert(!wx_sensor(&s,&pin,&r,433920000,NOW));
    r.proto=LR433_P_LACROSSE_TX141;r.channel=2;
    assert(!wx_sensor(&s,&pin,&r,433920000,NOW));
    r.channel=1;
    assert(wx_sensor(&s,&pin,&r,433920000,NOW) && s.source==WX_433);
}

static void bounds(void)
{
    wx_site s[]={{.lat=40.745,.lon=-73.999},{.lat=40.745,.lon=-73.969},{.lat=40.77,.lon=-73.984}};
    for(int i=0;i<3;i++) {
        s[i].received=NOW;s[i].trusted=true;s[i].flags=WX_T|WX_P;
        s[i].temp=1400+100*i;s[i].pa=100000+100*i;
    }
    wx_estimate e;
    assert(!wx_estimate_at(s,2,NOW,NYC,false,&e));
    assert(wx_estimate_at(s,3,NOW,NYC,false,&e) && e.value>1400 && e.value<1600 && e.spread==200);
    assert(!wx_estimate_at(s,3,NOW,NYC,true,&e));
    for(int i=0;i<3;i++)s[i].msl=true;
    assert(wx_estimate_at(s,3,NOW,NYC,true,&e));
    assert(!wx_estimate_at(s,3,NOW,40.7801,-73.984,true,&e));
    s[2].temp=3030;
    assert(!wx_estimate_at(s,3,NOW,NYC,false,&e));
    s[2].trusted=false;
    assert(!wx_estimate_at(s,3,NOW,NYC,true,&e));
    s[2].trusted=true;s[2].received=NOW-601000000LL;
    assert(!wx_estimate_at(s,3,NOW,NYC,true,&e));
    s[2].received=NOW;s[2].lat=40.745;
    assert(!wx_estimate_at(s,3,NOW,40.745,-73.984,true,&e));
    s[2].lat=41.112;
    assert(!wx_estimate_at(s,3,NOW,NYC,true,&e));
}

static void age(void)
{
    same_alert_t a={.day=351,.hour=19,.valid_minutes=30,.location_count=1,.locations={36061},.event="SVR"};
    wx_alert alert;
    assert(wx_same(&alert,&a,0,UTC) && alert.expires==UTC+1200 && !alert.partial);
    a.ended=true; a.locations[0]+=200000;
    assert(wx_same(&alert,&a,0,UTC) && alert.partial && alert.code==236061);
    assert(!wx_same(&alert,&a,0,UTC+1200));
    a.test=true;
    assert(!wx_same(&alert,&a,0,UTC));
    uat_weather_reset();
    uint32_t id=611*450+357,rev=0;
    uint8_t p[]={0,0xfc,95,160,128|(id>>16),(id>>8)&255,id&255,249,249,249,249}; /* 23:58 */
    static uat_weather_block_t b[64];
    assert(uat_weather_apdu(p,sizeof p,NOW));
    assert(uat_weather_snapshot(&rev,b)==1);
    int sec;
    uint32_t midnight=UTC-UTC%86400+120;
    assert(wx_radar_at(b,1,NYC,midnight,NOW,&sec)==1 && sec==240);
    assert(wx_radar_at(b,1,40.82,-73.98,midnight,NOW,&sec)==-1);
    assert(wx_radar_at(b,1,NYC,0,NOW,&sec)==-1);
    assert(wx_radar_at(b,1,NYC,midnight+961,NOW,&sec)==-1);
    assert(wx_radar_at(b,1,NYC,midnight,NOW+1200000001LL,&sec)==-1);
    assert(uat_weather_apdu(p,sizeof p,NOW+1) && uat_weather_snapshot(&rev,b)==-1);
    p[3]=144;p[7]=255; /* older */
    assert(uat_weather_apdu(p,sizeof p,NOW+2) && uat_weather_snapshot(&rev,b)==-1);
    p[2]=0;p[3]=16;p[4]&=127;p[7]=0;
    assert(uat_weather_apdu(p,8,NOW+3) && uat_weather_snapshot(&rev,b)==1);
    assert(wx_radar_at(b,1,NYC,midnight,NOW+4,&sec)==0);
    b[1]=b[0]; b[1].product=64; b[1].scale=1;memset(b[1].pixels,4,128);
    assert(wx_radar_at(b,2,NYC,midnight,NOW+4,&sec)==0);
    b[0].valid=false;
    assert(wx_radar_at(b,2,NYC,midnight,NOW+4,&sec)==4);
    b[1].day=1;b[1].month=5;
    assert(wx_radar_age(b+1,midnight,NOW+4)<0);
}

int main(int argc,char **argv)
{
    assert(argc==2);
    if(!strcmp(argv[1],"evt"))evt();
    else if(!strcmp(argv[1],"units"))units();
    else if(!strcmp(argv[1],"bounds"))bounds();
    else if(!strcmp(argv[1],"age"))age();
    else assert(0);
    printf("NYC weather %s passed\n",argv[1]);
}
