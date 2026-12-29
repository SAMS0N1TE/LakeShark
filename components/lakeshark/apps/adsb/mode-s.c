/* Derived from watson/libmodes (dump1090); see LICENSE.libmodes.
 * Local changes: PSRAM magnitude storage, preamble callback, buffer and retry
 * guards, and known-address gating for corrected messages.
 *
 * Mode1090, a Mode S messages decoder for RTLSDR devices.
 *
 * Copyright (C) 2012 by Salvatore Sanfilippo <antirez@gmail.com>
 *
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *  *  Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *
 *  *  Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#include "../../core/ls_mem_plain.h"
#include "mode-s.h"
#include <time.h>
#include "esp_attr.h"

#define MODE_S_PREAMBLE_US 8
#define MODE_S_LONG_MSG_BITS 112
#define MODE_S_SHORT_MSG_BITS 56
#define MODE_S_FULL_LEN (MODE_S_PREAMBLE_US + MODE_S_LONG_MSG_BITS)

#define MODE_S_ICAO_CACHE_TTL 60

static EXT_RAM_BSS_ATTR uint16_t maglut[129 * 129 * 2];
LS_PLAIN_STATIC(maglut);
static int maglut_initialized = 0;

void mode_s_init(mode_s_t *self)
{
    int i, q;

    self->fix_errors = 1;
    self->check_crc = 1;
    self->aggressive = 0;
    self->on_preamble = NULL;
    self->on_bad_crc = NULL;

    memset(&self->icao_cache, 0, sizeof(self->icao_cache));

    if (!maglut_initialized)
    {
        for (i = 0; i <= 128; i++)
        {
            for (q = 0; q <= 128; q++)
            {
                maglut[i * 129 + q] = round(sqrt(i * i + q * q) * 360);
            }
        }
        maglut_initialized = 1;
    }
}

uint32_t mode_s_checksum_table[] = {
    0x3935ea, 0x1c9af5, 0xf1b77e, 0x78dbbf, 0xc397db, 0x9e31e9, 0xb0e2f0, 0x587178,
    0x2c38bc, 0x161c5e, 0x0b0e2f, 0xfa7d13, 0x82c48d, 0xbe9842, 0x5f4c21, 0xd05c14,
    0x682e0a, 0x341705, 0xe5f186, 0x72f8c3, 0xc68665, 0x9cb936, 0x4e5c9b, 0xd8d449,
    0x939020, 0x49c810, 0x24e408, 0x127204, 0x093902, 0x049c81, 0xfdb444, 0x7eda22,
    0x3f6d11, 0xe04c8c, 0x702646, 0x381323, 0xe3f395, 0x8e03ce, 0x4701e7, 0xdc7af7,
    0x91c77f, 0xb719bb, 0xa476d9, 0xadc168, 0x56e0b4, 0x2b705a, 0x15b82d, 0xf52612,
    0x7a9309, 0xc2b380, 0x6159c0, 0x30ace0, 0x185670, 0x0c2b38, 0x06159c, 0x030ace,
    0x018567, 0xff38b7, 0x80665f, 0xbfc92b, 0xa01e91, 0xaff54c, 0x57faa6, 0x2bfd53,
    0xea04ad, 0x8af852, 0x457c29, 0xdd4410, 0x6ea208, 0x375104, 0x1ba882, 0x0dd441,
    0xf91024, 0x7c8812, 0x3e4409, 0xe0d800, 0x706c00, 0x383600, 0x1c1b00, 0x0e0d80,
    0x0706c0, 0x038360, 0x01c1b0, 0x00e0d8, 0x00706c, 0x003836, 0x001c1b, 0xfff409,
    0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000,
    0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000,
    0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000};

uint32_t mode_s_checksum(unsigned char *msg, int bits)
{
    uint32_t crc = 0;
    int offset = (bits == 112) ? 0 : (112 - 56);
    int j;

    for (j = 0; j < bits; j++)
    {
        int byte = j / 8;
        int bit = j % 8;
        int bitmask = 1 << (7 - bit);

        if (msg[byte] & bitmask)
            crc ^= mode_s_checksum_table[j + offset];
    }
    return crc;
}

/* Downlink formats 16 and up have the top bit set and are 112 bits: DF16,
   17 (ES), 18 (TIS-B/ADS-R/non-transponder ES), 19, 20, 21, 22, 23 and the
   Comm-D ELM family, DF24-31. Below that, 56. */
