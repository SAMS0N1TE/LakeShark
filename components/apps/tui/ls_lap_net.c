#include "ls_lap_context.h"
/* Bounded TCP for LAP, out and (API 2.17) in. App callbacks never enter the socket stack.
 * Rings are single producer/single consumer; publishing their counters hands
 * bytes to the other task. DNS callbacks never retain app memory. */
#include "ls_lap_net.h"
#include "ls_lap_api.h"
#include "ls_lap_kit.h"
#include <stdatomic.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"
#include <fcntl.h>
#define SOCKET_CLOSE close
typedef int net_fd;
#elif defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define SOCKET_CLOSE closesocket
typedef SOCKET net_fd;
#else
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#define SOCKET_CLOSE close
typedef int net_fd;
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif

#define SLOTS 6
#define RING 4096u
enum { FREE, QUEUED, RESOLVING, CONNECTING, READY,
       CLAIMED, ASKING, BINDING, LISTENING };     /* a slot being filled in; the owner's answer; a server */
typedef struct {
    unsigned char bytes[RING];
    atomic_uint head, tail;
} ring_t;
typedef struct {
    atomic_int state;
    atomic_bool cancel, dns_pending;
    atomic_bool fresh, last;   /* came in and nobody took it yet; close once all is sent */
    int parent, ask;           /* the listener it came in on; the owner's question */
    uint32_t closing;
    atomic_int dns_result;
    unsigned serial, generation;
    char host[254];
    uint16_t port;
    uint32_t timeout, started;
    struct sockaddr_in addr;
    net_fd fd;                 /* worker only */
    ring_t tx, rx;
} connection;
EXT_RAM_BSS_ATTR static connection p4_sockets_slots[LS_LAP_CONTEXTS][SLOTS];
#define p4_sockets (p4_sockets_slots[ls_lap_context_index()])

static unsigned p4_generation_slots[LS_LAP_CONTEXTS]  = { [0 ... LS_LAP_CONTEXTS-1] = 1 };
static atomic_uint serial;
#define p4_generation (p4_generation_slots[ls_lap_context_index()])

static LS_LAP_POOL bool p4_permitted_slots[LS_LAP_CONTEXTS];
#define p4_permitted (p4_permitted_slots[ls_lap_context_index()])

bool ls_lap_net_allowed(void) { return p4_permitted; }
static atomic_uint local_ip;
static void (*wake_io)(void);
static uint32_t clock_ms(void) {
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
    return (uint32_t)(esp_timer_get_time() / 1000);
#elif defined(_WIN32)
    /* Host bench only. GetTickCount moves in 10-16 ms steps, so a 1 ms
       timeout could still read 0 ms elapsed after a 5 ms wait. */
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    return (uint32_t)((uint64_t)t.QuadPart * 1000 / (uint64_t)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000);
#endif
}
void ls_lap_net_set_wake(void (*wake)(void)) { wake_io = wake; }
static LS_LAP_POOL bool p4_serving_slots[LS_LAP_CONTEXTS];    /* the owner said yes, for this launch */
#define p4_serving (p4_serving_slots[ls_lap_context_index()])
void ls_lap_net_end(void) {
    p4_permitted = p4_serving = false;
    ++p4_generation;
    for (unsigned i = 0; i < SLOTS; ++i)
        if (atomic_load(&p4_sockets[i].state) != FREE) atomic_store(&p4_sockets[i].cancel, true);
    if (wake_io) wake_io();
}
void ls_lap_net_begin(bool allowed) {
    ls_lap_net_end();
    p4_permitted = allowed;
}
static connection *lookup(int handle) {
    if (!ls_lap_api_inside() || !p4_permitted || handle < 0) return NULL;
    connection *c = &p4_sockets[(unsigned)handle % SLOTS];
    if (atomic_load(&c->state) == FREE || c->generation != p4_generation ||
        c->serial != (unsigned)handle / SLOTS || atomic_load(&c->cancel)) return NULL;
    return c;
}
int lap_net_status(lap_net_status_t *out) {
    if (!ls_lap_api_inside() || !ls_lap_api_readable(out, sizeof(*out))) return LAP_NET_EINVAL;
    memset(out, 0, sizeof(*out));
    uint32_t ip = atomic_load(&local_ip);
    out->connected = ip != 0;
    out->allowed = p4_permitted;
    const unsigned char *b = (const unsigned char *)&ip;
    if (ip) snprintf(out->ip, sizeof(out->ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (wake_io) wake_io();
    return 0;
}
/* The worker takes slots too, for callers: only one of them gets it. */
static connection *slot(void) {
    for (unsigned i = 0; i < SLOTS; ++i) {
        int was = FREE;
        connection *c = &p4_sockets[i];
        if (!atomic_compare_exchange_strong(&c->state, &was, CLAIMED)) continue;
        c->serial = atomic_fetch_add(&serial, 1) % 0x1fffffff + 1;
        c->started = clock_ms();
        c->fd = (net_fd)-1;
        c->parent = -1;
        c->closing = 0;
        atomic_store(&c->fresh, false); atomic_store(&c->last, false);
        atomic_store(&c->dns_pending, false);
        atomic_store(&c->dns_result, 0);
        atomic_store(&c->tx.head, 0); atomic_store(&c->tx.tail, 0);
        atomic_store(&c->rx.head, 0); atomic_store(&c->rx.tail, 0);
        return c;
    }
    return NULL;
}
static int handle_of(const connection *c) { return (int)(c->serial * SLOTS + (unsigned)(c - p4_sockets)); }
int lap_tcp_connect(const char *host, int port, uint32_t timeout_ms) {
    if (!ls_lap_api_inside()) return LAP_NET_EINVAL;
    if (!p4_permitted) return LAP_NET_EACCES;
    /* Validate each byte before reading it: no string function on a foreign pointer. */
    if (!host) return LAP_NET_EINVAL;
    size_t n = 0;
    for (; n < sizeof(p4_sockets[0].host); ++n) {
        if (!ls_lap_api_readable(host, n + 1)) return LAP_NET_EINVAL;
        if (!host[n]) break;
        if ((unsigned char)host[n] <= 32 || (unsigned char)host[n] >= 127) return LAP_NET_EINVAL;
    }
    if (!n || n == sizeof(p4_sockets[0].host) || port < 1 || port > 65535 ||
        timeout_ms < 1 || timeout_ms > 30000) return LAP_NET_EINVAL;
    connection *c = slot();
    if (!c) return LAP_NET_EBUSY;
    c->generation = p4_generation;
    memcpy(c->host, host, n + 1);
    c->port = (uint16_t)port;
    c->timeout = timeout_ms;
    atomic_store(&c->cancel, false);
    atomic_store(&c->state, QUEUED);
    if (wake_io) wake_io();
    return handle_of(c);
}
/* ---- API 2.17: a server ----
   The board asks its owner, in its own dialog, before the first port opens:
   an app cannot answer for him, and one that takes the answer away gets none. */
int lap_tcp_listen(int port) {
    if (!ls_lap_api_inside()) return LAP_NET_EINVAL;
    if (!p4_permitted) return LAP_NET_EACCES;
    if (port < 1024 || port > 65535) return LAP_NET_EINVAL;
    connection *c = slot();
    if (!c) return LAP_NET_EBUSY;
    c->ask = 0;
    if (!p4_serving) {
        c->ask = ls_lap_dialog_serve(port);
        if (c->ask < 0) {                    /* another dialog is up, or no screen to ask on */
            atomic_store(&c->state, FREE);
            return LAP_NET_EBUSY;
        }
    }
    c->generation = p4_generation;
    c->port = (uint16_t)port;
    atomic_store(&c->cancel, false);
    atomic_store(&c->state, c->ask ? ASKING : BINDING);
    if (wake_io) wake_io();
    return handle_of(c);
}
static void answered(connection *c) {
    int yes = 0;
    const int got = lap_dialog_poll(c->ask, NULL, 0, &yes);
    if (!got) return;
    if (got == 1 && yes == 1) { p4_serving = true; atomic_store(&c->state, BINDING); }
    else atomic_store(&c->state, LAP_NET_EACCES);
    if (wake_io) wake_io();
}
int lap_tcp_accept(int listener, char *ip, size_t cap) {
    connection *l = lookup(listener);
    if (!l || (cap && !ls_lap_api_readable(ip, cap))) return LAP_NET_EINVAL;
    if (atomic_load(&l->state) == ASKING) answered(l);
    const int s = atomic_load(&l->state);
    if (s < 0) return s;
    if (s != LISTENING) return LAP_NET_EAGAIN;
    for (unsigned i = 0; i < SLOTS; ++i) {
        connection *c = &p4_sockets[i];
        const int now = atomic_load(&c->state);
        if (c->parent != listener || now == FREE || now == CLAIMED || atomic_load(&c->cancel) || !atomic_load(&c->fresh)) continue;
        atomic_store(&c->fresh, false);
        if (cap) {
            const unsigned char *b = (const unsigned char *)&c->addr.sin_addr;
            snprintf(ip, cap, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        }
        return handle_of(c);
    }
    return LAP_NET_EAGAIN;
}
void lap_tcp_finish(int handle) {
    connection *c = lookup(handle);
    if (c) { atomic_store(&c->last, true); if (wake_io) wake_io(); }
}
int lap_tcp_unsent(int handle) {
    connection *c = lookup(handle);
    return c ? (int)(atomic_load(&c->tx.head) - atomic_load(&c->tx.tail)) : LAP_NET_EINVAL;
}
int lap_tcp_state(int handle) {
    connection *c = lookup(handle);
    if (!c) return LAP_NET_EINVAL;
    if (atomic_load(&c->state) == ASKING) answered(c);
    int s = atomic_load(&c->state);
    return s == READY ? LAP_TCP_CONNECTED : s == LISTENING ? LAP_TCP_LISTENING : s < 0 ? s : LAP_TCP_PENDING;
}
int lap_tcp_send(int handle, const void *buf, size_t len) {
    connection *c = lookup(handle);
    if (!c || len > RING || (len && !ls_lap_api_readable(buf, len))) return LAP_NET_EINVAL;
    int s = atomic_load(&c->state);
    if (atomic_load(&c->last)) return LAP_NET_EOF;
    if (s != READY) return s < 0 ? s : LAP_NET_EAGAIN;
    unsigned head = atomic_load(&c->tx.head), tail = atomic_load(&c->tx.tail);
    size_t n = RING - (head - tail);
    if (n > len) n = len;
    const unsigned char *p = buf;
    for (size_t i = 0; i < n; ++i) c->tx.bytes[(head + i) % RING] = p[i];
    atomic_store(&c->tx.head, head + (unsigned)n);
    if (wake_io && n) wake_io();
    return n ? (int)n : len ? LAP_NET_EAGAIN : 0;
}
int lap_tcp_recv(int handle, void *buf, size_t len) {
    connection *c = lookup(handle);
    if (!c || len > RING || (len && !ls_lap_api_readable(buf, len))) return LAP_NET_EINVAL;
    if (!len) return 0;
    unsigned head = atomic_load(&c->rx.head), tail = atomic_load(&c->rx.tail);
    size_t n = head - tail;
    if (n > len) n = len;
    unsigned char *p = buf;
    for (size_t i = 0; i < n; ++i) p[i] = c->rx.bytes[(tail + i) % RING];
    atomic_store(&c->rx.tail, tail + (unsigned)n);
    if (n) return (int)n;
    int s = atomic_load(&c->state);
    return s == LAP_NET_EOF ? 0 : s < 0 ? s : LAP_NET_EAGAIN;
}
void lap_tcp_close(int handle) {
    connection *c = lookup(handle);
    if (!c) return;
    if (atomic_load(&c->state) == ASKING) lap_dialog_cancel(c->ask);
    atomic_store(&c->cancel, true);
    for (unsigned i = 0; i < SLOTS; ++i)     /* callers nobody took go with their listener */
        if (p4_sockets[i].parent == handle && atomic_load(&p4_sockets[i].fresh)) atomic_store(&p4_sockets[i].cancel, true);
    if (wake_io) wake_io();
}
static bool again(void) {
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EALREADY;
#endif
}
static void finish(connection *c, int state) {
    if (c->fd != (net_fd)-1) { SOCKET_CLOSE(c->fd); c->fd = (net_fd)-1; }
    if (state == FREE) { c->parent = -1; atomic_store(&c->cancel, false); }
    atomic_store(&c->state, state);
}
#if (defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)) || defined(LS_LAP_NET_TEST_DNS)
static void dns_publish(void *arg, uint32_t addr) {
    connection *c = arg;
    if (addr) c->addr.sin_addr.s_addr = addr;
    atomic_store(&c->dns_result, addr ? 1 : -1);
    atomic_store(&c->dns_pending, false); /* final access to this slot */
}
#endif
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
/* Runs on tcpip task. Storage cannot be reused until pending becomes false. */
static void dns_done(const char *name, const ip_addr_t *ip, void *arg) {
    (void)name;
    dns_publish(arg, ip && IP_IS_V4(ip) ? ip4_addr_get_u32(ip_2_ip4(ip)) : 0);
}
static void dns_start(void *arg) {
    connection *c = arg;
    if (atomic_load(&c->cancel) || atomic_load(&c->state) != RESOLVING) {
        dns_done(NULL, NULL, c); return;
    }
    ip_addr_t ip;
    err_t e = dns_gethostbyname(c->host, &ip, dns_done, c);
    if (e != ERR_INPROGRESS) dns_done(NULL, e == ERR_OK ? &ip : NULL, c);
}
#endif
static void resolve(connection *c) {
    memset(&c->addr, 0, sizeof(c->addr));
    c->addr.sin_family = AF_INET;
    c->addr.sin_port = htons(c->port);
    atomic_store(&c->state, RESOLVING);
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
    atomic_store(&c->dns_pending, true);
    if (tcpip_callback(dns_start, c) != ERR_OK) {
        atomic_store(&c->dns_result, -1);
        atomic_store(&c->dns_pending, false);
    }
#elif defined(LS_LAP_NET_TEST_DNS)
    extern void ls_lap_net_test_dns_start(const char *, void *, void (*)(void *, uint32_t));
    atomic_store(&c->dns_pending, true);
    ls_lap_net_test_dns_start(c->host, c, dns_publish);
#else
    /* Host integration harness only; production always uses async lwIP DNS. */
    struct addrinfo hints = {0}, *result = NULL;
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    int e = getaddrinfo(c->host, NULL, &hints, &result);
    if (!e && result) c->addr.sin_addr = ((struct sockaddr_in *)result->ai_addr)->sin_addr;
    atomic_store(&c->dns_result, !e && result ? 1 : -1);
    if (result) freeaddrinfo(result);
#endif
}
static bool unblocked(connection *c) {
    if (c->fd == (net_fd)-1) return false;
#ifdef _WIN32
    u_long on = 1;
    return !ioctlsocket(c->fd, FIONBIO, &on);
#else
    return fcntl(c->fd, F_SETFL, O_NONBLOCK) >= 0;
#endif
}
static void listen_start(connection *c) {
    c->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (!unblocked(c)) { finish(c, LAP_NET_EIO); return; }
    memset(&c->addr, 0, sizeof(c->addr));
    c->addr.sin_family = AF_INET;
    c->addr.sin_port = htons(c->port);
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
    c->addr.sin_addr.s_addr = htonl(INADDR_ANY);
#else
    c->addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);       /* a PC: never beyond itself */
#endif
#ifndef _WIN32                                       /* there it would share a port in use */
    int on = 1;
    (void)setsockopt(c->fd, SOL_SOCKET, SO_REUSEADDR, (const void *)&on, sizeof(on));
#endif
    if (bind(c->fd, (struct sockaddr *)&c->addr, sizeof(c->addr))) { finish(c, LAP_NET_EBUSY); return; }
    if (listen(c->fd, 4)) { finish(c, LAP_NET_EIO); return; }
    atomic_store(&c->state, LISTENING);
}
static void callers(connection *l) {
    for (;;) {
        connection *c = NULL;                        /* no slot: they wait in the listener's own queue */
        for (unsigned i = 0; i < SLOTS; ++i) if (atomic_load(&p4_sockets[i].state) == FREE) c = &p4_sockets[i];
        if (!c) return;
        struct sockaddr_in from;
        socklen_t len = sizeof(from);
        const net_fd fd = accept(l->fd, (struct sockaddr *)&from, &len);
        if (fd == (net_fd)-1) return;
        c = slot();
        if (!c) { SOCKET_CLOSE(fd); return; }        /* the app took the last one just now */
        c->fd = fd;
        c->addr = from;
        c->port = l->port;
        c->generation = l->generation;
        c->parent = handle_of(l);
        if (!unblocked(c)) { finish(c, FREE); return; }
        atomic_store(&c->fresh, true);
        atomic_store(&c->state, READY);
        if (atomic_load(&l->cancel)) atomic_store(&c->cancel, true);
    }
}
static void connect_start(connection *c) {
    c->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (!unblocked(c)) { finish(c, LAP_NET_EIO); return; }
    int e = connect(c->fd, (struct sockaddr *)&c->addr, sizeof(c->addr));
    atomic_store(&c->state, !e ? READY : CONNECTING);
    if (e && !again()) finish(c, LAP_NET_EIO);
}
static void transfer(connection *c) {
    unsigned tail = atomic_load(&c->tx.tail), head = atomic_load(&c->tx.head);
    unsigned n = head - tail;
    if (n > RING - tail % RING) n = RING - tail % RING;
    if (n) {
#ifdef MSG_NOSIGNAL
        int r = send(c->fd, c->tx.bytes + tail % RING, n, MSG_NOSIGNAL);
#else
        int r = send(c->fd, (const char *)c->tx.bytes + tail % RING, n, 0);
#endif
        if (r > 0) atomic_store(&c->tx.tail, tail + (unsigned)r);
        else if (r == 0 || !again()) { finish(c, LAP_NET_EIO); return; }
    }
    head = atomic_load(&c->rx.head); tail = atomic_load(&c->rx.tail);
    n = RING - (head - tail);
    if (n > RING - head % RING) n = RING - head % RING;
    if (n) {
        int r = recv(c->fd, (char *)c->rx.bytes + head % RING, n, 0);
        if (r > 0) atomic_store(&c->rx.head, head + (unsigned)r);
        else if (!r) finish(c, LAP_NET_EOF);
        else if (!again()) finish(c, LAP_NET_EIO);
    }
}
bool ls_lap_net_service(void) {
#ifdef _WIN32
    static bool initialized;
    if (!initialized) { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w)) return false; initialized = true; }
#endif
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
    esp_netif_ip_info_t info = {0};
    /* LINK creates the standard station interface; AP-only has no joined
       network and must not be presented to apps as a connected station. */
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    bool up = nif && esp_netif_is_netif_up(nif) && esp_netif_get_ip_info(nif, &info) == ESP_OK;
    atomic_store(&local_ip, up ? info.ip.addr : 0);
#else
    atomic_store(&local_ip, htonl(0x7f000001));
#endif
    bool busy = false;
    for (unsigned i = 0; i < SLOTS; ++i) {
        connection *c = &p4_sockets[i];
        int s = atomic_load(&c->state);
        if (s == FREE || s == CLAIMED) continue;
        if (atomic_load(&c->cancel)) {
            if (!atomic_load(&c->dns_pending)) finish(c, FREE);
            busy = true; continue;
        }
        if (s < 0) {
            if (atomic_load(&c->last)) finish(c, FREE);
            continue;
        }
        if (s == ASKING) continue;
        if (s == BINDING) listen_start(c);
        if (s == BINDING || s == LISTENING) {
            busy = true;                             /* somebody may knock at any time */
            if (atomic_load(&c->state) == LISTENING) callers(c);
            continue;
        }
        busy = true;
        if (atomic_load(&c->last) && s == READY && atomic_load(&c->tx.head) == atomic_load(&c->tx.tail)) {
            /* All of it is on its way: say so, and wait for the other end to
               hang up, so nothing sent is thrown away with the socket. */
            if (!c->closing) {
                c->closing = clock_ms() | 1u;
                shutdown(c->fd, 1);
            }
            char rest[64];
            const int got = recv(c->fd, rest, sizeof(rest), 0);
            if (!got || (got < 0 && !again()) || clock_ms() - c->closing > 1500) finish(c, FREE);
            continue;
        }
        if (c->parent < 0 && !atomic_load(&local_ip)) { finish(c, LAP_NET_ENETDOWN); continue; }
        if (s != READY && clock_ms() - c->started >= c->timeout) { finish(c, LAP_NET_ETIMEOUT); continue; }
        if (s == QUEUED) resolve(c);
        if (atomic_load(&c->state) == RESOLVING && !atomic_load(&c->dns_pending)) {
            if (atomic_load(&c->dns_result) < 0) finish(c, LAP_NET_EDNS);
            else connect_start(c);
        }
        if (atomic_load(&c->state) == CONNECTING) {
            fd_set wf, ef; FD_ZERO(&wf); FD_ZERO(&ef); FD_SET(c->fd, &wf); FD_SET(c->fd, &ef);
            struct timeval tv = {0};
            int r = select((int)c->fd + 1, NULL, &wf, &ef, &tv);
            if (r < 0) finish(c, LAP_NET_EIO);
            else if (r) {
                int error = 0; socklen_t len = sizeof(error);
                if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, (void *)&error, &len) || error) finish(c, LAP_NET_EIO);
                else atomic_store(&c->state, READY);
            }
        }
        if (atomic_load(&c->state) == READY) transfer(c);
    }
    return busy;
}

#include "ls_lap_usage.h"
ls_lap_usage_t ls_lap_net_usage(unsigned s) {
    ls_lap_usage_t v={sizeof(p4_sockets_slots[s]),0};
    for(unsigned i=0;i<SLOTS;i++) v.handles+=atomic_load(&p4_sockets_slots[s][i].state)!=FREE;
    return v;
}
