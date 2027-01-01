#ifndef REC_OOK_PACKET_H
#define REC_OOK_PACKET_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
    size_t edge, remaining;
    uint32_t chip_us;       /* 0: 20 us, and a full packet runs on into the next */
} rec_ook_packet_t;
/* The chip that lets every stretch between two gaps of 4 ms fit one packet of
   `cap` bytes, from 20 us up to a sixth of the burst's short pulse. */
uint32_t rec_ook_chip_us(const int32_t *edges,size_t count,size_t cap);
/* MSB first; spaces >=4 ms are returned separately. With chip_us set, a
   stretch too long for one packet is parted at a space, which is returned. */
size_t rec_ook_packet(rec_ook_packet_t *s,const int32_t *edges,size_t count,
                      uint8_t *out,size_t cap,uint32_t *gap_us);
#endif
