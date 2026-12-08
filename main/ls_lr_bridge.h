#pragma once
/* LR BRIDGE: the lr2021-sdr bridge protocol (main/lr2021_bridge.h) over TCP,
   so SoapySDR's lr2021 driver, the lr2021-sdr host tools and anything else
   that speaks it stream the LR2021's I/Q from this board. Listens on the
   wired port when it is up, else Wi-Fi. Receives, and transmits I/Q bursts
   on the LF PA. */
/* Starts the server at boot when 'lrbridge on' was saved. After ls_eth_start. */
void ls_lr_bridge_start(void);
int ls_lr_bridge_command(int argc, char **argv);
