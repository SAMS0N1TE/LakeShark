/* A radio that looks after itself. Say what you want to hear and call one
   function a frame: it picks a radio that reaches there, opens it, comes back
   by itself when the radio was busy or pulled out, and always has a word for
   what is going on.

       static lap_listen_t R;                             // static: the board reads its settings
       enter: lap_listen_init(&R, 433920000, 250000);
       draw:  if (lap_listen_step(&R))                    // true while it runs
                  while ((n = lap_listen_read(&R, iq, 2048)) > 0) use(iq, n, &R.meta);
              lap_put_str(1, 0, lap_listen_word(&R), lap_listen_ink(&R));
       leave: lap_listen_off(&R);

   lap_listen_pick opens the board's list of radios. Receives only. Needs
   LAP_CAP_RADIO_RX and API 2.4. */
#ifndef LAP_LISTEN_H
#define LAP_LISTEN_H
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_nfm.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_LISTEN_SDR_FIRST = 1u,       /* an RTL-SDR or HackRF before the LoRa socket's radio */
       LAP_LISTEN_NO_LR = 2u,           /* never that one */
       LAP_LISTEN_NO_IQ = 4u,           /* a firmware decoder or the spectrum is enough: nothing to read */
       LAP_LISTEN_HANDHELD = 8u };     /* LR I/Q or SX NFM16. Check cfg.flags before reading. */

typedef struct {
    uint64_t hz;                        /* what you asked for; change with lap_listen_tune */
    uint32_t rate;                      /* at least; you get the next one the radio has, see cfg.rate_hz (lap_rate) */
    uint32_t flags;
    int gain;                           /* tenths of a dB, LAP_GAIN_AUTO at first */
    bool on;                            /* the owner wants to hear */
    int h, radio;                       /* session, and which radio it is on; 0 and -1 for none */
    uint32_t run_ms;                    /* when it began to run, 0 when it does not */
    lap_iq_meta_t meta;                 /* of the last block read */
    lap_rx_status_t st;
    lap_rx_config_t cfg;
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    int n;
    char want[16];                      /* the picked radio's name, "" for any: yours to keep */
    char why[64];                       /* why it does not run, with the way out */
    uint32_t tried_ms;
    bool tried;
    uint32_t let_go_ms;                 /* when its own last session was closed: the board frees the radio a moment later */
} lap_listen_t;

void lap_listen_init(lap_listen_t *r, uint64_t hz, uint32_t rate);      /* wants to run from now on */
bool lap_listen_step(lap_listen_t *r);
int  lap_listen_read(lap_listen_t *r, int16_t *iq, int max_pairs);      /* 0 when nothing waits */
bool lap_listen_tune(lap_listen_t *r, uint64_t hz);
void lap_listen_on(lap_listen_t *r);
void lap_listen_off(lap_listen_t *r);
void lap_listen_pick(lap_listen_t *r, const char *title);
/* "LIVE", "OPENING", "NO RADIO", "BUSY", "OFF", and its colour. */
const char *lap_listen_word(const lap_listen_t *r);
uint8_t lap_listen_ink(const lap_listen_t *r);
const char *lap_listen_name(const lap_listen_t *r);                     /* "RTL-SDR", or "ANY" */

#ifdef __cplusplus
}
#endif
#endif
