/* lap_meet over the Wi-Fi the boards share, by lap_udp (API 2.4, LAP_CAP_NETWORK).
   Everybody opens the same port, so that anyone can be found when he has to host. */
#ifndef LAP_MEET_UDP_H
#define LAP_MEET_UDP_H
#ifndef LAP_TARGET_API_24
#define LAP_TARGET_API_24
#endif
#include "lakeshark_app.h"
#include "lap_meet.h"
typedef struct { int h; uint16_t port; uint32_t lost; } lap_meet_udp_t;
int lap_meet_udp_open(lap_meet_udp_t *u, uint16_t port);        /* 0, or a LAP_IO_ error */
bool lap_meet_udp_send(void *u, const lap_meet_addr *to, const void *data, size_t n);  /* lap_meet_rules.send, ctx = u */
void lap_meet_udp_take(lap_meet_udp_t *u, lap_meet_t *m, uint32_t now);                 /* every frame, before lap_meet_update */
int lap_meet_udp_error(lap_meet_udp_t *u);
void lap_meet_udp_close(lap_meet_udp_t *u);
#endif