int mode_s_msg_len_by_type(int type)
{
    return (type >= 16) ? MODE_S_LONG_MSG_BITS : MODE_S_SHORT_MSG_BITS;
}

int fix_single_bit_errors(unsigned char *msg, int bits)
{
    int j;
    unsigned char aux[MODE_S_LONG_MSG_BITS / 8];

    for (j = 0; j < bits; j++)
    {
        int byte = j / 8;
        int bitmask = 1 << (7 - (j % 8));
        uint32_t crc1, crc2;

        memcpy(aux, msg, bits / 8);
        aux[byte] ^= bitmask;

        crc1 = ((uint32_t)aux[(bits / 8) - 3] << 16) |
               ((uint32_t)aux[(bits / 8) - 2] << 8) |
               (uint32_t)aux[(bits / 8) - 1];
        crc2 = mode_s_checksum(aux, bits);

        if (crc1 == crc2)
        {

            memcpy(msg, aux, bits / 8);
            return j;
        }
    }
    return -1;
}

int fix_two_bits_errors(unsigned char *msg, int bits)
{
    int j, i;
    unsigned char aux[MODE_S_LONG_MSG_BITS / 8];

    for (j = 0; j < bits; j++)
    {
        int byte1 = j / 8;
        int bitmask1 = 1 << (7 - (j % 8));

        for (i = j + 1; i < bits; i++)
        {
            int byte2 = i / 8;
            int bitmask2 = 1 << (7 - (i % 8));
            uint32_t crc1, crc2;

            memcpy(aux, msg, bits / 8);

            aux[byte1] ^= bitmask1;
            aux[byte2] ^= bitmask2;

            crc1 = ((uint32_t)aux[(bits / 8) - 3] << 16) |
                   ((uint32_t)aux[(bits / 8) - 2] << 8) |
                   (uint32_t)aux[(bits / 8) - 1];
            crc2 = mode_s_checksum(aux, bits);

            if (crc1 == crc2)
            {

                memcpy(msg, aux, bits / 8);

                return j | (i << 8);
            }
        }
    }
    return -1;
}

uint32_t icao_cache_has_addr(uint32_t a)
{

    a = ((a >> 16) ^ a) * 0x45d9f3b;
    a = ((a >> 16) ^ a) * 0x45d9f3b;
    a = ((a >> 16) ^ a);
    return a & (MODE_S_ICAO_CACHE_LEN - 1);
}

void add_recently_seen_icao_addr(mode_s_t *self, uint32_t addr)
{
    const uint32_t now = (uint32_t)time(NULL);
    const uint32_t start = icao_cache_has_addr(addr);
    uint32_t oldest = start, reusable = MODE_S_ICAO_CACHE_LEN;
    if (!addr) return;
    /* Open addressing: a clean newcomer must not erase a still-known peer
       just because its hash collides. Keep searching past expired entries
       to refresh an existing address rather than insert it twice. */
    for (uint32_t i = 0; i < MODE_S_ICAO_CACHE_LEN; i++) {
        const uint32_t h = (start + i) & (MODE_S_ICAO_CACHE_LEN - 1);
        const uint32_t a = self->icao_cache[h * 2];
        const uint32_t seen = self->icao_cache[h * 2 + 1];
        if (a == addr) {
            self->icao_cache[h * 2 + 1] = now;
            return;
        }
        if (reusable == MODE_S_ICAO_CACHE_LEN &&
            (!a || now - seen > MODE_S_ICAO_CACHE_TTL)) reusable = h;
        if (!a) break;
        if (seen < self->icao_cache[oldest * 2 + 1]) oldest = h;
    }
    const uint32_t h = reusable < MODE_S_ICAO_CACHE_LEN ? reusable : oldest;
    self->icao_cache[h * 2] = addr;
    self->icao_cache[h * 2 + 1] = now;
}

