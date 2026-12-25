/* main/ls_vfprintf.c: what printf writes to a FILE is byte for byte what
   snprintf makes, for short and long lines, while the shared line buffer is
   taken, with no memory, from inside a write, and on a stream that fails. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct _reent;
#define _REENT NULL
#define EXT_RAM_BSS_ATTR
static bool s_taken, s_no_memory;
static int s_mallocs, s_frees, s_fail_after = -1, s_nested;
static int t_print(FILE *fp, const char *fmt, ...);
static bool line_try(void) { if (s_taken) return false; s_taken = true; return true; }
static void *t_malloc(size_t n) { if (s_no_memory) return NULL; s_mallocs++; return malloc(n); }
static void t_free(void *p) { s_frees++; free(p); }
static size_t t_put(const void *b, size_t n, FILE *fp)
{
    if (s_nested) { s_nested--; t_print(fp, "<%s>", "inner"); }
    if (s_fail_after >= 0 && (size_t)s_fail_after < n) return (size_t)s_fail_after;
    return fwrite(b, 1, n, fp);
}
#define LINE_TRY() line_try()
#define LINE_FREE() (s_taken = false)
#define FORMAT(r, b, n, f, a) vsnprintf(b, n, f, a)
#define PUT(r, b, n, fp) t_put(b, n, fp)
#define malloc t_malloc
#define free t_free
#define _vfprintf_r t_vfprintf_r
#define vfprintf t_vfprintf
#include "../../main/ls_vfprintf.c"
#undef malloc
#undef free
#undef vfprintf

static int t_print(FILE *fp, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    const int n = t_vfprintf(fp, fmt, ap);
    va_end(ap);
    return n;
}
static int s_bad, s_checks;
#define CHECK(x) do { s_checks++; if (!(x)) { s_bad++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static char got[8192];
static int take(FILE *fp)
{
    const long n = ftell(fp);
    rewind(fp);
    const size_t r = fread(got, 1, sizeof(got) - 1, fp);
    got[r] = 0;
    rewind(fp);
    return (long)r >= n ? (int)n : -1;
}

int main(void)
{
    static char text[4001], want[8192];
    FILE *fp = tmpfile();
    if (!fp) { printf("no temporary file\n"); return 1; }
    setvbuf(fp, NULL, _IONBF, 0);
    for (int busy = 0; busy < 2; busy++)
        for (int len = 0; len <= 4000; len += len < 1100 ? 1 : 97) {
            memset(text, 'a' + len % 26, (size_t)len); text[len] = 0;
            s_taken = busy;
            const int n = t_print(fp, "%s|%d|%.3f|%c", text, len, len / 7.0, 'z');
            const int w = snprintf(want, sizeof(want), "%s|%d|%.3f|%c", text, len, len / 7.0, 'z');
            CHECK(s_taken == (bool)busy);
            CHECK(n == w); CHECK(take(fp) == w); got[w] = 0; CHECK(!strcmp(got, want));
        }
    CHECK(s_mallocs == s_frees && s_mallocs > 0);
    s_taken = false;
    /* A usual line takes no memory at all. */
    s_mallocs = 0;
    CHECK(t_print(fp, "%05d %-8s %lx %%\n", 42, "ab", 0xbeefUL) == 22); take(fp);
    CHECK(s_mallocs == 0);
    /* Nothing to say, nothing written. */
    CHECK(t_print(fp, "%s", "") == 0); CHECK(ftell(fp) == 0);
    /* No memory: the line is cut and still arrives. */
    s_no_memory = true;
    memset(text, 'q', 4000); text[4000] = 0;
    CHECK(t_print(fp, "%s", text) == 4000); CHECK(take(fp) == 511);
    s_taken = true;
    CHECK(t_print(fp, "%s", text) == 4000); CHECK(take(fp) == 47);
    s_taken = false; s_no_memory = false;
    /* A write that prints does not overwrite the line being written. */
    s_nested = 1; memset(text, 'n', 300); text[300] = 0;
    CHECK(t_print(fp, "%s", text) == 300);
    CHECK(take(fp) == 307); CHECK(!strncmp(got, "<inner>nnn", 10) && got[306] == 'n');
    CHECK(!s_taken);
    /* A full card: the error comes back and the buffer is free again. */
    s_fail_after = 3;
    CHECK(t_print(fp, "0123456789") == -1); CHECK(!s_taken);
    CHECK(t_print(fp, "%s", text) == -1);
    s_fail_after = -1;
    fclose(fp);
    printf("%s: %d checks\n", s_bad ? "FAILED" : "OK", s_checks);
    return s_bad != 0;
}
