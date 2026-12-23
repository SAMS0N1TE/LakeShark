#ifndef RTLTCP_SERVER_H
#define RTLTCP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rtltcp_watch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool on;
    bool listening;
    bool client;
    bool streaming;
    bool rtl;
    bool rtl_present;
    bool gain_manual;
    uint16_t port;
    char ip[20];
    char peer[24];
    char last_peer[24];
    char only[20];       /* the one address let in, "" for anyone */
    char note[48];
    uint32_t hz;
    uint32_t rate_hz;
    int32_t gain_tenths;
    int32_t ppm;
    uint32_t bytes_per_s;
    uint32_t refused_clients;
    uint32_t commands;
    uint32_t refused_commands;
    uint32_t gaps;
    uint64_t sent_bytes;
    uint64_t dropped_bytes;
    uint64_t seconds;
} rtltcp_status_t;

bool rtltcp_start(uint16_t port, bool rtl, char *why, size_t why_len);
void rtltcp_stop(void);
bool ls_rtltcp_running(void);
bool rtltcp_set_source(bool rtl);
bool rtltcp_set_port(uint16_t port);
void rtltcp_get_status(rtltcp_status_t *out);
/* RTL_TCP has no password. This lets one address in and turns the rest
   away; NULL or "" opens it to anyone again. */
bool rtltcp_set_only(const char *ip);
/* What clients did and the samples they get (rtltcp_watch.h). Never NULL. */
rtltcp_watch_t *rtltcp_watch(void);
int rtltcp_console_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif
