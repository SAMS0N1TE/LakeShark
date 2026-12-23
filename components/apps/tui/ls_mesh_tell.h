/* MESH's part that is always in the firmware (ls_mesh_tell.c). */
#ifndef LS_MESH_TELL_H
#define LS_MESH_TELL_H

#include <stdbool.h>
#include <stdint.h>
#include "ls_mesh.h"
#include "ls_notify.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The same number for the same message, across a restart too. */
uint32_t ls_mesh_tell_mark(const ls_mesh_msg_t *m);
/* "MESH TX", "MESH ARM" or NULL. */
const char *ls_scr_mesh_tx_status(void);
bool ls_scr_mesh_notice(ls_notice_t *out);

#ifdef __cplusplus
}
#endif
#endif /* LS_MESH_TELL_H */
