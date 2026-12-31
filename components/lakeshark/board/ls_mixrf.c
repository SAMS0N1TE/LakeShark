#include "../core/ls_mem_plain.h"
#include "ls_mixrf.h"
#ifndef LS_MIXRF_HOST
#include "tx_protection.h"
#include "ls_tx_unlock.h"
#endif
#include "ls_mixrf_control.h"
#include "ls_mixrf_live.h"
#include "ls_mixrf_raw.h"
#include "esp_attr.h"

#include "ls_cc_capture.h"
#include "ls_nfc_suite.h"
#include "ls_nfc.h"
#ifndef LS_MIXRF_HOST
#include "ls_trail.h"
#include "ls_board.h"
#include "ls_lora_port.h"
#include "ls_keypad.h"
#include "ls_spi.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "subghz_file.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#endif
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "ls_textpack.h"

#ifdef LS_BOARD_MIX_CC_CS
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static ls_mixrf_status_t state;
static bool started,want_nfc,want_card,reprobe;

static spi_device_handle_t cc_dev,nrf_dev,nfc_dev;
static spi_transaction_t transaction;
static uint8_t bus_tx[68] __attribute__((aligned(4))),bus_rx[68] __attribute__((aligned(4)));
static esp_err_t transfer_error;
static bool tx_active,tx_pending,tx_done,tx_ok,tx_cancelled,tx_idle;
static uint32_t tx_hz;
static int tx_dbm;
static int32_t *tx_pulses;
static size_t tx_count;
static bool tx_fsk;
static subghz_cc_fsk_t tx_mod;

static EXT_RAM_BSS_ATTR live_t live;
static EXT_RAM_BSS_ATTR mixrf_raw_t raw;
static cc_plan_t plan;
static packet_plan_t pipe_config;
static unsigned cc_epoch,nrf_epoch,nfc_epoch;
static bool automatic,tx_async;
static TaskHandle_t worker_handle;

static uint32_t now_ms(void){return (uint32_t)(esp_timer_get_time()/1000);}
static void wake_worker(void){if(worker_handle)xTaskNotifyGive(worker_handle);}

#define LIVE_READER(name) \
bool ls_mixrf_##name(unsigned age,ls_mixrf_##name##_t *out) \
{ \
    portENTER_CRITICAL(&lock); \
    bool ok=out && age<live.name##_ring.count; \
    if(ok)*out=live.name[live_index(live.name##_ring,LIVE_CAP(live.name),age)]; \
    portEXIT_CRITICAL(&lock); \
    return ok; \
}
LIVE_READER(level)
LIVE_READER(row)
LIVE_READER(packet)
LIVE_READER(nfc_point)

bool ls_mixrf_spectrum(ls_mixrf_spectrum_t *out)
{
    portENTER_CRITICAL(&lock);
    bool ok=out && live.spectrum.bins;
    if(ok)*out=live.spectrum;
    portEXIT_CRITICAL(&lock);
    return ok;
}
bool ls_mixrf_tag(ls_mixrf_tag_t *out)
{
    portENTER_CRITICAL(&lock);
    bool ok=out && live.have_tag;
    if(ok)*out=live.tag;
    portEXIT_CRITICAL(&lock);
    return ok;
}
bool ls_mixrf_burst(ls_mixrf_burst_t *out)
{
    portENTER_CRITICAL(&lock);
    bool ok=out && live.edges;
    if(ok){
        out->ms=live.caught_ms;
        out->hz=live.caught.hz;
        out->fsk=live.caught.profile.fsk;
        out->total=live.edges;
        out->clipped=live.edges>LIVE_CAP(out->us);
        out->count=out->clipped?LIVE_CAP(out->us):live.edges;
        memcpy(out->us,live.us,out->count*sizeof(out->us[0]));
    }
    portEXIT_CRITICAL(&lock);
    return ok;
}

static bool cc_ready(void)
{
    int64_t deadline=esp_timer_get_time()+2000;
    while(gpio_get_level(LS_BOARD_SPI_MISO_GPIO)) {
        if(esp_timer_get_time()>=deadline)return false;
        esp_rom_delay_us(2);
    }
    return true;
}
static bool transfer(spi_device_handle_t dev,int cs,uint8_t command,uint8_t data,uint8_t *out,bool ready)
{
    if(!dev || ls_spi_hold(dev)!=ESP_OK)return false;
    gpio_set_level(cs,0);
    bool ok=!ready || cc_ready();
    if(!ok)transfer_error=ESP_ERR_TIMEOUT;
    transaction=(spi_transaction_t){.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA,.length=out?16:8};
    transaction.tx_data[0]=command;transaction.tx_data[1]=data;
    if(ok){esp_err_t err=spi_device_polling_transmit(dev,&transaction);if(err!=ESP_OK)transfer_error=err;ok=err==ESP_OK;}
    gpio_set_level(cs,1);spi_device_release_bus(dev);
    if(ok && out)*out=transaction.rx_data[1];
    return ok;
}
static bool cc_read(uint8_t reg,uint8_t *v)
{return transfer(cc_dev,LS_BOARD_MIX_CC_CS,reg|0xc0,0,v,true);}
static bool cc_write(uint8_t reg,uint8_t v)
{uint8_t ignored;return transfer(cc_dev,LS_BOARD_MIX_CC_CS,reg,v,&ignored,true);}
static bool cc_strobe(uint8_t strobe)
{return transfer(cc_dev,LS_BOARD_MIX_CC_CS,strobe,0,NULL,true);}
static bool nrf_write(uint8_t reg,uint8_t value)
{uint8_t ignored;return transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,0x20|reg,value,&ignored,false);}
static bool radio_bytes(spi_device_handle_t dev,int cs,const uint8_t *tx,uint8_t *rx,unsigned n)
{
    if(!dev || n>sizeof(bus_tx) || ls_spi_hold(dev)!=ESP_OK)return false;
    transaction=(spi_transaction_t){.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA,.length=n*8};
    if(n<=4)memcpy(transaction.tx_data,tx,n);
    else {memcpy(bus_tx,tx,n);transaction.flags=0;transaction.tx_buffer=bus_tx;transaction.rx_buffer=bus_rx;}
    gpio_set_level(cs,0);
    esp_err_t err=spi_device_polling_transmit(dev,&transaction);
    gpio_set_level(cs,1);spi_device_release_bus(dev);
    if(err!=ESP_OK){transfer_error=err;return false;}
    if(rx)memcpy(rx,n<=4?transaction.rx_data:bus_rx,n);
    return true;
}
static bool scan_start(void)
{
    gpio_set_level(LS_BOARD_MIX_NRF_CE,0);
    if(!cc_dev && ls_spi_device(LS_SPI_RADIO,-1,0,1000000,1,&cc_dev)!=ESP_OK)return false;
    nrf_dev=cc_dev;
    /* No automatic acknowledgements or enabled packet pipes: energy only. */
    bool ok=nrf_write(1,0) && nrf_write(2,0) && nrf_write(6,7) && nrf_write(0,0x0f);
    uint8_t config=0,ack=255;
    ok=ok && transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,0,0,&config,false) &&
        transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,1,0,&ack,false) && (config&3)==3 && ack==0;
    if(ok)esp_rom_delay_us(1600);
    return ok;
}
static void scan_stop(void)
{
    gpio_set_level(LS_BOARD_MIX_NRF_CE,0);
    if(nrf_dev) {
        nrf_write(0,0x0c);
        if(nrf_dev==cc_dev || ls_spi_remove(LS_SPI_RADIO,nrf_dev)==ESP_OK)nrf_dev=NULL;
    }
}
static bool scan_channel(uint8_t channel,bool *hit)
{
    uint8_t rpd=0;
    bool ok=nrf_write(5,channel);
    if(ok) {
        gpio_set_level(LS_BOARD_MIX_NRF_CE,1);
        /* 130 us RX settling plus at least 40 us for the power detector. */
        esp_rom_delay_us(200);
        ok=transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,9,0,&rpd,false) && rpd<=1;
        gpio_set_level(LS_BOARD_MIX_NRF_CE,0);
    }
    *hit=rpd!=0;
    return ok;
}
/* PRX only, with EN_AA verified clear by scan_start. A 3-byte
   address is the shortest documented correlator. No wildcard mode. */
static bool packet_start(packet_plan_t p)
{
    uint8_t address[]={0x2a,p.address,p.address>>8,p.address>>16};
    if(!nrf_write(0,p.crc?0x0f:0x03) || !nrf_write(3,1) ||
       !nrf_write(5,p.channel) || !nrf_write(0x11,p.width) ||
       !radio_bytes(nrf_dev,LS_BOARD_MIX_NRF_CS,address,NULL,4) ||
       !transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,0xe2,0,NULL,false) ||
       !nrf_write(7,0x70) || !nrf_write(2,1))return false;
    gpio_set_level(LS_BOARD_MIX_NRF_CE,1);
    return true;
}
static bool packet_drain(packet_plan_t p)
{
    uint8_t cmd[33]={0x61},rx[33];
    for(unsigned i=0;i<3;i++){
        uint8_t fifo;
        if(!transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,0x17,0,&fifo,false) || fifo==0xff)return false;
        if(fifo&1)break;
        if(!radio_bytes(nrf_dev,LS_BOARD_MIX_NRF_CS,cmd,rx,p.width+1) ||
           (rx[0]&0x0e) || !nrf_write(7,0x40))return false;
        ls_mixrf_packet_t packet={.ms=now_ms(),.channel=p.channel,.len=p.width,.crc=p.crc};
        memcpy(packet.data,rx+1,p.width);
        portENTER_CRITICAL(&lock);
        LIVE_ADD(packet,packet);
        portEXIT_CRITICAL(&lock);
    }
    return true;
}
static bool scan_slice(uint8_t *channel)
{
    for(int i=0;i<4;i++){
        bool hit;
        uint8_t ch=*channel;
        if(!scan_channel(ch,&hit))return false;
        live.sampling.hit[ch]=hit;
        portENTER_CRITICAL(&lock);
        unsigned old=state.occupancy[ch];
        state.occupancy[ch]=(uint8_t)(hit?old+(255-old+7)/8:old*7/8);
        state.channel=ch;
        state.energy_hits+=hit;
        if(++ch==LS_MIXRF_CHANNELS){
            ch=0;
            live.sampling.ms=now_ms();
            LIVE_ADD(row,live.sampling);
            state.sweeps++;
        }
        portEXIT_CRITICAL(&lock);
        *channel=ch;
    }
    return true;
}
static bool cc_reset(void)
{
    if(!cc_dev || ls_spi_hold(cc_dev)!=ESP_OK)return false;
    /* Synchronize CS before SRES, then wait for reset completion with CS low. */
    gpio_set_level(LS_BOARD_MIX_CC_CS,1);esp_rom_delay_us(5);
    gpio_set_level(LS_BOARD_MIX_CC_CS,0);esp_rom_delay_us(10);
    gpio_set_level(LS_BOARD_MIX_CC_CS,1);esp_rom_delay_us(50);
    gpio_set_level(LS_BOARD_MIX_CC_CS,0);
    transaction=(spi_transaction_t){.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA,.length=8};
    transaction.tx_data[0]=0x30;
    bool ready=cc_ready();
    esp_err_t err=ready?spi_device_polling_transmit(cc_dev,&transaction):ESP_ERR_TIMEOUT;
    if(err!=ESP_OK)transfer_error=err;
    bool ok=err==ESP_OK && cc_ready();
    gpio_set_level(LS_BOARD_MIX_CC_CS,1);
    spi_device_release_bus(cc_dev);
    esp_rom_delay_us(100);
    return ok;
}
static bool nfc_watch_start(void)
{
    if(!nfc_dev && ls_spi_device(LS_SPI_RADIO,-1,1,1000000,1,&nfc_dev)!=ESP_OK)return false;
    uint8_t ignored,control=0;
    /* Ready-mode external field detector: 33mV activation, 25mV release
       at RFI1 (DS12484 collision thresholds). RX/TX remain disabled.
       The former low-power peer default needed 205mV and missed the fixture. */
    return transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc1,0,NULL,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x2a,0x09,&ignored,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x2b,0x08,&ignored,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,2,0x81,&ignored,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x42,0,&control,false) && control==0x81;
}
static void nfc_watch_stop(void)
{
    if(nfc_dev) {
        uint8_t ignored;transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,2,0,&ignored,false);
        if(ls_spi_remove(LS_SPI_RADIO,nfc_dev)==ESP_OK)nfc_dev=NULL;
    }
}
static bool nfc_write(uint8_t reg,uint8_t value)
{uint8_t ignored;return transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,reg,value,&ignored,false);}
static bool nfc_bytes(const uint8_t *tx,uint8_t *rx,unsigned n)
{return radio_bytes(nfc_dev,LS_BOARD_MIX_NFC_CS,tx,rx,n);}
static bool card_start(void)
{
    if(!nfc_dev && ls_spi_device(LS_SPI_RADIO,-1,1,1000000,1,&nfc_dev)!=ESP_OK)return false;
    /* NFC-A 106 kbit/s, OOK, parity checked, ATQA has no CRC. */
    if(!transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc1,0,NULL,false) ||
       !nfc_write(2,0x80))return false;
    vTaskDelay(pdMS_TO_TICKS(10));
    uint8_t aux=0;
    if(!transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x71,0,&aux,false) || !(aux&0x10))return false;
    if(!transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xd6,0,NULL,false))return false;
    vTaskDelay(pdMS_TO_TICKS(10));
    const uint8_t corr1[]={0xfb,0x0c,0x51},corr2[]={0xfb,0x0d,0};
    return nfc_write(3,0x08) && nfc_write(4,0) && nfc_write(5,1) &&
        nfc_write(0x0a,0x80) && nfc_write(0x0b,0x08) && nfc_write(0x0c,0x2d) &&
        /* 15 dB less in the second receive stage. At full gain this keyboard's
           receiver opens on the tail of its own call every time and misses the
           card (12 of 12); at -9 dB 4 in 100, at -15 dB none in 300. */
        nfc_write(0x0d,0) && nfc_write(0x0e,0x55) &&
        /* NFC-A minimum FDT 1172/fc minus 276/fc receiver/timer compensation. */
        nfc_write(0x0f,14) && nfc_write(0x10,0) && nfc_write(0x11,200) && nfc_write(0x12,0) &&
        nfc_bytes(corr1,NULL,3) && nfc_bytes(corr2,NULL,3);
}
/* DS12484 section 4.4, NFC initial field ON. Let the chip check
   throughout the guard interval, including the gap after our field read.
   Only I_cat authorizes REQA. Never force tx_en on a timeout. */
