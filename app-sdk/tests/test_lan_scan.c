/* No sockets or packets. Give the app three outstanding handles, then switch
   the active network while the device page is open. */
#include <lakeshark_app.h>
#undef LAP_APP
#define LAP_APP(...)
#include "../apps/lan_scan/main.c"

static lap_net_info_t current;
static int closed[SCAN_PAR], invalid;
int lap_net_info(int iface, lap_net_info_t *out) { *out = current; return 0; }
int lap_wifi_status(lap_wifi_status_t *out) { return 0; }
void lap_ping_stop(int h) {}
void lap_mdns_stop(int h) {}
void lap_udp_close(int h) {}
int lap_udp_open(const lap_socket_address_t *local) { return -1; }
void lap_time(lap_time_t *out) { *out = (lap_time_t){0}; }
int lap_save_write(const char *s, const void *p, size_t n, uint32_t schema) { return -1; }
void lap_tcp_close(int h) {
    if (h < 0 || h >= SCAN_PAR) invalid++;
    else closed[h]++;
}
static int change(int which) {
    strcpy(current.ip, "192.0.2.2");
    strcpy(current.gateway, "192.0.2.1");
    strcpy(current.mask, "255.255.255.0");
    current.link_up = 1;
    look_start(false);
    host_t *peer = host(self_ip + 1, true);
    ports_start(peer);
    for (int i = 0; i < SCAN_PAR; i++) {
        conn[i].h = i;
        closed[i] = 0;
        peer->port[i] = P_TRYING;
    }
    look_start(false);
    if (target != peer || closed[0]) return 1;
    if (which == 0) strcpy(current.ip, "198.51.100.2");
    if (which == 1) strcpy(current.gateway, "192.0.2.254");
    if (which == 2) current.link_up = 0;
    if (which == 3) strcpy(current.mask, "255.255.255.128");
    if (which == 4) current.kind = LAP_NETIF_ETH;
    look_start(true);
    look_start(true);
    for (int i = 0; i < SCAN_PAR; i++)
        if (closed[i] != 1 || conn[i].h != -1) return 2;
    return target || target_ip || invalid ? 3 : 0;
}
int main(void) {
    static host_t table[MAXH];
    static lap_roll_t book;
    hosts = table;
    roll = &book;
    for (int i = 0; i < SCAN_PAR; i++) conn[i].h = -1;
    for (int i = 0; i < 5; i++) {
        int result = change(i);
        if (result) return 10*i + result;
    }
    return 0;
}
uint32_t lap_week_day(int year, int month, int day) { return 0; }
void lap_roll_begin(lap_roll_t *r, uint32_t day, int hour, int minute) {}
