/* A USB channel error that comes before "channel halted" is kept and reported
   when the channel stands, where the stock driver aborts and the board restarts. */
#include "ls_test.h"
#include "usb_chan_guard.h"

LS_CASE(the_usual_interrupts_mean_what_they_meant)
{
    uint32_t k = 0;
    LS_EQ_UINT(LS_USB_EV_DONE, ls_usb_chan_step(LS_USB_CH_HALT | LS_USB_CH_DONE, &k, false, false).event);
    LS_EQ_UINT(LS_USB_EV_HALTED, ls_usb_chan_step(LS_USB_CH_HALT, &k, false, true).event);
    ls_usb_step_t s = ls_usb_chan_step(LS_USB_CH_HALT | LS_USB_CH_XACT, &k, false, false);
    LS_CHECK(s.event == LS_USB_EV_ERROR && s.error == LS_USB_CH_XACT && !s.disable && !s.late);
    s = ls_usb_chan_step(LS_USB_CH_DONE, &k, true, false);
    LS_CHECK(s.event == LS_USB_EV_NONE && s.disable && !s.late && !k);
    s = ls_usb_chan_step(LS_USB_CH_HALT | LS_USB_CH_XACT | LS_USB_CH_STALL, &k, false, false);
    LS_EQ_UINT(LS_USB_CH_STALL, s.error);
}

LS_CASE(an_error_before_the_halt_waits_for_it)
{
    uint32_t k = 0;
    ls_usb_step_t s = ls_usb_chan_step(LS_USB_CH_NOBUF, &k, true, false);
    LS_CHECK(s.event == LS_USB_EV_NONE && s.disable && s.late && k == LS_USB_CH_NOBUF);
    s = ls_usb_chan_step(LS_USB_CH_HALT, &k, false, false);
    LS_CHECK(s.event == LS_USB_EV_ERROR && s.error == LS_USB_CH_NOBUF && !s.disable && !s.late && !k);
    LS_EQ_UINT(LS_USB_EV_DONE, ls_usb_chan_step(LS_USB_CH_HALT, &k, false, false).event);
}

LS_CASE(a_channel_that_stands_already_reports_at_once)
{
    uint32_t k = 0;
    const ls_usb_step_t s = ls_usb_chan_step(LS_USB_CH_NOBUF, &k, false, false);
    LS_CHECK(s.event == LS_USB_EV_ERROR && s.error == LS_USB_CH_NOBUF && !s.disable && s.late && !k);
}

LS_CASE(a_task_that_waits_for_the_halt_always_gets_it)
{
    uint32_t k = 0;
    ls_usb_step_t s = ls_usb_chan_step(LS_USB_CH_NOBUF, &k, true, true);
    LS_CHECK(s.event == LS_USB_EV_NONE && !s.disable && s.late);
    LS_EQ_UINT(LS_USB_EV_HALTED, ls_usb_chan_step(LS_USB_CH_HALT, &k, false, true).event);
    LS_CHECK(!k);
    LS_EQ_UINT(LS_USB_EV_HALTED, ls_usb_chan_step(LS_USB_CH_XACT, &k, false, true).event);
    LS_EQ_UINT(LS_USB_EV_HALTED, ls_usb_chan_step(LS_USB_CH_HALT | LS_USB_CH_XACT, &k, false, true).event);
}

LS_CASE(an_empty_interrupt_is_nothing)
{
    uint32_t k = 0;
    const ls_usb_step_t s = ls_usb_chan_step(0, &k, true, false);
    LS_CHECK(s.event == LS_USB_EV_NONE && !s.disable && !s.late && !k);
}
