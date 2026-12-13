/* Native SD apps: node_napp.c, the SDK in sdk/include/napp.h. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../sdk/include/napp_core.h"

void napp_init(void);
bool napp_cmd(int argc, char **argv);   /* app open|close|do|putb|info; false: not one of these */
bool napp_capture(const char *line);
bool napp_alias(int argc, char **argv);   /* `NAME ARGS` for an SD app NAME: open it, `app do ARGS` */    /* true: the line was taken by `app putb` */
void napp_run(volatile bool *stop);     /* JOB_APP on the radio task */
const char *napp_name(void);            /* the open app, or NULL */
const char *napp_file(void);            /* its file name in /apps, without .elf */
bool napp_is_open(const char *file);    /* loaded (on the screen or not) */
bool napp_radio_of(const char *file);   /* its radio() is the job now */
const char *napp_radio_name(void);      /* the app whose radio() is the job, or NULL */
void napp_cache_all(void);              /* node_apps.c, after the list is read: every .elf into PSRAM */
unsigned napp_frame_ms(void);           /* the next frame the app on screen asked for, 0: none */
void napp_draw(uint32_t now);
bool napp_key(int key, uint32_t now);
void napp_tick(uint32_t now);
void napp_ble_in(const uint8_t a[6], uint8_t type, uint8_t pdu, int8_t rssi, const uint8_t *ad, unsigned len);   /* node_link.c */
void napp_nmea_line(const char *line);
int napp_slot(void);                     /* the app calling now (its slot), -1: none */
const char *napp_slot_name(int slot);    /* its file name */
void napp_hw_release(int slot);          /* node_napp_hw.c: its UART, PWM and GPIO go */
void napp_hw_init(void);
void napp_hw_manifest(int slot, const uint8_t *img, size_t len);   /* says which of its pin roles are unmapped */
void napp_line_out(const char *line);    /* node_emit: every line, to apps that asked (napp_lines) */   /* the GPS task: every line, to apps that asked */
