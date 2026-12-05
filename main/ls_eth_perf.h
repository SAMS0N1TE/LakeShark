#pragma once
/* `eth perf`: TCP throughput between a PC and the board, both ways, over
   whichever interface the PC reaches (the RJ45 cable, Wi-Fi or the hotspot).
   Off until asked, for a limited time, peers on the board's own networks
   only, nothing saved. The PC side is tools/eth_perf.py.

   Port 5201. The client sends four bytes: 'L' 'P', then 'U' (it sends, the
   board counts and answers "LSPERF rx <bytes> <us>\n" once the client
   half-closes) or 'D' (the board sends for the time asked, then closes),
   then the seconds, 1..30. One client at a time. */
#define LS_ETH_PERF_PORT 5201

/* argv[0] is "perf": `eth perf [secs 5..600 | off | status]`. */
int ls_eth_perf_command(int argc, char **argv);
