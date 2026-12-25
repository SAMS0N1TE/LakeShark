/* The USB Serial/JTAG data register is two things: a write sends a character,
   a read takes one out of the receive buffer. ESP-IDF 5.5.4 fills the send
   buffer by read-modify-write, so each character printed while a line was
   coming in threw one received character away: a module or a file sent over
   the port lost pieces (2026-12-24, M5Stack CoreP4X). This writes only. */
#pragma once
#define usb_serial_jtag_ll_write_txfifo ls_usj_write_txfifo_rmw
#include "hal/usb_serial_jtag_ll.h"
#undef usb_serial_jtag_ll_write_txfifo

static inline int usb_serial_jtag_ll_write_txfifo(const uint8_t *buf, uint32_t wr_len)
{
    int i;
    for (i = 0; i < (int)wr_len; i++) {
        if (!USB_SERIAL_JTAG.ep1_conf.serial_in_ep_data_free) break;
        USB_SERIAL_JTAG.ep1.val = buf[i];
    }
    return i;
}
