/* P25 voice over the LAN (p25_net_voice.c). */
#ifndef P25_NET_VOICE_H
#define P25_NET_VOICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decoded voice, 8 kHz mono: sent on when `p25 net` set a host. */
void p25_net_voice(const int16_t *pcm8k, int n);
/* Also hand the decoded voice to `tap` (NULL: none), in the decoder's task:
   copy and return, never block. */
void p25_voice_set_tap(void (*tap)(const int16_t *pcm8k, int n));
/* `p25 net <ip> <port> | off`, or no arguments for the status. */
int p25_net_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif
