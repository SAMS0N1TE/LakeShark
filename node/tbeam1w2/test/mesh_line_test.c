#include "mesh_line.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(c) do { checks++; if(!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while(0)

static int split(char *s, char **argv, int max)
{
    int n = 0;
    while(*s && n < max) {
        while(*s == ' ') s++;
        if(!*s) break;
        argv[n++] = s;
        while(*s && *s != ' ') s++;
        if(*s) *s++ = 0;
    }
    return n;
}

static ml_res feed(ml_asm *a, const char *line)
{
    char b[300], *argv[8];
    snprintf(b, sizeof(b), "%s", line);
    return ml_tx_part(a, split(b, argv, 8), argv);
}

static unsigned rnd(void)
{
    static unsigned s = 12345;
    s = s * 1103515245u + 12345u;
    return s >> 8;
}

static void p4_join(const uint8_t *frame, unsigned len)
{
    char head[ML_LINE];
    ml_rx_head(head, sizeof(head), 4242, "MF", 913125000u, -71.5f, 9.25f, frame, len, 123456);
    CHECK(strlen(head) <= 240);
    unsigned seq, hz, n, crc, ms;
    char tag[8];
    float rssi, snr;
    CHECK(sscanf(head, "MR %u %7s %u %f %f %u %x %u", &seq, tag, &hz, &rssi, &snr, &n, &crc, &ms) == 8);
    CHECK(seq == 4242 && !strcmp(tag, "MF") && hz == 913125000u && n == len && ms == 123456);
    uint8_t got[ML_FRAME_MAX];
    unsigned have = 0;
    for(unsigned k = 1; k <= ml_parts(len); k++) {
        char line[ML_LINE];
        const int w = ml_rx_part(line, sizeof(line), 4242, k, frame, len);
        CHECK(w > 0 && w <= 240 && (size_t)w == strlen(line));
        unsigned s2, k2;
        char hex[2 * ML_PART + 1];
        CHECK(sscanf(line, "MD %u %u %192s", &s2, &k2, hex) == 3);
        CHECK(s2 == seq && k2 == k);
        const int b = ml_unhex(got + have, sizeof(got) - have, hex);
        CHECK(b > 0 && b <= ML_PART);
        if(b > 0) have += (unsigned)b;
    }
    CHECK(have == len);
    CHECK(!memcmp(got, frame, len));
    CHECK(ml_crc16(got, have) == crc);
}

