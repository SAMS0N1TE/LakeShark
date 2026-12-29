/* Numbers packed into as few bits as they need, for packets and small files.
   Writing or reading past the end sets `bad` and changes nothing else, so one
   look at it after the last field is enough. */
#ifndef LAP_PACK_H
#define LAP_PACK_H
#include <stdbool.h>
#include <stdint.h>
#include "lap3d.h"
typedef struct { uint8_t *b; int bits, at; bool bad; } lap_pack_t;
void lap_pack_open(lap_pack_t *p, void *bytes, int n);              /* to write (clears the bytes) */
void lap_pack_read(lap_pack_t *p, const void *bytes, int n);        /* to read; never writes to them */
void lap_pack_put(lap_pack_t *p, uint32_t v, int bits);             /* the low 1 to 32 bits of v */
uint32_t lap_pack_get(lap_pack_t *p, int bits);
/* A number between lo and hi in steps of (hi - lo) / 2^bits; outside it is held at the end. bits up to 24. */
void lap_pack_put_real(lap_pack_t *p, float v, float lo, float hi, int bits);
float lap_pack_get_real(lap_pack_t *p, float lo, float hi, int bits);
/* An angle in degrees, any number of turns; back it comes as 0 to 360. */
void lap_pack_put_angle(lap_pack_t *p, float deg, int bits);
float lap_pack_get_angle(lap_pack_t *p, int bits);
/* An attitude in 32 bits, a quarter of a degree off at worst. */
void lap_pack_put_turn(lap_pack_t *p, l3_quat q);
l3_quat lap_pack_get_turn(lap_pack_t *p);
/* A vector of any length up to 2^14 in 31 bits: fine when it is short, coarse when it is long. */
void lap_pack_put_vec(lap_pack_t *p, l3_vec v);
l3_vec lap_pack_get_vec(lap_pack_t *p);
#endif