static bool collision;
/* The carrier is out while tx_en is set. Not the display register's tx_on:
   that is a frame being sent, and it stays 0 under a bare field (seen on the
   air with a second receiver, 2026-12-22). */
static bool field_out(uint8_t *op)
{return transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x42,0,op,false) && (*op&8) && *op!=0xff;}
static bool field_on(void)
{
    uint8_t irq=0,op=0;
    collision=false;
    if(!nfc_write(0x2a,0x09) || !nfc_write(0x2b,0x08) || !nfc_write(2,0xc1) ||
       !transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5b,0,&irq,false) ||
       !transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc8,0,NULL,false))return false;
    int64_t deadline=esp_timer_get_time()+15000;
    do {
        esp_rom_delay_us(100);
        if(!transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5b,0,&irq,false))return false;
        if(irq&4){collision=true;return false;}
        if(irq&2)return field_out(&op);
    }while(esp_timer_get_time()<deadline);
    /* Some parts never report the end of that command. Do its two steps by
       hand: listen for another reader, then switch the field on. */
    uint8_t before=0,after=0;
    if(!nfc_write(2,0x81))return false;
    esp_rom_delay_us(500);
    if(!transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x71,0,&before,false))return false;
    if(before&0x40){collision=true;return false;}
    if(!nfc_write(2,0xc9))return false;
    vTaskDelay(pdMS_TO_TICKS(6));
    bool on=field_out(&after);
    static bool said;
    if(!said || !on){said=true;ESP_LOGW("mixrf","NFC field by hand: irq=%02x aux=%02x control=%02x",irq,before,after);}
    return on;
}
static bool card_poll(uint16_t *atqa,bool *sent,bool *frame_error,uint8_t *level)
{
    *atqa=0;*sent=false;*frame_error=false;*level=0;
    bool ok=field_on();
    ok=ok && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc2,0,NULL,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xd5,0,NULL,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xda,0,NULL,false) && nfc_write(0x23,0);
    /* Field startup can leave receive flags pending. Drain them before REQA. */
    uint8_t discarded=0;
    for(uint8_t reg=0x5a;ok && reg<=0x5d;reg++)
        ok=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,reg,0,&discarded,false);
    ok=ok && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc6,0,NULL,false);
    uint8_t irq=0,errors=0;bool received=false;
    int64_t deadline=esp_timer_get_time()+12000;
    while(ok && esp_timer_get_time()<deadline) {
        uint8_t value=0;
        ok=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5a,0,&value,false);irq|=value;
        if(irq&0x14){received=(irq&0x10)!=0;break;}
        vTaskDelay(1);
    }
    *sent=(irq&8)!=0;
    ok=ok && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5c,0,&errors,false);
    *frame_error=(errors&0x70)!=0 || (irq&4)!=0;
    uint8_t count=0,flags=0,rx[3]={0},command[]={0x9f,0,0};
    if(ok) {
        ok=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5e,0,&count,false) &&
           transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5f,0,&flags,false);
        if(ok && count>=2)ok=nfc_bytes(command,rx,3);
        if(ok && received && !*frame_error && count==2 && !(flags&0xfe)) {
            uint16_t value=rx[1]|((uint16_t)rx[2]<<8);
            /* NFC-A bit-frame anticollision advertises exactly one low bit;
               reject RF noise even if it happened to form two whole bytes. */
            unsigned anticollision=value&31;
            if(anticollision && !(anticollision&(anticollision-1)) && !(value&0xf020))*atqa=value;
            else *frame_error=true;
        } else if(received) *frame_error=true;
    }
    uint8_t rssi=0;
    if(ok)ok=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x6d,0,&rssi,false);
    *level=rssi>>4;
    static unsigned diagnostic_poll;
    if(++diagnostic_poll%10==0 || *atqa)
        LS_PRINTF(fmt_ls_mixrf_nfc_probe_irq_err, "nfc probe: irq=%02x err=%02x fifo=%u/%02x raw=%02x%02x rssi=%02x valid=%04x\n",irq,errors,count,flags,rx[1],rx[2],rssi,*atqa);
    /* Each short probe ends with the field off, including transport failures. */
    bool off=nfc_write(2,0x81);
    return ok && off;
}
static bool suite_begin(void)
{
    return card_start() && field_on();
}
static void suite_end(void){if(nfc_dev)nfc_write(2,0x80);}
static int suite_exchange(const uint8_t *tx,unsigned bits,uint8_t *rx,unsigned cap,unsigned *received,bool raw)
{
    *received=0;if(!bits || bits>504 || cap>64)return 1;
    /* NFC-A poll spacing: 6780 carrier cycles = 500 us. */
    esp_rom_delay_us(500);
    uint8_t ignored=0;
    /* NTAG21x WRITE permits a 10 ms ACK (NXP table 34). The detector
       uses 200 ticks, just 0.94 ms. Restore that window on other frames. */
    bool page_write=!raw && bits==64 && tx[0]==0xa2;
    unsigned timeout=page_write?2200:200; /* 64/fc per tick */
    bool ok=nfc_write(0x10,timeout>>8) && nfc_write(0x11,timeout&255) &&
        nfc_write(5,raw?0xc0:0) && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc2,0,NULL,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xd5,0,NULL,false);
    for(uint8_t r=0x5a;ok && r<=0x5d;r++)ok=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,r,0,&ignored,false);
    if(bits==7 && tx[0]==0x26)ok=ok && nfc_write(0x23,0) && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc6,0,NULL,false);
    else {
        uint8_t fifo[65]={0x80};memcpy(fifo+1,tx,(bits+7)/8);
        ok=ok && nfc_write(0x22,bits>>8) && nfc_write(0x23,bits&255) &&
            nfc_bytes(fifo,NULL,1+(bits+7)/8) && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0xc5,0,NULL,false);
    }
    uint8_t irq=0,timers=0,error=0,count=0,flags=0;
    int64_t end=esp_timer_get_time()+(page_write?13000:8000);
    while(ok && esp_timer_get_time()<end){
        uint8_t v=0;ok=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5a,0,&v,false);irq|=v;
        ok=ok && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5b,0,&v,false);timers|=v;
        if((irq&0x14) || ((timers&0x40) && !(irq&0x20)))break;
        esp_rom_delay_us(80);
    }
    ok=ok && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5c,0,&error,false) &&
        transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5e,0,&count,false) && transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x5f,0,&flags,false);
    if(!ok)return 1;
    if(!(irq&0x10))return 2;
    if((irq&4)||(error&(raw?0x30:0x70))||(flags&0xf0)||count>cap||!count)return 3;
    uint8_t fifo[65]={0x9f},result[65];if(!nfc_bytes(fifo,result,count+1))return 1;
    memcpy(rx,result+1,count);unsigned last=(flags>>1)&7;*received=(count-(last?1:0))*8+last;return 0;
}
static const ls_nfc_suite_io_t suite_io={suite_begin,suite_end,suite_exchange,nfc_bytes};
static ls_mixrf_look_t nfc_look;
static ls_mixrf_job_t tag_job;
static void status_text(const char *text)
{portENTER_CRITICAL(&lock);snprintf(state.status,sizeof(state.status),"%s",text);portEXIT_CRITICAL(&lock);}
static bool probe_radios(void)
{
    transfer_error=ESP_OK;
    portENTER_CRITICAL(&lock);state.keyboard=state.power=state.cc=state.nrf=state.nfc=false;portEXIT_CRITICAL(&lock);
    extern bool flipper_link_running(void) __attribute__((weak));
    if(flipper_link_running && flipper_link_running()) {status_text(LS_TEXT(t_ls_mixrf_stop_wired_flipper_link, "Stop wired Flipper link before radio probe"));return false;}
    if(!ls_keypad_present()) {status_text(LS_TEXT(t_ls_mixrf_keyboard_not_detected, "Keyboard not detected"));return false;}
    /* Deassert all SPI selects and nRF CE before enabling expansion power. */
    const int pins[]={LS_BOARD_MIX_CC_CS,LS_BOARD_MIX_NRF_CS,LS_BOARD_MIX_NFC_CS,LS_BOARD_MIX_NRF_CE};
    uint64_t pin_mask=0;
    for(int i=0;i<4;i++){gpio_set_level(pins[i],i<3);pin_mask|=1ULL<<pins[i];}
    /* Direction alone leaves these pads in their reset IOMUX function. */
    gpio_config_t outputs={.pin_bit_mask=pin_mask,.mode=GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en=GPIO_PULLUP_DISABLE,.pull_down_en=GPIO_PULLDOWN_DISABLE,.intr_type=GPIO_INTR_DISABLE};
    if(gpio_config(&outputs)!=ESP_OK){status_text(LS_TEXT(t_ls_mixrf_radio_gpio_configuration_failed, "Radio GPIO configuration failed"));return false;}
    for(int i=0;i<4;i++)gpio_set_level(pins[i],i<3);
    bool power=ls_keypad_expander_update(2,1,0) && ls_keypad_expander_update(6,1,0);
    vTaskDelay(pdMS_TO_TICKS(20));
    power=power && ls_keypad_expander_update(2,1,1);
    uint8_t output=255,direction=255,input=255;
    bool checked=ls_keypad_expander_read(2,&output) && ls_keypad_expander_read(6,&direction) && ls_keypad_expander_read(0,&input);
    LS_PRINTF(fmt_ls_mixrf_mixrf_power_ack_read, "mixrf power: ack=%d read=%d output=%02x direction=%02x input=%02x\n",power,checked,output,direction,input);
    power=power && checked && (output&1) && !(direction&1);
    portENTER_CRITICAL(&lock);state.keyboard=true;state.power=power;portEXIT_CRITICAL(&lock);
    if(!power){status_text(LS_TEXT(t_ls_mixrf_keyboard_expander_did_not, "Keyboard expander did not enable radio power"));return false;}
    /* Allow the nRF24 power-on reset window before reading any chip IDs. */
    vTaskDelay(pdMS_TO_TICKS(100));
    if(!cc_dev)ls_spi_device(LS_SPI_RADIO,-1,0,1000000,1,&cc_dev);
    uint8_t part=255,version=255,nfc=255,aw=255,channel=255;
    bool cc=cc_reset() && cc_read(0x30,&part) && cc_read(0x31,&version) &&
        part==0 && (version==4 || version==0x14);
    if(cc)cc_strobe(0x36);
    if(!cc && cc_dev && ls_spi_remove(LS_SPI_RADIO,cc_dev)==ESP_OK)cc_dev=NULL;
    if(!nrf_dev && cc_dev)nrf_dev=cc_dev;
    if(!nrf_dev)ls_spi_device(LS_SPI_RADIO,-1,0,1000000,1,&nrf_dev);
    bool nr=transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,3,0,&aw,false) &&
        transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,5,0,&channel,false) && aw>=1 && aw<=3 && channel<=125;
    if(nr) {
        uint8_t ignored,check=0,test=aw==3?2:3;
        bool wrote=transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,0x23,test,&ignored,false);
        bool read=wrote && transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,3,0,&check,false);
        bool restored=transfer(nrf_dev,LS_BOARD_MIX_NRF_CS,0x23,aw,&ignored,false);
        nr=read && check==test && restored;
    }
    /* Probe-only devices must not retain the DMA buffers needed by RTL. */
    if(nrf_dev && (nrf_dev==cc_dev || ls_spi_remove(LS_SPI_RADIO,nrf_dev)==ESP_OK))nrf_dev=NULL;
    if(!nfc_dev)ls_spi_device(LS_SPI_RADIO,-1,1,1000000,1,&nfc_dev);
    bool nf=transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x7f,0,&nfc,false) && (nfc&0xf8)==0x28;
    if(nfc_dev && ls_spi_remove(LS_SPI_RADIO,nfc_dev)==ESP_OK)nfc_dev=NULL;
    portENTER_CRITICAL(&lock);
    state.cc=cc;state.nrf=nr;state.nfc=nf;state.cc_version=version;
    state.nfc_identity=nfc;state.nrf_address_width=aw;state.ready=true;
    portEXIT_CRITICAL(&lock);
    LS_PRINTF(fmt_ls_mixrf_mixrf_ids_cc_part, "mixrf IDs: CC part=%02x version=%02x NRF AW=%02x channel=%02x NFC=%02x\n",part,version,aw,channel,nfc);
    if(transfer_error==ESP_ERR_NO_MEM)status_text(LS_TEXT(t_ls_mixrf_spi_needs_dma_memory, "SPI needs DMA memory; radio probe incomplete"));
    else if(transfer_error!=ESP_OK) {
        char error[80];snprintf(error,sizeof(error),"Radio probe: %s",esp_err_to_name(transfer_error));status_text(error);
    } else status_text((cc || nr || nf)?"Probe complete; see per-chip status":"No radio answered; check power / connection");
    return true;
}
static bool tune(const cc_plan_t *p,uint32_t hz,bool configure)
{
    if(!cc_strobe(0x36))return false;
    if(configure && (!ls_keypad_expander_update(2,6,cc_path(hz)) ||
       !ls_keypad_expander_update(6,6,0) ||
       !ls_mixrf_rx_profile(cc_write,p->pulses) ||
       !cc_write(0x10,p->regs.mdmcfg4) || !cc_write(0x11,p->regs.mdmcfg3) ||
       !cc_write(0x12,p->profile.fsk?0:0x30) || !cc_write(0x15,p->regs.deviatn) ||
       !cc_write(0x1b,p->profile.fsk?0x03:0x07)))return false;
    uint32_t word=(uint32_t)(((uint64_t)hz*65536+13000000)/26000000);
    return cc_write(0x0d,word>>16) && cc_write(0x0e,word>>8) && cc_write(0x0f,word) &&
           cc_strobe(0x34);
}

