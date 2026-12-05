/* See ls_eth_perf.h. */
#include "ls_eth_perf.h"

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "ethperf";

#define BUF_BYTES     16384
#define ARM_DEFAULT_S 60
#define ARM_MAX_S     600
#define TEST_MAX_S    30
#define USAGE "usage: eth perf [secs 5..600 | off | status]   then on the PC: tools/eth_perf.py <board address>"

static atomic_bool s_armed, s_running;
static _Atomic int64_t s_until;
static uint8_t *s_buf;   /* PSRAM; the console task allocates it, the server frees it */
static struct {
    char mode;
    uint64_t bytes;
    int64_t us;
    uint32_t peer;
} s_last;

static const char *const IF_KEYS[] = {"ETH_DEF", "WIFI_STA_DEF", "WIFI_AP_DEF"};
#define IF_N 3

static bool netif_ip(int i, esp_netif_ip_info_t *ip)
{
    memset(ip, 0, sizeof(*ip));
    esp_netif_t *n = esp_netif_get_handle_from_ifkey(IF_KEYS[i]);
    return n && esp_netif_is_netif_up(n) && esp_netif_get_ip_info(n, ip) == ESP_OK && ip->ip.addr;
}

/* As netcon: no socket before a netif has an address (lwIP asserts), and
   only peers that are private, link-local or inside a subnet the board is on. */
static bool net_up(void)
{
    esp_netif_ip_info_t ip;
    for (int i = 0; i < IF_N; i++) if (netif_ip(i, &ip)) return true;
    return false;
}

