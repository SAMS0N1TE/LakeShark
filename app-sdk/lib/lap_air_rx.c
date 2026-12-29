/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Original decoders. EASA ADS-L 4 SRD860 Issue 2 B.3, C.2, D-G,
 * FANET protocol.txt (3s1d/fanet-stm32), FTD-012 section 8.2. */
#include "lap_air_rx.h"
#include <string.h>

static int s24(const uint8_t *p)
{
    int v = p[0] | p[1]<<8 | p[2]<<16;
    return (v ^ 0x800000) - 0x800000;
}

static bool position(const uint8_t *p, lap_air_report_t *r)
{
    r->lat = s24(p)/93206.0;
    r->lon = s24(p+3)/46603.0;
    return r->lat >= -90 && r->lat <= 90 && r->lon >= -180 && r->lon <= 180;
}

static bool fanet(const uint8_t *p, size_t n, lap_air_report_t *r)
{
    if (n<15 || n>17 || (p[0]&0xbf)!=1 || !p[1] || p[1]==255) return false;
    unsigned id = p[2] | p[3]<<8;
    if (!id || id==65535) return false;
    r->address = (uint32_t)p[1]<<16 | id;
    r->aircraft_type = (p[11]>>4)&7;
    return position(p+4,r);
}

static bool adsl(const uint8_t *chips, size_t n, lap_air_report_t *r)
{
    /* M-band after the sync word. Each pair must be complementary. */
    uint8_t b[25]={0};
    if (n!=2*sizeof b) return false;
    for (unsigned i=0;i<n;i++) for (int k=6;k>=0;k-=2) {
        unsigned pair = chips[i]>>k & 3;
        if (pair==0 || pair==3) return false;
        b[i/2] = (b[i/2]<<1) | (pair==1);
    }
    /* Version 1, no signature, key index 3 (scrambling disabled), CRC.
       Never interpret a scrambled or private payload. */
    if (b[0]!=24 || b[1]!=0x61 || b[2]!=2 || (b[6]&64) || (b[21]&128)) return false;
    uint32_t crc=0;
    for (unsigned i=1;i<sizeof b;i++) {
        crc ^= (uint32_t)b[i]<<16;
        for (int j=0;j<8;j++) crc = (crc<<1) ^ ((crc&0x800000)?0xfff409u:0);
    }
    if (crc&0xffffff) return false;
    r->address_type = b[3]&63;
    r->address = (b[3]>>6) | b[4]<<2 | b[5]<<10 | (b[6]&63)<<18;
    r->relayed = (b[6]&128)!=0;
    r->aircraft_type = b[8]&31;
    return position(b+9,r);
}

static int hex(int c)
{
    if (c>='0' && c<='9') return c-'0';
    if (c>='A' && c<='F') return c-'A'+10;
    if (c>='a' && c<='f') return c-'a'+10;
    return -1;
}

static bool decimal(const char *s,int *out)
{
    bool neg = *s=='-';
    if (neg) s++;
    if (!*s) return false;
    int v=0;
    for (;*s;s++) {
        if (*s<'0' || *s>'9' || v>99999) return false;
        v = v*10 + (*s-'0');
    }
    *out = neg?-v:v;
    return true;
}

static bool pflaa(const uint8_t *p, size_t n, lap_air_report_t *r)
{
    char line[128], *field[14];
    if (n>=sizeof line || n<18 || memcmp(p,"$PFLAA,",7)) return false;
    if (p[n-1]=='\n') n--;
    if (p[n-1]=='\r') n--;
    if (p[n-3]!='*') return false;
    unsigned num=1;
    int sum=0;
    field[0]=line+7;
    for (size_t i=1;i<n-3;i++) {
        if (p[i]<32 || p[i]>126 || p[i]=='*' || p[i]=='$') return false;
        sum ^= p[i];
        line[i]=p[i];
        if (i>6 && p[i]==',') {
            if (num>=14) return false;
            line[i]=0;
            field[num++]=line+i+1;
        }
    }
    line[n-3]=0;
    if (sum/16!=hex(p[n-2]) || sum%16!=hex(p[n-1]) || num<11) return false;
    /* No bearing-only targets or device-local no-track reports. */
    if (num>=12 && *field[11] && strcmp(field[11],"0")) return false;
    int kind;
    if (!decimal(field[1],&r->north_m) || !decimal(field[2],&r->east_m) ||
        !decimal(field[3],&r->vertical_m) || !decimal(field[4],&kind) ||
        kind<0 || kind>3 || strlen(field[5])!=6 ||
        strlen(field[10])!=1 || hex(field[10][0])<0) return false;
    r->address_type=kind;
    for (int i=0;i<6;i++) {
        int v=hex(field[5][i]);
        if (v<0) return false;
        r->address=r->address*16+v;
    }
    r->aircraft_type=hex(field[10][0]);
    r->relative=true;
    return true;
}

