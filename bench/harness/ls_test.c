#include "ls_test.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <process.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

int ls_shim_log_enabled = 0;

int ls_test_mkdir(const char *path)
{
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

int ls_test_rmdir(const char *path)
{
#ifdef _WIN32
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

void ls_test_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

FILE *ls_test_tmpfile(void)
{
#ifdef _WIN32
    char *path = _tempnam(NULL, "lst");
    if (!path) return NULL;
    int fd = _open(path, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY | _O_TEMPORARY,
                   _S_IREAD | _S_IWRITE);
    free(path);
    if (fd < 0) return NULL;
    FILE *f = _fdopen(fd, "w+b");
    if (!f) _close(fd);
    return f;
#else
    return tmpfile();
#endif
}

void ls_test_fixture_dir(char *buf, size_t n, const char *stem)
{
#ifdef _WIN32
    int pid = (int)_getpid();
#else
    int pid = (int)getpid();
#endif
    snprintf(buf, n, "%s-%d", stem, pid);
}

#define LS_MAX_CASES 256

typedef struct {
    const char *file;
    const char *name;
    ls_case_fn  fn;
    const char *xfail;   /* NULL for an ordinary case */
    int         line;    /* where the case is written; 0 when unknown */
    int         seq;     /* registration order, for a stable sort */
    int         frank;   /* registration order of the file's first case */
} ls_case_t;

static ls_case_t s_cases[LS_MAX_CASES];
static int       s_n_cases;
static int       s_failed_this_case;
static int       s_skipped_this_case;
static int       s_n_failures;

static const char *basename_of(const char *path)
{
    const char *a = strrchr(path, '/');
    const char *b = strrchr(path, '\\');
    const char *p = (a > b) ? a : b;
    return p ? p + 1 : path;
}

static ls_case_t *alloc_case(const char *file, const char *name, ls_case_fn fn)
{
    if (s_n_cases >= LS_MAX_CASES) {
        fprintf(stderr, "ls_test: too many cases, raise LS_MAX_CASES\n");
        exit(2);
    }
    ls_case_t *c = &s_cases[s_n_cases++];
    c->file  = basename_of(file);
    c->name  = name;
    c->fn    = fn;
    c->xfail = NULL;
    c->line  = 0;
    c->seq   = s_n_cases;
    return c;
}

void ls_register_at(const char *file, int line, const char *name, ls_case_fn fn)
{
    alloc_case(file, name, fn)->line = line;
}

void ls_register_xfail_at(const char *file, int line, const char *name, ls_case_fn fn,
                          const char *ticket)
{
    ls_case_t *c = alloc_case(file, name, fn);
    c->line = line;
    c->xfail = ticket;
}

/* The order cases run in. Constructors run in source order with gcc on
   Linux and in reverse with the Windows toolchain, and cases that share
   state (an app registered, a clock left set) were written and are gated
   against the Windows order. So every platform runs that one: files as
   first registered, and within a file from the last case written to the
   first. */
static int file_rank(const char *file)
{
    for (int i = 0; i < s_n_cases; i++)
        if (!strcmp(s_cases[i].file, file)) return s_cases[i].seq;
    return 0;
}
static int case_order(const void *pa, const void *pb)
{
    const ls_case_t *a = pa, *b = pb;
    if (a->frank != b->frank) return a->frank < b->frank ? -1 : 1;
    if (a->line != b->line) return a->line > b->line ? -1 : 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

void ls_register(const char *file, const char *name, ls_case_fn fn)
{
    alloc_case(file, name, fn);
}

void ls_register_xfail(const char *file, const char *name, ls_case_fn fn,
                       const char *ticket)
{
    alloc_case(file, name, fn)->xfail = ticket;
}

void ls_fail(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("    %s:%d  ", basename_of(file), line);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_failed_this_case = 1;
    s_n_failures++;
}

void ls_note(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("    . ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

void ls_skip(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("SKIP: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_skipped_this_case = 1;
}

int main(int argc, char **argv)
{
    const char *filter = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) ls_shim_log_enabled = 1;
        else                            filter = argv[i];
    }

    for (int i = 0; i < s_n_cases; i++) s_cases[i].frank = file_rank(s_cases[i].file);
    qsort(s_cases, (size_t)s_n_cases, sizeof(s_cases[0]), case_order);

    int run = 0, passed = 0, failed = 0, xfailed = 0, xpassed = 0, skipped = 0;
    for (int i = 0; i < s_n_cases; i++) {
        if (filter && !strstr(s_cases[i].name, filter)
                   && !strstr(s_cases[i].file, filter)) continue;
        run++;
        s_failed_this_case = 0;
        s_skipped_this_case = 0;
        ls_diag_clear();
        printf("  %-26s %s\n", s_cases[i].file, s_cases[i].name);
        fflush(stdout);
        int before = s_n_failures;
        s_cases[i].fn();
        int broke = s_failed_this_case;

        if (s_cases[i].xfail) {
            /* An expected failure is not a failure, and its assertion output
               is not evidence of anything, so it does not count either. */
            s_n_failures = before;
            if (broke) {
                xfailed++;
                printf("    XFAIL (known: %s)\n", s_cases[i].xfail);
            } else {
                xpassed++;
                failed++;
                printf("    XPASS - this is fixed now. Promote the case to a\n"
                       "           plain LS_CASE and close %s\n", s_cases[i].xfail);
            }
        } else if (broke) {
            failed++;
            printf("    FAIL\n");
        } else if (s_skipped_this_case) {
            skipped++;
        } else {
            passed++;
        }
        fflush(stdout);
    }

    printf("\n%d run, %d passed, %d failed", run, passed, failed);
    if (xfailed) printf(", %d known-failing", xfailed);
    if (skipped) printf(", %d skipped", skipped);
    if (xpassed) printf(", %d UNEXPECTEDLY FIXED", xpassed);
    printf(" (%d assertions failed)\n", s_n_failures);
    if (run == 0) { printf("no cases matched filter\n"); return 3; }
    if (skipped == run) return LS_SKIP_EXIT;
    return failed ? 1 : 0;
}
