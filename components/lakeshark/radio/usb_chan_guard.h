#pragma once
/* What one USB host channel interrupt means, apart from the hardware.
 *
 * ESP-IDF 5.5's usb_dwc_hal_chan_decode_intr() aborts when a channel reports an
 * error without "channel halted" in the same read. Its own notes say "buffer not
 * available" never comes with it, and a dongle's stream meets that one now and
 * then, so the board restarted. Here the error is kept until the channel stands
 * still and then goes up as any other transfer error. */
#include <stdbool.h>
#include <stdint.h>

enum {
    LS_USB_CH_DONE  = 1u << 0,                  /* HCINT: transfer complete */
    LS_USB_CH_HALT  = 1u << 1,                  /* channel halted */
    LS_USB_CH_STALL = 1u << 3,
    LS_USB_CH_BABBLE = 1u << 8,
    LS_USB_CH_NOBUF = 1u << 11,                 /* buffer not available */
    LS_USB_CH_XACT  = 1u << 12,                 /* too many transaction errors */
    LS_USB_CH_ERRORS = LS_USB_CH_STALL | LS_USB_CH_BABBLE | LS_USB_CH_NOBUF | LS_USB_CH_XACT,
};

typedef enum { LS_USB_EV_NONE, LS_USB_EV_DONE, LS_USB_EV_ERROR, LS_USB_EV_HALTED } ls_usb_ev_t;

typedef struct {
    ls_usb_ev_t event;
    uint32_t error;     /* the one error bit that counts, with LS_USB_EV_ERROR */
    bool disable;       /* ask the hardware to halt the channel; its interrupt comes back here */
    bool late;          /* an error without the halt: where the stock driver aborts */
} ls_usb_step_t;

/* intrs: the channel's interrupt bits. kept: errors seen before the halt, this
 * channel's own word. running: the channel is still enabled. halt_asked: the
 * driver waits for this channel to stop. */
static inline ls_usb_step_t ls_usb_chan_step(uint32_t intrs, uint32_t *kept, bool running, bool halt_asked)
{
    ls_usb_step_t r = {LS_USB_EV_NONE, 0, false, false};
    const uint32_t err = (intrs | *kept) & LS_USB_CH_ERRORS;
    bool halted = intrs & LS_USB_CH_HALT;
    if (err && !halted) {
        r.late = (intrs & LS_USB_CH_ERRORS) != 0;
        if (running) {
            *kept = err;
            r.disable = !halt_asked;            /* asked before: the halt is on its way */
            return r;
        }
        halted = true;                          /* it stands already, no second interrupt will come */
    }
    if (halted) {
        *kept = 0;
        if (halt_asked) r.event = LS_USB_EV_HALTED;         /* the waiting task needs this one, error or not */
        else if (err) {
            r.event = LS_USB_EV_ERROR;
            r.error = err & LS_USB_CH_STALL ? LS_USB_CH_STALL : err & LS_USB_CH_BABBLE ? LS_USB_CH_BABBLE :
                      err & LS_USB_CH_NOBUF ? LS_USB_CH_NOBUF : LS_USB_CH_XACT;
        } else r.event = LS_USB_EV_DONE;
    } else if (intrs & LS_USB_CH_DONE) r.disable = true;    /* short interrupt packet: halt, then it counts as done */
    return r;
}

/* Errors that came without the halt since power up. */
uint32_t ls_usb_late_errors(void);