int icao_addr_was_recently_seen(mode_s_t *self, uint32_t addr)
{
    const uint32_t now = (uint32_t)time(NULL);
    const uint32_t start = icao_cache_has_addr(addr);
    for (uint32_t i = 0; i < MODE_S_ICAO_CACHE_LEN; i++) {
        const uint32_t h = (start + i) & (MODE_S_ICAO_CACHE_LEN - 1);
        const uint32_t a = self->icao_cache[h * 2];
        if (!a) return 0;
        if (a == addr)
            return now - self->icao_cache[h * 2 + 1] <= MODE_S_ICAO_CACHE_TTL;
    }
    return 0;
}

int brute_force_ap(mode_s_t *self, unsigned char *msg, struct mode_s_msg *mm)
{
    unsigned char aux[MODE_S_LONG_MSG_BYTES];
    int msgtype = mm->msgtype;
    int msgbits = mm->msgbits;

    if (msgtype == 0 ||
        msgtype == 4 ||
        msgtype == 5 ||
        msgtype == 16 ||
        msgtype == 20 ||
        msgtype == 21 ||
        msgtype >= 24)   /* DF24-31: Comm-D ELM, "11" in the top two bits */
    {
        uint32_t addr;
        uint32_t crc;
        int lastbyte = (msgbits / 8) - 1;

        memcpy(aux, msg, msgbits / 8);

        crc = mode_s_checksum(aux, msgbits);
        aux[lastbyte] ^= crc & 0xff;
        aux[lastbyte - 1] ^= (crc >> 8) & 0xff;
        aux[lastbyte - 2] ^= (crc >> 16) & 0xff;

        addr = aux[lastbyte] | (aux[lastbyte - 1] << 8) | (aux[lastbyte - 2] << 16);
        if (icao_addr_was_recently_seen(self, addr))
        {
            mm->aa1 = aux[lastbyte - 2];
            mm->aa2 = aux[lastbyte - 1];
            mm->aa3 = aux[lastbyte];
            return 1;
        }
    }
    return 0;
}

/* The Mode A code from the 13-bit identity field, whose top bits sit in the
   low five bits of `hi` and the rest in `lo`: octal digits written as a
   decimal number, the way a code is read out (7700). */
static int mode_a_code(unsigned char hi, unsigned char lo)
{
    int a = ((lo & 0x80) >> 5) | ((hi & 0x02) >> 0) | ((hi & 0x08) >> 3);
    int b = ((lo & 0x02) << 1) | ((lo & 0x08) >> 2) | ((lo & 0x20) >> 5);
    int c = ((hi & 0x01) << 2) | ((hi & 0x04) >> 1) | ((hi & 0x10) >> 4);
    int d = ((lo & 0x01) << 2) | ((lo & 0x04) >> 1) | ((lo & 0x10) >> 4);
    return a * 1000 + b * 100 + c * 10 + d;
}

int decode_ac13_field(unsigned char *msg, int *unit)
{
    int m_bit = msg[3] & (1 << 6);
    int q_bit = msg[3] & (1 << 4);

    if (!m_bit)
    {
        *unit = MODE_S_UNIT_FEET;
        if (q_bit)
        {

            int n = ((msg[2] & 31) << 6) |
                    ((msg[3] & 0x80) >> 2) |
                    ((msg[3] & 0x20) >> 1) |
                    (msg[3] & 15);

            return n * 25 - 1000;
        }
        else
        {

        }
    }
    else
    {
        *unit = MODE_S_UNIT_METERS;

    }
    return 0;
}

int decode_ac12_field(unsigned char *msg, int *unit)
{
    int q_bit = msg[5] & 1;

    if (q_bit)
    {

        *unit = MODE_S_UNIT_FEET;
        int n = ((msg[5] >> 1) << 4) | ((msg[6] & 0xF0) >> 4);

        return n * 25 - 1000;
    }
    else
    {
        return 0;
    }
}

static const char *ais_charset = "?ABCDEFGHIJKLMNOPQRSTUVWXYZ????? ???????????????0123456789??????";

/* DF18 control field. Only the formats whose ME is laid out like an ADS-B
   one are decoded here; coarse TIS-B (3), TIS-B management (4) and the
   reserved value (7) are not. Sets mm->me_ok, mm->addr_nonicao and
   mm->rebroadcast. */
