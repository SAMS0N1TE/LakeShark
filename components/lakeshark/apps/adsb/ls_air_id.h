/* Who an aircraft is, in the one form its receivers can share. ADS-B and UAT
   hear the 24-bit address, ACARS the registration, VDL2 both: the address is
   the key, and a registration that has one in it is turned into it here. */
#ifndef LS_AIR_ID_H
#define LS_AIR_ID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t icao;        /* 24 bits, 0 not known */
    char reg[9];          /* on its tail, "" not known */
    char flight[9];       /* the flight it is flying, as it says it, "" not known */
} ls_air_id_t;

/* The address of a US registration (N1 to N99999, with up to two letters),
   which is counted out of it; 0 for every other one. */
uint32_t ls_air_icao_of(const char *reg);
/* And back. False where the address does not carry one. */
bool ls_air_reg_of(uint32_t icao, char *out, size_t cap);
/* The same aircraft: by the address when both have one, else by the tail. */
bool ls_air_same(const ls_air_id_t *a, const ls_air_id_t *b);

#ifdef __cplusplus
}
#endif
#endif
