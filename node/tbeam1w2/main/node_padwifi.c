/* PAD over Wi-Fi (`pad to wifi`): the radio route's 16-byte frame (see
 * node_padrf.c) as a UDP datagram, "LSP2" first, so the PC needs no
 * dongle at all: `pad/nodepad.py --udp` turns it into the mouse.
 *
 *   pad wifi                       state, network, address, counts
 *   pad wifi join SSID [PASS]      join a network (kept in the node's flash)
 *   pad wifi to HOST[:PORT]        where frames go (default 255.255.255.255:47011)
 *   pad wifi off                   leave the network, Wi-Fi off (heap back)
 *   pad wifi forget                off, and the saved network gone
 *
 * Joined at power-on when a network is saved and the route had Wi-Fi.
 * Frames are tagged with the pairing key (`pad pair`), so a listener on
 * the LAN can tell the node's own frames and drop replays. They are not
 * encrypted: a stick's moves are not secret, but they are not private.
 * The wardrive helper (`wd on`) also wants the S3's Wi-Fi: one at a time. */
#include "node.h"
#include "node_pad.h"
#include "node_padrf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_coexist.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "nvs.h"

#define PORT 47011

enum { W_OFF, W_JOINING, W_UP, W_FAIL };
static const char *const WN[] = {"off", "joining", "up", "fail"};

static volatile int state = W_OFF;
static bool wifi_inited, want_route;
static int sock = -1;
static uint32_t ip, dest = 0xFFFFFFFFu, sent, errs, tries;
static uint16_t dport = PORT;
static char ssid[33];
static esp_event_handler_instance_t h_wifi, h_ip;
static esp_timer_handle_t retry_t;
static void retry(void *arg) { (void)arg; if(state == W_FAIL) { state = W_JOINING; esp_wifi_connect(); } }

bool padwifi_ready(void) { return state == W_UP && sock >= 0; }
bool padwifi_active(void) { return state != W_OFF; }

static void nv_str(const char *k, char *out, size_t cap)
{
    nvs_handle_t h;
    out[0] = 0;
    if(nvs_open("node", NVS_READONLY, &h)) return;
    size_t n = cap;
    if(nvs_get_str(h, k, out, &n)) out[0] = 0;
    nvs_close(h);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if(base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if(base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if(state == W_OFF) return;
        if(sock >= 0) { close(sock); sock = -1; }
        PAD.to &= ~PAD_TO_WIFI;
        if(++tries < 5) { state = W_JOINING; esp_wifi_connect(); return; }   /* a few quick tries */
        if(tries == 5) pad_say("PD wifi fail ssid=%s", ssid);
        state = W_FAIL;
        esp_timer_start_once(retry_t, 30 * 1000000ULL);   /* then every 30 s: the scans cost the radios air time */
    } else if(base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        ip = e->ip_info.ip.addr;
        tries = 0;
        /* lwIP sockets only once the interface has an address */
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if(sock >= 0) {
            int on = 1;
            setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
        }
        state = sock >= 0 ? W_UP : W_FAIL;
        if(state == W_UP && want_route) { PAD.to |= PAD_TO_WIFI; pad_save_route(); }   /* so the next boot rejoins */
        pad_say("PD wifi up ssid=%s ip=" IPSTR " to=" IPSTR ":%u", ssid, IP2STR(&e->ip_info.ip),
                IP2STR((esp_ip4_addr_t *)&dest), dport);
    }
}

static int wifi_on(const char *s, const char *pass)
{
    esp_err_t e;
    if(!wifi_inited) {
        esp_netif_init();
        e = esp_event_loop_create_default();
        if(e && e != ESP_ERR_INVALID_STATE) return e;
        if(!esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")) esp_netif_create_default_wifi_sta();
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        e = esp_wifi_init(&cfg);
        if(e) return e;
        esp_wifi_set_storage(WIFI_STORAGE_RAM);   /* the node keeps the network itself, in "node" */
        if(!retry_t) {
            const esp_timer_create_args_t ta = {.callback = retry, .name = "padwifi"};
            esp_timer_create(&ta, &retry_t);
        }
        esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, &h_wifi);
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, &h_ip);
        wifi_inited = true;
    } else esp_wifi_stop();
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, s, sizeof(wc.sta.ssid));
    if(pass) strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = pass && pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if(!e) e = esp_wifi_set_config(WIFI_IF_STA, &wc);
    strlcpy(ssid, s, sizeof(ssid));
    tries = 0;
    state = W_JOINING;
    if(!e) e = esp_wifi_start();   /* STA_START connects */
    if(!e) esp_coex_preference_set(ESP_COEX_PREFER_BT);   /* the P4 link first */
    if(e) state = W_FAIL;
    return e;
}

