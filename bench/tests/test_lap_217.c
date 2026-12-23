/* API 2.17: a server (the owner's answer, callers, finish), the keyboard
   chips' registers (what passes, what never does), and the map calls where
   there is no map. The map itself is app-sdk/tests/test_api217.py. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#define main phase1_unused_main
#include "test_lap_phase1.c"
#undef main
#include "ls_lap_radio_io.h"
#include "ls_lap_kit.h"
#include "ls_lap_net.h"
#include "ls_mixrf.h"
#include "ls_mixrf_raw.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/stat.h>
#define closesocket close
#define MKDIR(p) mkdir(p, 0755)
#endif

void ls_mixrf_sim_reset(void);
static uint32_t ms = 50000;
static unsigned epoch;
static void session(unsigned caps) {
    ls_lap_api_begin("serve", ++epoch, ms); ls_lap_sys_begin();
    ls_lap_net_begin(caps & LAP_CAP_NETWORK);
    ls_lap_api_callback(true);
    lap_app_t app = {.id = "serve", .flags = caps};
    ls_lap_radio_begin(&app);
}
static void nap(void) {
#ifdef _WIN32
    Sleep(2);
#else
    usleep(2000);
#endif
}
#define UNTIL(what) do { int tries_ = 0; while (!(what)) { assert(tries_++ < 1500); ls_lap_net_service(); nap(); } } while (0)

static int dial(int port) {
    int s = (int)socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((unsigned short)port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return connect(s, (struct sockaddr *)&a, sizeof(a)) ? -1 : s;
}
static int serve(int port, int yes) {
    int l = lap_tcp_listen(port);
    assert(l > 0 && lap_tcp_state(l) == LAP_TCP_PENDING);
    assert(lap_tcp_accept(l, NULL, 0) == LAP_NET_EAGAIN);
    assert(lap_tcp_listen(port + 1) == LAP_NET_EBUSY);       /* one question at a time */
    assert(ls_lap_dialog_answer(NULL, yes, false));
    return l;
}

static void server(void) {
    session(0);
    assert(lap_tcp_listen(18217) == LAP_NET_EACCES);
    end();
    session(LAP_CAP_NETWORK);
    assert(lap_tcp_listen(80) == LAP_NET_EINVAL && lap_tcp_listen(65536) == LAP_NET_EINVAL);
    /* No is no, and nothing listens. */
    int l = serve(18217, 0);
    assert(lap_tcp_state(l) == LAP_NET_EACCES && lap_tcp_accept(l, NULL, 0) == LAP_NET_EACCES);
    ls_lap_net_service();
    assert(dial(18217) < 0);
    lap_tcp_close(l);
    ls_lap_net_service();

    l = serve(18217, 1);
    UNTIL(lap_tcp_state(l) == LAP_TCP_LISTENING);
    int again = lap_tcp_listen(18217);                        /* asked once a launch */
    assert(again > 0);
    UNTIL(lap_tcp_state(again) != LAP_TCP_PENDING);
    assert(lap_tcp_state(again) == LAP_NET_EBUSY);            /* the port is taken */
    lap_tcp_close(again);

    char ip[16] = "", b[128];
    assert(lap_tcp_accept(l, (char *)1, 16) == LAP_NET_EINVAL);
    int s = dial(18217), c;
    assert(s >= 0);
    UNTIL((c = lap_tcp_accept(l, ip, sizeof(ip))) != LAP_NET_EAGAIN);
    assert(c > 0 && c != l && !strcmp(ip, "127.0.0.1"));
    assert(lap_tcp_state(c) == LAP_TCP_CONNECTED && lap_tcp_accept(l, NULL, 0) == LAP_NET_EAGAIN);
    assert(send(s, "GET /", 5, 0) == 5);
    int n;
    UNTIL((n = lap_tcp_recv(c, b, sizeof(b))) != LAP_NET_EAGAIN);
    assert(n == 5 && !memcmp(b, "GET /", 5));

    /* finish: every queued byte arrives, then the end. */
    char big[4000], in[4000];
    for (int i = 0; i < 4000; i++) big[i] = (char)(i * 7);
    n = lap_tcp_send(c, big, sizeof(big));
    assert(n > 0 && lap_tcp_unsent(c) == n);
    lap_tcp_finish(c);
    assert(lap_tcp_send(c, b, 1) == LAP_NET_EOF);
    for (int i = 0; i < 20; i++) { ls_lap_net_service(); nap(); }
    int got = 0, r;
    while ((r = recv(s, in + got, sizeof(in) - got, 0)) > 0) got += r;
    assert(r == 0 && got == n && !memcmp(in, big, got));
    closesocket(s);
    UNTIL(lap_tcp_state(c) == LAP_NET_EINVAL);

    /* Five at once; the sixth waits its turn in the listener's queue. */
    int out[6], in5[5];
    for (int i = 0; i < 6; i++) { assert((out[i] = dial(18217)) >= 0); ls_lap_net_service(); }
    for (int i = 0; i < 5; i++) UNTIL((in5[i] = lap_tcp_accept(l, NULL, 0)) > 0);
    for (int i = 0; i < 10; i++) { ls_lap_net_service(); nap(); }
    assert(lap_tcp_accept(l, NULL, 0) == LAP_NET_EAGAIN && lap_tcp_listen(18218) == LAP_NET_EBUSY);
    lap_tcp_close(in5[2]);
    UNTIL((in5[2] = lap_tcp_accept(l, NULL, 0)) > 0);

    /* The app closes: everybody is let go and the port is free again. */
    end();
    for (int i = 0; i < 5; i++) { ls_lap_net_service(); nap(); }
    for (int i = 0; i < 6; i++) { while ((r = recv(out[i], b, sizeof(b), 0)) > 0) {} closesocket(out[i]); }
    assert(dial(18217) < 0);
    session(LAP_CAP_NETWORK);                                 /* a new launch asks again */
    l = serve(18217, 1);
    UNTIL(lap_tcp_state(l) == LAP_TCP_LISTENING);
    end();
    for (int i = 0; i < 5; i++) ls_lap_net_service();
}

