/* LS_TEST_SOURCES: ls_ieee802154.h, ls_154_pcap.h */
#include "ls_ieee802154.h"
#include "ls_154_pcap.h"
#include "ls_test.h"
#include <string.h>

LS_CASE(compressed_data_with_zigbee_nwk)
{
    uint8_t p[] = {0x71,0x98,42, 0xcd,0xab, 0x34,0x12, 0x78,0x56,
                   0x09,0x02, 0xef,0xbe, 0xfe,0xca, 30,11, 0,0};
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(p, sizeof p, &h));
    LS_CHECK(h.type == 1 && h.pending && h.ack_request && !h.security && h.pan_compression);
    LS_CHECK(h.has_seq && h.seq == 42 && h.dst.has_pan && h.src.has_pan);
    LS_CHECK(h.dst.pan == 0xabcd && h.src.pan == h.dst.pan);
    LS_CHECK(h.dst.addr == 0x1234 && h.src.addr == 0x5678);
    LS_CHECK(h.has_nwk && h.nwk_type == 1 && h.nwk_dst == 0xbeef && h.nwk_src == 0xcafe);
    LS_CHECK(h.radius == 30 && h.nwk_seq == 11);
    LS_CHECK(ls_154_parse(p, sizeof p - 1, &h) && !h.has_nwk);
    p[0] |= 8;
    LS_CHECK(ls_154_parse(p, sizeof p, &h) && h.security && !h.has_nwk);
    p[0] &= ~8;
    p[9] = 0x7e; /* 6LoWPAN dispatch */
    LS_CHECK(ls_154_parse(p, sizeof p, &h) && !h.has_nwk);
    for (size_t n = 0; n < 11; n++) LS_CHECK(!ls_154_parse(p, n, &h));
}

LS_CASE(separate_pans_and_extended_source)
{
    const uint8_t p[] = {3,0xc8,7, 1,2, 3,4, 5,6, 1,2,3,4,5,6,7,8, 0,0};
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(p, sizeof p, &h));
    LS_CHECK(h.type == 3 && !h.pan_compression && h.dst.pan == 0x0201 && h.src.pan == 0x0605);
    LS_CHECK(h.dst.addr_len == 2 && h.src.addr_len == 8 && h.src.addr == UINT64_C(0x0807060504030201));
}

LS_CASE(enhanced_beacon_addressing)
{
    uint8_t p[22] = {0x40,0xed}; /* v2, no sequence, both extended, no PANs */
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(p, 20, &h) && h.type == 0 && !h.has_seq && !h.src.has_pan && !h.dst.has_pan);
    p[0] = 0;
    LS_CHECK(ls_154_parse(p, 22, &h) && !h.src.has_pan && h.dst.has_pan);
    p[0] = 0x40;
    p[1] = 0x21; /* no addresses, destination PAN only */
    LS_CHECK(ls_154_parse(p, 6, &h) && h.dst.has_pan && !h.dst.addr_len && !h.src.has_pan);
    p[1] = 0x25; /* reserved address mode */
    LS_CHECK(!ls_154_parse(p, sizeof p, &h));
}

LS_CASE(ack_and_received_fcs)
{
    uint8_t ack[] = {2,0,0, 0xb8,0xb5};
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(ack, sizeof ack, &h) && h.type == 2 && h.has_seq && !h.src.addr_len);
    /* CRC-16/KERMIT check value for the ASCII test string. */
    uint8_t p[] = {'1','2','3','4','5','6','7','8','9',0x89,0x21};
    LS_CHECK(ls_154_fcs_ok(p, sizeof p));
    p[3] ^= 1;
    LS_CHECK(!ls_154_fcs_ok(p, sizeof p));
    LS_CHECK(!ls_154_parse(NULL, 5, &h) && !ls_154_parse(p, 128, &h));
}

LS_CASE(full_length_and_source_only_pan)
{
    uint8_t p[127] = {1,0xa0,12, 0xff,0xff, 0xff,0xff};
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(p, sizeof p, &h));
    LS_CHECK(!h.dst.has_pan && !h.dst.addr_len && h.src.has_pan && h.src.pan == 0xffff);
    LS_CHECK(h.src.addr_len == 2 && h.src.addr == 0xffff);
    p[0] |= 0x40;
    LS_CHECK(ls_154_parse(p, sizeof p, &h) && !h.src.has_pan && h.src.addr == 0xffff);
}

LS_CASE(pcap_carries_channel_level_and_the_exact_psdu)
{
    const uint8_t psdu[] = {2,0,42,0x12,0x34};
    const uint8_t expected[] = {
        0xd4,0xc3,0xb2,0xa1,2,0,4,0,0,0,0,0,0,0,0,0,0,1,0,0,0x1b,1,0,0,
        /* heard at -71.5 dBm (0xc28f0000) on channel 20 */
        2,0,0,0,0x40,0xe2,1,0,41,0,0,0,41,0,0,0,
        0,0,36,0, 0,0,1,0,1,0,0,0, 3,0,3,0,20,0,0,0, 1,0,4,0,0,0,0x8f,0xc2, 10,0,1,0,88,0,0,0,
        2,0,42,0x12,0x34,
        /* one whose level the chip no longer had */
        3,0,0,0,0,0,0,0,25,0,0,0,25,0,0,0,
        0,0,20,0, 0,0,1,0,1,0,0,0, 3,0,3,0,11,0,0,0,
        2,0,42,0x12,0x34
    };
    FILE *file = ls_test_tmpfile();
    LS_CHECK(file != NULL);
    if (!file) return;
    LS_CHECK(ls_154_pcap_header(file));
    LS_CHECK(ls_154_pcap_append(file, 2123456, psdu, sizeof psdu, 20, -143, 88));
    LS_CHECK(ls_154_pcap_append(file, 3000000, psdu, sizeof psdu, 11, 0, 0));
    LS_CHECK(!ls_154_pcap_append(file, 0, psdu, 128, 11, 0, 0));
    rewind(file);
    uint8_t actual[sizeof expected];
    LS_CHECK(fread(actual, 1, sizeof actual, file) == sizeof actual);
    LS_CHECK(!memcmp(expected, actual, sizeof actual) && fgetc(file) == EOF);
    fclose(file);
}

/* ---- what a frame says beyond its addresses ---- */

LS_CASE(nwk_security_header_names_the_sender_and_its_counter)
{
    /* PAN 1a62, 1234 -> 0000 relayed by 5678; the NWK header carries the
       writer's IEEE address and a one-hop source route. */
    uint8_t p[] = {0x61,0x88,1, 0x62,0x1a, 0,0, 0x78,0x56,
                   0x08,0x16, 0,0, 0x34,0x12, 30,9, 1,2,3,4,5,6,7,8, 1,0, 0xbb,0xaa,
                   0x28, 0x10,0x20,0,0, 0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11, 3,
                   0xde,0xad,0xbe,0xef,0,0, 0,0};
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(p, sizeof p, &h));
    LS_CHECK(h.kind == LS_154_ZIGBEE && h.has_nwk && !h.security && h.nwk_security);
    LS_CHECK(h.nwk_src == 0x1234 && h.src.addr == 0x5678);
    LS_CHECK(h.has_nwk_src_ext && !h.has_nwk_dst_ext && h.nwk_src_ext == UINT64_C(0x0807060504030201));
    LS_CHECK(h.has_aux && h.aux_key_id == 1 && h.aux_counter == 0x2010 && h.aux_key_seq == 3);
    LS_CHECK(h.has_aux_src && h.aux_src == UINT64_C(0x1122334455667788));
    /* cut anywhere, it stops where the bytes do */
    for (size_t n = 11; n < 44; n++) LS_CHECK(ls_154_parse(p, n, &h) && !h.has_aux);
    p[25] = 200;    /* a route longer than the frame */
    LS_CHECK(ls_154_parse(p, sizeof p, &h) && h.has_nwk && !h.has_aux);
}

LS_CASE(zigbee_and_thread_beacons)
{
    uint8_t z[] = {0,0x80,5, 0x62,0x1a, 0,0, 0xff,0xcf, 0,0,
                   0, 0x22, 0x84, 1,2,3,4,5,6,7,8, 0xff,0xff,0xff, 7, 0,0};
    ls_154_header_t h;
    LS_CHECK(ls_154_parse(z, sizeof z, &h) && h.has_beacon && h.kind == LS_154_ZIGBEE);
    LS_CHECK(h.permit_join && h.pan_coordinator && h.stack_profile == 2 && h.nwk_version == 2);
    LS_CHECK(h.router_room && h.end_device_room && h.depth == 0 && h.update_id == 7);
    LS_CHECK(h.has_epid && h.epid == UINT64_C(0x0807060504030201));
    z[8] = 0x4f;
    LS_CHECK(ls_154_parse(z, sizeof z, &h) && !h.permit_join);
    z[10] = 0x77;   /* seven short and seven long pending addresses it does not have */
    LS_CHECK(ls_154_parse(z, sizeof z, &h) && !h.has_beacon && !h.has_epid);

    uint8_t t[] = {0,0x80,5, 0x34,0x12, 0,0x10, 0xff,0x0f, 0,0,
                   3, 0x20, 'H','o','m','e',1,0,0,0,0,0,0,0,0,0,0,0, 0xde,0xad,0,0xbe,0xef,0,0xca,0xfe, 0,0};
    LS_CHECK(ls_154_parse(t, sizeof t, &h) && h.kind == LS_154_THREAD && !strcmp(h.name, "Home?"));
    LS_CHECK(h.epid == UINT64_C(0xdead00beef00cafe) && !h.permit_join);
    t[12] |= 1;     /* Thread says in its own flags that devices may join */
    LS_CHECK(ls_154_parse(t, sizeof t, &h) && h.permit_join);
}

LS_CASE(mac_commands_green_power_and_6lowpan)
{
    ls_154_header_t h;
    uint8_t poll[] = {0x63,0x88,9, 0x62,0x1a, 0,0, 0x34,0x12, 4, 0,0};
    LS_CHECK(ls_154_parse(poll, sizeof poll, &h) && h.has_cmd && h.cmd == LS_154_CMD_DATA_REQ);
    poll[0] |= 8;
    LS_CHECK(ls_154_parse(poll, sizeof poll, &h) && !h.has_cmd);
    const uint8_t rsp[] = {0x63,0xcc,9, 0x62,0x1a, 1,2,3,4,5,6,7,8, 9,9,9,9,9,9,9,9, 2, 0x34,0x12, 0, 0,0};
    LS_CHECK(ls_154_parse(rsp, sizeof rsp, &h) && h.cmd == LS_154_CMD_ASSOC_RSP);
    LS_CHECK(h.assoc_addr == 0x1234 && h.assoc_status == 0);
    LS_CHECK(ls_154_parse(rsp, sizeof rsp - 2, &h) && h.assoc_status == 0xff);

    uint8_t gp[] = {1,8,5, 0xff,0xff,0xff,0xff, 0x8c,0x30, 0x78,0x56,0x34,0x12, 1,2,3, 0,0};
    LS_CHECK(ls_154_parse(gp, sizeof gp, &h) && h.kind == LS_154_GREEN_POWER && h.gp_src == 0x12345678);
    gp[3] = 0x62;
    LS_CHECK(ls_154_parse(gp, sizeof gp, &h) && h.kind == LS_154_PLAIN);

    uint8_t mle[] = {0x41,0xd8,5, 0x34,0x12, 0xff,0xff, 1,2,3,4,5,6,7,8,
                     0x7f,0x3b,2,0xf0,0x4d,0x4c,0x4d,0x4c,0x11,0x22, 0,0};
    LS_CHECK(ls_154_parse(mle, sizeof mle, &h) && h.kind == LS_154_THREAD);
    mle[19] = 0;
    LS_CHECK(ls_154_parse(mle, sizeof mle, &h) && h.kind == LS_154_6LOWPAN);
}

/* ---- a FIFO that holds more than one frame ---- */

static size_t seal(uint8_t *p, size_t len)      /* the CRC the parser checks, bit by bit */
{
    uint16_t crc = 0;
    for (size_t i = 0; i < len; i++)
        for (int j = 0; j < 8; j++) {
            const unsigned bit = ((crc ^ (p[i] >> j)) & 1);
            crc = (uint16_t)((crc >> 1) ^ (bit ? 0x8408 : 0));
        }
    p[len] = (uint8_t)crc;
    p[len + 1] = (uint8_t)(crc >> 8);
    return len + 2;
}

