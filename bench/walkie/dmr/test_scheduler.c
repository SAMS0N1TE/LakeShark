/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "star_dmr_voice.h"
#include "star_dmr_stream.h"
#include "dmr.h"

#define LS_DMR_RADIO_HOST_TEST 1
#include "ls_dmr_radio.h"

static int64_t clock_us, revoke_us;
static bool locked;
static unsigned closed, sent, staged;
static int power_dbm;
static int64_t esp_timer_get_time(void) { return clock_us; }
static void vTaskDelay(unsigned ticks) { clock_us += ticks * 1000; }
static bool ls_lora_hw_locked_by_me(void) { return locked; }
static bool ls_lora_hw_try_lock(void) { if (locked) return false; return locked = true; }
static void ls_lora_hw_unlock(void) { assert(locked); locked = false; }
#include "../../../components/lakeshark/board/ls_dmr_worker.c"

static star_dmr_voice_t v;
static star_dmr_packet_t packet;
static int16_t audio[STAR_DMR_PCM_FRAME_SAMPLES * (STAR_DMR_QUEUE + 1)];
static unsigned no_timing;
static bool timing(void *opaque, star_dmr_timing_t *t)
{
    (void)opaque;
    *t = (star_dmr_timing_t){.age=0x211, .generation=5, .leader=0x45678,
        .source=0x98765, .new_leader=true, .leader_di=1, .source_di=2, .opcode=2};
    return !no_timing;
}
static star_dmr_voice_cfg_t config(unsigned slot)
{
    return (star_dmr_voice_cfg_t){.channel={slot ? STAR_DMR_DIRECT : STAR_DMR_MOBILE,slot ? slot : 1,11},
        .call={0x123456,0x813579,false}, .pcm_rate=16000, .launch_delay_us=160,
        .aligned=slot != 0, .frame_epoch_us=slot ? 1000 : 0, .timing=timing};
}

static double mse, worst;
static unsigned symbols;
static double desired(unsigned dibit)
{
    static const int level[4] = {648,1944,-648,-1944};
    return level[dibit];
}
static double chip(const star_dmr_packet_t *p, int k)
{
    if (k < 0 || k >= STAR_DMR_PACKET_BYTES * 8) return 0;
    return (p->packed[k/8] & (0x80 >> (k%8))) ? 3600 : -3600;
}
/* Independent receive matched filter, not the transmit coefficient table. */
static double h(double x)
{
    const double pi = 3.141592653589793;
    if (fabs(fabs(x)-1.25)<1e-9) x+=1e-7;
    if (fabs(x)<1e-9) return 1.+.2*(4./pi-1.);
    return (sin(.8*pi*x) + .8*x*cos(1.2*pi*x)) / (pi*x*(1-.64*x*x));
}
static void eye(const star_dmr_packet_t *p)
{
    uint8_t dibits[132];
    star_dmr_burst_to_dibits(p->burst, dibits);
    for (int s=0; s<132; ++s) {
        double value=0;
        for (int j=-112; j<112; ++j)
            value += chip(p, 14*s+35+j)*h((j+.5)/14.);
        double error=fabs(value/14.-desired(dibits[s]));
        if (error>worst) worst=error;
        mse+=error*error;
        ++symbols;
        assert(error < 648.);
    }
}

static void check_timing(void)
{
    uint8_t b[25], data[12], cc, type;
    dmr_burst_extract_bptc(packet.burst,b);
    assert(dmr_bptc_decode(b,data)==0 && dmr_block_crc_ok(data,DMR_CRC_MASK_CSBK));
    const uint8_t expect[10]={0x87,0,0x42,0x25,0x45,0x67,0x8b,0x98,0x76,0x54};
    assert(memcmp(data,expect,sizeof expect)==0);
    assert(dmr_burst_slot_type(packet.burst,&cc,&type)>=0 && cc==11 && type==3);
}

