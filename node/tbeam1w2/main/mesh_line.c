#include "mesh_line.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint16_t ml_crc16(const uint8_t *b, size_t n)
{
    uint16_t c = 0xFFFF;
    for(size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(b[i] << 8);
        for(int k = 0; k < 8; k++) c = c & 0x8000 ? (uint16_t)(c << 1 ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

size_t ml_hex(char *out, size_t on, const uint8_t *b, size_t n)
{
    static const char D[] = "0123456789abcdef";
    size_t k = 0;
    for(size_t i = 0; i < n && k + 2 < on; i++) {
        out[k++] = D[b[i] >> 4];
        out[k++] = D[b[i] & 15];
    }
    if(on) out[k] = 0;
    return k;
}

static int nib(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int ml_unhex(uint8_t *out, size_t on, const char *s)
{
    const size_t n = strlen(s);
    if(!n || n & 1 || n / 2 > on) return -1;
    for(size_t i = 0; i < n / 2; i++) {
        const int h = nib(s[2 * i]), l = nib(s[2 * i + 1]);
        if(h < 0 || l < 0) return -1;
        out[i] = (uint8_t)(h << 4 | l);
    }
    return (int)(n / 2);
}

unsigned ml_parts(unsigned len) { return (len + ML_PART - 1) / ML_PART; }

int ml_rx_head(char *out, size_t on, unsigned seq, const char *tag, uint32_t hz, float rssi, float snr,
               const uint8_t *b, unsigned len, uint32_t ms)
{
    return snprintf(out, on, "MR %u %s %lu %.1f %.1f %u %04x %lu", seq & 0xFFFF, tag, (unsigned long)hz, rssi, snr, len,
                    ml_crc16(b, len), (unsigned long)ms);
}

int ml_rx_part(char *out, size_t on, unsigned seq, unsigned k, const uint8_t *b, unsigned len)
{
    if(k < 1 || k > ml_parts(len)) return -1;
    const unsigned off = (k - 1) * ML_PART, n = len - off < ML_PART ? len - off : ML_PART;
    const int h = snprintf(out, on, "MD %u %u ", seq & 0xFFFF, k);
    if(h < 0 || (size_t)h + n * 2 + 1 > on) return -1;
    return h + (int)ml_hex(out + h, on - (size_t)h, b + off, n);
}

const char *ml_res_name(ml_res r)
{
    static const char *const N[] = {"more", "done", "args", "hex", "order", "len"};
    return r <= ML_E_LEN ? N[r] : "?";
}

static bool num(const char *s, unsigned long max, unsigned long *v)
{
    char *e;
    if(!*s) return false;
    *v = strtoul(s, &e, 10);
    return !*e && *v <= max;
}

ml_res ml_tx_part(ml_asm *a, int argc, char **argv)
{
    unsigned long seq, k, n;
    if(argc != 4 || !num(argv[1], 65535, &seq)) { a->active = false; return ML_E_ARGS; }
    char kn[16];
    snprintf(kn, sizeof(kn), "%s", argv[2]);
    char *sl = strchr(kn, '/');
    if(!sl) { a->active = false; return ML_E_ARGS; }
    *sl = 0;
    if(!num(kn, 255, &k) || !num(sl + 1, 255, &n) || !k || !n || k > n) { a->active = false; return ML_E_ARGS; }
    if(k == 1) {
        a->active = true;
        a->seq = (uint16_t)seq;
        a->parts = (uint8_t)n;
        a->next = 1;
        a->len = 0;
    } else if(!a->active || a->seq != seq || a->parts != n || a->next != k) {
        a->active = false;
        return ML_E_ORDER;
    }
    const size_t hl = strlen(argv[3]);
    if(hl / 2 > (size_t)(ML_FRAME_MAX - a->len) && !(hl & 1)) { a->active = false; return ML_E_LEN; }
    const int got = ml_unhex(a->buf + a->len, ML_FRAME_MAX - a->len, argv[3]);
    if(got < 0) { a->active = false; return ML_E_HEX; }
    a->len = (uint16_t)(a->len + got);
    a->next++;
    if(k < n) return ML_MORE;
    a->active = false;
    return ML_DONE;
}

static const char *opt(int argc, char **argv, const char *key)
{
    const size_t n = strlen(key);
    for(int i = 1; i < argc; i++)
        if(!strncmp(argv[i], key, n) && argv[i][n] == '=') return argv[i] + n + 1;
    return NULL;
}

int ml_lora_opts(ml_lora *o, int argc, char **argv)
{
    const char *v;
    char *e;
    if((v = opt(argc, argv, "sf"))) {
        const long x = strtol(v, &e, 10);
        if(*e || x < 5 || x > 12) return -1;
        o->sf = (int)x;
    }
    if((v = opt(argc, argv, "bw"))) {
        const double x = strtod(v, &e);
        if(*e) return -1;
        if(fabs(x - 62.5) < 0.6) o->bw_hz = 62500;
        else if(x == 125 || x == 250 || x == 500) o->bw_hz = (int)x * 1000;
        else return -1;
    }
    if((v = opt(argc, argv, "cr"))) {
        const long x = strtol(v, &e, 10);
        if(*e || x < 5 || x > 8) return -1;
        o->cr = (int)x;
    }
    if((v = opt(argc, argv, "sync"))) {
        const long x = strtol(v, &e, 16);
        if(*e || !*v || x < 0 || x > 255) return -1;
        o->sync = (int)x;
    }
    if((v = opt(argc, argv, "pre"))) {
        const long x = strtol(v, &e, 10);
        if(*e || x < 6 || x > 1024) return -1;
        o->pre = (int)x;
    }
    return 0;
}

uint32_t ml_airtime_ms(const ml_lora *o, unsigned len)
{
    if(o->sf < 5 || o->sf > 12 || o->bw_hz <= 0) return 0;
    const double ts = (double)(1u << o->sf) / o->bw_hz;
    const int de = ts >= 0.016 ? 1 : 0;
    const double num_ = 8.0 * len - 4.0 * o->sf + 28 + 16;
    double sym = ceil(num_ / (4.0 * (o->sf - 2 * de)));
    if(sym < 0) sym = 0;
    const double total = (o->pre + 4.25 + 8 + sym * o->cr) * ts;
    return (uint32_t)ceil(total * 1000.0);
}
