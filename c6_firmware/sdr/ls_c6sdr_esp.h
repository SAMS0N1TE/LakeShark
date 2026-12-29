/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_C6SDR_ESP_H
#define LS_C6SDR_ESP_H
/* First line of app_main, before NVS, Wi-Fi, Bluetooth and the link: an image
   that nobody confirmed yet selects the other slot for the next start. */
void ls_c6sdr_first(void);
/* A Hosted control request got as far as sending its reply. */
void ls_c6sdr_hosted_rpc(void);
/* Beside ls_promisc_init: answers the P4. */
void ls_c6sdr_begin(void);
#endif
