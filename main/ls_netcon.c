/* The console over the network: TCP 2324, for LakeShark Link (host/link)
   and the terminalbay.com hub's network connection.

   The same stream as the USB console: lines in, each run as the UART
   console runs it (echo, answer, prompt), and the screen's frames out when
   the client asks for them with 'term serial ... ack z'. The client sees
   exactly what the hub sees over USB, so the hub needs no second protocol.

   Off until 'netcon on'. One client at a time. It signs in with the first
   line, 'auth <password>'; five wrong ones lock it for a minute. Only
   peers on the board's own networks (private, link-local or the board's
   own subnet) are let in. Not encrypted: it is for your own network.

   UDP on the same port answers "LSFIND" with "LSHERE ...", so Link can list
   the boards on the network. The answer says the board and version, never
   anything secret.

   Commands run in this task with its stdout pointed at the socket (newlib's
   stdout is per task); esp_console_run is serialized with the UART REPL by
   console_lock.c. The task's stack is internal RAM: commands touch NVS and
   flash, which a PSRAM stack cannot. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE                       /* fopencookie */
#endif
#include "ls_netcon.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "ls_nvs_safe.h"
#include "ls_version.h"

#define NC_STACK    7168                  /* the REPL's 6 KB and this task's own */
#define NC_LINE     1024                  /* esp_console_run keeps 256 of it */
#define NC_AUTH_US  10000000              /* to sign in */
#define NC_FAILS    5
#define NC_LOCK_US  60000000
#define NC_SEND_MS  3000                  /* a client that takes nothing for this long is gone */
#define NC_NS       "netcon"

static const char *TAG = "netcon";

static volatile bool s_on, s_kick;
static char s_pass[24];
static TaskHandle_t s_task;
static SemaphoreHandle_t s_tx;           /* one writer at a time on the client */
static volatile int s_fd = -1;           /* the signed-in client */
static volatile bool s_dead;             /* a send failed: the client is on its way out */
static volatile bool s_term;             /* the screen feed goes to the network */
static volatile uint32_t s_peer;         /* the client's address, network order */
static int s_fails;
static int64_t s_locked_until;

/* --- settings ------------------------------------------------------------ */

static esp_err_t settings_job(void *ctx)
{
    const bool save = *(const bool *)ctx;
    nvs_handle_t h;
    if (save) {
        if (nvs_open(NC_NS, NVS_READWRITE, &h) != ESP_OK) return ESP_FAIL;
        const bool ok = nvs_set_u8(h, "on", s_on ? 1 : 0) == ESP_OK && nvs_set_str(h, "pass", s_pass) == ESP_OK &&
                        nvs_commit(h) == ESP_OK;
        nvs_close(h);
        return ok ? ESP_OK : ESP_FAIL;
    }
    if (nvs_open(NC_NS, NVS_READONLY, &h) != ESP_OK) return ESP_OK;   /* never saved: off */
    uint8_t on = 0;
    nvs_get_u8(h, "on", &on);
    size_t len = sizeof(s_pass);
    if (nvs_get_str(h, "pass", s_pass, &len) != ESP_OK) s_pass[0] = 0;
    nvs_close(h);
    s_on = on && s_pass[0];
    return ESP_OK;
}
static bool settings(bool save) { return ls_nvs_run(settings_job, &save, 4096) == ESP_OK; }

/* Ten letters and digits that cannot be mistaken for each other. */
static void make_password(void)
{
    static const char abc[] = "abcdefghjkmnpqrstuvwxyz23456789";
    for (int i = 0; i < 10; i++) s_pass[i] = abc[esp_random() % (sizeof(abc) - 1)];
    s_pass[10] = 0;
}

/* --- the network --------------------------------------------------------- */

static const char *const IF_KEYS[] = {"ETH_DEF", "WIFI_STA_DEF", "WIFI_AP_DEF"};
static const char *const IF_NAMES[] = {"cable", "Wi-Fi", "hotspot"};
#define IF_N 3

static bool netif_ip(int i, esp_netif_ip_info_t *ip)
{
    memset(ip, 0, sizeof(*ip));
    esp_netif_t *n = esp_netif_get_handle_from_ifkey(IF_KEYS[i]);
    return n && esp_netif_is_netif_up(n) && esp_netif_get_ip_info(n, ip) == ESP_OK && ip->ip.addr;
}

/* No socket before a netif has an address: lwIP asserts without one. */
static bool net_up(void)
{
    esp_netif_ip_info_t ip;
    for (int i = 0; i < IF_N; i++) if (netif_ip(i, &ip)) return true;
    return false;
}

/* A peer on the board's own networks: private or link-local, or inside a
   subnet the board is on. */
