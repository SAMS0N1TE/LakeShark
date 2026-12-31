/*---------------------------------------------------------------------------*\

  FILE........: quantise.c
  AUTHOR......: David Rowe
  DATE CREATED: 1992-05-31

  Quantisation functions for the sinusoidal coder.

\*---------------------------------------------------------------------------*/

/*
  All rights reserved.

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU Lesser General Public License version 2.1, as
  published by the Free Software Foundation.  This program is
  distributed in the hope that it will be useful, but WITHOUT ANY
  WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public
  License for more details.

  You should have received a copy of the GNU Lesser General Public License
  along with this program; if not, see <http://www.gnu.org/licenses/>.

*/

#include "quantise.h"

#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec2_fft.h"
#include "defines.h"
#include "lpc.h"
#include "lsp.h"
#include "mbest.h"
#include "phase.h"

#undef PROFILE

#define LSP_DELTA1 0.01 /* grid spacing for LSP root searches */

/*---------------------------------------------------------------------------*\

                          FUNCTION HEADERS

\*---------------------------------------------------------------------------*/

float speech_to_uq_lsps(float lsp[], float ak[], float Sn[], float w[],
                        int m_pitch, int order);

/*---------------------------------------------------------------------------*\

                             FUNCTIONS

\*---------------------------------------------------------------------------*/

int lsp_bits(int i) { return lsp_cb[i].log2m; }

/*---------------------------------------------------------------------------*\

  quantise

  Quantises vec by choosing the nearest vector in codebook cb, and
  returns the vector index.  The squared error of the quantised vector
  is added to se.

\*---------------------------------------------------------------------------*/

long quantise(const float *cb, float vec[], float w[], int k, int m, float *se)
/* float   cb[][K];	current VQ codebook		*/
/* float   vec[];	vector to quantise		*/
/* float   w[];         weighting vector                */
/* int	   k;		dimension of vectors		*/
/* int     m;		size of codebook		*/
/* float   *se;		accumulated squared error 	*/
{
  float e;     /* current error		*/
  long besti;  /* best index so far		*/
  float beste; /* best error so far		*/
  long j;
  int i;
  float diff;

  besti = 0;
  beste = 1E32;
  for (j = 0; j < m; j++) {
    e = 0.0;
    for (i = 0; i < k; i++) {
      diff = cb[j * k + i] - vec[i];
      e += (diff * w[i] * diff * w[i]);
    }
    if (e < beste) {
      beste = e;
      besti = j;
    }
  }

  *se += beste;

  return (besti);
}

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX_ENTRIES 16384

int check_lsp_order(float lsp[], int order) {
  int i;
  float tmp;
  int swaps = 0;

  for (i = 1; i < order; i++)
    if (lsp[i] < lsp[i - 1]) {
      // fprintf(stderr, "swap %d\n",i);
      swaps++;
      tmp = lsp[i - 1];
      lsp[i - 1] = lsp[i] - 0.1;
      lsp[i] = tmp + 0.1;
      i = 1; /* start check again, as swap may have caused out of order */
    }

  return swaps;
}

/*---------------------------------------------------------------------------*\

   lpc_post_filter()

   Applies a post filter to the LPC synthesis filter power spectrum
   Pw, which suppresses the inter-formant energy.

   The algorithm is from p267 (Section 8.6) of "Digital Speech",
   edited by A.M. Kondoz, 1994 published by Wiley and Sons.  Chapter 8
   of this text is on the MBE vocoder, and this is a freq domain
   adaptation of post filtering commonly used in CELP.

   I used the Octave simulation lpcpf.m to get an understanding of the
   algorithm.

   Requires two more FFTs which is significantly more MIPs.  However
   it should be possible to implement this more efficiently in the
   time domain.  Just not sure how to handle relative time delays
   between the synthesis stage and updating these coeffs.  A smaller
   FFT size might also be acceptable to save CPU.

   The algorithm, including the gain normalisation, is described in the
   Codec 2 algorithm description (doc/codec2.pdf).

\*---------------------------------------------------------------------------*/

