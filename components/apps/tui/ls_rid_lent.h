/* SPDX-License-Identifier: GPL-3.0-or-later
 * DRONES and WARDRIVE are independently loadable modules. Both can
 * describe a loan without loading the other or retaining its code. */
#pragma once
#include "ls_wireless.h"
#include "ls_i18n.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#pragma weak ls_wireless_lent

static inline int ls_rid_lent_text(char *out,size_t cap) {
    char who[32]=""; int64_t since=0;
    const bool on=ls_wireless_lent && ls_wireless_lent(who,&since);
    if(!strcmp(who,"lap")) who[0]=0;     /* a store app that gave no name */
    snprintf(out,cap,ls_tr("%s has the Wi-Fi chip."),who[0]?who:ls_tr("An app"));
    return on?(int)((esp_timer_get_time()-since)/1000000):0;
}
