/* LS_TEST_SOURCES: experiments/lorafam_decode.c; US classic MPDUs encoded
   using G.9959 header layout and independent XOR/CRC test vectors. */
#include "ls_test.h"
#include <string.h>
#include "lorafam_decode.h"
LS_CASE(us_r1_and_r2_mac_checksum)
{
    const uint8_t p[]={0xde,0xad,0xbe,0xef,1,0x41,2,10,3,0x96};
    lorafam_zwave_t z;
    for(uint8_t rate=1;rate<=2;rate++) {
        LS_CHECK(lorafam_zwave(p,sizeof(p),rate,&z)); LS_CHECK(z.checksum_ok);
        LS_EQ_UINT(z.homeid,0xdeadbeef); LS_EQ_UINT(z.source,1); LS_EQ_UINT(z.dest,3); LS_EQ_UINT(z.control,0x4102);
    }
    uint8_t bad[10]; memcpy(bad,p,10); bad[9]^=1; LS_CHECK(lorafam_zwave(bad,10,1,&z)); LS_CHECK(!z.checksum_ok);
    bad[7]=9; LS_CHECK(!lorafam_zwave(bad,10,1,&z));
    for(size_t n=0;n<10;n++) LS_CHECK(!lorafam_zwave(p,n,1,&z));
    LS_CHECK(!lorafam_zwave(p,10,0,&z));
}
LS_CASE(us_r3_crc16_and_multicast)
{
    const uint8_t p[]={0xde,0xad,0xbe,0xef,1,0x41,2,11,3,0x7a,0x27}; lorafam_zwave_t z;
    LS_CHECK(lorafam_zwave(p,sizeof(p),3,&z)); LS_CHECK(z.checksum_ok);
    uint8_t bad[11]; memcpy(bad,p,11); bad[0]^=1;
    LS_CHECK(lorafam_zwave(bad,11,3,&z)); LS_CHECK(!z.checksum_ok);
    bad[5]=2; LS_CHECK(lorafam_zwave(bad,11,3,&z)); LS_CHECK(!z.dest_known);
}

#include "ls_experiments.h"
#include "lorafam_module_fake.h"
extern const ls_experiment_t exp_zwave;
LS_CASE(zwave_table_uses_only_frames_with_good_fcs)
{
    char why[80]; LS_CHECK(exp_zwave.start(why,sizeof(why))); LS_EQ_INT(lf_engine,LR20XX_ENGINE_ZWAVE);
    const uint8_t p[]={0xde,0xad,0xbe,0xef,1,0x41,2,10,3,0x96}; memcpy(lf_data,p,10);
    lf_packet=(lr20xx_engine_packet_t){.length=10,.rate=2,.rssi_dbm=-80}; lf_result=10; exp_zwave.poll();
    lf_data[9]^=1; lf_result=10; exp_zwave.poll();
    char out[20][LS_EXP_LINE]; int n=exp_zwave.lines(out,20); bool found=false;
    for(int i=0;i<n;i++) { LS_CHECK(strlen(out[i])<LS_EXP_LINE); if(strstr(out[i],"DEADBEEF   1     1")) found=true; }
    LS_CHECK(found); LS_CHECK(strstr(out[2],"bad FCS/header 1")); LS_CHECK(strstr(out[5],"FCS BAD"));
    exp_zwave.stop();
}

LS_CASE(zwave_is_marked_lr2021_only)
{
    LS_CHECK(exp_zwave.lr2021_only);
}

/* The SX1262's 125 kHz of I/Q: an R2 frame, then an R1 frame, each at its own
   place beside the tuned frequency. */
#include "lr_wf_session.h"
#include <math.h>
static bool s_sx_board;
static lr_wf_consumer_t s_take;
ls_lora_chip_t ls_lora_fitted(void) { return s_sx_board ? LS_LORA_CHIP_SX126X : LS_LORA_CHIP_LR20XX; }
esp_err_t lr_wf_start_consumer(uint32_t hz, lr_wf_consumer_t take, void *ctx) { (void)ctx; LS_EQ_UINT(hz, 908410000u); s_take = take; return ESP_OK; }
bool lr_wf_stop_if(lr_wf_consumer_t take, void *ctx) { (void)ctx; if (take != s_take) return false; s_take = NULL; return true; }
static double s_ph;
static uint32_t s_rnd = 5;
static double hiss(void) { double v = 0; for (int k = 0; k < 6; k++) { s_rnd = s_rnd * 1664525u + 1013904223u; v += (s_rnd >> 8) / 8388608.0 - 1; } return v * 500; }
static void on_air(const uint8_t *chips, int n, double baud, double offset)
{
    static int16_t iq[2 * 64]; int have = 0;
    const int samples = (int)(n * 125000.0 / baud);
    for (int k = 0; k < samples; k++) {
        const int at = (int)(k * baud / 125000.0);
        s_ph += 2 * M_PI * (offset + (chips[at] == 2 ? 0 : chips[at] ? 20000 : -20000)) / 125000;
        const double amp = chips[at] == 2 ? 0 : 6000;
        iq[2 * have] = (int16_t)(amp * cos(s_ph) + hiss()); iq[2 * have + 1] = (int16_t)(amp * sin(s_ph) + hiss());
        if (++have == 64) { s_take(NULL, (const uint8_t *)iq, sizeof(iq), false); have = 0; }
    }
}
static int frame_chips(uint8_t *out, const uint8_t *p, int n, bool manchester)
{
    int c = 0;
    for (int k = 0; k < 100; k++) out[c++] = 2;                 /* quiet first */
    for (int k = -11; k < n; k++) {
        const uint8_t b = k < -1 ? 0x55 : k == -1 ? 0xf0 : p[k];
        for (int j = 7; j >= 0; j--) {
            const uint8_t one = b >> j & 1;
            out[c++] = one;
            if (manchester) out[c++] = !one;
        }
    }
    for (int k = 0; k < 100; k++) out[c++] = 2;
    return c;
}
LS_CASE(the_sx1262_hears_both_slow_rates_from_its_iq)
{
    static uint8_t chips[2048]; char why[80], out[20][LS_EXP_LINE];
    uint8_t p[] = {0x12,0x34,0x56,0x78,7,0x41,1,11,1,0x25,0}; uint8_t sum = 0xff;
    for (int i = 0; i < 10; i++) { sum ^= p[i]; } p[10] = sum;
    s_sx_board = true;
    LS_CHECK(exp_zwave.start(why, sizeof(why))); LS_CHECK(s_take != NULL);
    on_air(chips, frame_chips(chips, p, sizeof(p), false), 40000, -10000 + 1500);
    p[4] = 9; p[10] ^= 7 ^ 9;
    on_air(chips, frame_chips(chips, p, sizeof(p), true), 19200, 10000 - 1500);
    for (int k = 0; k < 4; k++) exp_zwave.poll();
    const int n = exp_zwave.lines(out, 20); bool r2 = false, r1 = false;
    for (int i = 0; i < n; i++) {
        printf("  %s\n", out[i]); LS_CHECK(!strstr(out[i], "dBm") && !strstr(out[i], "nan"));
        r2 |= strstr(out[i], "12345678   7     1") != NULL; r1 |= strstr(out[i], "12345678   9     1") != NULL;
    }
    LS_CHECK(r2); LS_CHECK(r1);
    exp_zwave.stop(); LS_CHECK(s_take == NULL); s_sx_board = false;
}
