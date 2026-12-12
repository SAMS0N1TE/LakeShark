#ifndef VDL2_H
#define VDL2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VDL2_SYM_RATE   10500
#define VDL2_SPS        10
#define VDL2_RATE       (VDL2_SYM_RATE * VDL2_SPS)
#define VDL2_MIN_IN     105000
#define VDL2_MAX_BITS   8192
#define VDL2_TEXT_MAX   220
#define VDL2_MAX_FRAME  1100

typedef struct {
    uint32_t syncs;
    uint32_t headers;
    uint32_t bad_header;
    uint32_t blocks_ok;
    uint32_t blocks_bad;
    uint32_t corrected;
    uint32_t frames;
    uint32_t bad_fcs;
    uint32_t acars;
    uint32_t acars_bad_bcs;
    uint32_t xid;
    uint32_t positions;
    uint32_t other;
    int32_t  last_ppm_x10;
    int32_t  last_offset_hz;
} vdl2_stats_t;

typedef struct {
    uint32_t addr;
    uint8_t  type;
    uint8_t  status;
} vdl2_addr_t;

typedef struct {
    vdl2_addr_t src, dst;
    uint8_t     control;
    const uint8_t *info;
    int         info_len;
    bool        air_to_ground;
} vdl2_frame_t;

typedef struct {
    uint32_t icao;
    bool     uplink;
    char     mode;
    char     reg[8];
    char     ack;
    char     label[3];
    char     block_id;
    char     msg_num[4];
    char     flight[7];
    bool     final_block;
    bool     bcs_ok;
    int      text_len;
    char     text[VDL2_TEXT_MAX + 1];
} vdl2_acars_t;

typedef enum { VDL2_POS_AIRCRAFT = 0, VDL2_POS_STATION } vdl2_pos_kind_t;

typedef struct {
    vdl2_pos_kind_t kind;
    uint32_t icao;
    float    lat, lon;
    int      alt_ft;
    bool     has_alt;
} vdl2_pos_t;

typedef struct {
    void (*frame)(void *user, const vdl2_frame_t *f);
    void (*acars)(void *user, const vdl2_acars_t *m);
    void (*position)(void *user, const vdl2_pos_t *p);
    void *user;
} vdl2_sink_t;

typedef struct vdl2 vdl2_t;

size_t   vdl2_size(void);
vdl2_t  *vdl2_init(void *mem, const vdl2_sink_t *sink);
void     vdl2_reset(vdl2_t *v);
bool     vdl2_set_rate(vdl2_t *v, uint32_t in_rate_hz);
void     vdl2_feed_u8(vdl2_t *v, const uint8_t *iq, size_t pairs);
void     vdl2_feed_s16(vdl2_t *v, const int16_t *iq, size_t pairs);
void     vdl2_feed_f32(vdl2_t *v, const float *iq, size_t pairs);
bool     vdl2_in_burst(const vdl2_t *v);
const vdl2_stats_t *vdl2_stats(const vdl2_t *v);

int      vdl2_avlc_parse(vdl2_t *v, const uint8_t *buf, int len);
void     vdl2_set_sink(vdl2_t *v, const vdl2_sink_t *sink);

uint16_t vdl2_crc16(const uint8_t *data, size_t len, uint16_t init);
int      vdl2_rs_decode(uint8_t *block, const int *erasures, int n_erasures);

#ifdef __cplusplus
}
#endif

#endif