/* Only the worker updates the applied plan. Never label an old RMT
   completion with a frequency just requested by the UI. */
static cc_plan_t applied;
static void preview(const int32_t *us,unsigned n)
{
    if(n>LIVE_CAP(live.us))return;
    portENTER_CRITICAL(&lock);
    live.caught=applied;
    live.caught_ms=now_ms();
    live.edges=n;
    memcpy(live.us,us,n*sizeof(*us));
    portEXIT_CRITICAL(&lock);
}

static bool cc_sample(const cc_plan_t *p,unsigned bin,unsigned epoch)
{
    uint32_t hz=p->hz+bin*p->step;
    uint8_t raw,marc;
    if(!cc_read(0x35,&marc) || (marc&31)!=13 || !cc_read(0x34,&raw))return false;
    ls_mixrf_level_t level={now_ms(),hz,(int16_t)((int8_t)raw-148)};
    portENTER_CRITICAL(&lock);
    if(epoch==cc_epoch){
        state.receiving=true;
        state.samples++;
        state.frequency=hz;
        state.rssi=level.dbm2*0.5f;
        if(!p->bins)LIVE_ADD(level,level);
        else {
            live.building.dbm2[bin]=level.dbm2;
            if(bin+1==p->bins){
                live.building.ms=level.ms;
                live.building.first_hz=p->hz;
                live.building.step_hz=p->step;
                live.building.bins=p->bins;
                live.spectrum=live.building;
            }
        }
    }
    portEXIT_CRITICAL(&lock);
    return true;
}

/* TI CC1101 datasheet tables 36/39. OOK uses off/mark in PATABLE[0/1];
   FSK uses continuous power in PATABLE[0]. The antenna is not calibrated. */
static bool replay_cancelled(void)
{
    portENTER_CRITICAL(&lock);bool cancelled=tx_cancelled;portEXIT_CRITICAL(&lock);
    return cancelled;
}
static bool transmit_raw(uint32_t hz,const int32_t *pulses,size_t count,int dbm)
{
    static const uint8_t pa[4][4]={{0x34,0x51,0x85,0xc2},
        {0x34,0x60,0x84,0xc0},{0x27,0x50,0x81,0xc2},{0x27,0x8e,0xcd,0xc0}};
    int power=dbm==-10?0:dbm==0?1:dbm==5?2:dbm==10?3:-1;
    if(LS_TX_UNLOCKED)power=dbm<-5?0:dbm<3?1:dbm<8?2:3;
    size_t words=subghz_ook_symbols(pulses,count,NULL,0);
    if(power<0 || !words)return false;
    uint32_t *symbols=ls_mem_plain(heap_caps_malloc(words*4,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    rmt_channel_handle_t channel=NULL;
    rmt_encoder_handle_t encoder=NULL;
    bool enabled=false,ok=false,idle=false,stopped=false;
    tx_idle=false;
    const char *stage="symbols";
    esp_err_t error=ESP_OK;
    uint8_t marc=0xff;
    transfer_error=ESP_OK;
    if(!symbols || !subghz_ook_symbols(pulses,count,symbols,words))goto cleanup;
    uint8_t route=hz<400000000?4:hz<500000000?6:2;
    uint32_t word=(uint32_t)(((uint64_t)hz*65536+13000000)/26000000);
    stage="register setup";
    /* Keep GDO0 high impedance until the MCU owns it. Never enter RX here. */
    if(!cc_strobe(0x36) || !cc_write(0x02,0x2e) ||
       !ls_keypad_expander_update(2,6,route) || !ls_keypad_expander_update(6,6,0) ||
       !cc_write(0x0d,word>>16) || !cc_write(0x0e,word>>8) || !cc_write(0x0f,word) ||
       !cc_write(0x08,0x32) || !cc_write(0x10,tx_fsk?tx_mod.mdmcfg4:0x17) || !cc_write(0x11,tx_fsk?tx_mod.mdmcfg3:0x32) ||
       !cc_write(0x12,tx_fsk?0x04:0x30) ||
       !cc_write(0x0c,tx_fsk?tx_mod.freqoff:0) || !cc_write(0x06,0) ||
       !cc_write(0x13,0x02) || !cc_write(0x15,tx_fsk?tx_mod.deviatn:0) || !cc_write(0x17,0) || !cc_write(0x18,0x18) ||
       !cc_write(0x22,tx_fsk?0x10:0x11))goto cleanup;
    stage="PATABLE";
    if((error=ls_spi_hold(cc_dev))!=ESP_OK)goto cleanup;
    gpio_set_level(LS_BOARD_MIX_CC_CS,0);
    transaction=(spi_transaction_t){.flags=SPI_TRANS_USE_TXDATA,.length=24};
    transaction.tx_data[0]=0x7e; /* PATABLE burst; CS resets the table index. */
    uint8_t amplitude=pa[hz<400000000?0:hz<500000000?1:hz<900000000?2:3][power];
    transaction.tx_data[1]=tx_fsk?amplitude:0;
    transaction.tx_data[2]=tx_fsk?0:amplitude;
    ok=cc_ready() && spi_device_polling_transmit(cc_dev,&transaction)==ESP_OK;
    gpio_set_level(LS_BOARD_MIX_CC_CS,1);spi_device_release_bus(cc_dev);
    if(!ok)goto cleanup;
    ok=false;
    rmt_tx_channel_config_t cfg={.gpio_num=LS_BOARD_MIX_CC_GDO0,
        .clk_src=RMT_CLK_SRC_DEFAULT,.resolution_hz=1000000,
        .mem_block_symbols=192,.trans_queue_depth=1,.intr_priority=3};
    rmt_copy_encoder_config_t enc={};
    stage="RMT channel";
    if((error=rmt_new_tx_channel(&cfg,&channel))!=ESP_OK)goto cleanup;
    stage="RMT encoder";
    if((error=rmt_new_copy_encoder(&enc,&encoder))!=ESP_OK)goto cleanup;
    stage="RMT enable";
    if((error=rmt_enable(channel))!=ESP_OK)goto cleanup;
    enabled=true;
    stage="STX";
    if(replay_cancelled() || !cc_strobe(0x35))goto cleanup;
    stage="TX state";
    int64_t deadline=esp_timer_get_time()+100000;
    for(;;) {
        if(!cc_read(0x35,&marc))goto cleanup;
        if((marc&31)==19)break;
        /* Check fresh hardware state after waking, even when scheduling
           delayed this low-priority worker beyond the polling deadline. */
        if(replay_cancelled() || esp_timer_get_time()>=deadline)goto cleanup;
        vTaskDelay(1);
    }
    rmt_transmit_config_t send={.loop_count=0,.flags.eot_level=0};
    stage="RMT transmit";
    if((error=rmt_transmit(channel,encoder,symbols,words*4,&send))!=ESP_OK)goto cleanup;
    stage="RMT completion";
    deadline=esp_timer_get_time()+(LS_TX_UNLOCKED?(int64_t)subghz_span_us(pulses,count)+1000000:11000000);
    do {
        error=rmt_tx_wait_all_done(channel,20);
        if(error==ESP_OK){ok=true;break;}
    } while(error==ESP_ERR_TIMEOUT && !replay_cancelled() && esp_timer_get_time()<deadline);
cleanup:
    /* Stop the RF carrier on every path before releasing timing memory. */
    idle=cc_strobe(0x36);
    if(!idle){ok=false;stage="SIDLE cleanup";}
    stopped=!enabled || rmt_disable(channel)==ESP_OK;
    if(stopped) {
        if(channel)rmt_del_channel(channel);
        if(encoder)rmt_del_encoder(encoder);
        gpio_set_direction(LS_BOARD_MIX_CC_GDO0,GPIO_MODE_INPUT);
        heap_caps_free(symbols);
    } else {ok=false;stage="RMT stop";}
    /* Failed cleanup quarantines the channel and its timing memory. */
    tx_idle=idle && stopped;
    if(!ok)LS_PRINTF(fmt_ls_mixrf_mixrf_tx_failure_at, "mixrf: TX failure at %s: error=%s SPI=%s MARCSTATE=%02x\n",stage,esp_err_to_name(error),esp_err_to_name(transfer_error),marc);
    status_text(ok?(tx_fsk?"CC1101 FSK replay complete; idle":"CC1101 OOK replay complete; idle"):"CC1101 replay failed; idle requested");
    LS_PRINTF(fmt_ls_mixrf_mixrf_tx_mhz_edges, "mixrf: %s TX %.4f MHz %u edges nominal %d dBm: %s\n",tx_fsk?"FSK":"OOK",hz/1e6,(unsigned)count,dbm,ok?"complete":"FAILED");
    return ok;
}
static EXT_RAM_BSS_ATTR uint8_t tag_input[141];
static size_t tag_len;
static bool tag_pending;

static void tag_once(void)
{
    static EXT_RAM_BSS_ATTR ls_mixrf_tag_t out;
    memset(&out,0,sizeof(out));
    collision=false;
    ls_nfc_tag_result_t r=ls_nfc_tag_once(&suite_io,out.ndef,sizeof(out.ndef),
        tag_input,tag_len,live.tag.uid,live.tag.uid_len,false);
    out.ms=now_ms();
    out.uid_len=r.uid_len;
    memcpy(out.uid,r.uid,r.uid_len);
    out.sak=r.sak;
    out.atqa=r.atqa;
    out.len=r.len;
    out.writable=r.writable && !r.error;
    out.capacity=out.writable?141:r.capacity;
    const char *type=!r.uid_len?"No card":r.sak==8?"Classic 1K compatible":
        r.sak==0x18?"Classic 4K compatible":r.sak==9?"Classic Mini compatible":
        r.sak&0x20?"ISO-DEP (NFC-A)":!r.sak && r.capacity?"NFC-A Type 2":"NFC-A";
    const char *msg=collision?"Reader field detected, move away and retry":
        !r.uid_len?"No selection, hold one tag flat and retry":
        tag_len?(r.kind==5?"NDEF written and verified":"Write failed, read the same tag again"):
        r.kind==1?"UID read, NDEF needs a Type 2 tag":
        r.error?"UID read, check Type 2 layout or size":r.len?"NDEF read":"No NDEF message";
    snprintf(out.type,sizeof(out.type),"%s",type);
    snprintf(out.status,sizeof(out.status),"%s",msg);
    nfc_watch_stop();
    portENTER_CRITICAL(&lock);
    live.tag=out;
    live.have_tag=true;
    state.tag_busy=false;
    snprintf(state.status,sizeof(state.status),"%s",msg);
    portEXIT_CRITICAL(&lock);
}

typedef struct {
    ls_mixrf_field_edge_t edge;
    uint32_t poll,seen;
    uint16_t atqa;
    bool active,confirmed;
} detector_t;

static bool detector_step(detector_t *d,bool watch,bool cards,ls_mixrf_look_t look)
{
    if(!d->active){
        if(!(cards?card_start() && nfc_write(0x2a,9) && nfc_write(0x2b,8) && nfc_write(2,0x81)
                    :nfc_watch_start()))return false;
        d->active=true;
        d->poll=now_ms()-500;
        esp_rom_delay_us(500);
    }
    uint8_t aux;
    if(!transfer(nfc_dev,LS_BOARD_MIX_NFC_CS,0x71,0,&aux,false) || (aux&3)!=1)return false;
    bool field=(aux&0x40)!=0;
    if(watch){
        bool arrival=ls_mixrf_field_arrival(&d->edge,field);
        ls_mixrf_nfc_point_t sample={now_ms(),false,field,0};
        portENTER_CRITICAL(&lock);
        state.nfc_samples++;
        if(arrival)state.nfc_events++;
        LIVE_ADD(nfc_point,sample);
        portEXIT_CRITICAL(&lock);
    }
    if(field){d->atqa=0;d->confirmed=false;}
    if(cards && !field && now_ms()-d->poll>=500){
        uint16_t atqa;
        uint8_t level;
        bool sent,error;
        bool ok=look?look(&suite_io,&atqa,&sent,&error,&level):card_poll(&atqa,&sent,&error,&level);
        d->poll=now_ms();
        if(!ok && !collision)return false;
        if(ok){
            unsigned result=atqa?(atqa==d->atqa?3:2):error?1:0;
            d->atqa=atqa;
            ls_mixrf_nfc_point_t sample={d->poll,true,level,result};
            portENTER_CRITICAL(&lock);
            state.card_polls++;
            state.card_tx+=sent;
            state.card_errors+=error;
            state.card_level[state.card_head]=level;
            state.card_result[state.card_head]=result;
            state.card_head=(state.card_head+1)%LS_MIXRF_CARD_HISTORY;
            if(state.card_count<LS_MIXRF_CARD_HISTORY)state.card_count++;
            if(atqa)state.card_hits++;
            if(result==3){state.card_atqa=atqa;d->seen=d->poll;d->confirmed=true;}
            LIVE_ADD(nfc_point,sample);
            portEXIT_CRITICAL(&lock);
        }
    }
    if(now_ms()-d->seen>=1200)d->confirmed=false;
    portENTER_CRITICAL(&lock);
    state.nfc_watching=watch;
    state.nfc_field=field;
    state.card_scanning=cards;
    state.card_present=d->confirmed;
    portEXIT_CRITICAL(&lock);
    return true;
}

static void send_pending(void)
{
    tx_idle=true;
    bool ready=cc_dev && !replay_cancelled() && ls_keypad_present();
    int protection=ready?ls_tx_protect(LS_TX_MIXRF,tx_dbm,false,
                                 (uint32_t)subghz_span_us(tx_pulses,tx_count),esp_timer_get_time()):0;
    bool sent=ready && !protection && !replay_cancelled() &&
              transmit_raw(tx_hz,tx_pulses,tx_count,tx_dbm);
    if(!cc_dev)status_text(LS_TEXT(mixrf_cc1101_needs_spi_memory_free, "CC1101 needs SPI memory, free memory and retry"));
    else if(protection)status_text(LS_TEXT(mixrf_cc1101_power_or_duty_limit, "CC1101 power or duty limit, wait and retry"));
    else if(!sent && tx_idle && replay_cancelled())status_text(LS_TEXT(mixrf_cc1101_replay_cancelled, "CC1101 replay cancelled"));
    else if(!sent && !tx_idle)status_text(LS_TEXT(mixrf_cc1101_cleanup_failed_restart_board, "CC1101 cleanup failed, restart board"));
    heap_caps_free(tx_pulses);
    portENTER_CRITICAL(&lock);
    tx_pulses=NULL;
    tx_ok=sent;
    tx_done=true;
    if((tx_async || tx_cancelled) && tx_idle)tx_active=false;
    tx_async=false;
    portEXIT_CRITICAL(&lock);
}

static void cc_off(void)
{
    ls_cc_capture_stop();
    cc_strobe(0x36);
    ls_keypad_backlight_quiet(false);
    portENTER_CRITICAL(&lock);
    state.receiving=state.capturing=false;
    state.rssi=NAN;
    portEXIT_CRITICAL(&lock);
}

typedef struct {
    bool running,scanning;
    unsigned cc,nrf,nfc,bin;
    uint32_t sampled,captures,overflows;
    int64_t settle;
    uint8_t channel;
    detector_t detector;
} worker_state_t;

static bool receive_slice(worker_state_t *w,cc_plan_t p,ls_mixrf_owner_t owner)
{
    if(!w->running){
        if(!cc_dev)return false;
        ls_keypad_backlight_quiet(true);
        applied=p;
        w->bin=0;
        w->settle=0;
        if(!tune(&p,p.hz,true))return false;
        esp_rom_delay_us(2000);
        if(p.pulses && !ls_cc_capture_start())return false;
        w->running=true;
        w->sampled=now_ms()-100;
    }
    if(p.pulses){
        if(!ls_cc_capture_poll(p.hz,&w->captures,&w->overflows,
             owner==LS_MIXRF_OWNER_MONITOR || owner==LS_MIXRF_OWNER_APP_2?preview:NULL))return false;
        portENTER_CRITICAL(&lock);
        state.capturing=true;
        state.raw_captures=w->captures;
        state.raw_overflows=w->overflows;
        portEXIT_CRITICAL(&lock);
    }
    if(p.bins){
        /* One tune in flight across turns. Each bin gets at least a tick
           to calibrate and settle while the other radios use the bus. */
        if(esp_timer_get_time()<w->settle)return true;
        if(!cc_sample(&p,w->bin,w->cc))return false;
        w->bin=(w->bin+1)%p.bins;
        if(!tune(&p,p.hz+w->bin*p.step,false))return false;
        w->settle=esp_timer_get_time()+2000;
        return true;
    }
    if(now_ms()-w->sampled<100)return true;
    w->sampled=now_ms();
    return cc_sample(&p,0,w->cc);
}

/* An I/Q stream on the LR2021 (FM, P25, the waterfall) keeps the wires these
   chips share with it until it ends, and a transfer would wait for that. Work
   that starts here asks for the radio the way an app in front does: the stream
   lets go, and has it back when the work is over. One that starts later was
   asked for later; then it is these that wait. */
#pragma weak lr20xx_stream_source2_active
extern bool lr20xx_stream_source2_active(void);
#pragma weak ls_mesh_radio_hold
extern bool ls_mesh_radio_hold(bool on);
static struct {bool working,asked,said;} share;
static bool wires_free(bool work)
{
    const bool start=work && !share.working;
    share.working=work;
    if(!work){
        if(share.asked)ls_mesh_radio_hold(false);
        share.asked=share.said=false;
        return true;
    }
    if(!lr20xx_stream_source2_active || !lr20xx_stream_source2_active()){
        if(share.said){share.said=false;status_text(LS_TEXT(mixrf_lr2021_paused, "LR2021 paused while these radios run"));}
        return true;
    }
    if(start && ls_mesh_radio_hold){share.asked=true;(void)ls_mesh_radio_hold(true);}
    if(!share.said){share.said=true;status_text(LS_TEXT(mixrf_lr2021_has_the_wires, "LR2021 is listening on the same wires, waiting for it"));}
    return false;
}

int ls_mixrf_raw(unsigned radio,const uint8_t *tx,unsigned n)
{
    portENTER_CRITICAL(&lock);
    const ls_mixrf_owner_t o=radio==LS_MIXRF_SUBGHZ?state.cc_owner:radio==LS_MIXRF_24G?state.scan_owner:state.nfc_owner;
    const int t=o==LS_MIXRF_OWNER_APP_2?raw_put(&raw,radio,tx,n):-1;
    portEXIT_CRITICAL(&lock);
    if(t>0)wake_worker();
    return t;
}
int ls_mixrf_raw_result(int ticket,uint8_t *rx,unsigned cap)
{
    portENTER_CRITICAL(&lock);
    const int n=raw_take(&raw,ticket,rx,cap);
    portEXIT_CRITICAL(&lock);
    return n;
}
/* An app's own transactions, a few a turn, after the chips have had theirs. A
   radio that is not up yet keeps them for the next turn. */
static void raw_step(const worker_state_t *w)
{
    for(int k=0;k<4;k++){
        uint8_t tx[LS_MIXRF_RAW_MAX],rx[LS_MIXRF_RAW_MAX];
        portENTER_CRITICAL(&lock);
        const int i=raw_next(&raw);
        const unsigned radio=i<0?0:raw.e[i].radio,n=i<0?0:raw.e[i].n;
        const int ticket=i<0?0:raw.e[i].ticket;
        if(i>=0)memcpy(tx,raw.e[i].b,n);
        portEXIT_CRITICAL(&lock);
        if(i<0)return;
        const bool cc=radio==LS_MIXRF_SUBGHZ,nrf=radio==LS_MIXRF_24G;
        const bool up=cc?w->running:nrf?w->scanning:w->detector.active;
        bool ok=false;
        if(up){
            /* The nRF24 takes its settings only while it is not listening. */
            const bool still=nrf && tx[0]>=0x20 && tx[0]<0x40;
            const int ce=still?gpio_get_level(LS_BOARD_MIX_NRF_CE):0;
            if(ce)gpio_set_level(LS_BOARD_MIX_NRF_CE,0);
            ok=radio_bytes(cc?cc_dev:nrf?nrf_dev:nfc_dev,cc?LS_BOARD_MIX_CC_CS:nrf?LS_BOARD_MIX_NRF_CS:LS_BOARD_MIX_NFC_CS,tx,rx,n);
            if(ce)gpio_set_level(LS_BOARD_MIX_NRF_CE,1);
        }
        portENTER_CRITICAL(&lock);
        if(raw.e[i].state==RAW_BUSY && raw.e[i].ticket==ticket){
            if(ok)memcpy(raw.e[i].b,rx,n);
            raw.e[i].state=!up?RAW_WAIT:ok?RAW_DONE:RAW_FAILED;
        }
        portEXIT_CRITICAL(&lock);
        if(!up)return;
    }
}

/* Consume a bounded share for each chip. Epochs invalidate partial rows and
   prevent a delayed SPI failure from dropping a newer request. */
static bool worker_turn(worker_state_t *w)
{
    portENTER_CRITICAL(&lock);
    const bool work=reprobe || tx_pending || tag_pending || state.receive_requested ||
        state.scan_requested || want_nfc || want_card || state.tag_busy;
    portEXIT_CRITICAL(&lock);
    if(!wires_free(work || ls_nfc_suite_busy()))return true;
    portENTER_CRITICAL(&lock);
    bool retry=reprobe,send=tx_pending,tag=tag_pending;
    reprobe=tx_pending=tag_pending=false;
    bool on=state.receive_requested,scan=state.scan_requested;
    bool watch=want_nfc,cards=want_card,packets=state.packets;
    unsigned cc=cc_epoch,nrf=nrf_epoch,nfc=nfc_epoch;
    ls_mixrf_look_t look=nfc_look;
    ls_mixrf_job_t job=tag_job;
    ls_mixrf_owner_t owner=state.cc_owner;
    cc_plan_t p=plan;
    packet_plan_t pipe=pipe_config;
    portEXIT_CRITICAL(&lock);
    bool suite=ls_nfc_suite_busy() && !on && !scan && !tag;
    bool detached=!ls_keypad_present();
    if(detached){
        on=scan=watch=cards=tag=false;
        portENTER_CRITICAL(&lock);
        ls_mixrf_detached(&state);
        want_nfc=want_card=automatic=tag_pending=state.tag_busy=false;
        tag_job=NULL;
        portEXIT_CRITICAL(&lock);
        if(suite)ls_nfc_suite_stop();
        status_text(LS_TEXT(mixrf_keyboard_absent_reconnect_and_probe, "Keyboard absent, reconnect and probe"));
    }
    if(w->running && (!on || cc!=w->cc || send || retry)){
        cc_off();
        w->running=false;
    }
    if(w->scanning && (!scan || nrf!=w->nrf || retry)){
        scan_stop();
        w->scanning=false;
        portENTER_CRITICAL(&lock);
        state.scanning=false;
        portEXIT_CRITICAL(&lock);
    }
    if(w->detector.active && ((!cards && !watch) || nfc!=w->nfc || suite || tag || retry)){
        nfc_watch_stop();
        w->detector=(detector_t){0};
        portENTER_CRITICAL(&lock);
        state.card_scanning=state.card_present=state.nfc_watching=state.nfc_field=false;
        portEXIT_CRITICAL(&lock);
    }
    w->cc=cc;w->nrf=nrf;w->nfc=nfc;
    /* Mode 0 is shared by CC and nRF. Drop its DMA allocation on idle,
       retaining the IDs and samples. Never remove another bus user's handle. */
    if(!scan && !on && !send && cc_dev && !nrf_dev &&
       ls_spi_remove(LS_SPI_RADIO,cc_dev)==ESP_OK)cc_dev=NULL;
    if((send || on) && !cc_dev)
        ls_spi_device(LS_SPI_RADIO,-1,0,1000000,1,&cc_dev);
    if(send){send_pending();return true;}
    if(retry){
        probe_radios();
        portENTER_CRITICAL(&lock);
        ls_mixrf_probe_complete(&state);
        portEXIT_CRITICAL(&lock);
        return true;
    }
    if(suite){
        ls_mixrf_status_t current;
        ls_mixrf_snapshot(&current);
        if(!ls_mixrf_suite_allowed(&current))ls_nfc_suite_stop();
        ls_nfc_suite_step(&suite_io);
        if(!ls_nfc_suite_busy()){
            nfc_watch_stop();
            status_text(LS_TEXT(mixrf_nfc_workbench_released_the_radio, "NFC workbench released the radio"));
        }
        return true;
    }
    if(tag){
        if(!job)tag_once();
        else {
            job(&suite_io);
            nfc_watch_stop();
            portENTER_CRITICAL(&lock);
            tag_job=NULL;
            state.tag_busy=false;
            portEXIT_CRITICAL(&lock);
        }
        return true;
    }
    if(nfc_dev && !w->detector.active)nfc_watch_stop();
    if(on && !receive_slice(w,p,owner)){
        cc_off();
        w->running=false;
        portENTER_CRITICAL(&lock);
        if(cc_epoch==cc){
            ls_mixrf_cc_request(&state,owner,false,0,false);
            state.sweeping=false;
        }
        portEXIT_CRITICAL(&lock);
        status_text(LS_TEXT(mixrf_cc1101_receive_failed_retry_or, "CC1101 receive failed, retry or probe"));
    }
    if(scan){
        if(!w->scanning){
            w->channel=0;
            w->scanning=scan_start() && (!packets || packet_start(pipe));
        }
        if(!w->scanning || !(packets?packet_drain(pipe):scan_slice(&w->channel))){
            scan_stop();
            w->scanning=false;
            portENTER_CRITICAL(&lock);
            if(nrf_epoch==nrf){
                state.scan_owner=LS_MIXRF_OWNER_NONE;
                state.scan_requested=state.packets=false;
            }
            portEXIT_CRITICAL(&lock);
            status_text(LS_TEXT(mixrf_nrf24_receive_failed_retry_or, "nRF24 receive failed, retry or probe"));
        }
        portENTER_CRITICAL(&lock);
        state.scanning=w->scanning && !packets;
        portEXIT_CRITICAL(&lock);
    }
    if((watch || cards) && !detector_step(&w->detector,watch,cards,look)){
        nfc_watch_stop();
        w->detector=(detector_t){0};
        portENTER_CRITICAL(&lock);
        if(nfc_epoch==nfc){
            want_card=want_nfc=automatic=false;
            state.nfc_owner=LS_MIXRF_OWNER_NONE;
        }
        state.card_scanning=state.card_present=state.nfc_watching=state.nfc_field=false;
        portEXIT_CRITICAL(&lock);
        status_text(LS_TEXT(mixrf_nfc_detector_failed_retry_or, "NFC detector failed, retry or probe"));
    }
    raw_step(w);
    return on || scan || watch || cards;
}

static void worker(void *arg)
{
    (void)arg;
    worker_state_t w={0};
    for(;;){
        ls_trail(LS_TRAIL_MIXRF,"loop");
        bool active=worker_turn(&w);
        /* Use a notification to avoid both idle polling and lost wakeups. */
        ulTaskNotifyTake(pdTRUE,active?pdMS_TO_TICKS(10):portMAX_DELAY);
    }
}
static bool start_radios(bool force)
{
    if(ls_lora_port_blocks_keyboard()){
        status_text(LS_TEXT(mixrf_lora_on_the_header_owns, "LoRa on the header owns the keyboard pins"));
        return false;
    }
    portENTER_CRITICAL(&lock);
    if(started){
        bool ready=state.ready && (state.cc || state.nrf || state.nfc);
        bool idle=!tx_active && !ls_nfc_suite_busy() && !state.receive_requested &&
                  !state.scan_requested && !want_nfc && !want_card && !state.tag_busy;
        bool probe=(force || !ready) && idle && !state.busy;
        if(probe)reprobe=state.busy=true;
        portEXIT_CRITICAL(&lock);
        if(probe)wake_worker();
        if(force && !idle)status_text(LS_TEXT(mixrf_radio_in_use_stop_the, "Radio in use, stop the active owner before probe"));
        return !force || idle;
    }
    started=reprobe=state.busy=true;
    state.rssi=NAN;
    portEXIT_CRITICAL(&lock);
    bool ok=xTaskCreatePinnedToCoreWithCaps(worker,"mixrf",4096,NULL,1,&worker_handle,0,
        MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)==pdPASS;
    if(!ok){
        portENTER_CRITICAL(&lock);
        started=reprobe=state.busy=false;
        portEXIT_CRITICAL(&lock);
        status_text(LS_TEXT(mixrf_radio_worker_allocation_failed_free, "Radio worker allocation failed, free memory and retry"));
    }
    return ok;
}
bool ls_mixrf_start(void){return start_radios(false);}
bool ls_mixrf_probe(void){return start_radios(true);}
void ls_mixrf_snapshot(ls_mixrf_status_t *out)
{if(out){portENTER_CRITICAL(&lock);*out=state;out->transmitting=tx_active;out->scan_requested=state.scan_owner!=LS_MIXRF_OWNER_NONE;out->receive_requested=state.cc_owner!=LS_MIXRF_OWNER_NONE;out->nfc_requested=want_nfc;out->card_requested=want_card;out->nfc_suite=ls_nfc_suite_busy();portEXIT_CRITICAL(&lock);}}
static ls_mixrf_answer_t cc_request(ls_mixrf_owner_t owner,bool on,cc_plan_t p)
{
    if(on && !cc_plan_valid(&p)){status_text(LS_TEXT(mixrf_check_frequency_sweep_limits_and, "Check frequency, sweep limits and receive profile"));return LS_MIXRF_RANGE;}
    ls_mixrf_answer_t answer=LS_MIXRF_OK;
    portENTER_CRITICAL(&lock);
    bool ok=(!on || !ls_nfc_suite_busy()) && ls_mixrf_cc_request(&state,owner,on,p.hz,tx_active);
    if(ok){
        cc_epoch++;
        state.sweeping=on && p.bins;
        if(on){
            plan=p;
            state.capture_requested=p.pulses;
            snprintf(state.status,sizeof(state.status),"CC1101 %s by %s",
                p.bins?"sweep":p.pulses?"capture":"level",ls_mixrf_owner_name(owner));
        }
    }else{
        answer=ls_mixrf_refused(&state,state.cc,state.cc_owner,owner,tx_active || ls_nfc_suite_busy());
        snprintf(state.status,sizeof(state.status),"%s",
            tx_active?"CC1101 replay in progress":ls_nfc_suite_busy()?"NFC workbench or app active":ls_mixrf_cc_refusal(&state));
    }
    portEXIT_CRITICAL(&lock);
    if(ok)wake_worker();
    return answer;
}
ls_mixrf_answer_t ls_mixrf_cc_start(ls_mixrf_owner_t owner,uint32_t hz,uint32_t step,uint8_t bins,
                                    bool pulses,ls_mixrf_profile_t profile)
{
    return cc_request(owner,true,(cc_plan_t){.hz=hz,.step=step,.bins=bins,.pulses=pulses,.profile=profile});
}
bool ls_mixrf_listen(uint32_t hz,bool pulses,ls_mixrf_profile_t profile)
{
    return ls_mixrf_cc_start(LS_MIXRF_OWNER_MONITOR,hz,0,0,pulses,profile)==LS_MIXRF_OK;
}
bool ls_mixrf_sweep(uint32_t first,uint32_t step,uint8_t bins,ls_mixrf_profile_t profile)
{
    if(bins<2){status_text(LS_TEXT(mixrf_choose_2_to_64_sweep, "Choose 2 to 64 sweep bins"));return false;}
    return ls_mixrf_cc_start(LS_MIXRF_OWNER_MONITOR,first,step,bins,false,profile)==LS_MIXRF_OK;
}
bool ls_mixrf_receive_owned(ls_mixrf_owner_t owner,bool on,uint32_t hz)
{
    bool pulses=owner==LS_MIXRF_OWNER_REC || owner==LS_MIXRF_OWNER_APP;
    return cc_request(owner,on,(cc_plan_t){.hz=hz,.pulses=pulses,.profile={!pulses,650,3800}})==LS_MIXRF_OK;
}
bool ls_mixrf_receive(bool on,uint32_t hz)
{return ls_mixrf_receive_owned(LS_MIXRF_OWNER_MONITOR,on,hz);}
bool ls_mixrf_capture(bool on,uint32_t hz)
{return ls_mixrf_receive_owned(LS_MIXRF_OWNER_REC,on,hz);}
void ls_mixrf_replay_cancel_request(void){portENTER_CRITICAL(&lock);if(tx_active)tx_cancelled=true;portEXIT_CRITICAL(&lock);}
static bool replay_raw(uint32_t hz,const int32_t *pulses,size_t count,int dbm,const subghz_cc_fsk_t *mod)
{
    /* The shared replay policy, then the four power steps this chip has. */
    if(subghz_tx_refusal(hz,dbm,count,subghz_span_us(pulses,count)) ||
       (!LS_TX_UNLOCKED && dbm!=-10 && dbm!=0 && dbm!=5 && dbm!=10) ||
       !subghz_ook_symbols(pulses,count,NULL,0))return false;
    portENTER_CRITICAL(&lock);bool needs_start=!started;portEXIT_CRITICAL(&lock);
    if(needs_start && !ls_mixrf_start())return false;
    int64_t deadline=esp_timer_get_time()+2000000;
    for(;;) {
        portENTER_CRITICAL(&lock);bool probing=state.busy;portEXIT_CRITICAL(&lock);
        if(!probing)break;
        if(esp_timer_get_time()>=deadline)return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    int32_t *copy=ls_mem_plain(heap_caps_malloc(count*sizeof(*copy),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!copy)return false;
    memcpy(copy,pulses,count*sizeof(*copy));
    portENTER_CRITICAL(&lock);
    bool ok=started && state.cc && !state.busy && !reprobe && !ls_nfc_suite_busy() && !tx_active && !state.tag_busy && !state.receive_requested && !state.capture_requested;
    if(ok){tx_active=tx_pending=true;tx_done=tx_cancelled=false;tx_hz=hz;tx_dbm=dbm;tx_pulses=copy;tx_count=count;tx_fsk=mod!=NULL;if(mod)tx_mod=*mod;}
    portEXIT_CRITICAL(&lock);
    if(!ok){heap_caps_free(copy);return false;}
    wake_worker();
    deadline=esp_timer_get_time()+13000000;
    for(;;) {
        portENTER_CRITICAL(&lock);
        if(tx_done){ok=tx_ok;if(tx_idle)tx_active=false;portEXIT_CRITICAL(&lock);return ok;}
        if(esp_timer_get_time()>=deadline) {
            /* Keep admission closed until the worker acknowledges cancellation
               after SIDLE/RMT cleanup. A stalled worker cannot accept new TX. */
            tx_cancelled=true;
            portEXIT_CRITICAL(&lock);
            return false;
        }
        portEXIT_CRITICAL(&lock);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
bool ls_mixrf_replay(uint32_t hz,const int32_t *p,size_t n,int dbm)
{return replay_raw(hz,p,n,dbm,NULL);}
bool ls_mixrf_replay_fsk(uint32_t hz,const int32_t *p,size_t n,int dbm,const subghz_cc_fsk_t *mod)
{return mod && replay_raw(hz,p,n,dbm,mod);}
static ls_mixrf_answer_t scan_request(ls_mixrf_owner_t owner,bool on,packet_plan_t p)
{
    ls_mixrf_answer_t answer=LS_MIXRF_OK;
    portENTER_CRITICAL(&lock);
    bool ok=(!on || (state.nrf && !state.busy && !ls_nfc_suite_busy())) &&
            ls_mixrf_claim(&state.scan_owner,owner,on);
    if(ok){
        state.scan_requested=on;
        state.packets=on && p.width;
        pipe_config=p;
        nrf_epoch++;
        if(on)snprintf(state.status,sizeof(state.status),"nRF24 %s by %s",
             p.width?"packet RX":"survey",ls_mixrf_owner_name(owner));
    }else{
        answer=ls_mixrf_refused(&state,state.nrf,state.scan_owner,owner,ls_nfc_suite_busy());
        if(state.scan_owner)snprintf(state.status,sizeof(state.status),"nRF24 in use by %s",
             ls_mixrf_owner_name(state.scan_owner));
        else snprintf(state.status,sizeof(state.status),"%s",
             ls_nfc_suite_busy()?"NFC workbench or app active":"nRF24 unavailable, try probe");
    }
    portEXIT_CRITICAL(&lock);
    if(ok)wake_worker();
    return answer;
}
ls_mixrf_answer_t ls_mixrf_nrf_start(ls_mixrf_owner_t owner,uint8_t channel,uint32_t address,uint8_t width,bool crc)
{
    packet_plan_t p={address,channel,width,crc};
    if(width && !packet_valid(p)){status_text(LS_TEXT(mixrf_check_channel_3_byte_address, "Check channel, 3-byte address and payload width"));return LS_MIXRF_RANGE;}
    return scan_request(owner,true,p);
}
bool ls_mixrf_packets(uint8_t channel,uint32_t address,uint8_t width,bool crc)
{
    /* width 0 is the survey; here it is a mistake, and 255 is refused as one. */
    return ls_mixrf_nrf_start(LS_MIXRF_OWNER_MONITOR,channel,address,width?width:255,crc)==LS_MIXRF_OK;
}
bool ls_mixrf_scan_owned(ls_mixrf_owner_t owner,bool on)
{return scan_request(owner,on,(packet_plan_t){0})==LS_MIXRF_OK;}
bool ls_mixrf_scan(bool on)
{return ls_mixrf_scan_owned(LS_MIXRF_OWNER_MONITOR,on);}

static ls_mixrf_answer_t detector_request(ls_mixrf_owner_t owner,bool on,bool watch,bool cards)
{
    ls_mixrf_answer_t answer=LS_MIXRF_OK;
    portENTER_CRITICAL(&lock);
    /* Another owner's watch is left alone; a screen's tag job is not joined. */
    bool other=(state.nfc_owner && state.nfc_owner!=owner) ||
               (owner!=LS_MIXRF_OWNER_MONITOR && state.tag_busy);
    bool ok=!on || (state.nfc && !state.busy && !ls_nfc_suite_busy() && !other);
    if(!ok)answer=ls_mixrf_refused(&state,state.nfc,state.nfc_owner,owner,other || ls_nfc_suite_busy());
    if(ok && !other && (on || (automatic && watch && cards) ||
              (!automatic && watch==want_nfc && cards==want_card))){
        want_nfc=on && watch;
        want_card=on && cards;
        automatic=on && watch && cards;
        state.nfc_owner=on?owner:LS_MIXRF_OWNER_NONE;
        nfc_epoch++;
        if(on)snprintf(state.status,sizeof(state.status),"NFC %s",
            automatic?"field and card detection":watch?"field watch":"card detection");
    }
    portEXIT_CRITICAL(&lock);
    if(ok)wake_worker();
    else status_text(other || ls_nfc_suite_busy()?"NFC in use by workbench or app":"NFC unavailable, try probe");
    return answer;
}
ls_mixrf_answer_t ls_mixrf_nfc_start(ls_mixrf_owner_t owner,bool cards)
{return detector_request(owner,true,true,cards);}
bool ls_mixrf_nfc_watch(bool on){return detector_request(LS_MIXRF_OWNER_MONITOR,on,true,false)==LS_MIXRF_OK;}
bool ls_mixrf_card_scan(bool on){return detector_request(LS_MIXRF_OWNER_MONITOR,on,false,true)==LS_MIXRF_OK;}
bool ls_mixrf_nfc_auto(bool on){return detector_request(LS_MIXRF_OWNER_MONITOR,on,true,true)==LS_MIXRF_OK;}

static bool request_tag(const uint8_t *data,size_t len,ls_mixrf_job_t job)
{
    portENTER_CRITICAL(&lock);
    bool ok=state.nfc && !state.busy && !state.tag_busy && !tx_active && !ls_nfc_suite_busy() &&
        state.nfc_owner<=LS_MIXRF_OWNER_MONITOR &&
        (!len || (live.have_tag && live.tag.writable && len<=live.tag.capacity));
    if(ok){
        if(len)memcpy(tag_input,data,len);
        tag_len=len;
        tag_job=job;
        state.tag_busy=tag_pending=true;
    }
    portEXIT_CRITICAL(&lock);
    if(ok)wake_worker();
    else status_text(LS_TEXT(mixrf_check_nfc_owner_and_read, "Check NFC owner and read a writable tag first"));
    return ok;
}
bool ls_mixrf_tag_read(void){return request_tag(NULL,0,NULL);}
bool ls_mixrf_nfc_job(ls_mixrf_job_t job){return request_tag(NULL,0,job);}
void ls_mixrf_nfc_look(ls_mixrf_look_t look)
{
    portENTER_CRITICAL(&lock);
    /* The two searches set the chip up differently: start it afresh. */
    if(nfc_look!=look)nfc_epoch++;
    nfc_look=look;
    portEXIT_CRITICAL(&lock);
}
bool ls_mixrf_tag_write(const uint8_t *data,size_t len)
{
    ls_nfc_ndef_record_t records[8];
    if(!data || !len || len>sizeof(tag_input) || ls_ndef_parse(data,len,records,8,NULL)){
        status_text(LS_TEXT(mixrf_use_1_141_bytes_of, "Use 1-141 bytes of valid NDEF, up to 8 records"));
        return false;
    }
    return request_tag(data,len,NULL);
}

/* Under the lock: what this owner holds, and only that. */
static void drop(ls_mixrf_owner_t owner,unsigned radios)
{
    if(owner==LS_MIXRF_OWNER_APP_2)raw_drop(&raw,radios);
    if((radios&LS_MIXRF_SUBGHZ) && state.cc_owner==owner){
        ls_mixrf_cc_request(&state,owner,false,0,false);
        state.sweeping=false;
        cc_epoch++;
    }
    if((radios&LS_MIXRF_24G) && state.scan_owner==owner){
        state.scan_owner=LS_MIXRF_OWNER_NONE;
        state.scan_requested=state.packets=false;
        nrf_epoch++;
    }
    if((radios&LS_MIXRF_NFC) && state.nfc_owner==owner){
        state.nfc_owner=LS_MIXRF_OWNER_NONE;
        want_card=want_nfc=automatic=false;
        nfc_epoch++;
    }
}
static void stop_monitor(void)
{drop(LS_MIXRF_OWNER_MONITOR,LS_MIXRF_SUBGHZ|LS_MIXRF_24G|LS_MIXRF_NFC);}
void ls_mixrf_release(ls_mixrf_owner_t owner,unsigned radios)
{
    if(owner==LS_MIXRF_OWNER_NONE)return;
    portENTER_CRITICAL(&lock);
    drop(owner,radios);
    portEXIT_CRITICAL(&lock);
    wake_worker();
}
void ls_mixrf_stop(void)
{
    portENTER_CRITICAL(&lock);
    stop_monitor();
    if(!state.cc_owner && !state.scan_owner && !tx_active && !state.tag_busy && !ls_nfc_suite_busy())
        snprintf(state.status,sizeof(state.status),"Stopped, measurements retained");
    if(tag_pending){state.tag_busy=tag_pending=false;tag_job=NULL;}
    if(tx_async)tx_cancelled=true;
    portEXIT_CRITICAL(&lock);
    wake_worker();
}

/* Serialize admission with all other claims. Only the worker tears down
   the old hardware, before the first workbench transaction. */
bool ls_mixrf_suite_claim(unsigned job,bool (*claim)(unsigned))
{
    portENTER_CRITICAL(&lock);
    bool ok=state.nfc && !state.busy && !state.tag_busy && !tx_active &&
        (!state.cc_owner || state.cc_owner==LS_MIXRF_OWNER_MONITOR) &&
        (!state.scan_owner || state.scan_owner==LS_MIXRF_OWNER_MONITOR) &&
        state.nfc_owner<=LS_MIXRF_OWNER_MONITOR && claim(job);
    if(ok){
        stop_monitor();
        snprintf(state.status,sizeof(state.status),"NFC in use by %s",job?"card workbench":"SDK app");
    }
    portEXIT_CRITICAL(&lock);
    if(ok)wake_worker();
    return ok;
}

bool ls_mixrf_burst_send(int dbm)
{
    if(dbm!=-10 && dbm!=0 && dbm!=5 && dbm!=10){status_text(LS_TEXT(mixrf_select_10_0_5_or, "Select -10, 0, 5 or 10 dBm"));return false;}
    int32_t *copy=heap_caps_malloc(sizeof(live.us),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!copy){status_text(LS_TEXT(mixrf_no_replay_memory_free_memory, "No replay memory, free memory and retry"));return false;}
    portENTER_CRITICAL(&lock);
    unsigned count=live.edges;
    cc_plan_t caught=live.caught;
    if(count)memcpy(copy,live.us,count*sizeof(*copy));
    portEXIT_CRITICAL(&lock);
    bool valid=count && !subghz_tx_refusal(caught.hz,dbm,count,subghz_span_us(copy,count)) &&
               subghz_ook_symbols(copy,count,NULL,0);
    portENTER_CRITICAL(&lock);
    bool ok=valid && state.cc && !state.busy && !tx_active && !state.tag_busy &&
            !ls_nfc_suite_busy() && (!state.cc_owner || state.cc_owner==LS_MIXRF_OWNER_MONITOR);
    if(ok){
        if(state.cc_owner==LS_MIXRF_OWNER_MONITOR){
            ls_mixrf_cc_request(&state,LS_MIXRF_OWNER_MONITOR,false,0,false);
            state.sweeping=false;
            cc_epoch++;
        }
        tx_active=tx_pending=tx_async=true;
        tx_done=tx_cancelled=false;
        tx_hz=caught.hz;tx_pulses=copy;tx_count=count;tx_dbm=dbm;
        tx_fsk=caught.profile.fsk;tx_mod=caught.regs;
    }
    portEXIT_CRITICAL(&lock);
    if(ok)wake_worker();
    else {
        heap_caps_free(copy);
        status_text(valid?"CC1101 busy, check the owner":"No complete replayable burst");
    }
    return ok;
}

/* Issue 34. With the keyboard fitted, the T-MixRF's CC1101, nRF24 and NFC
   chips sit on the LoRa radio's SPI lines (GPIO 2/3/4). Until a MIXRF app
   probed them their power and selects were never set: after the first fast
   I/Q session MISO read low with nothing selected (12-06 bench, 32/32 with
   the pull-up on) and the LR2021 could not be read until it went quiet.
   Powered with every select high (what a probe leaves), the same board ran
   P25 at 20 MHz with no refusal and recovered from one at 26.67. */
void ls_mixrf_park(void)
{
    if(started || !ls_keypad_present() || ls_lora_port()->header)return;     /* a header module may use 27/36 */
    const int pins[]={LS_BOARD_MIX_CC_CS,LS_BOARD_MIX_NRF_CS,LS_BOARD_MIX_NFC_CS,LS_BOARD_MIX_NRF_CE};
    uint64_t mask=0;
    for(int i=0;i<4;i++){gpio_set_level(pins[i],i<3);mask|=1ULL<<pins[i];}
    gpio_config_t outputs={.pin_bit_mask=mask,.mode=GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en=GPIO_PULLUP_DISABLE,.pull_down_en=GPIO_PULLDOWN_DISABLE,.intr_type=GPIO_INTR_DISABLE};
    if(gpio_config(&outputs)!=ESP_OK)return;
    for(int i=0;i<4;i++)gpio_set_level(pins[i],i<3);
    const bool on=ls_keypad_expander_update(2,1,1) && ls_keypad_expander_update(6,1,0);
    ESP_LOGW("mixrf", "keyboard radios parked (selects high, power %s) for the LoRa bus",on?"on":"not switched");
}
/* The keyboard radios' power, for a LoRa radio the parked ones still block.
   Off, their selects and CE are let go: the keyboard has its own 10K pull-ups
   on the selects, and that is a keyboard no firmware has touched. On, they are
   driven to their idle levels first. False when MIXRF is using them.
   `readback` is the power line as the keyboard's expander reads it. */
bool ls_mixrf_rail(bool on,int *readback)
{
    if(started || !ls_keypad_present() || ls_lora_port()->header)return false;
    const int pins[]={LS_BOARD_MIX_CC_CS,LS_BOARD_MIX_NRF_CS,LS_BOARD_MIX_NFC_CS,LS_BOARD_MIX_NRF_CE};
    if(on)for(int i=0;i<4;i++){gpio_set_level(pins[i],i<3);gpio_set_direction(pins[i],GPIO_MODE_INPUT_OUTPUT);}
    const bool ok=ls_keypad_expander_update(2,1,on) && ls_keypad_expander_update(6,1,0);
    if(!on)for(int i=0;i<4;i++)gpio_set_direction(pins[i],GPIO_MODE_INPUT);
    uint8_t input=0;
    if(readback)*readback=ls_keypad_expander_read(0,&input)?(input&1):-1;
    return ok;
}
#else
ls_mixrf_answer_t ls_mixrf_cc_start(ls_mixrf_owner_t o,uint32_t h,uint32_t s,uint8_t n,bool p,ls_mixrf_profile_t r)
{(void)o;(void)h;(void)s;(void)n;(void)p;(void)r;return LS_MIXRF_ABSENT;}
ls_mixrf_answer_t ls_mixrf_nrf_start(ls_mixrf_owner_t o,uint8_t c,uint32_t a,uint8_t w,bool r)
{(void)o;(void)c;(void)a;(void)w;(void)r;return LS_MIXRF_ABSENT;}
ls_mixrf_answer_t ls_mixrf_nfc_start(ls_mixrf_owner_t o,bool c){(void)o;(void)c;return LS_MIXRF_ABSENT;}
void ls_mixrf_release(ls_mixrf_owner_t o,unsigned r){(void)o;(void)r;}
int ls_mixrf_raw(unsigned r,const uint8_t *t,unsigned n){(void)r;(void)t;(void)n;return -1;}
int ls_mixrf_raw_result(int t,uint8_t *r,unsigned c){(void)t;(void)r;(void)c;return -1;}
bool ls_mixrf_probe(void){return false;}
void ls_mixrf_stop(void){}
bool ls_mixrf_listen(uint32_t h,bool p,ls_mixrf_profile_t r){(void)h;(void)p;(void)r;return false;}
bool ls_mixrf_sweep(uint32_t h,uint32_t s,uint8_t n,ls_mixrf_profile_t r)
{(void)h;(void)s;(void)n;(void)r;return false;}
bool ls_mixrf_packets(uint8_t c,uint32_t a,uint8_t w,bool r)
{(void)c;(void)a;(void)w;(void)r;return false;}
bool ls_mixrf_burst_send(int dbm){(void)dbm;return false;}
bool ls_mixrf_nfc_auto(bool on){return !on;}
bool ls_mixrf_tag_read(void){return false;}
bool ls_mixrf_nfc_job(ls_mixrf_job_t job){(void)job;return false;}
void ls_mixrf_nfc_look(ls_mixrf_look_t look){(void)look;}
bool ls_mixrf_tag_write(const uint8_t *p,size_t n){(void)p;(void)n;return false;}
bool ls_mixrf_tag(ls_mixrf_tag_t *p){(void)p;return false;}
bool ls_mixrf_spectrum(ls_mixrf_spectrum_t *p){(void)p;return false;}
bool ls_mixrf_burst(ls_mixrf_burst_t *p){(void)p;return false;}
#define EMPTY_READER(name) bool ls_mixrf_##name(unsigned age,ls_mixrf_##name##_t *p) \
{(void)age;(void)p;return false;}
EMPTY_READER(level)
EMPTY_READER(row)
EMPTY_READER(packet)
EMPTY_READER(nfc_point)
void ls_mixrf_park(void){}
bool ls_mixrf_rail(bool on,int *readback){(void)on;(void)readback;return false;}
void ls_mixrf_replay_cancel_request(void){}
bool ls_mixrf_replay(uint32_t hz,const int32_t *p,size_t n,int dbm){(void)hz;(void)p;(void)n;(void)dbm;return false;}
bool ls_mixrf_replay_fsk(uint32_t hz,const int32_t *p,size_t n,int dbm,const subghz_cc_fsk_t *mod){(void)hz;(void)p;(void)n;(void)dbm;(void)mod;return false;}
bool ls_mixrf_start(void){return false;}
void ls_mixrf_snapshot(ls_mixrf_status_t *out){if(out){memset(out,0,sizeof(*out));out->ready=true;snprintf(out->status,sizeof(out->status),"No keyboard radio wiring for this board");}}
bool ls_mixrf_receive_owned(ls_mixrf_owner_t owner,bool on,uint32_t hz){(void)owner;(void)on;(void)hz;return false;}
bool ls_mixrf_scan_owned(ls_mixrf_owner_t owner,bool on){(void)owner;return !on;}
bool ls_mixrf_receive(bool on,uint32_t hz){(void)on;(void)hz;return false;}
bool ls_mixrf_capture(bool on,uint32_t hz){(void)hz;return !on;}
bool ls_mixrf_scan(bool on){(void)on;return false;}
bool ls_mixrf_nfc_watch(bool on){(void)on;return false;}
bool ls_mixrf_card_scan(bool on){(void)on;return false;}
#endif
void ls_mixrf_diagnostics(void)
{
    ls_mixrf_status_t s;ls_mixrf_snapshot(&s);
    LS_PRINTF(fmt_ls_mixrf_mixrf_keyboard_power_cc1101, "mixrf: keyboard=%d power=%d CC1101=%d version=%02x nRF24=%d AW=%u NFC=%d ID=%02x\n",
        s.keyboard,s.power,s.cc,s.cc_version,s.nrf,s.nrf_address_width,s.nfc,s.nfc_identity);
    LS_PRINTF(fmt_ls_mixrf_mixrf_rx_mhz_rssi, "mixrf: RX=%d %.4f MHz RSSI=%.1f samples=%lu; %s\n",s.receiving,s.frequency/1e6,s.rssi,(unsigned long)s.samples,s.status);
    LS_PRINTF(fmt_ls_mixrf_mixrf_scan_sweeps_hits, "mixrf: scan=%d sweeps=%lu hits=%lu channel=%u; NFC watch=%d field=%d samples=%lu arrivals=%lu\n",
        s.scanning,(unsigned long)s.sweeps,(unsigned long)s.energy_hits,s.channel,
        s.nfc_watching,s.nfc_field,(unsigned long)s.nfc_samples,(unsigned long)s.nfc_events);
    LS_PRINTF(t_ls_mixrf_mixrf_ook_capture_d, "mixrf: raw capture=%d bursts=%lu overflow=%lu\n",s.capturing,(unsigned long)s.raw_captures,(unsigned long)s.raw_overflows);
    LS_PRINTF(fmt_ls_mixrf_mixrf_cards_present_atqa, "mixrf: cards=%d present=%d ATQA=%04x polls=%lu tx=%lu hits=%lu errors=%lu\n",s.card_scanning,s.card_present,s.card_atqa,(unsigned long)s.card_polls,(unsigned long)s.card_tx,(unsigned long)s.card_hits,(unsigned long)s.card_errors);
}

#ifdef LS_BOARD_MIX_CC_CS
static void print_bytes(const uint8_t *data,unsigned n)
{
    for(unsigned i=0;i<n;i++)printf("%02x",data[i]);
}
static void print_live(void)
{
    /* A union bounds stack use on the console task. */
    union {
        ls_mixrf_spectrum_t spec;
        ls_mixrf_level_t level;
        ls_mixrf_burst_t burst;
        ls_mixrf_row_t row;
        ls_mixrf_packet_t packet;
        ls_mixrf_nfc_point_t point;
        ls_mixrf_tag_t tag;
    } u;
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    LS_PRINTF(mixrf_dump_owner, "CC=%s nRF=%s sweep=%d packets=%d tag_busy=%d tx=%d\n",
        ls_mixrf_owner_name(s.cc_owner),ls_mixrf_owner_name(s.scan_owner),
        s.sweeping,s.packets,s.tag_busy,s.transmitting);
    if(ls_mixrf_spectrum(&u.spec)){
        LS_PRINTF(mixrf_dump_spec, "spectrum %lu ms %lu +%lu Hz dBm*2:",(unsigned long)u.spec.ms,
            (unsigned long)u.spec.first_hz,(unsigned long)u.spec.step_hz);
        for(unsigned i=0;i<u.spec.bins;i++)printf(" %d",u.spec.dbm2[i]);
        puts("");
    }
    for(unsigned i=0;i<3 && ls_mixrf_level(i,&u.level);i++)
        LS_PRINTF(mixrf_dump_level, "level %lu ms %lu Hz %d dBm*2\n",(unsigned long)u.level.ms,
            (unsigned long)u.level.hz,u.level.dbm2);
    if(ls_mixrf_burst(&u.burst))
        LS_PRINTF(mixrf_dump_edges, "burst %lu ms %s %lu Hz preview=%u total=%u us=%ld,%ld,%ld\n",
            (unsigned long)u.burst.ms,u.burst.fsk?"FSK":"OOK",(unsigned long)u.burst.hz,
            u.burst.count,u.burst.total,(long)u.burst.us[0],(long)u.burst.us[1],(long)u.burst.us[2]);
    for(unsigned i=0;i<2 && ls_mixrf_row(i,&u.row);i++){
        printf("RPD %lu ms ",(unsigned long)u.row.ms);
        for(unsigned ch=0;ch<LS_MIXRF_CHANNELS;ch++)putchar('0'+u.row.hit[ch]);
        puts("");
    }
    if(ls_mixrf_packet(0,&u.packet)){
        LS_PRINTF(mixrf_dump_payload, "packet %lu ms ch=%u crc=%d ",(unsigned long)u.packet.ms,u.packet.channel,u.packet.crc);
        print_bytes(u.packet.data,u.packet.len);
        puts("");
    }
    if(ls_mixrf_nfc_point(0,&u.point))
        LS_PRINTF(mixrf_dump_nfc, "NFC %lu ms card=%d level=%u result=%u\n",(unsigned long)u.point.ms,
            u.point.card,u.point.level,u.point.result);
    if(ls_mixrf_tag(&u.tag)){
        printf("tag %lu ms %s UID=",(unsigned long)u.tag.ms,u.tag.type);
        print_bytes(u.tag.uid,u.tag.uid_len);
        printf(" writable=%d capacity=%u NDEF=",u.tag.writable,u.tag.capacity);
        print_bytes(u.tag.ndef,u.tag.len);
        printf(" %s\n",u.tag.status);
    }
}
#endif

#ifdef LS_BOARD_MIX_CC_CS
/* mixrf spi nfc|cc|nrf c1,w10,0280,7100: bytes as they go to a chip that is
   doing nothing else, wN a pause of N ms, and what came back. */
static bool raw_spi(const char *chip,char *script)
{
    const bool nfc=!strcmp(chip,"nfc"),cc=!strcmp(chip,"cc");
    if(!nfc && !cc && strcmp(chip,"nrf"))return false;
    const int cs=nfc?LS_BOARD_MIX_NFC_CS:cc?LS_BOARD_MIX_CC_CS:LS_BOARD_MIX_NRF_CS;
    portENTER_CRITICAL(&lock);
    bool ok=started && state.ready && !state.busy && !reprobe && !tx_active && !state.tag_busy && !share.working &&
        !state.receive_requested && !state.scan_requested && !want_nfc && !want_card && !ls_nfc_suite_busy();
    if(ok)state.busy=true;
    portEXIT_CRITICAL(&lock);
    if(!ok)return false;
    spi_device_handle_t dev=NULL;
    ok=(!lr20xx_stream_source2_active || !lr20xx_stream_source2_active()) &&
        ls_spi_device(LS_SPI_RADIO,-1,nfc,1000000,1,&dev)==ESP_OK;
    for(char *next=NULL,*t=ok?strtok_r(script,",",&next):NULL;ok && t;t=strtok_r(NULL,",",&next)){
        if(*t=='w'){vTaskDelay(pdMS_TO_TICKS(atoi(t+1))+1);continue;}
        uint8_t tx[24],rx[24];
        unsigned n=0,v;
        for(;n<sizeof(tx) && sscanf(t+2*n,"%2x",&v)==1;n++)tx[n]=(uint8_t)v;
        ok=n && !t[2*n] && radio_bytes(dev,cs,tx,rx,n);
        printf("%s >",t);
        for(unsigned i=1;ok && i<n;i++)printf(" %02x",rx[i]);
        puts("");
    }
    if(dev)ls_spi_remove(LS_SPI_RADIO,dev);
    portENTER_CRITICAL(&lock);state.busy=false;portEXIT_CRITICAL(&lock);
    return ok;
}
#endif

int ls_mixrf_console(int argc,char **argv)
{
    if(argc<1 || !argv)return 1;
    if(argc==1 || (argc==2 && !strcmp(argv[1],"status"))){ls_mixrf_diagnostics();return 0;}
#ifdef LS_BOARD_MIX_CC_CS
    const char *cmd=argv[1];
    bool ok=false;
    if(argc==2 && !strcmp(cmd,"data")){print_live();return 0;}
    if(argc==2 && !strcmp(cmd,"stop")){ls_mixrf_stop();return 0;}
    if(argc==2 && !strcmp(cmd,"probe"))ok=ls_mixrf_probe();
    else if(argc==2 && !strcmp(cmd,"start"))ok=ls_mixrf_start();
    else if(argc==4 && !strcmp(cmd,"spi"))ok=raw_spi(argv[2],argv[3]);
    else if(argc==3 && !strcmp(cmd,"cc") && !strcmp(argv[2],"315"))ok=ls_mixrf_receive(true,315000000);
    else if(argc==2 && !strcmp(cmd,"sweep"))
        ok=ls_mixrf_sweep(433120000,50000,33,(ls_mixrf_profile_t){false,102,9600});
    else if(argc==2 && !strcmp(cmd,"ook"))
        ok=ls_mixrf_listen(433920000,true,(ls_mixrf_profile_t){false,650,3800});
    else if(argc==2 && !strcmp(cmd,"fsk"))
        ok=ls_mixrf_listen(433920000,true,(ls_mixrf_profile_t){true,203,9600});
    else if(argc==2 && !strcmp(cmd,"read"))ok=ls_mixrf_tag_read();
    else if(argc==3 && !strcmp(cmd,"write")){
        size_t n=strlen(argv[2]);
        if(n && n<=134){
            uint8_t msg[141]={0xd1,1,n+3,'T',2,'e','n'};
            memcpy(msg+7,argv[2],n);
            ok=ls_mixrf_tag_write(msg,n+7);
        }
    }else if(argc==3 && !strcmp(cmd,"send") && !strcmp(argv[2],"-10"))
        ok=ls_mixrf_burst_send(-10);
    else if(argc==3 && !strcmp(cmd,"packets") &&
            (!strcmp(argv[2],"crc") || !strcmp(argv[2],"raw")))
        ok=ls_mixrf_packets(76,0xe7e7e7,8,!strcmp(argv[2],"crc"));
    else if(argc==3 && (!strcmp(argv[2],"on") || !strcmp(argv[2],"off"))){
        bool on=!strcmp(argv[2],"on");
        if(!strcmp(cmd,"scan"))ok=ls_mixrf_scan(on);
        else if(!strcmp(cmd,"nfc"))ok=ls_mixrf_nfc_watch(on);
        else if(!strcmp(cmd,"auto"))ok=ls_mixrf_nfc_auto(on);
        else if(!strcmp(cmd,"cards"))ok=ls_mixrf_card_scan(on);
        else if(!strcmp(cmd,"cc"))ok=ls_mixrf_receive(on,433920000);
    }else{
        LS_PUTS(mixrf_options,"mixrf probe|start|status|data|stop|sweep|ook|fsk|read|write TEXT|send -10|cc 315|cc/scan/nfc/auto/cards on/off|packets crc/raw|spi nfc/cc/nrf HEX,wMS,..");
        return 1;
    }
    puts(ok?"mixrf: accepted":"mixrf: unavailable, check status");
    return ok?0:1;
#else
    return 1;
#endif
}
