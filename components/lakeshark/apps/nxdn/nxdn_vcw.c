#include "nxdn_vcw.h"

#include "../../audio/ambe_vcw.h"

/* NXDN EHR carries the same AMBE+2 codeword as DMR and P25 Phase 2, with
   the same interleave, so the decode itself lives in audio/ambe_vcw.c and
   this is only the shape the NXDN receive path asks for. */
int nxdn_vcw_decode(const uint8_t dibits[NXDN_VCW_DIBITS], int b[9], int *e0, int *e1)
{
    return ambe_vcw_decode_dibits(dibits, b, e0, e1);
}
