#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool armed;
    uint8_t npair;
    uint8_t mt_chan[4], mc_chan[4];
    uint32_t relayed[2], dropped[2], limited[2];
    const char *why;
} ls_bridge_status_t;

/* The BRIDGE page's view: both ends, the hour's air time, and the lines
   offered with what became of each. Same module as the bridge itself. */
#define LS_BRIDGE_LOG 24
typedef struct {
    uint32_t at_ms, airtime_ms;
    uint8_t net, chan, to_chan, verdict;    /* net: where it was heard, 0 MeshCore 1 Meshtastic */
    char name[16];
    char text[72];
} ls_bridge_line_t;
typedef struct {
    ls_bridge_status_t st;
    bool live[2], tx[2];                    /* running; may transmit */
    uint32_t freq_hz[2], used_ms[2], budget_ms[2];
    uint8_t duty[2], tokens[2], burst;
    uint32_t verdict[2][8];                 /* by network heard, lsb_verdict_t */
    uint16_t minute_ms[2][60];              /* air time sent into each network, oldest first */
    int lines;
    ls_bridge_line_t line[LS_BRIDGE_LOG];   /* newest first */
} ls_bridge_view_t;
void ls_bridge_view(ls_bridge_view_t *out);

bool ls_bridge_running(void);         /* armed */
void ls_bridge_tick(void);
bool ls_bridge_status(ls_bridge_status_t *out);
const char *ls_bridge_arm(bool on);
bool ls_bridge_pair(uint8_t mt_chan, uint8_t mc_chan, bool on);
int ls_bridge_console(int argc, char **argv);
void ls_bridge_console_register(void);
void ls_bridge_reset(void);
const void *ls_bridge_options(void);

#ifdef __cplusplus
}
#endif
