/* The console over the network (TCP 2324), for LakeShark Link and the
   terminalbay.com hub. See ls_netcon.c. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_NETCON_PORT 2324

/* Registers 'netcon' and, when it was left on, starts the service. */
void ls_netcon_init(void);

/* The screen feed ('term serial') follows the console that started it.
   ls_netcon_term_claim: called in the task running 'term serial', before
   the feed begins; it picks the network when that task is this service's.
   ls_netcon_term_owned: the feed is the network's (no UART wait or rate).
   ls_netcon_term_write: true when the bytes were the network's to send
   (sent, or dropped with the client gone); false: write them to the UART. */
void ls_netcon_term_claim(void);
bool ls_netcon_term_owned(void);
bool ls_netcon_term_write(const char *bytes, size_t n);

#ifdef __cplusplus
}
#endif