static size_t data_frame(uint8_t *p, size_t body, uint8_t seq)
{
    const uint8_t head[9] = {0x61,0x88,seq, 0x62,0x1a, 0,0, 0x34,0x12};
    memcpy(p, head, 9);
    for (size_t i = 0; i < body; i++) p[9 + i] = (uint8_t)(0x55 + i * 7 + seq);
    return seal(p, 9 + body);
}

LS_CASE(fifo_with_a_frame_and_its_ack_gives_both)
{
    uint8_t b[256], len[8];
    size_t at, rest;
    for (size_t body = 0; body <= 116; body++) {
        const size_t n = data_frame(b, body, 9);
        b[n] = 2; b[n + 1] = 0; b[n + 2] = 9;
        LS_EQ_INT((int)seal(b + n, 3), 5);
        LS_EQ_INT((int)ls_154_split(b, n + 5, 5, len, 8, &at, &rest), 2);
        LS_CHECK(len[0] == n && len[1] == 5 && !at && !rest);
        LS_EQ_INT((int)ls_154_split(b, n, n, len, 8, &at, &rest), 1);
        LS_CHECK(len[0] == n && !at && !rest);
    }
}

LS_CASE(fifo_keeps_the_start_of_a_frame_still_arriving)
{
    uint8_t b[256], len[8];
    size_t at, rest;
    const size_t a = data_frame(b, 30, 1), c = data_frame(b + a, 40, 2);
    for (size_t part = 1; part < c; part++) {
        LS_EQ_INT((int)ls_154_split(b, a + part, a, len, 8, &at, &rest), 1);
        LS_CHECK(len[0] == a && !at && rest == part);
    }
    /* three in a row, the newest last */
    const size_t d = data_frame(b + a + c, 12, 3);
    LS_EQ_INT((int)ls_154_split(b, a + c + d, d, len, 8, &at, &rest), 3);
    LS_CHECK(len[0] == a && len[1] == c && len[2] == d && !at && !rest);
}

LS_CASE(fifo_damage_costs_only_the_damaged_frame)
{
    uint8_t b[256], len[8];
    size_t at, rest;
    const size_t a = data_frame(b, 30, 1), c = data_frame(b + a, 40, 2);
    b[4] ^= 0x10;
    LS_EQ_INT((int)ls_154_split(b, a + c, c, len, 8, &at, &rest), 1);
    LS_CHECK(at == a && len[0] == c && !rest);
    b[a + 4] ^= 0x10;
    LS_EQ_INT((int)ls_154_split(b, a + c, c, len, 8, &at, &rest), 0);
    /* alone, a damaged frame is still handed over, to be counted as such */
    LS_EQ_INT((int)ls_154_split(b, a, a, len, 8, &at, &rest), 1);
    LS_CHECK(!ls_154_fcs_ok(b, len[0]));
    LS_EQ_INT((int)ls_154_split(b, 3, 5, len, 8, &at, &rest), 0);
    LS_EQ_INT((int)ls_154_split(b, 200, 128, len, 8, &at, &rest), 0);
}

LS_CASE(fifo_with_a_damaged_frame_behind_a_good_one)
{
    uint8_t b[256], len[8];
    size_t at, rest;
    const size_t a = data_frame(b, 30, 1), c = data_frame(b + a, 40, 2), d = data_frame(b + a + c, 12, 3);
    b[a + 20] ^= 4;
    /* whole, so not one still arriving: handed over for its FCS to be counted */
    LS_EQ_INT((int)ls_154_split(b, a + c, c, len, 8, &at, &rest), 2);
    LS_CHECK(len[0] == a && len[1] == c && !at && !rest);
    LS_EQ_INT((int)ls_154_split(b, a + c + 9, c, len, 8, &at, &rest), 2);
    LS_CHECK(len[0] == a && len[1] == c && !at && rest == 9);
    LS_EQ_INT((int)ls_154_split(b, a + c + d, d, len, 8, &at, &rest), 3);
    LS_CHECK(len[0] == a && len[1] == c && len[2] == d && !at && !rest);
}

