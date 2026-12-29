/* Large letters that can be told apart: call signs, plates, codes. A letter takes
   4 cells across, its gap included, and 5 rows, the same room as lap_big_char
   with its gap. That one is made of whole cells, 3 by 5, where S is 5, O is 0
   and Q is all but 9. These are drawn with 7 by 15 dots: 0 has a stroke, Q a tail
   under its foot, M, N and W their diagonals.

       lap_letters(2, 4, "Q0BCN", LAP_ATTR(LAP_YELLOW, LAP_BLACK));

   A to Z (small letters are drawn as capitals), 0 to 9 and . , ? / = + - @ : ( ) ' " ! */
#ifndef LAP_LETTERS_H
#define LAP_LETTERS_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_LETTER_W 4
#define LAP_LETTER_H 5
bool lap_letter(int x, int y, char c, uint8_t attr);                    /* one, false when there is no figure for it */
int lap_letters(int x, int y, const char *text, uint8_t attr);          /* a word, a gap for what has no figure; returns the column after it */
/* The dots of a figure from the top, bit 6 the left one, to draw it in another way. */
bool lap_letter_dots(char c, uint8_t row[15]);

#ifdef __cplusplus
}
#endif
#endif
