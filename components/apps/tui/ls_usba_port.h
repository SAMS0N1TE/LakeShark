#ifndef LS_USBA_PORT_H
#define LS_USBA_PORT_H
/* What DIAG's "usb-a port" row says. The USB-A port's 5 V comes off the
   USB-C input: the T-Display-P4 has no boost, so on the battery alone a
   dongle sees nothing (docs/T_DISPLAY_P4_USB_POWER.md). Pure, so the host
   bench checks it. */
#include <stdbool.h>
#include <stdint.h>

typedef enum { LS_USBA_DIM, LS_USBA_BAD, LS_USBA_GOOD } ls_usba_tone_t;

typedef struct {
    const char *text;
    ls_usba_tone_t tone;
} ls_usba_row_t;

/* millivolts 0: no gauge reading. milliamps: the gauge's sign, positive
   charging, negative discharging (ls_gauge.h). */
static inline ls_usba_row_t ls_usba_row(bool host, int millivolts, int milliamps,
                                        bool dongle, bool hackrf)
{
    /* Only a pack giving current runs the board alone: one taking current
       is charging from USB-C, which also feeds the port. */
    const bool on_batt = millivolts && milliamps < 0;
    ls_usba_row_t r;
    if (!host)        { r.text = "host off (board usb)";          r.tone = LS_USBA_DIM; }
    else if (on_batt) { r.text = "no 5 V on battery, plug USB-C"; r.tone = LS_USBA_BAD; }
    else if (dongle)  { r.text = hackrf ? "5 V, HackRF attached" : "5 V, RTL-SDR attached";
                        r.tone = LS_USBA_GOOD; }
    else              { r.text = "5 V from USB-C, empty";         r.tone = LS_USBA_DIM; }
    return r;
}

#endif
