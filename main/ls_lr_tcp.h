#pragma once
/* rtl_tcp server for the LR2021: SDR++, SDR#, GQRX or rtl_tcp clients connect
   to the board's address (wired or Wi-Fi) and receive its I/Q. */
/* Starts the server at boot when 'lrtcp on' was saved. After ls_eth_start. */
void ls_lr_tcp_start(void);
int ls_lr_tcp_command(int argc, char **argv);
