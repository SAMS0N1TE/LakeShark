/* LS_TEST_SOURCES: experiments/lorafam_decode.c; IEEE 802.15.4 SUN FSK
   PHR vectors constructed from the standard's MS/FCS/DW/length fields. */
#include "ls_test.h"
#include <string.h>
#include "lorafam_decode.h"
LS_CASE(wisun_normal_phr_fields)
{
    lorafam_phr_t p; LS_CHECK(lorafam_wisun_phr(0x0864,&p)); LS_EQ_UINT(p.length,100);
    LS_CHECK(p.whitening); LS_CHECK(!p.crc16); LS_CHECK(!p.mode_switch);
    LS_CHECK(lorafam_wisun_phr(0x17ff,&p)); LS_EQ_UINT(p.length,2047); LS_CHECK(p.crc16);
    LS_CHECK(!lorafam_wisun_phr(0x2004,&p)); LS_CHECK(!lorafam_wisun_phr(0x0803,&p));
    LS_CHECK(lorafam_wisun_phr(0x8000,&p)); LS_CHECK(p.mode_switch); LS_EQ_UINT(p.length,0);
}
LS_CASE(wisun_mac_frame_type_is_a_header_guess)
{
    uint8_t type; const uint8_t data[]={0x41,0x88,0x13,0x34,0x12,0x01,0,0x02,0};
    LS_CHECK(lorafam_wisun_mac(data,sizeof(data),&type)); LS_EQ_UINT(type,1);
    const uint8_t ack[]={2,0,1}; LS_CHECK(lorafam_wisun_mac(ack,3,&type)); LS_EQ_UINT(type,2);
    LS_CHECK(!lorafam_wisun_mac(data,1,&type)); LS_CHECK(!lorafam_wisun_mac(ack,2,&type));
    const uint8_t reserved[]={7,0,1}; LS_CHECK(!lorafam_wisun_mac(reserved,3,&type));
}

#include "ls_experiments.h"
#include "lorafam_module_fake.h"
#include "exp_views.h"
extern const ls_experiment_t exp_wisun;
LS_CASE(wisun_options_plan_and_oversized_readout)
{
    char why[80]; char *args[]={"3","41"}; LS_CHECK(exp_wisun.configure(2,args,why,sizeof(why)));
    LS_CHECK(exp_wisun.start(why,sizeof(why))); LS_EQ_UINT(lf_preset,2); LS_EQ_UINT(lf_channel,41); LS_EQ_UINT(lf_fec,1);
    lf_packet=(lr20xx_engine_packet_t){.length=300,.phr=0x092c,.rssi_dbm=-100}; lf_result=-2; exp_wisun.poll();
    char out[20][LS_EXP_LINE]; int n=exp_wisun.lines(out,20); LS_CHECK(n>=7);
    LS_CHECK(strstr(out[0],"927.200 MHz")); LS_CHECK(strstr(out[2],"PHR 1 frames 0")); LS_CHECK(strstr(out[3],"oversized dropped 1"));
    for(int i=0;i<n;i++) LS_CHECK(strlen(out[i])<LS_EXP_LINE);
    exp_wisun.stop(); args[1]="42"; LS_CHECK(!exp_wisun.configure(2,args,why,sizeof(why)));
    lf_begin_error=ESP_ERR_INVALID_STATE; LS_CHECK(!exp_wisun.start(why,sizeof(why))); lf_begin_error=ESP_OK;
}

