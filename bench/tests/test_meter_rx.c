#include "lap_meter.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Synthetic frame bytes after sync, with CRCs computed by polynomial division.
   The decoded link header contains XQZ, type 7 and a zero address. */
static const char *const wire[] = {
    "55a965655a99695955555555555555555556556aaa66a5996a995555555555555966956a5a66",
    "5b271c2e668e59659659659658d593a59d264e6596596596399b132d90",
    "0e443a62000000000107f5ca7a000000258735",
    "10443a620000000001077a00000025073d",
};

static unsigned from_hex(uint8_t *out, const char *hex)
{
    unsigned count = 0;
    for (; *hex; hex += 2) {
        unsigned value;
        assert(sscanf(hex, "%2x", &value) == 1);
        out[count++] = (uint8_t)value;
    }
    return count;
}

static void profiles_and_golden_frames(void)
{
    static const unsigned probe[] = {24, 18, 12, 1};
    static const unsigned wire_length[] = {38, 29, 19, 17};
    static const unsigned sync[] = {0x76960000, 0x543d0000, 0x543d54cd, 0x543d543d};
    static const unsigned rate[] = {32768, 100000, 100000, 100000};
    static const unsigned deviation[] = {50000, 50000, 45000, 45000};
    for (unsigned p = 0; p < LAP_METER_PROFILES; ++p) {
        lap_packet_config_t cfg;
        assert(lap_meter_config(p, 0, &cfg));
        assert(cfg.size == sizeof(cfg) && cfg.version == 1);
        assert(cfg.modulation == LAP_MOD_FSK && cfg.port == LAP_PORT_AUTO && !cfg.crc);
        assert(cfg.preamble >= 8 && cfg.payload_bytes == probe[p]);
        assert(cfg.sync_word == sync[p] && cfg.sync_bits == (p < LAP_METER_CA ? 16 : 32));
        assert(cfg.frequency_hz == (p == LAP_METER_S ? 868300000u : 868950000u));
        assert(cfg.bitrate == rate[p] && cfg.deviation_hz == deviation[p]);
        assert(cfg.bandwidth_hz == (p == LAP_METER_S ? 187200u : 312000u));
        assert(cfg.bitrate + 2 * cfg.deviation_hz <= cfg.bandwidth_hz);
        assert(lap_meter_config(p, 255, &cfg) && cfg.payload_bytes == 255);
        assert(!lap_meter_config(p, 256, &cfg));

        uint8_t data[64] = {0};
        unsigned length = from_hex(data, wire[p]);
        assert(length == wire_length[p]);
        assert(lap_meter_probe(p, data, probe[p] - 1) == 0);
        assert(lap_meter_probe(p, data, probe[p]) == length);
        lap_meter_metadata_t out;
        assert(lap_meter_decode(p, data, length, &out));
        assert(!strcmp(out.maker, "XQZ") && out.type == 7 && out.security == LAP_METER_ENCRYPTED);
        lap_meter_address_t address;
        assert(lap_meter_decode_link(p, data, length, &out, &address));
        assert(!memcmp(address.bytes, "\x3a\x62\0\0\0\0\x01\x07", sizeof(address.bytes)));
        assert(lap_meter_address_suffix(&address) == 0);
        for (unsigned cut = 0; cut < length; ++cut) {
            assert(!lap_meter_decode(p, data, cut, &out));
            assert(!out.maker[0] && !out.type && out.security == LAP_METER_SECURITY_UNKNOWN);
        }
        assert(!lap_meter_decode(p, data, length + 1, &out));
        data[length - 2] ^= 0x80;
        assert(!lap_meter_decode_link(p, data, length, &out, &address));
        assert(!memcmp(address.bytes, (uint8_t[8]){0}, sizeof(address.bytes)));
        if (p == LAP_METER_S || p == LAP_METER_T) {
            data[2] = 0; /* invalid Manchester pair or non-alphabet 3-of-6 symbol */
            assert(lap_meter_probe(p, data, probe[p]) == 0);
        } else if (p == LAP_METER_CA) {
            data[10] ^= 1;
            assert(lap_meter_probe(p, data, probe[p]) == 0);
        }
    }
    assert(!lap_meter_config(LAP_METER_PROFILES, 0, NULL));
    assert(!lap_meter_config(LAP_METER_S, 0, NULL));
    assert(!strcmp(lap_meter_type(7), "Water") && !strcmp(lap_meter_type(255), "Unknown"));
    uint8_t inverted[64];
    unsigned length = from_hex(inverted, wire[LAP_METER_S]);
    for (unsigned i = 0; i < length; ++i)
        inverted[i] ^= 0xff;
    lap_meter_metadata_t out;
    assert(lap_meter_probe(LAP_METER_S, inverted, 24) == length);
    assert(lap_meter_decode(LAP_METER_S, inverted, length, &out));
    assert(!strcmp(out.maker, "XQZ") && out.security == LAP_METER_ENCRYPTED);
    puts("PASS profiles_and_golden_frames");
}

