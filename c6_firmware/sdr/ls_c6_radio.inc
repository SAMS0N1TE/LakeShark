/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-C6 snapshot backend. Register sequence, LO plan,
 * filter calibration and DC recalibration adapted from ESPARGOS/esp-sdr
 * 3ab3b65 (targets/esp32c6/chip.h, common/rx_lo.h, rx_bandwidth.h,
 * rx_recalibration.c and families/c5_c6_c61/receiver.c). */
#include "esp_rom_sys.h"
#include "esp_wifi.h"
#include "heap_memory_layout.h"
#include "soc/soc.h"

SOC_RESERVE_MEMORY_REGION(BANK_AT, BANK_END, ls_c6_dump);
#define DUMP 0x600a9004u
#define OWNER 0x60095004u
#define GAIN 0x600a702cu
static volatile uint32_t *const bank = (volatile uint32_t *)BANK_AT;
extern unsigned rom_chip_i2c_readReg(unsigned, unsigned, unsigned);
extern void rom_chip_i2c_writeReg(unsigned, unsigned, unsigned, unsigned);
extern void phy_set_freq(unsigned, int);
extern void chip_v7_set_chan(unsigned, unsigned);
extern void __real_chip_v7_set_chan_ana(unsigned);
extern void ram_stop_tx_tone(unsigned);
extern void pbus_workmode(void);
extern void rom_pbus_xpd_tx_off(void);
extern void ram_pbus_xpd_rx_on(unsigned);
extern void set_rxclk_en(unsigned);
extern uint8_t phy_param[];
extern void set_rx_gain_table(void);
static uint32_t calibrating;
static struct {
    wifi_mode_t mode;
    wifi_ps_type_t ps;
    uint8_t channel;
    wifi_second_chan_t second;
    unsigned gain, lo, filter[2];
    bool raw, started, packet;
    int8_t power;
} home;

static void pll(uint32_t khz)
{
    bool alt = khz < 2210000;
    uint32_t synth = alt ? (khz * 6 + 2) / 5 : khz;
    phy_set_freq(synth / 1000, synth % 1000);
    unsigned v = rom_chip_i2c_readReg(0x62, 1, 16);
    rom_chip_i2c_writeReg(0x62, 1, 16, (v & ~8u) | (alt ? 8 : 0));
}

void __wrap_chip_v7_set_chan_ana(unsigned ch)
{
    __real_chip_v7_set_chan_ana(ch);
    if (calibrating) pll(calibrating);
}

static void dc(uint32_t khz)
{
    REG_CLR_BIT(GAIN, 1u << 23);
    calibrating = khz;
    pll(khz);
    *(uint32_t *)(phy_param + 164) &= ~0x280u;
    set_rx_gain_table();
    calibrating = 0;
}

#include "esp_phy_cert_test.h"
#define TONE_CTL 0x600a0420u
static esp_timer_handle_t cutoff;
static volatile bool carrier;
static unsigned base_qdb;
static volatile unsigned minimum_qdb;

/* IDF 5.5.4 wifiscwout narrows the sum of backoff and calibration to
 * int8_t. Apply the attenuation limit before either tone enable is written. */
extern void __real_ram_start_tx_tone_step(unsigned, unsigned, unsigned, unsigned, unsigned, unsigned);
extern const uintptr_t *g_phyFuns;
void __wrap_ram_start_tx_tone_step(unsigned on, unsigned step, unsigned q,
                                  unsigned second, unsigned step2, unsigned q2)
{
    unsigned floor = minimum_qdb;
    if (floor) {
        const int qdb = ls_c6sdr_tone_qdb(floor, on, step, q, second, step2, q2);
        if (qdb < 0) {
            ram_stop_tx_tone(1);
            return;
        }
        q = (unsigned)qdb;
    }
    __real_ram_start_tx_tone_step(on, step, q, second, step2, q2);
}

/* Independent of the Hosted and SDR tasks. A reset also clears a stuck
 * PHY. Do not run general Wi-Fi or queue operations in the shutdown hook. */
static void silence(void)
{
    if (carrier) {
        ram_stop_tx_tone(1);
        rom_pbus_xpd_tx_off();
    }
}

static void expired(void *ctx)
{
    (void)ctx;
    if (carrier) {
        silence();
        esp_restart();
    }
}

static void carrier_off(void *ctx)
{
    (void)ctx;
    if (!carrier) return;
    ram_stop_tx_tone(1);
    esp_phy_wifi_tx_tone(0, 1, 0);
    rom_pbus_xpd_tx_off();
    if (REG_READ(TONE_CTL) & BIT18) esp_restart();
    carrier = false;
    esp_timer_stop(cutoff);
}

