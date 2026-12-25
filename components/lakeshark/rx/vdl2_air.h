/* Who is on a VDL2 channel: every frame that passed its check, whether or not
   it carried a message. Most of the link is short frames between an aircraft
   and a ground station, and this is where they can be seen. Written by the
   receiver's task, read by the screen. */
#ifndef LS_VDL2_AIR_H
#define LS_VDL2_AIR_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VDL2_AIR_MAX 256
enum { VDL2_K_DATA, VDL2_K_ACK, VDL2_K_LINK, VDL2_K_OTHER };   /* carries data, confirms, sets up the link */
typedef struct {
    int64_t us;
    uint32_t src, dst;
    uint16_t len;
    uint8_t src_type, dst_type;      /* 1 an aircraft, 4 and 5 ground stations, 7 everyone */
    uint8_t kind;
} vdl2_heard_t;

/* `control` is the frame's AVLC control byte, `len` what it carried. */
void vdl2_air_note(uint32_t src, uint8_t src_type, uint32_t dst, uint8_t dst_type, uint8_t control, int len, int64_t us);
uint32_t vdl2_air_total(void);
/* 0 is the newest. False past what is kept. */
bool vdl2_air_at(int back, vdl2_heard_t *out);
void vdl2_air_clear(void);

#ifdef __cplusplus
}
#endif
#endif
