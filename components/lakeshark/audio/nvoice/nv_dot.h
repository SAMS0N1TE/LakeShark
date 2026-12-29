#ifndef NV_DOT_H
#define NV_DOT_H
#include <stdint.h>

/* What the layers pass on: 16 bits. 8 bits cost as much here and shift the
   bands by 1.5 to 3.6 dB. */
#ifdef NV_ACT8
typedef int8_t nv_act_t;
#define NV_ACT_MAX 127.0f
#else
typedef int16_t nv_act_t;
#define NV_ACT_MAX 32767.0f
#endif

/* The hot loop: sum of w[i] * x[i], n a multiple of 16, at most 256. */
static inline int32_t nv_dot_c(const int8_t *w, const nv_act_t *x, int n)
{
    int32_t s = 0;
    for (const int8_t *end = w + n; w < end; w += 8, x += 8)
        s += w[0] * x[0] + w[1] * x[1] + w[2] * x[2] + w[3] * x[3] + w[4] * x[4] + w[5] * x[5] + w[6] * x[6] + w[7] * x[7];
    return s;
}
/* The same of two rows of 16 bits, n at most 256; the last 15 bits of the sum go. */
static inline float nv_dot16_c(const int16_t *a, const int16_t *b, int n)
{
    int64_t s = 0;
    for (int i = 0; i < n; i++) s += a[i] * b[i];
    return (float)(int32_t)(s >> 15) * 32768.0f;
}

/* On the ESP32-P4's vector unit. w, x, a and b are 16-byte aligned and up to
   32 bytes past their ends are read. Rules for it here (p25_os4_nn_pie.S):
   never q3, which the system does not save on a task switch, no hardware
   loops, only on a task whose stack is not in the LP memory.

   Chips before and from revision 3 have the same instructions in different
   encodings. The firmware and its modules are built for one of the two. An app
   is not: it takes both from nv_dot_words.h, which app-sdk/voice/make_words_pie.py
   writes from the lines below, and picks by the chip. */
#define NV_DOT_ASM                          /* a4 w, a5 x, a3 n / 16; a2 the sum */ \
    "esp.zero.xacc\n\t"                     \
    "esp.vldext.s8.ip q4, q5, a4, 16\n\t"   \
    "esp.vld.128.ip q0, a5, 16\n\t"         \
    "andi a2, a3, 1\n\t"                    \
    "esp.vld.128.ip q1, a5, 16\n\t"         \
    "srli a3, a3, 1\n\t"                    \
    "beqz a2, 1f\n\t"                       \
    "esp.vmulas.s16.xacc.ld.ip q0, a5, 16, q0, q4\n\t" \
    "esp.vmulas.s16.xacc.ld.ip q1, a5, 16, q1, q5\n\t" \
    "esp.vldext.s8.ip q4, q5, a4, 16\n\t"   \
    "beqz a3, 2f\n"                         \
    "1:\n\t"                                \
    "esp.vmulas.s16.xacc.ld.ip q0, a5, 16, q0, q4\n\t" \
    "esp.vmulas.s16.xacc.ld.ip q1, a5, 16, q1, q5\n\t" \
    "esp.vldext.s8.ip q4, q5, a4, 16\n\t"   \
    "addi a3, a3, -1\n\t"                   \
    "esp.vmulas.s16.xacc.ld.ip q0, a5, 16, q0, q4\n\t" \
    "esp.vmulas.s16.xacc.ld.ip q1, a5, 16, q1, q5\n\t" \
    "esp.vldext.s8.ip q4, q5, a4, 16\n\t"   \
    "bnez a3, 1b\n"                         \
    "2:\n\t"                                \
    "esp.movx.r.xacc.l a2\n\t"
#define NV_DOT16_ASM                        /* a4 a, a5 b, a3 n / 8; a2 the sum, a0 its bits from 32 on */ \
    "esp.zero.xacc\n"                       \
    "1:\n\t"                                \
    "esp.vld.128.ip q0, a4, 16\n\t"         \
    "esp.vld.128.ip q1, a5, 16\n\t"         \
    "addi a3, a3, -1\n\t"                   \
    "esp.vmulas.s16.xacc q0, q1\n\t"        \
    "bnez a3, 1b\n\t"                       \
    "esp.movx.r.xacc.l a2\n\t"              \
    "esp.movx.r.xacc.h a0\n\t"

#define NV_ALWAYS static inline __attribute__((always_inline))
#define NV_DOT_FN(name, lines) \
NV_ALWAYS int32_t name(const int8_t *w, const nv_act_t *x, int n) \
{ \
    register const int8_t *a4 __asm__("a4") = w; register const nv_act_t *a5 __asm__("a5") = x; \
    register int a3 __asm__("a3") = n >> 4; register int32_t a2 __asm__("a2"); \
    __asm__ volatile(lines : "+r"(a4), "+r"(a5), "+r"(a3), "=&r"(a2) : : "memory"); \
    return a2; \
}
#define NV_DOT16_FN(name, lines) \
NV_ALWAYS float name(const int16_t *a, const int16_t *b, int n) \
{ \
    register const int16_t *a4 __asm__("a4") = a; register const int16_t *a5 __asm__("a5") = b; \
    register int a3 __asm__("a3") = n >> 3; register uint32_t a2 __asm__("a2"); register uint32_t a0 __asm__("a0"); \
    __asm__ volatile(lines : "+r"(a4), "+r"(a5), "+r"(a3), "=&r"(a2), "=&r"(a0) : : "memory"); \
    return (float)(int32_t)(a2 >> 15 | (uint32_t)(int32_t)(int8_t)a0 << 17) * 32768.0f; \
}

/* Which path nv_dot() and nv_dot16() take: 0 plain C, 1 or 3 the vector unit of
   a chip before or from revision 3. nv_init() sets it, after it has compared
   that path with plain C by nv_unit_test(). */
#if defined(__riscv) && !defined(NV_ACT8) && (defined(__riscv_xesppie) || defined(__riscv_xespv))
#ifdef __riscv_xesppie
#define NV_HAS_R1
NV_DOT_FN(nv_dot_r1, NV_DOT_ASM)
NV_DOT16_FN(nv_dot16_r1, NV_DOT16_ASM)
#else
#define NV_HAS_R3
NV_DOT_FN(nv_dot_r3, NV_DOT_ASM)
NV_DOT16_FN(nv_dot16_r3, NV_DOT16_ASM)
#endif
#elif defined(__riscv) && !defined(NV_ACT8) && defined(NV_PIE)
#define NV_HAS_R1
#define NV_HAS_R3
#include "nv_dot_words.h"
NV_DOT_FN(nv_dot_r1, NV_DOT_WORDS_R1)
NV_DOT_FN(nv_dot_r3, NV_DOT_WORDS_R3)
NV_DOT16_FN(nv_dot16_r1, NV_DOT16_WORDS_R1)
NV_DOT16_FN(nv_dot16_r3, NV_DOT16_WORDS_R3)
#endif

NV_ALWAYS int32_t nv_dot_by(int unit, const int8_t *w, const nv_act_t *x, int n)
{
#ifdef NV_HAS_R3
    if (unit == 3) return nv_dot_r3(w, x, n);
#endif
#ifdef NV_HAS_R1
    if (unit == 1) return nv_dot_r1(w, x, n);
#endif
    (void)unit;
    return nv_dot_c(w, x, n);
}
NV_ALWAYS float nv_dot16_by(int unit, const int16_t *a, const int16_t *b, int n)
{
#ifdef NV_HAS_R3
    if (unit == 3) return nv_dot16_r3(a, b, n);
#endif
#ifdef NV_HAS_R1
    if (unit == 1) return nv_dot16_r1(a, b, n);
#endif
    (void)unit;
    return nv_dot16_c(a, b, n);
}
#if defined(NV_HAS_R1) || defined(NV_HAS_R3)
extern int nv_unit;
#define nv_dot(w, x, n) nv_dot_by(nv_unit, w, x, n)
#define nv_dot16(a, b, n) nv_dot16_by(nv_unit, a, b, n)
#else
#define nv_unit 0
#define nv_dot nv_dot_c
#define nv_dot16 nv_dot16_c
#endif
/* The path this chip and this build have. */
int nv_unit_of_chip(void);
/* cases sums of both kinds by that path against plain C, room 1,088 bytes on
   16: how many differ, -1 for a path that is not there. spoil: every vector
   sum is made wrong by one, to see that the test finds it. */
int nv_unit_test(int unit, int cases, int16_t *room, int spoil);
#endif