int main(void)
{
    CHECK(ml_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
    CHECK(ml_crc16(NULL, 0) == 0xFFFF);

    const uint8_t a[4] = {0x00, 0x7F, 0xA5, 0xFF};
    char h[16];
    CHECK(ml_hex(h, sizeof(h), a, 4) == 8 && !strcmp(h, "007fa5ff"));
    uint8_t b[4];
    CHECK(ml_unhex(b, 4, "007FA5ff") == 4 && !memcmp(a, b, 4));
    CHECK(ml_unhex(b, 4, "007") == -1);
    CHECK(ml_unhex(b, 4, "") == -1);
    CHECK(ml_unhex(b, 4, "0g") == -1);
    CHECK(ml_unhex(b, 2, "000000") == -1);

    CHECK(ml_parts(0) == 0 && ml_parts(1) == 1 && ml_parts(96) == 1 && ml_parts(97) == 2);
    CHECK(ml_parts(192) == 2 && ml_parts(193) == 3 && ml_parts(255) == 3);

    char line[ML_LINE];
    const uint8_t f3[3] = {1, 2, 3};
    ml_rx_head(line, sizeof(line), 7, "MC", 910525000u, -100.5f, -12.5f, f3, 3, 99);
    char want[64];
    snprintf(want, sizeof(want), "MR 7 MC 910525000 -100.5 -12.5 3 %04x 99", ml_crc16(f3, 3));
    CHECK(!strcmp(line, want));
    CHECK(ml_rx_part(line, sizeof(line), 7, 1, f3, 3) == 13 && !strcmp(line, "MD 7 1 010203"));
    CHECK(ml_rx_part(line, sizeof(line), 7, 2, f3, 3) == -1);
    CHECK(ml_rx_part(line, sizeof(line), 7, 0, f3, 3) == -1);
    CHECK(ml_rx_part(line, 13, 7, 1, f3, 3) == -1);
    CHECK(ml_rx_part(line, 14, 7, 1, f3, 3) == 13);
    ml_rx_head(line, sizeof(line), 70000, "LF", 1, 0, 0, f3, 3, 0);
    CHECK(!strncmp(line, "MR 4464 ", 8));

    uint8_t frame[ML_FRAME_MAX];
    for(unsigned len = 1; len <= ML_FRAME_MAX; len++) {
        for(unsigned i = 0; i < len; i++) frame[i] = (uint8_t)rnd();
        p4_join(frame, len);
    }

    ml_asm m = {0};
    CHECK(feed(&m, "mtx 1 1/1 c0ffee") == ML_DONE && m.len == 3 && m.seq == 1 && m.buf[0] == 0xC0 && m.buf[2] == 0xEE);
    CHECK(!m.active);
    CHECK(feed(&m, "mtx 2 1/3 0102") == ML_MORE && m.active);
    CHECK(feed(&m, "mtx 2 2/3 0304") == ML_MORE);
    CHECK(feed(&m, "mtx 2 3/3 05") == ML_DONE && m.len == 5 && m.buf[4] == 5);
    CHECK(feed(&m, "mtx 3 2/2 01") == ML_E_ORDER);
    CHECK(feed(&m, "mtx 3 1/2 01") == ML_MORE);
    CHECK(feed(&m, "mtx 4 2/2 01") == ML_E_ORDER && !m.active);
    CHECK(feed(&m, "mtx 5 1/2 01") == ML_MORE);
    CHECK(feed(&m, "mtx 5 1/2 02") == ML_MORE && m.len == 1 && m.buf[0] == 2);
    CHECK(feed(&m, "mtx 5 2/3 02") == ML_E_ORDER);
    CHECK(feed(&m, "mtx 6 1/1 0") == ML_E_HEX);
    CHECK(feed(&m, "mtx 6 1/1 zz") == ML_E_HEX);
    CHECK(feed(&m, "mtx 6 2/1 00") == ML_E_ARGS);
    CHECK(feed(&m, "mtx 6 0/1 00") == ML_E_ARGS);
    CHECK(feed(&m, "mtx 6 1 00") == ML_E_ARGS);
    CHECK(feed(&m, "mtx 6 1/1") == ML_E_ARGS);
    CHECK(feed(&m, "mtx 65536 1/1 00") == ML_E_ARGS);
    CHECK(feed(&m, "mtx x 1/1 00") == ML_E_ARGS);

    char big[2 * 128 + 32];
    memset(big, 0, sizeof(big));
    strcpy(big, "mtx 9 1/2 ");
    for(int i = 0; i < 128; i++) strcat(big, "ab");
    CHECK(feed(&m, big) == ML_MORE && m.len == 128);
    strcpy(big, "mtx 9 2/2 ");
    for(int i = 0; i < 127; i++) strcat(big, "cd");
    CHECK(feed(&m, big) == ML_DONE && m.len == 255 && m.buf[254] == 0xCD);
    strcpy(big, "mtx 9 1/2 ");
    for(int i = 0; i < 128; i++) strcat(big, "ab");
    CHECK(feed(&m, big) == ML_MORE);
    strcpy(big, "mtx 9 2/2 ");
    for(int i = 0; i < 128; i++) strcat(big, "cd");
    CHECK(feed(&m, big) == ML_E_LEN && !m.active);

    ml_lora o = {11, 250000, 5, 0x2B, 16};
    char ob[64], *ov[8];
    snprintf(ob, sizeof(ob), "mesh MC 869.618 sf=8 bw=62.5 cr=8 sync=12 pre=32");
    CHECK(ml_lora_opts(&o, split(ob, ov, 8), ov) == 0);
    CHECK(o.sf == 8 && o.bw_hz == 62500 && o.cr == 8 && o.sync == 0x12 && o.pre == 32);
    const char *bad[] = {"sf=13", "sf=4", "bw=100", "bw=x", "cr=4", "cr=9", "sync=1FF", "sync=", "pre=5", "pre=2000"};
    for(unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        snprintf(ob, sizeof(ob), "mesh LF %s", bad[i]);
        ml_lora q = o;
        CHECK(ml_lora_opts(&q, split(ob, ov, 8), ov) == -1);
    }
    snprintf(ob, sizeof(ob), "mesh LF 906.875");
    ml_lora q = o;
    CHECK(ml_lora_opts(&q, split(ob, ov, 8), ov) == 0 && !memcmp(&q, &o, sizeof(q)));

    const ml_lora lf = {11, 250000, 5, 0x2B, 16}, mc = {7, 62500, 5, 0x12, 32}, ls = {12, 125000, 8, 0x2B, 16};
    CHECK(ml_airtime_ms(&lf, 20) == 396);
    CHECK(ml_airtime_ms(&mc, 50) == 245);
    CHECK(ml_airtime_ms(&ls, 10) > 1000 && ml_airtime_ms(&ls, 10) < 1600);
    CHECK(ml_airtime_ms(&lf, 255) > ml_airtime_ms(&lf, 20));

    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
