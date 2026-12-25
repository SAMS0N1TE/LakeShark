/* printf to a FILE, through the formatter that snprintf already brings.

   newlib carries the formatter twice: once for strings, once for FILEs, about
   11 KB each with their tables. This is the FILE side in a few lines: format
   the line, then write it in one go. The write (console, SD card) then no
   longer runs on top of the formatter's 1.1 KB frame either, so a task that
   logs needs less stack than before.

   The line buffer is shared and only taken when it is free; a second task, or
   a write that itself prints, takes memory for its line instead. With no
   memory left a long line is cut, never lost. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include <reent.h>
#include <sys/lock.h>
#include "esp_attr.h"
static _lock_t s_lock;
#define LINE_TRY()  (_lock_try_acquire(&s_lock) == 0)
#define LINE_FREE() _lock_release(&s_lock)
#define FORMAT(r, b, n, f, a) _vsnprintf_r(r, b, n, f, a)
#define PUT(r, b, n, fp) _fwrite_r(r, b, 1, n, fp)
#endif

#define LINE 512
#define SMALL 48
static EXT_RAM_BSS_ATTR char s_line[LINE];

static int put(struct _reent *r, FILE *fp, const char *b, int cap, int n)
{
    const size_t len = n < cap ? (size_t)n : (size_t)cap - 1;
    return PUT(r, b, len, fp) == len ? n : -1;
}

int _vfprintf_r(struct _reent *r, FILE *fp, const char *fmt, va_list ap)
{
    va_list again;
    va_copy(again, ap);
    char small[SMALL];
    const bool shared = LINE_TRY();
    char *b = shared ? s_line : small;
    const int cap = shared ? LINE : SMALL;
    int n = FORMAT(r, b, cap, fmt, ap);
    if (n >= cap) {
        char *big = malloc((size_t)n + 1);
        if (big) {
            n = FORMAT(r, big, (size_t)n + 1, fmt, again);
            if (n > 0) n = put(r, fp, big, n + 1, n);
            free(big);
        } else {
            n = put(r, fp, b, cap, n);
        }
    } else if (n > 0) {
        n = put(r, fp, b, cap, n);
    }
    if (shared) LINE_FREE();
    va_end(again);
    return n;
}

int vfprintf(FILE *fp, const char *fmt, va_list ap)
{
    return _vfprintf_r(_REENT, fp, fmt, ap);
}
