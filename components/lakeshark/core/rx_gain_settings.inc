#include "../radio/rx_gain.h"
static atomic_int iq_steps[RX_GAIN_APPS];
static const char *const iq_keys[] = {"fm_iqstep", "p25_iqstep", "wf_iqstep", "rfs_iqstep"};

int rx_lr_choice(int app) { return iq_steps[app]; }

void rx_lr_choose(int app, int step, bool save)
{
    if ((unsigned)app >= RX_GAIN_APPS || (unsigned)step > 13) return;
    iq_steps[app] = step;
    if (save && s_nvs_ok && app != RX_LAP) sput_u8(iq_keys[app], step);
}

static void load_iq_steps(void)
{
    for (int i = 0; i < RX_LAP; i++) {
        uint8_t step = 0;
        iq_steps[i] = nvs_get_u8(s_nvs, iq_keys[i], &step) == ESP_OK && step <= 13 ? step : 0;
    }
    iq_steps[RX_LAP] = 0;
}