static void sequence(unsigned slot, int n)
{
    star_dmr_voice_cfg_t c=config(slot);
    c.call.individual=slot==1;
    assert(star_dmr_voice_init(&v,&c));
    for (int i=0; i<n; ) {
        int k=n-i>137 ? 137 : n-i;
        assert(star_dmr_voice_write(&v,audio+i,k)==k);
        i+=k;
    }
    assert(star_dmr_voice_finish(&v) && star_dmr_voice_finish(&v));
    assert(star_dmr_voice_write(&v,audio,1)==-1);
    star_dmr_rx_t rx;
    assert(star_dmr_rx_init(&rx,&c.channel));
    const int64_t base=slot ? (slot==1 ? 61000 : 31000) : 11000;
    const int actual=(n+319)/320, voice=6*((actual+17)/18);
    if (!n) {
        assert(star_dmr_voice_next(&v,1000,&packet)==STAR_DMR_COMPLETE);
        return;
    }
    for (int seq=0; seq<voice+2+(slot!=0); ++seq) {
        int64_t now=base+seq*60000-10000;
        if (slot && !seq) assert(star_dmr_voice_next(&v,1000,&packet)==STAR_DMR_WAIT);
        if (seq) assert(star_dmr_voice_next(&v,now-1,&packet)==STAR_DMR_WAIT);
        assert(star_dmr_voice_next(&v,now,&packet)==STAR_DMR_READY);
        assert(packet.slot_us==now+10000 && packet.launch_us==packet.slot_us+673);
        assert(packet.deadline_us==packet.slot_us+30000);
        assert(packet.launch_us+160+LS_DMR_RADIO_AIRTIME_US<packet.deadline_us);
        eye(&packet);
        if (seq==voice+2) {
            assert(packet.kind==STAR_DMR_TIMING);
            check_timing();
            continue;
        }
        star_dmr_event_t ev;
        star_dmr_event_kind_t kind=star_dmr_rx_burst(&rx,packet.burst,&ev);
        if (!seq) assert(kind==STAR_DMR_START && packet.kind==STAR_DMR_HEADER);
        else if (seq==voice+1) assert(kind==STAR_DMR_END && packet.kind==STAR_DMR_TERMINATOR);
        else {
            assert(kind==STAR_DMR_VOICE && packet.kind==STAR_DMR_SPEECH);
            assert(ev.phase==(seq-1)%6 && ev.phase==packet.phase);
            for (int j=0; j<3; ++j) {
                int idx=(seq-1)*3+j;
                assert(memcmp(&ev.frames[j],idx<actual ? &v.frames[idx] : &v.silence,9)==0);
            }
        }
    }
    assert(v.complete && !v.fault && v.padded==(unsigned)(voice*3-actual));
}

static void sustained(void)
{
    /* Wrap the queue many times and cross the 32-bit microsecond boundary.
     * Vary the time the worker wakes without changing the transmit clock. */
    star_dmr_voice_cfg_t c=config(2);
    const int64_t t0=4294900000LL;
    c.frame_epoch_us=t0;
    assert(star_dmr_voice_init(&v,&c));
    for (int i=0; i<=500; ++i) {
        if (i<500) assert(star_dmr_voice_write(&v,audio,960)==960);
        if (!i) assert(star_dmr_voice_next(&v,t0,&packet)==STAR_DMR_WAIT);
        int64_t at=t0+30000+60000*i;
        star_dmr_result_t r=star_dmr_voice_next(&v,at-10000+(i*313)%4800,&packet);
        if (i==500) {
            assert(r==STAR_DMR_FAULT && v.fault==STAR_DMR_TIMEOUT);
            assert(v.bursts==500 && v.encoded==1500 && !v.padded);
        } else {
            assert(r==STAR_DMR_READY && packet.slot_us==at);
            if (i) assert(packet.kind==STAR_DMR_SPEECH && packet.phase==(unsigned)(i-1)%6);
        }
    }
    assert(star_dmr_voice_init(&v,&c));
    assert(star_dmr_voice_write(&v,audio,1)==1 && star_dmr_voice_finish(&v));
    assert(star_dmr_voice_next(&v,t0,&packet)==STAR_DMR_WAIT);
    no_timing=1;
    for (int i=0; i<8; ++i)
        assert(star_dmr_voice_next(&v,t0+20000+60000*i,&packet)==STAR_DMR_READY);
    assert(star_dmr_voice_next(&v,t0+500000,&packet)==STAR_DMR_FAULT);
    assert(v.fault==STAR_DMR_BAD_TIMING && v.bursts==8);
    no_timing=0;
    assert(star_dmr_voice_init(&v,&c));
    assert(!star_dmr_voice_init(&v,NULL) && !v.initialized);
}

