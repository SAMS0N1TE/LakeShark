/* The W16's packet lines (radio/w16_lora.h): whole packets only, in any cut. */
#include <stdio.h>
#include "ls_test.h"
#include "w16_lora.h"

static int packets;
static w16_lora_pkt_t got;
static void whole(const w16_lora_pkt_t *p, void *ctx) { (void)ctx; packets++; got = *p; }
static void say(w16_lora_text_t *t, const char *s, size_t step)
{
    for (size_t n = strlen(s); n; ) { const size_t k = n < step ? n : step; w16_lora_feed(t, (const uint8_t *)s, k, whole, NULL); s += k; n -= k; }
}
static int part(char *o, size_t n, unsigned seq, unsigned k, const uint8_t *b, unsigned len)
{
    int at = snprintf(o, n, "MD %u %u ", seq, k);
    for (unsigned i = 0; i < len; i++) at += snprintf(o + at, n - (size_t)at, "%02x", b[i]);
    return at + snprintf(o + at, n - (size_t)at, "\r\n");
}

LS_CASE(a_packet_is_whole_once_its_parts_and_crc_agree)
{
    static w16_lora_text_t t;
    static uint8_t b[255];
    static char s[1200];
    for (int i = 0; i < 255; i++) b[i] = (uint8_t)(i * 7 + 3);
    LS_EQ_UINT(0x29B1u, w16_lora_crc((const uint8_t *)"123456789", 9));
    const unsigned lens[] = { 1, 95, 96, 97, 255 };
    for (unsigned j = 0; j < 5; j++) for (size_t step = 1; step < 240; step += 17) {
        const unsigned n = lens[j];
        int at = snprintf(s, sizeof(s), "w16> OK mesh MeshCore 910.525000 sf7 bw62 cr5 sync=12 pre=32\r\nMR 65535 MC 910525000 -101.5 -7.2 %u %04x 991234\r\n", n, w16_lora_crc(b, n));
        for (unsigned k = 0; k * 96 < n; k++) at += part(s + at, sizeof(s) - (size_t)at, 65535, k + 1, b + k * 96, n - k * 96 < 96 ? n - k * 96 : 96);
        packets = 0;
        memset(&t, 0, sizeof(t));
        say(&t, s, step);
        LS_CHECK(t.on_air);
        LS_EQ_INT(1, packets);
        LS_EQ_INT((int)n, got.len);
        LS_CHECK(!memcmp(got.data, b, n));
        LS_CHECK(got.rssi < -101.4f && got.rssi > -101.6f && got.snr < -7.1f && got.snr > -7.3f);
    }
}

LS_CASE(a_lost_part_a_wrong_crc_or_an_odd_length_is_no_packet)
{
    static w16_lora_text_t t;
    static uint8_t b[200];
    static char s[1200];
    packets = 0;
    int at = snprintf(s, sizeof(s), "MR 1 MC 910525000 -90.0 5.0 200 %04x 1\r\n", w16_lora_crc(b, 200));
    at += part(s + at, sizeof(s) - (size_t)at, 1, 2, b + 96, 96);           /* part 1 never came */
    at += part(s + at, sizeof(s) - (size_t)at, 1, 3, b + 192, 8);
    at += snprintf(s + at, sizeof(s) - (size_t)at, "MR 2 MC 910525000 -90.0 5.0 4 0000 1\r\n");
    at += part(s + at, sizeof(s) - (size_t)at, 2, 1, b, 4);
    at += snprintf(s + at, sizeof(s) - (size_t)at, "MR 3 MC 910525000 -90.0 5.0 900 0000 1\r\n");
    at += part(s + at, sizeof(s) - (size_t)at, 3, 1, b, 96);
    at += snprintf(s + at, sizeof(s) - (size_t)at, "MR 4 MC 910525000 -90.0 5.0 4 %04x 1\r\nMD 4 1 0000\r\nMR\r\nMD\r\n", w16_lora_crc(b, 4));
    say(&t, s, 64);
    LS_EQ_INT(0, packets);
}
