#include <stdint.h>

#include "p25p2_vf.h"

extern "C" void nxdn_fx_encode_vcw(const int b[9], uint8_t vf[36])
{
    p25p2_vf v;
    v.encode_vcw(vf, b);
}

extern "C" int nxdn_fx_op25_vcw(const uint8_t vf[36], int b[9])
{
    p25p2_vf v;
    ls_p2_mbe_errs e{};
    return (int)v.process_vcw(&e, vf, b);
}
