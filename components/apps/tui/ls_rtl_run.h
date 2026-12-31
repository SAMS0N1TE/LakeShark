/* SPDX-License-Identifier: GPL-3.0-or-later
   The RTL-SDR at its full rate, for FALLS: a task that holds the dongle while
   a wide view is up and makes its rows (ls_rtl_wf.h). All of this is for the
   UI task, and none of it waits, but for ls_rtl_run_end. */
#ifndef LS_RTL_RUN_H
#define LS_RTL_RUN_H
#include <stdbool.h>

/* With FALLS on the screen ls_wf_source.c may ask for wide views; without it
   the dongle goes back to who had it. */
void ls_rtl_source_register(bool on);
/* Before the module leaves memory: back when the task is gone. */
void ls_rtl_run_end(void);
#endif