static bool peer_local(uint32_t a_net)
{
    const uint32_t a = ntohl(a_net);
    if ((a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8 || (a >> 16) == 0xA9FE) return true;
    esp_netif_ip_info_t ip;
    for (int i = 0; i < IF_N; i++)
        if (netif_ip(i, &ip) && ip.netmask.addr && ((a_net ^ ip.ip.addr) & ip.netmask.addr) == 0) return true;
    return false;
}

static double mbits(uint64_t bytes, int64_t us) { return us > 0 ? bytes * 8.0 / us : 0; }

static void serve(int fd, uint32_t peer)
{
    const struct timeval tv = {.tv_sec = 5};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    uint8_t h[4];
    size_t got = 0;
    while (got < sizeof(h)) {
        const int k = recv(fd, h + got, sizeof(h) - got, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return;
        got += (size_t)k;
    }
    if (h[0] != 'L' || h[1] != 'P' || (h[2] != 'U' && h[2] != 'D') || !h[3] || h[3] > TEST_MAX_S) {
        send(fd, "LSPERF bad request\n", 19, 0);
        return;
    }
    const unsigned secs = h[3];
    uint64_t bytes = 0;
    int64_t us = 0;
    if (h[2] == 'U') {
        /* From the first byte to the client's half-close: its own clock. */
        const int64_t limit = esp_timer_get_time() + (int64_t)(secs + 5) * 1000000;
        int64_t first = 0;
        while (atomic_load(&s_armed) && esp_timer_get_time() < limit) {
            const int k = recv(fd, s_buf, BUF_BYTES, 0);
            if (k > 0) { if (!first) first = esp_timer_get_time(); bytes += (unsigned)k; }
            else if (k < 0 && errno == EINTR) continue;
            else break;                                   /* 0: the client is done */
        }
        us = first ? esp_timer_get_time() - first : 0;
        char line[64];
        const int n = snprintf(line, sizeof(line), "LSPERF rx %" PRIu64 " %" PRId64 "\n", bytes, us);
        send(fd, line, (size_t)n, 0);
    } else {
        const int64_t t0 = esp_timer_get_time(), stop = t0 + (int64_t)secs * 1000000;
        while (atomic_load(&s_armed) && esp_timer_get_time() < stop) {
            const int k = send(fd, s_buf, BUF_BYTES, 0);
            if (k > 0) bytes += (unsigned)k;
            else if (k < 0 && errno == EINTR) continue;
            else break;
        }
        us = esp_timer_get_time() - t0;
    }
    s_last.mode = (char)h[2];
    s_last.bytes = bytes;
    s_last.us = us;
    s_last.peer = peer;
    const ip4_addr_t a = {.addr = peer};
    ESP_LOGI(TAG, "%s %" PRIu64 " bytes in %.2f s = %.1f Mbit/s (" IPSTR ")",
             h[2] == 'U' ? "received" : "sent", bytes, us / 1e6, mbits(bytes, us), IP2STR(&a));
}

static void server(void *arg)
{
    (void)arg;
    int ls = -1;
    if (net_up()) ls = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (ls >= 0) {
        const int one = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        const struct sockaddr_in at = {.sin_family = AF_INET, .sin_port = htons(LS_ETH_PERF_PORT),
                                       .sin_addr.s_addr = htonl(INADDR_ANY)};
        if (bind(ls, (const struct sockaddr *)&at, sizeof(at)) != 0 || listen(ls, 1) != 0) {
            ESP_LOGW(TAG, "port %d: %s", LS_ETH_PERF_PORT, strerror(errno));
            close(ls);
            ls = -1;
        }
    } else ESP_LOGW(TAG, "no network address yet");
    while (ls >= 0 && atomic_load(&s_armed)) {
        if (esp_timer_get_time() >= atomic_load(&s_until)) break;
        fd_set r;
        FD_ZERO(&r);
        FD_SET(ls, &r);
        struct timeval tv = {.tv_sec = 1};
        if (select(ls + 1, &r, NULL, NULL, &tv) <= 0) continue;
        struct sockaddr_in a;
        socklen_t al = sizeof(a);
        const int fd = accept(ls, (struct sockaddr *)&a, &al);
        if (fd < 0) continue;
        if (peer_local(a.sin_addr.s_addr)) serve(fd, a.sin_addr.s_addr);
        else ESP_LOGW(TAG, "refused " IPSTR ": not on the board's own networks", IP2STR((ip4_addr_t *)&a.sin_addr));
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
    if (ls >= 0) close(ls);
    atomic_store(&s_armed, false);
    heap_caps_free(s_buf);
    s_buf = NULL;
    ESP_LOGI(TAG, "off");
    atomic_store(&s_running, false);
    vTaskDeleteWithCaps(NULL);
}

int ls_eth_perf_command(int argc, char **argv)
{
    if (argc > 2) { puts(USAGE); return 1; }
    if (argc == 2 && !strcmp(argv[1], "off")) {
        atomic_store(&s_armed, false);
        puts("eth perf: off");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "status")) {
        const int64_t left = atomic_load(&s_until) - esp_timer_get_time();
        if (atomic_load(&s_armed)) printf("eth perf: listening on TCP %d, %lld s left\n", LS_ETH_PERF_PORT,
                                          (long long)(left > 0 ? left / 1000000 : 0));
        else puts("eth perf: off");
        if (s_last.mode) {
            const ip4_addr_t a = {.addr = s_last.peer};
            printf("eth perf: last %s %" PRIu64 " bytes in %.2f s = %.1f Mbit/s (" IPSTR ")\n",
                   s_last.mode == 'U' ? "received" : "sent", s_last.bytes, s_last.us / 1e6,
                   mbits(s_last.bytes, s_last.us), IP2STR(&a));
        }
        return 0;
    }
    long secs = ARM_DEFAULT_S;
    if (argc == 2) {
        char *end;
        secs = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end || secs < 5 || secs > ARM_MAX_S) { puts(USAGE); return 1; }
    }
    atomic_store(&s_until, esp_timer_get_time() + (int64_t)secs * 1000000);
    if (atomic_load(&s_running)) {
        if (!atomic_load(&s_armed)) { puts("eth perf: still closing; ask again in a second"); return 1; }
        printf("eth perf: listening on TCP %d for %ld s more\n", LS_ETH_PERF_PORT, secs);
        return 0;
    }
    if (!net_up()) { puts("eth perf: no network address yet (cable or Wi-Fi)"); return 1; }
    s_buf = heap_caps_malloc(BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) { puts("eth perf: no memory"); return 1; }
    memset(s_buf, 0x5A, BUF_BYTES);
    atomic_store(&s_armed, true);
    atomic_store(&s_running, true);
    /* Core 0 at lrtcp's priority, its stack in PSRAM and only while it
       listens: it never touches flash, and internal RAM is the Ethernet ring's. */
    if (xTaskCreatePinnedToCoreWithCaps(server, "ethperf", 4096, NULL, 5, NULL, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store(&s_armed, false);
        atomic_store(&s_running, false);
        heap_caps_free(s_buf);
        s_buf = NULL;
        puts("eth perf: no memory");
        return 1;
    }
    printf("eth perf: listening on TCP %d for %ld s; on the PC: tools/eth_perf.py <board address>\n",
           LS_ETH_PERF_PORT, secs);
    return 0;
}
