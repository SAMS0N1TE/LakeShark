/* A few boards that find each other by a short code and tell each other small
   things many times a second: a game, a group on a map, a shared remote.

   One board hosts, the others join with the code. Everybody talks to the host
   and the host passes on. When the host vanishes the next in line takes over,
   the others find it under the same code and everybody keeps his place.
   There is no server and nothing is ever acknowledged: what matters is said
   again and again, so a lost packet costs a moment.

   The app sends records: one byte of kind (3 to 15) and place, one byte of age,
   then what it likes, always the same length for a kind. Any way to send small
   packets will do; lap_meet_udp.h has the one for a shared Wi-Fi.

   A packet is 11 bytes round its records: magic and version, two bytes made
   from the code, the sender's place, a count, the time, and at the end four
   bytes that only somebody with the code can make. A packet with one thing
   wrong in it is dropped whole. The code keeps out strangers and noise; whoever
   listens to the air and tries every code will find it, so send no secrets. */
#ifndef LAP_MEET_H
#define LAP_MEET_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define LAP_MEET_MOST 8             /* boards, the host too */
#define LAP_MEET_CARD 8             /* bytes each says about himself: a call sign, a colour */
#define LAP_MEET_PACKET 256
#define LAP_MEET_CODE 5
#define LAP_MEET_LETTERS "BCDFGHJKLMNPQRSTVWXZ"     /* no vowels: no words */
typedef struct { char ip[16]; uint16_t port; } lap_meet_addr;
typedef enum { LAP_MEET_OFF, LAP_MEET_LOOKING, LAP_MEET_IN, LAP_MEET_HOST, LAP_MEET_AGAIN /* the host is gone, looking for the next */,
               LAP_MEET_NOBODY, LAP_MEET_FULL, LAP_MEET_PUT_OUT } lap_meet_state;
typedef struct {
    uint8_t size[16];               /* bytes of a record of each kind; 0 = no such kind. 0 to 2 are lap_meet's own */
    uint16_t everyone;              /* bit k: records of kind k are the host's and count for all; others are each one's own */
    bool (*check)(void *ctx, int kind, const uint8_t *rec);                 /* false: the packet is dropped */
    void (*got)(void *ctx, int slot, int kind, const uint8_t *rec, uint32_t when);
    bool (*send)(void *ctx, const lap_meet_addr *to, const void *data, size_t n);   /* to NULL: everybody near */
    void *ctx;
    uint32_t every;                 /* ms between packets while something is new, 0 = 125 */
} lap_meet_rules;
typedef struct { bool here; uint32_t id; uint8_t card[LAP_MEET_CARD]; } lap_meet_one;
typedef struct {
    lap_meet_rules r;
    lap_meet_state state;
    char code[LAP_MEET_CODE + 1];
    uint8_t key[32];
    uint16_t room;
    int me, host;
    lap_meet_one who[LAP_MEET_MOST];
    /* the rest is its own */
    struct { lap_meet_addr at; uint32_t heard, sent, listed; uint8_t in, out; bool any; int lag; } link[LAP_MEET_MOST];
    struct { uint8_t rec[32]; uint32_t when; uint8_t n, news; } last[LAP_MEET_MOST][16];
    uint8_t seen[LAP_MEET_MOST][LAP_MEET_MOST][16];
    uint32_t mine, since, heard, asked, listed, put_out[4], bytes_out, bytes_in, dropped, packets_out;
    int32_t ahead;                  /* the host's clock less ours, late by the packets' way */
    float trip;                     /* ms there and back, as the host measures it */
    bool timed, told, named;
    uint16_t names;                 /* when the list last read was sent; an older one that comes later says nothing */
    int from, nput;
} lap_meet_t;
/* id: any number made for this meeting (lap_random), never the board's own. */
void lap_meet_begin(lap_meet_t *m, const lap_meet_rules *r, uint32_t id, const uint8_t card[LAP_MEET_CARD]);
void lap_meet_code(uint32_t random, char out[LAP_MEET_CODE + 1]);
bool lap_meet_open(lap_meet_t *m, const char *code, bool host, uint32_t now);
void lap_meet_leave(lap_meet_t *m);
void lap_meet_put_out(lap_meet_t *m, int slot);                             /* the host's */
void lap_meet_heard(lap_meet_t *m, const lap_meet_addr *from, const void *data, size_t n, uint32_t now);
/* A record of one's own, true at `now`. The newest of each kind is what goes out. */
void lap_meet_say(lap_meet_t *m, int kind, const uint8_t *rec, uint32_t now);
void lap_meet_update(lap_meet_t *m, uint32_t now);                          /* every frame */
uint32_t lap_meet_clock(const lap_meet_t *m, uint32_t now);                 /* ms, the same for everybody */
int lap_meet_count(const lap_meet_t *m);
#endif