#define B(...) (const uint8_t[]){__VA_ARGS__}, (int)sizeof((const uint8_t[]){__VA_ARGS__})
static int xfer(unsigned radio, const uint8_t *tx, int n, uint8_t *rx) {
    const int t = lap_mixrf_spi(radio, tx, n);
    if (t <= 0) return t;
    int r;
    while ((r = lap_mixrf_spi_result(t, rx, LAP_MIXRF_SPI_MAX)) == LAP_RX_EAGAIN) {}
    assert(lap_mixrf_spi_result(t, rx, LAP_MIXRF_SPI_MAX) == LAP_RX_EIO);     /* once */
    return r;
}
static void chips(void) {
    uint8_t rx[LAP_MIXRF_SPI_MAX];
    session(0);
    assert(lap_mixrf_spi(LAP_MIXRF_SUBGHZ, B(0xf1, 0)) == LAP_RX_EACCES && lap_mixrf_spi_result(1, rx, 4) == LAP_RX_EACCES);
    end();
    session(LAP_CAP_RADIO_RX);
    assert(lap_mixrf_spi(LAP_MIXRF_SUBGHZ, B(0xf1, 0)) == LAP_RX_EBUSY);     /* not started */
    assert(lap_mixrf_listen(433920000, false, NULL) == 0);
    assert(lap_mixrf_spi(LAP_MIXRF_24G, B(0x05, 0)) == LAP_RX_EBUSY);
    assert(lap_mixrf_spi(3, B(0xf1, 0)) == LAP_RX_ERANGE && lap_mixrf_spi(LAP_MIXRF_SUBGHZ, B(0xf1, 0)) > 0);
    assert(lap_mixrf_spi(LAP_MIXRF_SUBGHZ, (const uint8_t *)1, 2) == LAP_RX_EINVAL);
    lap_mixrf_stop(LAP_MIXRF_ALL);
    assert(lap_mixrf_listen(433920000, false, NULL) == 0);
    assert(xfer(LAP_MIXRF_SUBGHZ, B(0xf1, 0), rx) == 2 && rx[1] == 0x14);
    assert(xfer(LAP_MIXRF_SUBGHZ, B(0xcd, 0, 0, 0), rx) == 4);
    const uint32_t word = (uint32_t)rx[1] << 16 | rx[2] << 8 | rx[3];
    assert(llabs((long long)word * 26000000 / 65536 - 433920000) < 400);
    assert(xfer(LAP_MIXRF_SUBGHZ, B(0x0b, 0x08), rx) == 2 && xfer(LAP_MIXRF_SUBGHZ, B(0x8b, 0), rx) == 2 && rx[1] == 0x08);

    int t[8];
    for (int i = 0; i < 8; i++) assert((t[i] = lap_mixrf_spi(LAP_MIXRF_SUBGHZ, B(0x80, 0))) > 0);
    assert(lap_mixrf_spi(LAP_MIXRF_SUBGHZ, B(0x80, 0)) == LAP_RX_EAGAIN);
    lap_mixrf_stop(LAP_MIXRF_SUBGHZ);
    assert(lap_mixrf_spi_result(t[0], rx, 4) == LAP_RX_EIO);
    end();
}
/* Every header byte with every value, one register at a time: nothing gets
   through that keys a transmitter or loads something to send. */