static void wifi_off(void)
{
    PAD.to &= ~PAD_TO_WIFI;
    state = W_OFF;
    if(retry_t) esp_timer_stop(retry_t);
    if(sock >= 0) { close(sock); sock = -1; }
    if(!wifi_inited) return;
    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, h_wifi);
    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, h_ip);
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();   /* about 60 KB of internal RAM back */
    wifi_inited = false;
    ip = 0;
}

void padwifi_send(const uint8_t f[PADRF_FRAME])
{
    if(state != W_UP || sock < 0) return;
    uint8_t d[4 + PADRF_FRAME] = {'L', 'S', 'P', '2'};
    memcpy(d + 4, f, PADRF_FRAME);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(dport), .sin_addr.s_addr = dest};
    if(sendto(sock, d, sizeof(d), MSG_DONTWAIT, (struct sockaddr *)&to, sizeof(to)) == (int)sizeof(d)) sent++;
    else errs++;
}

static void status(void)
{
    esp_ip4_addr_t a = {.addr = ip}, b = {.addr = dest};
    pad_say("PD wifi state=%s ssid=%s ip=" IPSTR " to=" IPSTR ":%u route=%s sent=%lu err=%lu", WN[state],
            ssid[0] ? ssid : "-", IP2STR(&a), IP2STR(&b), dport, PAD.to & PAD_TO_WIFI ? "on" : "off",
            (unsigned long)sent, (unsigned long)errs);
}

void padwifi_cmd(int argc, char **argv)
{
    const char *a = argc > 2 ? argv[2] : "";
    if(!strcmp(a, "join") && argc > 3) {
        if(wd_on()) { node_emit("ER pad wifi: the wardrive has the Wi-Fi (wd off first)"); return; }
        const char *pass = argc > 4 ? argv[4] : "";
        if(strlen(argv[3]) > 32 || strlen(pass) > 63) { node_emit("ER pad wifi join: SSID up to 32, password up to 63"); return; }
        nvs_handle_t h;
        if(!nvs_open("node", NVS_READWRITE, &h)) {
            nvs_set_str(h, "pw_ssid", argv[3]);
            nvs_set_str(h, "pw_pass", pass);
            nvs_commit(h);
            nvs_close(h);
        }
        want_route = true;
        const int e = wifi_on(argv[3], pass);
        if(e) { node_emit("ER pad wifi join %d", e); return; }
        node_emit("OK pad wifi join %s", argv[3]);   /* never the password */
        return;
    }
    if(!strcmp(a, "to") && argc > 3) {
        char host[24];
        strlcpy(host, argv[3], sizeof(host));
        char *c = strchr(host, ':');
        if(c) { *c = 0; const int p = atoi(c + 1); if(p < 1 || p > 65535) { node_emit("ER pad wifi to: port 1..65535"); return; } dport = (uint16_t)p; }
        esp_ip4_addr_t x;
        if(esp_netif_str_to_ip4(host, &x)) { node_emit("ER pad wifi to: an IPv4 address, like 192.168.1.20[:47011]"); return; }
        dest = x.addr;
        nvs_handle_t h;
        if(!nvs_open("node", NVS_READWRITE, &h)) { nvs_set_u32(h, "pw_dest", dest); nvs_set_u16(h, "pw_port", dport); nvs_commit(h); nvs_close(h); }
    } else if(!strcmp(a, "off") || !strcmp(a, "forget")) {
        want_route = false;
        wifi_off();
        pad_save_route();   /* the route lost its Wi-Fi bit: keep it off across a reboot */
        if(!strcmp(a, "forget")) {
            nvs_handle_t h;
            if(!nvs_open("node", NVS_READWRITE, &h)) {
                nvs_erase_key(h, "pw_ssid");
                nvs_erase_key(h, "pw_pass");
                nvs_commit(h);
                nvs_close(h);
            }
            ssid[0] = 0;
        }
    } else if(a[0]) {
        node_emit("ER pad wifi [join SSID [PASS] | to HOST[:PORT] | off | forget]");
        return;
    }
    status();
}

/* at power-on: back on the saved network if the route had Wi-Fi */
void padwifi_init(void)
{
    nvs_handle_t h;
    uint8_t to = 0;
    if(!nvs_open("node", NVS_READONLY, &h)) {
        nvs_get_u8(h, "pad_to", &to);
        uint32_t d;
        uint16_t p;
        if(!nvs_get_u32(h, "pw_dest", &d)) dest = d;
        if(!nvs_get_u16(h, "pw_port", &p) && p) dport = p;
        nvs_close(h);
    }
    char s[33], pass[64];
    nv_str("pw_ssid", s, sizeof(s));
    nv_str("pw_pass", pass, sizeof(pass));
    strlcpy(ssid, s, sizeof(ssid));
    if((to & PAD_TO_WIFI) && s[0]) {
        want_route = true;
        wifi_on(s, pass);
    }
    memset(pass, 0, sizeof(pass));
}