void lpc_post_filter(codec2_fftr_cfg fftr_fwd_cfg, float Pw[], float ak[],
                     int order, int dump, float beta, float gamma,
                     int bass_boost, float E) {
  int i;
  float x[FFT_ENC];          /* input to FFTs                */
  COMP Ww[FFT_ENC / 2 + 1];  /* weighting spectrum           */
  float Rw[FFT_ENC / 2 + 1]; /* R = WA                       */
  float e_before, e_after, gain;
  float Pfw;
  float max_Rw, min_Rw;
  float coeff;

  /* Determine weighting filter spectrum W(exp(jw)) ---------------*/

  for (i = 0; i < FFT_ENC; i++) {
    x[i] = 0.0;
  }

  x[0] = ak[0];
  coeff = gamma;
  for (i = 1; i <= order; i++) {
    x[i] = ak[i] * coeff;
    coeff *= gamma;
  }
  codec2_fftr(fftr_fwd_cfg, x, Ww);

  for (i = 0; i < FFT_ENC / 2; i++) {
    Ww[i].real = Ww[i].real * Ww[i].real + Ww[i].imag * Ww[i].imag;
  }

  /* Determined combined filter R = WA ---------------------------*/

  max_Rw = 0.0;
  min_Rw = 1E32;
  for (i = 0; i < FFT_ENC / 2; i++) {
    Rw[i] = sqrtf(Ww[i].real * Pw[i]);
    if (Rw[i] > max_Rw) max_Rw = Rw[i];
    if (Rw[i] < min_Rw) min_Rw = Rw[i];
  }

  /* create post filter mag spectrum and apply ------------------*/

  /* measure energy before post filtering */

  e_before = 1E-4;
  for (i = 0; i < FFT_ENC / 2; i++) e_before += Pw[i];

    /* apply post filter and measure energy  */

  e_after = 1E-4;
  for (i = 0; i < FFT_ENC / 2; i++) {
    Pfw = powf(Rw[i], beta);
    Pw[i] *= Pfw * Pfw;
    e_after += Pw[i];
  }
  gain = e_before / e_after;

  /* apply gain factor to normalise energy, and LPC Energy */

  gain *= E;
  for (i = 0; i < FFT_ENC / 2; i++) {
    Pw[i] *= gain;
  }

  if (bass_boost) {
    /* add 3dB to first 1 kHz to account for LP effect of PF */

    for (i = 0; i < FFT_ENC / 8; i++) {
      Pw[i] *= 1.4 * 1.4;
    }
  }

}

/*---------------------------------------------------------------------------*\

   aks_to_M2()

   Transforms the linear prediction coefficients to spectral amplitude
   samples.  This function determines A(m) from the average energy per
   band using an FFT.

\*---------------------------------------------------------------------------*/

void aks_to_M2(codec2_fftr_cfg fftr_fwd_cfg, float ak[], /* LPC's */
               int order,
               MODEL *model,   /* sinusoidal model parameters for this frame */
               float E,        /* energy term */
               float *snr,     /* signal to noise ratio for this frame in dB */
               int dump,       /* true to dump sample to dump file */
               int sim_pf,     /* true to simulate a post filter */
               int pf,         /* true to enable actual LPC post filter */
               int bass_boost, /* enable LPC filter 0-1kHz 3dB boost */
               float beta, float gamma, /* LPC post filter parameters */
               COMP Aw[]                /* output power spectrum */
) {
  int i, m;   /* loop variables */
  int am, bm; /* limits of current band */
  float r;    /* no. rads/bin */
  float Em;   /* energy in band */
  float Am;   /* spectral amplitude sample */
  float signal, noise;

  r = TWO_PI / (FFT_ENC);

  /* Determine DFT of A(exp(jw)) --------------------------------------------*/
  {
    float a[FFT_ENC]; /* input to FFT for power spectrum */

    for (i = 0; i < FFT_ENC; i++) {
      a[i] = 0.0;
    }

    for (i = 0; i <= order; i++) a[i] = ak[i];
    codec2_fftr(fftr_fwd_cfg, a, Aw);
  }

  /* Determine power spectrum P(w) = E/(A(exp(jw))^2 ------------------------*/

  float Pw[FFT_ENC / 2];

#ifndef FDV_ARM_MATH
  for (i = 0; i < FFT_ENC / 2; i++) {
    Pw[i] = 1.0 / (Aw[i].real * Aw[i].real + Aw[i].imag * Aw[i].imag + 1E-6);
  }
#else
  // this difference may seem strange, but the gcc for STM32F4 generates almost
  // 5 times faster code with the two loops: 1120 ms -> 242 ms so please leave
  // it as is or improve further since this code is called 4 times it results in
  // almost 4ms gain (21ms -> 17ms per audio frame decode @ 1300 )

  for (i = 0; i < FFT_ENC / 2; i++) {
    Pw[i] = Aw[i].real * Aw[i].real + Aw[i].imag * Aw[i].imag + 1E-6;
  }
  for (i = 0; i < FFT_ENC / 2; i++) {
    Pw[i] = 1.0 / (Pw[i]);
  }
#endif

  if (pf)
    lpc_post_filter(fftr_fwd_cfg, Pw, ak, order, dump, beta, gamma, bass_boost,
                    E);
  else {
    for (i = 0; i < FFT_ENC / 2; i++) {
      Pw[i] *= E;
    }
  }

  /* Determine magnitudes from P(w) ----------------------------------------*/

  /* when used just by decoder {A} might be all zeroes so init signal
     and noise to prevent log(0) errors */

  signal = 1E-30;
  noise = 1E-32;

  for (m = 1; m <= model->L; m++) {
    am = (int)((m - 0.5) * model->Wo / r + 0.5);
    bm = (int)((m + 0.5) * model->Wo / r + 0.5);

    /* L = floor(PI/Wo), so the upper band edge of the highest harmonic
       can be above PI; keep bm inside Pw[] */
    if (bm > FFT_ENC / 2) {
      bm = FFT_ENC / 2;
    }
    Em = 0.0;

    for (i = am; i < bm; i++) Em += Pw[i];
    Am = sqrtf(Em);

    signal += model->A[m] * model->A[m];
    noise += (model->A[m] - Am) * (model->A[m] - Am);

    /* This code significantly improves perf of LPC model, in
       particular when combined with phase0.  The LPC spectrum tends
       to track just under the peaks of the spectral envelope, and
       just above nulls.  This algorithm does the reverse to
       compensate - raising the amplitudes of spectral peaks, while
       attenuating the null.  This enhances the formants, and
       suppresses the energy between formants. */

    if (sim_pf) {
      if (Am > model->A[m]) Am *= 0.7;
      if (Am < model->A[m]) Am *= 1.4;
    }
    model->A[m] = Am;
  }
  *snr = 10.0 * log10f(signal / noise);

}

