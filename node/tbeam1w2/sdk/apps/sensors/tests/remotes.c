/* SPDX-License-Identifier: GPL-3.0-only */
#include "remote_wave.h"
#include "ls_test.h"

static lr433_work_t work;
static lr433_msg_t out[4];
static int decode(remote_wave_t *w)
{
    lr433_capture_t c = wave_capture(w);
    return lr433_decode(&c, &work, out, 4);
}

LS_CASE(remote_sync_repeats_address_and_buttons)
{
    for (unsigned unit = 200; unit <= 464; unit += 264) {
        remote_wave_t w = {0};
        run_us(&w, false, 63);
        pwm_bits(&w, 0x0ABCD5, 24, unit);
        sync_pulse(&w, unit, 23);
        pwm_bits(&w, 0x0ABCD5, 24, unit);
        sync_pulse(&w, unit, 31);
        LS_EQ_INT(decode(&w), 1);
        LS_EQ_INT(lr433_proto_class(out[0].proto), LR433_REMOTE);
        LS_EQ_STR(out[0].model, "EV1527");
        LS_EQ_STR(out[0].id, "0ABCD");
        LS_EQ_INT(out[0].button, 5);
    }
    remote_wave_t w = {0};
    run_us(&w, false, 63);
    pwm_bits(&w, 0xF00100, 24, 204);
    sync_pulse(&w, 204, 31);
    pwm_bits(&w, 0xF0010F, 24, 204);
    LS_EQ_INT(decode(&w), 2);
    LS_EQ_INT(out[0].button, 0);
    LS_EQ_INT(out[1].button, 15);
}

LS_CASE(remote_rejects_wrong_length_gap_and_incomplete_tail)
{
    for (int bits = 23; bits <= 25; bits++) {
        remote_wave_t w = {0};
        run_us(&w, false, 63);
        pwm_bits(&w, 0xA12345, bits, 204);
        sync_pulse(&w, 204, bits == 24 ? 4 : 31);
        LS_EQ_INT(decode(&w), 0);
    }
    remote_wave_t w = {0};
    run_us(&w, false, 63);
    pwm_bits(&w, 0xA12345, 24, 204);
    run_us(&w, true, 204); /* capture ends on the sync mark */
    LS_EQ_INT(decode(&w), 0);
}
