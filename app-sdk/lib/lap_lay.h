/* What do the bytes mean? Packets of one length laid over each other: which
   bytes are always the same, which one counts, which move slowly like a
   temperature, which only ever take a few values, and where the checksum is.

       static lap_lay_t L;
       const uint8_t *p[32];                    // the oldest first, all `len` bytes long
       lap_lay_look(&L, p, n, len);
       L.b[4].kind, L.lost, L.check             // LAP_LAY_COUNTS, 2, "CRC-16 1021"

   The same packet sent again right away counts once. With fewer than four
   different ones nothing is claimed but what is the same. The checksum is found
   whatever its start value is, over the bytes from check_from to its place. */
#ifndef LAP_LAY_H
#define LAP_LAY_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_LAY_BYTES 96
#define LAP_LAY_PACKETS 64
enum { LAP_LAY_SAME, LAP_LAY_COUNTS, LAP_LAY_SLOW, LAP_LAY_FEW, LAP_LAY_JUMPS, LAP_LAY_CHECK, LAP_LAY_OPEN };   /* OPEN: too few packets to say */
typedef struct { uint8_t kind, min, max, values; int8_t step; } lap_lay_byte_t;    /* values: how many different ones */
typedef struct {
    int n, len;                         /* different packets looked at */
    lap_lay_byte_t b[LAP_LAY_BYTES];
    int lost;                           /* by the byte that counts; -1: none counts */
    int check_at, check_len, check_from;        /* check_len 0: none found */
    char check[20];
} lap_lay_t;
void lap_lay_look(lap_lay_t *l, const uint8_t *const *p, int n, int len);
const char *lap_lay_word(int kind);     /* "always the same", "counts" ... */

#ifdef __cplusplus
}
#endif
#endif
