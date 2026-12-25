/* SPDX-License-Identifier: GPL-3.0-or-later
 * The line that names a stopped UI. During the start-up picture there is no
 * screen yet, and this newlib reads a NULL %s: the report itself took the
 * board down and hid what had stopped. */
#pragma once
#include <stddef.h>
#include <stdio.h>

static inline int ui_stall_line(char *out, size_t n, int secs, const char *screen, const char *state)
{
    return snprintf(out, n, "E tui: UI stalled: no frame for %d s on %s; ls_tui %s",
                    secs, screen ? screen : "the start-up picture", state ? state : "?");
}
