/* JSON lines from a LakeShark node (the T-Beam 1W), taken off the Bluetooth
   link the NODE app holds before they reach the app. LEARN (learn/) reads them
   and answers over the same link. The client is ls_lap_ble_client.c. */
#ifndef LS_NODE_LINES_H
#define LS_NODE_LINES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_NODE_LINE 512                /* the format stays under 480 */
#define LS_NODE_SAY  48

/* The client's side. How many bytes from the front of a notification were
   LEARN's; the rest is the app's. A line may come in any number of pieces. */
size_t ls_node_lines_take(const uint8_t *p, size_t n);
void   ls_node_lines_reset(void);       /* another link, or none */
/* The line to send now; 0 when none waits or the node has not spoken yet. */
size_t ls_node_say_take(char *out, size_t n);

/* LEARN's side, one task. */
bool ls_node_lines_waiting(void);
int  ls_node_lines_next(char *out, size_t n);   /* one line without its end, 0 none */
uint32_t ls_node_lines_lost(void);              /* too long, or nobody read them */
bool ls_node_linked(void);                      /* a node has spoken on this link */
/* "learn ack 9f31c0aa". False while the last one still waits, or no link. */
bool ls_node_say(const char *line);

#ifdef __cplusplus
}
#endif
#endif
