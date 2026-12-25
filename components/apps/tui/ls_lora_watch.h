/* What a listener learns from the LoRa packets it hears: whose they are
   (Meshtastic, LoRaWAN, MeshCore), what their unencrypted headers say, who
   sent them to whom, how long they were on the air, and each sender's own
   crystal offset. It decrypts nothing and sends nothing. Fed one packet at a
   time from any receiver; no screen, radio or card.
   Tests: bench/tests/test_lora_watch.c.

   A packet that was passed on carries the signal and the crystal of whoever
   passed it on, so only one heard straight from its sender counts toward
   that sender's level and offset. */
#ifndef LS_LORA_WATCH_H
#define LS_LORA_WATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LS_LW_SYNC_MESHTASTIC = 0x2B, LS_LW_SYNC_LORAWAN = 0x34, LS_LW_SYNC_PRIVATE = 0x12 };
typedef enum { LS_LW_BAD, LS_LW_MESHTASTIC, LS_LW_LORAWAN, LS_LW_MESHCORE, LS_LW_OTHER, LS_LW_KINDS } ls_lw_kind_t;

typedef struct {
    int64_t us;
    uint32_t hz, bw_hz;
    uint8_t ch, len, sf, sync;
    bool crc, fei_ok;
    bool no_crc;                /* the header says it carries no checksum: read as it came, crc is false */
    float rssi, snr;
    int32_t fei;                /* carrier offset, Hz */
    uint8_t data[255];
} ls_lw_packet_t;

#define LS_LW_NODES 40
#define LS_LW_LINKS 48
#define LS_LW_SIG 32
typedef struct {
    uint32_t id;
    uint8_t kind;               /* ls_lw_kind_t */
    bool short_id;              /* MeshCore: only the first byte of its key is known */
    char name[24], role;        /* from a MeshCore advert; role C R O S, 0 unknown */
    bool placed;                /* an advert said where it is */
    float lat, lon;
    uint32_t n, bytes, air_ms;  /* packets it made, however they got here */
    uint16_t straight;          /* of those, heard straight from it */
    int8_t hops;                /* fewest times one was passed on, -1 unknown */
    float rssi, best, snr;      /* of those heard straight */
    int8_t sig[LS_LW_SIG];
    uint8_t nsig;
    int64_t us;
    uint16_t nfei, odd;         /* crystal: packets that agree, packets far off */
    float mean, m2;
    int32_t fei;
    bool flagged;
} ls_lw_node_t;
typedef struct { uint8_t a, b; bool to_all; uint32_t n; int64_t us; } ls_lw_link_t;

typedef struct {
    uint32_t total, serial, kind[LS_LW_KINDS];
    uint64_t air_us;
    int nnode, nlink;
    ls_lw_node_t node[LS_LW_NODES];
    ls_lw_link_t link[LS_LW_LINKS];
} ls_lw_watch_t;

void ls_lw_reset(ls_lw_watch_t *w);
void ls_lw_feed(ls_lw_watch_t *w, const ls_lw_packet_t *p);

ls_lw_kind_t ls_lw_kind(const ls_lw_packet_t *p);
const char *ls_lw_kind_name(ls_lw_kind_t k);
/* Who made it; false when the header names nobody. `short_id`: MeshCore's
   one-byte form, in the top byte of the id. */
bool ls_lw_sender(const ls_lw_packet_t *p, uint32_t *id, bool *short_id);
/* Times it had been passed on when heard; -1 when the header cannot say. */
int  ls_lw_passed(const ls_lw_packet_t *p);

/* Microseconds on air, preamble to end: explicit header, CRC, coding 4/5 to
   4/8 as cr 1..4, slow symbols with the low-rate setting. */
uint32_t ls_lw_air_us(int sf, uint32_t bw_hz, int cr, int preamble, int len);
/* The same for a heard packet, with its network's usual preamble and 4/5. */
uint32_t ls_lw_packet_air_us(const ls_lw_packet_t *p);
/* The weakest a packet of this shape can be and still be read, in dB SNR. */
float ls_lw_snr_floor(int sf);
/* Spread of a sender's offset in Hz, one standard deviation; 0 for one packet. */
float ls_lw_spread(const ls_lw_node_t *n);

/* A node's name for a list: its advert's name, or its id as its network
   writes it. */
const char *ls_lw_node_name(const ls_lw_node_t *n, char *out, size_t len);
/* The packet in one line, and taken apart a line at a time. */
void ls_lw_line(const ls_lw_packet_t *p, char *out, size_t n);
typedef struct { char name[12]; char value[64]; } ls_lw_field_t;
int  ls_lw_explain(const ls_lw_packet_t *p, ls_lw_field_t *out, int max);
/* Where the header ends and what is encrypted (or unread) starts. */
int  ls_lw_header(const ls_lw_packet_t *p);

#ifdef __cplusplus
}
#endif
#endif
