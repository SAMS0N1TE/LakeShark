/* Optional PC fixture for apps using the C6 API. A poll advances the
 * simulation. Samples and completion stamps never leave the process. */
#pragma once
#include <stdlib.h>
#include <string.h>

static struct {
    bool reading, pending, finished;
    uint32_t sequence;
    lap_c6_plan_t plan;
    lap_c6_result_t result;
} sim_c6[LS_LAP_CONTEXTS];

static bool c6_attached(void)
{
    const char *value = getenv("LAPSIM_C6");
    return value && !strcmp(value, "fixture");
}

static void ls_c6_close(unsigned slot)
{
    memset(&sim_c6[slot], 0, sizeof(sim_c6[slot]));
}

static int ls_c6_request(unsigned slot, const lap_c6_plan_t *plan)
{
    if (!c6_attached()) return LAP_RX_ENODEV;
    if (!plan->center_hz || !plan->rate_hz) return LAP_RX_EINVAL;
    if (sim_c6[slot].pending) return LAP_RX_EBUSY;
    ls_c6_close(slot);
    sim_c6[slot].plan = *plan;
    sim_c6[slot].reading = true;
    return 0;
}

static int ls_c6_poll(unsigned slot, int16_t *iq, lap_c6_look_t *look)
{
    if (!c6_attached()) return LAP_RX_ENODEV;
    if (!sim_c6[slot].reading) return LAP_RX_EAGAIN;
    const lap_c6_plan_t *plan = &sim_c6[slot].plan;
    const uint32_t n = sim_c6[slot].sequence++;
    const unsigned step = plan->steps ? n % plan->steps : 0;
    *look = (lap_c6_look_t){
        .number = n + 1, .pairs = LAP_C6_PAIRS, .step = step,
        .center_hz = plan->center_hz + step * plan->step_hz, .rate_hz = plan->rate_hz,
        .device_us = plan->first_us + n * plan->every_us
    };
    static const int16_t tone[] = {1024, 0, -1024, 0};
    for (unsigned i = 0; i < LAP_C6_PAIRS; ++i) {
        iq[2*i] = tone[i & 3];
        iq[2*i+1] = tone[(i+3) & 3];
    }
    return LAP_C6_PAIRS;
}

/* Model only the simple finite-burst plan. No payload or waveform is sent. */
static int ls_c6_send(unsigned slot, const lap_c6_tx_t *plan)
{
    if (!c6_attached()) return LAP_RX_ENODEV;
    if (sim_c6[slot].pending || sim_c6[slot].reading) return LAP_RX_EBUSY;
    const unsigned bursts = plan->steps * plan->repeats;
    if (!plan->channel || !bursts || plan->channel + plan->steps > 14 ||
        plan->repeats > 8 || plan->dwell_us < 1000 || plan->dwell_us > 50000 ||
        plan->backoff_db < 16 || plan->backoff_db > 20 ||
        bursts * (plan->dwell_us + 10000u) > 300000u ||
        plan->count || plan->packet_bytes || plan->listen || plan->reserved) return LAP_RX_EINVAL;
    ls_c6_close(slot);
    sim_c6[slot].pending = true;
    sim_c6[slot].result = (lap_c6_result_t){
        .first_us = plan->first_us, .bursts = bursts,
        .off_us = plan->first_us + bursts * (plan->dwell_us + 10000u) - 10000u
    };
    return 0;
}

static int ls_c6_result(unsigned slot, lap_c6_result_t *out)
{
    if (!c6_attached()) return LAP_RX_ENODEV;
    if (sim_c6[slot].pending) {
        sim_c6[slot].pending = false;
        sim_c6[slot].finished = true;
        return 0;
    }
    if (!sim_c6[slot].finished) return LAP_RX_EAGAIN;
    *out = sim_c6[slot].result;
    sim_c6[slot].finished = false;
    return 1;
}
