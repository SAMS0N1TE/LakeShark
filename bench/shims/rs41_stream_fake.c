/* Bench experiments without a stream source receive no RS41 bytes. */
#include "ls_lora.h"
#ifdef LSSIM_AIR
#include "../tools/lssim_exp_air.h"
#endif
int ls_lora_fsk_stream_read(uint8_t *buf, size_t n, bool *restarted)
{
#ifdef LSSIM_AIR
    if (air_on()) return air_stream(buf, n, restarted);
#endif
    (void)buf; (void)n; if (restarted) *restarted = false; return 0;
}