static int carrier_on(void *ctx, unsigned channel, unsigned db)
{
    (void)ctx;
    if (!home.raw || carrier || !cutoff || channel < 1 || channel > 13 ||
        db < 16 || db > 20 || (rom_chip_i2c_readReg(0x62,1,16) & 8))
        return LS_C6SDR_E_RANGE;
    /* The pinned C6 RF test library calls through byte offset 152. */
    if (!g_phyFuns || g_phyFuns[152 / sizeof(uintptr_t)] != (uintptr_t)__wrap_ram_start_tx_tone_step)
        return LS_C6SDR_E_UNSUPPORTED;
    if (esp_timer_start_once(cutoff, 75000) != ESP_OK) return LS_C6SDR_E_RADIO;
    carrier = true;
    minimum_qdb = db*4;
    esp_phy_wifi_tx_tone(1, channel, db*4);
    minimum_qdb = 0;
    const uint32_t ctl = REG_READ(TONE_CTL);
    /* IDF 5.5.4 ram_start_tx_tone_step stores -attenuation in bits 10..17. */
    base_qdb = (0u - (ctl >> 10)) & 255u;
    return (ctl & BIT18) && base_qdb >= db*4 && base_qdb <= LS_C6_TONE_MAX_QDB ?
        LS_C6SDR_OK : LS_C6SDR_E_RADIO;
}

static int attenuate(void *ctx, unsigned extra)
{
    (void)ctx;
    if (!carrier || extra > 24) return LS_C6SDR_E_RANGE;
    /* Never increase the level above the calibrated starting setting. */
    unsigned q = base_qdb + extra*4;
    if (q > LS_C6_TONE_MAX_QDB) q = LS_C6_TONE_MAX_QDB;
    const uint32_t mask = 255u << 10;
    uint32_t v = (REG_READ(TONE_CTL) & ~mask) | ((0u-q) << 10 & mask);
    REG_WRITE(TONE_CTL, v);
    return REG_READ(TONE_CTL) == v ? LS_C6SDR_OK : LS_C6SDR_E_RADIO;
}

static void restore(void *ctx)
{
    (void)ctx;
    carrier_off(ctx);
    if (home.packet) {
        esp_wifi_register_80211_tx_cb(NULL);
        if (esp_wifi_stop()!=ESP_OK) esp_restart();
    }
    if (home.raw) {
        rom_chip_i2c_writeReg(0x62, 1, 16, home.lo);
        for (unsigned j=0; j<2; ++j) rom_chip_i2c_writeReg(0x67, 1, 4+j, home.filter[j]);
        dc(home.channel == 14 ? 2484000 : 2407000 + home.channel * 5000);
        chip_v7_set_chan(home.channel == 14 ? 2484 : 2407 + home.channel * 5, 0);
        REG_WRITE(GAIN, home.gain);
        home.raw = false;
    }
    if (home.started) {
        esp_wifi_set_promiscuous(false);
        esp_wifi_stop();
    }
    // A failed restore must not strand Hosted with a receiver-only modem.
    if (esp_wifi_set_mode(home.mode) != ESP_OK || esp_wifi_start() != ESP_OK ||
        esp_wifi_set_ps(home.ps) != ESP_OK ||
        esp_wifi_set_channel(home.channel, home.second) != ESP_OK ||
        (home.packet && esp_wifi_set_max_tx_power(home.power) != ESP_OK)) esp_restart();
    home.packet = home.started = false;
}

static int save_home(void)
{
    bool promiscuous;
    if (T.no_way_back || esp_wifi_get_mode(&home.mode) != ESP_OK ||
        (home.mode != WIFI_MODE_STA && home.mode != WIFI_MODE_NULL) ||
        esp_wifi_get_promiscuous(&promiscuous) != ESP_OK || promiscuous ||
        esp_wifi_get_ps(&home.ps) != ESP_OK ||
        esp_wifi_get_channel(&home.channel, &home.second) != ESP_OK ||
        !home.channel || home.channel > 14) return LS_C6SDR_E_BUSY;
    return LS_C6SDR_OK;
}

