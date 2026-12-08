#ifndef LR20XX_IQ_LIMITS_H
#define LR20XX_IQ_LIMITS_H

#include <stdint.h>

#define LR20XX_IQ_MAX_PAIRS 32767u
#define LR20XX_IQ_MAX_RATE 1000000u
#define LR20XX_IQ_LIMIT_US 900000u
static const uint32_t lr20xx_iq_rates[] = {4800, 9600, 19200, 38400, 76800, 125000};

#define LR20XX_IQ_RATE_COUNT (sizeof(lr20xx_iq_rates) / sizeof(lr20xx_iq_rates[0]))

#endif
