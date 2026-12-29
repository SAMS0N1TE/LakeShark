/* Writes the survey report (cell_paper.h) to the card, on a task of its own. */
#ifndef LS_CELL_PAPER_SAVE_H
#define LS_CELL_PAPER_SAVE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* source: the receiver in use, CELL_BY_*; place: the position too. False while
   one is being written, or without the memory for it. */
bool cell_paper_start(uint8_t source, bool place);
/* What to say of it, once: false when there is nothing new. */
bool cell_paper_news(char *out, size_t n);
#endif