static void faults(void)
{
    star_dmr_voice_cfg_t c=config(0);
    c.channel.mode=STAR_DMR_BASE;
    assert(!star_dmr_voice_init(&v,&c));
    c=config(1); c.timing=NULL;
    assert(!star_dmr_voice_init(&v,&c));
    c=config(0); c.pcm_rate=8000;
    assert(star_dmr_voice_init(&v,&c));
    const int capacity=STAR_DMR_PCM_FRAME_SAMPLES*STAR_DMR_QUEUE;
    assert(star_dmr_voice_write(&v,audio,capacity+STAR_DMR_PCM_FRAME_SAMPLES)==capacity);
    assert(star_dmr_voice_write(&v,audio,1)==0);
    assert(star_dmr_voice_next(&v,0,&packet)==STAR_DMR_READY);
    assert(star_dmr_voice_next(&v,60000,&packet)==STAR_DMR_READY);
    assert(star_dmr_voice_write(&v,audio,160)==160);
    assert(star_dmr_voice_next(&v,125001,&packet)==STAR_DMR_FAULT && v.fault==STAR_DMR_LATE);
    assert(star_dmr_voice_init(&v,&c));
    assert(star_dmr_voice_write(&v,audio,480)==480);
    assert(star_dmr_voice_next(&v,0,&packet)==STAR_DMR_READY);
    assert(star_dmr_voice_next(&v,60000,&packet)==STAR_DMR_READY);
    assert(star_dmr_voice_next(&v,120000,&packet)==STAR_DMR_WAIT);
    assert(star_dmr_voice_next(&v,125000,&packet)==STAR_DMR_FAULT && v.fault==STAR_DMR_UNDERRUN);
    star_dmr_voice_abort(&v,STAR_DMR_CANCELLED);
    assert(star_dmr_voice_fault(&v)==STAR_DMR_UNDERRUN);
    assert(star_dmr_voice_init(&v,&c));
    assert(star_dmr_voice_next(&v,INT64_MAX,&packet)==STAR_DMR_FAULT);
}

/* A microphone that delivers in real time and then stands still, as it does
 * when the card or the closing receiver holds the audio task. */
static star_dmr_fault_t microphone(bool live, int stall_ms, bool lost, unsigned *bursts)
{
    star_dmr_voice_cfg_t cfg=config(0);
    cfg.live=live;
    assert(star_dmr_voice_init(&v,&cfg));
    int owed=0;
    int64_t last=0;
    *bursts=0;
    for (int ms=0; ms<4000; ++ms) {
        owed+=16;
        const bool still=ms>=1500 && ms<1500+stall_ms;
        if (ms==1500+stall_ms && lost) {
            /* The driver keeps 80 ms. The rest is reported missing. */
            const int gone=owed-1280;
            if (gone>0) {assert(star_dmr_voice_gap(&v,(unsigned)gone));owed=1280;}
        }
        if (!still) while (owed) {
            const int n=owed>320 ? 320 : owed;
            assert(star_dmr_voice_write(&v,audio,n)==n);
            owed-=n;
        }
        if (ms<120) continue;
        star_dmr_result_t r=star_dmr_voice_next(&v,ms*1000LL,&packet);
        if (r==STAR_DMR_FAULT) return star_dmr_voice_fault(&v);
        if (r!=STAR_DMR_READY) continue;
        if (last) assert(packet.slot_us-last==STAR_DMR_PERIOD_US);
        assert(packet.slot_us-ms*1000LL>=STAR_DMR_SETUP_US);
        last=packet.slot_us;
        ++*bursts;
    }
    return star_dmr_voice_fault(&v);
}
static void late_microphone(void)
{
    unsigned n;
    assert(microphone(true,0,false,&n)==STAR_DMR_OK && n>=64 && !v.padded);
    assert(microphone(true,60,true,&n)==STAR_DMR_OK && !v.padded);
    assert(microphone(false,400,true,&n)==STAR_DMR_UNDERRUN);
    assert(microphone(true,400,true,&n)==STAR_DMR_OK && n>=64 && v.padded>=9);
    /* The gap is made up, so the lead is what it was and stays that way. */
    const unsigned lead=v.head-v.tail;
    assert(lead>=3 && lead<=30);
    assert(star_dmr_voice_gap(&v,1000000) && v.head-v.tail<=lead+25);
    assert(star_dmr_voice_finish(&v));
    assert(!star_dmr_voice_gap(&v,160));
}

