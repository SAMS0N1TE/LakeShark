#include "lap_meter.h"

/* Nominal meter-to-reader profiles. Sync words are left-aligned for both
   radio drivers. The requested filter is a rung on the SX1262 ladder and
   leaves room for deviation on top of the symbol rate. */
static const struct {
    uint32_t hz, bitrate, deviation, bandwidth, sync;
    uint8_t sync_bits, chips_per_byte;
} profiles[LAP_METER_PROFILES] = {
    [LAP_METER_S]  = {868300000,  32768, 50000, 187200, 0x76960000, 16, 16},
    [LAP_METER_T]  = {868950000, 100000, 50000, 312000, 0x543d0000, 16, 12},
    [LAP_METER_CA] = {868950000, 100000, 45000, 312000, 0x543d54cd, 32,  8},
    [LAP_METER_CB] = {868950000, 100000, 45000, 312000, 0x543d543d, 32,  8},
};

static bool valid_profile(lap_meter_profile_t profile)
{
    return (unsigned)profile < LAP_METER_PROFILES;
}

static unsigned wire_bytes(lap_meter_profile_t profile, unsigned decoded_bytes)
{
    return (decoded_bytes * profiles[profile].chips_per_byte + 7) / 8;
}

bool lap_meter_config(lap_meter_profile_t profile, unsigned bytes, lap_packet_config_t *out)
{
    if (!valid_profile(profile) || !out || bytes > LAP_PACKET_MAX)
        return false;
    if (!bytes)
        bytes = profile == LAP_METER_CB ? 1 : wire_bytes(profile, 12);
    *out = (lap_packet_config_t){
        .size = sizeof(*out), .version = 1, .modulation = LAP_MOD_FSK,
        .frequency_hz = profiles[profile].hz, .bitrate = profiles[profile].bitrate,
        .deviation_hz = profiles[profile].deviation, .bandwidth_hz = profiles[profile].bandwidth,
        .sync_word = profiles[profile].sync, .sync_bits = profiles[profile].sync_bits,
        .payload_bytes = (uint8_t)bytes, .preamble = 32, .port = LAP_PORT_AUTO,
    };
    return true;
}

typedef struct {
    lap_meter_profile_t profile;
    const uint8_t *data;
    size_t bytes;
    bool inverted;
} frame_t;

static int nibble(unsigned symbol)
{
    static const uint8_t alphabet[] = {
        0x16, 0x0d, 0x0e, 0x0b, 0x1c, 0x19, 0x1a, 0x13,
        0x2c, 0x25, 0x26, 0x23, 0x34, 0x31, 0x32, 0x29,
    };
    for (int i = 0; i < 16; ++i)
        if (symbol == alphabet[i])
            return i;
    return -1;
}

static int octet(frame_t frame, unsigned index)
{
    if (frame.bytes < wire_bytes(frame.profile, index + 1))
        return -1;
    if (frame.profile == LAP_METER_S) {
        unsigned chips = (unsigned)frame.data[index * 2] << 8 | frame.data[index * 2 + 1];
        unsigned data = 0;
        for (int shift = 14; shift >= 0; shift -= 2) {
            unsigned pair = (chips >> shift) & 3;
            if (pair == 0 || pair == 3)
                return -1;
            data = data * 2 + (pair == 2);
        }
        return frame.inverted ? data ^ 0xff : data;
    }
    if (frame.profile == LAP_METER_T) {
        unsigned start = index * 3 / 2;
        unsigned pair = (unsigned)frame.data[start] << 8 | frame.data[start + 1];
        unsigned chips = (index & 1) ? pair & 0xfff : pair >> 4;
        int hi = nibble(chips >> 6), lo = nibble(chips & 63);
        return hi < 0 || lo < 0 ? -1 : (hi << 4) | lo;
    }
    return frame.data[index];
}

static bool crc_block(frame_t frame, unsigned start, unsigned count)
{
    uint16_t crc = 0;
    for (unsigned i = start; i < start + count; ++i) {
        int value = octet(frame, i);
        if (value < 0)
            return false;
        crc ^= (uint16_t)value << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x3d65 : 0));
    }
    crc ^= 0xffff;
    return octet(frame, start + count) == (crc >> 8) &&
           octet(frame, start + count + 1) == (crc & 0xff);
}

static unsigned frame_length(frame_t frame)
{
    int length = octet(frame, 0);
    if (frame.profile == LAP_METER_CB) {
        /* L includes both the first CRC and, for long frames, the last CRC. */
        if (length < 11 || (length > 127 && length < 130))
            return 0;
        return (unsigned)length + 1;
    }
    /* L excludes itself and CRCs. The first data block is 10 bytes,
       subsequent blocks carry up to 16 bytes each. */
    if (length < 9)
        return 0;
    return (unsigned)length + 1 + 2 * (1 + ((unsigned)length - 9 + 15) / 16);
}

/* Normalize Manchester polarity only if the whole first block validates. */
static unsigned frame_a_length(frame_t *frame)
{
    unsigned length = frame_length(*frame);
    if (length && crc_block(*frame, 0, 10))
        return length;
    if (frame->profile != LAP_METER_S)
        return 0;
    frame->inverted = true;
    length = frame_length(*frame);
    return length && crc_block(*frame, 0, 10) ? length : 0;
}

