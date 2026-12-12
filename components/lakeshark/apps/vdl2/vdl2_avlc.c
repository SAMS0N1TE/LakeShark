#include "vdl2_priv.h"

#include <string.h>

#define T_AIRCRAFT 1
#define T_GS_ADM   4
#define T_GS_DEL   5
#define DEL_B      0x7f
#define STX_B      0x02
#define ETX_B      0x03
#define ETB_B      0x17
#define ACK_B      0x06
#define NAK_B      0x15
#define XID_FMT    0x82
#define XID_PUBLIC 0x80
#define XID_VDL    0xF0
#define P_AC_LOC   0x84
#define P_GS_LOC   0xC8

static uint32_t rev28(uint32_t v)
{
    uint32_t r = 0;
    for (int i = 0; i < 28; i++) r |= ((v >> i) & 1u) << (27 - i);
    return r;
}

static void parse_addr(const uint8_t *b, vdl2_addr_t *a)
{
    const uint32_t raw = (uint32_t)(b[0] >> 1) | ((uint32_t)b[1] << 6) | ((uint32_t)b[2] << 13) |
                         ((uint32_t)(b[3] & 0xfe) << 20);
    const uint32_t r = rev28(raw) & 0x0FFFFFFFu;
    a->addr = r & 0xFFFFFFu;
    a->type = (uint8_t)((r >> 24) & 7u);
    a->status = (uint8_t)((r >> 27) & 1u);
}

static float loc12(int raw)
{
    if (raw & 0x800) raw -= 0x1000;
    return (float)raw / 10.0f;
}

static void decode_loc(const uint8_t *b, float *lat, float *lon)
{
    *lat = loc12((b[0] << 4) | (b[1] >> 4));
    *lon = loc12(((b[1] & 0x0f) << 8) | b[2]);
}

static void xid_parse(vdl2_t *v, const vdl2_frame_t *f)
{
    const uint8_t *p = f->info;
    int rem = f->info_len;
    if (rem < 7 || p[0] != XID_FMT) return;
    p++;
    rem--;
    v->st.xid++;
    while (rem >= 3) {
        const uint8_t gid = p[0];
        const int glen = (p[1] << 8) | p[2];
        p += 3;
        rem -= 3;
        if (glen > rem) return;
        if (gid == XID_VDL) {
            const uint8_t *t = p;
            int tl = glen;
            while (tl >= 2) {
                const uint8_t id = t[0];
                const int l = t[1];
                if (l + 2 > tl) break;
                vdl2_pos_t pos;
                memset(&pos, 0, sizeof(pos));
                bool have = false;
                if (id == P_AC_LOC && l >= 4 && f->src.type == T_AIRCRAFT) {
                    pos.kind = VDL2_POS_AIRCRAFT;
                    pos.icao = f->src.addr;
                    decode_loc(t + 2, &pos.lat, &pos.lon);
                    pos.alt_ft = (int)t[5] * 1000;
                    pos.has_alt = true;
                    have = true;
                } else if (id == P_GS_LOC && l >= 3 && (f->src.type == T_GS_ADM || f->src.type == T_GS_DEL)) {
                    pos.kind = VDL2_POS_STATION;
                    pos.icao = f->src.addr;
                    decode_loc(t + 2, &pos.lat, &pos.lon);
                    have = true;
                }
                if (have && (pos.lat < -90.0f || pos.lat > 90.0f || pos.lon < -180.0f || pos.lon > 180.0f)) have = false;
                if (have && pos.has_alt && pos.alt_ft > 60000) pos.has_alt = false;
                if (have) {
                    v->st.positions++;
                    if (v->sink.position) v->sink.position(v->sink.user, &pos);
                }
                t += l + 2;
                tl -= l + 2;
            }
        }
        p += glen;
        rem -= glen;
    }
}

static void acars_parse(vdl2_t *v, const vdl2_frame_t *f, const uint8_t *buf, int len)
{
    if (len < 16 || buf[len - 1] != DEL_B) return;
    len--;
    const bool bcs_ok = vdl2_crc16(buf, (size_t)len, 0) == 0;
    len -= 2;
    uint8_t *b2 = v->scratch;
    if (len > VDL2_MAX_FRAME) return;
    for (int i = 0; i < len; i++) b2[i] = buf[i] & 0x7f;
    vdl2_acars_t m;
    memset(&m, 0, sizeof(m));
    if (b2[len - 1] == ETX_B) m.final_block = true;
    else if (b2[len - 1] != ETB_B) return;
    len--;
    const uint8_t *p = b2;
    int rem = len;
    m.mode = (char)*p++;
    rem--;
    memcpy(m.reg, p, 7);
    p += 7;
    rem -= 7;
    m.ack = (char)*p++;
    rem--;
    if (m.ack == NAK_B) m.ack = '!';
    else if (m.ack == ACK_B) m.ack = '^';
    m.label[0] = (char)p[0];
    m.label[1] = (char)p[1];
    if ((uint8_t)m.label[1] == DEL_B) m.label[1] = 'd';
    p += 2;
    rem -= 2;
    m.block_id = (char)*p++;
    rem--;
    if (m.block_id == 0) m.block_id = ' ';
    m.bcs_ok = bcs_ok;
    m.icao = f->air_to_ground ? f->src.addr : f->dst.addr;
    m.uplink = !(m.block_id >= '0' && m.block_id <= '9');
    if (rem >= 1) {
        if (*p != STX_B) return;
        p++;
        rem--;
        if (!m.uplink) {
            if (rem < 10) return;
            memcpy(m.msg_num, p, 3);
            memcpy(m.flight, p + 4, 6);
            p += 10;
            rem -= 10;
        }
        if (rem > VDL2_TEXT_MAX) rem = VDL2_TEXT_MAX;
        for (int i = 0; i < rem; i++) m.text[i] = p[i] ? (char)p[i] : '.';
        m.text_len = rem;
    } else if (!m.uplink) {
        return;
    }
    v->st.acars++;
    if (!bcs_ok) v->st.acars_bad_bcs++;
    if (v->sink.acars) v->sink.acars(v->sink.user, &m);
}

int vdl2_avlc_parse(vdl2_t *v, const uint8_t *buf, int len)
{
    if (len < 9) return -1;
    vdl2_frame_t f;
    memset(&f, 0, sizeof(f));
    parse_addr(buf, &f.dst);
    parse_addr(buf + 4, &f.src);
    f.control = buf[8];
    f.info = buf + 9;
    f.info_len = len - 9;
    f.air_to_ground = f.src.type == T_AIRCRAFT;
    if (v->sink.frame) v->sink.frame(v->sink.user, &f);
    if ((f.control & 1u) == 0) {
        if (f.info_len > 3 && f.info[0] == 0xff && f.info[1] == 0xff && f.info[2] == 0x01) {
            acars_parse(v, &f, f.info + 3, f.info_len - 3);
            return 1;
        }
    } else if ((f.control & 3u) == 3u && (((f.control >> 2) & 0x3b) == 0x2b)) {
        xid_parse(v, &f);
        return 2;
    }
    v->st.other++;
    return 0;
}
