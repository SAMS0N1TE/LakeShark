#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_INBOX_MAX 64
#define LS_INBOX_TEXT 200
#define LS_INBOX_THREADS 24
#define LS_INBOX_OUT 4
#define LS_INBOX_OUT_TTL_MS 120000u
#define LS_INBOX_LIVE_MS 3000u

enum { LS_INBOX_DM = 1, LS_INBOX_MINE = 2, LS_INBOX_SEEN = 4 };

enum {
    LS_INBOX_IN = 0,
    LS_INBOX_QUEUED,
    LS_INBOX_SENDING,
    LS_INBOX_SENT,
    LS_INBOX_HEARD,
    LS_INBOX_ACKED,
    LS_INBOX_FAILED,
    LS_INBOX_WAITING
};

enum { LS_INBOX_T_ALL = 0, LS_INBOX_T_CHAN, LS_INBOX_T_DM };
enum { LS_INBOX_OUT_TEXT = 1, LS_INBOX_OUT_POS = 2 };

typedef struct {
    uint64_t peer;
    uint64_t from;
    uint32_t id;
    uint32_t unix;
    uint32_t seq;
    int16_t rssi_tenths, snr_tenths;
    uint8_t net, chan, flags, state, hops, lang;
    char name[24];
    char chan_name[16];
    char text[LS_INBOX_TEXT];
} ls_inbox_msg_t;

typedef struct {
    uint64_t peer;
    uint64_t link_id;
    uint32_t newest;
    uint32_t unix;
    uint16_t unread, count;
    uint8_t kind, net, chan, link_net;
    uint8_t reply_net, nets;
    char name[24];
    char last[48];
} ls_inbox_thread_t;

typedef struct {
    uint64_t peer;
    uint32_t token;
    uint8_t net, kind, chan;
    char text[LS_INBOX_TEXT];
    double lat, lon;
} ls_inbox_out_t;

bool ls_inbox_put(const ls_inbox_msg_t *m);
bool ls_inbox_drop(uint8_t net, uint32_t id);
void ls_inbox_clear(void);
uint32_t ls_inbox_seq(void);

int ls_inbox_threads(ls_inbox_thread_t *out, int max);
bool ls_inbox_in(const ls_inbox_thread_t *t, const ls_inbox_msg_t *m);
int ls_inbox_msgs(const ls_inbox_thread_t *t, ls_inbox_msg_t *out, int max);
int ls_inbox_read(const ls_inbox_thread_t *t);
int ls_inbox_seen(uint8_t net, uint64_t peer, uint8_t chan);
void ls_inbox_read_all(void);
void ls_inbox_set_open(const ls_inbox_thread_t *t);
int ls_inbox_unread(void);
int ls_inbox_unread_net(uint8_t net);

uint32_t ls_inbox_queue(uint8_t net, uint8_t kind, uint64_t peer, uint8_t chan, const char *text,
                        double lat, double lon);
bool ls_inbox_take(uint8_t net, ls_inbox_out_t *out);
bool ls_inbox_live(uint8_t net);
void ls_inbox_tx_note(uint8_t net, bool on);
bool ls_inbox_tx(uint8_t net);
uint32_t ls_inbox_ms(void);
void ls_inbox_tick(void);

void ls_inbox_clock(uint32_t (*ms)(void));
uint32_t ls_inbox_now(void);

const char *ls_inbox_net_tag(uint8_t nets);

#ifdef __cplusplus
}
#endif
