/* The same lines over Wi-Fi: the 1W answers on one port, to somebody who
   knows its key. The talk itself has no socket in it; ln_net_pull does. */
#ifndef LN_NET_H
#define LN_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LN_PORT 8377
#define LN_KEY  33                      /* the 32 hex digits the 1W shows, and their end */
#define LN_KEY_MAX 40                   /* room to type them in groups */
#define LN_ACKS 32

/* HMAC-SHA256. */
void ln_hmac(const uint8_t *key, size_t k, const uint8_t *msg, size_t n, uint8_t out[32]);
/* The 32 digits as they are kept; spaces, dashes and colons between them do
   not count. False: anything else. */
bool ln_key_clean(const char *typed, char out[LN_KEY]);
/* A dotted address of a home or office network. */
bool ln_private(const char *ip);

typedef struct {
    const char *key;
    uint32_t from, top, ack[LN_ACKS];
    uint32_t tab;                       /* in: the table `from` counts in; out: the 1W's, 0 unknown */
    int  acks;
    int  skip;                          /* each `learn ack` is answered with an end line of its own */
    bool proved, spoke;                 /* the answer is out; the 1W sent lines of its own */
} ln_talk_t;

typedef enum { LN_TALK_GO, LN_TALK_KEEP, LN_TALK_DONE, LN_TALK_KEY, LN_TALK_RESTART } ln_talk_say_t;
/* One line from the 1W. KEEP: it belongs in the table. `out` is what to send
   back, "" for nothing. RESTART: its table is a new one. */
ln_talk_say_t ln_talk(ln_talk_t *t, const char *line, char *out, size_t n);

typedef enum { LN_NET_OK, LN_NET_MORE, LN_NET_AWAY, LN_NET_KEY, LN_NET_CUT, LN_NET_RESTART } ln_net_t;
/* Everything after t->from into `buf` as lines; blocks, up to 6 s without a
   word. `got` is how much, t->top the last change. MORE: the buffer is full. */
ln_net_t ln_net_pull(const char *ip, uint16_t port, ln_talk_t *t, char *buf, size_t cap, size_t *got);

#endif