static void classify_df18(struct mode_s_msg *mm, const unsigned char *msg)
{
    const int cf = msg[0] & 7;
    const int tc = msg[4] >> 3;

    mm->cf = cf;
    switch (cf)
    {
    case 0:                     /* ADS-B, 24-bit ICAO address */
        mm->me_ok = 1;
        break;
    case 1:                     /* ADS-B, some other address (anonymous, ground vehicle, ...) */
        mm->me_ok = 1;
        mm->addr_nonicao = 1;
        break;
    case 5:                     /* TIS-B relay of a non-ICAO address */
        mm->me_ok = 1;
        mm->addr_nonicao = 1;
        mm->rebroadcast = 1;
        break;
    case 2:                     /* fine TIS-B */
    case 6:                     /* ADS-R */
        /* The IMF bit says whether the address is an ICAO one. It sits where
           an airborne position carries NIC supplement B (the last bit of
           the first ME byte), so it is read from position messages only;
           nothing else from these is trusted. */
        mm->rebroadcast = 1;
        if (tc >= 9 && tc <= 18)
        {
            mm->me_ok = 1;
            mm->addr_nonicao = msg[4] & 1;
        }
        break;
    default:
        break;
    }
}

void mode_s_decode(mode_s_t *self, struct mode_s_msg *mm, unsigned char *msg)
{
    uint32_t crc2;

    /* Every field starts at zero, so nothing a caller left in the struct
       reaches the decoder (flight[0] alone would pass for an identification). */
    memset(mm, 0, sizeof(*mm));
    memcpy(mm->msg, msg, MODE_S_LONG_MSG_BYTES);
    msg = mm->msg;

    mm->msgtype = msg[0] >> 3;
    mm->msgbits = mode_s_msg_len_by_type(mm->msgtype);

    mm->crc = ((uint32_t)msg[(mm->msgbits / 8) - 3] << 16) |
              ((uint32_t)msg[(mm->msgbits / 8) - 2] << 8) |
              (uint32_t)msg[(mm->msgbits / 8) - 1];
    crc2 = mode_s_checksum(msg, mm->msgbits);

    mm->errorbit = -1;
    mm->crcok = (mm->crc == crc2);

    if (!mm->crcok && self->fix_errors &&
        (mm->msgtype == 11 || mm->msgtype == 17 || mm->msgtype == 18))
    {
        if ((mm->errorbit = fix_single_bit_errors(msg, mm->msgbits)) != -1)
        {
            mm->crc = mode_s_checksum(msg, mm->msgbits);
            mm->crcok = 1;
        }
        else if (self->aggressive && mm->msgtype != 11 &&
                 (mm->errorbit = fix_two_bits_errors(msg, mm->msgbits)) != -1)
        {
            mm->crc = mode_s_checksum(msg, mm->msgbits);
            mm->crcok = 1;
        }

        /* A repair that landed in the format field has made a different
           message from the one the length and the rest of this decode were
           chosen for. */
        if (mm->crcok && (msg[0] >> 3) != mm->msgtype)
            mm->crcok = 0;
    }

    if (mm->msgtype == 17)
        mm->me_ok = 1;
    else if (mm->msgtype == 18)
        classify_df18(mm, msg);

    mm->ca = msg[0] & 7;

    mm->aa1 = msg[1];
    mm->aa2 = msg[2];
    mm->aa3 = msg[3];

    mm->adsb_version = mm->nacp = -1;
    mm->metype = msg[4] >> 3;
    mm->mesub = msg[4] & 7;

    mm->fs = msg[0] & 7;
    mm->dr = msg[1] >> 3 & 31;
    mm->um = ((msg[1] & 7) << 3) |
             msg[2] >> 5;

    mm->identity = mode_a_code(msg[2], msg[3]);

    /* Aircraft status (type code 28, subtype 1): the emergency state in the
       three bits after the subtype, then the Mode A code in the same 13-bit
       layout an identity reply has. */
    if (mm->me_ok && mm->metype == 28 && mm->mesub == 1)
    {
        mm->emergency_ok = 1;
        mm->emergency_state = msg[5] >> 5;
        mm->status_identity = mode_a_code(msg[5], msg[6]);
    }

    /* DF11, DF17 and DF18 carry the address in the clear, with plain parity;
       everything else overlays it on the parity field. */
    if (mm->msgtype != 11 && mm->msgtype != 17 && mm->msgtype != 18)
    {

        if (brute_force_ap(self, msg, mm))
        {

            mm->crcok = 1;
        }
        else
        {
            mm->crcok = 0;
        }
    }
    else
    {
        uint32_t addr = (mm->aa1 << 16) | (mm->aa2 << 8) | mm->aa3;

        /* Only an ICAO address is evidence of an aircraft: a DF18 whose
           address is not one, or whose layout is not decoded, says nothing
           about who is out there. */
        const int icao_addr = !mm->addr_nonicao && (mm->msgtype != 18 || mm->me_ok);

        if (mm->crcok && mm->errorbit == -1)
        {
            if (icao_addr)
                add_recently_seen_icao_addr(self, addr);
        }
        /* A frame that needed a bit repaired is believed only for an address already heard clean. */

        else if (mm->crcok && (!icao_addr || !icao_addr_was_recently_seen(self, addr)))
        {
            mm->crcok = 0;
        }
    }

    if (mm->msgtype == 0 || mm->msgtype == 4 ||
        mm->msgtype == 16 || mm->msgtype == 20)
    {
        mm->altitude = decode_ac13_field(msg, &mm->unit);
        mm->altitude_is_valid = !(msg[3] & 0x40) && (msg[3] & 0x10);
    }

    if (mm->me_ok)
    {

        if (mm->metype >= 1 && mm->metype <= 4)
        {

            mm->aircraft_type = mm->metype - 1;
            mm->flight[0] = (ais_charset)[msg[5] >> 2];
            mm->flight[1] = ais_charset[((msg[5] & 3) << 4) | (msg[6] >> 4)];
            mm->flight[2] = ais_charset[((msg[6] & 15) << 2) | (msg[7] >> 6)];
            mm->flight[3] = ais_charset[msg[7] & 63];
            mm->flight[4] = ais_charset[msg[8] >> 2];
            mm->flight[5] = ais_charset[((msg[8] & 3) << 4) | (msg[9] >> 4)];
            mm->flight[6] = ais_charset[((msg[9] & 15) << 2) | (msg[10] >> 6)];
            mm->flight[7] = ais_charset[msg[10] & 63];
            mm->flight[8] = '\0';
        }
        else if (mm->metype >= 5 && mm->metype <= 8)
        {
            /* Speed in steps that grow, from an eighth of a knot to 175. */
            static const struct { uint8_t from; float kt, step; } MOVE[] = {
                { 2, 0.125f, 0.125f }, { 9, 1, 0.25f }, { 13, 2, 0.5f }, { 39, 15, 1 },
                { 94, 70, 2 }, { 109, 100, 5 }, { 124, 175, 0 } };
            const int move = ((msg[4] & 7) << 4) | (msg[5] >> 4);
            mm->on_ground = 1;
            mm->fflag = msg[6] & (1 << 2);
            mm->tflag = msg[6] & (1 << 3);
            mm->raw_latitude = ((msg[6] & 3) << 15) | (msg[7] << 7) | (msg[8] >> 1);
            mm->raw_longitude = ((msg[8] & 1) << 16) | (msg[9] << 8) | msg[10];
            mm->velocity_is_valid = move >= 1 && move <= 124;
            for (int i = 0; i < 7; i++)
                if (move >= MOVE[i].from) mm->velocity = (int)lroundf(MOVE[i].kt + (move - MOVE[i].from) * MOVE[i].step);
            mm->heading_is_valid = (msg[5] >> 3) & 1;
            mm->heading_is_track = 1;
            mm->heading = ((((msg[5] & 7) << 4) | (msg[6] >> 4)) * 360) >> 7;
        }
        else if (mm->metype == 31 && mm->mesub <= 1)
        {
            mm->adsb_version = msg[9] >> 5;
            mm->nacp = mm->adsb_version ? msg[9] & 15 : 0;
        }
        else if ((mm->metype >= 9 && mm->metype <= 18) || (mm->metype >= 20 && mm->metype <= 22))
        {

            mm->fflag = msg[6] & (1 << 2);
            mm->tflag = msg[6] & (1 << 3);
            mm->altitude = decode_ac12_field(msg, &mm->unit);
            mm->altitude_is_valid = msg[5] & 1;
            mm->gnss_height = mm->metype >= 20;
            mm->raw_latitude = ((msg[6] & 3) << 15) |
                               (msg[7] << 7) |
                               (msg[8] >> 1);
            mm->raw_longitude = ((msg[8] & 1) << 16) |
                                (msg[9] << 8) |
                                msg[10];
        }
        else if (mm->metype == 19 && mm->mesub >= 1 && mm->mesub <= 4)
        {

            const int scale = (mm->mesub == 2 || mm->mesub == 4) ? 4 : 1;
            mm->vert_rate_source = (msg[8] & 0x10) >> 4;
            mm->vert_rate_sign = (msg[8] & 8) >> 3;
            int raw = ((msg[8] & 7) << 6) | (msg[9] >> 2);
            mm->vert_rate_is_valid = raw != 0;
            if (raw) mm->vert_rate = (raw - 1) * 64;
            if (mm->mesub <= 2)
            {
                mm->heading_is_track = 1;
                mm->ew_dir = (msg[5] & 4) >> 2;
                raw = ((msg[5] & 3) << 8) | msg[6];
                mm->ew_is_valid = raw != 0;
                if (raw) mm->ew_velocity = (raw - 1) * scale;
                mm->ns_dir = msg[7] >> 7;
                raw = ((msg[7] & 127) << 3) | (msg[8] >> 5);
                mm->ns_is_valid = raw != 0;
                if (raw) mm->ns_velocity = (raw - 1) * scale;
                mm->velocity_is_valid = mm->ew_is_valid && mm->ns_is_valid;
                if (mm->velocity_is_valid)
                {
                    mm->velocity = sqrt(mm->ns_velocity * mm->ns_velocity +
                                        mm->ew_velocity * mm->ew_velocity);
                    if (mm->velocity)
                    {
                        int ew = mm->ew_dir ? -mm->ew_velocity : mm->ew_velocity;
                        int ns = mm->ns_dir ? -mm->ns_velocity : mm->ns_velocity;
                        double heading = atan2(ew, ns) * 180 / M_PI;
                        if (heading < 0) heading += 360;
                        mm->heading = (int)heading;
                        mm->heading_is_valid = 1;
                    }
                }
            }
            else
            {
                mm->heading_is_valid = (msg[5] & 4) != 0;
                mm->heading = (360.0 / 1024) * (((msg[5] & 3) << 8) | msg[6]);
                mm->airspeed_type = (msg[7] >> 7) & 1;
                raw = ((msg[7] & 127) << 3) | (msg[8] >> 5);
                mm->airspeed_is_valid = raw != 0;
                if (raw) mm->airspeed = (raw - 1) * scale;
            }
        }
    }
    mm->phase_corrected = 0;
}

