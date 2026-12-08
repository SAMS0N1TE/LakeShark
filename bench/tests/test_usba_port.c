/* LS_TEST_SOURCES: */
/* DIAG's "usb-a port" row (discussion 29: no 5 V on the USB-A port on battery). */

#include "ls_test.h"
#include "ls_usba_port.h"

#include <string.h>

LS_CASE(charging_from_usb_c_has_5v)
{
    /* Plugged into USB-C and charging: the gauge reads a positive current.
       The port has 5 V; the row must not send the user to plug in USB-C. */
    ls_usba_row_t r = ls_usba_row(true, 4010, 480, true, false);
    LS_CHECK_MSG(strcmp(r.text, "5 V, RTL-SDR attached") == 0, "got '%s'", r.text);
    LS_CHECK(r.tone == LS_USBA_GOOD);
    r = ls_usba_row(true, 4010, 480, false, false);
    LS_CHECK_MSG(strcmp(r.text, "5 V from USB-C, empty") == 0, "got '%s'", r.text);
}

LS_CASE(discharging_is_battery_alone)
{
    ls_usba_row_t r = ls_usba_row(true, 3820, -310, true, false);
    LS_CHECK_MSG(strcmp(r.text, "no 5 V on battery, plug USB-C") == 0, "got '%s'", r.text);
    LS_CHECK(r.tone == LS_USBA_BAD);
}

LS_CASE(full_battery_on_usb_c_reads_zero)
{
    /* A full pack on USB-C carries no current either way. */
    ls_usba_row_t r = ls_usba_row(true, 4180, 0, true, true);
    LS_CHECK_MSG(strcmp(r.text, "5 V, HackRF attached") == 0, "got '%s'", r.text);
}

LS_CASE(no_gauge_and_host_off)
{
    LS_CHECK(strcmp(ls_usba_row(true, 0, -500, false, false).text, "5 V from USB-C, empty") == 0);
    LS_CHECK(ls_usba_row(false, 3800, -300, true, false).tone == LS_USBA_DIM);
}

