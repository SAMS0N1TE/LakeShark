/* Frame parsers for the native-modem sniffers (802.15.4 and Z-Wave). Pure C,
 * no radio calls, so the host tests can include it. */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* IEEE 802.15.4 MAC header (2006/2015). p = PSDU without the PHR length byte. */
static inline int sniff_154(const uint8_t *p, unsigned n, char *out, size_t cap)
{
    static const char *const ftype[8] = {"beacon", "data", "ack", "cmd", "rsv", "multi", "frag", "ext"};
    if(n < 3) return snprintf(out, cap, "short(%u)", n);
    const unsigned fc = p[0] | ((unsigned)p[1] << 8);
    const unsigned type = fc & 7, sec = (fc >> 3) & 1, pend = (fc >> 4) & 1, ackr = (fc >> 5) & 1;
    const unsigned panc = (fc >> 6) & 1, seqsup = (fc >> 8) & 1;
    const unsigned dam = (fc >> 10) & 3, ver = (fc >> 12) & 3, sam = (fc >> 14) & 3;
    unsigned i = 2;
    int w = snprintf(out, cap, "%s v%u", ftype[type], ver);
    if(!seqsup) { w += snprintf(out + w, cap - w, " seq=%u", p[i]); i++; }
    unsigned dpan = 0xFFFFFFFF;
    if(dam) {
        if(i + 2 > n) return w;
        dpan = p[i] | ((unsigned)p[i + 1] << 8); i += 2;
        w += snprintf(out + w, cap - w, " dpan=%04X", dpan);
        if(dam == 2) { if(i + 2 > n) return w; w += snprintf(out + w, cap - w, " dst=%04X", p[i] | (p[i + 1] << 8)); i += 2; }
        else if(dam == 3) {
            if(i + 8 > n) return w;
            w += snprintf(out + w, cap - w, " dst=");
            for(int k = 7; k >= 0; k--) w += snprintf(out + w, cap - w, "%02X", p[i + k]);
            i += 8;
        }
    }
    if(sam) {
        if(!panc || !dam) {
            if(i + 2 > n) return w;
            w += snprintf(out + w, cap - w, " span=%04X", p[i] | (p[i + 1] << 8)); i += 2;
        }
        if(sam == 2) { if(i + 2 > n) return w; w += snprintf(out + w, cap - w, " src=%04X", p[i] | (p[i + 1] << 8)); i += 2; }
        else if(sam == 3) {
            if(i + 8 > n) return w;
            w += snprintf(out + w, cap - w, " src=");
            for(int k = 7; k >= 0; k--) w += snprintf(out + w, cap - w, "%02X", p[i + k]);
            i += 8;
        }
    }
    if(sec) w += snprintf(out + w, cap - w, " sec");
    if(pend) w += snprintf(out + w, cap - w, " pend");
    if(ackr) w += snprintf(out + w, cap - w, " ackreq");
    /* Beacon payload: superframe spec + Zigbee beacon (protocol 0, stack profile). */
    if(type == 0 && i + 4 <= n) {
        const unsigned sf = p[i] | (p[i + 1] << 8);
        w += snprintf(out + w, cap - w, " bo=%u so=%u assoc=%u coord=%u", sf & 15, (sf >> 4) & 15, (sf >> 15) & 1, (sf >> 14) & 1);
    }
    /* Data frame: Zigbee NWK header if it looks like one (protocol version 2). */
    if(type == 1 && !sec && i + 8 <= n) {
        const unsigned nfc = p[i] | (p[i + 1] << 8);
        if(((nfc >> 2) & 15) == 2) {
            w += snprintf(out + w, cap - w, " | zb nwk dst=%04X src=%04X rad=%u nseq=%u%s",
                p[i + 2] | (p[i + 3] << 8), p[i + 4] | (p[i + 5] << 8), p[i + 6], p[i + 7], (nfc >> 9) & 1 ? " nwksec" : "");
        } else if((p[i] & 0xE0) == 0x60 || (p[i] & 0xE0) == 0x40 || (p[i] & 0xE0) == 0x20) {
            w += snprintf(out + w, cap - w, " | 6lowpan %02X", p[i]);   /* Thread: IPHC 011xxxxx, mesh 10xxxxxx */
        }
    }
    if(type == 3 && i < n) w += snprintf(out + w, cap - w, " cmdid=%02X", p[i]);
    return w;
}

/* Z-Wave MAC (ITU-T G.9959) singlecast/multicast/ack. p starts at HomeID. */
static inline int sniff_zwave(const uint8_t *p, unsigned n, char *out, size_t cap)
{
    if(n < 10) return snprintf(out, cap, "short(%u)", n);
    const uint32_t home = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    const unsigned src = p[4], fc0 = p[5], fc1 = p[6], len = p[7], dst = p[8];
    static const char *const ht[16] = {"rsv0", "single", "multi", "ack", "rsv4", "rsv5", "rsv6", "rsv7",
                                       "routed", "rsv9", "rsv10", "rsv11", "rsv12", "rsv13", "rsv14", "rsv15"};
    int w = snprintf(out, cap, "home=%08X src=%u dst=%u %s seq=%u len=%u%s%s", (unsigned)home, src, dst,
        ht[fc0 & 15], fc1 & 15, len, fc0 & 0x40 ? " ackreq" : "", fc0 & 0x80 ? " routed" : "");
    if((fc0 & 15) == 1 && n > 10) {
        w += snprintf(out + w, cap - w, " cc=%02X", p[9]);
        if(n > 11) w += snprintf(out + w, cap - w, " cmd=%02X", p[10]);
    }
    return w;
}
