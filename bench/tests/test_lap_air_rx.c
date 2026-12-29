/* Made-up broadcasts only. No radio, serial or board access. */
#include "ls_test.h"
#include "lap_air_rx.h"
#include <string.h>

static const uint8_t fan[]={0x41,0x20,1,2,22,108,1,245,73,255,0,0x40,0,0,0};
static const uint8_t raw[]={24,97,2,65,2,3,0,1,2,22,108,1,245,73,255,0,0,0,0,0,0,0,192,237,30};
static const char sentence[]="$PFLAA,0,-123,431,12,2,ABC123,112,,34,0.5,1,0*1F\r\n";
static size_t serial;
static unsigned flags,closed;
static lap_packet_config_t conf;
int lap_packet_open(int radio,const lap_packet_config_t *c) { conf=*c;return radio; }
void lap_packet_close(int h) { (void)h; closed++; }
int lap_packet_read(int h,void *p,size_t n,lap_packet_meta_t *m)
{
    (void)h;
    if (n<sizeof fan) return -1;
    memcpy(p,fan,sizeof fan);m->flags=flags;return sizeof fan;
}
int lap_pin_uart_open(const char *port,uint32_t baud) { return *port && baud==38400?2:-1; }
int lap_pin_uart_read(int h,void *p,size_t n)
{
    (void)h;
    if (!n || !sentence[serial]) return 0;
    *(char *)p=sentence[serial++];return 1;
}
int lap_pin_uart_close(int h) { (void)h;closed++;return 0; }

LS_CASE(traffic_crc_and_manchester)
{
    uint8_t bits[50]={0};
    lap_air_report_t r;
    for(unsigned k=0;k<200;k++)
        bits[k/4]|=((raw[k/8]&(128>>(k%8)))?1:2)<<(6-k%4*2);
    for(unsigned i=0;i<50;i++)LS_CHECK(!lap_air_parse(LAP_ADSL_8682,bits,i,&r));
    LS_CHECK(lap_air_parse(LAP_ADSL_8684,bits,50,&r));
    LS_CHECK(r.lat==1 && r.lon==-1 && r.address_type==1 && r.aircraft_type==2);
    for (unsigned i=0;i<400;i++) {
        bits[i/8]^=1<<(i%8);
        LS_CHECK(!lap_air_parse(LAP_ADSL_8682,bits,50,&r));
        bits[i/8]^=1<<(i%8);
    }
    for (unsigned i=0;i<200;i++) {
        bits[i/4]^=3<<(i%4*2);
        LS_CHECK(!lap_air_parse(LAP_ADSL_8682,bits,50,&r));
        bits[i/4]^=3<<(i%4*2);
    }
}
LS_CASE(fanet_type_one_and_radio_sessions)
{
    lap_air_rx_t rx={0};
    lap_air_report_t r;
    closed=0; flags=0;
    for(unsigned i=0;i<sizeof fan;i++)LS_CHECK(!lap_air_parse(LAP_FANET_868,fan,i,&r));
    LS_EQ_INT(lap_air_listen(&rx,LAP_FANET_920,1,NULL,0),0);
    LS_CHECK(conf.frequency_hz==920800000 && conf.bandwidth_hz==500000 && conf.crc && conf.sync_word==0xf1);
    LS_EQ_INT(lap_air_next(&rx,&r),1);
    LS_CHECK(r.address==0x200201 && r.aircraft_type==4 && r.lat==1 && r.lon==-1);
    flags=LAP_DATA_NO_CRC;LS_EQ_INT(lap_air_next(&rx,&r),0);
    flags=LAP_DATA_REPLAY;LS_EQ_INT(lap_air_next(&rx,&r),0);
    lap_air_close(&rx);lap_air_close(&rx);LS_EQ_INT(closed,1);
    LS_EQ_INT(lap_air_listen(&rx,LAP_ADSL_8684,0,NULL,0),0);
    LS_CHECK(conf.frequency_hz==868400000 && conf.sync_word==0x95a69a65 && conf.payload_bytes==50);
    lap_air_close(&rx);
}
LS_CASE(relative_reports)
{
    lap_air_rx_t rx={0};
    lap_air_report_t r;
    closed=0;serial=0;
    LS_EQ_INT(lap_air_listen(&rx,LAP_PFLAA,0,"test",38400),0);
    LS_EQ_INT(lap_air_next(&rx,&r),1);
    LS_CHECK(r.relative && r.address==0xabc123 && r.north_m==-123 && r.east_m==431 && r.vertical_m==12);
    LS_EQ_INT(lap_air_next(&rx,&r),0);
    lap_air_close(&rx);LS_EQ_INT(closed,1);
    char bad[sizeof sentence];memcpy(bad,sentence,sizeof bad);bad[9]='9';
    LS_CHECK(!lap_air_parse(LAP_PFLAA,(uint8_t*)bad,sizeof bad-1,&r));
    for(unsigned i=0;i<sizeof sentence-3;i++)LS_CHECK(!lap_air_parse(LAP_PFLAA,(const uint8_t *)sentence,i,&r));
}
