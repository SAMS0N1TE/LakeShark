#ifndef LS_WIFI_H
#define LS_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**/
/* SoftAP + HTTP file transfer, for getting photos and music on and off the board without giving up the RTL-SDR. */

esp_err_t ls_wifi_start(void);
esp_err_t ls_wifi_stop(void);
/* Worker only. Permanently inhibits all radio operations until P4 reboot. */
esp_err_t ls_wifi_c6_quiesce(void);
bool      ls_wifi_running(void);

/* The hotspot's password: this board's own, made once and kept (see
   ls_wifi_ap_pass.h). Renew makes and saves a new one, applied at once when
   the hotspot is up. Publish puts wifi.ap_ssid / wifi.ap_pass / wifi.ap_on
   and the wifi.ap_renew action where Settings can reach them. */
void      ls_wifi_ap_password(char *out, size_t cap);
esp_err_t ls_wifi_ap_password_renew(void);
void      ls_wifi_publish(void);

/* Station-mode API. */

/* Operations reject concurrent ownership with ESP_ERR_INVALID_STATE (scan
 * returns -1; status prints busy). No caller waits for another operation.
 * Underlying driver calls run on the calling task; automatic roam and
 * successful-join persistence use a worker, never the event/timer stacks. */
typedef struct {
    char    ssid[33];
    int     rssi;
    bool    secure;
    int     channel;
    uint8_t bssid[6], auth;
} ls_wifi_scan_ap_t;

typedef struct { bool connected; int saved; char ssid[33], ip[16]; } ls_wifi_link_status_t;
/* RAM only; unknown saved count (-1) until a normal credential operation loads it. */
void ls_wifi_link_status(ls_wifi_link_status_t *out);
esp_err_t ls_wifi_sta_join(const char *ssid, const char *pass);
esp_err_t ls_wifi_sta_leave(void);
esp_err_t ls_wifi_sta_forget(void);
esp_err_t ls_wifi_sta_forget_ssid(const char *ssid);
esp_err_t ls_wifi_sta_forget_all(void);
esp_err_t ls_wifi_sta_save(const char *ssid, const char *pass);
/* Returns copied count in MRU order, or -1 when busy/unavailable. */
int       ls_wifi_saved_list(char names[][33], int cap);
esp_err_t ls_wifi_sta_join_saved(const char *ssid);
esp_err_t ls_wifi_sta_autojoin(void);
/* The same, without the scan first: the boot path. */
esp_err_t ls_wifi_sta_autojoin_boot(void);
/* Rejoin saved networks only when stopped or exhausted; preserve an active join. */
esp_err_t ls_wifi_sta_ensure(void);
bool      ls_wifi_sta_gave_up(void);
/* A capture owns the radio (hopping channels, or listening with the link
   dropped): the station does not reconnect, and no attempt is counted, until
   the hold is released. Releasing it tries again at once. */
bool      ls_wifi_sdr_hold(bool hold);
void      ls_wifi_monitor_hold(bool hold);
int       ls_wifi_sta_scan(ls_wifi_scan_ap_t *out, int cap);
/* Copy recent scan results without touching the driver; preserves their time.
 * Returns 0 for absent/expired results, -1 when the operation gate is busy. */
int       ls_wifi_scan_cached(ls_wifi_scan_ap_t *out, int cap, int64_t *seen_us);
esp_err_t ls_wifi_sta_info(ls_wifi_scan_ap_t *out);
bool      ls_wifi_sta_running(void);
bool      ls_wifi_sta_connected(void);
/* The station's address, or "" when not associated. Reads the cached
   string set by IP_EVENT_STA_GOT_IP, so it is safe to call from a UI tick -
   ls_wifi_sta_status() serialises through the worker and can block. */
void      ls_wifi_sta_ip(char *out, int cap);
void      ls_wifi_sta_status(char *buf, int cap);

/* Fills a one-line human summary: AP state and STA state on one line. */
void      ls_wifi_status(char *buf, int cap);

#ifdef __cplusplus
}
#endif

#endif