static bool peer_local(uint32_t a_net)
{
    const uint32_t a = ntohl(a_net);
    if ((a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8 || (a >> 16) == 0xA9FE) return true;
    esp_netif_ip_info_t ip;
    for (int i = 0; i < IF_N; i++)
        if (netif_ip(i, &ip) && ip.netmask.addr && ((a_net ^ ip.ip.addr) & ip.netmask.addr) == 0) return true;
    return false;
}

static void print_addrs(void)
{
    esp_netif_ip_info_t ip;
    bool any = false;
    for (int i = 0; i < IF_N; i++)
        if (netif_ip(i, &ip)) { printf("netcon: address " IPSTR " (%s)\n", IP2STR(&ip.ip), IF_NAMES[i]); any = true; }
    if (!any) printf("netcon: no network yet: join Wi-Fi or plug in the cable; it starts listening when one is up\n");
}

static void send_all(int fd, const char *b, size_t n)
{
    while (n && !s_dead) {
        const int k = send(fd, b, n, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { s_dead = true; shutdown(fd, SHUT_RDWR); return; }
        b += k;
        n -= (size_t)k;
    }
}

/* Console text and screen frames share the socket; each write goes whole,
   so a frame never has text inside it. */
static void client_write(const char *b, size_t n)
{
    xSemaphoreTake(s_tx, portMAX_DELAY);
    if (s_fd >= 0) send_all(s_fd, b, n);
    xSemaphoreGive(s_tx);
}

static ssize_t out_write(void *cookie, const char *b, size_t n)
{
    (void)cookie;
    client_write(b, n);
    return (ssize_t)n;
}

/* --- the screen feed ----------------------------------------------------- */

void ls_netcon_term_claim(void)
{
    s_term = s_task && xTaskGetCurrentTaskHandle() == s_task && s_fd >= 0;
}

bool ls_netcon_term_owned(void) { return s_term; }

bool ls_netcon_term_write(const char *bytes, size_t n)
{
    if (!s_term) return false;
    if (s_tx) client_write(bytes, n);              /* with the client gone, dropped */
    return true;
}

/* --- one client ---------------------------------------------------------- */

static bool same(const char *a, const char *b)
{
    const size_t la = strlen(a), lb = strlen(b);
    unsigned d = (unsigned)(la ^ lb);
    for (size_t i = 0; i < lb; i++) d |= (unsigned char)(i < la ? a[i] : 0) ^ (unsigned char)b[i];
    return d == 0;
}

static bool sign_in(int c, const char *line)
{
    const int64_t now = esp_timer_get_time();
    if (now < s_locked_until) {
        static const char locked[] = "auth: locked after wrong passwords, try again in a minute\n";
        send_all(c, locked, sizeof(locked) - 1);
        return false;
    }
    if (strncmp(line, "auth ", 5) || !s_pass[0] || !same(line + 5, s_pass)) {
        if (++s_fails >= NC_FAILS) { s_fails = 0; s_locked_until = now + NC_LOCK_US; }
        vTaskDelay(pdMS_TO_TICKS(1000));
        static const char no[] = "auth: wrong password\n";
        send_all(c, no, sizeof(no) - 1);
        const uint32_t ip = s_peer;
        ESP_LOGW(TAG, "wrong password from " IPSTR, IP2STR((esp_ip4_addr_t *)&ip));
        return false;
    }
    s_fails = 0;
    static const char ok[] = "auth: ok\n";
    send_all(c, ok, sizeof(ok) - 1);
    return true;
}

/* The hub's own screen traffic: no echo, no prompt, as over USB. */
static bool quiet(const char *l)
{
    return !strncmp(l, "term ev ", 8) || !strcmp(l, "term ack") || !strncmp(l, "term lat ", 9) ||
           !strncmp(l, "term in ", 8) || !strcmp(l, "term ping");
}

static void run_line(const char *line)
{
    const bool q = quiet(line);
    if (!q) printf("%s\n", line);
    int ret = 0;
    const esp_err_t err = esp_console_run(line, &ret);
    if (err == ESP_ERR_NOT_FOUND) printf("Unrecognized command\n");
    else if (err == ESP_OK && ret != ESP_OK) printf("Command returned non-zero error code: 0x%x (%s)\n", ret, esp_err_to_name(ret));
    else if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) printf("Internal error: %s\n", esp_err_to_name(err));
    if (!q) fputs("lakeshark> ", stdout);
    fflush(stdout);
}

static void serve(int c)
{
    const int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    const struct timeval rt = {.tv_sec = 1}, st = {.tv_sec = NC_SEND_MS / 1000};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof(st));
    s_dead = false;
    s_kick = false;
    static const char hello[] = "LakeShark console\n";
    send_all(c, hello, sizeof(hello) - 1);

    char *line = heap_caps_malloc(NC_LINE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!line) line = malloc(NC_LINE);
    if (!line) return;
    size_t n = 0;
    bool over = false, authed = false;
    FILE *f = NULL, *was_out = stdout, *was_err = stderr;
    const int64_t t0 = esp_timer_get_time();
    char buf[256];
    while (s_on && !s_kick && !s_dead) {
        const int k = recv(c, buf, sizeof(buf), 0);
        if (k == 0) break;
        if (k < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
            if (!authed && esp_timer_get_time() - t0 > NC_AUTH_US) break;
            continue;
        }
        for (int i = 0; i < k && s_on && !s_kick && !s_dead; i++) {
            const char ch = buf[i];
            if (ch != '\r' && ch != '\n') {
                if (n < NC_LINE - 1) line[n++] = ch;
                else over = true;
                continue;
            }
            line[n] = 0;
            const size_t len = n;
            n = 0;
            if (over) { over = false; continue; }    /* too long for the console: dropped whole */
            if (!len) continue;
            if (authed) { run_line(line); continue; }
            if (!sign_in(c, line)) goto out;
            authed = true;
            const cookie_io_functions_t io = {.write = out_write};
            f = fopencookie(NULL, "w", io);
            if (!f) goto out;
            setvbuf(f, NULL, _IOLBF, 512);
            xSemaphoreTake(s_tx, portMAX_DELAY);
            s_fd = c;
            xSemaphoreGive(s_tx);
            stdout = f;
            stderr = f;
            const uint32_t ip = s_peer;
            ESP_LOGI(TAG, "client " IPSTR " signed in", IP2STR((esp_ip4_addr_t *)&ip));
        }
    }
out:
    if (f) {
        if (s_term) {                              /* the screen stops with its viewer */
            int ret;
            esp_console_run("term off", &ret);
        }
        fflush(f);
        stdout = was_out;
        stderr = was_err;
        xSemaphoreTake(s_tx, portMAX_DELAY);
        s_fd = -1;
        xSemaphoreGive(s_tx);
        fclose(f);
        ESP_LOGI(TAG, "client left");
    }
    free(line);
}

