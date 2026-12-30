#ifndef LS_ACTION_SIGNAL_H
#define LS_ACTION_SIGNAL_H

#include "ls_action.h"
#include <stddef.h>

/* Radio pages pass a selected frequency in Hz to the receive-only handoff. */
static inline bool ls_action_capture_signal(uint32_t hz)
{
    const ls_args_t args = {.n = 1, .v = {{.kind = LS_VAL_INT, .i = hz}}};
    return ls_action_call("signal.capture", &args, NULL, LS_CAP_UI | LS_CAP_TUNE) == LS_ACT_OK;
}

#endif