LS_CASE(fifo_with_two_frames_of_the_longest_size)
{
    uint8_t b[256], len[8];
    size_t at, rest;
    LS_EQ_INT((int)data_frame(b, 116, 1), 127);
    LS_EQ_INT((int)data_frame(b + 127, 116, 2), 127);
    b[254] = 0x61; b[255] = 0x88;
    LS_EQ_INT((int)ls_154_split(b, 254, 127, len, 8, &at, &rest), 2);
    LS_CHECK(len[0] == 127 && len[1] == 127 && !at && !rest);
    LS_EQ_INT((int)ls_154_split(b, 256, 127, len, 8, &at, &rest), 2);
    LS_CHECK(len[0] == 127 && len[1] == 127 && !at && rest == 2);
}

/* Whatever the bytes and the length said: every part lies inside, none is empty. */
LS_CASE(fifo_with_anything_in_it_stays_in_bounds)
{
    uint8_t b[256], len[8];
    uint32_t r = 1;
    for (int k = 0; k < 20000; k++) {
        size_t at, rest, sum = 0;
        for (size_t i = 0; i < sizeof b; i++) { r = r * 1103515245u + 12345u; b[i] = (uint8_t)(r >> 16); }
        if (k & 1) (void)data_frame(b, (r >> 8) % 117, 1);
        const size_t n = (r >> 5) % 257, newest = (r >> 14) % 140;
        const unsigned c = ls_154_split(b, n, newest, len, 1 + k % 8, &at, &rest);
        LS_CHECK(c <= 1u + k % 8);
        for (unsigned i = 0; i < c; i++) { LS_CHECK(len[i] >= 2 && len[i] <= 127); sum += len[i]; }
        LS_CHECK(!c || at + sum + rest == n);
    }
}

/* A queued frame followed by a stop. The writer must commit a complete
   record before it waits again, even when the queue never goes idle. */
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <unistd.h>
typedef struct {
    unsigned generation;
    uint64_t wall_us;
    struct { uint8_t psdu[4], length, channel, lqi_quarter_db; int rssi_half_dbm; } frame;
} zb_record_t;
static atomic_uint zb_failed, zb_recording;
static int step, syncs, removes, closes, fail_sync;
static long committed;
static jmp_buf done;
static FILE *stream;
static FILE *attach(int fd) { (void)fd; return stream = ls_test_tmpfile(); }
static int sync_frame(int fd) {
    (void)fd;
    syncs++;
    committed = ftell(stream);
    return fail_sync ? -1 : 0;
}
static int close_file(FILE *f) { closes++; return fclose(f); }
static int receive_record(zb_record_t *r) {
    if (++step == 1) {
        *r = (zb_record_t){.generation=1, .frame={.length=4, .channel=15}};
        return 1;
    }
    if (step == 2) return 0;
    longjmp(done, 1);
}
#define LS_SDCARD_MOUNT "/test"
#define pdTRUE 1
#define xQueueReceive(q,r,t) receive_record(r)
#define uxQueueMessagesWaiting(q) 0
#define ESP_LOGI(...)
#define open(...) 7
#define fdopen(fd,mode) attach(fd)
#define close(fd) ((void)0)
#define fclose(f) close_file(f)
#define fsync(fd) sync_frame(fd)
#define unlink(path) ((void)++removes)
#include "lr2021_zb_writer.inc"
#undef open
#undef close
#undef fdopen
#undef fclose
#undef fsync
#undef unlink

LS_CASE(pcap_first_frame_committed_or_removed)
{
    for (fail_sync = 0; fail_sync < 2; fail_sync++) {
        committed = step = closes = removes = syncs = 0;
        atomic_store(&zb_failed, 0);
        if (!setjmp(done)) zb_writer(NULL);
        LS_EQ_INT(1, syncs);
        LS_EQ_INT(24 + 16 + 20 + 4, committed);
        LS_EQ_INT(1, closes);
        LS_EQ_INT(fail_sync, removes);
        LS_EQ_INT(fail_sync, atomic_load(&zb_failed));
    }
}
