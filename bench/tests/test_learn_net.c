/* The Wi-Fi way: the key's proof, and a pull from a made-up 1W on a real
   socket on this PC. */
#include "ln_core.h"
#include "ln_net.h"

#include <process.h>
#include <stdio.h>
#include <string.h>
#include <winsock2.h>

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

static const char KEY[] = "3b1f8a62c4d07e950011223344556677", WRONG[] = "3b1f8a62c4d07e950011223344556678";
static SOCKET lsn;
static uint16_t port;
static unsigned long tab;                       /* 0: an older 1W */
static int rows = 150, acks, mode;              /* mode 1: hangs up on a wrong key, 2: says ER, 3: cut in the middle */

static bool line_in(SOCKET s, char *t, int cap)
{
    int n = 0;
    while (recv(s, t + n, 1, 0) == 1) { if (t[n] == '\n') { t[n] = 0; return true; } if (n < cap - 2) n++; }
    return false;
}
static void out(SOCKET s, const char *t) { for (size_t n = strlen(t), at = 0; at < n; at += 7) send(s, t + at, (int)(n - at < 7 ? n - at : 7), 0); }
static void serve(void *arg)
{
    (void)arg;
    for (;;) {
        char t[200], want[80] = "", say[400];
        const uint8_t c[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 255 };
        uint8_t h[32];
        SOCKET s = accept(lsn, NULL, NULL);
        if (s == INVALID_SOCKET) return;
        out(s, "LEARN 1 0102030405060708090a0b0c0d0e0fff\n");
        uint8_t raw[16];
        for (int i = 0; i < 16; i++) { unsigned v; sscanf(KEY + i * 2, "%2x", &v); raw[i] = (uint8_t)v; }
        ln_hmac(raw, 16, c, 16, h);
        for (int i = 0; i < 32; i++) sprintf(want + i * 2, "%02x", h[i]);
        if (!line_in(s, t, sizeof(t)) || strcmp(t, want)) { if (mode == 2) out(s, "ER wrong key\n"); closesocket(s); continue; }
        out(s, "{\"v\":1,\"t\":\"node\",\"node\":\"HILL\",\"fw\":\"0.9\",\"boot\":3,\"seq\":150}\n");
        while (line_in(s, t, sizeof(t))) {
            unsigned long a, b, k = 0;
            if (!strncmp(t, "learn ack", 9)) { acks++; out(s, "{\"v\":1,\"t\":\"end\",\"seq\":150,\"more\":0}\n"); continue; }
            if (sscanf(t, "learn db %lu %lu", &a, &b) != 2) break;
            for (; k < b && a < (unsigned)rows; k++, a++) {
                sprintf(say, "{\"v\":1,\"t\":\"sig\",\"seq\":%lu,\"id\":\"%08lx\",\"hz\":433920000}\n", a + 1, a + 1);
                out(s, say);
                if (mode == 3 && a == 70) { closesocket(s); break; }
            }
            sprintf(say, "{\"v\":1,\"t\":\"end\",\"seq\":%lu,\"more\":%d", a < (unsigned)rows ? a : tab ? a : (unsigned long)rows, a < (unsigned)rows);
            if (tab) sprintf(say + strlen(say), ",\"tab\":\"%08lx\"", tab);
            strcat(say, "}\n");
            out(s, say);
        }
        closesocket(s);
    }
}