static void never_transmits(void) {
    for (int h = 0; h < 256; h++) for (int v = 0; v < 256; v++) {
        const uint8_t b[3] = {(uint8_t)h, (uint8_t)v, 0};
        for (unsigned n = 1; n <= 3; n++) {
            if (mixrf_raw_cc(b, n)) {
                const int reg = h & 0x3f, strobe = reg >= 0x30 && reg < 0x3e && !(h & 0x40);
                assert(!(strobe && (reg == 0x31 || reg == 0x35 || reg == 0x38 || reg == 0x39)));
                assert(!(strobe && n > 1) && !(!strobe && n == 1));
                if (!(h & 0x80) && !strobe) {
                    assert(reg > 2 && reg < 0x2f && reg != 0x22);
                    if (reg == 0x17) assert((v & 0x0c) == 0 || (v & 0x0c) == 0x0c);
                }
            }
            if (mixrf_raw_nrf(b, n)) {
                assert(h != 0xa0 && h != 0xb0 && h != 0xe3 && h != 0x50 && (h & 0xf8) != 0xa8);
                if (h == 0x20) assert(v & 1);
                if (h == 0x21 || h == 0x3c || h == 0x3d) assert(!v);
                if (h == 0x26) assert(!(v & 0x90) && (v & 6) == 6);
                assert(h != 0x30);
            }
            if (mixrf_raw_nfc(b, n)) {
                assert(h < 0xc0 || h == 0xfb);
                assert(h != 0x80 && h != 0xa0 && h != 0xa8 && h != 0xac);
                if (h < 0x40) assert((h >= 0x0b && h <= 0x0e) || h == 0x2a || h == 0x2b);
                if (h == 0xfb) assert((v & 0xc0) == 0x40);
            }
        }
    }
    /* A burst that runs into something it may not touch. */
    assert(!mixrf_raw_cc(B(0x55, 0, 0, 0x34)) && !mixrf_raw_cc(B(0x61, 0, 0x17)) && mixrf_raw_cc(B(0x4d, 0x10, 0xb0, 0x71)));
    assert(!mixrf_raw_cc(B(0x0b, 6, 0x35)) && !mixrf_raw_cc(B(0xf4, 0, 0x35)) && !mixrf_raw_cc(B(0x7f, 1)) && !mixrf_raw_cc(B(0x7e, 1)));
    assert(!mixrf_raw_nfc(B(0x0e, 0, 0)) && !mixrf_raw_nfc(B(0x29, 0, 0)) && !mixrf_raw_nfc(B(0x7f, 0, 0)));
}
static void nomap(void) {
    session(0);
    double deg = -1;
    assert(!lap_map_last(NULL, NULL) && !lap_map_cell(0, 0, NULL, NULL) && !lap_map_at(0, 0, NULL));
    assert(lap_map_draw(0, 0, 20, 10, 41, -81, 9, 0, NULL) == LAP_RX_EINVAL);         /* not in draw() */
    (void)lap_geo_range(41, -81, 42, -81, &deg);
    lap_map_path(NULL, 2, 7, 0); lap_map_ring(0, 0, 10, 7, 0);
    end();
}

int main(void) {
    MKDIR("lap-sd-217");
    ls_mixrf_sim_reset();
    never_transmits(); chips(); server(); nomap();
    puts("API 2.17 PASS");
    return 0;
}
