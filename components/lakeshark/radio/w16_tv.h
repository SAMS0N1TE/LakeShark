/* SPDX-License-Identifier: GPL-3.0-or-later
   LAKE TV through a Meshnology W16 (LR2021 on an ESP32-S3) on the USB host
   port: the receive half of board/tv_rx.h for a board with no LR2021 of its
   own (LS_TV_RX_USB). The W16 only receives. */
#ifndef LS_W16_TV_H
#define LS_W16_TV_H

#include <stdbool.h>
#include <stdint.h>
#include "usb/usb_host.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The ESP32-S3's own USB port; every S3 board has the same IDs. */
bool ls_w16_matches(uint16_t vid, uint16_t pid);
void ls_w16_probe_async(uint8_t dev_addr, usb_host_client_handle_t client);
bool ls_w16_note_removed(usb_device_handle_t device);
/* One is plugged in and set up. */
bool ls_w16_present(void);
/* A board with its own radio: something with those IDs is on the port, its
   module not loaded yet or the device not asked who it is. */
bool ls_w16_plugged(void);
typedef enum { W16_JOB_NONE, W16_JOB_READY, W16_JOB_MESH, W16_JOB_SWEEP } ls_w16_job_t;
ls_w16_job_t ls_w16_job(void);
int ls_w16_say(int argc, char **argv);
/* The `tv` console command: `lora tv` on boards with their own LR2021. */
void ls_w16_register_console(void);

#ifdef __cplusplus
}
#endif
#endif
