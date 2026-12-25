#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "ls_inbox.h"

#ifdef __cplusplus
extern "C" {
#endif

void ls_inbox_mesh_poll(void);

/* Answer a line held in the inbox, on the network it came by: its sender for
   a private one, its channel otherwise. Says what became of it; *ok is
   whether it was handed on. */
const char *ls_inbox_answer(const ls_inbox_msg_t *to, const char *text, bool *ok);

#ifdef __cplusplus
}
#endif
