#ifndef NODE_MESH_H
#define NODE_MESH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { NM_NET_NONE = 0, NM_NET_MESHCORE = 1, NM_NET_MESHTASTIC = 2 };
enum { NM_HOPS_UNKNOWN = 255 };

#define NM_FRAME_MAX 255
#define NM_PART_BYTES 96
#define NM_SENDS 6
#define NM_HEARD 12
#define NM_SIG_UNKNOWN INT16_MIN

typedef struct {
    uint8_t net, hops;
    uint32_t to, from, id;
    uint8_t hop_limit, hop_start, chan_hash, want_ack;
    uint8_t route, ptype, ver, path_count, path_size;
    bool advert;
    uint8_t adv_type;
    uint8_t key[8];
    uint32_t adv_ts;
    bool has_pos;
    double lat, lon;
    char name[24];
} nm_frame_t;

bool nm_decode(int net, const uint8_t *b, size_t n, nm_frame_t *out);
uint64_t nm_node_id(const nm_frame_t *f);

typedef struct {
    uint16_t seq, len;
    uint8_t net;
    char tag[4];
    uint32_t hz, node_ms;
    int16_t rssi_t, snr_t;
    uint8_t b[NM_FRAME_MAX];
} nm_rx_t;

enum { NM_TX_FREE = 0, NM_TX_WAIT, NM_TX_QUEUED, NM_TX_SENT, NM_TX_FAIL };

typedef struct {
    uint16_t seq, len, ref;
    uint8_t state, told;
    int8_t dbm;
    uint32_t ms, at;
    char why[16];
} nm_send_t;

typedef struct {
    uint8_t net, hops;
    uint64_t id;
    char name[24];
    int16_t rssi_t, snr_t;
    uint32_t at, count;
} nm_heard_t;

typedef struct {
    char preset[16];
    uint8_t net, sf, cr, sync;
    uint32_t hz;
    uint16_t bw_khz, pre;

    bool armed, latched, have_gate;
    int8_t dbm;
    int16_t pa_dc;
    char by[6];
    char why[24];

    uint32_t frames, mt, mc, dropped, sent, failed, refused;

    bool asm_on;
    uint8_t asm_next, asm_parts;
    uint16_t asm_crc;
    nm_rx_t cur;

    uint16_t tx_seq;
    nm_send_t sends[NM_SENDS];
    int send_head;

    nm_heard_t heard[NM_HEARD];
    int nheard;
} nm_t;

enum { NM_L_NONE = 0, NM_L_TAKEN, NM_L_FRAME, NM_L_DROP, NM_L_JOB, NM_L_GATE, NM_L_SEND, NM_L_ER, NM_L_STAT };

void nm_init(nm_t *m);
int nm_line(nm_t *m, const char *line, nm_rx_t *out);
uint16_t nm_crc16(const uint8_t *b, size_t n);
int nm_net_of_tag(const char *tag);
int nm_tx_lines(uint16_t seq, const uint8_t *b, size_t n, size_t limit, char *out, size_t stride, int max);
nm_send_t *nm_send_begin(nm_t *m, uint16_t len, uint16_t ref, uint32_t now);
nm_send_t *nm_send_find(nm_t *m, uint16_t seq);
const nm_heard_t *nm_heard_add(nm_t *m, const nm_frame_t *f, int16_t rssi_t, int16_t snr_t, uint32_t now);
void nm_clear(nm_t *m);

#define NM_IPC_RX_TOPIC "node.mesh.rx"
#define NM_IPC_TX_TOPIC "node.mesh.tx"
#define NM_IPC_TXR_TOPIC "node.mesh.txr"
#define NM_IPC_RX_TYPE 0x4E4D5201u
#define NM_IPC_TX_TYPE 0x4E4D5401u
#define NM_IPC_TXR_TYPE 0x4E4D5402u
#define NM_IPC_DATA 192
#define NM_IPC_HEAD 16
#define NM_IPC_CHUNK (NM_IPC_DATA - NM_IPC_HEAD)

typedef struct {
    uint8_t net, part, parts;
    uint16_t seq, len;
    uint32_t hz;
    int16_t rssi_t, snr_t;
} nm_ipc_head_t;

int nm_ipc_pack(const nm_ipc_head_t *h, const uint8_t *frame, uint8_t *out);
bool nm_ipc_unpack(const uint8_t *msg, size_t n, nm_ipc_head_t *h, const uint8_t **chunk, size_t *chunk_len);

typedef struct {
    bool on;
    uint16_t seq, len, have;
    uint8_t net, next, parts;
    uint8_t b[NM_FRAME_MAX];
} nm_join_t;

enum { NM_J_MORE = 0, NM_J_DONE, NM_J_BAD };
int nm_join(nm_join_t *j, const nm_ipc_head_t *h, const uint8_t *chunk, size_t chunk_len);

typedef struct {
    uint8_t state;
    uint16_t ref, seq;
    int8_t dbm;
    uint32_t ms;
    char why[16];
} nm_txr_t;

int nm_txr_pack(const nm_txr_t *r, uint8_t *out);
bool nm_txr_unpack(const uint8_t *msg, size_t n, nm_txr_t *r);

#endif
