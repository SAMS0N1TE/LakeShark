/* Codes laid over each other bit by bit: where the second belongs on the
   first, and which bits stay. Goes with lap_press_bits, whose piece of a cut
   frame may begin some bits late. Plain C, no lap_* calls: the firmware
   builds the same file.

       int alike, over;
       const int at = lap_bits_lay(a, na, b, nb, 12, &alike, &over);
       // bit i of b stands under bit at + i of a; `alike` of the `over`
       // bits they share are equal */
#ifndef LAP_BITS_H
#define LAP_BITS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Tries every place up to `most` bits to either side. Codes of one length
   stay where they are unless another place fits clearly better: half of two
   codes that have nothing in common is equal by chance. */
int lap_bits_lay(const uint8_t *a, int na, const uint8_t *b, int nb, int most, int *alike, int *over);

/* Adds one code to a tally of `cols` columns, its first bit in column `at`.
   Start with the tally at zero. */
enum { LAP_BITS_ZERO = 1, LAP_BITS_ONE = 2, LAP_BITS_CHANGED = 3 };
void lap_bits_add(uint8_t *tally, int cols, const uint8_t *bit, int n, int at);

#ifdef __cplusplus
}
#endif
#endif
