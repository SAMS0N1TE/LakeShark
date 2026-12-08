/* SPDX-License-Identifier: GPL-3.0-or-later
   LakeShark: the hot ETSI basic operators of basicop2.cc as static inline
   functions, bit-exact with the originals (same expressions, same
   saturation, Overflow still set where the reference sets it). A function
   call per multiply-add was most of the IMBE encoder's time. basicop2.cc
   keeps its own out-of-line copies; only it sees their prototypes.
   Included by basic_op.h; not for direct use. */
#ifndef BASIC_OP_INLINE_H
#define BASIC_OP_INLINE_H

static inline Word16 extract_l(Word32 L_var1) { return (Word16)L_var1; }
static inline Word16 extract_h(Word32 L_var1) { return (Word16)(L_var1 >> 16); }

static inline Word16 saturate(Word32 L_var1)
{
    if (L_var1 > 0X00007fffL) { Overflow = 1; return MAX_16; }
    if (L_var1 < (Word32)0xffff8000L) { Overflow = 1; return MIN_16; }
    return extract_l(L_var1);
}

static inline Word16 add(Word16 var1, Word16 var2) { return saturate((Word32)var1 + var2); }
static inline Word16 sub(Word16 var1, Word16 var2) { return saturate((Word32)var1 - var2); }

static inline Word16 abs_s(Word16 var1)
{
    if (var1 == (Word16)0X8000) return MAX_16;
    return var1 < 0 ? (Word16)-var1 : var1;
}

static inline Word16 shr(Word16 var1, Word16 var2);

static inline Word16 shl(Word16 var1, Word16 var2)
{
    if (var2 < 0) {
        if (var2 < -16) var2 = -16;
        return shr(var1, (Word16)-var2);
    }
    const Word32 result = (Word32)var1 * ((Word32)1 << var2);
    if ((var2 > 15 && var1 != 0) || (result != (Word32)((Word16)result))) {
        Overflow = 1;
        return (var1 > 0) ? MAX_16 : MIN_16;
    }
    return extract_l(result);
}

static inline Word16 shr(Word16 var1, Word16 var2)
{
    if (var2 < 0) {
        if (var2 < -16) var2 = -16;
        return shl(var1, (Word16)-var2);
    }
    if (var2 >= 15) return (var1 < 0) ? -1 : 0;
    if (var1 < 0) return (Word16)~((~var1) >> var2);
    return (Word16)(var1 >> var2);
}

static inline Word16 mult(Word16 var1, Word16 var2)
{
    Word32 L_product = (Word32)var1 * (Word32)var2;
    L_product = (L_product & (Word32)0xffff8000L) >> 15;
    if (L_product & (Word32)0x00010000L) L_product = L_product | (Word32)0xffff0000L;
    return saturate(L_product);
}

static inline Word32 L_mult(Word16 var1, Word16 var2)
{
    Word32 L_var_out = (Word32)var1 * (Word32)var2;
    if (L_var_out != (Word32)0x40000000L) return L_var_out * 2;
    Overflow = 1;
    return MAX_32;
}

static inline Word16 negate(Word16 var1) { return (var1 == MIN_16) ? MAX_16 : (Word16)-var1; }

static inline Word32 L_add(Word32 L_var1, Word32 L_var2)
{
    Word32 L_var_out = (Word32)((uint32_t)L_var1 + (uint32_t)L_var2);
    if (((L_var1 ^ L_var2) & MIN_32) == 0 && ((L_var_out ^ L_var1) & MIN_32)) {
        L_var_out = (L_var1 < 0) ? MIN_32 : MAX_32;
        Overflow = 1;
    }
    return L_var_out;
}

static inline Word32 L_sub(Word32 L_var1, Word32 L_var2)
{
    Word32 L_var_out = (Word32)((uint32_t)L_var1 - (uint32_t)L_var2);
    if (((L_var1 ^ L_var2) & MIN_32) != 0 && ((L_var_out ^ L_var1) & MIN_32)) {
        L_var_out = (L_var1 < 0L) ? MIN_32 : MAX_32;
        Overflow = 1;
    }
    return L_var_out;
}

