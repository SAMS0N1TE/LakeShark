/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LAP_LTE_H
#define LAP_LTE_H
#include <math.h>
#include "../../components/lakeshark/apps/cell/lte_looks.h"
#ifdef __cplusplus
extern "C" {
#endif
/* One complete, channel-centred CU8 recording. For separate bursts use
 * lte_looks_add with the timestamp of each burst instead. Workspace must
 * be malloc-aligned. No file, radio or live cell book access. */
size_t lap_lte_workspace_size(void);
bool lap_lte_recording(lte_looks_t *out,const uint8_t *iq,size_t pairs,uint32_t rate,
                       void *workspace,size_t bytes,lte_sync_yield_fn cancel,void *arg);
/* One signed, interleaved C6 look. Provide two output bytes per pair.
 * Returns the amplitude multiplier relative to signed 16-bit full scale,
 * or zero on invalid input. The buffers must be separate. */
static inline float lap_lte_c6_cu8(const int16_t *iq, size_t pairs, uint8_t *out, size_t capacity)
{
    if (!iq || !out || !pairs || pairs > 16380 || capacity < 2*pairs) return 0;
    /* Fit the signed 10-bit values to the LTE decoder's byte input after
       removing I and Q DC. A shared scale preserves constellation angles. */
    int32_t sum[2]={0},low[2]={INT16_MAX,INT16_MAX},high[2]={INT16_MIN,INT16_MIN};
    for(unsigned i=0;i<2*pairs;i++){
        int v=iq[i],lane=i%2;
        sum[lane]+=v;
        if(v<low[lane])low[lane]=v;
        if(v>high[lane])high[lane]=v;
    }
    float mean[2]={(float)sum[0]/pairs,(float)sum[1]/pairs};
    float peak=128.f;
    for(int k=0;k<2;k++)peak=fmaxf(peak,fmaxf(high[k]-mean[k],mean[k]-low[k]));
    const float scale=120.f/peak;
    for(unsigned i=0;i<2*pairs;i++)out[i]=(uint8_t)(128.f+(iq[i]-mean[i%2])*scale);
    return scale*256.f;
}
/* A full lap_c6_read look at 16 MS/s lasts 1023.75 us. Convert the signed
 * interleaved I,Q pairs to CU8 using one scale for both lanes, then use
 * lte_resample_u8 to reach 1.92 MS/s. Add each look separately with its own
 * device timestamp corrected for the resampler's input margin. A PSS
 * threshold crossing is diagnostic; lte_looks_cell requires agreement
 * across looks. PBCH and SIB1 have separate CRC and consistency checks. */
#ifdef __cplusplus
}
#endif
#endif
