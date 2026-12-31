/* One frame to a tag and its answer, for the four 13.56 MHz technologies, on
   the keyboard's ST25R3916. Runs on the radio worker (ls_mixrf_look and
   ls_mixrf_job), which owns the chip and its wires. */
#ifndef NFC_LINK_H
#define NFC_LINK_H
#include "ls_nfc_suite.h"

typedef enum { NFL_A, NFL_B, NFL_F212, NFL_F424, NFL_V, NFL_TECHS } nfl_tech_t;
/* QUIET: nobody answered. BAD: something did, but it is torn or its check sum
   is wrong. CLASH: two at once. BUS: the chip itself did not do it. */
typedef enum { NFL_OK, NFL_QUIET, NFL_BAD, NFL_CLASH, NFL_BUS } nfl_answer_t;

/* Field on, NFC-A. False: another reader's field, or the chip fails. */
bool nfl_begin(const ls_nfc_suite_io_t *io);
void nfl_end(void);
bool nfl_mode(nfl_tech_t tech);         /* with the pause a tag needs before its first call */
/* The check sum is added and taken off here. n counts bytes; an answer of less
   than a byte (a Type 2 tag's ACK) is n 0 and its bits in nfl_bits(). With
   CLASH on NFC-V, n is how many whole bits came before the two disagreed. */
nfl_answer_t nfl_send(const uint8_t *tx, unsigned len, uint8_t *rx, unsigned cap, unsigned *n, unsigned wait_ms);
/* The calls before an NFC-A tag is selected, without check sums; len 0 is REQA. */
nfl_answer_t nfl_bare(const uint8_t *tx, unsigned len, uint8_t *rx, unsigned cap, unsigned *n);
unsigned nfl_bits(void);
uint8_t nfl_level(void);                /* the chip's own reading of the last answer, 0..15 */
uint8_t nfl_reg(uint8_t reg);           /* 0x02 bit 3: our field is on; 0x31 bit 6: another reader's */
bool nfl_rest(void);                    /* field off, the detector for other readers goes on */

/* Check sums, and NFC-V's own way of putting bits on the air. */
uint16_t nfl_crc_b(const uint8_t *p, unsigned n);       /* ISO 13239: NFC-B and NFC-V, low byte first */
uint16_t nfl_crc_f(const uint8_t *p, unsigned n);       /* FeliCa, high byte first */
unsigned nfl_v_encode(const uint8_t *in, unsigned n, uint8_t *out);     /* 4 n + 2 bytes */
/* raw: half bits, low bit first. Whole bytes in out, whole bits in *bits. */
nfl_answer_t nfl_v_decode(const uint8_t *raw, unsigned half, uint8_t *out, unsigned cap, unsigned *bits);
#endif