void mode_s_compute_magnitude_vector(unsigned char *data, uint16_t *mag, uint32_t size)
{
    uint32_t j;

    for (j = 0; j < size; j += 2)
    {
        int i = data[j] - 127;
        int q = data[j + 1] - 127;

        if (i < 0)
            i = -i;
        if (q < 0)
            q = -q;
        mag[j / 2] = maglut[i * 129 + q];
    }
}

int detect_out_of_phase(uint16_t *mag)
{
    if (mag[3] > mag[2] / 3)
        return 1;
    if (mag[10] > mag[9] / 3)
        return 1;
    if (mag[6] > mag[7] / 3)
        return -1;
    if (mag[-1] > mag[1] / 3)
        return -1;
    return 0;
}

void apply_phase_correction(uint16_t *mag)
{
    int j;

    mag += 16;
    for (j = 0; j < (MODE_S_LONG_MSG_BITS - 1) * 2; j += 2)
    {
        if (mag[j] > mag[j + 1])
        {

            mag[j + 2] = (mag[j + 2] * 5) / 4;
        }
        else
        {

            mag[j + 2] = (mag[j + 2] * 4) / 5;
        }
    }
}

uint32_t mode_s_detect_from(mode_s_t *self, uint16_t *mag, uint32_t maglen,
                            uint32_t start, mode_s_callback_t cb)
{
    unsigned char bits[MODE_S_LONG_MSG_BITS];
    unsigned char msg[MODE_S_LONG_MSG_BITS / 2];
    uint16_t aux[MODE_S_LONG_MSG_BITS * 2];
    uint32_t j;
    int use_correction = 0;

    /**/
    /* maglen is unsigned: a buffer shorter than one full message would make
       maglen - MODE_S_FULL_LEN*2 wrap to ~4e9 and scan far off the end. */
    if (maglen < (uint32_t)(MODE_S_FULL_LEN * 2)) return start;

    for (j = start; j <= maglen - MODE_S_FULL_LEN * 2; j++)
    {
        int low, high, delta, i, errors;
        int good_message = 0;

        if (use_correction)
            goto good_preamble;

        if (!(mag[j] > mag[j + 1] &&
              mag[j + 1] < mag[j + 2] &&
              mag[j + 2] > mag[j + 3] &&
              mag[j + 3] < mag[j] &&
              mag[j + 4] < mag[j] &&
              mag[j + 5] < mag[j] &&
              mag[j + 6] < mag[j] &&
              mag[j + 7] > mag[j + 8] &&
              mag[j + 8] < mag[j + 9] &&
              mag[j + 9] > mag[j + 6]))
        {
            continue;
        }

        high = (mag[j] + mag[j + 2] + mag[j + 7] + mag[j + 9]) / 6;
        if (mag[j + 4] >= high ||
            mag[j + 5] >= high)
        {
            continue;
        }

        if (mag[j + 11] >= high ||
            mag[j + 12] >= high ||
            mag[j + 13] >= high ||
            mag[j + 14] >= high)
        {
            continue;
        }

    good_preamble:

        if (!use_correction && self->on_preamble) self->on_preamble();

        if (use_correction)
        {
            memcpy(aux, mag + j + MODE_S_PREAMBLE_US * 2, sizeof(aux));
            if (j && detect_out_of_phase(mag + j))
            {
                apply_phase_correction(mag + j);
            }

        }

        errors = 0;
        for (i = 0; i < MODE_S_LONG_MSG_BITS * 2; i += 2)
        {
            low = mag[j + i + MODE_S_PREAMBLE_US * 2];
            high = mag[j + i + MODE_S_PREAMBLE_US * 2 + 1];
            delta = low - high;
            if (delta < 0)
                delta = -delta;

            if (i > 0 && delta < 256)
            {
                bits[i / 2] = bits[i / 2 - 1];
            }
            else if (low == high)
            {

                bits[i / 2] = 2;
                if (i < MODE_S_SHORT_MSG_BITS * 2)
                    errors++;
            }
            else if (low > high)
            {
                bits[i / 2] = 1;
            }
            else
            {

                bits[i / 2] = 0;
            }
        }

        if (use_correction)
            memcpy(mag + j + MODE_S_PREAMBLE_US * 2, aux, sizeof(aux));

        for (i = 0; i < MODE_S_LONG_MSG_BITS; i += 8)
        {
            msg[i / 8] =
                bits[i] << 7 |
                bits[i + 1] << 6 |
                bits[i + 2] << 5 |
                bits[i + 3] << 4 |
                bits[i + 4] << 3 |
                bits[i + 5] << 2 |
                bits[i + 6] << 1 |
                bits[i + 7];
        }

        int msgtype = msg[0] >> 3;
        int msglen = mode_s_msg_len_by_type(msgtype) / 8;

        delta = 0;
        for (i = 0; i < msglen * 8 * 2; i += 2)
        {
            delta += abs(mag[j + i + MODE_S_PREAMBLE_US * 2] -
                         mag[j + i + MODE_S_PREAMBLE_US * 2 + 1]);
        }
        delta /= msglen * 4;

        if (delta < 10 * 255)
        {
            use_correction = 0;
            continue;
        }

        if (errors == 0 || (self->aggressive && errors < 3))
        {
            struct mode_s_msg mm = {0};

            mode_s_decode(self, &mm, msg);
            mm.signal = (uint32_t)mag[j] + mag[j + 2] + mag[j + 7] + mag[j + 9];

            if (mm.crcok)
            {
                j += (MODE_S_PREAMBLE_US + (msglen * 8)) * 2 - 1;
                good_message = 1;
                if (use_correction)
                    mm.phase_corrected = 1;
            }

            if (!mm.crcok && self->check_crc && (use_correction || j == 0) && self->on_bad_crc)
                self->on_bad_crc();
            if (self->check_crc == 0 || mm.crcok)
            {
                cb(self, &mm);
            }
        }

        if (!good_message && !use_correction && j > 0)
        {
            /**/

            j--;
            use_correction = 1;
        }
        else
        {
            use_correction = 0;
        }
    }
    return j;
}

