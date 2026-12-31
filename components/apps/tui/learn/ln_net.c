#include "ln_net.h"
#include "ln_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "lwip/sockets.h"
#include "mbedtls/sha256.h"
#define SHA(p, n, out) mbedtls_sha256(p, n, out, 0)
#else
#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif
#include "../party/party_proto.h"
#define SHA(p, n, out) party_sha256(p, n, out)
#endif

void ln_hmac(const uint8_t *key, size_t k, const uint8_t *msg, size_t n, uint8_t out[32])
{
    uint8_t b[64 + 64], pad[64] = { 0 };
    if (n > 64) n = 64;
    if (k > 64) SHA(key, k, pad);
    else memcpy(pad, key, k);
    for (int i = 0; i < 64; i++) b[i] = pad[i] ^ 0x36;
    memcpy(b + 64, msg, n);
    SHA(b, 64 + n, out);
    for (int i = 0; i < 64; i++) b[i] = pad[i] ^ 0x5c;
    memcpy(b + 64, out, 32);
    SHA(b, 64 + 32, out);
}

bool ln_private(const char *ip)
{
    unsigned v[4];
    int k = 0;
    for (int i = 0; i < 4; i++) {
        unsigned x = 0, d = 0;
        for (; ip[k] >= '0' && ip[k] <= '9' && d < 4; k++, d++) x = x * 10 + (unsigned)(ip[k] - '0');
        if (!d || d > 3 || x > 255 || ip[k] != (i < 3 ? '.' : 0)) return false;
        v[i] = x;
        k++;
    }
    return v[0] == 10 || v[0] == 127 || (v[0] == 192 && v[1] == 168) || (v[0] == 172 && v[1] >= 16 && v[1] < 32) || (v[0] == 169 && v[1] == 254);
}

bool ln_key_clean(const char *typed, char out[LN_KEY])
{
    int k = 0;
    for (const char *p = typed; *p; p++) {
        const char c = *p >= 'A' && *p <= 'F' ? (char)(*p + 32) : *p;
        if (c == ' ' || c == '-' || c == ':') continue;
        if (k == LN_KEY - 1 || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        out[k++] = c;
    }
    out[k] = 0;
    return k == LN_KEY - 1;
}

static void sixteen(const char *hex, uint8_t out[16])
{
    for (int i = 0; i < 16; i++) {
        const char h[3] = { hex[i * 2], hex[i * 2 + 1], 0 };
        out[i] = (uint8_t)strtoul(h, NULL, 16);
    }
}

/* The last sixteen bytes in hex on the line, whatever stands before them. */
static bool challenge(const char *line, uint8_t out[16])
{
    size_t n = strlen(line), k = 0;
    while (n && (line[n - 1] == ' ' || line[n - 1] == '\r')) n--;
    while (k < n && strchr("0123456789abcdefABCDEF", line[n - 1 - k])) k++;
    if (k != 32) return false;
    sixteen(line + n - 32, out);
    return true;
}

ln_talk_say_t ln_talk(ln_talk_t *t, const char *line, char *out, size_t cap)
{
    ln_msg_t m;
    uint8_t c[16], key[16], h[32];
    out[0] = 0;
    if (!t->proved) {
        if (!challenge(line, c)) return LN_TALK_GO;
        if (strlen(t->key) != LN_KEY - 1) return LN_TALK_KEY;
        sixteen(t->key, key);
        ln_hmac(key, sizeof(key), c, sizeof(c), h);
        int k = 0;
        for (int i = 0; i < 32; i++) k += snprintf(out + k, cap - (size_t)k, "%02x", h[i]);
        for (int i = 0; i < t->acks; i++) k += snprintf(out + k, cap - (size_t)k, "\nlearn ack %08lx", (unsigned long)t->ack[i]);
        snprintf(out + k, cap - (size_t)k, "\nlearn db %lu 64\n", (unsigned long)t->from);
        t->proved = true;
        t->skip = t->acks;
        t->top = t->from;
        return LN_TALK_GO;
    }
    const ln_kind_t k = ln_parse(line, &m);
    if (k == LN_BAD || k == LN_OTHER) {
        if (!t->spoke && !strncmp(line, "ER", 2)) return LN_TALK_KEY;
        t->spoke |= line[0] == '{';     /* who it is: the key was right */
        return LN_TALK_GO;
    }
    t->spoke = true;
    if (k != LN_END) {
        if ((k == LN_SIG || k == LN_GONE) && m.row.seq > t->top) t->top = m.row.seq;
        return LN_TALK_KEEP;
    }
    if (t->skip) { t->skip--; return LN_TALK_GO; }
    const bool other = m.tab && t->tab && m.tab != t->tab;
    if (m.tab) t->tab = m.tab;
    if (other || m.seq < t->from) return LN_TALK_RESTART;
    if (m.more && t->top > t->from) {
        t->from = t->top;
        snprintf(out, cap, "learn db %lu 64\n", (unsigned long)t->from);
        return LN_TALK_GO;
    }
    if (!m.more) t->top = m.seq;
    return LN_TALK_DONE;
}

#ifdef _WIN32
#define shut closesocket
#else
#define shut close
#endif

static int dial(const char *ip, uint16_t port)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    a.sin_addr.s_addr = inet_addr(ip);
    const int s = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) return -1;
#ifdef _WIN32
    const DWORD wait = 1500;
#else
    const struct timeval wait = { .tv_sec = 6 };
#endif
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const void *)&wait, sizeof(wait));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const void *)&wait, sizeof(wait));  /* the connect too, on lwIP */
    if (!connect(s, (struct sockaddr *)&a, sizeof(a))) return s;
    shut(s);
    return -1;
}

ln_net_t ln_net_pull(const char *ip, uint16_t port, ln_talk_t *t, char *buf, size_t cap, size_t *got)
{
    char in[256], line[LN_LINE], out[1024];
    size_t n = 0;
    ln_net_t end = LN_NET_CUT;
    *got = 0;
    if (!ln_private(ip)) return LN_NET_AWAY;
    const int s = dial(ip, port);
    if (s < 0) return LN_NET_AWAY;
    for (bool on = true; on; ) {
        const int k = (int)recv(s, in, sizeof(in), 0);
        if (k <= 0) break;
        for (int i = 0; i < k && on; i++) {
            if (in[i] != '\n') { if (n < sizeof(line)) line[n++] = in[i]; continue; }
            const bool whole = n < sizeof(line);
            line[whole ? n : 0] = 0;
            n = 0;
            if (!whole) continue;
            const ln_talk_say_t w = ln_talk(t, line, out, sizeof(out));
            const size_t l = strlen(line);
            if (w == LN_TALK_KEEP) {
                if (*got + l + 2 > cap) { end = LN_NET_MORE; t->top = t->from; on = false; break; }
                memcpy(buf + *got, line, l);
                buf[*got + l] = '\n';
                *got += l + 1;
            }
            if (w == LN_TALK_DONE) { end = LN_NET_OK; on = false; }
            if (w == LN_TALK_KEY) { end = LN_NET_KEY; on = false; }
            if (w == LN_TALK_RESTART) { end = LN_NET_RESTART; on = false; }
            if (out[0] && send(s, out, (int)strlen(out), 0) != (int)strlen(out)) on = false;
        }
    }
    shut(s);
    buf[*got] = 0;
    /* It hung up on the answer: that is how a wrong key looks. */
    return end == LN_NET_CUT && t->proved && !t->spoke ? LN_NET_KEY : end;
}