unsigned lap_meter_probe(lap_meter_profile_t profile, const uint8_t *data, size_t bytes)
{
    if (!valid_profile(profile) || !data)
        return 0;
    frame_t frame = {.profile = profile, .data = data, .bytes = bytes};
    unsigned length = profile == LAP_METER_CB ? frame_length(frame) : frame_a_length(&frame);
    return wire_bytes(profile, length);
}

static bool valid_crc(frame_t frame, unsigned length)
{
    if (frame.profile == LAP_METER_CB) {
        if (length <= 128)
            return crc_block(frame, 0, length - 2);
        return crc_block(frame, 0, 126) && crc_block(frame, 128, length - 130);
    }
    for (unsigned start = 12; start < length; start += 18) {
        unsigned remainder = length - start - 2;
        if (!crc_block(frame, start, remainder < 16 ? remainder : 16))
            return false;
    }
    return true;
}

/* Read a logical header byte without copying an address or a payload. */
static int header_at(frame_t frame, unsigned length, unsigned index)
{
    if (frame.profile != LAP_METER_CB && index >= 10)
        index += 2 * (1 + (index - 10) / 16);
    if (index >= length - 2)
        return -1;
    return octet(frame, index);
}

static lap_meter_security_t security(frame_t frame, unsigned length)
{
    unsigned ci_at = 10;
    int ci = header_at(frame, length, ci_at);
    if (ci >= 0x8c && ci <= 0x8f) {
        /* Extended link layer I/III have no session number. II/IV carry a
           little-endian session; its top three bits signal the security mode. */
        unsigned fields = ci >= 0x8e ? 10 : 2;
        if (ci & 1) {
            int session_msb = header_at(frame, length, ci_at + fields + 4);
            if (session_msb < 0)
                return LAP_METER_SECURITY_UNKNOWN;
            if (session_msb & 0xe0)
                return LAP_METER_ENCRYPTED;
            fields += 6; /* 4 session bytes and 2 payload CRC bytes */
        }
        ci_at += 1 + fields;
        ci = header_at(frame, length, ci_at);
    }
    /* Short and long transport headers both end in the configuration word.
       Access number, status, and any repeated address are skipped. */
    if (ci == 0x7a || ci == 0x72) {
        int config = header_at(frame, length, ci_at + (ci == 0x7a ? 4 : 12));
        if (config >= 0)
            return (config & 0x1f) ? LAP_METER_ENCRYPTED : LAP_METER_CLEAR;
    }
    return LAP_METER_SECURITY_UNKNOWN;
}

bool lap_meter_decode(lap_meter_profile_t profile, const uint8_t *data, size_t bytes,
                      lap_meter_metadata_t *out)
{
    return lap_meter_decode_link(profile, data, bytes, out, NULL);
}

bool lap_meter_decode_link(lap_meter_profile_t profile, const uint8_t *data, size_t bytes,
                           lap_meter_metadata_t *out, lap_meter_address_t *address)
{
    if (address)
        *address = (lap_meter_address_t){0};
    if (!out)
        return false;
    *out = (lap_meter_metadata_t){0};
    if (!valid_profile(profile) || !data)
        return false;
    frame_t frame = {.profile = profile, .data = data, .bytes = bytes};
    unsigned length = profile == LAP_METER_CB ? frame_length(frame) : frame_a_length(&frame);
    if (!length || bytes != wire_bytes(profile, length) || !valid_crc(frame, length))
        return false;
    unsigned maker = octet(frame, 2) | (unsigned)octet(frame, 3) << 8;
    if (maker & 0x8000)
        return false;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned letter = (maker >> (10 - 5 * i)) & 31;
        if (letter < 1 || letter > 26) {
            *out = (lap_meter_metadata_t){0};
            return false;
        }
        out->maker[i] = (char)('A' + letter - 1);
    }
    out->type = (uint8_t)octet(frame, 9);
    out->security = security(frame, length);
    if (address)
        for (unsigned i = 0; i < sizeof(address->bytes); ++i)
            address->bytes[i] = (uint8_t)octet(frame, i + 2);
    return true;
}

int lap_meter_address_suffix(const lap_meter_address_t *address)
{
    if (!address)
        return -1;
    for (unsigned i = 2; i < 6; ++i)
        if ((address->bytes[i] & 15) > 9 || address->bytes[i] >> 4 > 9)
            return -1;
    return (address->bytes[3] & 15) * 100 +
           (address->bytes[2] >> 4) * 10 + (address->bytes[2] & 15);
}

const char *lap_meter_type(uint8_t type)
{
    switch (type) {
    case 0x01: return "Oil";
    case 0x02: return "Electricity";
    case 0x03: return "Gas";
    case 0x04: return "Heat outlet";
    case 0x05: return "Steam";
    case 0x06: return "Warm water";
    case 0x07: return "Water";
    case 0x08: return "Heat allocation";
    case 0x09: return "Compressed air";
    case 0x0a: return "Cooling outlet";
    case 0x0b: return "Cooling inlet";
    case 0x0c: return "Heat inlet";
    case 0x0d: return "Heat / cooling";
    case 0x16: return "Cold water";
    default: return "Unknown";
    }
}
