/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "../../../app-sdk/include/lakeshark_app.h"
#define C6_FALLS (-1)
#define C6_SWEEP (-2)
#define C6_TOOLS (-3)
#define C6_DRONES (-4)
int ls_c6_send(int owner,const lap_c6_tx_t *plan);
int ls_c6_result(int owner,lap_c6_result_t *out);
int ls_c6_request(int owner,const lap_c6_plan_t *plan);
int ls_c6_poll(int owner,int16_t *iq,lap_c6_look_t *out);
void ls_c6_close(int owner);
bool ls_c6_serve(void);
uint32_t ls_c6_delivered(void);