static inline Word16 round(Word32 L_var1) { return extract_h(L_add(L_var1, (Word32)0x00008000L)); }
static inline Word32 L_mac(Word32 L_var3, Word16 var1, Word16 var2) { return L_add(L_var3, L_mult(var1, var2)); }
static inline Word32 L_msu(Word32 L_var3, Word16 var1, Word16 var2) { return L_sub(L_var3, L_mult(var1, var2)); }
static inline Word32 L_negate(Word32 L_var1) { return (L_var1 == MIN_32) ? MAX_32 : -L_var1; }

static inline Word16 mult_r(Word16 var1, Word16 var2)
{
    Word32 L_product_arr = (Word32)var1 * (Word32)var2;
    L_product_arr += (Word32)0x00004000L;
    L_product_arr &= (Word32)0xffff8000L;
    L_product_arr >>= 15;
    if (L_product_arr & (Word32)0x00010000L) L_product_arr |= (Word32)0xffff0000L;
    return saturate(L_product_arr);
}

static inline Word32 L_shr(Word32 L_var1, Word16 var2);

static inline Word32 L_shl(Word32 L_var1, Word16 var2)
{
    Word32 L_var_out = 0;
    if (var2 <= 0) {
        if (var2 < -32) var2 = -32;
        return L_shr(L_var1, (Word16)-var2);
    }
    for (; var2 > 0; var2--) {
        if (L_var1 > (Word32)0X3fffffffL) { Overflow = 1; return MAX_32; }
        if (L_var1 < (Word32)0xc0000000L) { Overflow = 1; return MIN_32; }
        L_var1 *= 2;
        L_var_out = L_var1;
    }
    return L_var_out;
}

static inline Word32 L_shr(Word32 L_var1, Word16 var2)
{
    if (var2 < 0) {
        if (var2 < -32) var2 = -32;
        return L_shl(L_var1, (Word16)-var2);
    }
    if (var2 >= 31) return (L_var1 < 0L) ? -1 : 0;
    if (L_var1 < 0) return ~((~L_var1) >> var2);
    return L_var1 >> var2;
}

static inline Word16 shr_r(Word16 var1, Word16 var2)
{
    if (var2 > 15) return 0;
    Word16 var_out = shr(var1, var2);
    if (var2 > 0 && (var1 & ((Word16)1 << (var2 - 1))) != 0) var_out++;
    return var_out;
}

static inline Word16 mac_r(Word32 L_var3, Word16 var1, Word16 var2)
{
    return extract_h(L_add(L_mac(L_var3, var1, var2), (Word32)0x00008000L));
}

static inline Word16 msu_r(Word32 L_var3, Word16 var1, Word16 var2)
{
    return extract_h(L_add(L_msu(L_var3, var1, var2), (Word32)0x00008000L));
}

static inline Word32 L_deposit_h(Word16 var1) { return (Word32)((uint32_t)(Word32)var1 << 16); }
static inline Word32 L_deposit_l(Word16 var1) { return (Word32)var1; }

static inline Word32 L_shr_r(Word32 L_var1, Word16 var2)
{
    if (var2 > 31) return 0;
    Word32 L_var_out = L_shr(L_var1, var2);
    if (var2 > 0 && (L_var1 & ((Word32)1 << (var2 - 1))) != 0) L_var_out++;
    return L_var_out;
}

static inline Word32 L_abs(Word32 L_var1)
{
    if (L_var1 == MIN_32) return MAX_32;
    return L_var1 < 0 ? -L_var1 : L_var1;
}

/* The reference counts shifts until bit 14 (30) is set; for a positive
   value that is the leading-zero count less one, which is what these do. */
static inline Word16 norm_s(Word16 var1)
{
    if (var1 == 0) return 0;
    if (var1 == (Word16)0xffff) return 15;
    if (var1 < 0) var1 = (Word16)~var1;
    return (Word16)(__builtin_clz((uint32_t)var1) - 17);
}

static inline Word16 norm_l(Word32 L_var1)
{
    if (L_var1 == 0) return 0;
    if (L_var1 == (Word32)0xffffffffL) return 31;
    if (L_var1 < 0) L_var1 = ~L_var1;
    return (Word16)(__builtin_clz((uint32_t)L_var1) - 1);
}

#endif