void mode_s_detect(mode_s_t *self, uint16_t *mag, uint32_t maglen, mode_s_callback_t cb)
{
    (void)mode_s_detect_from(self, mag, maglen, 0, cb);
}

/* Chips to a message, for a source that has already found the frame.
 *
 * ASSUMPTION, UNVERIFIED ON SILICON: the LR2021 OOK engine, with Manchester
 * and whitening off, packs the chips it samples after the preamble pattern
 * into the Rx FIFO MSB first - the first chip after the 16-chip 0x0285
 * pattern is bit 7 of byte 0 - and starts exactly at the first chip of the
 * first data bit (sfd_length 0, nothing between preamble and data). RadioLib's
 * ADS-B example reads DF from the top five bits of byte 0 of the Manchester-
 * inverted payload, which is the same MSB-first order, and Mode S "1" = chips
 * 10 is what its MANCHESTER_INV setting yields. If the silicon packs LSB
 * first or is one chip off, the pairs come out 00/11 or inverted and the
 * frame fails the pair or CRC check in adsb_on_chips; nothing worse. */
static int chip_pair(const uint8_t *chips, int k)
{
    return (chips[k >> 2] >> (6 - 2 * (k & 3))) & 3;   /* 2 = "10", 1 = "01" */
}

int mode_s_msg_from_chips(const uint8_t *chips, int chip_bytes,
                          int head_bits, uint8_t head_value,
                          uint8_t msg[MODE_S_LONG_MSG_BYTES],
                          mode_s_chip_info_t *info)
{
    int pairs, nbits, m, bits;

    if (info)
    {
        memset(info, 0, sizeof(*info));
        info->first_bad_bit = -1;
    }
    if (!chips || !msg || chip_bytes <= 0 || head_bits < 0 || head_bits > 8)
        return -1;
    memset(msg, 0, MODE_S_LONG_MSG_BYTES);

    pairs = chip_bytes * 4;
    nbits = head_bits + pairs;
    if (nbits > MODE_S_LONG_MSG_BITS)
        nbits = MODE_S_LONG_MSG_BITS;
    if (nbits < 5)
        return -1;                          /* not even a downlink format */

    for (m = 0; m < nbits; m++)
    {
        int bit;
        if (m < head_bits)
            bit = (head_value >> (head_bits - 1 - m)) & 1;
        else
            bit = chip_pair(chips, m - head_bits) >> 1;   /* 10 -> 1; 01 -> 0 */
        if (bit)
            msg[m >> 3] |= (uint8_t)(0x80 >> (m & 7));
    }

    bits = mode_s_msg_len_by_type(msg[0] >> 3);
    if (nbits < bits)
    {
        memset(msg, 0, MODE_S_LONG_MSG_BYTES);
        return -1;
    }
    /* Whatever the chips after a short frame say is noise; keep it out. */
    for (m = bits; m < MODE_S_LONG_MSG_BITS; m++)
        msg[m >> 3] &= (uint8_t)~(0x80 >> (m & 7));

    if (info)
    {
        for (m = head_bits; m < bits; m++)
        {
            int p = chip_pair(chips, m - head_bits);
            if (p == 1 || p == 2)
                continue;
            info->bad[m >> 3] |= (uint8_t)(0x80 >> (m & 7));
            if (info->first_bad_bit < 0)
                info->first_bad_bit = m;
            if (m < MODE_S_SHORT_MSG_BITS)
                info->bad_pairs++;
            else
                info->bad_pairs_tail++;
        }
    }
    return bits;
}
