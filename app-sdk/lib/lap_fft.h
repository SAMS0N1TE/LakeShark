/* A spectrum of the samples lap_rx_read gives, for apps that want to look at
   every block and not only at the picture lap_rx_spectrum makes.

       static lap_fft_t F;                              // 10 KB: keep it static
       static float power[256];
       lap_fft_init(&F, 256);                           // 8 to 1024, a power of two
       lap_fft_power(&F, iq, power);                    // 256 I/Q pairs in
       // power[0] is the bottom of the band, [128] the tuned frequency; a tone
       // at full scale is 1.0. Ten times log10 of it is dBFS.
       float at = lap_fft_top(power, 256, bin);         // a peak between two bins

   Plain C, no firmware calls. 256 points take a tenth of a millisecond or so
   on the board. */
#ifndef LAP_FFT_H
#define LAP_FFT_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_FFT_MAX 1024
typedef struct {
    int n;
    float c[LAP_FFT_MAX / 2], s[LAP_FFT_MAX / 2];       /* one turn, half of it kept */
    float window[LAP_FFT_MAX];                          /* Hann, scaled so that a tone keeps its level */
    float re[LAP_FFT_MAX], im[LAP_FFT_MAX];             /* the workbench */
} lap_fft_t;

bool lap_fft_init(lap_fft_t *f, int n);
/* n values in place, frequency 0 first, unscaled. */
void lap_fft_run(const lap_fft_t *f, float *re, float *im);
void lap_fft_power(lap_fft_t *f, const int16_t *iq, float *power);
/* Where the peak at bin `at` really is, in bins, and in between: right to a
   fiftieth of a bin on a clean tone. */
float lap_fft_top(const float *power, int n, int at);
/* 10 * log10(power), -200 for nothing. */
float lap_fft_db(float power);

#ifdef __cplusplus
}
#endif
#endif
