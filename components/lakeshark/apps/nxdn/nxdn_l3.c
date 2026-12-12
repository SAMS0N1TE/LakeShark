#include "nxdn.h"

#include <string.h>

bool nxdn_l3_call(const uint8_t *m, int len, nxdn_call_t *c)
{
    if (!m || len < 7 || !c) return false;
    const uint8_t msg = m[0] & 0x3Fu;
    if (msg != NXDN_MSG_VCALL && msg != NXDN_MSG_TX_REL && msg != NXDN_MSG_TX_REL_EX &&
        msg != NXDN_MSG_DCALL_HDR && msg != NXDN_MSG_VCALL_ASSGN)
        return false;
    memset(c, 0, sizeof(*c));
    c->msg = msg;
    c->call_type = (uint8_t)(m[2] >> 5);
    c->group = (c->call_type & 4u) == 0;
    c->src = (uint16_t)((m[3] << 8) | m[4]);
    c->dst = (uint16_t)((m[5] << 8) | m[6]);
    if (len >= 8 && msg != NXDN_MSG_VCALL_ASSGN) {
        c->cipher = (uint8_t)(m[7] >> 6);
        c->key = (uint8_t)(m[7] & 0x3Fu);
    }
    return true;
}

bool nxdn_l3_site(const uint8_t *m, int len, nxdn_site_t *s)
{
    if (!m || len < 4 || !s) return false;
    const uint8_t msg = m[0] & 0x3Fu;
    if (msg != NXDN_MSG_SITE_INFO && msg != NXDN_MSG_SRV_INFO && msg != NXDN_MSG_CCH_INFO) return false;
    const uint32_t id = ((uint32_t)m[1] << 16) | ((uint32_t)m[2] << 8) | m[3];
    const uint8_t cat = (uint8_t)(id >> 22);
    static const uint8_t SYS_BITS[4] = {10, 17, 14, 0};
    if (cat == 3) return false;
    const unsigned site_bits = 22u - SYS_BITS[cat];
    s->cat = cat;
    s->sys = (id & 0x3FFFFFu) >> site_bits;
    s->site = (uint16_t)(id & ((1u << site_bits) - 1u));
    s->have = true;
    return true;
}

const char *nxdn_msg_name(uint8_t msg)
{
    switch (msg & 0x3Fu) {
    case NXDN_MSG_VCALL: return "VCALL";
    case NXDN_MSG_VCALL_IV: return "VCALL_IV";
    case NXDN_MSG_VCALL_ASSGN: return "VCALL_ASSGN";
    case NXDN_MSG_TX_REL_EX: return "TX_REL_EX";
    case NXDN_MSG_TX_REL: return "TX_REL";
    case NXDN_MSG_DCALL_HDR: return "DCALL_HDR";
    case NXDN_MSG_HEAD_DLY: return "HEAD_DLY";
    case NXDN_MSG_IDLE: return "IDLE";
    case NXDN_MSG_SITE_INFO: return "SITE_INFO";
    case NXDN_MSG_SRV_INFO: return "SRV_INFO";
    case NXDN_MSG_CCH_INFO: return "CCH_INFO";
    case NXDN_MSG_ADJ_SITE_INFO: return "ADJ_SITE";
    default: return "MSG";
    }
}
