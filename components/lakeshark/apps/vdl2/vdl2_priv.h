#ifndef VDL2_PRIV_H
#define VDL2_PRIV_H

#include "vdl2.h"

#define V2_SYNC_SKIP  1
#define V2_PRE        16
#define V2_SYNC_BUF   (V2_PRE * VDL2_SPS)
#define V2_BITS_CAP   8480
#define V2_FRAME_BITS 8200
#define V2_MAX_BLOCKS 5

enum { V2_SEARCH = 0, V2_SYMBOLS };
enum { V2_DEC_HEADER = 0, V2_DEC_DATA };

struct vdl2 {
    vdl2_sink_t sink;
    vdl2_stats_t st;
    uint32_t in_rate;
    int dec, dec_n;
    float dec_k, dec_re, dec_im;
    float rr[V2_SYNC_BUF][2];
    bool ph_valid;
    float dc_a, dcx, dcy;
    float nco_hz, nco_cr, nco_ci, nco_wc, nco_ws;
    uint32_t frames_at_sync;
    float bq_b[2][3], bq_a[2][2];
    float z[2][2][2];
    float px, py, nxt, step;
    bool primed, dc_hold;
    float ph[V2_SYNC_BUF];
    int phi_idx, sk;
    float pherr[3];
    int state;
    float tn, rg[4][2];
    float prev_phi, dphi, theta, cw;
    int kprev;
    float pwr_lp, pwr_nf;
    int open_run, warm;
    uint32_t lfsr;
    int nbits, need_bits, dec_state;
    int datalen, datalen_octets, num_blocks, last_len, fec_octets;
    bool hdr_fixed;
    float sym_pwr;
    int sym_n;
    uint8_t bits[V2_BITS_CAP];
    uint8_t rs_tab[V2_MAX_BLOCKS][255];
    uint8_t hb[V2_BITS_CAP];
    uint8_t fbits[V2_FRAME_BITS];
    uint8_t fbuf[VDL2_MAX_FRAME + 8];
    uint8_t scratch[VDL2_MAX_FRAME + 8];
};

void v2_burst_decode(vdl2_t *v);
void v2_afc_update(vdl2_t *v);
int  v2_header_decode(vdl2_t *v);

#endif