/*---------------------------------------------------------------------------*\

  FUNCTION....: encode_Wo()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Encodes Wo using a WO_LEVELS quantiser.

\*---------------------------------------------------------------------------*/

int encode_Wo(C2CONST *c2const, float Wo, int bits) {
  int index, Wo_levels = 1 << bits;
  float Wo_min = c2const->Wo_min;
  float Wo_max = c2const->Wo_max;
  float norm;

  norm = (Wo - Wo_min) / (Wo_max - Wo_min);
  index = floorf(Wo_levels * norm + 0.5);
  if (index < 0) index = 0;
  if (index > (Wo_levels - 1)) index = Wo_levels - 1;

  return index;
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: decode_Wo()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Decodes Wo using a WO_LEVELS quantiser.

\*---------------------------------------------------------------------------*/

float decode_Wo(C2CONST *c2const, int index, int bits) {
  float Wo_min = c2const->Wo_min;
  float Wo_max = c2const->Wo_max;
  float step;
  float Wo;
  int Wo_levels = 1 << bits;

  step = (Wo_max - Wo_min) / Wo_levels;
  Wo = Wo_min + step * (index);

  return Wo;
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: encode_log_Wo()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Encodes Wo in the log domain using a WO_LEVELS quantiser.

\*---------------------------------------------------------------------------*/

int encode_log_Wo(C2CONST *c2const, float Wo, int bits) {
  int index, Wo_levels = 1 << bits;
  float Wo_min = c2const->Wo_min;
  float Wo_max = c2const->Wo_max;
  float norm;

  norm = (log10f(Wo) - log10f(Wo_min)) / (log10f(Wo_max) - log10f(Wo_min));
  index = floorf(Wo_levels * norm + 0.5);
  if (index < 0) index = 0;
  if (index > (Wo_levels - 1)) index = Wo_levels - 1;

  return index;
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: decode_log_Wo()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Decodes Wo using a WO_LEVELS quantiser in the log domain.

\*---------------------------------------------------------------------------*/

float decode_log_Wo(C2CONST *c2const, int index, int bits) {
  float Wo_min = c2const->Wo_min;
  float Wo_max = c2const->Wo_max;
  float step;
  float Wo;
  int Wo_levels = 1 << bits;

  step = (log10f(Wo_max) - log10f(Wo_min)) / Wo_levels;
  Wo = log10f(Wo_min) + step * (index);

  return POW10F(Wo);
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: speech_to_uq_lsps()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Analyse a windowed frame of time domain speech to determine LPCs
  which are the converted to LSPs for quantisation and transmission
  over the channel.

\*---------------------------------------------------------------------------*/

float speech_to_uq_lsps(float lsp[], float ak[], float Sn[], float w[],
                        int m_pitch, int order) {
  int i, roots;
  float Wn[m_pitch];
  float R[order + 1];
  float e, E;

  e = 0.0;
  for (i = 0; i < m_pitch; i++) {
    Wn[i] = Sn[i] * w[i];
    e += Wn[i] * Wn[i];
  }

  /* trap 0 energy case as LPC analysis will fail */

  if (e == 0.0) {
    for (i = 0; i < order; i++) lsp[i] = (PI / order) * (float)i;
    return 0.0;
  }

  autocorrelate(Wn, R, m_pitch, order);
  levinson_durbin(R, ak, order);

  E = 0.0;
  for (i = 0; i <= order; i++) E += ak[i] * R[i];

  /* 15 Hz BW expansion as I can't hear the difference and it may help
     help occasional fails in the LSP root finding.  Important to do this
     after energy calculation to avoid -ve energy values.
  */

  for (i = 0; i <= order; i++) ak[i] *= powf(0.994, (float)i);

  roots = lpc_to_lsp(ak, order, lsp, 5, LSP_DELTA1);
  if (roots != order) {
    /* if root finding fails use some benign LSP values instead */
    for (i = 0; i < order; i++) lsp[i] = (PI / order) * (float)i;
  }

  return E;
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: encode_lsps_scalar()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Scalar LSP quantiser. From a vector of unquantised (floating point)
  LSPs finds the quantised LSP indexes.

\*---------------------------------------------------------------------------*/

void encode_lsps_scalar(int indexes[], float lsp[], int order) {
  int i, k, m;
  float wt[1];
  float lsp_hz[order];
  const float *cb;
  float se;

  /* convert from radians to Hz so we can use human readable
     frequencies */

  for (i = 0; i < order; i++) lsp_hz[i] = (4000.0 / PI) * lsp[i];

  /* scalar quantisers */

  wt[0] = 1.0;
  for (i = 0; i < order; i++) {
    k = lsp_cb[i].k;
    m = lsp_cb[i].m;
    cb = lsp_cb[i].cb;
    indexes[i] = quantise(cb, &lsp_hz[i], wt, k, m, &se);
  }
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: decode_lsps_scalar()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  From a vector of quantised LSP indexes, returns the quantised
  (floating point) LSPs.

\*---------------------------------------------------------------------------*/

void decode_lsps_scalar(float lsp[], int indexes[], int order) {
  int i, k;
  float lsp_hz[order];
  const float *cb;

  for (i = 0; i < order; i++) {
    k = lsp_cb[i].k;
    cb = lsp_cb[i].cb;
    lsp_hz[i] = cb[indexes[i] * k];
  }

  /* convert back to radians */

  for (i = 0; i < order; i++) lsp[i] = (PI / 4000.0) * lsp_hz[i];
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: bw_expand_lsps()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Applies Bandwidth Expansion (BW) to a vector of LSPs.  Prevents any
  two LSPs getting too close together after quantisation.  We know
  from experiment that LSP quantisation errors < 12.5Hz (25Hz step
  size) are inaudible so we use that as the minimum LSP separation.

\*---------------------------------------------------------------------------*/

void bw_expand_lsps(float lsp[], int order, float min_sep_low,
                    float min_sep_high) {
  int i;

  for (i = 1; i < 4; i++) {
    if ((lsp[i] - lsp[i - 1]) < min_sep_low * (PI / 4000.0))
      lsp[i] = lsp[i - 1] + min_sep_low * (PI / 4000.0);
  }

  /* As quantiser gaps increased, larger BW expansion was required
     to prevent twinkly noises.  This may need more experiment for
     different quantisers.
  */

  for (i = 4; i < order; i++) {
    if (lsp[i] - lsp[i - 1] < min_sep_high * (PI / 4000.0))
      lsp[i] = lsp[i - 1] + min_sep_high * (PI / 4000.0);
  }
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: apply_lpc_correction()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Apply first harmonic LPC correction at decoder.  This helps improve
  low pitch males after LPC modelling, like hts1a and morig.

\*---------------------------------------------------------------------------*/

void apply_lpc_correction(MODEL *model) {
  if (model->Wo < (PI * 150.0 / 4000)) {
    model->A[1] *= 0.032;
  }
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: encode_energy()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Encodes LPC energy using an E_LEVELS quantiser.

\*---------------------------------------------------------------------------*/

int encode_energy(float e, int bits) {
  int index, e_levels = 1 << bits;
  float e_min = E_MIN_DB;
  float e_max = E_MAX_DB;
  float norm;

  e = 10.0 * log10f(e);
  norm = (e - e_min) / (e_max - e_min);
  index = floorf(e_levels * norm + 0.5);
  if (index < 0) index = 0;
  if (index > (e_levels - 1)) index = e_levels - 1;

  return index;
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: decode_energy()
  AUTHOR......: David Rowe
  DATE CREATED: 2010-08-22

  Decodes energy using a E_LEVELS quantiser.

\*---------------------------------------------------------------------------*/

float decode_energy(int index, int bits) {
  float e_min = E_MIN_DB;
  float e_max = E_MAX_DB;
  float step;
  float e;
  int e_levels = 1 << bits;

  step = (e_max - e_min) / e_levels;
  e = e_min + step * (index);
  e = POW10F(e / 10.0);

  return e;
}