/* --- the service --------------------------------------------------------- */

static int open_listen(void)
{
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    const struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LS_NETCON_PORT),
                                  .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(fd, (const struct sockaddr *)&a, sizeof(a)) || listen(fd, 1)) { close(fd); return -1; }
    return fd;
}

static int open_find(void)
{
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    const struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LS_NETCON_PORT),
                                  .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(fd, (const struct sockaddr *)&a, sizeof(a))) { close(fd); return -1; }
    return fd;
}

static void answer_find(int fd)
{
    char in[32];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    const int n = recvfrom(fd, in, sizeof(in), 0, (struct sockaddr *)&from, &fl);
    if (n < 6 || memcmp(in, "LSFIND", 6) || !peer_local(from.sin_addr.s_addr)) return;
    static int64_t last;
    const int64_t now = esp_timer_get_time();
    if (now - last < 100000) return;
    last = now;
    /* Which of the board's networks it came in on, by subnet: a board on the
       cable and on Wi-Fi answers on both, and Link shows them as one board
       (id, the base MAC) with two ways to it. */
    static const char *const VIA[] = {"eth", "wifi", "ap"};
    const char *via = "other";
    esp_netif_ip_info_t ip;
    for (int i = 0; i < IF_N; i++)
        if (netif_ip(i, &ip) && ip.netmask.addr && ((from.sin_addr.s_addr ^ ip.ip.addr) & ip.netmask.addr) == 0) {
            via = VIA[i];
            break;
        }
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_BASE);
    ls_version_info_t vi;
    ls_version_get(&vi);
    char out[200];
    const int m = snprintf(out, sizeof(out),
                           "LSHERE 1 port=%d board=%s version=%s busy=%d via=%s id=%02x%02x%02x%02x%02x%02x\n",
                           LS_NETCON_PORT, vi.board, vi.version, s_fd >= 0 ? 1 : 0, via,
                           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    if (m > 0) sendto(fd, out, (size_t)m < sizeof(out) ? (size_t)m : sizeof(out) - 1, 0, (struct sockaddr *)&from, fl);
}