static bool permission(void *arg,uint32_t hz)
{
    return arg==&v && hz==433920000 && clock_us<revoke_us;
}
esp_err_t ls_dmr_radio_begin_power(uint32_t hz, int dbm)
{
    assert(locked && hz==433920000);
    power_dbm=dbm;
    return ESP_OK;
}
esp_err_t ls_dmr_radio_prepare(const uint8_t *data,size_t n)
{
    assert(locked && data && n==238);
    staged++;
    clock_us+=540;
    return ESP_OK;
}
esp_err_t ls_dmr_radio_send_at(int64_t launch,int64_t end,ls_dmr_radio_cancel_fn cancel,void *arg)
{
    assert(locked && launch>clock_us && end-launch==29327);
    assert(end==41000+60000*(int64_t)sent);
    clock_us=launch;
    if (cancel(arg)) return ESP_ERR_INVALID_STATE;
    ++sent;
    clock_us+=28530;
    return ESP_OK;
}
esp_err_t ls_dmr_radio_end(void)
{
    assert(locked);
    ++closed;
    return ESP_OK;
}
static void transport(void)
{
    star_dmr_voice_cfg_t busy=config(0);
    assert(star_dmr_voice_init(&v,&busy));
    assert(ls_dmr_voice_run_power(&v,433920000,23,permission,&v)==ESP_ERR_INVALID_ARG);
    assert(!locked && !staged && !closed && !v.fault);
    locked=true;
    revoke_us=1000000;
    assert(ls_dmr_voice_run(&v,433920000,permission,&v)==ESP_ERR_INVALID_STATE);
    assert(v.fault==STAR_DMR_RADIO && locked && !staged && !closed);
    locked=false;
    star_dmr_voice_cfg_t c=config(0);
    assert(star_dmr_voice_init(&v,&c));
    assert(ls_dmr_voice_run(&v,433920000,permission,&v)!=ESP_OK && !sent && !locked);
    for (int i=0; i<3; ++i) {
        clock_us=1000; staged=sent=closed=0;
        revoke_us=i==1 ? 70000 : INT64_MAX;
        assert(star_dmr_voice_init(&v,&c));
        if (i!=2) {
            assert(star_dmr_voice_write(&v,audio,320)==320);
            assert(star_dmr_voice_finish(&v));
        }
        esp_err_t err=i==1 ? ls_dmr_voice_run_power(&v,433920000,0,permission,&v)
                           : ls_dmr_voice_run(&v,433920000,permission,&v);
        assert(power_dbm==(i==1 ? 0 : -9));
        if (!i) assert(err==ESP_OK && sent==8 && staged==8);
        if (i==1) assert(err!=ESP_OK && sent==1 && staged==2 && v.fault==STAR_DMR_CANCELLED);
        if (i==2) assert(err==ESP_ERR_TIMEOUT && !staged && v.fault==STAR_DMR_TIMEOUT);
        assert(!locked && closed==1);
    }
}

/* Exercise the wire path from PCM through binary packet chips and an
 * independent matched receiver into StarLight's streaming discriminator.
 * No RF, IQ recordings or golden decoder output involved. */
static unsigned pcm_count, active;
static void samples(const int16_t *pcm, int n)
{
    pcm_count+=(unsigned)n;
    for (int j=0; j<n; ++j) active+=abs((int)pcm[j])>256;
}
static void loop(unsigned slot, int polarity, int offset, bool different)
{
    star_dmr_voice_cfg_t c=config(slot);
    assert(star_dmr_voice_init(&v,&c));
    assert(star_dmr_voice_write(&v,audio,320*18)==320*18);
    assert(star_dmr_voice_finish(&v));
    const lap_p25_config_t cfg={.nac=LAP_DMR_ANY_SLOT|11,
        .unit=LAP_DMR_RX | (c.call.destination + different)};
    lap_p25_stats_t stats={0};
    star_dmr_stream_reset(&cfg);
    pcm_count=active=0;
    unsigned sample=0;
    int64_t now=1000;
    for (int k=0; k<8; ++k) {
        while (star_dmr_voice_next(&v,now,&packet)==STAR_DMR_WAIT) now+=1000;
        assert(!v.fault);
        now=packet.slot_us+50000;
        int16_t hz[940];
        unsigned used=0;
        /* The clock never restarts between bursts. Half-sample drift
         * in a 60 ms interval is intentional at 15,625 samples/s. */
        while (sample*1000u < (unsigned)(k+1)*60u*15625u) {
            double u=(sample+.35)*67200./15625.-k*4032.-56.-.5;
            double y=0;
            int center=(int)floor(u);
            if (center < 2020)
                for (int j=center-111;j<=center+112;++j)
                    y+=chip(&packet,j)*h((j-u)/14.);
            hz[used++]=(int16_t)(offset+polarity*y/14.);
            sample++;
        }
        star_dmr_stream_push(hz,(int)used,&stats,samples);
    }
    if (different) {
        assert(!stats.frames && !pcm_count && stats.muted==6);
    } else {
        assert(stats.frames==18 && stats.clear==6 && !stats.errors);
        assert(stats.unit==c.call.source && stats.hdu==c.call.destination);
        assert(pcm_count==5760 && active>2000);
    }
}

int main(void)
{
    late_microphone();
    for (unsigned j=0; j<sizeof(audio)/sizeof(*audio); ++j)
        audio[j]=(int16_t)(8000*sin(.073*j)+2000*cos(.417*j));
    for (unsigned slot=0; slot<=2; ++slot) {
        loop(slot,1,0,false);
        loop(slot,-1,1035,false);
        loop(slot,-1,-920,true);
        sequence(slot,0);
        sequence(slot,1);
        sequence(slot,320*18);
        sequence(slot,320*21+87);
    }
    sustained();
    faults();
    transport();
    printf("DMR scheduler passed: %u matched-filter symbols, %.2f Hz RMS, %.2f Hz worst\n",
           symbols,sqrt(mse/symbols),worst);
    return 0;
}
