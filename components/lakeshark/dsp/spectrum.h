#ifndef LS_SPECTRUM_H
#define LS_SPECTRUM_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**/
/* A POWER SPECTRUM OF THE IQ WE ALREADY HAVE. */

#define SPEC_FFT_N   512

/* Context scratch and generated tables belong in PSRAM, one per RX owner. */
typedef struct spectrum {
    float re[SPEC_FFT_N], im[SPEC_FFT_N];
    float tw_re[SPEC_FFT_N / 2], tw_im[SPEC_FFT_N / 2];
    float win[SPEC_FFT_N], acc[SPEC_FFT_N];
    int navg;
    bool ready;
} spectrum_t;
void spectrum_context_init(spectrum_t *s);
/* Transform windowed re/im in place using SPEC_FFT_N or half as many bins. */
void spectrum_context_fft(spectrum_t *s, int n);
/* re/im must contain one windowed complex frame. */
void spectrum_context_accum(spectrum_t *s);
void spectrum_context_reset(spectrum_t *s);
bool spectrum_context_read_db(spectrum_t *s, float *out, int n);
void spectrum_init(void);

/* A CLOSER LOOK AT PART OF THE BAND, computed from the I/Q instead of cropped
   from the wide transform. The view centre is mixed down to 0 Hz, decimated by
   half the factor with a third-order CIC, and SPEC_ZOOM_N of those samples are
   transformed. Only the middle half of that is shown: there the CIC droops by
   under 3 dB (put back per bin) and what folds in from outside is about 30 dB
   down. At 32x a look holds SPEC_FFT_N samples and the rest is zeros: no finer,
   but no steps either. Its own FFT, so nobody else's is disturbed; the 1024
   points are two transforms, even samples and odd. One per RX owner, PSRAM. */
#define SPEC_ZOOM_N   (2 * SPEC_FFT_N)
#define SPEC_ZOOM_MAX 32
typedef struct {
    spectrum_t fft;
    float zre[SPEC_ZOOM_N], zim[SPEC_ZOOM_N], ere[SPEC_FFT_N], eim[SPEC_FFT_N];
    float pr, pi, sr, cr, gain;                   /* the mixer, and the CIC's */
    uint32_t i1r, i1i, i2r, i2i, i3r, i3i, c1r, c1i, c2r, c2i, c3r, c3i;
    uint32_t rate, turned;
    int r, wait, got, want;
} spectrum_zoom_t;
bool spectrum_zoom_ok(unsigned factor);           /* 1, 2, 4 .. SPEC_ZOOM_MAX */
/* How far off the centre a view may be, or 0 where the band cannot hold it. */
int32_t spectrum_zoom_offset(unsigned factor, uint32_t center_hz, uint32_t rate, uint32_t view_hz);
/* Start a look: `pairs` that can be had at most, 0 for as many as it takes. */
bool spectrum_zoom_begin(spectrum_zoom_t *z, unsigned factor, int32_t offset_hz, uint32_t rate, int pairs);
/* Samples of one unbroken run. True when the look is full; the rest is left. */
bool spectrum_zoom_u8(spectrum_zoom_t *z, const uint8_t *iq, int pairs);
bool spectrum_zoom_s16(spectrum_zoom_t *z, const uint8_t *le, int pairs);
/* The dongle's own: FM's and P25's workers, never both at once. */
extern spectrum_zoom_t spectrum_zoom_dongle;
/* The look as dBFS in SPEC_FFT_N bins, low frequency first. */
void spectrum_zoom_read(spectrum_zoom_t *z, float *out);

/* Fold one interleaved u8 IQ buffer into the running average. `len` is BYTES
   (two per complex sample). Safe to call from the rx task; it does no
   allocation and touches no LVGL. */
void spectrum_accum(const uint8_t *iq, int len);

bool spectrum_read_db(float *out, int n);

/* Drop the accumulator - call after retuning so bins from the old centre
   frequency cannot bleed into the new one. */
void spectrum_reset(void);

/* How many buffers are in the current average. */
int  spectrum_navg(void);

#ifdef __cplusplus
}
#endif

#endif
