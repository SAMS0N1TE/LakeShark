/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
/* The one transform of the LTE code: radix 4, in place, without the reordering
 * pass. Forward takes samples in order and leaves the bins in the order of
 * lte_fft_at(); inverse takes them so and gives samples in order, times n. */
typedef struct { float r,i; } lte_cx;
#define LTE_FFT_TABLE(n) (n)
/* n a power of two; w holds LTE_FFT_TABLE(n). The table of n/4 is the one of n
 * from entry 3*n/4 on. */
void lte_fft_table(lte_cx *w,int n);
void lte_fft_forward(lte_cx *x,int n,const lte_cx *w);
void lte_fft_inverse(lte_cx *x,int n,const lte_cx *w);
/* Where bin k of n is after forward. */
int lte_fft_at(int n,int k);
