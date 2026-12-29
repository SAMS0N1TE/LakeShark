#include "lap_meet_udp.h"
#include <string.h>
int lap_meet_udp_open(lap_meet_udp_t *u, uint16_t port) {
    const lap_socket_address_t a = {.size = sizeof a, .version = 1, .port = port};
    *u = (lap_meet_udp_t){lap_udp_open(&a), port, 0};
    return u->h > 0 ? 0 : u->h;
}
bool lap_meet_udp_send(void *ctx, const lap_meet_addr *to, const void *data, size_t n) {
    lap_meet_udp_t *u = ctx;
    lap_socket_address_t a = {.size = sizeof a, .version = 1, .port = to ? to->port : u->port};
    memcpy(a.ip, to ? to->ip : "255.255.255.255", sizeof a.ip);
    const bool ok = u->h > 0 && lap_udp_send(u->h, &a, data, n) >= 0;
    u->lost += !ok;
    return ok;
}
void lap_meet_udp_take(lap_meet_udp_t *u, lap_meet_t *m, uint32_t now) {
    uint8_t b[LAP_MEET_PACKET + 1];
    lap_socket_address_t from = {.size = sizeof from, .version = 1};
    static uint8_t big[1472];
    for (int i = 0; i < 8 && u->h > 0; i++) {
        int n = lap_udp_recv(u->h, &from, b, sizeof b);
        if (n == LAP_IO_ELIMIT) { lap_udp_recv(u->h, &from, big, sizeof big); continue; }    /* not one of ours: out of the way */
        if (n < 0) return;
        lap_meet_addr a = {.port = from.port};
        memcpy(a.ip, from.ip, sizeof a.ip);
        lap_meet_heard(m, &a, b, (size_t)n, now);
    }
}
int lap_meet_udp_error(lap_meet_udp_t *u) {
    lap_operation_t o = {.size = sizeof o, .version = 1};
    if (u->h <= 0) return u->h ? u->h : LAP_IO_ECLOSED;
    const int e = lap_udp_status(u->h, &o);
    return e ? e : o.error;
}
void lap_meet_udp_close(lap_meet_udp_t *u) { if (u->h > 0) lap_udp_close(u->h); u->h = 0; }
