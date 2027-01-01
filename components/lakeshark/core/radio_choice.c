#include "radio_choice.h"

#include <string.h>

#include "settings.h"
#include "radio_endpoint.h"

int ls_rsel_unpack(uint64_t packed, int job)
{
    if (job < 0 || job > 15) return -1;
    const int v = (int)((packed >> (4 * job)) & 0xF);
    return v == 0xF ? -1 : v;
}

uint64_t ls_rsel_pack(uint64_t packed, int job, int radio)
{
    if (job < 0 || job > 15 || radio < -1 || radio > 14) return packed;
    const uint64_t nibble = radio < 0 ? 0xF : (uint64_t)radio;
    return (packed & ~(0xFull << (4 * job))) | (nibble << (4 * job));
}

ls_rsel_radio_t ls_rsel_saved(ls_rsel_job_t job)
{
    if (job < 0 || job >= LS_RSEL_JOBS) return LS_RSEL_NONE;
    const int r = settings_get_radio_choice((int)job);
    return r >= 0 && r < LS_RSEL_RADIOS ? (ls_rsel_radio_t)r : LS_RSEL_NONE;
}

static bool plugged(const char *id)
{
    ls_radio_endpoint_info_t info;
    return ls_radio_endpoint_get(id, &info) == LS_RADIO_OK && info.present;
}

int ls_rsel_gain_max(ls_rsel_job_t job)
{
    const char *id = ls_rsel_sdr_endpoint(job);
    return id && !strcmp(id, LS_RADIO_ENDPOINT_HACKRF_USB) ? LS_RSEL_GAIN_MAX_HACKRF
                                                           : LS_RSEL_GAIN_MAX_RTL;
}

/* FM's job for the mode it is in (app_fm.c); absent where FM is not built. */
int lakeshark_fm_radio_job(void) __attribute__((weak));

const char *ls_rsel_gain_field(const char *app_name)
{
    if (!app_name) return "gain";
    int job = -1;
    if (!strcmp(app_name, "P25")) job = LS_RSEL_P25;
    else if (!strcmp(app_name, "ADS-B")) job = LS_RSEL_ADSB;
    else if (!strcmp(app_name, "REC")) job = LS_RSEL_SUBGHZ_READ;
    else if (!strcmp(app_name, "FM")) job = lakeshark_fm_radio_job ? lakeshark_fm_radio_job() : LS_RSEL_FM;
    if (job < 0 || job >= LS_RSEL_JOBS) return "gain";
    const char *id = ls_rsel_sdr_endpoint((ls_rsel_job_t)job);
    return id && !strcmp(id, LS_RADIO_ENDPOINT_HACKRF_USB) ? "gainh" : "gain";
}

const char *ls_rsel_sdr_endpoint(ls_rsel_job_t job)
{
    const ls_rsel_radio_t r = ls_rsel_receiver_choice(job);
    if (r == LS_RSEL_SDR_RTL && plugged(LS_RADIO_ENDPOINT_RTL_USB)) return LS_RADIO_ENDPOINT_RTL_USB;
    if (r == LS_RSEL_SDR_HACKRF && plugged(LS_RADIO_ENDPOINT_HACKRF_USB)) return LS_RADIO_ENDPOINT_HACKRF_USB;
    if (plugged(LS_RADIO_ENDPOINT_RTL_USB)) return LS_RADIO_ENDPOINT_RTL_USB;
    if (plugged(LS_RADIO_ENDPOINT_HACKRF_USB)) return LS_RADIO_ENDPOINT_HACKRF_USB;
    return NULL;
}

#ifdef ESP_PLATFORM
ls_rsel_radio_t ls_rsel_receiver_choice(ls_rsel_job_t job)
{
    const char *ls_radio_borrow_endpoint(ls_rsel_job_t) __attribute__((weak));
    const char *borrowed = ls_radio_borrow_endpoint ? ls_radio_borrow_endpoint(job) : NULL;
    if (borrowed) return !strcmp(borrowed, LS_RADIO_ENDPOINT_HACKRF_USB) ? LS_RSEL_SDR_HACKRF : LS_RSEL_SDR_RTL;
    return ls_rsel_saved(job);
}
#endif