static int claim(void *ctx)
{
    if (save_home() || esp_wifi_stop() != ESP_OK) return LS_C6SDR_E_BUSY;
    home.started = esp_wifi_set_mode(WIFI_MODE_NULL) == ESP_OK && esp_wifi_start() == ESP_OK;
    if (!home.started || esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK ||
        esp_wifi_set_promiscuous(true) != ESP_OK ||
        esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
        restore(ctx);
        return LS_C6SDR_E_RADIO;
    }
    home.gain = REG_READ(GAIN);
    home.lo = rom_chip_i2c_readReg(0x62, 1, 16);
    for (unsigned j=0; j<2; ++j) home.filter[j] = rom_chip_i2c_readReg(0x67, 1, 4+j);
    home.raw = true;
    return LS_C6SDR_OK;
}

/* One unassociated data frame at a time. Only the bytes following the
 * local experimental EtherType are supplied by the application. */
static volatile int packet_done;
static uint8_t frame[64];
static uint8_t packet_channel;
static void packet_complete(const esp_80211_tx_info_t *info)
{
    if (info && info->ifidx == WIFI_IF_STA && info->data &&
        info->data_len >= 8 && !memcmp(info->data+24,frame+24,8))
        __atomic_store_n(&packet_done,info->tx_status==WIFI_SEND_SUCCESS?1:-1,__ATOMIC_RELEASE);
}

static int packet_claim(void *ctx, const ls_c6sdr_wave_t *p)
{
    if (save_home() || home.mode != WIFI_MODE_STA ||
        esp_wifi_get_max_tx_power(&home.power) != ESP_OK ||
        esp_wifi_stop() != ESP_OK) return LS_C6SDR_E_BUSY;
    if (esp_wifi_start() != ESP_OK) { restore(ctx); return LS_C6SDR_E_RADIO; }
    home.packet = true;
    packet_channel=p->channel;
    wifi_second_chan_t second;
    uint8_t channel;
    int8_t power;
    if (esp_wifi_set_max_tx_power(p->power_dbm*4) != ESP_OK ||
        esp_wifi_get_max_tx_power(&power) != ESP_OK || power > p->power_dbm*4 ||
        esp_wifi_set_channel(p->channel,WIFI_SECOND_CHAN_NONE) != ESP_OK ||
        esp_wifi_get_channel(&channel,&second) != ESP_OK ||
        second != WIFI_SECOND_CHAN_NONE || channel != p->channel ||
        esp_wifi_get_mac(WIFI_IF_STA,frame+10) != ESP_OK ||
        esp_wifi_register_80211_tx_cb(packet_complete) != ESP_OK) {
        restore(ctx);
        return LS_C6SDR_E_RADIO;
    }
    return 0;
}

static int send_packet(void *ctx, const uint8_t *data, unsigned n)
{
    (void)ctx;
    uint8_t channel;
    wifi_second_chan_t secondary;
    if (!home.packet || !n || n>32 ||
        esp_wifi_get_channel(&channel,&secondary)!=ESP_OK ||
        channel!=packet_channel || secondary!=WIFI_SECOND_CHAN_NONE) return LS_C6SDR_E_RANGE;
    const uint8_t llc[]={0xaa,0xaa,3,0,0,0,0x88,0xb5};
    frame[0]=8;
    memset(frame+4,255,6);
    memset(frame+16,255,6);
    memcpy(frame+24,llc,sizeof(llc));
    memcpy(frame+32,data,n);
    __atomic_store_n(&packet_done,0,__ATOMIC_RELEASE);
    if (esp_wifi_80211_tx(WIFI_IF_STA,frame,32+n,true)!=ESP_OK) return LS_C6SDR_E_RADIO;
    int64_t until=esp_timer_get_time()+20000;
    int done;
    do {
        done=__atomic_load_n(&packet_done,__ATOMIC_ACQUIRE);
        if (!done) esp_rom_delay_us(50);
    } while (!done && esp_timer_get_time()<until);
    return done==1 ? 0 : LS_C6SDR_E_RADIO;
}

static int tune(void *ctx, uint32_t khz, uint32_t rate, int gain, uint32_t filter)
{
    (void)ctx; (void)rate;
    if (khz < 1950000 || khz > 2700000 || gain > (int)((home.gain >> 8) & 127)) return LS_C6SDR_E_RANGE;
    ram_stop_tx_tone(1);
    pbus_workmode();
    rom_pbus_xpd_tx_off();
    dc(khz);
    rom_chip_i2c_writeReg(0x62, 1, 16, home.lo & ~8u);
    chip_v7_set_chan(2412, 0);
    pll(khz);
    pbus_workmode();
    rom_pbus_xpd_tx_off();
    ram_pbus_xpd_rx_on(1);
    set_rxclk_en(1);
    unsigned cap = filter >= 54000 ? 0 : filter >= 39000 ? 8 : filter >= 20000 ? 32 : filter >= 15000 ? 48 : 60;
    for (unsigned j=0; j<2; ++j) rom_chip_i2c_writeReg(0x67, 1, 4+j, (home.filter[j] & ~63u) | cap);
    if (gain >= 0) REG_WRITE(GAIN, (REG_READ(GAIN) & ~0x7f800000u) | (1u<<23) | ((unsigned)gain<<24));
    esp_rom_delay_us(3000);
    return LS_C6SDR_OK;
}