static void nc_task(void *arg)
{
    (void)arg;
    int lfd = -1, ufd = -1;
    for (;;) {
        if (!s_on) {
            if (lfd >= 0) { close(lfd); lfd = -1; }
            if (ufd >= 0) { close(ufd); ufd = -1; }
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (lfd < 0) {
            if (!net_up()) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000)); continue; }
            lfd = open_listen();
            if (lfd < 0) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000)); continue; }
            ufd = open_find();
            ESP_LOGI(TAG, "listening on TCP %d", LS_NETCON_PORT);
        }
        fd_set r;
        FD_ZERO(&r);
        FD_SET(lfd, &r);
        if (ufd >= 0) FD_SET(ufd, &r);
        struct timeval tv = {.tv_sec = 1};
        const int ready = select((lfd > ufd ? lfd : ufd) + 1, &r, NULL, NULL, &tv);
        if (ready < 0) {                           /* the network went: listen again when it is back */
            close(lfd); lfd = -1;
            if (ufd >= 0) { close(ufd); ufd = -1; }
            continue;
        }
        if (ufd >= 0 && FD_ISSET(ufd, &r)) answer_find(ufd);
        if (!FD_ISSET(lfd, &r)) continue;
        struct sockaddr_in peer;
        socklen_t pl = sizeof(peer);
        const int c = accept(lfd, (struct sockaddr *)&peer, &pl);
        if (c < 0) continue;
        if (!peer_local(peer.sin_addr.s_addr)) {
            ESP_LOGW(TAG, "refused " IPSTR ": not on this network", IP2STR((esp_ip4_addr_t *)&peer.sin_addr.s_addr));
            close(c);
            continue;
        }
        s_peer = peer.sin_addr.s_addr;
        serve(c);
        shutdown(c, SHUT_RDWR);
        close(c);
        s_peer = 0;
    }
}

static bool start(void)
{
    if (!s_tx) s_tx = xSemaphoreCreateMutex();
    if (!s_tx) return false;
    if (s_task) { xTaskNotifyGive(s_task); return true; }
    if (xTaskCreatePinnedToCoreWithCaps(nc_task, "netcon", NC_STACK, NULL, 2, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        return false;
    }
    return true;
}

/* --- the command --------------------------------------------------------- */

static int netcon_cmd(int argc, char **argv)
{
    const char *what = argc >= 2 ? argv[1] : "";
    if (!strcmp(what, "on")) {
        if (!s_pass[0]) make_password();
        s_on = true;
        if (!start()) { s_on = false; printf("netcon: no memory for the service\n"); return 1; }
        if (!settings(true)) printf("netcon: could not save the setting\n");
        printf("netcon: on, TCP port %d, password %s (your own network only: it is not encrypted)\n",
               LS_NETCON_PORT, s_pass);
        print_addrs();
        return 0;
    }
    if (!strcmp(what, "off")) {
        s_on = false;
        s_kick = true;
        if (s_task) xTaskNotifyGive(s_task);
        settings(true);
        printf("netcon: off\n");
        return 0;
    }
    if (!strcmp(what, "pass") && argc >= 3) {
        const size_t len = strlen(argv[2]);
        if (len < 6 || len >= sizeof(s_pass)) {
            printf("netcon: a password is 6 to %d characters, no spaces\n", (int)sizeof(s_pass) - 1);
            return 1;
        }
        snprintf(s_pass, sizeof(s_pass), "%s", argv[2]);
        s_kick = true;                             /* whoever signed in with the old one leaves */
        if (!settings(true)) printf("netcon: could not save the setting\n");
        printf("netcon: password changed\n");
        return 0;
    }
    if (!strcmp(what, "show")) { printf("netcon: password %s\n", s_pass[0] ? s_pass : "(none yet: 'netcon on' makes one)"); return 0; }
    if (!strcmp(what, "kick")) { s_kick = true; printf("netcon: disconnected\n"); return 0; }
    if (what[0]) {
        printf("netcon: on | off | pass <p> | show | kick\n");
        return 1;
    }
    const uint32_t ip = s_peer;
    printf("netcon: %s, TCP port %d, %s", s_on ? "on" : "off", LS_NETCON_PORT, s_fd >= 0 ? "connected: " : "nobody connected\n");
    if (s_fd >= 0) printf(IPSTR "\n", IP2STR((esp_ip4_addr_t *)&ip));
    if (s_on) print_addrs();
    return 0;
}

void ls_netcon_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    settings(false);
    static const esp_console_cmd_t cmd = {
        .command = "netcon",
        .help = "This console over the network, for LakeShark Link and the terminalbay.com hub: 'netcon on' "
                "(TCP 2324, makes a password), 'netcon off', 'netcon pass <p>', 'netcon show', 'netcon kick'. "
                "Off until turned on; your own network only, not encrypted",
        .hint = NULL,
        .func = netcon_cmd,
        .argtable = NULL,
    };
    esp_console_cmd_register(&cmd);
    if (s_on && !start()) ESP_LOGW(TAG, "could not start: no memory");
}
