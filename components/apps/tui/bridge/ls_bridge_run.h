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
