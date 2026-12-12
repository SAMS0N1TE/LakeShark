#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_NODES_MAX 256
#define LS_NODES_PATH "/sdcard/lakeshark/nodes.bin"
#define LS_NODES_MAX_AGE_S (7u * 24u * 3600u)

enum {
    LS_NODE_NET_NONE = 0,
    LS_NODE_NET_MESHCORE = 1,
    LS_NODE_NET_MESHTASTIC = 2,
    LS_NODE_NET_LORAWAN = 3,
    LS_NODE_NET_PARTY = 4,
    LS_NODE_NETS
};

enum {
    LS_NODE_ROLE_UNKNOWN = 0,
    LS_NODE_ROLE_CLIENT = 1,
    LS_NODE_ROLE_REPEATER = 2,
    LS_NODE_ROLE_ROOM = 3,
    LS_NODE_ROLE_SENSOR = 4,
    LS_NODE_ROLE_TRACKER = 5,
    LS_NODE_ROLE_GATEWAY = 6
};

enum {
    LS_NODE_F_POS = 1,
    LS_NODE_F_ALT = 2,
    LS_NODE_F_KEY = 4,
    LS_NODE_F_FAV = 8
};

enum {
    LS_NODE_SRC_NONE = 0,
    LS_NODE_SRC_MESH = 1,
    LS_NODE_SRC_APP = 2,
    LS_NODE_SRC_WARDRIVE = 3,
    LS_NODE_SRC_PARTY = 4,
    LS_NODE_SRC_LOAD = 5
};

#define LS_NODE_VIA_BLE_NODE 0x40
#define LS_NODE_VIA_UNKNOWN 0xFF
#define LS_NODE_HOPS_UNKNOWN 0xFF
#define LS_NODE_SIG_UNKNOWN INT16_MIN

typedef struct {
    uint64_t id;
    uint64_t link_id;
    int64_t heard_us;
    char name[24];
    char short_name[8];
    uint8_t key_fp[8];
    int32_t lat_e7, lon_e7;
    int32_t alt_m;
    uint32_t fix_unix;
    uint32_t heard_unix;
    uint32_t seq;
    int16_t rssi_tenths, snr_tenths;
    uint16_t heard_n;
    uint8_t net, link_net;
    uint8_t role;
    uint8_t hops;
    uint8_t via;
    uint8_t src;
    uint8_t flags;
    uint8_t pad[3];
} ls_node_t;

void ls_node_init(ls_node_t *n, uint8_t net, uint64_t id);

void ls_nodes_heard(const ls_node_t *n);
void ls_nodes_restore(const ls_node_t *n);

bool ls_nodes_get(uint8_t net, uint64_t id, ls_node_t *out);
int ls_nodes_copy(ls_node_t *out, int max, uint8_t need_flags);
int ls_nodes_since(uint32_t after_seq, ls_node_t *out, int max, uint32_t *last_seq);
int ls_nodes_count(void);
uint32_t ls_nodes_seq(void);
uint32_t ls_nodes_rev(void);

bool ls_nodes_link(uint8_t net_a, uint64_t id_a, uint8_t net_b, uint64_t id_b);
bool ls_nodes_unlink(uint8_t net, uint64_t id);
bool ls_nodes_set_fav(uint8_t net, uint64_t id, bool fav);
bool ls_nodes_clear_pos(uint8_t net, uint64_t id);
bool ls_nodes_forget(uint8_t net, uint64_t id);
void ls_nodes_clear(uint8_t net);
int ls_nodes_age(uint32_t max_age_s);

bool ls_nodes_save(const char *path);
int ls_nodes_load(const char *path);
bool ls_nodes_dirty(void);
void ls_nodes_tick(int64_t now_us);

uint32_t ls_nodes_age_s(const ls_node_t *n);
const char *ls_node_net_tag(uint8_t net);
uint8_t ls_node_net_from_tag(const char *tag);
uint8_t ls_node_role_meshtastic(uint8_t mt_role);
uint64_t ls_node_id_from_hex(const char *hex);
uint64_t ls_node_id_from_name(const char *s);

void ls_nodes_clock(uint32_t (*unix_now)(void), int64_t (*mono_us)(void));

#ifdef __cplusplus
}
#endif