int main(void)
{
    /* RFC 4231, cases 1, 2 and 6 */
    uint8_t h[32];
    char big[132], hex[65];
#define HEX() do { for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", h[i]); } while (0)
    ln_hmac((const uint8_t *)"\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b", 20, (const uint8_t *)"Hi There", 8, h); HEX();
    CHECK(!strcmp(hex, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    ln_hmac((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, h); HEX();
    CHECK(!strcmp(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    memset(big, 0xaa, 131); big[131] = 0;
    ln_hmac((const uint8_t *)big, 131, (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First", 54, h); HEX();
    CHECK(!strcmp(hex, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));

    CHECK(ln_private("192.168.1.20") && ln_private("10.0.0.1") && ln_private("172.16.0.9") && ln_private("172.31.255.255"));
    CHECK(!ln_private("172.32.0.1") && !ln_private("8.8.8.8") && !ln_private("192.168.1") && !ln_private("192.168.1.1.") && !ln_private("192.168.1.256") && !ln_private("") && !ln_private("0192.168.1.1"));

    char clean[LN_KEY];
    CHECK(ln_key_clean("3B1F 8A62-C4D0:7E95 0011 2233 4455 6677", clean) && !strcmp(clean, KEY));
    CHECK(!ln_key_clean("3b1f", clean) && !ln_key_clean("", clean) && !ln_key_clean("3b1f8a62c4d07e9500112233445566770", clean) && !ln_key_clean("3b1f8a62c4d07e95001122334455667x", clean));

    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int al = sizeof(a);
    lsn = socket(AF_INET, SOCK_STREAM, 0);
    bind(lsn, (struct sockaddr *)&a, sizeof(a));
    listen(lsn, 2);
    getsockname(lsn, (struct sockaddr *)&a, &al);
    port = ntohs(a.sin_port);
    _beginthread(serve, 0, NULL);

    static char buf[30000];
    static ln_store_t s;
    size_t got;
    ln_talk_t t = { .key = KEY, .ack = { 7, 8 }, .acks = 2 };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_OK && t.top == 150 && acks == 2);
    ln_msg_t m;
    for (char *p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) if (ln_parse(p, &m) == LN_SIG) ln_put(&s, &m);
    CHECK(s.n == 150 && got > 5000);
    t = (ln_talk_t){ .key = KEY, .from = 150 };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_OK && !got && t.top == 150);
    t = (ln_talk_t){ .key = KEY, .from = 900 };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_RESTART);
    t = (ln_talk_t){ .key = WRONG };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_KEY && !got);
    mode = 2;
    t = (ln_talk_t){ .key = WRONG };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_KEY && !got);
    /* A full buffer keeps what fits and goes on from the last whole page. */
    mode = 0;
    int pulls = 0;
    uint32_t from = 0;
    memset(&s, 0, sizeof(s));
    for (ln_net_t e = LN_NET_MORE; e == LN_NET_MORE && pulls < 9; pulls++) {
        t = (ln_talk_t){ .key = KEY, .from = from };
        e = ln_net_pull("127.0.0.1", port, &t, buf, 6000, &got);
        from = t.top;
        for (char *p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) if (ln_parse(p, &m) == LN_SIG) ln_put(&s, &m);
    }
    CHECK(s.n == 150 && from == 150 && pulls == 2);
    /* Its table is a new one: known by the number alone, its count is above ours. */
    tab = 0x5f3a01bc;
    t = (ln_talk_t){ .key = KEY, .from = 100 };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_OK && t.tab == tab && t.top == 150);
    t = (ln_talk_t){ .key = KEY, .from = 100, .tab = 0x5f3a01bc };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_OK && t.top == 150);
    t = (ln_talk_t){ .key = KEY, .from = 100, .tab = 0x99, .ack = { 7 }, .acks = 1 };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_RESTART && t.tab == tab);
    tab = 0;
    t = (ln_talk_t){ .key = KEY, .from = 100, .tab = 0x99 };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_OK && t.tab == 0x99);
    mode = 3;
    t = (ln_talk_t){ .key = KEY };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_CUT);
    closesocket(lsn);
    t = (ln_talk_t){ .key = KEY };
    CHECK(ln_net_pull("127.0.0.1", port, &t, buf, sizeof(buf), &got) == LN_NET_AWAY);
    CHECK(ln_net_pull("8.8.8.8", port, &t, buf, sizeof(buf), &got) == LN_NET_AWAY);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
