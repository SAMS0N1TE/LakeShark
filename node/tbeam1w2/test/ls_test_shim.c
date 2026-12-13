/* The few harness symbols ls_test.c needs that LakeShark's full shim_impl.c
 * (ESP headers, audio player) provides. The node tests need only the diag
 * buffer; copied verbatim from LakeShark bench/harness/shim_impl.c. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define DIAG_CAP_LINES 64
#define DIAG_CAP_LEN 160
static char s_diag[DIAG_CAP_LINES][DIAG_CAP_LEN];
static int s_diag_n;
extern int ls_shim_log_enabled;   /* defined in ls_test.c */

void diag_vline(const char *tag, const char *fmt, va_list ap)
{
    char body[DIAG_CAP_LEN];
    vsnprintf(body, sizeof(body), fmt, ap);
    if (s_diag_n < DIAG_CAP_LINES)
        snprintf(s_diag[s_diag_n++], DIAG_CAP_LEN, "%s: %s", tag, body);
    if (ls_shim_log_enabled)
        fprintf(stderr, "[diag] %s: %s\n", tag, body);
}

void diag_line(const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag_vline(tag, fmt, ap);
    va_end(ap);
}

void        ls_diag_clear(void)  { s_diag_n = 0; }
int         ls_diag_count(void)  { return s_diag_n; }
const char *ls_diag_line(int i)  { return (i >= 0 && i < s_diag_n) ? s_diag[i] : ""; }

int ls_diag_contains(const char *needle)
{
    for (int i = 0; i < s_diag_n; i++)
        if (strstr(s_diag[i], needle)) return 1;
    return 0;
}