static void pause_us(void *ctx, uint32_t us) { (void)ctx; esp_rom_delay_us(us); }

/* A done bit alone cannot distinguish a fresh transfer from stale RAM.
 * Poison the spare high bits before waiting for an appointment. */
static void prepare(void *ctx, unsigned n)
{
    (void)ctx;
    if (n > 16380 || (REG_READ(DUMP) & BIT31)) return;
    for (unsigned j=0; j<n; j++) bank[j] = 0xf17e0000u | j;
}

static int capture(void *ctx, uint32_t rate, unsigned n, const uint32_t **out, uint32_t *trigger)
{
    (void)ctx;
    static const uint32_t regs[] = {0x600a9804, 0x600a9814, 0x600a980c, 0x600a9014, 0x600a9008, 0x600a20b4, OWNER};
    uint32_t before[7];
    if (!home.raw || !n || n > 16380 || (REG_READ(DUMP) & BIT31)) return LS_C6SDR_E_BUSY;
    for (int j=0; j<7; j++) before[j] = REG_READ(regs[j]);
    for (unsigned j=0; j<4; j++) bank[n+j] = 0x5a5aa5a5u ^ j;
    REG_WRITE(regs[0], UINT32_MAX);
    REG_WRITE(regs[1], 0x7ffffu);
    REG_WRITE(regs[2], UINT32_MAX);
    REG_WRITE(DUMP, 0);
    REG_WRITE(regs[3], (before[3] & ~0x01ffffffu) | (1u<<6) | (2u<<12) | (3u<<18));
    REG_WRITE(regs[4], (before[4] & ~0x78000u) | (15u<<15));
    REG_CLR_BIT(regs[5], 1);
    REG_WRITE(OWNER, (before[6] & ~0xf00u) | 0x400u);
    __asm__ volatile("fence rw,rw" ::: "memory");
    (void)REG_READ(OWNER);
    unsigned ctl = n | ((rate == 80000 ? 0u : rate == 40000 ? 1u : 3u)<<15);
    REG_WRITE(DUMP, ctl | BIT18);
    REG_WRITE(DUMP, ctl | BIT31);
    /* The ROM delay spans ticks and can finish late. Arm early and align
       the actual strobe to the same clock used for the look timestamp.
       With an 8 us guard the first strobe after tuning could still be
       27 us late. Protect only the final 64 us and the two writes. */
    static portMUX_TYPE edge = portMUX_INITIALIZER_UNLOCKED;
    if (S.plan.timed) {
        while ((int32_t)(*trigger - (uint32_t)esp_timer_get_time()) > 64) {}
        portENTER_CRITICAL(&edge);
        while ((int32_t)(*trigger - (uint32_t)esp_timer_get_time()) > 0) {}
    }
    *trigger = (uint32_t)esp_timer_get_time();
    REG_WRITE(DUMP, ctl | BIT31 | BIT19);
    REG_WRITE(DUMP, ctl | BIT31);
    if (S.plan.timed) portEXIT_CRITICAL(&edge);
    int64_t deadline = esp_timer_get_time() + 3000;
    while (!(REG_READ(DUMP) & BIT18) && esp_timer_get_time() < deadline) {}
    S.stats.dump_reg = REG_READ(DUMP);
    S.stats.dump_us = (uint32_t)esp_timer_get_time() - *trigger;
    bool done = S.stats.dump_reg & BIT18;
    REG_WRITE(DUMP, 0);
    for (int j=6; j>=0; j--) REG_WRITE(regs[j], before[j]);
    __asm__ volatile("fence rw,rw" ::: "memory");
    (void)REG_READ(OWNER);
    S.stats.triggers++;
    if (done) S.stats.done++;
    for (unsigned j=0; j<4; j++) if (bank[n+j] != (0x5a5aa5a5u ^ j)) {
        S.stats.overrun++; done = false; break;
    }
    for (unsigned j=0; j<n; j++) if (bank[j] == (0xf17e0000u | j)) {
        S.stats.stale++; done = false; break;
    }
    *out = (const uint32_t *)bank;
    return done ? LS_C6SDR_OK : LS_C6SDR_E_RADIO;
}
