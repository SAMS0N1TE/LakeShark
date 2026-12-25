/* The W16's survey lines (radio/w16_spec.h): two halves make a pass. */
#include <stdio.h>
#include "ls_test.h"
#include "w16_spec.h"

static int passes;
static w16_spec_row_t got;
static void whole(const w16_spec_row_t *r, void *ctx) { (void)ctx; passes++; got = *r; }
static void say(w16_spec_text_t *t, const char *s, size_t step)
{
    for (size_t n = strlen(s); n; ) { const size_t k = n < step ? n : step; w16_spec_feed(t, (const uint8_t *)s, k, whole, NULL); s += k; n -= k; }
}
static void half(char *out, size_t n, const char *lead, unsigned long lo, unsigned long hi, unsigned first, int base)
{
    int at = snprintf(out, n, "%sSV %lu %lu %u ", lead, lo, hi, first);
    for (int i = 0; i < 64; i++) at += snprintf(out + at, n - (size_t)at, "%02x", base + i);
    snprintf(out + at, n - (size_t)at, "\r\n");
}

LS_CASE(two_halves_make_a_pass_however_they_are_cut)
{
    static w16_spec_text_t t;
    char a[256], b[256];
    half(a, sizeof(a), "w16> ", 902000000, 928000000, 0, 40);
    half(b, sizeof(b), "", 902000000, 928000000, 64, 90);
    for (size_t step = 1; step < 200; step += 13) {
        passes = 0;
        say(&t, "OK survey 902000000 928000000\r\n", step);
        say(&t, a, step);
        LS_EQ_INT(0, passes);
        say(&t, b, step);
        say(&t, "SP 915000000 -61.0 742ms 208\r\n", step);
        LS_EQ_INT(1, passes);
        LS_EQ_INT(-120, got.db[0]);
        LS_EQ_INT(-57, got.db[63]);
        LS_EQ_INT(-70, got.db[64]);
        LS_EQ_INT(-7, got.db[127]);
        LS_EQ_UINT(902000000u, got.lo_hz);
    }
}

LS_CASE(a_half_from_another_span_or_a_cut_line_makes_none)
{
    static w16_spec_text_t t;
    char a[256], b[256];
    passes = 0;
    half(a, sizeof(a), "", 902000000, 928000000, 0, 40);
    half(b, sizeof(b), "", 433000000, 435000000, 64, 40);
    say(&t, a, 64); say(&t, b, 64);
    LS_EQ_INT(0, passes);
    half(b, sizeof(b), "", 902000000, 928000000, 64, 40);
    say(&t, b, 64);
    LS_EQ_INT(1, passes);
    say(&t, b, 64);                                  /* its first half is used up */
    say(&t, a, 64);
    b[60] = 0; say(&t, b, 64); say(&t, "\r\n", 2);   /* lost the end of its line */
    memset(a, 'x', 255); a[255] = 0;                 /* longer than any line */
    say(&t, a, 64); say(&t, "\n", 1);
    LS_EQ_INT(1, passes);
}
