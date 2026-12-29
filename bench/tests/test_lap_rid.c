/* lap_rid against made-up frames: what a drone sends over Wi-Fi, laid out here byte by byte from ASTM F3411 and the
   Wi-Fi Aware specification, then cut at every length, damaged at every byte, and random. Every frame lies at the very
   end of its own block, so that a read behind it is caught. Made-up place: 28.54, -81.38. No drone was recorded. */
#include "ls_test.h"
#include "lap_rid.h"
#include "lap_drone.h"
#include "ls_rid.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define AIR 4                               /* address type for "over Wi-Fi", see ls_rid.h */
static const uint8_t DRONE[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

static size_t mac_header(uint8_t *f, uint8_t kind)
{
    memset(f, 0, 24);
    f[0] = (uint8_t)(kind << 4); memset(f + 4, 0xFF, 6); memcpy(f + 10, DRONE, 6); memcpy(f + 16, DRONE, 6);
    return 24;
}
static void put32(uint8_t *p, int32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)((uint32_t)v >> 8 * i); }
/* A pack of a basic ID, a location and a system message (the pilot's place). */
static size_t pack(uint8_t *p, int messages)
{
    memset(p, 0, 3 + 25u * (unsigned)messages);
    p[0] = 0xF2; p[1] = 25; p[2] = (uint8_t)messages;
    for (int i = 0; i < messages; i++) {
        uint8_t *m = p + 3 + 25 * i;
        const int type = (int[]){ 0, 1, 4 }[i % 3];
        m[0] = (uint8_t)(type << 4 | 2);
        if (type == 0) { m[1] = 0x12; memcpy(m + 2, "MADEUP00000000000001", 20); }
        if (type == 1) { m[1] = 0x20; m[2] = 90; m[3] = 40; put32(m + 5, 285400000); put32(m + 9, -813800000); m[17] = 0x98; m[18] = 0x08; }
        if (type == 4) { put32(m + 2, 285410000); put32(m + 6, -813810000); }
    }
    return 3 + 25u * (unsigned)messages;
}
static size_t beacon(uint8_t *f, int messages)
{
    size_t n = mac_header(f, 8);
    memset(f + n, 0, 12); f[n + 8] = 100; n += 12;
    memcpy(f + n, "\x00\x06MADEUP\x01\x01\x8C\x03\x01\x06", 14); n += 14;
    memcpy(f + n, "\xDD\x05\x00\x50\xF2\x01\x00", 7); n += 7;            /* another maker's element first */
    const size_t at = n; f[n] = 0xDD; memcpy(f + n + 2, "\xFA\x0B\xBC\x0D\x2A", 5); n += 7;
    n += messages ? pack(f + n, messages) : 0;
    if (!messages) { uint8_t p[28]; pack(p, 1); memcpy(f + n, p + 3, 25); n += 25; }
    f[at + 1] = (uint8_t)(n - at - 2);
    return n;
}
static size_t aware(uint8_t *f, uint8_t control, int messages)
{
    size_t n = mac_header(f, 13);
    memcpy(f + n, "\x04\x09\x50\x6F\x9A\x13", 6); n += 6;
    memcpy(f + n, "\x01\x02\x00\x07\x07", 5); n += 5;                     /* another attribute first */
    const size_t at = n; f[n] = 3; n += 3;
    memcpy(f + n, "\x88\x69\x19\x9D\x92\x09\x01\x00", 8); n += 8; f[n++] = control;
    if (control & 0x40) { f[n++] = 1; f[n++] = 0; }
    if (control & 4) { f[n++] = 3; memset(f + n, 0xAA, 3); n += 3; }
    if (control & 8) { f[n++] = 2; memset(f + n, 0xBB, 2); n += 2; }
    if (control & 0x10) { const size_t len = n++; f[n++] = 0x2B; n += pack(f + n, messages); f[len] = (uint8_t)(n - len - 1); }
    f[at + 1] = (uint8_t)(n - at - 3); f[at + 2] = (uint8_t)((n - at - 3) >> 8);
    return n;
}
/* The frame at the end of a block of its own. What comes out must lie inside it. */
static bool tight(const uint8_t *f, size_t n, lap_rid_t *r)
{
    uint8_t *own = malloc(n ? n : 1); memcpy(own, f, n);
    const bool yes = lap_rid_frame(own, n, r);
    if (yes) {
        LS_CHECK(r->msg >= own && r->msg + r->len <= own + n);
        LS_CHECK(r->len == 25 || (r->len > 3 && r->len <= 228 && (r->len - 3) % 25 == 0));
        uint8_t ad[LAP_RID_AD];
        LS_EQ_INT((int)lap_rid_ad(r, ad, sizeof ad), r->len + 6);
        (void)ls_rid_advert(r->mac, AIR, -60, ad, r->len + 6u, 1000000);
        r->msg = f + (r->msg - own);
    } else LS_CHECK(!r->msg && !r->len && !r->via);
    free(own);
    return yes;
}

LS_CASE(a_beacon_and_an_aware_frame_give_the_messages)
{
    uint8_t f[512]; lap_rid_t r;
    for (int k = 1; k <= 9; k++) {
        size_t n = beacon(f, k);
        LS_CHECK(tight(f, n, &r)); LS_EQ_INT(r.via, LAP_RID_BEACON); LS_EQ_INT(r.len, 3 + 25 * k); LS_EQ_INT(r.counter, 0x2A);
        LS_CHECK(!memcmp(r.mac, DRONE, 6));
        n = aware(f, 0x10, k);
        LS_CHECK(tight(f, n, &r)); LS_EQ_INT(r.via, LAP_RID_NAN); LS_EQ_INT(r.len, 3 + 25 * k); LS_EQ_INT(r.counter, 0x2B);
    }
    LS_CHECK(tight(f, beacon(f, 0), &r)); LS_EQ_INT(r.len, 25);           /* one message without a pack */
    static const uint8_t WITH[] = { 0x50, 0x14, 0x18, 0x1C, 0x5C };
    for (int i = 0; i < 5; i++) { LS_CHECK(tight(f, aware(f, WITH[i], 3), &r)); LS_EQ_INT(r.len, 78); }
    LS_CHECK(!tight(f, aware(f, 0x00, 3), &r));                           /* the service without its information */
    size_t n = beacon(f, 3);                                              /* an HT control field moves the body */
    memmove(f + 28, f + 24, n - 24); f[1] |= 0x80;
    LS_CHECK(tight(f, n + 4, &r)); LS_EQ_INT(r.len, 78);
}

LS_CASE(the_drone_comes_out_of_the_same_reader_as_over_bluetooth)
{
    uint8_t f[512], ad[LAP_RID_AD]; lap_rid_t r; ls_rid_drone_t d[4];
    ls_rid_clear();
    LS_CHECK(lap_rid_frame(f, beacon(f, 3), &r));
    LS_CHECK(ls_rid_advert(r.mac, AIR, -57, ad, lap_rid_ad(&r, ad, sizeof ad), 5000000));
    LS_EQ_INT((int)ls_rid_snapshot(d, 4, 5000000), 1);
    LS_CHECK(!strcmp(d[0].uas_id, "MADEUP00000000000001")); LS_EQ_INT(d[0].address_type, AIR); LS_EQ_INT(d[0].rssi, -57);
    LS_CHECK(d[0].position_valid && fabs(d[0].lat - 28.54) < 1e-6 && fabs(d[0].lon + 81.38) < 1e-6);
    LS_CHECK(d[0].operator_valid && fabs(d[0].operator_lat - 28.541) < 1e-6);
    LS_CHECK(!lap_rid_ad(&r, ad, r.len + 5u));
    ls_rid_clear();
}

LS_CASE(what_the_evidence_identifies)
{
    LS_EQ_INT(lap_drone_group(LAP_DRONE_RID, false, true), LAP_DRONE_UNKNOWN);
    LS_EQ_INT(lap_drone_group(LAP_DRONE_RID, true, false), LAP_DRONE_IDENTIFIED);
    LS_EQ_INT(lap_drone_group(LAP_DRONE_GEAR, true, false), LAP_DRONE_PROBABLE);
    LS_EQ_INT(lap_drone_group(LAP_DRONE_WIDE24, true, true), LAP_DRONE_UNKNOWN);
    LS_EQ_INT(lap_drone_group(LAP_DRONE_ELRS24, false, false), LAP_DRONE_UNKNOWN);
    LS_EQ_INT(lap_drone_group(LAP_DRONE_ELRS24, false, true), LAP_DRONE_PROBABLE);
    LS_EQ_STR(lap_drone_reason(LAP_DRONE_RID, LAP_DRONE_UNKNOWN, false, false, false), "waiting for a Basic ID");
}

LS_CASE(no_other_frame_is_a_drone)
{
    uint8_t f[512]; lap_rid_t r;
    const size_t n = beacon(f, 3);
    static const uint8_t FIRST[] = { 0x40, 0x50, 0x88, 0x08, 0x81, 0xB4 };  /* probes, data, a wrong version, a control frame */
    for (int i = 0; i < 6; i++) { f[0] = FIRST[i]; LS_CHECK(!tight(f, n, &r)); }
    f[0] = 0x80; f[1] = 0x40; LS_CHECK(!tight(f, n, &r));                   /* protected */
    (void)beacon(f, 3); f[24 + 12 + 14 + 7 + 5] = 0x0C; LS_CHECK(!tight(f, n, &r));     /* the same maker, another type */
    (void)beacon(f, 3); f[24 + 12 + 14 + 7 + 8] = 24; LS_CHECK(!tight(f, n, &r));       /* messages of another size */
    LS_CHECK(!lap_rid_frame(NULL, 100, &r));
    LS_CHECK(!lap_rid_frame(f, n, NULL));
    (void)beacon(f, 3);
    f[n - 25] = 0xF2;  /* nested pack */
    LS_CHECK(!tight(f, n, &r));
    (void)beacon(f, 3);
    f[n - 75 + 1] = 0;  /* no Basic ID type */
    LS_CHECK(!tight(f, n, &r));
}

LS_CASE(cut_damaged_and_random_frames_do_no_harm)
{
    uint8_t whole[512], f[512]; lap_rid_t r;
    for (int kind = 0; kind < 2; kind++) {
        const size_t n = kind ? aware(whole, 0x5C, 3) : beacon(whole, 3);
        for (size_t cut = 0; cut < n; cut++) LS_CHECK_MSG(!tight(whole, cut, &r), "kind %d cut at %u", kind, (unsigned)cut);
        for (size_t at = 0; at < n; at++) for (int v = 0; v < 256; v++) {
            memcpy(f, whole, n); f[at] = (uint8_t)v; (void)tight(f, n, &r);
        }
    }
    srand(7);
    int taken = 0;
    for (int i = 0; i < 200000; i++) {
        const size_t n = (size_t)(rand() % 300);
        for (size_t k = 0; k < n; k++) f[k] = (uint8_t)rand();
        if (n > 40) { f[0] = i & 1 ? 0x80 : 0xD0; f[1] = 0; if (i & 1) memcpy(f + 36, "\xDD\x40\xFA\x0B\xBC\x0D", 6); else memcpy(f + 24, "\x04\x09\x50\x6F\x9A\x13\x03", 7); }
        taken += tight(f, n, &r);
    }
    printf("random frames taken for a message: %d of 200000\n", taken);      /* the maker's bytes are right in half of them */
    LS_CHECK(taken < 20000);
    ls_rid_clear();
}
