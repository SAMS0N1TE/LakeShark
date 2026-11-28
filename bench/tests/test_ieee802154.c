/* LS_TEST_SOURCES: ls_ieee802154.h, ls_154_pcap.h */
#include "ls_ieee802154.h"
#include "ls_154_pcap.h"
#include "ls_test.h"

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

LS_CASE(pcap_contains_exact_psdu_and_microseconds)
{
    const uint8_t psdu[] = {2,0,42,0x12,0x34};
    const uint8_t expected[] = {
        0xd4,0xc3,0xb2,0xa1,2,0,4,0,0,0,0,0,0,0,0,0,127,0,0,0,195,0,0,0,
        2,0,0,0,0x40,0xe2,1,0,5,0,0,0,5,0,0,0,2,0,42,0x12,0x34
    };
    FILE *file = ls_test_tmpfile();
    LS_CHECK(file != NULL);
    if (!file) return;
    LS_CHECK(ls_154_pcap_header(file));
    LS_CHECK(ls_154_pcap_append(file, 2123456, psdu, sizeof psdu));
    LS_CHECK(!ls_154_pcap_append(file, 0, psdu, 128));
    rewind(file);
    uint8_t actual[sizeof expected];
    LS_CHECK(fread(actual, 1, sizeof actual, file) == sizeof actual);
    LS_CHECK(!memcmp(expected, actual, sizeof actual) && fgetc(file) == EOF);
    fclose(file);
}
