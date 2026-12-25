/* One press of a remote, measured, and two presses compared. Pulses go in as
   microseconds, + carrier and - gap, the way lap_mixrf_burst gives them. Plain C,
   no lap_* calls: the firmware builds the same file.

       lap_press_t a, b;
       if (lap_press_read(burst.us, burst.count, &a)) ...      // the first press
       ...                                                     // later, the next one
       switch (lap_press_is(&a, &b)) {
       case LAP_PRESS_SAME: "the same code twice"
       case LAP_PRESS_OTHER_CODE: "the same sort of sender, another code"

   A burst holds the same frame several times over. Frames are what lies between
   gaps longer than six of the shortest pulses; the one that comes most often is
   taken, so a frame cut off at the start or the end of the capture does not
   count while a whole one is there. When only a cut one is there it is taken as
   it is, and its bits may begin some late: align by a few before comparing them.

   lap_press_t holds a fingerprint and no code: nothing can be sent from them. */
#ifndef LAP_PRESS_H
#define LAP_PRESS_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t print;             /* the fingerprint: equal for equal codes */
    uint16_t short_us;          /* the shortest pulse */
    uint16_t n;                 /* pulses and gaps in the frame */
    uint16_t bits;              /* 0: not a code of one pulse and one gap a bit */
    uint8_t times;              /* the frame came so often in this burst */
    uint8_t fsk;                /* yours to set; senders of different kinds are never alike */
} lap_press_t;
/* false: no frame in it, or noise. Looks at the first 512 pulses. */
bool lap_press_read(const int32_t *us, int n, lap_press_t *out);

enum { LAP_PRESS_UNSURE,        /* a frame was seen only once, so a fault cannot be told from another code */
       LAP_PRESS_SAME, LAP_PRESS_OTHER_CODE,    /* the same length and speed: same code, or another one */
       LAP_PRESS_OTHER };       /* another sort of sender */
int lap_press_is(const lap_press_t *a, const lap_press_t *b);

/* The bits of the frame lap_press_read chose, one 0 or 1 a byte, the first sent
   first. Each bit is a pulse and the gap after it: 1 is the pulse longer than its
   gap, 0 the gap longer. The pulse before the long gap closes the frame and counts
   as the last bit: a 24 bit remote gives 25. Returns how many, 0 when it is no such code. */
int lap_press_bits(const int32_t *us, int n, uint8_t *bit, int cap);

#ifdef __cplusplus
}
#endif
#endif
