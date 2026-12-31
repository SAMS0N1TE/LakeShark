/* What the LoRa chip's I/Q gives the FM app for a FREQS mode: the FM app's own
   rule (fm_lr_dsp.h), asked before it is open. The LR2021 has broadcast FM,
   narrow FM, the AM family with SSB and CW, and the data modes; the SX1262
   has narrow FM and data. */
#pragma once
#include "ls_freqs.h"
#include "ls_radio_select.h"
#include "apps/fm/fm_lr_dsp.h"
static inline bool ls_freq_lora_carries(int mode, uint32_t hz)
{
    int fm;
    switch (mode) {
    case LS_FM_WFM: case LS_FM_APT: fm = FM_MODE_WFM; break;
    case LS_FM_AM: case LS_FM_SAM: case LS_FM_DSB:
    case LS_FM_USB: case LS_FM_LSB: case LS_FM_CW: fm = FM_MODE_AM; break;
    case LS_FM_ACARS: case LS_FM_VDL2: fm = FM_MODE_ACARS; break;
    case LS_FM_POCSAG: fm = FM_MODE_POCSAG; break;
    case LS_FM_APRS: fm = FM_MODE_APRS; break;
    case LS_FM_AIS: fm = FM_MODE_AIS; break;
    default: fm = FM_MODE_LISTEN; break;
    }
    return ls_rsel_sx_iq() ? fm_sx_supported(hz, fm) : fm_lr_supported(hz, fm);
}
