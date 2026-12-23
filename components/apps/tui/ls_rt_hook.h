/* What the ROUTINES module (tui/routines) hangs on in the firmware. The
   module may not be loaded: every pointer is NULL then and every flag false,
   which costs the callers one test. */
#ifndef LS_RT_HOOK_H
#define LS_RT_HOOK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Each Bluetooth advert, on the advert task: address least significant
       octet first, valid for the call only. */
    void (*advert)(const uint8_t addr[6], uint8_t type, int rssi, const uint8_t *data, size_t len, int64_t seen_us);
    void (*ui)(void);           /* every frame, on the UI task (ls_mod_poll) */
    /* A user app's message to the rules, on the UI task: 1 it happened, 2 an
       event it can report, 3 something it can do. */
    void (*said)(const char *app, uint32_t type, const void *data, size_t len);
    bool ble;                   /* keep the Bluetooth listener on */
    bool quiet_scan;            /* Wi-Fi scans only listen, no probe requests */
} ls_rt_hook_t;
extern volatile ls_rt_hook_t ls_rt_hook;

#ifdef __cplusplus
}
#endif
#endif