bool lap_air_parse(lap_air_input_t input,const uint8_t *p,size_t n,lap_air_report_t *out)
{
    lap_air_report_t r={.input=input};
    if (!p || !out) return false;
    switch (input) {
    case LAP_FANET_868: case LAP_FANET_920: if (!fanet(p,n,&r)) return false; break;
    case LAP_ADSL_8682: case LAP_ADSL_8684: if (!adsl(p,n,&r)) return false; break;
    case LAP_PFLAA: if (!pflaa(p,n,&r)) return false; break;
    default: return false;
    }
    *out=r;
    return true;
}

int lap_air_listen(lap_air_rx_t *rx,lap_air_input_t input,int radio,const char *uart,uint32_t baud)
{
    if (!rx || rx->open) return LAP_IO_EINVAL;
    lap_packet_config_t c={.size=sizeof c,.version=1,.frequency_hz=868200000};
    int h;
    if (input==LAP_PFLAA) {
        if (!uart || !baud) return LAP_IO_EINVAL;
        h=lap_pin_uart_open(uart,baud);
    } else {
        if (input==LAP_FANET_868 || input==LAP_FANET_920) {
            if (input==LAP_FANET_920) c.frequency_hz=920800000;
            c.modulation=LAP_MOD_LORA;
            c.sf=7; c.coding_rate=5; c.crc=1; c.preamble=8;
            c.bandwidth_hz=input==LAP_FANET_868?250000:500000;
            c.sync_word=0xf1; c.sync_bits=8;
        } else if (input==LAP_ADSL_8682 || input==LAP_ADSL_8684) {
            if (input==LAP_ADSL_8684) c.frequency_hz=868400000;
            c.modulation=LAP_MOD_FSK;
            c.bitrate=100000; c.deviation_hz=50000; c.bandwidth_hz=200000;
            c.sync_bits=32; c.payload_bytes=50; c.preamble=8;
            for (int k=15;k>=0;k--) c.sync_word=c.sync_word*4+((0x724b>>k&1)?1:2);
        } else return LAP_IO_EINVAL;
        h=lap_packet_open(radio,&c);
    }
    if (h<0) return h;
    *rx=(lap_air_rx_t){.open=true,.handle=h,.input=input};
    return 0;
}

int lap_air_next(lap_air_rx_t *rx,lap_air_report_t *out)
{
    if (!rx || !rx->open || !out) return LAP_IO_EINVAL;
    if (rx->input!=LAP_PFLAA) {
        uint8_t data[LAP_PACKET_MAX];
        lap_packet_meta_t m={0};
        int n=lap_packet_read(rx->handle,data,sizeof data,&m);
        if (n<=0) return n;
        if (m.flags&(LAP_DATA_REPLAY|LAP_DATA_SYNTHETIC)) return 0;
        if (rx->input<=LAP_FANET_920 && (m.flags&LAP_DATA_NO_CRC)) return 0;
        return lap_air_parse(rx->input,data,n,out);
    }
    for (int i=0;i<128;i++) {
        uint8_t c;
        int n=lap_pin_uart_read(rx->handle,&c,1);
        if (n<=0) return n;
        if (c=='$') rx->used=0;
        if (!rx->used && c!='$') continue;
        rx->line[rx->used++]=c;
        if (c=='\n') {
            n=rx->used; rx->used=0;
            return lap_air_parse(LAP_PFLAA,(const uint8_t *)rx->line,n,out);
        }
        if (rx->used==sizeof rx->line) rx->used=0;
    }
    return 0;
}

void lap_air_close(lap_air_rx_t *rx)
{
    if (!rx || !rx->open) return;
    if (rx->input==LAP_PFLAA) lap_pin_uart_close(rx->handle);
    else lap_packet_close(rx->handle);
    rx->open=false;
}