static void security_flags(void)
{
    static const struct {
        const char *hex;
        lap_meter_security_t security;
    } cases[] = {
        {"0e443a62000000000107f5ca7a00000000515f", LAP_METER_CLEAR},
        {"16443a62000000000107eaa8720000000000000000000000070580", LAP_METER_ENCRYPTED},
        {"10443a6200000000010773c28d000000000020f931", LAP_METER_ENCRYPTED},
        {"17443a62000000000107d13b8d00000000000000007a000000006320", LAP_METER_CLEAR},
        {"0b443a620000000001072015ff00f0d1", LAP_METER_SECURITY_UNKNOWN},
        {"0b443a6200000000010720157a00e213", LAP_METER_SECURITY_UNKNOWN},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        uint8_t data[64];
        lap_meter_metadata_t out;
        unsigned length = from_hex(data, cases[i].hex);
        assert(lap_meter_decode(LAP_METER_CA, data, length, &out));
        assert(out.security == cases[i].security);
    }
    assert(lap_meter_probe(LAP_METER_CA, NULL, 12) == 0);
    assert(!lap_meter_decode(LAP_METER_CA, NULL, 0, NULL));
    puts("PASS security_flags");
}

/* Independent long-division CRC, fed by appending a zero byte twice. */
static void add_crc(uint8_t *data, unsigned count)
{
    unsigned remainder = 0;
    for (unsigned i = 0; i < count + 2; ++i) {
        remainder = (remainder << 8) | (i < count ? data[i] : 0);
        for (int bit = 7; bit >= 0; --bit)
            if (remainder & (0x10000u << bit))
                remainder ^= 0x13d65u << bit;
    }
    remainder ^= 0xffff;
    data[count] = (uint8_t)(remainder >> 8);
    data[count + 1] = (uint8_t)remainder;
}

static void multiblock_and_limits(void)
{
    lap_meter_metadata_t out;
    uint8_t frame[260] = {0};
    from_hex(frame, "22443a6200000000010700008d00000000000000");
    frame[21] = 0x72; /* Long transport config MSB falls after the next CRC. */
    frame[35] = 5;
    add_crc(frame, 10);
    add_crc(frame + 12, 16);
    add_crc(frame + 30, 9);
    assert(lap_meter_probe(LAP_METER_CA, frame, 12) == 41);
    assert(lap_meter_decode(LAP_METER_CA, frame, 41, &out));
    assert(out.security == LAP_METER_ENCRYPTED);
    frame[26] ^= 1;
    assert(!lap_meter_decode(LAP_METER_CA, frame, 41, &out));
    frame[26] ^= 1;
    frame[40] ^= 1;
    assert(!lap_meter_decode(LAP_METER_CA, frame, 41, &out));

    memset(frame, 0, sizeof(frame));
    from_hex(frame, "fd443a620000000001077a00000000");
    add_crc(frame, 126);
    add_crc(frame + 128, 124);
    assert(lap_meter_probe(LAP_METER_CB, frame, 1) == 254);
    assert(lap_meter_decode(LAP_METER_CB, frame, 254, &out));
    assert(out.security == LAP_METER_CLEAR);
    frame[127] ^= 0x80;
    assert(!lap_meter_decode(LAP_METER_CB, frame, 254, &out));
    frame[127] ^= 0x80;
    frame[128] ^= 0x80;
    assert(!lap_meter_decode(LAP_METER_CB, frame, 254, &out));
    frame[0] = 128;
    assert(!lap_meter_probe(LAP_METER_CB, frame, 1));
    frame[0] = 129;
    assert(!lap_meter_probe(LAP_METER_CB, frame, 1));
    frame[0] = 255;
    assert(lap_meter_probe(LAP_METER_CB, frame, 1) == 256);
    frame[2] = 0;
    frame[3] = 0;
    frame[0] = 16;
    add_crc(frame, 15);
    assert(!lap_meter_decode(LAP_METER_CB, frame, 17, &out));
    from_hex(frame, "09443a62000000000107");
    add_crc(frame, 10);
    assert(lap_meter_decode(LAP_METER_CA, frame, 12, &out));
    assert(out.security == LAP_METER_SECURITY_UNKNOWN);
    puts("PASS multiblock_and_limits");
}

static void address_suffix(void)
{
    uint8_t frame[32];
    unsigned bytes = from_hex(frame, wire[LAP_METER_CA]);
    const lap_meter_address_t expected = {{0x3a, 0x62, 0x07, 0x40, 0x11, 0x23, 1, 7}};
    memcpy(frame + 2, expected.bytes, sizeof(expected.bytes));
    add_crc(frame, 10);
    lap_meter_metadata_t out;
    lap_meter_address_t address;
    assert(lap_meter_decode_link(LAP_METER_CA, frame, bytes, &out, &address));
    assert(!memcmp(address.bytes, expected.bytes, sizeof(address.bytes)));
    assert(lap_meter_address_suffix(&address) == 7);
    address.bytes[5] = 0xef;
    assert(lap_meter_address_suffix(&address) == -1);
    assert(lap_meter_address_suffix(NULL) == -1);
    puts("PASS address_suffix");
}

int main(void)
{
    profiles_and_golden_frames();
    security_flags();
    multiblock_and_limits();
    address_suffix();
    return 0;
}
