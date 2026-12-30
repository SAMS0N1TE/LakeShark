/* Private, opt-in extension to lap_rx_open for the SX1262. Older firmware
   has no LAP_RXF_NFM16 bit. Never request this from an ordinary I/Q source.
   lap_rx_read returns interleaved I/Q at 31250 S/s, one 25 kHz channel. The
   chip limits before it samples, so level says nothing about strength.
   The normal RX grant, exclusive lease, marks and dropped counts apply. */
#pragma once
#include <stdint.h>
/* Private T-Display extension. Default power request is -9 dBm.
   For LR2021 analog voice only, OR LAP_NFM_LR_0DBM into the radio argument
   of write, arm and auto to request 0 dBm. Keep the same selector through
   consent and all subsequent blocks. Other radio APIs take plain indices.
   Append complete bytes of 100 kbit/s MSB-first NFM deviation, 2500 Hz peak.
   h=0 creates a handle. Retry EBUSY while the previous RX is closing.
   Use lap_tx_status / lap_tx_cancel. RUNNING means hardware has keyed.
   Requires both MIC and RADIO_TX, active touch, and continued input. */
#define LAP_NFM_DBM (-9)
#define LAP_NFM_LR_0DBM (1<<16)
/* Any power from -9 to 22 dBm on either radio, ORed in the same way. */
#define LAP_NFM_POWER(dbm) (((dbm)+40)<<17)
#define LAP_NFM_LIMIT_MS 30000u
#ifdef __cplusplus
extern "C" {
#endif
/* Holding the screen authorizes a write. So does one tap or key press:
   lap_nfm_arm(radio,hz,tone,LAP_NFM_TAP) inside that callback, then write
   the whole transmission with h starting at 0. Finish either kind with
   lap_nfm_write(radio,h,hz,NULL,0), which sends what is queued. After the
   finger lifts there is one second to write an ending. */
int lap_nfm_write(int radio,int h,uint32_t hz,const uint8_t *data,int bytes);
/* Arm a single FM clip in a foreground touch callback without a dialog.
   LAP_NFM_TAPPED indicates acceptance. Normal channel and rate checks apply. */
#define LAP_NFM_TAP (-2)
#define LAP_NFM_TAPPED (-7101)
#define LAP_NFM_COMPLETE (-7100)
#define LAP_NFM_PAUSE_MS 60000u
/* Request consent for foreground speech with dialog=0, or use -1 for one send.
   Poll the returned dialog until approval (1) or a rejection (negative).
   Recurring consent lasts for this app session. Pass radio=-1 to disarm. */
int lap_nfm_arm(int radio,uint32_t hz,int tone,int dialog);
/* Send a prepared clip, passing the returned TX handle to subsequent calls.
   Completion reports LAP_NFM_COMPLETE or DONE after queued bytes drain.
   The input watchdog expires after 150 ms without a new block. */
int lap_nfm_auto(int radio,int h,uint32_t hz,int tone,int clip);
/* Party's input level and limiter, with the normal mic ownership rules. */
int lap_mic_open_voice(void);
/* Live receiver PCM via the same speaker ring and EQ as Party. */
int lap_voice_play(const int16_t *pcm,int n);
/* Render up to 80 bytes locally. No speaker, microphone, SD recording or
   radio action. A new request replaces the last completed clip. */
int lap_voice_prepare(const char *text);
/* Read with n=0 for the sample count (0 while pending). PCM is 16 kHz,
   read by sample offset in chunks up to 512. Negative values are errors. */
int lap_voice_read(int h,int offset,int16_t *pcm,int n);
#ifdef __cplusplus
}
#endif
#define LAP_RXF_NFM16 64u
#define LAP_RX_NFM16 4u
#define LAP_NFM_RATE 31250u
