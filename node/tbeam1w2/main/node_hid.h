/* The node as a Bluetooth mouse and remote (node_hid.c). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct ble_gatt_svc_def;
const struct ble_gatt_svc_def *hid_svcs(void);   /* HID, battery, device information */
void hid_enable(bool on);                        /* advertise as a mouse too, or let the host go */
bool hid_enabled(void);
bool hid_ready(void);                            /* a host is paired and listening */
uint16_t hid_host(void);
/* node_link.c's GAP handler tells it what happens */
bool hid_claims(uint16_t conn);
void hid_subscribe(uint16_t conn, uint16_t attr, bool notify);
void hid_encrypted(uint16_t conn, bool ok);
void hid_gone(uint16_t conn);
/* reports; false when no host takes them */
bool hid_mouse(int dx, int dy, unsigned buttons, int wheel);
bool hid_key(const char *name);   /* vol+ vol- mute next prev play up down left right enter esc */
void hid_status(char *out, unsigned cap);
void hid_forget(void);
