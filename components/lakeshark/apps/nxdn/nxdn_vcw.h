#ifndef LS_NXDN_VCW_H
#define LS_NXDN_VCW_H

#include <stdbool.h>
#include <stdint.h>

#include "nxdn.h"

#ifdef __cplusplus
extern "C" {
#endif

int nxdn_vcw_decode(const uint8_t dibits[NXDN_VCW_DIBITS], int b[9], int *e0, int *e1);

#ifdef __cplusplus
}
#endif

#endif