/* The bits behind a preamble, built the long way round from the standard. */
static size_t put_bit;
static void bit(unsigned v) { if (put_bit < sizeof(lf_fsk_data) * 8) { if (v) lf_fsk_data[put_bit >> 3] |= (uint8_t)(0x80 >> (put_bit & 7)); put_bit++; } }
static void word(unsigned v, int n) { while (n--) bit(v >> n & 1); }
static void sun_frame(int preamble, unsigned sfd, unsigned phr, const uint8_t *psdu, int n)
{
    static const uint8_t pn9[] = { 0,0,0,0,1,1,1,1,0,1,1,1,0,0,0,0,1,0,1,1,0,0,1,1 };   /* its first 24 bits */
    unsigned hist[9]; for (int i = 0; i < 9; i++) hist[i] = 1;
    for (int i = 0; i < preamble; i++) bit(i & 1);
    word(sfd, 16); word(phr, 16);
    for (int i = 0; i < n * 8; i++) {
        const unsigned w = hist[i % 9] ^ hist[(i + 5) % 9];
        hist[i % 9] = w;
        if (i < 24 && w != pn9[i]) bit(9);
        bit((psdu[i / 8] >> (i % 8) & 1) ^ (phr & 0x800 ? w : 0));
    }
}
static int crc32_on(uint8_t *p, int n)
{
    uint32_t c = 0xffffffff;
    for (int i = 0; i < (n < 4 ? 4 : n) * 8; i++) { const unsigned d = i / 8 < n ? p[i / 8] >> (i % 8) & 1 : 0, t = (c ^ d) & 1; c >>= 1; if (t) c ^= 0xedb88320u; }
    c = ~c; for (int k = 0; k < 4; k++) p[n + k] = (uint8_t)(c >> (8 * k));
    return n + 4;
}
static int crc16_on(uint8_t *p, int n)
{
    unsigned c = 0;
    for (int i = 0; i < n * 8; i++) { const unsigned t = (c ^ p[i / 8] >> (i % 8)) & 1; c >>= 1; if (t) c ^= 0x8408; }
    p[n] = (uint8_t)c; p[n + 1] = (uint8_t)(c >> 8);
    return n + 2;
}
static bool readout_has(const char *what)
{
    char out[20][LS_EXP_LINE]; const int n = exp_wisun.lines(out, 20);
    for (int i = 0; i < n; i++) if (strstr(out[i], what)) return true;
    return false;
}
LS_CASE(wisun_on_the_sx1262_reads_headers_from_its_packet_engine)
{
    char why[80], *args[] = {"1b", "7"};
    lf_chip = LS_LORA_CHIP_SX126X; lf_begin_error = ESP_OK;
    LS_CHECK(exp_wisun.sx_fsk);
    LS_CHECK(exp_wisun.configure(2, args, why, sizeof(why)) && exp_wisun.start(why, sizeof(why)));
    LS_EQ_UINT(lf_fsk.freq_hz, 903600000); LS_EQ_UINT(lf_fsk.bitrate, 50000); LS_EQ_UINT(lf_fsk.deviation_hz, 12500);
    LS_EQ_UINT(lf_fsk.payload_bytes, 255); LS_EQ_UINT(lf_fsk.sync_bits, 24); LS_CHECK(lf_fsk.rssi_at_sync);

    /* A data frame with the 32-bit sum, its receipt a little later with the 16-bit one. */
    uint8_t data[40] = { 0x41, 0x88, 1, 2, 3 }, ack[8] = { 2, 0, 1 };
    const int n = crc32_on(data, 30), m = crc16_on(ack, 3);
    memset(lf_fsk_data, 0, sizeof(lf_fsk_data)); put_bit = 0;
    sun_frame(26, 0x904E, 0x0800 | n, data, n);
    for (int i = 0; i < 37; i++) bit(i * 7 % 5 < 2);
    sun_frame(64, 0x904E, 0x1800 | m, ack, m);
    lf_fsk_ready = 1;
    for (int i = 0; i < 4; i++) exp_wisun.poll();
    exp_net_t v; exp_wisun_net(&v);
    LS_EQ_UINT(v.frames, 2); LS_EQ_UINT(v.types[1], 1); LS_EQ_UINT(v.types[2], 1); LS_EQ_UINT(v.errors, 0);
    LS_CHECK(v.log[1].len == n && v.log[0].len == m && v.log[1].rssi == -81.5f);
    LS_CHECK(readout_has("frame type 2")); LS_CHECK(!readout_has("41 88"));

    /* One bit wrong is an error, a start of frame with FEC is counted, noise is nothing. */
    put_bit = 0; memset(lf_fsk_data, 0, sizeof(lf_fsk_data));
    sun_frame(0, 0x904E, 0x0800 | n, data, n); lf_fsk_data[20] ^= 4; lf_fsk_ready = 1;
    for (int i = 0; i < 3; i++) exp_wisun.poll();
    put_bit = 0; memset(lf_fsk_data, 0, sizeof(lf_fsk_data));
    sun_frame(8, 0x6F4E, 0x0800 | n, data, n); lf_fsk_ready = 1;
    for (int i = 0; i < 3; i++) exp_wisun.poll();
    uint32_t r = 1; for (int i = 0; i < 255; i++) { r = r * 1103515245u + 12345; lf_fsk_data[i] = (uint8_t)(r >> 16); }
    lf_fsk_ready = 1; for (int i = 0; i < 3; i++) exp_wisun.poll();
    exp_wisun_net(&v); LS_EQ_UINT(v.frames, 2); LS_EQ_UINT(v.errors, 1); LS_CHECK(readout_has("1 frames with it"));

    /* Longer than the 255 bytes: the header counts, the rest is not guessed at. */
    put_bit = 0; memset(lf_fsk_data, 0, sizeof(lf_fsk_data));
    sun_frame(16, 0x904E, 0x0800 | 900, data, n); lf_fsk_ready = 1;
    for (int i = 0; i < 3; i++) exp_wisun.poll();
    exp_wisun_net(&v); LS_EQ_UINT(v.frames, 3); LS_EQ_UINT(v.large, 1);
    lf_fsk_ends = 0; exp_wisun.stop(); LS_EQ_INT(lf_fsk_ends, 1);
    lf_chip = LS_LORA_CHIP_LR20XX;
}
LS_CASE(wisun_is_marked_lr2021_only)
{
    LS_CHECK(exp_wisun.lr2021_only);
}
