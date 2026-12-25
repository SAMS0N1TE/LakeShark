/* Whether a task still stands in the kernel's list it says it stands in.

   A task that waits is an item in a list, a ring through the list's own end.
   Two things leave such a ring open or shorted: something wrote over it, or an
   item went in twice. The kernel only notices when the next task walks the list
   and never gets to its end, with the interrupts off. This follows the ring a
   bounded number of steps and says what is wrong with it.

   Addresses and a reader, no kernel headers, so the bench runs it on lists of
   its own. The layout is the kernel's without its integrity words; panic_crumb.c
   checks that at compile time. */
#ifndef LIST_CHECK_H
#define LIST_CHECK_H
#include <stdbool.h>
#include <stdint.h>

enum { LC_VALUE = 0, LC_NEXT = 4, LC_PREV = 8, LC_OWNER = 12, LC_IN = 16, LC_ITEM = 20 };      /* an item */
enum { LC_COUNT = 0, LC_END = 8, LC_LIST = 20 };                                               /* a list */
#define LC_MOST 128u

typedef struct {
    const char *what;           /* NULL: nothing wrong */
    uint32_t list, count, at;   /* the list (0: waits for nothing), what it says it holds, where the ring broke */
} list_check_t;

typedef bool (*list_word_t)(uint32_t at, uint32_t *word);

static inline list_check_t list_check(uint32_t item, uint32_t owner, list_word_t word)
{
    list_check_t r = {0};
    uint32_t w = 0;
#define LC_BAD(text, where) return (r.what = (text), r.at = (where), r)
    if (!word(item + LC_OWNER, &w) || w != owner) LC_BAD("the task's own item is written over", item);
    if (!word(item + LC_IN, &r.list)) LC_BAD("the task's own item is written over", item);
    if (!r.list) return r;
    const uint32_t end = r.list + LC_END;
    uint32_t at, before = end, n = 0;
    bool here = false;
    if (!word(r.list + LC_COUNT, &r.count) || !word(end + LC_NEXT, &at)) LC_BAD("its list lies outside the memory", r.list);
    while (at != end) {
        uint32_t back, in, next;
        if (!word(at + LC_NEXT, &next) || !word(at + LC_PREV, &back) || !word(at + LC_IN, &in)) LC_BAD("an item lies outside the memory", at);
        if (next == at) LC_BAD("an item follows itself", at);
        if (in != r.list) LC_BAD("an item of another list", at);
        if (back != before) LC_BAD("the way back is broken", at);
        here |= at == item;
        if (++n > LC_MOST) LC_BAD("the list has no end", at);
        before = at;
        at = next;
    }
    if (!word(end + LC_PREV, &w) || w != before) LC_BAD("the way back is broken", end);
    if (n != r.count) LC_BAD("it holds more or fewer than it says", r.list);
    if (!here) LC_BAD("the task is not in its own list", item);
#undef LC_BAD
    return r;
}
#endif
