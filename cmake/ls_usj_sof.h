/* Whether a PC is on the USB Serial/JTAG port is read from its 1 ms beat, once
   a tick. ESP-IDF 5.5.4 forgives three late beats after connecting and never
   gives them back, so on a port that stays connected every later one reads as
   unplugged for a tick and the line printed right then is thrown away. Here
   the port counts as unplugged after ten ticks in a row without a beat.
   Included in front of usb_serial_jtag_connection_monitor.c only. */
#pragma once
#include "hal/usb_serial_jtag_ll.h"

static inline __attribute__((always_inline)) uint32_t ls_usj_intraw_mask(void)
{
    static uint32_t late;
    uint32_t raw = usb_serial_jtag_ll_get_intraw_mask();
    if (raw & USB_SERIAL_JTAG_INTR_SOF) late = 0;
    else if (late < 10) {
        late++;
        raw |= USB_SERIAL_JTAG_INTR_SOF;
    }
    return raw;
}
#define usb_serial_jtag_ll_get_intraw_mask ls_usj_intraw_mask
