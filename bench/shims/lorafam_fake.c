/* Simulator seam: sessions open, no fabricated on-air packets. */
#include "ls_lora_lr20xx.h"
#include "p25_state.h"
#include <string.h>
#ifdef LSSIM_AIR
#include "../tools/lssim_exp_air.h"
#endif

/* Simulator has no chip counters or running P25 front-end configuration. */
void p25_lr_get_cfg(p25_lr_cfg_t *out) { memset(out, 0, sizeof(*out)); }
/* No LR2021 here: the raw IQ option is refused. */
bool p25_lr_iq_select(bool enabled) { (void)enabled; return false; }
esp_err_t lr20xx_get_gfsk_rx_stats(lr20xx_gfsk_rx_stats_t *out)
{ (void)out; return ESP_ERR_NOT_SUPPORTED; }
static bool active;
esp_err_t lr20xx_exp_begin(lr20xx_engine_t engine, unsigned preset, unsigned channel, unsigned fec)
{
    (void)engine; (void)preset; (void)channel; (void)fec; active=true;
#ifdef LSSIM_AIR
    air_engine_begin((int)engine, preset, channel);
#endif
    return ESP_OK;
}
int lr20xx_exp_poll(uint8_t *buf, size_t size, lr20xx_engine_packet_t *out)
{
#ifdef LSSIM_AIR
    if (active && air_on()) return air_engine_poll(buf, size, out);
#endif
    (void)buf; (void)size; (void)out; return active ? 0 : -1;
}
esp_err_t lr20xx_exp_end(void) { active=false; return ESP_OK; }
